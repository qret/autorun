#!/usr/bin/env python3
"""The memory lines go out when memory is refused, not only every 10 s
(horizon-wine/source/runtime.c: runtime_note_refusal, runtime_memory_report_due,
log_flusher, runtime_report_memory).

A Mewgenics log: [MEMUSE], [FILEPAGE] and [CMEM] came every 10 s
with [PROGRESS], the last at 35 s with 1259 MB free; the game ran out before
the next, and the log said nothing of the memory at the shortage itself.
log_flusher was alive all along: its [BALANCE] lines went on.

The real log_flusher, wine_nx_runtime_trace and the functions between them run
on the host, a tick at a time (svcSleepThread hands the turn to the test). A
refusal -- [VAFAIL], [VA] out of address space, [HMAP] ... failed ... errno=12,
[FEXHEAP] (FEX's heap: a refused 10 MB went by unseen),
[FEXCODE] refused (FEX's code memory: Mewgenics stopped unseen;
not "[FEXCODE] declined", a larger buffer FEX asks for again at half)
-- has the memory lines written at the next tick, once a second at most while
refusals go on, and no more once they stop; other lines have none written.
Each mutant below must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='memory-report.', dir=os.environ.get('TMPDIR')))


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


def lines_from(text, first, last_head):
    """From the line starting first to the end of the function last_head."""
    start = text.index(first)
    body = function(text, last_head)
    return text[start:text.index(body, start) + len(body)]


fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
struct mallinfo;

/* The console's clock: ticks are nanoseconds, and only the flusher's sleep
 * moves them on, a tick at a time, when the test lets it. */
static u64 clock_ns = 1000000000ull;
static sem_t asleep, wake;
static u64 armGetSystemTick( void ) { return clock_ns; }
static u64 armTicksToNs( u64 ticks ) { return ticks; }
static void svcSleepThread( long long ns )
{
    sem_post( &asleep );
    sem_wait( &wake );
    clock_ns += (u64)ns;
}

/* What the flusher writes, line by line. */
static char written[4096][160];
static unsigned int written_count, memory_reports;
static pthread_mutex_t written_lock = PTHREAD_MUTEX_INITIALIZER;
static void log_line( const char *fmt, ... ) __attribute__((format(printf, 1, 2)));
static void log_line( const char *fmt, ... )
{
    va_list args;

    pthread_mutex_lock( &written_lock );
    assert( written_count < 4096 );
    va_start( args, fmt );
    vsnprintf( written[written_count++], sizeof(written[0]), fmt, args );
    va_end( args );
    pthread_mutex_unlock( &written_lock );
}
/* runtime_report_memory: [MEMUSE], [FILEPAGE], [CMEM]. */
static void runtime_report_memory( struct mallinfo *heap_out, unsigned long long *free_out )
{
    assert( !heap_out && !free_out );
    memory_reports++;
    log_line( "[MEMUSE] used_mb=1" );
}

/* Everything else the flusher does, as nothing. */
static FILE *log_file, *game_log_file;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static int log_flusher_quit;
static struct { size_t held, largest; unsigned int given, taken; } runtime_reserve;
static unsigned int interpreter_reports;
static void runtime_tick_std_streams( void ) {}
static void runtime_sync_auto_check( void ) {}
static void runtime_low_memory_check( void ) {}
static void runtime_low_memory_sample( void ) {}
static void runtime_report_interpreter( void ) { interpreter_reports++; }
static void runtime_alternate_clean( void ) {}
/* The watch file's marks (watch_rules.h, runtime.c log_flusher_at) as nothing,
 * and the flusher's bounded hold on log_mutex as one that always has it:
 * tests/check_watch_file.py runs those. */
#include "WATCH_RULES"
static void log_flusher_at( int phase ) { (void)phase; }
static int log_flusher_lock( void ) { pthread_mutex_lock( &log_mutex ); return 1; }
static size_t wine_nx_native_ballast_tick( unsigned int *given, unsigned int *taken, size_t *largest )
{ (void)given; (void)taken; (void)largest; return 0; }
int horizon_registry_flush( void ) { return 0; }
void wine_nx_thread_balance( void ) {}
void wine_nx_thread_name_self( const char *name ) { (void)name; }
void wine_nx_threads_report_ending( void ) {}
void wine_nx_sd_cache_flush( void ) {}
void wine_nx_sd_cache_tick( void ) {}
static int wine_mono_missing_line( const char *line ) { (void)line; return 0; }
static void runtime_wine_mono_missing( void ) {}
''' + lines_from(runtime, 'static int runtime_memory_refused;', 'static int runtime_memory_report_due(') + '\n' \
    + function(runtime, 'static void *log_flusher(') + '\n' \
    + function(runtime, 'void wine_nx_runtime_trace(') + r'''

/* Ticks of the flusher, each after line, if any, from the program. Between
 * calls the flusher is asleep. */
static unsigned int reports_over( unsigned int ticks, const char *line )
{
    unsigned int before = memory_reports, i;

    for (i = 0; i < ticks; i++)
    {
        if (line) wine_nx_runtime_trace( line );
        sem_post( &wake );     /* it wakes, makes its tick ... */
        sem_wait( &asleep );   /* ... and sleeps again */
    }
    return memory_reports - before;
}

int main( void )
{
    pthread_t flusher;
    unsigned int i, n;

    sem_init( &asleep, 0, 0 );
    sem_init( &wake, 0, 0 );
    assert( !pthread_create( &flusher, NULL, log_flusher, NULL ) );
    sem_wait( &asleep );

    /* Lines that are not refusals: nothing out of turn, 10 s long. */
    assert( !reports_over( 50, "[LIFECYCLE] exit tid=40 code=00000000" ) );
    assert( !reports_over( 5, "[HMAP] create_backing failed addr=0x43e7060000 size=0xa0000 prot=0x0 errno=16" ) );
    assert( !reports_over( 5, "[EXC] fault 3 to the program: tid=0028 code=0xc0000005" ) );
    /* A larger code buffer FEX asks for again at half. */
    assert( !reports_over( 5, "[FEXCODE] declined FEX 32768 KB of code memory (arena of 32768 KB, at backing, "
                              "result 0x559), FEX asks for half: no shortage yet; code reserve held" ) );
    /* Each kind of refusal: the memory lines at the next tick, after a line
     * that says why they are there. */
    {
        static const char *refusals[] = {
            "[VAFAIL] tid=002c base=0x43e7350000 size=0x10000 type=0x1000 prot=0x4 zero_bits=0 status=0xc0000017 count=1",
            "[VA] out of address space: 64 KB (type 0x1000) at 0x43e7350000 below 0x0",
            "[HMAP] create_backing failed addr=0x43e7060000 size=0xa0000 prot=0x0 errno=12",
            "[HMAP] commit reservation failed range=0x43e7350000/0x10000 prot=0x3 errno=12",
            "[FEXHEAP] FEX was refused 10240 KB (allocation), refusal 1; the memory lines follow",
            "[FEXCODE] refused FEX 16384 KB of code memory (arena of 16384 KB, at backing, result 0x559); code reserve off",
        };
        for (i = 0; i < 6; i++)
        {
            assert( !reports_over( 5, NULL ) );   /* a second apart */
            n = written_count;
            assert( reports_over( 1, refusals[i] ) == 1 );
            assert( !strncmp( written[n + 1], "[MEMSHORT] memory refused", 25 ) &&
                    !strncmp( written[n + 2], "[MEMUSE] ", 9 ) );
        }
    }
    /* Refusals at every tick for 10 s: once a second, not five times. */
    assert( !reports_over( 5, NULL ) );
    n = reports_over( 50, "[VAFAIL] tid=0038 base=0x43e73c0000 size=0x10000 type=0x1000 prot=0x4 status=0xc0000017" );
    assert( n >= 9 && n <= 11 );
    /* They stop: so do the lines out of turn, once the last is out. */
    reports_over( 5, NULL );
    assert( !reports_over( 50, NULL ) );
    printf( "memory lines: at the next tick after a refusal, %u in 10 s of refusals, none without\n", n );

    __atomic_store_n( &log_flusher_quit, 1, __ATOMIC_RELAXED );
    sem_post( &wake );
    pthread_join( flusher, NULL );
    assert( interpreter_reports );   /* the 10 s report went on as before */
    return 0;
}
'''
fixture = fixture.replace('WATCH_RULES', str(root / 'horizon-wine/source/watch_rules.h'))


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-pthread', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


result = run('original', fixture)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
mutants = {
    # the flusher writes the memory lines only every 10 s
    'the flusher never looks': ('        if (runtime_memory_report_due( armGetSystemTick() ))\n',
                                      '        if (0 && runtime_memory_report_due( armGetSystemTick() ))\n'),
    # the log's own lines not looked at
    'refusals unseen': ('    runtime_note_refusal( msg );\n', ''),
    # create_backing's refusal not one
    'a backing refused is no refusal': ('(!strncmp( line, "[HMAP]", 6 ) && strstr( line, " failed" ) && strstr( line, "errno=12" ))',
                                        '0'),
    # FEX's heap refused: no memory lines (a hang went by unseen)
    'FEX heap refusal unseen': ('           !strncmp( line, "[FEXHEAP]", 9 ) ||\n', ''),
    # FEX refused code memory: no memory lines (Mewgenics)
    'FEX code refusal unseen': ('           !strncmp( line, "[FEXCODE] refused", 17 ) ||\n', ''),
    # a buffer FEX halves and lives on counted a shortage
    'any FEX code line a refusal': ('           !strncmp( line, "[FEXCODE] refused", 17 ) ||\n',
                                    '           !strncmp( line, "[FEXCODE]", 9 ) ||\n'),
    # any [HMAP] failure, whatever errno
    'any mapping failure': ('strstr( line, " failed" ) && strstr( line, "errno=12" )', 'strstr( line, " failed" )'),
    # every refusal a report: the card flooded
    'no second between': ('    if (last && armTicksToNs( now - last ) < 1000000000ull) return 0;',
                          '    if (0 && last && armTicksToNs( now - last ) < 1000000000ull) return 0;'),
    # the refusal never cleared: lines every second for good
    'never cleared': ('__atomic_exchange_n( &runtime_memory_refused, 0, __ATOMIC_ACQUIRE )',
                      '__atomic_load_n( &runtime_memory_refused, __ATOMIC_ACQUIRE )'),
    # no line says why the memory lines are there
    'no reason given': ('            log_line( "[MEMSHORT] memory refused (%u lines so far): what holds it now",\n'
                        '                      __atomic_load_n( &runtime_memory_refusals, __ATOMIC_RELAXED ) );\n', ''),
}
for name, (old, new) in mutants.items():
    assert fixture.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('(', '').replace(')', ''), fixture.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# The 10 s report and the one out of turn are the same lines: [MEMUSE] and,
# beside it, [FILEPAGE] and [CMEM].
memory = function(runtime, 'static void runtime_report_memory(')
for need in ('struct mallinfo heap = mallinfo();', 'log_line( "[MEMUSE] used_mb=%llu',
             'if (horizon_file_pages_report( pages, sizeof(pages) )) log_line( "%s", pages );',
             'if (horizon_cmem_report( pages, sizeof(pages) )) log_line( "%s", pages );',
             'runtime_cmem_memory_keep();', 'if (heap_out) *heap_out = heap;', 'if (free_out) *free_out = heap_free;'):
    assert need in memory, need
interpreter = function(runtime, 'static void runtime_report_interpreter(')
assert 'runtime_report_memory( &heap, &heap_free );' in interpreter and '[MEMUSE]' not in interpreter
assert interpreter.index('runtime_report_memory( &heap, &heap_free );') < interpreter.index('log_line( "[PROGRESS]')
assert 'python3 "$root/horizon-wine/tests/check_memory_report.py"' in console
print(f'Memory report check passed; scratch in {work}')
