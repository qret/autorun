#!/usr/bin/env python3
"""Mesa's shader cache queue is written out before Mesa's workers end
(source/mesa_cache_queue.c, runtime.c write_out_mesa_cache).

mesa_cache_queue.c is built on the host with a stand-in for Mesa's cache:
disk_cache_put queues a job, a worker thread takes the jobs and calls
foz_write_entry through the wrap, as Mesa's disk$ worker does. The counts,
the wait (done, cut short at its limit, not done with the setting off), the
bytes held, by key (out of order, past the table's limit, never below
zero), the [PROGRESS] field, and write_out_mesa_cache taken from runtime.c with its log
lines; then mutants of both, each of which must fail. The runtime's and the
build's text is checked as well: the wraps, the setting, the call before the
workers end."""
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
leaving = function(runtime, 'static int return_to_launcher( void )')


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
                      r'-Wl,--wrap=foz_write_entry\)', mesa[:mesa.index('\nendif()')]) is not None)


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
#include <unistd.h>

struct disk_cache { int stuck; };
struct cache_item_metadata;
struct foz_db { int unused; };

extern unsigned int wine_nx_mesa_cache_puts, wine_nx_mesa_cache_done, wine_nx_mesa_cache_failed;
extern unsigned int wine_nx_mesa_cache_untracked;
extern int wine_nx_mesa_cache_write_out;
unsigned int wine_nx_mesa_cache_queued( void );
unsigned long long wine_nx_mesa_cache_queued_bytes( void );
unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms );
int wine_nx_mesa_cache_progress( char *buffer, size_t size );
void __wrap_disk_cache_put( struct disk_cache *, const uint8_t *, const void *, size_t, struct cache_item_metadata * );
bool __wrap_foz_write_entry( struct foz_db *, const uint8_t *, const void *, size_t );

/* Mesa's cache, as far as these two calls go: a queue and its worker. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
/* Mesa's keys are 20 bytes: key[0] and key[1] tell these apart. */
static uint8_t keys[4096][20];
static unsigned int head, tail, seen[65536];
static struct foz_db db;
static int stuck, slow = 1;

void __real_disk_cache_put( struct disk_cache *cache, const uint8_t *key, const void *data, size_t size,
                            struct cache_item_metadata *metadata )
{
    (void)cache; (void)data; (void)size; (void)metadata;
    pthread_mutex_lock( &lock );
    memcpy( keys[tail++ % 4096], key, 20 );
    pthread_cond_signal( &cond );
    pthread_mutex_unlock( &lock );
}

bool __real_foz_write_entry( struct foz_db *foz, const uint8_t *key, const void *blob, size_t size )
{
    (void)foz; (void)blob; (void)size;
    if (slow) usleep( 2000 );  /* a write to the card */
    return !seen[key[0] | key[1] << 8]++;
}

static void *worker( void *arg )
{
    (void)arg;
    for (;;)
    {
        uint8_t key[20];
        pthread_mutex_lock( &lock );
        while (head == tail || stuck) pthread_cond_wait( &cond, &lock );
        memcpy( key, keys[head++ % 4096], 20 );
        pthread_mutex_unlock( &lock );
        __wrap_foz_write_entry( &db, key, "x", 1 );
    }
    return NULL;
}

