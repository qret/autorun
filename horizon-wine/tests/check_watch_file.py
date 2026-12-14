#!/usr/bin/env python3
"""The watch file (horizon-wine/source/watch_rules.h, watch_file.c; runtime.c:
"The watch file", log_flusher_lock, stall_watch; sd_cache.c sd_cache_lock;
thread_profile.c, the watch file's report).

Fallout 4's logs end with neither [STALL] nor the next
[PROGRESS] though the game was seen to hang: log_flusher writes to the card
holding log_mutex, and every other line, [STALL] among them, is dropped after
50 ms when it does not come back -- a log that looks like a console that
stopped. The watch file is written past newlib, the SD cache and log_mutex,
so it goes on when the log cannot, and says which lock stood.

1. tests/watch_rules.c runs the rules on the host: the ring of 64 records, a
   record's line, who holds a lock and since when, the flusher's wait, when
   the watch says more. Each mutant of the header must fail it.
2. The real log_flusher_lock runs on the host against a log_mutex held for
   good: it gives up within its bound each pass, counts it, and has the lock
   once it is free. Mutants: waiting for good (the hang), not counting, not
   noting the holder.
3. The real watch section of runtime.c runs on the host over a file in memory:
   records every 5 s, the flusher stuck behind a log_mutex another thread
   holds -- "L" once, the report of the threads in its area and "R" -- the
   ring going round past an hour, nothing said through the log meanwhile, no
   report after a crash, "E" at the end. Mutants must fail it.
4. The gate on the sources: the file is written on an FS session of its own
   with fsFileWrite, never through newlib, the SD cache, log_mutex, the log or
   the heap; the flusher's hold is bounded; the stall watch writes its record
   before anything that can wait, and the report of where the threads stand
   before the log's when a lock or the flusher stands; the switch, the build
   and the test run.
5. Naming an address in a report of where threads stand: the real
   wine_nx_image_at_try (virtual.c) and thread_profile.c's name_address run
   on the host while another thread holds virtual_mutex for good -- the bare
   address, counted, at once (QueensDomain: the watch waited
   there for good). Mutants must fail it.

The scratch folders are left in a new temporary directory, named at the end."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'watch_rules.h').read_text()
watch_c = (source / 'watch_file.c').read_text()
runtime = (source / 'runtime.c').read_text(encoding='utf-8')
sd_cache = (source / 'sd_cache.c').read_text()
profile = (source / 'thread_profile.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
virtual = (root / 'dlls/ntdll/unix/virtual.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text(encoding='utf-8')
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
test = (root / 'horizon-wine/tests/watch_rules.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='watch-file.', dir=os.environ.get('TMPDIR')))
FLAGS = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-pthread']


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
    start = text.index(first)
    body = function(text, last_head)
    return text[start:text.index(body, start) + len(body)]


def build_and_run(name, files, args=(), timeout=60):
    tree = work / name
    tree.mkdir()
    for file, text in files.items():
        (tree / file).write_text(text)
    built = subprocess.run([cc] + FLAGS + [f'-I{tree}', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')] + list(args), capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


def check_mutants(kind, text, mutants, runner):
    """Each mutant built and run side by side, CHECK_JOBS at once."""
    for name, (old, _) in mutants.items():
        assert text.count(old) == 1, f'{kind}: {name}: {text.count(old)} matches'
    with ThreadPoolExecutor(max_workers=int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 2)) as pool:
        results = list(pool.map(lambda item: runner(item[0], text.replace(*item[1])), mutants.items()))
    for name, result in zip(mutants, results):
        assert result.returncode != 0, f'{kind}: mutant survived: {name}'
        print(f'mutant fails as it should ({kind}): {name}')


# ---- 1. The rules --------------------------------------------------------
def run_rules(name, text):
    return build_and_run('rules-' + re.sub(r'\W+', '-', name), {'watch_rules.h': text, 'test.c': test})


result = run_rules('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
check_mutants('rules', header, {
    'the ring one record longer': ('(seq % WATCH_RECORDS)', '(seq % (WATCH_RECORDS + 1))'),
    'a record not padded': ("    memset( out + len, ' ', size - 1 - len );\n", ''),
    'no newline at the end': ("    out[size - 1] = '\\n';\n", "    out[size - 1] = ' ';\n"),
    'the waiters bit taken for the owner': ('return word & ~WATCH_MUTEX_WAITERS;', 'return word;'),
    'an old note believed': ('noted_tick > h->other && ', ''),
    'a note from the future believed': (' && noted_tick <= now', ''),
    'no owner, still held': ('    if (!owner) return now;\n', ''),
    'the wait restarted at every miss': ('if (!f->waiting_since) f->waiting_since', 'f->waiting_since'),
    'the late flusher said at every look': ('if (!s->late) say |= WATCH_SAY_FLUSH_LATE;', 'say |= WATCH_SAY_FLUSH_LATE;'),
    'a report at every look': ('if (!s->stuck || now_s - s->reported_s >= WATCH_REPORT_AGAIN_S)', 'if (1)'),
    'the report never again': (' || now_s - s->reported_s >= WATCH_REPORT_AGAIN_S', ''),
    'a held log_mutex not reported': (' || log_held_s > WATCH_STUCK_S', ' || (log_held_s && 0)'),
    'ten seconds taken for over ten': ('if (flusher_s > WATCH_STUCK_S', 'if (flusher_s >= WATCH_STUCK_S'),
    'a long line not cut': ('    return (size_t)len >= size ? (int)size - 1 : len;', '    return len;'),
    'waiters not said': ('l->waiters ? "!" : ""', '""'),
    'the new locks not said': ('    for (i = 0; i < WATCH_LOCKS; i++)\n    {\n        const struct watch_lock_view *l',
                               '    for (i = 0; i < 3; i++)\n    {\n        const struct watch_lock_view *l'),
    'a page back read forward': ('    if (page & (1ll << 20)) page -= 1ll << 21;', ''),
    'the page not its own': ('    return (pc & ~0xfffull) +', '    return pc +'),
    'any register taken for x0': ("    if ((adrp & 0x9f00001fu) != 0x90000000u) return 0;",
                                  "    if ((adrp & 0x9f000000u) != 0x90000000u) return 0;"),
    'add from another register': ("    if ((add & 0xffc003ffu) != 0x91000000u) return 0;",
                                  "    if ((add & 0xffc0001fu) != 0x91000000u) return 0;"),
    'a lock standing at its first look': ('if (waited[i] && waited[i] == s->waited[i]) standing = 1;',
                                          'if (waited[i]) standing = 1;'),
    'a lock that moves taken for one that stands': ('if (waited[i] && waited[i] == s->waited[i]) standing = 1;',
                                                    'if (waited[i] && s->waited[i]) standing = 1;'),
    'the look before not kept': ('        s->waited[i] = waited[i];\n', ''),
    'the flusher\'s step not counted': ('int i, standing = flusher && phase_s >= WATCH_PHASE_STUCK_S;',
                                        'int i, standing = flusher && phase_s >= ~0u;'),
    'five seconds taken for over five': ('standing = flusher && phase_s >= WATCH_PHASE_STUCK_S;',
                                         'standing = flusher && phase_s > WATCH_PHASE_STUCK_S;'),
}, run_rules)


# ---- 2. The flusher's hold on log_mutex ------------------------------------
LOCK_TEST = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "watch_rules.h"
typedef uint64_t u64;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct watch_flush log_flusher_wait;
static unsigned int notes;
static u64 armGetSystemTick( void )
{
    struct timespec t;

    clock_gettime( CLOCK_MONOTONIC, &t );
    return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec;
}
static void svcSleepThread( long long ns ) { if (ns > 0) usleep( (useconds_t)(ns / 1000) ); }
static __attribute__((unused)) void log_mutex_note( void ) { notes++; }
''' + function(runtime, 'static int log_flusher_lock( void )') + r'''
static void *holder( void *arg )
{
    (void)arg;
    pthread_mutex_lock( &log_mutex );   /* a write to the card that does not come back */
    pause();
    return NULL;
}
static void on_alarm( int sig )
{
    static const char text[] = "HUNG: the flusher waited for log_mutex for good\n";

    (void)sig;
    if (write( 1, text, sizeof(text) - 1 )) {}
    _exit( 2 );
}
int main( void )
{
    pthread_t t;
    u64 start;
    int i;

    signal( SIGALRM, on_alarm );
    alarm( 5 );
    assert( log_flusher_lock() == 1 && notes == 1 && !log_flusher_wait.waiting_since );
    pthread_mutex_unlock( &log_mutex );
    pthread_create( &t, NULL, holder, NULL );
    usleep( 50000 );
    for (i = 0; i < 3; i++)
    {
        start = armGetSystemTick();
        assert( log_flusher_lock() == 0 );
        assert( armGetSystemTick() - start < 1000000000ull );   /* about 50 ms, never for good */
    }
    assert( log_flusher_wait.waiting_since && log_flusher_wait.skipped == 3 && notes == 1 );
    printf( "the flusher's hold on log_mutex: given up 3 times while another holds it, counted\n" );
    return 0;
}
'''


def run_lock(name, text):
    return build_and_run('lock-' + re.sub(r'\W+', '-', name), {'watch_rules.h': header, 'test.c': text})


lock_test = LOCK_TEST
result = run_lock('original', lock_test)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
check_mutants('flusher lock', lock_test, {
    'waiting for good': ('        if (!pthread_mutex_trylock( &log_mutex )) taken = 1;',
                                         '        if (!pthread_mutex_lock( &log_mutex )) taken = 1;'),
    'the misses not counted': ('    watch_flush_result( &log_flusher_wait, taken, armGetSystemTick() );\n', ''),
    'the holder not noted': ('    if (taken) log_mutex_note();\n', ''),
}, run_lock)


# ---- 3. The watch section of runtime.c over a file in memory ---------------
section = lines_from(runtime, 'static int runtime_watch_on = 1;', 'static void runtime_watch_end( void )')
WATCH_TEST = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "watch_rules.h"
typedef uint64_t u64;
#define WINE_NX_RUNTIME_BUILD "test-build"
#define S 1000000000ull   /* ticks are nanoseconds here */

/* The clock, the threads and the locks, as the test sets them. */
static u64 now;
static u64 armGetSystemTick( void ) { return now; }
static u64 armTicksToNs( u64 ticks ) { return ticks; }
static unsigned int threadGetCurHandle( void ) { return 0x77; }   /* the stall watch */
static struct { int type; unsigned int normal; } log_mutex;
static unsigned int log_mutex_noted_owner, log_flusher_handle = 0x11, log_lines_dropped;
static u64 log_mutex_noted_tick, log_flusher_beat, log_flusher_phase_tick;
static int log_flusher_phase, log_flusher_running = 1;
static struct watch_flush log_flusher_wait;
static volatile int runtime_crash_pending, wine_nx_quit_requested;
static unsigned int sd_word, map_word, heap_word, obj_word;
/* The heap's lock read from newlib's code; virtmemLock's not, as when the
 * code is not as expected: the record leaves it out. */
static const unsigned int *runtime_watch_heap_word, *runtime_watch_vm_word;
static int locks_noted;
static void runtime_watch_locks_note( void ) { runtime_watch_heap_word = &heap_word; locks_noted = 1; }
static unsigned int horizon_server_objects_mutex_word( void ) { return obj_word; }
static int named;
static void wine_nx_thread_name_self( const char *name ) { assert( !strcmp( name, "watch" ) ); named = 1; }
static unsigned int wine_nx_threads_named_list( unsigned int *handles, unsigned int max )
{
    assert( max >= 1 );
    handles[0] = 0x33;   /* compression's thread */
    return 1;
}
static void wine_nx_sd_cache_holder( unsigned int *word, unsigned int *noted, unsigned long long *noted_tick )
{
    *word = sd_word;
    *noted = 0;
    *noted_tick = 0;
}
static unsigned int horizon_mapping_mutex_word( void ) { return map_word; }
static int wine_nx_thread_describe( unsigned int handle, char *buf, size_t size )
{
    if (handle != 0x99 && handle != 0x55 && handle != 0x33) return 0;
    snprintf( buf, size, handle == 0x99 ? "48w" : handle == 0x55 ? "12w" : "cmem" );
    return 1;
}
static unsigned int wine_nx_threads_list( unsigned int *handles, unsigned int max )
{
    assert( max >= 2 );
    handles[0] = 0x55;
    handles[1] = 0x99;
    return 2;
}
static int paused;
static int wine_nx_threads_pause_begin( void ) { paused = 1; return 1; }
static void wine_nx_threads_pause_end( void ) { paused = 0; }
static int wine_nx_thread_where_brief( unsigned int handle, char *buf, size_t size )
{
    assert( paused );
    snprintf( buf, size, "pc=rt+%#x lr=rt+%#x", handle * 16, handle * 16 + 4 );
    return 1;
}

/* The log: only open_game_log's thread may say anything, never the watch. */
static int watch_thread;
static unsigned int lines;
static void log_line( const char *fmt, ... )
{
    assert( !watch_thread );
    (void)fmt;
    lines++;
}

/* The file, in memory. */
static char file[WATCH_FILE_SIZE];
static int opened, closed, writes;
static int wine_nx_watch_file_open( const char *path )
{
    assert( !strcmp( path, "sdmc:/switch/wine/logs/Fallout4.watch.txt" ) );
    memset( file, '?', sizeof(file) );
    opened = 1;
    return 0;
}
static int wine_nx_watch_file_write( unsigned int offset, const void *data, unsigned int size )
{
    assert( opened && !closed && offset + size <= WATCH_FILE_SIZE );
    assert( offset >= WATCH_RING_SIZE ? offset == WATCH_RING_SIZE && size == WATCH_DUMP_SIZE
                                      : offset % WATCH_RECORD_SIZE == 0 && size == WATCH_RECORD_SIZE );
    memcpy( file + offset, data, size );
    writes++;
    return 0;
}
static void wine_nx_watch_file_close( void ) { closed = 1; }
''' + section + r'''

/* The records a reader finds: by number, the last one, and how many of a kind. */
static unsigned long long last_seq( char *last_kind, char *last_line, size_t size )
{
    unsigned long long best = 0;
    unsigned int i;
    int any = 0;

    for (i = 0; i < WATCH_RECORDS; i++)
    {
        char r[WATCH_RECORD_SIZE + 1];   /* a record has no 0 of its own */
        unsigned long long seq;
        char kind;
        unsigned int t;

        memcpy( r, file + i * WATCH_RECORD_SIZE, WATCH_RECORD_SIZE );
        r[WATCH_RECORD_SIZE] = 0;
        if (r[0] == '?') continue;   /* not written yet */
        assert( r[WATCH_RECORD_SIZE - 1] == '\n' );
        assert( sscanf( r, "#%llu t=%u %c", &seq, &t, &kind ) == 3 );
        assert( watch_record_offset( seq ) == i * WATCH_RECORD_SIZE );
        if (!any || seq > best)
        {
            best = seq;
            *last_kind = kind;
            snprintf( last_line, size, "%.*s", (int)(strchr( r, '\n' ) - r), r );
        }
        any = 1;
    }
    assert( any );
    return best;
}

/* The report's area, which has no 0 at its end. */
static int in_report( const char *text )
{
    return memmem( file + WATCH_RING_SIZE, WATCH_DUMP_SIZE, text, strlen( text ) ) != NULL;
}

static void look( unsigned int t, unsigned int frames )
{
    now = t * S;
    runtime_watch_look( frames, 0 );
}

int main( void )
{
    char kind, line[WATCH_RECORD_SIZE], *report = file + WATCH_RING_SIZE;
    unsigned int t, frames = 0, reports = 0, lates = 0;
    unsigned long long seq;

    runtime_watch_begin();
    assert( named );
    /* The stall watch looks before the game's log is open: nothing yet. */
    now = 50 * S;
    runtime_watch_look( 0, 0 );
    runtime_watch_event( 'T', "early" );
    assert( !writes );
    now = 100 * S;
    runtime_watch_open( "sdmc:/switch/wine/logs/Fallout4.log" );
    assert( opened && lines == 1 && locks_noted );
    seq = last_seq( &kind, line, sizeof(line) );
    assert( seq == 0 && kind == 'S' && strstr( line, "watch file of sdmc:/switch/wine/logs/Fallout4.log" ) );
    watch_thread = 1;

    /* All well for a minute: a record a look, the flusher just round. */
    for (t = 105; t <= 160; t += 5)
    {
        log_flusher_beat = t * S - S / 5;
        look( t, frames += 300 );
    }
    seq = last_seq( &kind, line, sizeof(line) );
    printf( "%s\n", line );
    assert( seq == 12 && kind == 'W' && strstr( line, " t=60 " ) &&
            strstr( line, " log=free sd=free map=free heap=free obj=free" ) && !strstr( line, " vm=" ) );
    assert( strstr( line, " flusher=200ms/asleep " ) );

    /* At 161 s thread 48w takes log_mutex for an urgent line and its write
     * to the card does not come back; the flusher waits for it from 162 s
     * and goes round no more; frames stop at 163 s. */
    log_mutex.normal = 0x99 | WATCH_MUTEX_WAITERS;
    log_mutex_noted_owner = 0x99;
    log_mutex_noted_tick = 161 * S;
    log_flusher_beat = 162 * S;
    log_flusher_phase = WATCH_PHASE_LOG_LOCK;
    log_flusher_wait.waiting_since = 162 * S;
    sd_word = 0x55;
    heap_word = 0x33 | WATCH_MUTEX_WAITERS;   /* compression holds the heap, others wait */
    obj_word = 0x99;
    for (t = 165; t <= 165 + 3600; t += 5)
    {
        unsigned long long before = last_seq( &kind, line, sizeof(line) );

        log_flusher_wait.skipped += 25;
        look( t, frames );
        for (seq = before + 1; seq <= last_seq( &kind, line, sizeof(line) ); seq++)
        {
            const char *r = file + watch_record_offset( seq );

            if (memmem( r, WATCH_RECORD_SIZE, " L ", 3 )) lates++;
            if (memmem( r, WATCH_RECORD_SIZE, " R ", 3 )) reports++;
        }
        if (t == 175)
        {
            /* 13 s without the flusher, log_mutex 14 s with 48w: the report. */
            printf( "%.*s", (int)(strchr( report, '\n' ) - report + 1), report );
            assert( in_report( " R " ) && in_report( "log=48w/14s!" ) && in_report( "sd=12w/" ) );
            assert( in_report( "\n12w pc=rt+0x550 lr=rt+0x554" ) && in_report( "\n48w pc=rt+0x990" ) &&
                    in_report( "\nflusher pc=rt+0x110" ) && in_report( "\ncmem pc=rt+0x330" ) );
            assert( in_report( " heap=cmem/" ) && in_report( "! obj=48w/" ) );
            /* The holders first, then the flusher: a report cut short keeps them. */
            assert( (char *)memmem( report, WATCH_DUMP_SIZE, "\ncmem pc", 8 ) <
                    (char *)memmem( report, WATCH_DUMP_SIZE, "\nflusher pc", 11 ) );
            assert( report[WATCH_DUMP_SIZE - 1] == '\n' && !memchr( report, 0, WATCH_DUMP_SIZE ) );
        }
    }
    seq = last_seq( &kind, line, sizeof(line) );
    printf( "%s\n", line );
    /* The ring went round some 11 times, the last record the newest look. */
    assert( seq > 10 * WATCH_RECORDS && kind == 'W' && strstr( line, " log=48w/3604s!" ) );
    assert( strstr( line, " flusher=3603000ms/log-lock " ) && strstr( line, " logwait=3603 " ) );
    assert( lates == 1 && reports >= 60 && reports <= 62 );

    /* QueensDomain: the card back and every lock free; then the
     * main thread (12w) holds mapping_mutex with others waiting and the
     * flusher goes into its 10 s work, both short of the minute's report.
     * The first look says nothing yet; the second sees the same holder
     * waited for again, and the report goes before the [STALL] report of the
     * log, which waits for locks of its own -- once a look. */
    log_mutex.normal = 0;
    sd_word = heap_word = obj_word = 0;
    log_flusher_wait.waiting_since = 0;
    log_flusher_phase = WATCH_PHASE_ASLEEP;
    log_flusher_beat = log_flusher_phase_tick = 3769 * S;
    look( 3770, frames );
    map_word = 0x55 | WATCH_MUTEX_WAITERS;
    /* Its pass began at 3770 s, the step at 3771 s: 5 s into the pass, 4 in the step. */
    log_flusher_phase = WATCH_PHASE_TEN_S;
    log_flusher_beat = 3770 * S;
    log_flusher_phase_tick = 3771 * S;
    report[0] = '-';
    look( 3775, frames );
    runtime_watch_before_stall();
    assert( report[0] == '-' );
    /* The flusher on to its next step, not 5 s in it: the lock alone says it. */
    log_flusher_phase = WATCH_PHASE_REGISTRY;
    log_flusher_phase_tick = 3776 * S;
    look( 3780, frames );
    seq = last_seq( &kind, line, sizeof(line) );
    assert( kind == 'W' && report[0] == '-' );
    runtime_watch_before_stall();
    printf( "%.*s", (int)(strchr( report, '\n' ) - report + 1), report );
    assert( report[0] == '#' && in_report( " map=12w/" ) && in_report( "\n12w pc=rt+0x550" ) &&
            in_report( " flusher=10000ms/registry " ) );
    assert( last_seq( &kind, line, sizeof(line) ) == seq + 1 && kind == 'R' && strstr( line, "before [STALL]" ) );
    report[0] = '-';
    runtime_watch_before_stall();
    assert( report[0] == '-' && last_seq( &kind, line, sizeof(line) ) == seq + 1 );
    /* The flusher alone, five seconds into one step. */
    map_word = 0;
    log_flusher_beat = log_flusher_phase_tick = 3782 * S;
    look( 3785, frames );
    runtime_watch_before_stall();
    assert( report[0] == '-' );
    look( 3790, frames );
    runtime_watch_before_stall();
    assert( report[0] == '#' && in_report( " flusher=8000ms/registry " ) && in_report( " map=free " ) );
    printf( "the report before [STALL]'s: a lock waited for at two looks, the flusher 5 s in one step\n" );

    /* A crash: records go on, the threads are not paused for a report. */
    runtime_crash_pending = 1;
    report[0] = '-';
    for (t = 3800; t <= 4000; t += 5) look( t, frames );
    assert( report[0] == '-' );
    seq = last_seq( &kind, line, sizeof(line) );
    assert( strstr( line, " t=3900 " ) );

    /* Into the log's [STALL] report, which waits for locks of its own. */
    runtime_watch_event( 'T', "into the [STALL] report of the log (no frame)" );
    assert( last_seq( &kind, line, sizeof(line) ) == seq + 1 && kind == 'T' );

    /* The end. */
    runtime_watch_end();
    assert( last_seq( &kind, line, sizeof(line) ) == seq + 2 && kind == 'E' && closed );
    printf( "watch file: %d writes, the ring round past an hour, 'L' once, the report %u times, "
            "nothing through the log\n", writes, reports );
    return 0;
}
'''


def run_watch(name, text):
    return build_and_run('watch-' + re.sub(r'\W+', '-', name), {'watch_rules.h': header, 'test.c': text})


watch_test = WATCH_TEST
result = run_watch('original', watch_test)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
check_mutants('watch section', watch_test, {
    'the report over the records': ('wine_nx_watch_file_write( WATCH_RING_SIZE, out,', 'wine_nx_watch_file_write( 0, out,'),
    'no report while the log stands': ('        runtime_watch_report();\n', '        (void)runtime_watch_report;\n'),
    'a report after a crash': ("(say & WATCH_SAY_REPORT) && !__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) &&",
                               "(say & WATCH_SAY_REPORT) &&"),
    'the late flusher not said': ('    if (say & WATCH_SAY_FLUSH_LATE)\n', '    if (0)\n'),
    'a look before the file is open': ('    if (!__atomic_load_n( &runtime_watch_ready, __ATOMIC_ACQUIRE )) return;\n'
                                       '    runtime_watch_take(', '    runtime_watch_take('),
    'the flusher taken for log_mutex\'s holder': ('runtime_watch_lock( 0, "log", __atomic_load_n( &log_mutex.normal',
                                                  'runtime_watch_lock( 0, "log", log_flusher_handle + 0 * __atomic_load_n( &log_mutex.normal'),
    'the watch says it in the log': ('    runtime_watch_put( \'W\', NULL );\n',
                                     '    runtime_watch_put( \'W\', NULL );\n    log_line( "[WATCH]" );\n'),
    'no end said': ('    runtime_watch_put( \'E\', "the watch ends" );\n', ''),
    'no report before [STALL]\'s': ('    if (!__atomic_load_n( &runtime_watch_ready, __ATOMIC_ACQUIRE ) || !runtime_watch_standing ||',
                                    '    if (1 ||'),
    'the report twice a look': ('|| !runtime_watch_standing ||\n        runtime_watch_reported)',
                                '|| !runtime_watch_standing)'),
    'the waiters of a lock not noted': ('    runtime_watch_waited[i] = view->waiters ? watch_mutex_owner( word ) : 0;\n', ''),
    'the step timed from the pass': ('__atomic_load_n( &log_flusher_phase_tick,', '__atomic_load_n( &log_flusher_beat,'),
}, run_watch)


# ---- 4. The gate on the sources ---------------------------------------------
def no_float(text, where):
    for fmt in re.findall(r'"(?:[^"\\]|\\.)*"', text):
        assert not re.search(r'%[-+ #0-9.]*l?[fFeEgGaA]', fmt), f'{where}: a double formatted: {fmt}'


def code(text):
    """The text without its comments: they name what the code must not use."""
    return re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)


def gate(watch_c, runtime):
    """Every rule of the sources; an AssertionError names the one broken."""
    section = lines_from(runtime, 'static int runtime_watch_on = 1;', 'static void runtime_watch_end( void )')
    # The file: its own session, fsFileWrite in place; TLS and the IPC wrappers' mark.
    for banned in (r'stdio\.h', r'\bfopen\b', r'\bfwrite\b', r'\bfprintf\b', r'\bfflush\b', r'\bwrite\(',
                   'sd_cache', 'log_mutex', 'pthread', 'malloc', 'log_line', 'wine_nx_runtime_trace'):
        assert not re.search(banned, code(watch_c)), f'watch_file.c: {banned}'
    assert 'serviceClone( fsGetServiceSession(), &watch_session )' in watch_c
    assert 'isolated.s.session = watch_session.session;' in watch_c and 'isolated.s.own_handle = 0;' in watch_c
    assert 'fsFsOpenFile( &isolated,' in watch_c and 'fsFsCreateFile( &isolated,' in watch_c
    for head in ('int wine_nx_watch_file_open(', 'int wine_nx_watch_file_write(', 'void wine_nx_watch_file_close('):
        body = function(watch_c, head)
        assert body.count('memcpy( ipc, armGetTls(), sizeof(ipc) );') == 1, head
        assert body.count('memcpy( armGetTls(), ipc, sizeof(ipc) );') == 1, head
        assert body.count('wine_nx_file_pages_io++;') == 1 and body.count('wine_nx_file_pages_io--;') == 1, head
        assert body.index('wine_nx_file_pages_io++;') < body.index('fsFile') < body.rindex('wine_nx_file_pages_io--;'), head
    write = function(watch_c, 'int wine_nx_watch_file_write(')
    assert 'fsFileWrite( &watch_handle, offset, data, size, FsWriteOption_Flush )' in write
    assert 'fsFileSetSize( &watch_handle, WATCH_FILE_SIZE )' in watch_c

    # The runtime's watch: words and counters, the file; no log, lock, card or heap.
    for name in re.findall(r'^static \w+ (runtime_watch_\w+)\(', section, re.M):
        if name == 'runtime_watch_open':
            continue   # open_game_log's thread, before the watch may write
        body = code(function(section, f' {name}('))
        for banned in ('log_line', 'wine_nx_runtime_trace', 'fprintf', 'fwrite', 'fflush', 'fopen', r'pthread_mutex_\w+',
                       'log_lock_bounded', 'wine_nx_sd_cache_flush', 'wine_nx_sd_cache_idle', 'malloc', 'stall_dump',
                       'wine_nx_threads_report_stalled'):
            assert not re.search(r'\b' + banned + r'\b', body), f'{name}: {banned}'
        no_float(body, name)
    no_float(header, 'watch_rules.h')
    assert 'malloc' not in header
    for name in ('wine_nx_thread_describe(', 'wine_nx_threads_list(', 'wine_nx_threads_pause_begin(',
                 'wine_nx_thread_where_brief('):
        body = code(function(profile, 'int ' + name if name != 'wine_nx_threads_list(' else 'unsigned int ' + name))
        for banned in ('pthread_mutex_lock', 'registry_mutex', 'wine_nx_runtime_trace', 'name_address', 'malloc'):
            assert banned not in body, f'{name}: {banned}'
    assert 'pthread_mutex_trylock( &profile_mutex )' in function(profile, 'int wine_nx_threads_pause_begin(')

    # A thread waiting for a lock says which and who has it: the
    # word's address from x1 of svcArbitrateLock (x0, the mutex, for a
    # condition variable), its frames read while it stands, the runtime's own
    # threads and the ended ones by name, every lock the record names noted.
    brief = function(profile, 'int wine_nx_thread_where_brief(')
    arbitrate = brief.index('if (ctx.pc.x - (uintptr_t)&__real_svcArbitrateLock < 8)')
    assert brief.index('word = ctx.cpu_gprs[1].x;', arbitrate) < brief.index('__real_svcWaitProcessWideKeyAtomic')
    assert 'word = ctx.cpu_gprs[0].x;' in brief[brief.index('__real_svcWaitProcessWideKeyAtomic'):]
    assert brief.index('walk_callers( &ctx, callers )') < brief.index('ThreadActivity_Runnable')
    assert 'readable_size( word, 4, &info )' in brief and 'lock_named( word )' in brief
    assert 'thread_named( handle )' in function(profile, 'int wine_nx_thread_describe(')
    assert 'thread_name_ended( handle,' in function(profile, 'void wine_nx_thread_unregister(')
    for body, name in ((function(horizon, 'static void cmem_worker('), '"cmem"'),
                       (function(horizon, 'static void cmem_helper('), '"cmem-helper"'),
                       (function(horizon, 'static void *horizon_sock_poller_thread('), '"sock-poller"'),
                       (function(sd_cache, 'static void *sd_ahead_main('), '"sd-ahead"'),
                       (function(runtime, 'static void *log_flusher('), '"flusher"'),
                       (function(runtime, 'static void crash_watch('), '"crash-watch"')):
        assert f'wine_nx_thread_name_self( {name} );' in body, name
    noted = function(runtime, 'static void runtime_watch_locks_note(')
    for name in ('"log"', '"sd"', '"heap"', '"vm"'):
        assert name + ' );' in noted, name
    assert 'horizon_locks_note();' in noted and 'runtime_watch_locks_note();' in section
    for name in ('"map"', '"obj"', '"file-pages"'):
        assert name + ' );' in function(horizon, 'void horizon_locks_note(')

    # The holders: the mutex words, and the notes right after taking.
    assert 'return __atomic_load_n( &mapping_mutex.normal, __ATOMIC_RELAXED );' in \
        function(horizon, 'unsigned int horizon_mapping_mutex_word( void )')
    # Every take of sd_cache_mutex goes through the counted lock (sd_lock_counted,
    # sd_trylock_counted), which notes the holder in sd_lock_taken once it has it.
    taken = function(sd_cache, 'static inline void sd_lock_taken( const char *func, unsigned int line )')
    assert 'sd_cache_held_note();' in taken
    counted = function(sd_cache, 'static inline int sd_lock_counted( pthread_mutex_t *mutex, const char *func, unsigned int line )')
    assert counted.index('(pthread_mutex_lock)( mutex )') < counted.index('sd_lock_taken( func, line );')
    trylocked = function(sd_cache, 'static inline int sd_trylock_counted( pthread_mutex_t *mutex, const char *func, unsigned int line )')
    assert 'if (!ret && mutex == &sd_cache_mutex) sd_lock_taken( func, line );' in trylocked
    assert '#define pthread_mutex_lock( mutex ) sd_lock_counted( mutex, __func__, __LINE__ )' in sd_cache
    assert '*word = __atomic_load_n( &sd_cache_mutex.normal, __ATOMIC_RELAXED );' in sd_cache
    line = function(runtime, 'static void log_line( const char *fmt, ... )')
    assert line.index('log_lock_bounded()') < line.index('log_mutex_note();') < line.index('fwrite( line, 1, len, log_file );')

    # The flusher: log_mutex only within its bound; where it is, at each step.
    flusher = function(runtime, 'static void *log_flusher( void *arg )')
    assert 'pthread_mutex_lock( &log_mutex )' not in code(flusher)
    assert 'if (log_flusher_lock())' in flusher
    steps = ['ASLEEP', 'STREAMS', 'MEMORY', 'TEN_S', 'REGISTRY', 'BALANCE', 'LOG_LOCK', 'LOG_FLUSH', 'SD_FLUSH']
    at = [flusher.index(f'log_flusher_at( WATCH_PHASE_{step} );') for step in steps]
    assert at == sorted(at), 'the flusher marks its steps out of order'
    assert flusher.index('log_flusher_at( WATCH_PHASE_LOG_FLUSH );') < flusher.index('fflush( log_file );')

    # The stall watch: the record first, before the report that can wait, and
    # whatever a crash skips; said before each [STALL] report; the end last.
    stall = function(runtime, 'static void stall_watch( void *arg )')
    look_at = stall.index('runtime_watch_look( frames, quiet * 5 );')
    assert stall.index('last_frames = frames;') < look_at < \
        stall.index('if (__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) || wine_nx_quit_requested) continue;')
    assert look_at < stall.index('stall_dump();')
    parts = stall.split('stall_dump();')
    assert len(parts) == 3 and all("runtime_watch_event( 'T'," in p[p.rindex('log_line('):] for p in parts[:2])
    # The report of where the threads stand before the log's, which can wait (QueensDomain).
    assert all('runtime_watch_before_stall();' in p[p.rindex('if ('):p.rindex('log_line(')] for p in parts[:2])
    at = function(runtime, 'static void log_flusher_at( int phase )')
    assert '__atomic_store_n( &log_flusher_phase_tick, now, __ATOMIC_RELAXED );' in at
    assert at.index('if (phase == WATCH_PHASE_ASLEEP)') < at.index('__atomic_store_n( &log_flusher_phase, phase')
    assert stall.index('runtime_watch_begin();') < stall.index('while (')
    assert stall.rstrip().endswith('runtime_watch_end();\n}')

    # Where the file is: beside the game's log, its name; the switch, before it.
    game_log = function(runtime, 'static void open_game_log( const char *target )')
    assert game_log.rstrip().endswith('runtime_watch_open( path );\n}')
    open_ = function(runtime, 'static void runtime_watch_open( const char *log_path )')
    assert 'snprintf( path, sizeof(path), "%.*s.watch.txt", (int)(len - 4), log_path );' in open_
    assert open_.index('runtime_watch_put( \'S\', note );') < \
        open_.index('__atomic_store_n( &runtime_watch_ready, 1, __ATOMIC_RELEASE );')
    marker = runtime.index('"%.*sno-watch-file.txt"')
    assert 'runtime_watch_on = 0;' in runtime[marker:marker + 300]
    assert marker < runtime.index('    open_game_log( target );\n')
    assert 'static int runtime_watch_on = 1;' in runtime


gate(watch_c, runtime)
write_call = 'rc = fsFileWrite( &watch_handle, offset, data, size, FsWriteOption_Flush );'
gate_mutants = {
    'the file through newlib': ('watch_c', write_call, 'rc = fwrite( data, 1, size, stdout ) == size ? 0 : 1;'),
    'the file through the SD cache': ('watch_c', write_call, write_call + ' wine_nx_sd_cache_flush();'),
    'TLS not put back': ('watch_c', '    rc = fsFileWrite(', '    wine_nx_file_pages_io--;\n    rc = fsFileWrite('),
    'the libnx session pool': ('watch_c', '    isolated.s.session = watch_session.session;\n', ''),
    'not flushed with the write': ('watch_c', 'FsWriteOption_Flush )', 'FsWriteOption_None )'),
    'the watch under log_mutex': ('runtime', "    runtime_watch_put( 'W', NULL );\n",
                                  "    pthread_mutex_lock( &log_mutex );\n    runtime_watch_put( 'W', NULL );\n"),
    'the watch through the log': ('runtime', "    runtime_watch_put( 'W', NULL );\n",
                                  "    runtime_watch_put( 'W', NULL );\n    log_line( \"[WATCH]\" );\n"),
    'the flusher waits for good': ('runtime', '        if (log_flusher_lock())\n',
                                   '        pthread_mutex_lock( &log_mutex );\n        if (1)\n'),
    'the record after the [STALL] report': ('runtime', '        runtime_watch_look( frames, quiet * 5 );\n', ''),
    'the heap\'s lock not named': ('runtime', '    wine_nx_lock_note( runtime_watch_heap_word, "heap" );\n', ''),
    'the flusher unnamed': ('runtime', '    wine_nx_thread_name_self( "flusher" );\n', ''),
    'no report before [STALL]\'s (no frame)': ('runtime', '            runtime_watch_before_stall();\n            log_line( "[STALL] no frame',
                                                '            log_line( "[STALL] no frame'),
    'no report before [STALL]\'s (nothing read)': ('runtime', '            runtime_watch_before_stall();\n            log_line( "[STALL] frames are drawn',
                                                    '            log_line( "[STALL] frames are drawn'),
    'the step not timed': ('runtime', '    __atomic_store_n( &log_flusher_phase_tick, now, __ATOMIC_RELAXED );\n', ''),
}
for name, (which, old, new) in gate_mutants.items():
    texts = {'watch_c': watch_c, 'runtime': runtime}
    assert texts[which].count(old) == 1, f'gate: {name}: {texts[which].count(old)} matches'
    texts[which] = texts[which].replace(old, new)
    try:
        gate(texts['watch_c'], texts['runtime'])
    except (AssertionError, ValueError):
        print(f'mutant fails as it should (gate): {name}')
    else:
        raise AssertionError(f'gate: mutant survived: {name}')

# ---- 5. Naming an address without waiting for virtual_mutex -----------------
NAME_TEST = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#define SEC_IMAGE 0x1000000
typedef int BOOL;
struct file_view { void *base; size_t size; unsigned int protect; };
static pthread_mutex_t virtual_mutex;
static sigset_t server_block_set;
static BOOL process_exiting;
static int wine_pthread_sigmask( int how, const sigset_t *set, sigset_t *old )
{
    return pthread_sigmask( how, set, old );
}
static struct file_view game = { (void *)0x140000000ull, 0x100000, SEC_IMAGE }, heap = { (void *)0x200000000ull, 0x10000, 0 };
static struct file_view *find_view( const void *addr, size_t size )
{
    (void)size;
    if ((uintptr_t)addr - 0x140000000ull < 0x100000) return &game;
    if ((uintptr_t)addr - 0x200000000ull < 0x10000) return &heap;
    return NULL;
}
static const char *wine_nx_module_export_name( void *module ) { return module == game.base ? "game.exe" : NULL; }
@@TRY@@
@@NAMES@@
static void *holder( void *arg )
{
    (void)arg;
    pthread_mutex_lock( &virtual_mutex );   /* a thread that stopped holding it */
    pause();
    return NULL;
}
static void on_alarm( int sig )
{
    static const char text[] = "HUNG: naming an address waited for virtual_mutex\n";

    (void)sig;
    if (write( 1, text, sizeof(text) - 1 )) {}
    _exit( 2 );
}
int main( void )
{
    pthread_mutexattr_t attr;
    sigset_t now;
    pthread_t t;
    char buf[64];

    signal( SIGALRM, on_alarm );
    alarm( 5 );
    pthread_mutexattr_init( &attr );
    pthread_mutexattr_settype( &attr, PTHREAD_MUTEX_RECURSIVE );
    pthread_mutex_init( &virtual_mutex, &attr );
    sigemptyset( &server_block_set );
    sigaddset( &server_block_set, SIGUSR1 );

    /* Free: the module and the offset; memory of no image, the bare address. */
    name_address( 0x140001010ull, buf, sizeof(buf) );
    assert( !strcmp( buf, "game.exe+0x1010" ) && !names_busy );
    name_address( 0x200000010ull, buf, sizeof(buf) );
    assert( !strcmp( buf, "0x200000010" ) && !names_busy );

    /* Held for good by another thread: the bare address at once, counted,
     * and the signal mask as it was. */
    pthread_create( &t, NULL, holder, NULL );
    usleep( 50000 );
    name_address( 0x140001010ull, buf, sizeof(buf) );
    assert( !strcmp( buf, "0x140001010" ) && names_busy == 1 );
    pthread_sigmask( SIG_BLOCK, NULL, &now );
    assert( !sigismember( &now, SIGUSR1 ) );
    printf( "name_address: the module when virtual_mutex is free, the bare address at once when it is held\n" );
    return 0;
}
'''


def name_source(virtual_text, profile_text):
    names = (re.search(r'^extern int wine_nx_image_at_try\(.*$', profile_text, re.M).group(0) + '\n' +
             profile_text[profile_text.index('static unsigned int names_busy;'):
                          profile_text.index('static void name_site(')])
    try_ = function(virtual_text, 'int wine_nx_image_at_try(').replace('int wine_nx_image_at_try(',
                                                                        'static int wine_nx_image_at_try(', 1)
    return NAME_TEST.replace('@@TRY@@', try_).replace('@@NAMES@@', names.replace(
        'extern int wine_nx_image_at_try(', 'static int wine_nx_image_at_try(').replace(
        ' __attribute__((weak));', ';'))


def run_names(name, virtual_text, profile_text):
    return build_and_run('names-' + re.sub(r'\W+', '-', name), {'test.c': name_source(virtual_text, profile_text)})


result = run_names('original', virtual, profile)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
for name, (which, old, new) in {
    'virtual_mutex waited for': ('virtual', 'if (process_exiting || pthread_mutex_trylock( &virtual_mutex ))',
                                             'if (process_exiting || pthread_mutex_lock( &virtual_mutex ))'),
    'the mask kept blocked when busy': ('virtual', '        wine_pthread_sigmask( SIG_SETMASK, &sigset, NULL );\n        return -1;',
                                        '        return -1;'),
    'busy not counted': ('profile', '    __atomic_add_fetch( &names_busy, 1, __ATOMIC_RELAXED );\n', ''),
    'the waiting lookup for a report': ('profile', '    if (image_at_free( address, &base, module, sizeof(module) ))',
                                        '    if (image_at_free( address, &base, module, sizeof(module) ) || '
                                        '(pthread_mutex_lock( &virtual_mutex ), 0))'),
}.items():
    texts = {'virtual': virtual, 'profile': profile}
    assert texts[which].count(old) == 1, f'names: {name}: {texts[which].count(old)} matches'
    texts[which] = texts[which].replace(old, new)
    result = run_names(name, texts['virtual'], texts['profile'])
    assert result.returncode != 0, f'names: mutant survived: {name}'
    print(f'mutant fails as it should (names): {name}')

# Every lookup on the way of a report of where threads stand goes through
# image_at_free; the waiting image_at is the profiler's tables' alone.
for head in ('static void name_address(', 'static int guest_is_return(', 'static int guest_is_return64(',
             'static int guest_format(', 'static int guest_format_x64(', 'void wine_nx_threads_report_stalled(',
             'static int image_at_free('):
    body = code(function(profile, head))
    assert not re.search(r'\bimage_at\(', body) and 'wine_nx_image_at(' not in body, head
assert 'wine_nx_image_at_try(' in function(profile, 'static int image_at_free(')
assert 'server_enter_uninterrupted_section' not in function(virtual, 'int wine_nx_image_at_try(')
print('reports name addresses without waiting for virtual_mutex')

# Built, and run with the rest.
assert 'target_sources(wine-nx-runtime PRIVATE source/watch_file.c)' in cmake
assert 'python3 "$root/horizon-wine/tests/check_watch_file.py"' in console
print(f'Watch file check passed; scratch in {work}')
