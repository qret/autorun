#!/usr/bin/env python3
"""The order of locks around memory given up (dlls/ntdll/unix/horizon.c):
libnx's virtmemLock and mapping_mutex.

An earlier build hung Mewgenics at its splash screen with compression on. libnx's
threadCreate holds virtmemLock while it maps the new thread's stack with
svcMapMemory; the wrapper (file_pages_native.c, __wrap_svcMapMemory) went on
to horizon_file_pages_exclude, horizon_cmem_exclude and cmem_mark, which took
mapping_mutex. A lazy commit or a backing being made holds mapping_mutex and
takes virtmemLock. Two threads, each waiting for the other's lock.

1. Dynamic, on the real code of horizon.c: cmem_mark, the exclusion and
   residency functions the wrappers reach, with virtmemLock a pthread mutex
   counted as the wrappers count it. T1 does what threadCreate does
   (virtmemLock, then the wrapper's path); T2 what a lazy commit does
   (mapping_mutex, then virtmemLock). 1000 rounds under a watchdog: an earlier build's
   code hangs, and the mark put off meanwhile is applied before any probe.
2. Static: no function a wrapper reaches waits for mapping_mutex without
   asking first whether this thread holds virtmemLock."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text()
native = (root / 'horizon-wine/source/file_pages_native.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text()
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='cmem-locks.', dir=os.environ.get('TMPDIR')))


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


def maybe(text, head):
    return function(text, head) if head in text else ''


def block(text, first, last):
    """From the line starting first to the end of the line holding last, or nothing."""
    if first not in text:
        return ''
    start = text.index(first)
    return text[start:text.index('\n', text.index(last, start)) + 1]


held = maybe(horizon, 'void wine_nx_virtmem_held(')
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#include "horizon_file_pages.h"
''' + '\n'.join(line for line in horizon.split('\n') if line.startswith(('#define PAGE_OUT_PROGRAM', '#define PAGE_OUT_KEEP'))) + r'''
struct horizon_mapping { void *addr; size_t size; unsigned char page_out_flags, fp_freed; };
struct horizon_swap_index { int unused; };
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t file_pages_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct fp_store file_pages;
static struct horizon_swap_index file_pages_index;
static int cmem_on = 1, index_all;
unsigned long long horizon_file_pages_freed_bytes;
static unsigned int resident_calls;
static BOOL file_pages_active( void ) { return FALSE; }
static BOOL cmem_active( void ) { return cmem_on; }
static void *wine_nx_window_address( const void *addr ) { return (void *)addr; }
static int swap_index_contains( struct horizon_swap_index *index, uintptr_t addr, size_t size )
{ (void)index; (void)addr; (void)size; return index_all; }
static int file_pages_resident_locked( const void *addr, size_t size ) { (void)addr; (void)size; resident_calls++; return 0; }
/* What did not compress there is tried again (horizon.c): under mapping_mutex, no lock of its own. */
static uintptr_t unheld_from, unheld_to;
static void cmem_unhold_locked( const void *addr, size_t size )
{
    assert( pthread_mutex_trylock( &mapping_mutex ) );   /* held, by this thread: never taken here */
    unheld_from = (uintptr_t)addr;
    unheld_to = (uintptr_t)addr + size;
}
/* The game's heap block, and the libnx heap a thread's stack comes from. */
static unsigned char game_heap[0x40000];
static struct horizon_mapping heap_map = { game_heap, sizeof(game_heap), 0, 0 };
static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    if ((unsigned char *)addr < game_heap + sizeof(game_heap) && (unsigned char *)addr + size > game_heap) return &heap_map;
    return NULL;
}
''' + (block(horizon, '__thread unsigned int wine_nx_virtmem_depth;', '__thread unsigned int wine_nx_virtmem_depth;') + held
       if held else 'static void wine_nx_virtmem_held( int held ) { (void)held; }\n') + r'''
/* libnx's virtmemLock, counted as __wrap_virtmemLock counts it. */
static pthread_mutex_t virtmem = PTHREAD_MUTEX_INITIALIZER;
static void virtmemLock( void ) { pthread_mutex_lock( &virtmem ); wine_nx_virtmem_held( 1 ); }
static void virtmemUnlock( void ) { wine_nx_virtmem_held( 0 ); pthread_mutex_unlock( &virtmem ); }
''' + block(horizon, '#define PAGE_OUT_MARKS', 'page_out_marks_lost;') \
    + maybe(horizon, 'static BOOL mapping_lock_from_wrapper(') \
    + maybe(horizon, 'static void page_out_defer_mark(') \
    + maybe(horizon, 'static void cmem_mark_locked(') \
    + maybe(horizon, 'static void page_out_drain_marks_locked(') \
    + function(horizon, 'int horizon_file_pages_resident(') \
    + function(horizon, 'static void cmem_mark(') \
    + function(horizon, 'void horizon_cmem_exclude(') \
    + maybe(horizon, 'void horizon_cmem_exclude_device(') \
    + function(horizon, 'int horizon_file_pages_exclude(') + r'''
#ifndef PAGE_OUT_MARKS
static void page_out_drain_marks_locked( void ) {}
#endif
static unsigned char thread_stack[0x10000];   /* libnx's heap: no mapping of the tree */

/* T1: threadCreate maps the new stack under virtmemLock, through the wrapper
 * of svcMapMemory; now and then a game buffer lent to a device as well. */
static void *thread_create( void *arg )
{
    unsigned int i;
    (void)arg;
    for (i = 0; i < 1000; i++)
    {
        virtmemLock();
        horizon_file_pages_exclude( thread_stack, sizeof(thread_stack) );
        if (!(i % 8)) horizon_file_pages_exclude( game_heap + 0x10000, 0x10000 );
        virtmemUnlock();
    }
    return NULL;
}

/* T2: a lazy commit, or a backing being made: mapping_mutex, then virtmemLock. */
static void *lazy_commit( void *arg )
{
    unsigned int i;
    (void)arg;
    for (i = 0; i < 1000; i++)
    {
        pthread_mutex_lock( &mapping_mutex );
        usleep( 20 );
        virtmemLock();
        virtmemUnlock();
        pthread_mutex_unlock( &mapping_mutex );
    }
    return NULL;
}

/* Memory the program allocated, marked under virtmemLock while the tree is
 * held elsewhere: the mark, and letting go what did not compress there, wait
 * in the ring. */
static void *allocated_in_wrapper( void *arg )
{
    (void)arg;
    virtmemLock();
    cmem_mark( game_heap + 0x30000, 0x8000, PAGE_OUT_PROGRAM );
    virtmemUnlock();
    return NULL;
}

/* A game buffer lent to a device under virtmemLock, the tree held elsewhere. */
static void *lent_to_device( void *arg )
{
    (void)arg;
    virtmemLock();
    horizon_file_pages_exclude( game_heap + 0x20000, 0x1000 );
    virtmemUnlock();
    return NULL;
}

static void race( const char *what )
{
    pthread_t t1, t2;
    alarm( 20 );   /* a deadlock ends the test, red */
    assert( !pthread_create( &t1, NULL, thread_create, NULL ) && !pthread_create( &t2, NULL, lazy_commit, NULL ) );
    pthread_join( t1, NULL );
    pthread_join( t2, NULL );
    alarm( 0 );
    printf( "%s: 1000 rounds, no deadlock\n", what );
}

int main( void )
{
    /* Nothing given up yet: the path through cmem_mark (an earlier hang). */
    race( "a thread made while the tree is busy" );
    /* Something given up, and every address in the index: the path through
     * horizon_file_pages_resident as well. */
    horizon_file_pages_freed_bytes = 1;
    index_all = 1;
    race( "the same with pages given up" );
    /* A mark made under virtmemLock while the tree is busy waits, and is
     * applied by the next holder of mapping_mutex, before anything is probed. */
    {
        pthread_t t;

        heap_map.page_out_flags = 0;
        pthread_mutex_lock( &mapping_mutex );
        assert( !pthread_create( &t, NULL, lent_to_device, NULL ) );
        pthread_join( t, NULL );
        assert( !(heap_map.page_out_flags & PAGE_OUT_KEEP) );
        page_out_drain_marks_locked();
        assert( heap_map.page_out_flags & PAGE_OUT_KEEP );
        pthread_mutex_unlock( &mapping_mutex );
    }
    /* Memory allocated again lets go what did not compress there: at once,
     * or with the mark put off, when it is applied -- under mapping_mutex. */
    cmem_mark( game_heap + 0x8000, 0x4000, PAGE_OUT_PROGRAM );
    assert( unheld_from == (uintptr_t)(game_heap + 0x8000) && unheld_to == (uintptr_t)(game_heap + 0xc000) );
    {
        pthread_t t;

        unheld_from = unheld_to = 0;
        pthread_mutex_lock( &mapping_mutex );
        assert( !pthread_create( &t, NULL, allocated_in_wrapper, NULL ) );
        pthread_join( t, NULL );
        assert( !unheld_from );
        page_out_drain_marks_locked();
        assert( unheld_from == (uintptr_t)(game_heap + 0x30000) && unheld_to == (uintptr_t)(game_heap + 0x38000) );
        pthread_mutex_unlock( &mapping_mutex );
    }
    /* An exclusion lets nothing go. */
    unheld_from = unheld_to = 0;
    horizon_file_pages_exclude( game_heap, 0x1000 );
    assert( !unheld_from );
    /* Outside virtmemLock a mark is made at once. */
    heap_map.page_out_flags = 0;
    horizon_file_pages_exclude( game_heap, 0x1000 );
    assert( heap_map.page_out_flags & PAGE_OUT_KEEP );
    /* And before the game starts nothing happens at all. */
    cmem_on = 0;
    heap_map.page_out_flags = 0;
    horizon_file_pages_exclude( game_heap, 0x1000 );
    assert( !heap_map.page_out_flags );
    puts( "lock order: the wrappers never wait for mapping_mutex under virtmemLock" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-variable', '-fsanitize=address,undefined', '-pthread', f'-I{unix}',
                            f'-I{root / "include"}', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


result = run('original', fixture)
print(result.stdout, end='')
assert result.returncode == 0, f'{result.stdout}{result.stderr} (exit {result.returncode}: a deadlock ends by SIGALRM)'
mutants = {
    # the mark waits for mapping_mutex whoever holds what
    'the mark waits': ('    if (!mapping_lock_from_wrapper())\n    {\n        page_out_defer_mark(',
                             '    if (pthread_mutex_lock( &mapping_mutex ) && 0)\n    {\n        page_out_defer_mark('),
    # residency waits under virtmemLock
    'residency waits': ('    if (!mapping_lock_from_wrapper())\n    {\n        __atomic_add_fetch( &page_out_resident_skipped',
                        '    if (pthread_mutex_lock( &mapping_mutex ) && 0)\n    {\n        __atomic_add_fetch( &page_out_resident_skipped'),
    # the wrappers' count of virtmemLock ignored
    'depth ignored': ('    if (wine_nx_virtmem_depth) return FALSE;\n', ''),
    # a mark put off and never applied
    'marks put off for ever': ('        cmem_mark_locked( (char *)mark->addr, (char *)mark->addr + mark->size, mark->flag );\n', ''),
    # memory allocated again keeps what did not compress there
    'allocation lets nothing go': ('    if (flag & PAGE_OUT_PROGRAM) cmem_unhold_locked( cursor, end - cursor );\n', ''),
    # ... or lets it go for an exclusion too
    'an exclusion lets go': ('    if (flag & PAGE_OUT_PROGRAM) cmem_unhold_locked(', '    if (flag) cmem_unhold_locked('),
}
for name, (old, new) in mutants.items():
    assert fixture.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('(', '').replace(')', ''), fixture.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- Static: what the wrappers reach ----
# The functions of horizon.c that file_pages_native.c calls, and what they
# call in turn, never wait for mapping_mutex without asking first.
called = set(re.findall(r'extern [^;(]*?\b(horizon_\w+)\s*\(', native))
reach = {'horizon_file_pages_resident', 'horizon_file_pages_exclude', 'horizon_file_pages_enabled',
         'horizon_cmem_exclude', 'horizon_cmem_exclude_device', 'cmem_mark'}
assert called <= reach, f'file_pages_native.c calls {called - reach}: add them to the check'


def static_error(text, native_text, cmake_text):
    try:
        return static_error_of(text, native_text, cmake_text)
    except ValueError as error:  # a line the check looks for is gone
        return f'missing: {error}'


def static_error_of(text, native_text, cmake_text):
    for name in sorted(reach):
        head = ('static void ' if name == 'cmem_mark' else 'void ' if name.startswith('horizon_cmem_exclude') else 'int ') \
            + name + '('
        body = function(text, head)
        if 'pthread_mutex_lock( &mapping_mutex )' in body:
            return f'{name} waits for mapping_mutex'
    lock = function(text, 'static BOOL mapping_lock_from_wrapper(')
    if lock.index('pthread_mutex_trylock( &mapping_mutex )') > lock.index('if (wine_nx_virtmem_depth) return FALSE;') or \
            lock.index('if (wine_nx_virtmem_depth) return FALSE;') > lock.index('pthread_mutex_lock( &mapping_mutex );'):
        return 'mapping_lock_from_wrapper waits under virtmemLock'
    probe = function(text, 'static size_t cmem_probe_locked(')
    first = probe[probe.index('{') + 1:]
    if first.index('page_out_drain_marks_locked();') > first.index('while ('):
        return 'a probe before the marks put off are applied'
    if 'if (page_out_marks_lost) return 0;' not in probe:
        return 'a probe after a mark was lost'
    if 'page_out_drain_marks_locked();' not in function(text, 'static size_t cmem_take_out_locked('):
        return 'a range taken out before the marks put off are applied'
    # The wrappers count virtmemLock once armed, and only then.
    lock_w = function(native_text, 'void __wrap_virtmemLock(')
    unlock_w = function(native_text, 'void __wrap_virtmemUnlock(')
    if 'if (ARMED()) wine_nx_virtmem_held( 1 );' not in lock_w or \
            lock_w.index('__real_virtmemLock();') > lock_w.index('wine_nx_virtmem_held( 1 )'):
        return 'virtmemLock not counted once taken'
    if not unlock_w[unlock_w.index('{') + 1:].strip().startswith('if (ARMED()) wine_nx_virtmem_held( 0 );') or \
            unlock_w.index('wine_nx_virtmem_held( 0 )') > unlock_w.index('__real_virtmemUnlock();'):
        return 'virtmemUnlock not counted before it is let go'
    if '-Wl,--wrap=virtmemLock -Wl,--wrap=virtmemUnlock' not in cmake_text:
        return 'virtmemLock is not wrapped'
    return None


assert static_error(horizon, native, cmake) is None, static_error(horizon, native, cmake)
static_mutants = {
    'cmem_mark waits': (horizon.replace('    if (!mapping_lock_from_wrapper())\n    {\n        page_out_defer_mark(',
                                        '    if (pthread_mutex_lock( &mapping_mutex ))\n    {\n        page_out_defer_mark(', 1), native, cmake),
    'a probe before the marks': (horizon.replace('    page_out_drain_marks_locked();\n    if (page_out_marks_lost) return 0;\n',
                                                 '    if (page_out_marks_lost) return 0;\n', 1), native, cmake),
    'the lock wrapper counts first': (horizon, native.replace('    __real_virtmemLock();\n    if (ARMED()) wine_nx_virtmem_held( 1 );',
                                                              '    if (ARMED()) wine_nx_virtmem_held( 1 );\n    __real_virtmemLock();', 1), cmake),
    'not wrapped': (horizon, native, cmake.replace('-Wl,--wrap=virtmemLock -Wl,--wrap=virtmemUnlock', '', 1)),
}
for name, args in static_mutants.items():
    assert args != (horizon, native, cmake), 'mutant did not apply: ' + name
    assert static_error(*args) is not None, 'mutant survived: ' + name
print('static: no function the wrappers reach waits for mapping_mutex under virtmemLock (%d mutants caught)'
      % len(static_mutants))
assert 'python3 "$root/horizon-wine/tests/check_cmem_locks.py"' in console


# ---- A hang leaves its trace: [STALL], [WAIT] and [HMAP] go to the card at once ----
# log_flusher may stand in the hang itself (no [CORES] after line 32),
# and stall_watch's report stayed in the buffer.
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
urgent_host = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
''' + function(runtime, 'static int log_line_is_urgent(') + r'''
int main( void )
{
    assert( log_line_is_urgent( "[STALL] no frame drawn for 10 s; where the threads are standing\n" ) );
    assert( log_line_is_urgent( "[STALL] thread 0008 (main) waiting on a lock\n" ) );
    assert( log_line_is_urgent( "[WAIT] thread 0010 waits for event 0x44\n" ) );
    assert( log_line_is_urgent( "[HMAP] fault at 0x5000000 again and again on memory mapped as far as the tree knows\n" ) );
    assert( log_line_is_urgent( "[EXC] code=c0000005\n" ) );
    assert( !log_line_is_urgent( "[MEMUSE] used_mb=431\n" ) && !log_line_is_urgent( "[CMEM] on=1\n" ) );
    puts( "a hang leaves its trace: [STALL], [WAIT] and [HMAP] are written out at once" );
    return 0;
}
'''
result = run('urgent', urgent_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
for name, (old, new) in {'[STALL] buffered': ('!strncmp( line, "[STALL]", 7 ) || ', ''),
                         '[HMAP] buffered': ('!strncmp( line, "[HMAP]", 6 ) ||', '0 ||'),
                         '[WAIT] buffered': ('!strncmp( line, "[WAIT]", 6 ) ||', '0 ||')}.items():
    assert urgent_host.count(old) == 1, name
    result = run('urgent-' + name.replace(' ', '-').replace('[', '').replace(']', ''), urgent_host.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- The heap's reclaim never waits under a lock it takes ----
# horizon_file_pages_native_reclaim gives memory up for the runtime's own heap.
# It holds mapping_mutex and takes virtmemLock and horizon_trace's lock; a
# thread that holds virtmemLock -- not a nesting lock -- or horizon_trace's
# lock waited for itself, one that holds file_pages_mutex for a thread made
# under virtmemLock, whose svcMapMemory wrapper takes file_pages_mutex.
reclaim_host = r"""
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define min(a, b) ((a) < (b) ? (a) : (b))
/* libnx's Mutex: its word is the holder's handle. */
typedef struct { pthread_mutex_t m; unsigned int normal; } nx_mutex;
static _Thread_local unsigned int self_handle;
static unsigned int handles;
static unsigned int threadGetCurHandle( void )
{
    if (!self_handle) self_handle = 0x100 + __atomic_add_fetch( &handles, 1, __ATOMIC_RELAXED );
    return self_handle;
}
static int nx_lock( nx_mutex *x ) { int r = pthread_mutex_lock( &x->m ); x->normal = threadGetCurHandle(); return r; }
static int nx_trylock( nx_mutex *x ) { int r = pthread_mutex_trylock( &x->m ); if (!r) x->normal = threadGetCurHandle(); return r; }
static int nx_unlock( nx_mutex *x ) { x->normal = 0; return pthread_mutex_unlock( &x->m ); }
#define pthread_mutex_t nx_mutex
#define pthread_mutex_lock nx_lock
#define pthread_mutex_trylock nx_trylock
#define pthread_mutex_unlock nx_unlock
#define NX_INIT { PTHREAD_MUTEX_INITIALIZER, 0 }
static nx_mutex mapping_mutex = NX_INIT, file_pages_mutex = NX_INIT, horizon_trace_mutex = NX_INIT, virtmem = NX_INIT;
#define FILE_PAGES_CHUNK ((size_t)64 * 1024)
#define FILE_PAGES_BATCH ((size_t)16 * 1048576)
static struct { int pages; } file_pages;
static struct { unsigned long long native_calls, native_busy, native_refused, trimmed; } file_pages_profile;
static int backing_pages;
static size_t trim_next;
static BOOL file_pages_active( void ) { return FALSE; }
static BOOL cmem_active( void ) { return TRUE; }
static size_t horizon_pages_trim( int *pool ) { size_t t = trim_next; (void)pool; trim_next = 0; return t; }
static void file_pages_reclaim_locked( size_t size, BOOL try_store ) { (void)size; (void)try_store; }
""" + block(horizon, '__thread unsigned int wine_nx_virtmem_depth;', '__thread unsigned int wine_nx_virtmem_depth;') \
    + function(horizon, 'void wine_nx_virtmem_held(') + r"""
