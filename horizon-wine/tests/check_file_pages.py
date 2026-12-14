#!/usr/bin/env python3
"""File pages (dlls/ntdll/unix/horizon_file_pages.h): memory a read of a file
filled, given up under memory pressure while it still matches the file and
read back from it when touched.

Builds horizon-wine/tests/horizon_file_pages.c against the header, then
against mutants of it, each of which must fail: the rules that keep a page a
program changed, or a page a file no longer holds, from being handed back."""
from pathlib import Path
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_file_pages.h').read_text()
test = (root / 'horizon-wine/tests/horizon_file_pages.c').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='file-pages.', dir=os.environ.get('TMPDIR')))


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'horizon_file_pages.h').write_text(text)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', f'-I{tree}', f'-I{root / "include"}',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=120,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    except subprocess.TimeoutExpired:  # a mutant that never ends fails too
        return subprocess.CompletedProcess([], 1, '', 'timed out')


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    # the same short runs hashed again at every refused allocation
    'an extent with nothing to try hashed at every refusal': ('ext->idle_until_ns > now || ', ''),
    'an idle extent for good': ('ext->idle_until_ns = now + FP_IDLE_NS;', 'ext->idle_until_ns = ~(uint64_t)0;'),
    'idle whatever was tried': ('if (cursor >= end && !tried) ext->idle_until_ns', 'if (cursor >= end) ext->idle_until_ns'),
    'idle after a pass cut short': ('if (cursor >= end && !tried) ext->idle_until_ns', 'if (!tried) ext->idle_until_ns'),
    'idle kept after the extent grew': ('        ext->idle_until_ns = 0;   /* longer runs may be there now */\n', ''),
    'idle kept when a page comes back': ('            ext->idle_until_ns = 0;   /* a page back may join a run again */\n', ''),
    # joined although the file does not carry on there
    'reads joined without the file offset': ('          ext->offset + ext->size == note->offset &&\n', ''),
    # a write between the in-place check and the unmap is lost
    'no second check on the source': (
        '        if (fp_hash( (const char *)source + (size_t)i * FP_PAGE, FP_PAGE ) == ext->hashes[first + i]) continue;',
        '        if (1) continue;'),
    # a file that changed is handed to the program as it now is
    'refault not checked': (
        '            if (fp_hash( (char *)dst + (page - addr) + (size_t)j * FP_PAGE, FP_PAGE ) != ext->hashes[i + j])',
        '            if (0)'),
    # the edge of a buffer rounded the wrong way
    'partial first page fingerprinted': (
        '    uintptr_t first = fp_page_up( addr ), end = addr + size, last = fp_page_down( end );',
        '    uintptr_t first = fp_page_down( addr ), end = addr + size, last = fp_page_down( end );'),
    # the page two reads share, changed in between, taken for the file's
    'shared page not checked': ('           ext->tail_hash == note->head_prefix_hash)))', '           1)))'),
    # the in-place filter that keeps changed pages mapped
    'changed pages not filtered': (
        '                    clean = fp_hash( (const void *)(first + (uintptr_t)i * FP_PAGE), FP_PAGE ) == ext->hashes[i];',
        '                    clean = 1;'),
    # young reads given up at once
    'no minimum age': ('        if (now - ext->read_ns < FP_MIN_AGE_NS) break;  /* the rest are younger */\n', ''),
    # a page read back twice given up again at once
    'no hot pages': ('        if (ext->refault_ns && now - ext->refault_ns < FP_HOT_WINDOW_NS) ext->hot_until_ns = now + FP_HOT_NS;\n', ''),
    # scattered pages given up where the pool wants runs
    'runs of any length': ('                if (run && !whole && run >= FP_RUN_PAGES)', '                if (run && !whole)'),
    # a decommitted range keeps its record and comes back with the file's bytes
    'forget keeps the record': ('    if (!size || end < addr) return 0;\n    while', '    if (size) return 0;\n    while'),
    # a file opened for writing goes on being recorded
    'written file recorded': ('    if (!source || source->written || fp_excluded', '    if (!source || fp_excluded'),
    # memory lent to a device recorded again
    'exclusions ignored': ('        if (store->exclusions[i].start < addr + size && addr < store->exclusions[i].end) return 1;',
                           '        if (!addr && !size && 0) return 1;'),
    # the reclaim goes on while refaults flood in
    'no thrash pause': ('    if (now < store->thrash_until_ns) return 0;\n', ''),
    # pages of a file that cannot be read back given up
    'unusable sources used': ('        if (ops->usable && !ops->usable( ctx, ext->source )) continue;\n', ''),
    # a whole-only block given up in part
    'whole pieces in part': ('                else if (run && whole && run == hi - lo && run >= FP_SMALL_RUN_PAGES)',
                             '                else if (run && whole && run >= FP_SMALL_RUN_PAGES)'),
}
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))  # mutants side by side, read back in order
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
runs = {name: pool.submit(run, name.replace(' ', '-'), header.replace(old, new))
        for name, (old, new) in mutants.items()}
for name in mutants:
    result = runs[name].result()
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- horizon.c and the rest: where the store is wired in ----

