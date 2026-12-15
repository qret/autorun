#!/usr/bin/env python3
"""Mesa's shader cache queue is written out before Mesa's workers end
(source/mesa_cache_queue.c, runtime.c write_out_mesa_cache


mesa_cache_queue.c is built on the host with a stand-in for Mesa's cache:
disk_cache_put makes a job and adds it to its queue through util_queue_add_job
(the wrap, as the linker sends Mesa's call there), or leaves without one when
the cache has no queue or no memory, as Mesa's does; a worker thread runs
each job's function, which writes through foz_write_entry or, for a header
that could not be made, writes nothing. The counts (only queued jobs, done
whatever the job wrote, another queue's jobs left alone), the wait (done, cut
short at its limit, ended when nothing is written for a while but not while
the worker writes slowly, not done with the setting off), the bytes held, by
job (out of order, one home slot, past the table's limit), the [PROGRESS]
field, and write_out_mesa_cache taken from runtime.c with its log lines; then
mutants of both, each of which must fail. The runtime's and the build's text
is checked as well: the wraps, the setting, the call before the workers end."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'source' / 'mesa_cache_queue.c').read_text(encoding='utf-8')
runtime = (root / 'source' / 'runtime.c').read_text(encoding='utf-8')
cmake = (root / 'CMakeLists.txt').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')
work = Path(tempfile.mkdtemp(prefix='mesa-cache-queue.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


write_out = function(runtime, 'static void write_out_mesa_cache( void )')


def runtime_checks(text, build):
    """The runtime and the build around the module."""
    leave = function(text, 'static int return_to_launcher( void )')
    mesa = build[build.index('if(WINE_NX_MESA_SWITCH_DIR)'):]
    return ('    write_out_mesa_cache();\n    run_closing_step( stop_mesa_workers, 5,' in leave and
            'wine_nx_mesa_cache_write_out = wine_nx_config_bool( &runtime_config, "shader-cache-written-at-exit", 1 );'
            in text and
            'if (&wine_nx_mesa_cache_progress) wine_nx_mesa_cache_progress( vk + strlen( vk ), sizeof(vk) - strlen( vk ) );'
            in text and
            re.search(r'target_sources\(wine-nx-runtime PRIVATE source/mesa_cache_queue\.c\)\n\s*'
                      r'target_link_options\(wine-nx-runtime PRIVATE -Wl,--wrap=disk_cache_put '
                      r'-Wl,--wrap=util_queue_add_job\n\s*-Wl,--wrap=foz_write_entry\)',
                      mesa[:mesa.index('\nendif()')]) is not None)


assert runtime_checks(runtime, cmake), 'the runtime or the build does not use mesa_cache_queue.c as it should'
for name, text, build in (
        ('written out after the workers end', runtime.replace(
            '    write_out_mesa_cache();\n    run_closing_step( stop_mesa_workers, 5,',
            '    run_closing_step( stop_mesa_workers, 5,', 1), cmake),
        ('setting not read', runtime.replace('"shader-cache-written-at-exit", 1 );', '"shader-cache-written-at-exit", 0 );', 1),
         cmake),
        ('no [PROGRESS] field', runtime.replace('if (&wine_nx_mesa_cache_progress) wine_nx_mesa_cache_progress(',
                                                'if (0) wine_nx_mesa_cache_progress(', 1), cmake),
        ('put not wrapped', runtime, cmake.replace('-Wl,--wrap=disk_cache_put ', '', 1)),
        ('queue not wrapped', runtime, cmake.replace(' -Wl,--wrap=util_queue_add_job', '', 1)),
        ('outside the Mesa build', runtime, cmake.replace('target_sources(wine-nx-runtime PRIVATE source/mesa_cache_queue.c)',
                                                          '', 1))):
    assert (text, build) != (runtime, cmake), f'mutant did not apply: {name}'
    assert not runtime_checks(text, build), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

TEST = r'''
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Mesa's cache as these calls see it: no_queue as after path_fail, no_memory
 * as when create_put_job fails, no_header as when the job's header cannot be
 * made (or another kind of cache writes without foz_write_entry). */
struct disk_cache { int no_queue, no_memory, no_header; };
struct cache_item_metadata;
struct foz_db { int unused; };
struct util_queue { int unused; };
struct util_queue_fence;
typedef void (*execute_func)( void *job, void *gdata, int thread_index );

extern unsigned int wine_nx_mesa_cache_puts, wine_nx_mesa_cache_done, wine_nx_mesa_cache_failed;
extern unsigned int wine_nx_mesa_cache_untracked;
extern int wine_nx_mesa_cache_write_out;
extern int wine_nx_mesa_cache_stalled __attribute__((weak));
unsigned int wine_nx_mesa_cache_queued( void );
unsigned long long wine_nx_mesa_cache_queued_bytes( void );
unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms );
int wine_nx_mesa_cache_progress( char *buffer, size_t size );
void __wrap_disk_cache_put( struct disk_cache *, const uint8_t *, const void *, size_t, struct cache_item_metadata * );
void __wrap_util_queue_add_job( struct util_queue *, void *, struct util_queue_fence *, execute_func, execute_func,
                                size_t );
bool __wrap_foz_write_entry( struct foz_db *, const uint8_t *, const void *, size_t );

struct job
{
    uint8_t key[20];
    size_t size;
    int no_header, pooled;
};

/* The queue and its worker. */
struct queued { void *job; execute_func execute, cleanup; };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static struct queued ring[4096];
static unsigned int head, tail, seen[65536];
static struct foz_db db;
static struct util_queue disk_queue, other_queue;
static int stuck, slow_us = 2000;
static struct job *next_job;  /* the job's memory, when a test chooses it */

/* Mesa's cache_put: the job's shader written, or nothing written. */
static void cache_put( void *job, void *gdata, int thread_index )
{
    struct job *j = job;
    (void)gdata; (void)thread_index;
    if (!j->no_header) __wrap_foz_write_entry( &db, j->key, "x", 1 );
}

static void destroy_put_job( void *job, void *gdata, int thread_index )
{
    (void)gdata; (void)thread_index;
    if (!((struct job *)job)->pooled) free( job );
}

void __real_util_queue_add_job( struct util_queue *queue, void *job, struct util_queue_fence *fence,
                                execute_func execute, execute_func cleanup, size_t job_size )
{
    (void)queue; (void)fence; (void)job_size;
    pthread_mutex_lock( &lock );
    ring[tail++ % 4096] = (struct queued){ job, execute, cleanup };
    pthread_cond_signal( &cond );
    pthread_mutex_unlock( &lock );
}

/* Mesa's disk_cache_put; its call to util_queue_add_job is the wrap's, as
 * the linker makes it. */
void __real_disk_cache_put( struct disk_cache *cache, const uint8_t *key, const void *data, size_t size,
                            struct cache_item_metadata *metadata )
{
    struct job *job;
    (void)data; (void)metadata;
    if (cache->no_queue) return;
    if (cache->no_memory) return;
    if (next_job) { job = next_job; next_job = NULL; job->pooled = 1; }
    else { job = calloc( 1, sizeof(*job) ); }
    memcpy( job->key, key, 20 );
    job->size = size;
    job->no_header = cache->no_header;
    __wrap_util_queue_add_job( &disk_queue, job, NULL, cache_put, destroy_put_job, size );
}

bool __real_foz_write_entry( struct foz_db *foz, const uint8_t *key, const void *blob, size_t size )
{
    (void)foz; (void)blob; (void)size;
    if (slow_us) usleep( slow_us );  /* a write to the card */
    return !seen[key[0] | key[1] << 8]++;
}

/* The k-th job from the queue's head taken and run (k = 0: the next). */
static int run_one( unsigned int k )
{
    struct queued q;
    pthread_mutex_lock( &lock );
    if (tail - head <= k) { pthread_mutex_unlock( &lock ); return 0; }
    q = ring[(head + k) % 4096];
    for (unsigned int i = k; i; i--) ring[(head + i) % 4096] = ring[(head + i - 1) % 4096];
    head++;
    pthread_mutex_unlock( &lock );
    q.execute( q.job, NULL, 0 );
    if (q.cleanup) q.cleanup( q.job, NULL, 0 );
    return 1;
}

static void *worker( void *arg )
{
    (void)arg;
    for (;;)
    {
        pthread_mutex_lock( &lock );
        while (head == tail || stuck) pthread_cond_wait( &cond, &lock );
        pthread_mutex_unlock( &lock );
        run_one( 0 );
    }
    return NULL;
}

static struct disk_cache cache;

/* Keys first.. of the group, each put of 100 + its key's first byte. */
static unsigned long long put_in( unsigned int count, unsigned int first, uint8_t group )
{
    uint8_t key[20] = { 0 };
    unsigned long long bytes = 0;
    for (unsigned int i = 0; i < count; i++)
    {
        key[0] = (uint8_t)(first + i);
        key[1] = (uint8_t)(group + (first + i) / 256);
        __wrap_disk_cache_put( &cache, key, "x", 100 + key[0], NULL );
        bytes += 100 + key[0];
    }
    return bytes;
}
static void put( unsigned int count, uint8_t first ) { put_in( count, first, 0 ); }

/* Up to 5 s for the queue to have no bytes. */
static int bytes_gone( void )
{
    for (int i = 0; i < 500 && wine_nx_mesa_cache_queued_bytes(); i++) usleep( 10000 );
    return !wine_nx_mesa_cache_queued_bytes();
}

static void hold( void )
{
    pthread_mutex_lock( &lock );
    stuck = 1;
    pthread_mutex_unlock( &lock );
}

static void unstick( void )
{
    pthread_mutex_lock( &lock );
    stuck = 0;
    pthread_cond_broadcast( &cond );
    pthread_mutex_unlock( &lock );
}

static int other_ran;
static void other_job( void *job, void *gdata, int thread_index )
{
    (void)job; (void)gdata; (void)thread_index;
    other_ran++;
}

static unsigned long long now_ms( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

static char lines[4096];
static void log_flushed( const char *fmt, ... )
{
    size_t n = strlen( lines );
    va_list a;
    va_start( a, fmt );
    vsnprintf( lines + n, sizeof(lines) - n - 1, fmt, a );
    va_end( a );
    strcat( lines, "\n" );
}
static unsigned int drain_ms = 400;
#define RUNTIME_MESA_CACHE_DRAIN_MS drain_ms
#define CHECK( what, cond ) do { if (!(cond)) { printf( "FAIL %s\n%s", what, lines ); exit( 1 ); } } while (0)

/* runtime.c's report of the card's writes (check_sd_shader_chunks.py). */
static void report_mesa_cache_writes( void ) {}

%(write_out)s

int main( void )
{
    pthread_t thread;
    unsigned int waited, left;
    char line[128];

    /* Nothing given: nothing in [PROGRESS], nothing to wait for. */
    CHECK( "quiet line", wine_nx_mesa_cache_progress( line, sizeof(line) ) == 0 && !line[0] );
    CHECK( "nothing queued", wine_nx_mesa_cache_drain( 1000, &waited ) == 0 && waited == 0 );

    /* Another queue's job before any put: not counted, run with its own
     * function. */
    pthread_create( &thread, NULL, worker, NULL );
    __wrap_util_queue_add_job( &other_queue, &other_queue, NULL, other_job, NULL, 0 );
    for (int i = 0; i < 500 && !other_ran; i++) usleep( 10000 );
    CHECK( "another queue's job first", other_ran == 1 && wine_nx_mesa_cache_puts == 0 &&
                                        wine_nx_mesa_cache_done == 0 );

    /* Given while the worker is held: all queued, and [PROGRESS] says so. */
    hold();
    put( 40, 0 );
    CHECK( "counted", wine_nx_mesa_cache_puts == 40 && wine_nx_mesa_cache_queued() == 40 );
    CHECK( "bytes", wine_nx_mesa_cache_queued_bytes() == 40 * 100 + 39 * 40 / 2 );
    wine_nx_mesa_cache_progress( line, sizeof(line) );
    CHECK( "progress", !strcmp( line, " mesa_puts=40 mesa_queued=40" ) );
    wine_nx_mesa_cache_progress( line, sizeof(line) );
    CHECK( "progress: since the last line", !strcmp( line, " mesa_puts=0 mesa_queued=40" ) );
    CHECK( "progress: no room", wine_nx_mesa_cache_progress( line, 8 ) == 0 && !line[0] );

    /* The setting off: no wait, what is left said. */
    wine_nx_mesa_cache_write_out = 0;
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "off: no wait", strstr( lines, "40 of the 40 shader(s) given to it still queued, left to Mesa's workers "
                                          "being ended (shader-cache-written-at-exit off" ) );
    CHECK( "off: not waited for", wine_nx_mesa_cache_drain( 1000, &waited ) == 40 && waited == 0 );
    wine_nx_mesa_cache_write_out = 1;

    /* A worker that does not get to them: the wait ends at its limit, below
     * the time that says the workers are not writing. */
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "cut short", strstr( lines, "40 of the 40 shader(s) given to it still queued after 400 ms; Mesa's" ) &&
                        !wine_nx_mesa_cache_stalled );

    /* Nothing written for a while: the wait ends long before its limit, and
     * the log says why. */
    {
        unsigned long long from = now_ms();
        drain_ms = 20000;
        lines[0] = 0;
        write_out_mesa_cache();
        drain_ms = 400;
        CHECK( "stalled: ended", wine_nx_mesa_cache_stalled && now_ms() - from < 5000 &&
                                 strstr( lines, "40 of the 40 shader(s) given to it still queued after " ) );
        CHECK( "stalled: said", strstr( lines, " ms, none written in the last 3 s -- Mesa's workers are not "
                                                "writing; Mesa's workers end without them" ) );
        left = wine_nx_mesa_cache_drain( 20000, &waited );
        CHECK( "stalled: waited the stall", left == 40 && waited >= MESA_CACHE_DRAIN_STALL_MS && waited < 5000 );
    }

    /* The worker going: the wait ends when the last is written. */
    unstick();
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "written out", strstr( lines, "the last of the 40 shader(s) given to it written in " ) &&
                          !wine_nx_mesa_cache_stalled );
    CHECK( "nothing left", wine_nx_mesa_cache_queued() == 0 && wine_nx_mesa_cache_done == 40 );
    CHECK( "no bytes left", wine_nx_mesa_cache_queued_bytes() == 0 );

    /* Some already there: done, and counted as not written. */
    put( 10, 35 );
    left = wine_nx_mesa_cache_drain( 2000, &waited );
    CHECK( "duplicates done", !left && wine_nx_mesa_cache_done == 50 && wine_nx_mesa_cache_failed == 5 );
    CHECK( "duplicates: no bytes left", bytes_gone() );
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "all written", strstr( lines, "all 50 shader(s) given to it written before the exit (5 of them there "
                                         "already or refused)" ) );

    /* The cache has no queue (its folder could not be opened), or no memory
     * for the job: Mesa queues nothing, nothing is counted, no wait. Then
     * another queue's job on the same thread: neither counted nor changed. */
    cache.no_queue = 1;
    put( 5, 60 );
    cache.no_queue = 0;
    cache.no_memory = 1;
    put( 5, 70 );
    cache.no_memory = 0;
    CHECK( "no queue: nothing counted", wine_nx_mesa_cache_puts == 50 && wine_nx_mesa_cache_queued() == 0 &&
                                        wine_nx_mesa_cache_queued_bytes() == 0 );
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "no queue: no wait", strstr( lines, "all 50 shader(s) given to it written before the exit" ) );
    __wrap_util_queue_add_job( &other_queue, &other_queue, NULL, other_job, NULL, 0 );
    for (int i = 0; i < 500 && other_ran < 2; i++) usleep( 10000 );
    CHECK( "another queue's job", other_ran == 2 && wine_nx_mesa_cache_puts == 50 &&
                                  wine_nx_mesa_cache_done == 50 && wine_nx_mesa_cache_queued() == 0 );

    /* A job that writes nothing (its header could not be made, another kind
     * of cache): done all the same. */
    cache.no_header = 1;
    put( 6, 80 );
    cache.no_header = 0;
    left = wine_nx_mesa_cache_drain( 2000, &waited );
    CHECK( "nothing written: done", !left && wine_nx_mesa_cache_done == 56 && wine_nx_mesa_cache_failed == 5 );
    CHECK( "nothing written: no bytes left", bytes_gone() );

    /* A worker writing slowly, longer than the stall in all: waited for. */
    slow_us = MESA_CACHE_DRAIN_STALL_MS * 1000 / 4;
    put( 8, 90 );
    left = wine_nx_mesa_cache_drain( 20000, &waited );
    CHECK( "slow: waited for", !left && !wine_nx_mesa_cache_stalled && waited > MESA_CACHE_DRAIN_STALL_MS );
    slow_us = 2000;
    wine_nx_mesa_cache_progress( line, sizeof(line) );

    /* Out of order, as Mesa's four workers write: the middle one's bytes off,
     * not the first's. */
    hold();
    put_in( 3, 10, 7 );
    CHECK( "out of order: queued", run_one( 1 ) );
    CHECK( "out of order", wine_nx_mesa_cache_queued_bytes() == 110 + 112 && wine_nx_mesa_cache_queued() == 2 );
    unstick();
    CHECK( "out of order: no bytes left", bytes_gone() );

    /* Two jobs with one home slot, the second done first: its own bytes off,
     * not those of the job in the slot. The fold as the module's. */
    {
        static struct job pool[8192];
        struct job *a = &pool[0], *b = NULL;
        uint8_t ka[20] = { 1, 9 }, kb[20] = { 2, 9 };
        for (unsigned int x = 1; x < 8192 && !b; x++)
        {
            uint64_t ha = (uint64_t)(uintptr_t)a * 0x9e3779b97f4a7c15ull;
            uint64_t hb = (uint64_t)(uintptr_t)&pool[x] * 0x9e3779b97f4a7c15ull;
            ha ^= ha >> 29;
            hb ^= hb >> 29;
            if ((ha & 4095) == (hb & 4095)) b = &pool[x];
        }
        CHECK( "a job of the same slot", b != NULL );
        hold();
        next_job = a;
        __wrap_disk_cache_put( &cache, ka, "x", 101, NULL );
        next_job = b;
        __wrap_disk_cache_put( &cache, kb, "x", 102, NULL );
        CHECK( "same slot: second", run_one( 1 ) );
        CHECK( "same slot", wine_nx_mesa_cache_queued_bytes() == 101 );
        unstick();
        CHECK( "same slot: no bytes left", bytes_gone() );
    }

    /* More than the table keeps: those past it uncounted in bytes, the rest
     * counted and taken off as they are done. */
    hold();
    slow_us = 0;
    {
        unsigned long long bytes = put_in( 3100, 0, 20 ), kept = wine_nx_mesa_cache_queued_bytes();
        CHECK( "past the table", wine_nx_mesa_cache_untracked == 3100 - 3072 && kept > 0 && kept < bytes &&
                                 wine_nx_mesa_cache_queued() == 3100 );
    }
    unstick();
    CHECK( "past the table: no bytes left", bytes_gone() );
    left = wine_nx_mesa_cache_drain( 5000, &waited );
    CHECK( "past the table: all done", !left );
    printf( "mesa cache queue: counted, bytes by job, [PROGRESS], off, cut short, stalled, written out, duplicates, "
            "no queue, another queue, nothing written, slow, out of order, one slot, past the table\n" );
    return 0;
}
'''


def run(name, module, write_out_text):
    tree = work / name
    tree.mkdir()
    (tree / 'mesa_cache_queue.c').write_text(module)
    (tree / 'test.c').write_text(TEST.replace('%(write_out)s', write_out_text))
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-DMESA_CACHE_DRAIN_STALL_MS=600',
                            str(tree / 'test.c'), str(tree / 'mesa_cache_queue.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=90,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 124, 'timed out', '')


# The runtime's function as it is in runtime.c, with the module's declarations.
write_out_text = write_out.replace('if (!&wine_nx_mesa_cache_drain) return;', '', 1)
assert write_out_text != write_out
result = run('original', source, write_out_text)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

M, W = 'module', 'write_out'
mutants = [
    ('put not counted', M, '            __atomic_add_fetch( &wine_nx_mesa_cache_puts, 1, __ATOMIC_RELAXED );\n', ''),
    # At first every put counted, queued or not.
    ('counted at the put, queued or not', M, '    mesa_cache_putting = size + 1;\n',
     '    mesa_cache_putting = size + 1;\n    __atomic_add_fetch( &wine_nx_mesa_cache_puts, 1, __ATOMIC_RELAXED );\n'),
    ('job not given the counting function', M, '            execute = mesa_cache_job_done;\n', ''),
    ('done not counted', M, '    __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELEASE );\n', ''),
    ('any queue counted', M, 'if (putting && job && execute)', 'if (job && execute)'),
    ('wait without a limit', M, 'wine_nx_mesa_cache_write_out && waited < limit_ms)', 'wine_nx_mesa_cache_write_out)'),
    ('waits with the setting off', M, '&& wine_nx_mesa_cache_write_out && waited', '&& waited'),
    ('no end when nothing is written', M, 'if (still >= MESA_CACHE_DRAIN_STALL_MS)', 'if (0)'),
    ('ends while the worker writes slowly', M,
     'still = now == done ? still + MESA_CACHE_DRAIN_STEP_MS : 0;', 'still += MESA_CACHE_DRAIN_STEP_MS;'),
    ('stall kept from the last wait', M, '    wine_nx_mesa_cache_stalled = 0;\n', ''),
    ('[PROGRESS] always', M, 'if ((given || queued) && size)', 'if (size)'),
    ('[PROGRESS] totals, not since the last line', M, '    last_puts = puts;\n', ''),
    ('bytes not counted', M, '    return __atomic_load_n( &mesa_cache_bytes, __ATOMIC_RELAXED );\n', '    return 0;\n'),
    ('bytes never taken off', M, '    mesa_cache_untrack( job );\n', ''),
    ('bytes off by the first slot, not the job', M,
     'while (mesa_cache_table[i].key && mesa_cache_table[i].key != k) i', 'while (0) i'),
    ('no entries moved back', M, '            mesa_cache_table[i] = mesa_cache_table[j];\n            i = j;\n', ''),
    ('no limit on the table', M, 'if (mesa_cache_tracked >= MESA_CACHE_TRACKED_MAX)', 'if (0)'),
    ('cut short said as written', W, '    else if (!left)\n', '    else if (1)\n'),
    ('stall not said', W, '&& wine_nx_mesa_cache_stalled ?', '&& 0 ?'),
    ('off said nothing', W, '        if (left)\n            log_flushed', '        if (0)\n            log_flushed'),
]
for name, where, old, new in mutants:
    texts = {M: source, W: write_out_text}
    assert texts[where].count(old) == 1, f'mutant does not apply once: {name}'
    texts[where] = texts[where].replace(old, new, 1)
    result = run(re.sub(r'[^A-Za-z0-9]+', '-', name), texts[M], texts[W])
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    print(f'mutant fails as it should: {name}')
print(f'mesa cache queue check passed; scratch in {work}')
sys.exit(0)