static void virtmemLock( void ) { nx_lock( &virtmem ); wine_nx_virtmem_held( 1 ); }
static void virtmemUnlock( void ) { wine_nx_virtmem_held( 0 ); nx_unlock( &virtmem ); }
/* What compression does here, as far as locks go: a restored chunk's backing
 * goes (free_backing: virtmemLock, and horizon_trace's lock for an alias). */
static size_t cmem_reclaim_locked( size_t size, BOOL may_probe )
{
    (void)may_probe;
    virtmemLock();
    virtmemUnlock();
    nx_lock( &horizon_trace_mutex );
    nx_unlock( &horizon_trace_mutex );
    trim_next = size;
    return size;
}
""" + maybe(horizon, 'static BOOL mutex_held_here(') + maybe(horizon, 'static BOOL native_reclaim_refused(') \
    + function(horizon, 'size_t horizon_file_pages_native_reclaim(') + r"""
static int fp_held, virtmem_held;
static pthread_cond_t step = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t steps = NX_INIT;
static void step_wait( int *flag )
{ nx_lock( &steps ); while (!*flag) pthread_cond_wait( &step, &steps.m ); nx_unlock( &steps ); }
static void step_set( int *flag )
{ nx_lock( &steps ); *flag = 1; pthread_cond_broadcast( &step ); nx_unlock( &steps ); }
/* threadCreate: virtmemLock, then the svcMapMemory wrapper's exclusion. */
static void *thread_create( void *arg )
{
    (void)arg;
    virtmemLock();
    step_set( &virtmem_held );
    step_wait( &fp_held );
    nx_lock( &file_pages_mutex );
    nx_unlock( &file_pages_mutex );
    virtmemUnlock();
    return NULL;
}
int main( void )
{
    pthread_t t;

    alarm( 20 );   /* a deadlock ends the test, red */
    /* Nothing held: memory is given up. */
    assert( horizon_file_pages_native_reclaim( 1048576 ) == 1048576 + FILE_PAGES_CHUNK );
    /* Under virtmemLock: refused, not waited for by itself. */
    virtmemLock();
    assert( !horizon_file_pages_native_reclaim( 1048576 ) );
    virtmemUnlock();
    /* Holding horizon_trace's lock: the same. */
    nx_lock( &horizon_trace_mutex );
    assert( !horizon_file_pages_native_reclaim( 1048576 ) );
    nx_unlock( &horizon_trace_mutex );
    /* Holding file_pages_mutex, while a thread made holds virtmemLock and
     * wants it: refused, and the thread goes on. */
    assert( !pthread_create( &t, NULL, thread_create, NULL ) );
    nx_lock( &file_pages_mutex );
    step_wait( &virtmem_held );
    step_set( &fp_held );
    assert( !horizon_file_pages_native_reclaim( 1048576 ) );
    nx_unlock( &file_pages_mutex );
    assert( !pthread_join( t, NULL ) );
    assert( file_pages_profile.native_refused == 3 && file_pages_profile.native_calls == 4 );
    /* mapping_mutex held elsewhere: not waited for. */
    nx_lock( &mapping_mutex );
    mapping_mutex.normal = 1;   /* another thread's */
    assert( !horizon_file_pages_native_reclaim( 1048576 ) && file_pages_profile.native_busy == 1 );
    nx_unlock( &mapping_mutex );
    alarm( 0 );
    puts( "the heap's reclaim: refused under virtmemLock, file_pages_mutex and horizon_trace's lock" );
    return 0;
}
"""
result = run('native-reclaim', reclaim_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
for name, (old, new) in {
        'reclaim under virtmemLock': ('    return wine_nx_virtmem_depth || ', '    return '),
        'reclaim holding file_pages_mutex': ('mutex_held_here( &file_pages_mutex ) ||', '0 ||'),
        'reclaim holding horizon_trace\'s lock': ('           mutex_held_here( &horizon_trace_mutex );', '           0;'),
        'no refusal': ('    if (native_reclaim_refused())\n', '    if (0)\n')}.items():
    assert reclaim_host.count(old) == 1, name
    result = run('native-reclaim-' + name.replace(' ', '-').replace("'", ''), reclaim_host.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
native_reclaim = function(horizon, 'size_t horizon_file_pages_native_reclaim(')
assert native_reclaim.index('if (native_reclaim_refused())') < native_reclaim.index('pthread_mutex_trylock( &mapping_mutex )')
assert 'native_refused=%llu' in function(horizon, 'int horizon_file_pages_report(')
print(f'Lock order check passed; scratch in {work}')
