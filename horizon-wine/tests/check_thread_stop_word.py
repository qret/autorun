#!/usr/bin/env python3
"""Run the runtime's per-thread stop word (thread_profile.c) on the host.

SuspendThread of a thread asleep inside a system call (a worker in
NtWaitForAlertByThreadId, Megabonk's hang) must give its registers at once,
and the thread, woken meanwhile, must stay stopped until it is resumed. The
functions are taken from the source as they are; Horizon's address
arbitration is Linux futexes here. Also where a thread asked to end may
end (end_point, wine_nx_stop_point and the exception handler's check). And a
quit: a thread held in a call, as a garbage collector leaves the threads it
stopped, goes to its quit point, and a thread paused by the kernel is let go
(Megabonk's exit to the HOME menu)."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
# Another revision of the file (a mutant) can be given in WINE_NX_THREAD_PROFILE.
source = Path(os.environ.get('WINE_NX_THREAD_PROFILE', root / 'horizon-wine/source/thread_profile.c')).read_text()


def function(name, text=source):
    match = re.search(r'^(?!\s)[^\n;{}=]*\b' + re.escape(name) + r'\(', text, re.M)
    start = match.start()
    end = text.index('{', match.end()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


defines = '\n'.join(re.findall(r'^#define (?:WINE_NX_STOP_\w+|NX_END_\w+|NX_PROF_MAX_THREADS) .*', source, re.M))
names = ('wine_nx_thread_stop_request', 'stop_state', 'stop_signal', 'wait_while_held', 'take_changed',
         'wine_nx_kernel_enter', 'wine_nx_kernel_leave', 'wine_nx_suspend_requested', 'registered_locked',
         'wine_nx_thread_state', 'wine_nx_thread_hold', 'wine_nx_thread_signal', 'wine_nx_thread_release',
         'wine_nx_thread_wait_change', 'wine_nx_stop_sleep', 'wine_nx_thread_pause',
         'wine_nx_threads_report_ending', 'wine_nx_threads_wake', 'wine_nx_threads_unpause')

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
/* Waits with no timeout wake every 250 ms unless forever_waits says they must
 * be woken, as on Horizon. */
static int forever_waits;
static int horizon_futex_wait( const int *addr, int value, long long timeout_ns )
{
    struct timespec ts = { timeout_ns / 1000000000LL, timeout_ns % 1000000000LL };
    if (timeout_ns < 0 && forever_waits) return futex( (volatile int *)addr, FUTEX_WAIT, value, NULL ) ? -1 : 0;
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
    char kind;
    uint64_t teb;
    volatile int stop[2];
    const void * volatile frame;
    const void * volatile changed_contexts;
    uint64_t end_since;
    unsigned int end_reports;
};
/* The look at its core a system call makes (check_thread_cores.py). */
static void core_note( struct nx_prof_thread *thread ) { (void)thread; }
@DEFINES@
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];
__thread volatile int *wine_nx_stop_word;
__thread const void *wine_nx_kernel_frame;
static __thread struct nx_prof_thread *self_thread;

/* The kernel's pause, for wine_nx_thread_pause: whether the registry's lock
 * was held at each pause and at each letting go. */
typedef unsigned int Result;
#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
enum { ThreadActivity_Runnable, ThreadActivity_Paused };
typedef struct { struct { uint64_t x; } pc; } ThreadContext;
static uint64_t paused_pc;
static int pauses, unpauses, locked_pauses, locked_unpauses;
static Handle unpaused[32];

static int registry_locked( void )
{
    if (pthread_mutex_trylock( &registry_mutex )) return 1;
    pthread_mutex_unlock( &registry_mutex );
    return 0;
}
static Result svcSetThreadActivity( Handle handle, int activity )
{
    if (activity == ThreadActivity_Paused) pauses++, locked_pauses += registry_locked();
    else
    {
        if (unpauses < 32) unpaused[unpauses] = handle;
        unpauses++, locked_unpauses += registry_locked();
    }
    return 0;
}
static Result svcGetThreadContext3( ThreadContext *context, Handle handle )
{
    (void)handle;
    context->pc.x = paused_pc;
    return 0;
}
static int wine_nx_in_runtime_code( uint64_t address ) { return address >= 0x1000 && address < 0x2000; }
static Handle threadGetCurHandle( void ) { return 5; }
static Result svcCancelSynchronization( Handle handle ) { (void)handle; return 0; }

/* runtime.c's quit: the point counts its callers, then ends the thread or,
 * for a quit given up, clears the request and returns. */
volatile int wine_nx_quit_requested;
static volatile int quit_points, quit_ends;
void wine_nx_quit_point( void )
{
    __atomic_add_fetch( &quit_points, 1, __ATOMIC_SEQ_CST );
    if (__atomic_load_n( &quit_ends, __ATOMIC_SEQ_CST )) pthread_exit( NULL );
    __atomic_store_n( &wine_nx_quit_requested, 0, __ATOMIC_SEQ_CST );
}

/* The clock (one tick a nanosecond here) and the log, for the [TERMINATE] lines. */
static uint64_t ticks;
static int traces;
static char last_trace[128];
static uint64_t armGetSystemTick( void ) { return __atomic_load_n( &ticks, __ATOMIC_SEQ_CST ); }
static uint64_t armTicksToNs( uint64_t tick ) { return tick; }
static void wine_nx_runtime_trace( const char *msg )
{
    traces++;
    snprintf( last_trace, sizeof(last_trace), "%s", msg );
}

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

/* 7: held on its way out of a call (a collector's stopped thread) when the program quits. */
static int teb_of_quitter;
static volatile int quit_entered, quit_alert, quit_left;
static void *held_worker( void *arg )
{
    (void)arg;
    registry[3].handle = 9;
    registry[3].tid = 0x18;
    registry[3].teb = (uintptr_t)&teb_of_quitter;
    wine_nx_stop_word = registry[3].stop;
    self_thread = &registry[3];
    wine_nx_kernel_enter( frame_of_call );
    __atomic_store_n( &quit_entered, 1, __ATOMIC_SEQ_CST );
    while (!__atomic_load_n( &quit_alert, __ATOMIC_SEQ_CST )) horizon_futex_wait( (const int *)&quit_alert, 0, 1000000 );
    wine_nx_kernel_leave();
    __atomic_store_n( &quit_left, 1, __ATOMIC_SEQ_CST );
    return NULL;
}

/* 7b: suspended before its next call, so held on the way in. */
static int teb_of_entering;
static volatile int entering_ready, entering_go, entering_in, entering_out;
static void *entering_worker( void *arg )
{
    (void)arg;
    registry[6].handle = 13;
    registry[6].tid = 0x1c;
    registry[6].teb = (uintptr_t)&teb_of_entering;
    wine_nx_stop_word = registry[6].stop;
    self_thread = &registry[6];
    __atomic_store_n( &entering_ready, 1, __ATOMIC_SEQ_CST );
    while (!__atomic_load_n( &entering_go, __ATOMIC_SEQ_CST )) svcSleepThread( 1000000 );
    wine_nx_kernel_enter( frame_of_call );
    __atomic_store_n( &entering_in, 1, __ATOMIC_SEQ_CST );
    wine_nx_kernel_leave();
    __atomic_store_n( &entering_out, 1, __ATOMIC_SEQ_CST );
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

    /* 5: the server pauses a thread through the kernel: the registry's lock is
     * taken before the pause, and a thread in the runtime's code is let go
     * before the lock is. */
    {
        ThreadContext kernel;
        Handle handle;

        paused_pc = 0x40000000;
        handle = wine_nx_thread_pause( &teb_of_worker, 0x10, &kernel, &frame );
        check( "paused-in-the-programs-code", handle == 7 && !frame && pauses == 1 && !unpauses );
        check( "registry-locked-before-the-pause", locked_pauses == 1 );
        registry[1].stop[0] = WINE_NX_STOP_KERNEL;  /* inside a call, not leaving one */
        paused_pc = 0x1800;
        handle = wine_nx_thread_pause( &teb_of_worker, 0x10, &kernel, &frame );
        check( "let-go-in-the-runtimes-code", !handle && !frame && pauses == 2 && unpauses == 1 );
        check( "let-go-before-the-registry-is", locked_pauses == 2 && locked_unpauses == 1 );
        registry[1].stop[0] = WINE_NX_STOP_LEAVING;
        registry[1].frame = frame_of_call;
        handle = wine_nx_thread_pause( &teb_of_worker, 0x10, &kernel, &frame );
        check( "paused-leaving-a-call", handle == 7 && frame == frame_of_call && unpauses == 1 );
        check( "no-pause-of-an-unknown-thread", !wine_nx_thread_pause( &teb_of_worker, 0x11, &kernel, &frame ) &&
               pauses == 3 );
    }

    /* 6: a thread asked to end that still runs (counting in a loop) is named
     * in the log every 5 s, at most 6 times. */
    {
        int i;

        ticks = 1000;
        registry[1].stop[0] = 0;
        wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_END, 0, 9, NULL );
        ticks += 3000000000ull;
        wine_nx_threads_report_ending();
        check( "ending-thread-not-named-at-once", !traces );
        ticks += 2500000000ull;
        wine_nx_threads_report_ending();
        check( "ending-thread-named-after-5-s",
               traces == 1 && !strcmp( last_trace, "[TERMINATE] tid=0010 still running after 5 s" ) );
        wine_nx_threads_report_ending();
        check( "named-once-a-period", traces == 1 );
        wine_nx_thread_stop_request( &teb_of_worker, 0x10, WINE_NX_STOP_END, 0, 9, NULL );
        ticks += 5000000000ull;
        wine_nx_threads_report_ending();
        check( "asking-again-keeps-the-clock", traces == 2 && strstr( last_trace, "after 10 s" ) );
        for (i = 0; i < 40; i++)
        {
            ticks += 2000000000ull;
            wine_nx_threads_report_ending();
        }
        check( "named-at-most-6-times", traces == 6 && strstr( last_trace, "after 30 s" ) );
        registry[2] = registry[1];
        registry[2].tid = 0x14;
        registry[2].end_reports = 0;
        registry[2].handle = 0;
        wine_nx_threads_report_ending();
        check( "an-ended-thread-is-not-named", traces == 6 );
    }

    /* 7: a quit while a thread is held: it stops at its quit point, stays held
     * when the quit is given up, and ends when the quit goes on. Waits here
     * last for ever, so only a signal reaches the held thread. */
    {
        const void *held_frame = NULL;
        struct timespec deadline;
        int changed = 0, i, expected = 0, compositor = 0;

        forever_waits = 1;
        pthread_create( &thread, NULL, held_worker, NULL );
        wait_for( &quit_entered, 1 );
        svcSleepThread( 20000000 );
        wine_nx_thread_stop_request( &teb_of_quitter, 0x18, WINE_NX_STOP_SUSPEND, 0, 0, NULL );
        check( "quitter-held-in-its-call", wine_nx_thread_hold( &teb_of_quitter, 0x18, &held_frame, &changed ) &&
               held_frame == frame_of_call );
        __atomic_store_n( &quit_alert, 1, __ATOMIC_SEQ_CST );
        svcSleepThread( 50000000 );
        check( "quitter-held-on-its-way-out", !__atomic_load_n( &quit_left, __ATOMIC_SEQ_CST ) &&
               !__atomic_load_n( &quit_points, __ATOMIC_SEQ_CST ) );

        __atomic_store_n( &wine_nx_quit_requested, 1, __ATOMIC_SEQ_CST );
        wine_nx_threads_wake();
        wait_for( &quit_points, 1 );
        svcSleepThread( 50000000 );
        check( "held-thread-goes-to-its-quit-point", __atomic_load_n( &quit_points, __ATOMIC_SEQ_CST ) == 1 );
        check( "a-quit-given-up-leaves-it-held", !__atomic_load_n( &quit_left, __ATOMIC_SEQ_CST ) &&
               (stop_state( &registry[3] ) & WINE_NX_STOP_HELD) );

        __atomic_store_n( &quit_ends, 1, __ATOMIC_SEQ_CST );
        __atomic_store_n( &wine_nx_quit_requested, 1, __ATOMIC_SEQ_CST );
        wine_nx_threads_wake();
        wait_for( &quit_points, 2 );
        clock_gettime( CLOCK_REALTIME, &deadline );
        deadline.tv_sec += 2;
        check( "held-thread-ends-at-the-quit", !pthread_timedjoin_np( thread, NULL, &deadline ) &&
               __atomic_load_n( &quit_points, __ATOMIC_SEQ_CST ) == 2 && !quit_left );

        /* 7b: held on the way in, a quit given up must not let it into its call. */
        __atomic_store_n( &quit_ends, 0, __ATOMIC_SEQ_CST );
        __atomic_store_n( &wine_nx_quit_requested, 0, __ATOMIC_SEQ_CST );  /* the ended thread left it set */
        pthread_create( &thread, NULL, entering_worker, NULL );
        wait_for( &entering_ready, 1 );
        wine_nx_thread_stop_request( &teb_of_entering, 0x1c, WINE_NX_STOP_SUSPEND, 0, 0, NULL );
        __atomic_store_n( &entering_go, 1, __ATOMIC_SEQ_CST );
        svcSleepThread( 50000000 );
        check( "entering-thread-held-on-the-way-in", !__atomic_load_n( &entering_in, __ATOMIC_SEQ_CST ) );
        __atomic_store_n( &wine_nx_quit_requested, 1, __ATOMIC_SEQ_CST );
        wine_nx_threads_wake();
        wait_for( &quit_points, 3 );
        svcSleepThread( 50000000 );
        check( "a-quit-given-up-keeps-it-out-of-its-call", __atomic_load_n( &quit_points, __ATOMIC_SEQ_CST ) == 3 &&
               !__atomic_load_n( &entering_in, __ATOMIC_SEQ_CST ) );
        wine_nx_thread_stop_request( &teb_of_entering, 0x1c, 0, WINE_NX_STOP_SUSPEND, 0, NULL );
        wine_nx_thread_release( &teb_of_entering, 0x1c, NULL );
        clock_gettime( CLOCK_REALTIME, &deadline );
        deadline.tv_sec += 2;
        check( "and-resumed-it-goes-on", !pthread_timedjoin_np( thread, NULL, &deadline ) && entering_in &&
               entering_out );
        forever_waits = 0;

        /* Threads the kernel paused for SuspendThread go on, the presenter
         * and this thread aside. */
        registry[4].handle = 11;
        registry[4].kind = 'c';
        registry[5].handle = 5;
        for (i = 0; i < NX_PROF_MAX_THREADS; i++)
            if (registry[i].handle && registry[i].handle != 5 && registry[i].kind != 'c') expected++;
        unpauses = 0;
        check( "quit-lets-paused-threads-go", (int)wine_nx_threads_unpause() == expected && unpauses == expected );
        for (i = 0; i < unpauses && i < 32; i++) compositor += unpaused[i] == 11 || unpaused[i] == 5;
        check( "presenter-and-self-not-touched", expected > 0 && !compositor );
    }
    printf( "stop word: %d failures\n", failures );
    return failures != 0;
}
'''

# Where a thread asked to end (TerminateThread) may end: only where the program
# itself made the system call (it has a frame), or at an exception in the
# program's code; never in the emulator's own calls or in the runtime's code,
# where it may hold locks.
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()

end_fixture = r'''
#define _GNU_SOURCE
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef void *HANDLE;
typedef long NTSTATUS;
typedef int64_t s64;
typedef struct { int registers[8]; } CONTEXT;
typedef struct { struct { uint64_t x; } pc; } ThreadExceptionDump;
enum { ArbitrationType_WaitIfEqual };
#define HORIZON_STOP_END 2
@DEFINES@
__thread volatile int *wine_nx_stop_word;
__thread const void *wine_nx_kernel_frame;
static int terminated, terminated_code, exit_on_terminate;

static HANDLE GetCurrentThread( void ) { return (HANDLE)~(uintptr_t)1; }
static NTSTATUS NtTerminateThread( HANDLE handle, NTSTATUS code )
{
    (void)handle;
    terminated++;
    terminated_code = code;
    if (exit_on_terminate) pthread_exit( NULL );
    return 0;
}
static int horizon_capture_context( CONTEXT *context ) { (void)context; return 1; }
static void wait_suspend( CONTEXT *context ) { (void)context; }
static BOOL program_frame( const void *frame ) { (void)frame; return TRUE; }
static int runtime_code( uint64_t address ) { return address >= 0x1000 && address < 0x2000; }
static int (*wine_nx_in_runtime_code)( uint64_t address ) = runtime_code;
static void svcWaitForAddress( void *addr, int type, int value, s64 ns )
{
    struct timespec ts = { ns / 1000000000LL, ns % 1000000000LL };
    (void)type;
    syscall( SYS_futex, (int *)addr, FUTEX_WAIT, value, &ts, NULL, 0 );
}
static void svcSleepThread( s64 ns )
{
    struct timespec ts = { ns / 1000000000LL, ns % 1000000000LL };
    nanosleep( &ts, NULL );
}

@FUNCTIONS@

static int failures;
static volatile int word[2];
static const char frame_of_call[64];

static void check( const char *name, int ok )
{
    printf( "%s %s\n", ok ? "PASS" : "FAIL", name );
    failures += !ok;
}

static unsigned long long ms( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

static void *ended_at_an_exception( void *arg )
{
    (void)arg;
    wine_nx_stop_word = word;
    wine_nx_kernel_frame = NULL;
    wine_nx_stop_end();
    return NULL;
}

int main( void )
{
    ThreadExceptionDump dump;
    unsigned long long start;
    pthread_t thread;

    alarm( 30 );
    wine_nx_stop_word = word;
    word[1] = 7;
    word[0] = WINE_NX_STOP_END;

    /* The emulator's own call (no program frame), as FEX makes under its locks. */
    wine_nx_kernel_frame = NULL;
    wine_nx_stop_point();
    check( "end-skipped-in-the-emulators-own-call", terminated == 0 );
    end_point( FALSE );
    check( "end-skipped-on-the-way-in-and-out-of-its-call", terminated == 0 );
    start = ms();
    wine_nx_stop_sleep( 60000000LL );
    check( "the-emulators-sleep-still-sleeps", ms() - start >= 40 );

    /* The program's call. */
    wine_nx_kernel_frame = frame_of_call;
    start = ms();
    wine_nx_stop_sleep( 2000000000LL );
    check( "the-programs-sleep-returns-at-once", ms() - start < 500 );
    wine_nx_stop_point();
    check( "ended-in-the-programs-call", terminated == 1 && terminated_code == 7 );
    end_point( TRUE );
    check( "ended-on-the-way-in-and-out-of-its-call", terminated == 2 );

    /* An exception in the program's code takes the thread to wine_nx_stop_end. */
    exit_on_terminate = 1;
    pthread_create( &thread, NULL, ended_at_an_exception, NULL );
    pthread_join( thread, NULL );
    exit_on_terminate = 0;
    check( "ended-at-an-exception-without-a-frame", terminated == 3 );

    dump.pc.x = 0x1800;
    check( "not-ended-at-an-exception-in-the-runtime", !horizon_exception_ends_thread( &dump ) );
    dump.pc.x = 0x40000000;
    check( "ended-at-an-exception-in-the-program", horizon_exception_ends_thread( &dump ) );
    word[0] = 0;
    check( "not-ended-unless-asked", !horizon_exception_ends_thread( &dump ) );

    printf( "end points: %d failures\n", failures );
    return failures != 0;
}
'''

failures = []


def source_check(name, ok):
    print(('PASS ' if ok else 'FAIL ') + name, flush=True)
    if not ok:
        failures.append(name)


handler = function('__libnx_exception_handler', horizon)
ends_at = handler.find('horizon_exception_ends_thread(')
source_check('exception-end-asked-after-the-alias-window-lazy-commit-and-transient-handlers',
             ends_at > 0 and 'HORIZON_STOP_END' not in handler and
             all(0 < handler.find(h + '(') < ends_at for h in
                 ('horizon_redirect_alias_window', 'horizon_commit_lazy_fault', 'horizon_transient_page_fault')))
dispatch = function('wine_nx_do_syscall', signal)
source_check('system-call-ends-only-with-the-programs-frame',
             dispatch.count('end_point( program )') == 2 and 'end_point()' not in dispatch and
             re.search(r'enter_kernel\( frame \);\s*BOOL program = wine_nx_kernel_frame != NULL;', dispatch)
             is not None)
# Nothing that takes a lock after the pause in the server (malloc, the registry).
freeze = function('horizon_server_freeze_locked', horizon)
pause_at = freeze.find('wine_nx_thread_pause(')
source_check('freeze-allocates-and-locks-before-the-pause',
             0 < freeze.find('malloc(') < pause_at and 0 < freeze.find('calloc(') < pause_at and
             not any(f in freeze[pause_at:] for f in ('alloc(', 'horizon_server_stop_request_locked(',
                                                      'wine_nx_thread_state(', 'svcSetThreadActivity(')))
# A 32-bit thread is not ended from outside (FEX's own calls come under its
# locks), even when the fork's wow64.dll and FEX let it be paused or held:
# TerminateThread refuses every one.
terminate = function('horizon_server_handle_terminate_thread', horizon)
wow64 = terminate.find('if (horizon_server_is_wow64( object ))')
end_request = terminate.find('HORIZON_STOP_END')
source_check('32-bit-thread-is-not-ended-from-outside',
             0 < wow64 < end_request and 'status = HORIZON_STATUS_NOT_SUPPORTED;' in terminate[wow64:end_request])


def definition(name, text):
    """A function's body, skipping its prototypes."""
    start = re.search(r'^\w[^\n;{}=]*\b' + re.escape(name) + r'\([^;{]*\)\n\{', text, re.M).start()
    return text[start:text.index('\n}\n', start)]