horizon = (unix / 'horizon.c').read_text()
file_c = (unix / 'file.c').read_text()
socket_c = (unix / 'socket.c').read_text()
source_dir = root / 'horizon-wine/source'
runtime = (source_dir / 'runtime.c').read_text()
heap = (source_dir / 'native_heap.c').read_text()
sd_cache = (source_dir / 'sd_cache.c').read_text()
settings_h = (source_dir / 'launcher_settings.h').read_text()
launcher = (source_dir / 'launcher.c').read_text()
native = (source_dir / 'file_pages_native.c').read_text()
io_c = (source_dir / 'file_pages_io.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text()
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()


def function(text, head):
    """The definition of the function head names, prototypes skipped."""
    start = text.index(head)
    while ';' in text[start:text.index('{', start)]:
        start = text.index(head, start + 1)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


# The switch: nothing recorded while it is off, and the runtime says which.
note = function(horizon, 'void horizon_file_pages_note(')
assert note.index('if (!file_pages_active() || !size || offset < 0 || file_pages_notes_idle()) return;') < \
    note.index('fp_note_prepare(')
# A game whose reads record nothing stops paying for them, and only that game:
# the count stops once a page is recorded, and the switch is one load after it trips.
idle = function(horizon, 'static BOOL file_pages_notes_idle(')
assert 'if (__atomic_load_n( &file_pages_notes_off, __ATOMIC_RELAXED )) return TRUE;' in idle
assert '__atomic_load_n( &file_pages_ever_recorded, __ATOMIC_RELAXED ) ||' in idle
assert '< FILE_PAGES_IDLE_NOTES)' in idle
assert 'if (file_pages.pages) __atomic_store_n( &file_pages_ever_recorded, 1, __ATOMIC_RELAXED );' in note
assert note.index('fp_note_commit(') < note.index('file_pages_ever_recorded')
# Fingerprints are taken before the store's lock, the record made under it,
# and a read never takes mapping_mutex.
assert note.index('fp_note_prepare(') < note.index('pthread_mutex_lock( &file_pages_mutex );') \
    < note.index('fp_note_commit(')
assert 'mapping_mutex' not in note
assert 'if (writable)' in note and 'file_pages_on_stack( buffer, size )' in note
configure = function(horizon, 'int horizon_file_pages_configure(')
assert '#ifdef WINE_NX_SWAP_POC\n    on = 0;\n#endif' in configure  # two pagers never at once
assert 'runtime_file_pages = horizon_file_pages_configure( runtime_file_pages );' in runtime
assert '"[INIT] file pages (file-pages): %s"' in runtime
assert 'runtime_file_pages = settings.file_pages;' in runtime
assert '"%.*sno-file-pages.txt"' in runtime and '"%.*sfile-pages-verify.txt"' in runtime
assert 'if (horizon_file_pages_report( pages, sizeof(pages) )) log_line( "%s", pages );' in runtime
assert runtime.index('[MEMUSE] used_mb=') < runtime.index('horizon_file_pages_report( pages')
assert 'if (horizon_file_pages_crash_line( pages, sizeof(pages) )) log_line( "%s", pages );' in runtime
report = function(horizon, 'int horizon_file_pages_report(')
assert report.index('if (!file_pages_active())') < report.index('"[FILEPAGE] on=0"') < report.index('fp_survey(')
for field in ('[FILEPAGE] on=1', 'clean_mb=', 'dirty_mb=', 'zero_mb=', 'dropped_mb=', 'freed_mb=', 'refaults=',
              'refault_ms=', 'max_refault_ms=', 'hash_mb=', 'hash_ms=', 'reclaim_ms=', 'max_reclaim_ms=',
              'busy=', 'raced=', 'mismatch=', 'thrash=', 'stack=', 'block=', 'adopted='):
    assert field in report, field
assert 'if (!pthread_mutex_trylock( &mapping_mutex ))' in report  # the survey never waits

# On by default, a switch in the game's settings, file-pages=0 kept.
assert 'settings->file_pages = launcher_setting_state( kv, "file-pages" ) != 0;' in settings_h
assert 'launcher_kv_set( kv, "file-pages", settings->file_pages ? NULL : "0" )' in settings_h
assert 'p->settings.file_pages = 1;' in launcher
assert 'ADD_ROW( ROW_FILE_PAGES, SECTION_EMULATION,' in launcher
assert 'p->settings.file_pages = action == UI_ACTION_RESET ? 1 : !p->settings.file_pages;' in launcher

# NtReadFile: the buffer comes back and is forgotten before the read, and the
# read is recorded with the descriptor still open.
read = function(file_c, 'NTSTATUS WINAPI NtReadFile(')
assert read.index('horizon_file_pages_prepare_read( buffer, length );') < read.index('virtual_locked_pread(')
assert read.index('horizon_file_pages_prepare_read( buffer, length );') < read.index('virtual_locked_read(')
done = read[read.index('\ndone:'):]
assert done.index('horizon_file_pages_note( buffer, total, unix_handle, file_pages_offset );') \
    < done.index('if (needs_close) close( unix_handle );')
prepare = function(horizon, 'void horizon_file_pages_prepare_read(')
loop = prepare[prepare.index('for (tries = 0; tries < 4; tries++)'):]
assert loop.index('fp_freed_in(') < loop.index('fp_forget(') < loop.index('horizon_file_pages_resident(')
# The socket service writes received data without faulting.
recv = function(socket_c, 'static NTSTATUS try_recv(')
assert recv.index('horizon_touch_buffer( async->iov[i].iov_base, async->iov[i].iov_len );') \
    < recv.index('virtual_locked_recvmsg(')
touch = function(horizon, 'void horizon_touch_buffer(')
assert touch.index('horizon_file_pages_resident( buffer, size );') < touch.index('if (!wine_nx_lazy_file_views')

# Pressure: before a backing is made, and the heap's reserve kept while pages can go.
create = function(horizon, 'static struct horizon_backing *create_backing_locked(')
assert create.index('file_pages_pressure_locked( size );') < create.index('wine_nx_native_ballast_keep( 1 );') \
    < create.index('file_pages_reclaim_locked( size, FALSE )') < create.index('wine_nx_native_ballast_keep( 0 );')
# The runtime's heap: before the reserve in every allocator, and only if mapping_mutex is free.
for head in ('void *wine_nx_native_malloc(', 'void *wine_nx_native_calloc(', 'void *wine_nx_native_memalign(',
             'void *wine_nx_native_realloc('):
    body = function(heap, head)
    assert 'file_pages_give(' in body and body.index('file_pages_give(') < body.index('ballast_give'), head
native_reclaim = function(horizon, 'size_t horizon_file_pages_native_reclaim(')
assert 'if (pthread_mutex_trylock( &mapping_mutex ))' in native_reclaim
assert 'file_pages_reclaim_locked( min( size - trimmed + FILE_PAGES_CHUNK, FILE_PAGES_BATCH ), TRUE );' in native_reclaim
reclaim = function(horizon, 'static size_t file_pages_reclaim_locked(')
assert 'if (pthread_mutex_trylock( &file_pages_mutex )) return 0;' in reclaim


# A reclaim that found nothing is not asked again for 100 ms,
# under pressure and in the allocation's own loop alike.
def empty_pause_error(horizon):
    if ('return file_pages_profile.last_empty_tick && armTicksToNs( now - file_pages_profile.last_empty_tick ) '
            '< 100000000;') not in function(horizon, 'static BOOL file_pages_empty_lately('):
        return 'no 100 ms pause after an empty reclaim'
    if 'else if (!file_pages_expired( &budget )) file_pages_profile.last_empty_tick = armGetSystemTick();' not in \
            function(horizon, 'static size_t file_pages_reclaim_locked('):
        return 'an empty reclaim is not remembered'
    if 'else if (1) file_pages_profile' in function(horizon, 'static size_t file_pages_reclaim_locked('):
        return 'a walk cut by its budget is taken for empty'
    if 'if (file_pages_empty_lately( now )) return;' not in function(horizon, 'static void file_pages_pressure_locked('):
        return 'pressure asks again at once'
    if ('(!file_pages_empty_lately( armGetSystemTick() ) && file_pages_reclaim_locked( size, FALSE ))'
            not in function(horizon, 'static struct horizon_backing *create_backing_locked(')):
        return 'every refused allocation hashes again'
    return None


assert empty_pause_error(horizon) is None, empty_pause_error(horizon)
for name, old, new in (
        ('pause in the allocation loop', '(!file_pages_empty_lately( armGetSystemTick() ) && file_pages_reclaim_locked',
         '(file_pages_reclaim_locked'),
        ('pause under pressure', 'if (file_pages_empty_lately( now )) return;', ''),
        ('empty reclaim forgotten', 'else if (!file_pages_expired( &budget )) file_pages_profile.last_empty_tick = armGetSystemTick();', ''),
        ('pause of no time', '< 100000000;\n}', '< 0;\n}'),
        ('a walk cut by its budget taken for empty', 'else if (!file_pages_expired( &budget )) file_pages_profile',
         'else if (1) file_pages_profile')):
    assert horizon.count(old) == 1, name
    assert empty_pause_error(horizon.replace(old, new)) is not None, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# What may go: private, readable, not code, not a view or a section.
piece = function(horizon, 'static int file_pages_piece(')
for need in ('mapping->reservation', 'mapping->section', 'mapping->fp_freed', '!(mapping->prot & PROT_READ)',
             '(mapping->prot & PROT_EXEC)', 'backing->fd != -1', 'backing->write_back'):
    assert need in piece, need

# Unmapped or decommitted: the records go, so a commit there is zeros.
unmap = function(horizon, 'static int unmap_range_locked(')
assert 'file_pages_forget_locked( addr, size );' in unmap
split = function(horizon, 'static int split_backing_mapping(')
assert '!mapping->fp_freed && unmap_code_memory_range( start, source, size )' in split
assert split.count('->fp_freed = mapping->fp_freed;') == 2
meta = function(horizon, 'static struct horizon_mapping *split_backing_mapping_metadata(')
assert meta.count('fp_freed = mapping->fp_freed;') == 3
# A protection change keeps the file; code comes back first.
protect = function(horizon, 'static int protect_range_locked(')
branch = protect[protect.index('else if (mapping->fp_freed)'):]
branch = branch[:branch.index('\n        else\n')]
assert branch.index('if (prot & PROT_EXEC)') < branch.index('file_pages_resident_locked( start, protect_size )')
assert 'mapping->prot = get_effective_horizon_prot( prot );' in branch
release_all = function(horizon, 'void horizon_release_code_mappings(')
assert 'if (mapping->fp_freed) continue;' in release_all

# A fault: the chunk read back with TLS kept, the window's low address
# served at its base, and a page the file cannot give back ends the run.
fault = function(horizon, 'static BOOL horizon_commit_lazy_fault(')
assert 'if (handled && mapping->fp_freed) handled = file_pages_refault_locked( mapping, address );' in fault
assert 'wine_nx_window_address( (void *)(uintptr_t)address )' in fault
refault = function(horizon, 'static BOOL file_pages_refault_locked(')
assert refault.index('memcpy( ipc, armGetTls(), sizeof(ipc) );') < refault.index('page_out_restore_locked(') \
    < refault.index('memcpy( armGetTls(), ipc, sizeof(ipc) );')
# Back by kind; a file's pages through the shared refill, filled from the file.
assert 'case PAGE_OUT_FILE: return file_pages_restore_locked( mapping, start, size );' in \
    function(horizon, 'static int page_out_restore_locked(')
restore = function(horizon, 'static int file_pages_restore_locked(')
assert 'page_out_refill_locked( mapping, start, size, file_pages_fill, NULL )' in restore
refill = function(horizon, 'static int page_out_refill_locked(')
assert refill.index('fill( ctx, start, size, backing->heap_addr )') < refill.index('map_code_memory_range(')
assert 'file_pages_fault_lost = 1;' in refill
fill = function(horizon, 'static int file_pages_fill(')
assert 'fp_fill(' in fill and '[FILEPAGE] refault %s' in fill
handler = function(horizon, 'void __libnx_exception_handler(')
assert handler.index('horizon_commit_lazy_fault( ctx->far.x, ctx->esr )') <     handler.index('if (__atomic_load_n( &horizon_file_pages_armed, __ATOMIC_RELAXED ) && file_pages_fault_lost)')
assert 'status = STATUS_IN_PAGE_ERROR;\n        goto unhandled_exception;' in handler

# A file about to change gives its pages back first, then is forgotten.
for head in ('static int sd_cache_open(', 'static int sd_cache_rename(', 'static int sd_cache_unlink('):
    body = function(sd_cache, head)
    assert body.index('sd_cache_path_changing(') < body.index('sd_cache_base->'), head
assert function(sd_cache, 'static int sd_cache_rename(').count('sd_cache_path_changing(') == 2
assert 'if (writable || (flags & O_TRUNC)) sd_cache_path_changing( path );' in sd_cache
changing = function(horizon, 'void wine_nx_file_pages_path_changing(')
assert changing.index('file_pages_resident_locked(') < changing.index('fp_forget_source(')

# free_backing gives back only what was not given up already.
free_backing = function(horizon, 'static void free_backing(')
assert free_backing.index('file_pages_free_kept( backing );') < free_backing.index('alias_source_range_live(')

# The wrappers: every symbol the SD swap wraps, built only without it.
swap_list = cmake[cmake.index('foreach(symbol threadCreate threadClose'):]
swap_list = swap_list[:swap_list.index(')')].split()[3:]
ours = cmake[cmake.index('target_sources(wine-nx-runtime PRIVATE source/file_pages_native.c)'):]
ours = ours[ours.index('foreach(symbol') + len('foreach(symbol'):]
ours = ours[:ours.index(')')].split()
assert ours == swap_list, (ours, swap_list)
for symbol in ours:
    assert f'__wrap_{symbol}(' in native, symbol
assert cmake.index('if(WINE_NX_SWAP_POC)') < cmake.index('source/file_pages_native.c') < \
    cmake.index('target_sources(wine-nx-runtime PRIVATE source/file_pages_io.c)')
assert 'return __atomic_load_n( &horizon_file_pages_freed_bytes, __ATOMIC_ACQUIRE ) && !wine_nx_file_pages_io;' in native


# Armed: until a game starts with file pages on, nothing of them runs.
# (68922afe) hung at the launcher with them built in and off; whatever ran
# there, the launcher and a game with them off now take no path of theirs.
def armed_error(native, horizon, symbols):
    if ('#define ARMED() __builtin_expect( __atomic_load_n( &horizon_file_pages_armed, __ATOMIC_RELAXED ), 0 )'
            not in native):
        return 'no armed test'
    for symbol in symbols:
        body = function(native, f'__wrap_{symbol}(')
        body = body[body.index('{') + 1:].strip()
        # The first statement tests the word, and only then reaches a slow path.
        if not body.startswith('if (ARMED()'):
            return f'{symbol} does work before the armed test'
        if 'wine_nx_file_pages_io' in body:
            return f'{symbol} reads TLS on its fast path'
    for helper in ('static SLOW void resident_ipc(', 'static SLOW void resident_word(',
                   'static SLOW void exclude_ipc(', 'static SLOW void exclude_nvmap(',
                   'static SLOW void exclude_slow(', 'static SLOW void exclude_process_buffer('):
        if helper not in native:
            return f'{helper} may be inlined into a fast path'
    exclude = function(native, 'static int exclude_buffer(')
    if exclude.index('horizon_file_pages_enabled()') > exclude.index('wine_nx_file_pages_io'):
        return 'exclude reads TLS before the switch'
    configure = function(horizon, 'int horizon_file_pages_configure(')
    if 'if (on) __atomic_store_n( &horizon_file_pages_armed, 1, __ATOMIC_RELEASE );' not in configure:
        return 'armed without file pages on'
    if 'if (on && !file_pages.extents.compare) fp_store_init( &file_pages );' not in configure:
        return 'the store is made with file pages off'
    handler = function(horizon, 'void __libnx_exception_handler(')
    if 'if (__atomic_load_n( &horizon_file_pages_armed, __ATOMIC_RELAXED ) && file_pages_fault_lost)' not in handler:
        return 'the exception handler reads file pages TLS unarmed'
    changing = function(horizon, 'void wine_nx_file_pages_path_changing(')
    if ('if (!__atomic_load_n( &horizon_file_pages_armed, __ATOMIC_ACQUIRE ) || !file_pages.extents.compare ||'
            not in changing):
        return 'a file opened for writing goes through file pages unarmed'
    fex = function(horizon, 'int horizon_protect_fex_page(')
    if ('if (__atomic_load_n( &horizon_file_pages_freed_bytes, __ATOMIC_ACQUIRE )) '
            'file_pages_resident_locked( base, 0x1000 );' not in fex):
        return 'every FEX page walk goes through file pages'
    return None


# The two lock waits are wrapped in every build (the lock boost), here too.
wrapped = ours + ['svcArbitrateLock', 'svcWaitProcessWideKeyAtomic']
assert armed_error(native, horizon, wrapped) is None, armed_error(native, horizon, wrapped)
armed_mutants = {
    'send unarmed': (native.replace(
        '    if (ARMED()) resident_ipc( armGetTls(), 0x100 );\n    return __real_svcSendSyncRequest(',
        '    resident_ipc( armGetTls(), 0x100 );\n    return __real_svcSendSyncRequest(', 1), horizon),
    'lock unarmed': (native.replace(
        '    if (ARMED()) resident_word( addr, sizeof(*addr) );\n    return wine_nx_lock_boost',
        '    resident_word( addr, sizeof(*addr) );\n    return wine_nx_lock_boost', 1), horizon),
    'nvmap unarmed': (native.replace(
        '    if (ARMED() && addr) exclude_slow( addr, size );\n    return __real_nvMapCreate',
        '    if (addr) exclude_slow( addr, size );\n    return __real_nvMapCreate', 1), horizon),
    'slow path inlined': (native.replace('static SLOW void resident_ipc(', 'static void resident_ipc(', 1), horizon),
    'TLS before switch': (native.replace('horizon_file_pages_enabled() && !wine_nx_file_pages_io',
                                         '!wine_nx_file_pages_io && horizon_file_pages_enabled()', 1), horizon),
    'armed when off': (native, horizon.replace('    if (on) __atomic_store_n( &horizon_file_pages_armed',
                                               '    __atomic_store_n( &horizon_file_pages_armed', 1)),
    'store when off': (native, horizon.replace('if (on && !file_pages.extents.compare) fp_store_init',
                                               'if (!file_pages.extents.compare) fp_store_init', 1)),
    'handler unarmed': (native, horizon.replace(
        'if (__atomic_load_n( &horizon_file_pages_armed, __ATOMIC_RELAXED ) && file_pages_fault_lost)',
        'if (file_pages_fault_lost)', 1)),
    'path hook unarmed': (native, horizon.replace(
        'if (!__atomic_load_n( &horizon_file_pages_armed, __ATOMIC_ACQUIRE ) || !file_pages.extents.compare ||',
        'if (!file_pages.extents.compare ||', 1)),
    'FEX walk unarmed': (native, horizon.replace(
        'if (__atomic_load_n( &horizon_file_pages_freed_bytes, __ATOMIC_ACQUIRE )) '
        'file_pages_resident_locked( base, 0x1000 );',
        'file_pages_resident_locked( base, 0x1000 );', 1)),
}
for name, (nat, hor) in armed_mutants.items():
    assert (nat, hor) != (native, horizon), 'mutant did not apply: ' + name
    assert armed_error(nat, hor, wrapped) is not None, 'mutant survived: ' + name
print('file pages armed only for a game with them on (%d mutants caught)' % len(armed_mutants))
# The reads back: their own FS session, TLS put back, nothing allocated.
assert 'serviceClone( fsGetServiceSession(), &session )' in io_c
assert 'malloc' not in io_c and 'open(' not in io_c.replace('fsFsOpenFile(', '').replace('file_pages_open(', '')
for head in ('int wine_nx_file_pages_open(', 'int wine_nx_file_pages_read(', 'void wine_nx_file_pages_close('):
    body = function(io_c, head)
    assert body.index('memcpy( ipc, armGetTls(), sizeof(ipc) );') < body.index('memcpy( armGetTls(), ipc, sizeof(ipc) );')
assert 'python3 "$root/horizon-wine/tests/check_file_pages.py"' in console


# ---- two functions of horizon.c on the host, with mutants ----

kept = function(horizon, 'static void file_pages_free_kept(')
path = function(horizon, 'static int file_pages_path(')
host = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_pool.h"
#include "horizon_file_pages.h"
struct horizon_backing { void *heap_addr; size_t size; uint64_t *fp_holes; };
static struct horizon_page_pool backing_pages;
static int alias_source_range_live( const void *addr, size_t size ) { (void)addr; (void)size; return 0; }
static void horizon_trace( const char *fmt, ... ) { (void)fmt; }
''' + kept + '\n' + path + r'''
int main(void)
{
    struct horizon_backing backing = { 0 };
    char out[64];
    unsigned int i;

    /* A 1 MB backing of an arena with 64 KB given up in two places. */
    backing.size = 0x100000;
    backing.heap_addr = horizon_pages_alloc( &backing_pages, backing.size );
    assert( backing.heap_addr && backing_pages.arenas[0].free_pages == 256 );
    backing.fp_holes = calloc( 4, sizeof(uint64_t) );
    for (i = 16; i < 32; i++) fp_set_bit( backing.fp_holes, i, 1 );
    for (i = 240; i < 256; i++) fp_set_bit( backing.fp_holes, i, 1 );
    assert( horizon_pages_free( &backing_pages, (char *)backing.heap_addr + 16 * 4096, 16 * 4096 ) );
    assert( horizon_pages_free( &backing_pages, (char *)backing.heap_addr + 240 * 4096, 16 * 4096 ) );
    /* Another allocation takes one of the holes meanwhile. */
    assert( horizon_pages_alloc( &backing_pages, 16 * 4096 ) == (char *)backing.heap_addr + 16 * 4096 );
    file_pages_free_kept( &backing );
    /* Everything but the other allocation's run is free, nothing twice. */
    assert( backing_pages.arenas[0].free_pages == 512 - 16 );
    for (i = 0; i < 512; i++) assert( backing_pages.arenas[0].used[i] == (i >= 16 && i < 32) );
    free( backing.fp_holes );

    assert( !file_pages_path( "sdmc:/Switch//Wine/Games/A.DAT", out, sizeof(out) ) );
    assert( !strcmp( out, "/switch/wine/games/a.dat" ) );
    assert( !file_pages_path( "/switch/wine/", out, sizeof(out) ) && !strcmp( out, "/switch/wine" ) );
    assert( file_pages_path( "/a/very/long/path/that/does/not/fit/in/the/buffer/given/here/at/all", out, 16 ) );
    puts( "file pages in horizon.c: ok" );
    return 0;
}
'''


def run_host(name, text):
    tree = work / ('host-' + name)
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-DBOOL=int', '-DTRUE=1', '-DFALSE=0',
                            f'-I{unix}', f'-I{root / "include"}', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    except subprocess.TimeoutExpired:  # a mutant that never ends fails too
        return subprocess.CompletedProcess([], 1, '', 'timed out')


result = run_host('original', host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
host_mutants = {
    'the mask forgotten': ('        if (fp_bit( backing->fp_holes, (unsigned int)i ))', '        if (0)'),
    'paths in any case': ("        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';\n", ''),
    'doubled slashes kept': ("        if (c == '/' && n && out[n - 1] == '/') continue;\n", ''),
}
for name, (old, new) in host_mutants.items():
    assert host.count(old) == 1, name
    result = run_host(name.replace(' ', '-'), host.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')



# A block of its own (a backing larger than an arena): Wine's heap puts a large
# block's data 0x40 past its start, so a read never covers it from its first
# page. Before, such a block went only whole, so never; now the pool takes
# it in and its pages go in part, as an arena's do. Pages the kernel still
# holds as an alias source stay, and the block goes back to the heap only once
# none of its slices is in use.
def maybe(text, head):
    return function(text, head) if head in text else ''


pool_h = (unix / 'horizon_pool.h').read_text()
block_host = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
""" + pool_h + r"""
#include "horizon_file_pages.h"
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define SECTION_NONE 0
#define max( a, b ) ((a) > (b) ? (a) : (b))
#define min( a, b ) ((a) < (b) ? (a) : (b))
struct horizon_backing { void *heap_addr, *code_addr; size_t size; uint64_t *fp_holes; int fd, write_back; unsigned int refs; };
struct horizon_mapping
{
    void *addr; size_t size; struct horizon_backing *backing; size_t source_offset;
    void *reservation, *section; int section_state, fp_freed, prot, live;
};
static struct horizon_page_pool backing_pages;
static struct { unsigned long long block, adopted; } file_pages_profile;
static unsigned long long horizon_file_pages_freed_bytes;
static int file_pages_index;
static uintptr_t alias_lo, alias_hi;
static struct horizon_mapping maps[64];

static int swap_index_update( int *index, uintptr_t addr, size_t size, int set )
{ (void)index; (void)addr; (void)size; (void)set; return 0; }
static int alias_source_range_live( const void *addr, size_t size )
{ return (uintptr_t)addr < alias_hi && (uintptr_t)addr + size > alias_lo; }
static void horizon_trace( const char *fmt, ... ) { (void)fmt; }
static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    struct horizon_mapping *found = NULL;
    unsigned int i;
    for (i = 0; i < 64; i++)
        if (maps[i].live && (char *)maps[i].addr < (char *)addr + size &&
            (char *)maps[i].addr + maps[i].size > (char *)addr && (!found || maps[i].addr < found->addr))
            found = &maps[i];
    return found;
}
static struct horizon_mapping *add_map( void *addr, size_t size, struct horizon_backing *backing, size_t offset,
                                        int fp_freed )
{
    unsigned int i;
    for (i = 0; maps[i].live; i++) {}
    memset( &maps[i], 0, sizeof(maps[i]) );
    maps[i].addr = addr; maps[i].size = size; maps[i].backing = backing; maps[i].source_offset = offset;
    maps[i].prot = PROT_READ | PROT_WRITE; maps[i].fp_freed = fp_freed; maps[i].live = 1;
    return &maps[i];
}
static struct horizon_mapping *split_backing_mapping_metadata( struct horizon_mapping *mapping, char *start, size_t size )
{
    char *map_start = mapping->addr, *map_end = map_start + mapping->size;
    struct horizon_mapping copy = *mapping;
    if (map_start == start && map_end == start + size) return mapping;
    mapping->live = 0;
    if (map_start < start)
    {
        add_map( map_start, start - map_start, copy.backing, copy.source_offset, copy.fp_freed );
        copy.backing->refs++;
    }
    if (start + size < map_end)
    {
        add_map( start + size, map_end - start - size, copy.backing, copy.source_offset + (start + size - map_start),
                 copy.fp_freed );
        copy.backing->refs++;
    }
    return add_map( start, size, copy.backing, copy.source_offset + (start - map_start), copy.fp_freed );
}
static int test_detach( void *ctx, uintptr_t addr, size_t size, const void **source )
{
    struct horizon_mapping *mapping = find_overlap_mapping( (void *)addr, size );
    (void)ctx;
    *source = (char *)mapping->backing->heap_addr + mapping->source_offset + (addr - (uintptr_t)mapping->addr);
    return 0;
}
static void test_attach( void *ctx, uintptr_t addr, size_t size, const void *source )
{ (void)ctx; (void)addr; (void)size; (void)source; }
static int test_expired( void *ctx ) { (void)ctx; return 0; }
static unsigned long long page_out_bytes[8];
""" + horizon[horizon.index('enum page_out_kind\n'):horizon.index('};', horizon.index('enum page_out_kind\n')) + 2] \
    + '\n' + function(horizon, 'static BOOL file_pages_in_arena(') + '\n' \
    + maybe(horizon, 'static BOOL file_pages_block_parts(') + '\n' \
    + function(horizon, 'static int file_pages_piece(') + '\n' \
    + function(horizon, 'static void page_out_account(') + '\n' \
    + function(horizon, 'static int page_out_prepare(') + '\n' \
    + function(horizon, 'static int page_out_release(') + '\n' \
    + function(horizon, 'static int file_pages_release(') + '\n' \
    + function(horizon, 'static void file_pages_free_kept(') + r"""
static const struct fp_reclaim_ops ops =
    { file_pages_piece, test_detach, test_attach, file_pages_release, NULL, NULL, test_expired };

/* Whether page is in use, as the arena that holds it says; -1 when none does. */
static int page_used( const void *page )
{
    size_t i;
    for (i = 0; i < backing_pages.capacity; i++)
    {
        const struct horizon_page_arena *arena = &backing_pages.arenas[i];
        if (arena->memory && (uintptr_t)page - (uintptr_t)arena->memory < HORIZON_POOL_ARENA)
            return arena->used[((uintptr_t)page - (uintptr_t)arena->memory) / HORIZON_POOL_PAGE];
    }
    return -1;
}

/* A read of a file into the heap at data, of size bytes, at time 0. */
static void note( struct fp_store *store, struct fp_source *source, unsigned char *data, size_t size )
{
    struct fp_note n;
    size_t i;
    for (i = 0; i < size; i++) data[i] = (unsigned char)(i * 131 + (i >> 12));
    assert( !fp_note_prepare( &n, (uintptr_t)data, size, 0 ) );
    assert( !fp_note_commit( store, &n, source, 0 ) );
    fp_note_release( &n );
}

int main(void)
{
    const size_t size = 5 * HORIZON_POOL_ARENA / 2, pages = size / FP_PAGE;
    const size_t shared_size = 2 * HORIZON_POOL_ARENA;
    const uint64_t now = UINT64_C(10) * 1000000000;
    struct horizon_backing backing = { 0 }, shared_backing = { 0 };
    struct fp_store store;
    struct fp_source *source;
    unsigned char *block, *shared = NULL, *other, *held[16];
    unsigned int i, count = 0;
    size_t freed;

    fp_store_init( &store );
    source = fp_source_get( &store, "/game/data.pak" );

    /* A 5 MB block of its own, the program's data from +0x40 to 0x20 short of
     * its end: whole pages 1 to 1278 recorded, page 300 changed since. */
    block = horizon_pages_alloc_dedicated( &backing_pages, size );
    assert( block && !file_pages_in_arena( block ) && backing_pages.block_bytes );
    backing.heap_addr = backing.code_addr = block;
    backing.size = size;
    backing.fd = -1;
    backing.refs = 1;
    add_map( block, size, &backing, 0, 0 );
    note( &store, source, block + 0x40, size - 0x60 );
    block[300 * FP_PAGE + 5] ^= 1;

    freed = fp_reclaim( &store, SIZE_MAX, now, &ops, NULL );
    printf( "block of its own: %zu of %zu pages given up\n", freed / FP_PAGE, pages );
    assert( freed == (pages - 3) * FP_PAGE );
    assert( file_pages_profile.adopted == 1 && !file_pages_profile.block );
    assert( backing_pages.active_arenas == 3 && !backing_pages.block_bytes );
    assert( backing.heap_addr == block && backing.fp_holes );
    assert( page_used( block ) == 1 && page_used( block + 300 * FP_PAGE ) == 1 &&
            page_used( block + (pages - 1) * FP_PAGE ) == 1 );
    for (i = 1; i < pages - 1; i++)
    {
        assert( page_used( block + i * FP_PAGE ) == (i == 300) );
        assert( fp_bit( backing.fp_holes, i ) == (i != 300) );
        assert( find_overlap_mapping( block + i * FP_PAGE, 1 )->fp_freed == (i != 300) );
    }
    for (i = pages; i < 3 * HORIZON_POOL_PAGES; i++) assert( page_used( block + i * FP_PAGE ) == 0 );
    assert( store.freed_pages == pages - 3 );

    /* What was given up serves the next backing. */
    other = horizon_pages_alloc( &backing_pages, 16 * FP_PAGE );
    assert( other >= block + FP_PAGE && other < block + 3 * HORIZON_POOL_ARENA );
    assert( backing_pages.active_arenas == 3 );

    /* The backing goes (free_backing) while the kernel still holds page 300
     * as an alias source: that page stays in use, and with it the block. */
    alias_lo = (uintptr_t)block + 300 * FP_PAGE;
    alias_hi = alias_lo + FP_PAGE;
    file_pages_free_kept( &backing );
    free( backing.fp_holes );
    assert( page_used( block ) == 0 && page_used( block + (pages - 1) * FP_PAGE ) == 0 );
    assert( page_used( block + 300 * FP_PAGE ) == 1 && page_used( other ) == 1 );
    assert( !horizon_pages_trim( &backing_pages ) && backing_pages.active_arenas == 3 );
    assert( horizon_pages_free( &backing_pages, other, 16 * FP_PAGE ) );
    assert( !horizon_pages_trim( &backing_pages ) && backing_pages.active_arenas == 3 );
    /* The alias gone, its page is free and the block goes back whole. */
    assert( horizon_pages_free( &backing_pages, block + 300 * FP_PAGE, FP_PAGE ) );
    assert( horizon_pages_trim( &backing_pages ) == 3 * HORIZON_POOL_ARENA );
    assert( !backing_pages.active_arenas && !backing_pages.block_bytes );
    alias_lo = alias_hi = 0;
    memset( maps, 0, sizeof(maps) );

    /* Pages that only share the heap's kernel block cannot be taken in: they
     * still go whole or not at all, and the log counts what stayed. Sized like
     * arenas, they would pass for a block of their own but for the alignment. */
    while (count < 16 && (shared = aligned_alloc( FP_PAGE, shared_size )) && !((uintptr_t)shared % HORIZON_POOL_ARENA))
        held[count++] = shared;
    assert( shared && (uintptr_t)shared % HORIZON_POOL_ARENA );
    shared_backing.heap_addr = shared_backing.code_addr = shared;
    shared_backing.size = shared_size;
    shared_backing.fd = -1;
    shared_backing.refs = 1;
    add_map( shared, shared_size, &shared_backing, 0, 0 );
    note( &store, source, shared + 0x40, shared_size - 0x60 );
    assert( !fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) );
    assert( file_pages_profile.block && file_pages_profile.adopted == 1 && !backing_pages.active_arenas );
    /* Read from its first page to its last, it goes whole. */
    fp_forget( &store, (uintptr_t)shared, shared_size );
    note( &store, source, shared, shared_size );
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == shared_size );
    assert( !shared_backing.heap_addr && !backing_pages.active_arenas );
    while (count) free( held[--count] );
    puts( "file pages: a block of its own goes in part, and back to the heap whole" );
    return 0;
}
"""
result = run_host('block', block_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
block_mutants = {
    'block whole only': ('    if (file_pages_in_arena( backing->heap_addr ) || file_pages_block_parts( backing ))',
                         '    if (file_pages_in_arena( backing->heap_addr ))'),
    'any block taken in': ('    return !((uintptr_t)backing->heap_addr % HORIZON_POOL_ARENA) &&\n           malloc',
                           '    return malloc'),
    'block freed with a slice in use': (
        '        if ((arena = horizon_pages_arena( pool, block + i * HORIZON_POOL_ARENA )) && arena->block == block &&\n'
        '            arena->free_pages != HORIZON_POOL_PAGES)\n            return 0;\n', '        (void)0;\n'),
    'alias source freed': ('        if (alias_source_range_live( start, run * FP_PAGE ))', '        if (0)'),
    'taken in as free': ('        memset( arena->used, 1, used );\n', ''),
    'slices freed one by one': ('        if (arena->block)\n        {\n'
                                '            freed += horizon_pages_drop_block( pool, arena->block );\n'
                                '            continue;\n        }\n', ''),
    'a run past its slice': ('            if (pages > HORIZON_POOL_PAGES - offset / HORIZON_POOL_PAGE)\n'
                             '                pages = HORIZON_POOL_PAGES - offset / HORIZON_POOL_PAGE;\n', ''),
}
for name, (old, new) in block_mutants.items():
    assert block_host.count(old) == 1, name
    result = run_host('block-' + name.replace(' ', '-'), block_host.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
# The pool takes a block in only here, and only a reclaim, armed, gets here.
assert horizon.count('horizon_pages_adopt(') == 1
assert 'horizon_pages_adopt(' in function(horizon, 'static int page_out_prepare(')
assert 'int arena = page_out_prepare( backing, source );' in function(horizon, 'static int page_out_release(')
assert 'return page_out_release( addr, size, source, PAGE_OUT_FILE );' in function(horizon, 'static int file_pages_release(')
assert horizon.count('file_pages_release, file_pages_usable') == 2

# The stack test (file_pages_in_stack), with the layout of an early Mewgenics run:
# Wine's stack at 0x80020000-0x80120000, StackBase pointed at libnx's stack far
# above, a heap buffer in between. In an early build every read was refused as on a stack.
in_stack = function(horizon, 'static BOOL file_pages_in_stack(')
max_line = [line for line in horizon.split('\n') if line.startswith('#define FILE_PAGES_STACK_MAX ')][0]
stack_host = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
''' + max_line + '\n' + in_stack + r'''
int main(void)
{
    uintptr_t low = 0x80020000, top = 0x80120000, native = 0x7ff0000000;

    /* StackBase rebound to libnx's stack: a heap buffer between is no stack. */
    assert( !file_pages_in_stack( 0x5831b00000, 0x5831b10000, low, native ) );
    /* Wine's stack itself still is, from its base up. */
    assert( file_pages_in_stack( 0x80110000, 0x80111000, low, native ) );
    /* Not rebound: exactly Wine's stack, nothing past its top. */
    assert( file_pages_in_stack( 0x80020000, 0x80021000, low, top ) );
    assert( !file_pages_in_stack( 0x80120000, 0x80121000, low, top ) );
    assert( !file_pages_in_stack( 0x80010000, 0x80020000, low, top ) );
    /* No base, no stack. */
    assert( !file_pages_in_stack( 0x1000, 0x2000, 0, native ) );
    printf( "stack test: a rebound StackBase spans no heap\n" );
    return 0;
}
'''
result = run_host('stack', stack_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
stack_mutants = {
    'span to the rebound top': ('    if (high <= low || high - low > FILE_PAGES_STACK_MAX) high = low + FILE_PAGES_STACK_MAX;\n', ''),
    'no base taken as stack': ('    if (!low) return FALSE;\n', ''),
    'top included': ('return start < high && end > low;', 'return start <= high && end > low;'),
}
for name, (old, new) in stack_mutants.items():
    assert stack_host.count(old) == 1, name
    result = run_host('stack-' + name.replace(' ', '-'), stack_host.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
note = function(horizon, 'void horizon_file_pages_note(')
assert 'file_pages_on_stack( buffer, size )' in note
on_stack = function(horizon, 'static BOOL file_pages_on_stack(')
assert 'end > (uintptr_t)teb->DeallocationStack' not in on_stack  # the span
assert on_stack.count('file_pages_in_stack(') == 3

print(f'File pages check passed; scratch in {work}')
