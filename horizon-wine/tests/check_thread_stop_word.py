#!/usr/bin/env python3
"""Run the runtime's per-thread stop word (thread_profile.c) on the host.

SuspendThread of a thread asleep inside a system call (a worker in
NtWaitForAlertByThreadId, Megabonk's hang) must give its registers at once,
and the thread, woken meanwhile, must stay stopped until it is resumed. The
functions are taken from the source as they are; Horizon's address
arbitration is Linux futexes here."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'horizon-wine/source/thread_profile.c').read_text()


def function(name):
    match = re.search(r'^(?!\s)[^\n;{}=]*\b' + re.escape(name) + r'\(', source, re.M)
    start = match.start()
    end = source.index('{', match.end()) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


defines = '\n'.join(re.findall(r'^#define (?:WINE_NX_STOP_\w+|NX_PROF_MAX_THREADS) .*', source, re.M))
names = ('wine_nx_thread_stop_request', 'stop_state', 'stop_signal', 'wait_while_held', 'take_changed',
         'wine_nx_kernel_enter', 'wine_nx_kernel_leave', 'wine_nx_suspend_requested', 'registered_locked',
         'wine_nx_thread_state', 'wine_nx_thread_hold', 'wine_nx_thread_signal', 'wine_nx_thread_release',
         'wine_nx_thread_wait_change', 'wine_nx_stop_sleep')

fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef unsigned int Handle;
typedef int64_t s64;
enum { SignalType_Signal, ArbitrationType_WaitIfEqual };

static long futex( volatile int *addr, int op, int value, const struct timespec *timeout )
{
    return syscall( SYS_futex, (int *)addr, op, value, timeout, NULL, 0 );
}
static void svcSignalToAddress( void *addr, int type, int value, int count )
{
    (void)type; (void)value; (void)count;
    futex( addr, FUTEX_WAKE, 0x7fffffff, NULL );
}
static int horizon_futex_wait( const int *addr, int value, long long timeout_ns )
{
    struct timespec ts = { timeout_ns / 1000000000LL, timeout_ns % 1000000000LL };
    if (timeout_ns < 0) timeout_ns = 250000000LL, ts.tv_sec = 0, ts.tv_nsec = timeout_ns;
    return futex( (volatile int *)addr, FUTEX_WAIT, value, &ts ) ? -1 : 0;
}
static void svcWaitForAddress( void *addr, int type, int value, s64 ns )
{
    (void)type;
    horizon_futex_wait( addr, value, ns );
}
static void svcSleepThread( s64 ns )
{
    struct timespec ts = { ns / 1000000000LL, ns % 1000000000LL };
    nanosleep( &ts, NULL );
}

struct nx_prof_thread
{
    Handle handle;
    unsigned int tid;
    uint64_t teb;
    volatile int stop[2];
    const void * volatile frame;
    const void * volatile changed_contexts;
};
@DEFINES@
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];
__thread volatile int *wine_nx_stop_word;
static __thread struct nx_prof_thread *self_thread;

@FUNCTIONS@

/* ---- the test ---- */
static unsigned long long ms( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

static int teb_of_worker, failures;
static const char frame_of_call[64];
static const char changed_registers[64];
static volatile int alert, entered, woke, left, phase;
static const void *left_with;

static void check( const char *name, int ok )
{
    printf( "%s %s\n", ok ? "PASS" : "FAIL", name );
    failures += !ok;
}

static void *worker( void *arg )
{
    (void)arg;
    registry[1].handle = 7;
    registry[1].tid = 0x10;
    registry[1].teb = (uintptr_t)&teb_of_worker;
    wine_nx_stop_word = registry[1].stop;
    self_thread = &registry[1];

    /* 1: a system call that sleeps until it is alerted (NtWaitForAlertByThreadId). */
    left_with = wine_nx_kernel_enter( frame_of_call );
    __atomic_store_n( &entered, 1, __ATOMIC_SEQ_CST );
    while (!__atomic_load_n( &alert, __ATOMIC_SEQ_CST )) horizon_futex_wait( (const int *)&alert, 0, 1000000 );
    __atomic_store_n( &woke, 1, __ATOMIC_SEQ_CST );
    left_with = wine_nx_kernel_leave();
    __atomic_store_n( &left, 1, __ATOMIC_SEQ_CST );

    /* 2: suspended before its next call: it stops on the way in. */
    while (__atomic_load_n( &phase, __ATOMIC_SEQ_CST ) < 2) svcSleepThread( 1000000 );
    left_with = wine_nx_kernel_enter( frame_of_call );
    __atomic_store_n( &entered, 2, __ATOMIC_SEQ_CST );
    left_with = wine_nx_kernel_leave();
    __atomic_store_n( &left, 2, __ATOMIC_SEQ_CST );

    /* 3: ended while it is held on its way out. */
    while (__atomic_load_n( &phase, __ATOMIC_SEQ_CST ) < 3) svcSleepThread( 1000000 );
    wine_nx_kernel_enter( frame_of_call );
    __atomic_store_n( &entered, 3, __ATOMIC_SEQ_CST );
    while (__atomic_load_n( &phase, __ATOMIC_SEQ_CST ) < 4) svcSleepThread( 1000000 );
    wine_nx_kernel_leave();
    __atomic_store_n( &left, 3, __ATOMIC_SEQ_CST );

    /* 4: suspended inside a call before anyone held it: it stops on the way out by itself. */
    while (__atomic_load_n( &phase, __ATOMIC_SEQ_CST ) < 5) svcSleepThread( 1000000 );
    wine_nx_kernel_enter( frame_of_call );
    __atomic_store_n( &entered, 4, __ATOMIC_SEQ_CST );
    while (__atomic_load_n( &phase, __ATOMIC_SEQ_CST ) < 6) svcSleepThread( 1000000 );
    wine_nx_kernel_leave();
    __atomic_store_n( &left, 4, __ATOMIC_SEQ_CST );
    return NULL;
}

/* The shape of horizon_server_handle_get_thread_context's wait: hold, or wait for the word to change. */
static int get_context( const void **frame, unsigned long long limit_ms )
{
    unsigned long long start = ms();
    int changed = 0, state;

    while (!wine_nx_thread_hold( &teb_of_worker, 0x10, frame, &changed ))
    {
        if (ms() - start > limit_ms) return 0;
        if ((state = wine_nx_thread_state( &teb_of_worker, 0x10, NULL )) < 0) return 0;
        if (!(state & (WINE_NX_STOP_KERNEL | WINE_NX_STOP_HELD)))
            wine_nx_thread_wait_change( &teb_of_worker, 0x10, state );
    }
    return 1;
}

static void wait_for( volatile int *flag, int value )
{
    unsigned long long start = ms();
    while (__atomic_load_n( flag, __ATOMIC_SEQ_CST ) < value && ms() - start < 5000) svcSleepThread( 1000000 );
}

int main( void )
{
    const void *frame = NULL;
    pthread_t thread;

    alarm( 30 );
    pthread_create( &thread, NULL, worker, NULL );
    wait_for( &entered, 1 );
    svcSleepThread( 20000000 );

    /* 1 */
    check( "suspend-request-found", wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_SUSPEND, 0, 0, NULL ) );
    check( "sleeping-thread-registers-at-once", get_context( &frame, 100 ) && frame == frame_of_call );
    __atomic_store_n( &alert, 1, __ATOMIC_SEQ_CST );
    futex( &alert, FUTEX_WAKE, 1, NULL );
    wait_for( &woke, 1 );
    svcSleepThread( 100000000 );
    check( "woken-thread-stays-stopped", woke == 1 && left == 0 );
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, 0, WINE_NX_STOP_SUSPEND, 0, NULL );
    wine_nx_thread_release( &teb_of_worker, 0x10, changed_registers );
    wait_for( &left, 1 );
    check( "resumed-thread-goes-on-with-set-registers", left == 1 && left_with == changed_registers );

    /* 2 */
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_SUSPEND, 0, 0, NULL );
    __atomic_store_n( &phase, 2, __ATOMIC_SEQ_CST );
    check( "thread-entering-a-call-is-held", get_context( &frame, 2000 ) && frame == frame_of_call );
    svcSleepThread( 50000000 );
    check( "held-on-the-way-in", entered == 1 );
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, 0, WINE_NX_STOP_SUSPEND, 0, NULL );
    wine_nx_thread_release( &teb_of_worker, 0x10, NULL );
    wait_for( &left, 2 );
    check( "resumed-on-the-way-in", entered == 2 && left == 2 && !left_with );

    /* 3 */
    __atomic_store_n( &phase, 3, __ATOMIC_SEQ_CST );
    wait_for( &entered, 3 );
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_SUSPEND, 0, 0, NULL );
    check( "held-again", get_context( &frame, 2000 ) );
    __atomic_store_n( &phase, 4, __ATOMIC_SEQ_CST );
    svcSleepThread( 50000000 );
    check( "held-on-the-way-out", left == 2 );
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_END, WINE_NX_STOP_SUSPEND, 3, NULL );
    wait_for( &left, 3 );
    check( "end-request-lets-a-held-thread-out", left == 3 && registry[1].stop[1] == 3 );

    /* 4 */
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, 0, WINE_NX_STOP_END, 0, NULL );
    __atomic_store_n( &phase, 5, __ATOMIC_SEQ_CST );
    wait_for( &entered, 4 );
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_SUSPEND, 0, 0, NULL );
    __atomic_store_n( &phase, 6, __ATOMIC_SEQ_CST );
    svcSleepThread( 100000000 );
    check( "suspended-in-a-call-stops-on-the-way-out", left == 3 );
    check( "and-is-held-there", get_context( &frame, 100 ) && frame == frame_of_call );
    wine_nx_thread_stop_request( &teb_of_worker, 0x10, 0, WINE_NX_STOP_SUSPEND, 0, NULL );
    wine_nx_thread_release( &teb_of_worker, 0x10, NULL );
    wait_for( &left, 4 );
    check( "and-goes-on-when-resumed", left == 4 );

    pthread_join( thread, NULL );
    printf( "stop word: %d failures\n", failures );
    return failures != 0;
}
'''

code = fixture.replace('@DEFINES@', defines).replace('@FUNCTIONS@', ''.join(function(n) for n in names))
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'stop_word.c'
    c.write_text(code)
    for sanitizer in ('address,undefined', 'thread'):
        exe = Path(directory) / ('stop_word_' + sanitizer.split(',')[0])
        subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                        '-Wno-unused-function', '-pthread', '-fsanitize=' + sanitizer, str(c), '-o', str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)
