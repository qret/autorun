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
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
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
assert note.index('if (!file_pages_active() || !size || offset < 0) return;') < note.index('fp_note_prepare(')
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
              'busy=', 'raced=', 'mismatch=', 'thrash=', 'stack=', 'block='):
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
assert prepare.index('fp_freed_in(') < prepare.index('fp_forget(') < prepare.index('horizon_file_pages_resident(')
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
assert refault.index('memcpy( ipc, armGetTls(), sizeof(ipc) );') < refault.index('file_pages_restore_locked(') \
    < refault.index('memcpy( armGetTls(), ipc, sizeof(ipc) );')
restore = function(horizon, 'static int file_pages_restore_locked(')
assert restore.index('fp_fill(') < restore.index('map_code_memory_range(')
assert 'file_pages_fault_lost = 1;' in restore and '[FILEPAGE] refault %s' in restore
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