# A quit lets the threads the kernel paused for SuspendThread go on, when it is
# asked for and again while the thread that started the program waits.
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
request_quit = definition('wine_nx_request_quit', runtime)
quit_point = definition('wine_nx_quit_point', runtime)
source_check('quit-lets-paused-threads-go-when-asked-and-while-waiting',
             'wine_nx_threads_unpause()' in request_quit and
             0 < quit_point.find('wine_nx_threads_unpause()') < quit_point.find('[QUIT] %d of the program'))

end_code = end_fixture.replace('@DEFINES@', defines).replace(
    '@FUNCTIONS@', function('end_point', signal) + function('wine_nx_stop_point', signal) +
    function('wine_nx_stop_end', signal) + function('wine_nx_stop_sleep') +
    function('horizon_exception_ends_thread', horizon))

code = fixture.replace('@DEFINES@', defines).replace('@FUNCTIONS@', ''.join(function(n) for n in names))
with tempfile.TemporaryDirectory() as directory:
    for stem, text in (('stop_word', code), ('end_points', end_code)):
        c = Path(directory) / (stem + '.c')
        c.write_text(text)
        for sanitizer in ('address,undefined', 'thread'):
            exe = Path(directory) / (stem + '_' + sanitizer.split(',')[0])
            subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                            '-Wno-unused-function', '-pthread', '-fsanitize=' + sanitizer, str(c), '-o', str(exe)],
                           check=True)
            subprocess.run([str(exe)], check=True)
if failures:
    raise SystemExit('source checks failed: ' + ', '.join(failures))
