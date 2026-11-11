#!/usr/bin/env python3
"""Horizon's futex wait (dlls/ntdll/unix/horizon.c, horizon_futex_wait) on the
host: a wait with an end, as one without, sleeps in slices of 250 ms and looks
for a quit between them, so a thread waiting out a long end (seven of them at
Megabonk's exit) still reaches its quit point; the slices add up to the end
asked for, a short wait is one sleep, and wakes, a changed word and a wait of
no time answer as before. The function is taken from the source as it is;
svcWaitForAddress is a Linux futex here and the system tick the monotonic
clock. Then makes sure each of a few mutants of it fails."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
# Another revision of the file (a mutant) can be given in WINE_NX_HORIZON_C.
source = Path(os.environ.get('WINE_NX_HORIZON_C', root / 'dlls/ntdll/unix/horizon.c')).read_text()
work = Path(tempfile.mkdtemp(prefix='futex-wait-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(name, text):
    match = re.search(r'^(?!\s)[^\n;{}=]*\b' + re.escape(name) + r'\(', text, re.M)
    start = match.start()
    end = text.index('{', match.end()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


fixture = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define CHECK( cond ) do { if (!(cond)) { fprintf( stderr, "line %d: %s\n", __LINE__, #cond ); exit( 1 ); } } while (0)

typedef uint32_t Result;
#define R_MODULE(rc) ((rc) & 0x1ff)
#define R_DESCRIPTION(rc) (((rc) >> 9) & 0x1fff)
#define R_SUCCEEDED(rc) ((rc) == 0)
enum { Module_Kernel = 1 };
enum { KernelError_TimedOut = 117, KernelError_InvalidState = 125 };
enum { ArbitrationType_WaitIfEqual = 1 };

static unsigned long long clock_ns( void )
{
    struct timespec t;
    clock_gettime( CLOCK_MONOTONIC, &t );
    return (unsigned long long)t.tv_sec * 1000000000ull + t.tv_nsec;
}
/* Horizon's 19.2 MHz system tick. */
static uint64_t armGetSystemTick( void ) { return clock_ns() * 12 / 625; }
static uint64_t armTicksToNs( uint64_t tick ) { return tick * 625 / 12; }

/* What each sleep asked for. */
static int sleeps;
static long long longest_sleep, first_sleep;
static Result svcWaitForAddress( void *address, uint32_t type, int32_t value, int64_t timeout )
{
    struct timespec ts = { timeout / 1000000000LL, timeout % 1000000000LL };
    (void)type;
    if (!__atomic_fetch_add( &sleeps, 1, __ATOMIC_SEQ_CST )) first_sleep = timeout;
    if (timeout > longest_sleep) longest_sleep = timeout;
    if (__atomic_load_n( (int *)address, __ATOMIC_SEQ_CST ) != value) return Module_Kernel | (KernelError_InvalidState << 9);
    if (!timeout) return Module_Kernel | (KernelError_TimedOut << 9);
    if (!syscall( SYS_futex, address, FUTEX_WAIT, value, &ts, NULL, 0 )) return 0;
    if (errno == ETIMEDOUT) return Module_Kernel | (KernelError_TimedOut << 9);
    if (errno == EAGAIN) return Module_Kernel | (KernelError_InvalidState << 9);
    return 0;
}

/* Weak, as horizon.c declares them; defined here, as the runtime defines them. */
extern volatile int wine_nx_quit_requested __attribute__((weak));
extern void wine_nx_quit_point( void ) __attribute__((weak));
volatile int wine_nx_quit_requested;
static unsigned long long quit_at;
/* A thread asked to end goes no further. */
void wine_nx_quit_point( void )
{
    quit_at = clock_ns();
    pthread_exit( NULL );
}
'''

test = r'''
static int word;
static long long wait_ns;
static unsigned long long started;
static int result, error;

static void *waiter( void *unused )
{
    (void)unused;
    result = horizon_futex_wait( &word, 0, wait_ns );
    error = errno;
    return NULL;
}

/* A thread waits; after 100 ms, change is made. Returns the ms until the
 * thread was done or at its quit point. */
static unsigned long long wait_with( long long ns, int quit )
{
    struct timespec limit;
    pthread_t thread;

    word = 0;
    wait_ns = ns;
    quit_at = 0;
    result = 12345;
    started = clock_ns();
    CHECK( !pthread_create( &thread, NULL, waiter, NULL ) );
    usleep( 100000 );
    if (quit) wine_nx_quit_requested = 1;
    else
    {
        __atomic_store_n( &word, 1, __ATOMIC_SEQ_CST );
        syscall( SYS_futex, &word, FUTEX_WAKE, 1, NULL, NULL, 0 );
    }
    clock_gettime( CLOCK_REALTIME, &limit );
    limit.tv_sec += 2;
    CHECK( !pthread_timedjoin_np( thread, NULL, &limit ) );
    wine_nx_quit_requested = 0;
    return ((quit ? quit_at : clock_ns()) - started) / 1000000;
}

static unsigned long long timed( long long ns, int *rc, int *err )
{
    unsigned long long start = clock_ns();
    sleeps = 0;
    longest_sleep = first_sleep = -1;
    word = 0;
    *rc = horizon_futex_wait( &word, 0, ns );
    *err = errno;
    return (clock_ns() - start) / 1000000;
}

int main( void )
{
    unsigned long long ms;
    int rc, err;

    /* Asked to quit while waiting with an end ten seconds away. */
    ms = wait_with( 10000000000LL, 1 );
    printf( "quit in a 10 s wait: at the quit point after %llu ms\n", ms );
    CHECK( quit_at && result == 12345 && ms >= 100 && ms < 400 );

    /* And without an end, as before. */
    ms = wait_with( -1, 1 );
    printf( "quit in a wait without an end: at the quit point after %llu ms\n", ms );
    CHECK( quit_at && result == 12345 && ms >= 100 && ms < 400 );

    /* Woken in a long wait with an end. */
    ms = wait_with( 10000000000LL, 0 );
    printf( "woken in a 10 s wait: after %llu ms, %d\n", ms, result );
    CHECK( !quit_at && ms < 400 && (result == 0 || (result == -1 && error == EAGAIN)) );

    /* No one comes: the end is kept, in slices of 250 ms at most. */
    ms = timed( 600000000LL, &rc, &err );
    printf( "600 ms wait: timed out after %llu ms in %d sleeps, the longest %lld ms\n", ms, sleeps,
            longest_sleep / 1000000 );
    CHECK( rc == -1 && err == ETIMEDOUT && ms >= 600 && ms < 680 && sleeps >= 3 && longest_sleep <= 250000000LL );
    ms = timed( 1300000000LL, &rc, &err );
    printf( "1.3 s wait: timed out after %llu ms in %d sleeps\n", ms, sleeps );
    CHECK( rc == -1 && err == ETIMEDOUT && ms >= 1300 && ms < 1400 && sleeps >= 6 && longest_sleep <= 250000000LL );

    /* A short wait is one sleep of what was asked, as before. */
    ms = timed( 50000000LL, &rc, &err );
    CHECK( rc == -1 && err == ETIMEDOUT && ms >= 50 && ms < 120 && sleeps == 1 && first_sleep == 50000000LL );
    ms = timed( 250000000LL, &rc, &err );
    CHECK( rc == -1 && err == ETIMEDOUT && ms >= 250 && ms < 330 && sleeps == 1 && first_sleep == 250000000LL );
    ms = timed( 0, &rc, &err );
    CHECK( rc == -1 && err == ETIMEDOUT && ms < 20 && sleeps == 1 && first_sleep == 0 );
    printf( "short waits: one sleep each, of what was asked\n" );

    /* A word that is not the value: at once. */
    word = 1;
    sleeps = 0;
    CHECK( horizon_futex_wait( &word, 0, 10000000000LL ) == -1 && errno == EAGAIN && sleeps == 1 );
    printf( "a changed word: EAGAIN at once\n" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(fixture + function('horizon_futex_wait', text) + test)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-pthread',
                    str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired as stuck:  # a wait that never ends fails too
        return subprocess.CompletedProcess(stuck.cmd, -1, stuck.stdout or '', 'still waiting after 60 s')


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

body = function('horizon_futex_wait', source)
mutants = {
    'one sleep for a wait with an end': ('    if (timeout_ns > slice)\n', '    if (0)\n'),
    'slices not cut to the end': ('deadline - now < (unsigned long long)slice ? deadline - now : slice', 'slice'),
    'the end given up after a slice': ('(!deadline || wait < slice)', '1'),
    'the end never reached': ('(!deadline || wait < slice)', '(!deadline)'),
    'no look for a quit': ('        if (&wine_nx_quit_requested && wine_nx_quit_requested && &wine_nx_quit_point) '
                           'wine_nx_quit_point();\n', ''),
    'a short wait sliced from its start': ('    if (timeout_ns > slice)\n', '    if (timeout_ns >= 0)\n'),
}
for name, (old, new) in mutants.items():
    assert body.count(old) == 1, name
    result = run(name.replace(' ', '-'), source.replace(body, body.replace(old, new)))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Horizon futex wait check passed; scratch in {work}')
