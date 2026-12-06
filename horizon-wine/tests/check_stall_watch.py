#!/usr/bin/env python3
"""The stall watch (horizon-wine/source/stall_rules.h, runtime.c stall_watch)
and the end of a run after a crash in native code (wine_nx_native_crash,
runtime_crash_watch; dlls/ntdll/unix/horizon.c __libnx_exception_handler).

tests/stall_rules.c runs the rules on the host: Mafia II's loading screen
drawn with nothing read (said at 30, 120 and 480 s of quiet, then no more),
reads coming back, frames that stop, the first minute, a menu left for hours;
a crash asking the threads to stop and closing the process when they do not;
Styx's memory at its crash. Each of a few mutants must fail it. The sources
must use the rules where they say: the watch counts reads, opens and lookups
but not the log's own writes; the handler still parks the thread and calls
the runtime first; the crash report takes no heap lock; the heap counts the
allocations it refuses.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/stall_rules.h').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
heap = (root / 'horizon-wine/source/native_heap.c').read_text()
test = (root / 'horizon-wine/tests/stall_rules.c').read_text()
work = Path(tempfile.mkdtemp(prefix='stall-watch-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(text, head, after=0):
    start = text.index(head, after)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


# The watch: frames without reads, once a program runs, every 5 seconds.
watch = function(runtime, 'static void stall_watch( void *arg )')
assert 'if (!main_module) continue;' in watch
assert 'still = stall_reads_step( &reads, running, 5, frames, runtime_io_count() );' in watch
assert ('"[STALL] frames are drawn but nothing has been read for %u s; where the threads are standing"'
        in watch.replace('\n                      ', ' ').replace('"\n', '"'))
assert watch.count('stall_dump();') == 2
# The crash has a watch of its own (tests/check_crash_close.py); the stall
# report waits after a crash, for what the stopped thread may hold.
assert 'runtime_crash_watch' not in watch
skip = 'if (__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) || wine_nx_quit_requested) continue;'
assert watch.index(skip) < watch.index('stall_dump();')
count = function(runtime, 'static unsigned int runtime_io_count( void )')
for name in ('wine_nx_file_reads', 'wine_nx_sd_reads', 'wine_nx_sd_hits', 'wine_nx_sd_stats', 'wine_nx_sd_stat_hits',
             'wine_nx_usb_reads', 'wine_nx_usb_cache_hits'):
    assert f'&{name}, __ATOMIC_RELAXED' in count, name
assert 'sd_writes' not in count
dump = function(runtime, 'static void stall_dump( void )')
assert 'wine_nx_threads_report_stalled();' in dump and 'horizon_server_log_waiters' in dump

# The crash: said in the log without the heap's lock, then the run ends.
crash = function(runtime, 'void wine_nx_native_crash(', runtime.index('static struct stall_crash runtime_crash;'))
for banned in ('mallinfo', 'ballast_tick', 'malloc(', 'fopen', 'write_line', 'wine_nx_request_quit'):
    assert banned not in crash, banned
assert 'stall_crash_memory_low( refused, given, free_mb, largest_mb, measured )' in crash
# The reserve as it is at the crash, not the last [MEMUSE]'s copy; "run out"
# only for a refusal or the reserve given back, low memory said apart.
assert 'given = wine_nx_native_ballast_given();' in crash and 'runtime_reserve.given' not in crash
out = crash[crash.index('if (low == STALL_CRASH_MEMORY_OUT)'):crash.index('else if (low == STALL_CRASH_MEMORY_LOW)')]
assert 'memory had probably run out' in out
# Which heap refused the last request: newlib's small heap (and its slabs) or
# the aligned storage; Mesa's 16 KB once came with 345 MB free, all of it
# out of newlib's reach.
assert 'wine_nx_native_heap_refused_aligned() ? "the aligned storage" :' in out
low = crash[crash.index('else if (low == STALL_CRASH_MEMORY_LOW)'):crash.index('else if (measured)')]
assert 'memory was low but not out: no allocation refused' in low and 'run out' not in low
assert crash.index('__atomic_exchange_n( &crashed, 1') < crash.index('__atomic_store_n( &runtime_crash_pending, 1')
assert crash.index('if (!main_module || wine_nx_quit_requested)') < crash.index('__atomic_exchange_n( &crashed, 1')
step = function(runtime, 'static void runtime_crash_watch( unsigned int step )', runtime.index('static struct stall_crash runtime_crash;'))
ask = step[step.index('case STALL_CRASH_ASK_QUIT:'):step.index('case STALL_CRASH_CLOSE:')]
assert 'crash_note_write( LAUNCH_NOTE, runtime_crash_note )' in ask and 'wine_nx_request_quit(' in ask
assert 'write_line' not in ask
assert 'runtime_close_now();' in step[step.index('case STALL_CRASH_CLOSE:'):]
close = function(runtime, 'static void runtime_close_now( void )')
assert close.index('fflush( log_file )') < close.index('wine_nx_sd_cache_flush();') < close.index('svcExitProcess();')
memuse = runtime[runtime.index('unsigned long long known = program + vulkan'):]
memuse = memuse[:memuse.index('log_line( "[MEMUSE]')]
assert '__atomic_store_n( &runtime_memuse_free_mb' in memuse and '__atomic_store_n( &runtime_memuse_seen, 1' in memuse

handler = horizon[horizon.index('unhandled_exception:'):]
handler = handler[:handler.index('#if defined(__aarch64__)\n    horizon_resume_exception( ctx );')]
assert handler.index('"[EXC] unhandled status=0x%08x; parking thread"') < handler.index('wine_nx_native_crash(') \
    < handler.index('if (wine_nx_crash_park) wine_nx_crash_park( teb );') \
    < handler.index('svcSleepThread( 1000ULL * 1000ULL * 1000ULL );')
assert 'crashed ? crashed->teb : NULL' in handler
# The crashed thread joins a quit only as one of the program's, never as the
# thread that started it.
park = function(runtime, 'void wine_nx_crash_park( const void *teb )', runtime.index('static struct stall_crash runtime_crash;'))
assert park.index('if (!teb || !wine_nx_quit_requested) return;') \
    < park.index('pthread_equal( pthread_self(), log_main_thread )) return;') < park.index('wine_nx_quit_point();')
# A thread faulting while the program closes still just ends.
assert '"[EXC] a thread faulted while the program was closing; stopping it"' in horizon

# The heap counts what it refuses, in each allocator, at the outer call only.
assert heap.count('note_refusal(') == 6  # the definition and five calls
for head in ('void *wine_nx_native_malloc(', 'void *wine_nx_native_calloc(', 'void *wine_nx_native_memalign(',
             'void *wine_nx_native_realloc('):
    assert 'note_refusal(' in function(heap, head), head
# Only memalign's block of the aligned storage is its refusal; the rest are
# newlib's, after the slabs.
assert heap.count(', 1 );') == 1 and 'note_refusal( size, 1 );' in function(heap, 'void *wine_nx_native_memalign(')


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'stall_rules.h').write_text(text)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            f'-I{tree}', str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

mutants = {
    'a menu said for ever': ('    if (s->reports >= STALL_READS_PER_QUIET || s->total >= STALL_READS_MAX_RUN) return 0;\n', ''),
    'the run has no limit': ('|| s->total >= STALL_READS_MAX_RUN', ''),
    'gaps that do not grow': ('    s->next *= STALL_READS_FACTOR;\n', ''),
    'the first minute not waited': ('running < STALL_READS_START || ', 'running < 1u || '),
    'said before anything was read': ('!s->read || ', ''),
    'frames that stop counted as quiet': ('if (fresh || !drawn)', 'if (fresh || (!drawn && 0))'),
    'a refused quit left standing': ('(!quit_requested && !quit_go) || ', '(!quit_requested && !quit_go && 0) || '),
    'the way back never cut short': (' || s->since >= STALL_CRASH_GONE', ''),
    'the quit asked again and again': ('        s->asked = 1;\n', ''),
    'the reserve given back ignored': ('if (refused || reserve_given) return STALL_CRASH_MEMORY_OUT;',
                                       'if (refused || (reserve_given && 0)) return STALL_CRASH_MEMORY_OUT;'),
    'no word of memory in the note': ('probably because memory ran out', 'perhaps'),
    'low memory said to have run out': ('        return STALL_CRASH_MEMORY_LOW;', '        return STALL_CRASH_MEMORY_OUT;'),
    'low memory not said': ('"Memory was low (%u MB free', '"Memory was (%u MB free'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Stall watch check passed; scratch in {work}')