/* Keys first.. of the group, each put of 100 + its key's first byte. */
static unsigned long long put_in( unsigned int count, unsigned int first, uint8_t group )
{
    struct disk_cache cache = { 0 };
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

static void unstick( void )
{
    pthread_mutex_lock( &lock );
    stuck = 0;
    pthread_cond_broadcast( &cond );
    pthread_mutex_unlock( &lock );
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
#define RUNTIME_MESA_CACHE_DRAIN_MS 400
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

    /* Given while the worker is held: all queued, and [PROGRESS] says so. */
    stuck = 1;
    pthread_create( &thread, NULL, worker, NULL );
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

    /* A worker that does not get to them: the wait ends at its limit. */
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "cut short", strstr( lines, "40 of the 40 shader(s) given to it still queued after 400 ms" ) );

    /* The worker going: the wait ends when the last is written. */
    unstick();
    lines[0] = 0;
    write_out_mesa_cache();
    CHECK( "written out", strstr( lines, "the last of the 40 shader(s) given to it written in " ) );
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

    /* A write Mesa made without a put counted (another way in): never below zero. */
    {
        static const uint8_t other[20] = { 0x90, 0x90 };
        __wrap_foz_write_entry( &db, other, "x", 1 );
    }
    CHECK( "no underflow", wine_nx_mesa_cache_queued() == 0 && wine_nx_mesa_cache_queued_bytes() == 0 );
    wine_nx_mesa_cache_progress( line, sizeof(line) );

    /* Out of order, as Mesa's four workers write: the middle one's bytes off,
     * not the first's. */
    pthread_mutex_lock( &lock );
    stuck = 1;
    pthread_mutex_unlock( &lock );
    put_in( 3, 10, 7 );
    {
        uint8_t middle[20] = { 11, 7 };
        __wrap_foz_write_entry( &db, middle, "x", 1 );
    }
    CHECK( "out of order", wine_nx_mesa_cache_queued_bytes() == 110 + 112 );
    unstick();
    CHECK( "out of order: no bytes left", bytes_gone() );

    /* Two keys with one home slot, the second written first: its own bytes
     * off, not those of the key in the slot. The fold as the module's. */
    {
        struct disk_cache cache = { 0 };
        uint8_t a[20] = { 1, 9 }, b[20] = { 2, 9 };
        unsigned int slot_a, slot_b;
        for (unsigned int x = 0;; x++)
        {
            uint64_t ha = 0xcbf29ce484222325ull, hb = 0xcbf29ce484222325ull;
            b[2] = (uint8_t)x;
            b[3] = (uint8_t)(x >> 8);
            for (int i = 0; i < 20; i++)
            {
                ha = (ha ^ a[i]) * 0x100000001b3ull;
                hb = (hb ^ b[i]) * 0x100000001b3ull;
            }
            slot_a = (unsigned int)ha & 4095;
            slot_b = (unsigned int)hb & 4095;
            if (slot_a == slot_b) break;
            CHECK( "a key of the same slot", x < 65535 );
        }
        pthread_mutex_lock( &lock );
        stuck = 1;
        pthread_mutex_unlock( &lock );
        __wrap_disk_cache_put( &cache, a, "x", 101, NULL );
        __wrap_disk_cache_put( &cache, b, "x", 102, NULL );
        __wrap_foz_write_entry( &db, b, "x", 1 );
        CHECK( "same slot", wine_nx_mesa_cache_queued_bytes() == 101 );
        unstick();
        CHECK( "same slot: no bytes left", bytes_gone() );
    }

    /* More than the table keeps: those past it uncounted in bytes, the rest
     * counted and taken off as they are written. */
    pthread_mutex_lock( &lock );
    stuck = 1;
    pthread_mutex_unlock( &lock );
    slow = 0;
    {
        unsigned long long bytes = put_in( 3100, 0, 20 ), kept = wine_nx_mesa_cache_queued_bytes();
        CHECK( "past the table", wine_nx_mesa_cache_untracked == 3100 - 3072 && kept > 0 && kept < bytes );
    }
    unstick();
    CHECK( "past the table: no bytes left", bytes_gone() );
    printf( "mesa cache queue: counted, bytes by key, [PROGRESS], off, cut short, written out, duplicates, "
            "no underflow, out of order, one slot, past the table\n" );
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
                            str(tree / 'test.c'), str(tree / 'mesa_cache_queue.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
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
    ('put not counted', M, '    __atomic_add_fetch( &wine_nx_mesa_cache_puts, 1, __ATOMIC_RELAXED );\n', ''),
    ('only written ones done', M, '    __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELEASE );\n',
     '    if (written) __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELEASE );\n'),
    ('underflow', M, 'return puts > done ? puts - done : 0;', 'return puts - done;'),
    ('wait without a limit', M, 'wine_nx_mesa_cache_write_out && waited < limit_ms)', 'wine_nx_mesa_cache_write_out)'),
    ('waits with the setting off', M, '&& wine_nx_mesa_cache_write_out && waited', '&& waited'),
    ('[PROGRESS] always', M, 'if ((given || queued) && size)', 'if (size)'),
    ('[PROGRESS] totals, not since the last line', M, '    last_puts = puts;\n', ''),
    ('bytes not counted', M, '    return __atomic_load_n( &mesa_cache_bytes, __ATOMIC_RELAXED );\n', '    return 0;\n'),
    ('bytes never taken off', M, '    mesa_cache_untrack( key );\n', ''),
    ('bytes off by the first slot, not the key', M,
     'while (mesa_cache_table[i].key && mesa_cache_table[i].key != k) i', 'while (0) i'),
    ('no entries moved back', M, '            mesa_cache_table[i] = mesa_cache_table[j];\n            i = j;\n', ''),
    ('no limit on the table', M, 'if (mesa_cache_tracked >= MESA_CACHE_TRACKED_MAX)', 'if (0)'),
    ('cut short said as written', W, '    else if (!left)\n', '    else if (1)\n'),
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
