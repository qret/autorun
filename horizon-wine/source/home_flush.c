/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Closing from the HOME menu writes out what is held first.
 *
 * Closed from the HOME menu, the program was ended by the system where it
 * stood: what the runtime held for the card was lost with it -- Mesa's shader
 * cache held up to 256 KB (sd_cache.c), its queue the shaders compiled
 * last (mesa_cache_queue.c), the pipeline recorder up to a second of
 * records (nx_pipeline_record.c), every file's writes up to 200 ms, the
 * registry up to a second. The next run compiled those shaders again.
 *
 * An application that locks its exit (ISelfController LockExit) is sent
 * AppletMessage_ExitRequest instead, and the system waits for it to unlock
 * the exit or end, 15 s at most, after which it ends the process itself; the
 * HOME menu shows that it is waiting (libnx applet.h appletLockExit;
 * switchbrew, Applet Manager services). The default focus mode suspends the
 * application while the HOME menu is open, and the close is chosen there, so
 * the request is taken when the system lets the program run again for it.
 *
 * So while a program runs a thread of this file waits for the applet's
 * messages, which nothing else reads then (the launcher's loops have ended,
 * the program's are Windows'). On the exit request a second thread writes
 * out, in this order: the recorder's pipelines, Mesa's queue (until shortly
 * before the budget ends), the registry, and every held write, the shader
 * files before their index (sd_cache_send_locked). The first thread only
 * watches the clock: whatever the writing hangs on -- a lock a crashed thread
 * holds, a card that does not answer -- it lets the exit go when the budget
 * (3 s) is spent, and ends the process itself if the system has not a moment
 * later. A close from HOME is never held longer than that, the system's own
 * 15 s being the last resort if this process stops running altogether.
 *
 * The focus leaving the program is written out too, without waiting for
 * Mesa's queue, if its message reaches the program before it is suspended:
 * nothing says it does in this focus mode, and the log tells. Running on in
 * the background instead (AppletFocusHandlingMode_NoSuspend) would keep the
 * game drawing, playing and holding the GPU under the HOME menu, so it is not
 * done.
 *
 * The runtime starts the watch once nothing will start the process again
 * before the program (appletRestartProgram, runtime_restart_for_layout), and
 * stops it on every way back to the loader, which must not find the exit
 * locked: the next program would keep the HOME menu waiting 15 s. A crash
 * close ends the process, which needs nothing. home-flush=false in
 * settings.json leaves the exit as it was before. */
#if !defined(__SWITCH__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  /* pthread_timedjoin_np */
#endif
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "home_flush.h"

#ifdef __SWITCH__
#include <switch.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

#ifndef HOME_FLUSH_CARD_RESERVE_MS
/* Left of the budget for the card after Mesa's queue. */
#define HOME_FLUSH_CARD_RESERVE_MS 700
#endif
#ifndef HOME_FLUSH_TAIL_MS
/* The [HOME] line and the log after it. */
#define HOME_FLUSH_TAIL_MS 500
#endif
#ifndef HOME_FLUSH_GRACE_MS
/* After the exit is let go, before the process ends itself. */
#define HOME_FLUSH_GRACE_MS 1500
#endif
#ifndef HOME_FLUSH_JOIN_MS
#define HOME_FLUSH_JOIN_MS 3000
#endif
#ifndef HOME_FLUSH_IDLE_WAKE_MS
/* A wake with no message waits this long before the next. */
#define HOME_FLUSH_IDLE_WAKE_MS 100
#endif
#define HOME_FLUSH_MESSAGE_LINES 32
#define HOME_FLUSH_MESSAGE_EXIT 4
#define HOME_FLUSH_MESSAGE_FOCUS 15
#define HOME_FLUSH_IN_FOCUS 1
#define HOME_FLUSH_FOREVER (~0u)
#define HOME_FLUSH_STACK (256 * 1024)

/* What is written out, wherever it is linked; weak, for the tests and the
 * runtimes built without them. */
extern void wine_nx_pipeline_record_flush( void ) __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms ) __attribute__((weak));
extern int horizon_registry_flush( void ) __attribute__((weak));
extern void wine_nx_sd_cache_flush( void ) __attribute__((weak));
extern void wine_nx_thread_name_self( const char *name ) __attribute__((weak));

/***********************************************************************
 * The platform: events, threads, the applet
 */
#ifdef __SWITCH__
typedef UEvent hf_event;
typedef Thread hf_thread;

static void hf_event_init( hf_event *event ) { ueventCreate( event, true ); }
static void hf_event_signal( hf_event *event ) { ueventSignal( event ); }

static int hf_event_wait( hf_event *event, unsigned int ms )
{
    return R_SUCCEEDED( waitSingle( waiterForUEvent( event ),
                                    ms == HOME_FLUSH_FOREVER ? UINT64_MAX : ms * 1000000ull ) );
}

static unsigned long long hf_now_ms( void ) { return armTicksToNs( armGetSystemTick() ) / 1000000ull; }
static void hf_sleep_ms( unsigned int ms ) { svcSleepThread( ms * 1000000ll ); }

/* The main thread's: above the program's threads (59), the audio feeder and the stall watch (56). */
#define HOME_FLUSH_PRIORITY 0x2c

static int hf_thread_start( hf_thread *thread, void (*main)( void * ), size_t stack )
{
    if (R_FAILED( threadCreate( thread, main, NULL, NULL, stack, HOME_FLUSH_PRIORITY, -2 ) )) return 0;
    if (R_SUCCEEDED( threadStart( thread ) )) return 1;
    threadClose( thread );
    return 0;
}

/* A thread not ended in time keeps its stack, lent out: closing it would free
 * the stack under it. */
static int hf_thread_join( hf_thread *thread, unsigned int ms )
{
    if (R_FAILED( waitSingle( waiterForThread( thread ), ms * 1000000ull ) )) return 0;
    threadClose( thread );
    return 1;
}

static int hf_applet_lock( void ) { return R_SUCCEEDED( appletLockExit() ); }
static int hf_applet_unlock( void ) { return R_SUCCEEDED( appletUnlockExit() ); }

/* 1 for the applet's message event, 2 for stop. */
static int hf_wait_message( hf_event *stop )
{
    s32 index = -1;

    if (R_FAILED( waitMulti( &index, UINT64_MAX, waiterForEvent( appletGetMessageEvent() ),
                             waiterForUEvent( stop ) ) ))
        return 1;
    return index == 1 ? 2 : 1;
}

static int hf_receive( unsigned int *msg )
{
    u32 value = 0;

    if (R_FAILED( appletGetMessage( &value ) )) return 0;
    *msg = value;
    return 1;
}

/* libnx's state follows the message, as appletMainLoop would have it. */
static int hf_focus( unsigned int msg )
{
    if (msg != HOME_FLUSH_MESSAGE_EXIT) appletProcessMessage( msg );
    return appletGetFocusState();
}

static void hf_exit_process( void ) { svcExitProcess(); }

#else  /* the host tests: tests/check_home_flush.py */
typedef struct
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int set;
} hf_event;
typedef pthread_t hf_thread;

int hf_host_lock( void );
int hf_host_unlock( void );
int hf_host_wait_message( hf_event *stop );
int hf_host_receive( unsigned int *msg );
int hf_host_focus( unsigned int msg );
void hf_host_exit_process( void );

static void hf_event_init( hf_event *event )
{
    pthread_mutex_init( &event->mutex, NULL );
    pthread_cond_init( &event->cond, NULL );
    event->set = 0;
}

static void hf_event_signal( hf_event *event )
{
    pthread_mutex_lock( &event->mutex );
    event->set = 1;
    pthread_cond_broadcast( &event->cond );
    pthread_mutex_unlock( &event->mutex );
}

static int hf_event_wait( hf_event *event, unsigned int ms )
{
    struct timespec until;
    int ret = 0;

    clock_gettime( CLOCK_REALTIME, &until );
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000l;
    if (until.tv_nsec >= 1000000000l)
    {
        until.tv_sec++;
        until.tv_nsec -= 1000000000l;
    }
    pthread_mutex_lock( &event->mutex );
    while (!event->set && !ret)
        ret = ms == HOME_FLUSH_FOREVER ? pthread_cond_wait( &event->cond, &event->mutex )
                                       : pthread_cond_timedwait( &event->cond, &event->mutex, &until );
    ret = event->set;
    event->set = 0;
    pthread_mutex_unlock( &event->mutex );
    return ret;
}

static unsigned long long hf_now_ms( void )
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return (unsigned long long)now.tv_sec * 1000ull + (unsigned long long)now.tv_nsec / 1000000ull;
}

static void hf_sleep_ms( unsigned int ms ) { usleep( ms * 1000u ); }

static void *hf_thread_trampoline( void *arg )
{
    ((void (*)( void * ))arg)( NULL );
    return NULL;
}

static int hf_thread_start( hf_thread *thread, void (*main)( void * ), size_t stack )
{
    (void)stack;
    return !pthread_create( thread, NULL, hf_thread_trampoline, (void *)main );
}

static int hf_thread_join( hf_thread *thread, unsigned int ms )
{
    struct timespec until;

    clock_gettime( CLOCK_REALTIME, &until );
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000l;
    if (until.tv_nsec >= 1000000000l)
    {
        until.tv_sec++;
        until.tv_nsec -= 1000000000l;
    }
    return !pthread_timedjoin_np( *thread, NULL, &until );
}

static int hf_applet_lock( void ) { return hf_host_lock(); }
static int hf_applet_unlock( void ) { return hf_host_unlock(); }
static int hf_wait_message( hf_event *stop ) { return hf_host_wait_message( stop ); }
static int hf_receive( unsigned int *msg ) { return hf_host_receive( msg ); }
static int hf_focus( unsigned int msg ) { return hf_host_focus( msg ); }
static void hf_exit_process( void ) { hf_host_exit_process(); }
#endif

/***********************************************************************
 * The watch
 */
enum hf_state { HF_OFF, HF_WATCHING, HF_EXITING, HF_STOPPING };
enum hf_job { HF_JOB_LIGHT = 1, HF_JOB_FULL, HF_JOB_TAIL };

static struct
{
    struct home_flush_hooks hooks;
    unsigned int budget_ms;
    int state, locked, quitting, worker_quit;
    hf_event stop, go, done;
    hf_thread watch, worker;
    /* The worker's job: posted, then finished with the same number. */
    unsigned int posted, finished;
    int job;
    unsigned long long deadline;
    const char *step;
    /* The last job's times, ms; Mesa's shaders left in its queue. */
    unsigned int pipe_ms, mesa_ms, mesa_left, registry_ms, card_ms;
    unsigned int messages;
} hf;

static void hf_log( const char *fmt, ... ) __attribute__((format(printf,1,2)));
static void hf_log( const char *fmt, ... )
{
    char line[400];
    va_list args;

    if (!hf.hooks.log) return;
    va_start( args, fmt );
    vsnprintf( line, sizeof(line), fmt, args );
    va_end( args );
    hf.hooks.log( line );
}

static unsigned int hf_since( unsigned long long start )
{
    unsigned long long now = hf_now_ms();

    return now > start ? (unsigned int)(now - start) : 0;
}

static void hf_step( const char *name )
{
    __atomic_store_n( &hf.step, name, __ATOMIC_RELEASE );
}

/* The worker's job, in the order the card needs it: what writes into the
 * card's buffers first, the buffers last. */
static void hf_run_job( int job )
{
    unsigned long long start;

    hf.pipe_ms = hf.mesa_ms = hf.mesa_left = hf.registry_ms = hf.card_ms = 0;
    if (job != HF_JOB_TAIL)
    {
        hf_step( "pipelines" );
        start = hf_now_ms();
        if (&wine_nx_pipeline_record_flush) wine_nx_pipeline_record_flush();
        hf.pipe_ms = hf_since( start );
    }
    if (job == HF_JOB_FULL && &wine_nx_mesa_cache_drain && !__atomic_load_n( &hf.quitting, __ATOMIC_ACQUIRE ))
    {
        unsigned long long now = hf_now_ms(), deadline = __atomic_load_n( &hf.deadline, __ATOMIC_ACQUIRE );
        unsigned int limit = deadline > now + HOME_FLUSH_CARD_RESERVE_MS ?
                             (unsigned int)(deadline - now - HOME_FLUSH_CARD_RESERVE_MS) : 0, waited = 0;

        hf_step( "Mesa's queue" );
        hf.mesa_left = wine_nx_mesa_cache_drain( limit, &waited );
        hf.mesa_ms = waited;
    }
    if (job != HF_JOB_TAIL)
    {
        hf_step( "registry" );
        start = hf_now_ms();
        if (&horizon_registry_flush) horizon_registry_flush();
        hf.registry_ms = hf_since( start );
    }
    if (job != HF_JOB_FULL && hf.hooks.log_flush)
    {
        hf_step( "log" );
        hf.hooks.log_flush();
    }
    hf_step( "card" );
    start = hf_now_ms();
    if (&wine_nx_sd_cache_flush) wine_nx_sd_cache_flush();
    hf.card_ms = hf_since( start );
    hf_step( "done" );
}

static void hf_worker_main( void *arg )
{
    (void)arg;
    if (&wine_nx_thread_name_self) wine_nx_thread_name_self( "home-flush" );
    for (;;)
    {
        unsigned int posted;

        hf_event_wait( &hf.go, HOME_FLUSH_FOREVER );
        if (__atomic_load_n( &hf.worker_quit, __ATOMIC_ACQUIRE )) break;
        posted = __atomic_load_n( &hf.posted, __ATOMIC_ACQUIRE );
        if (posted == __atomic_load_n( &hf.finished, __ATOMIC_ACQUIRE )) continue;
        hf_run_job( __atomic_load_n( &hf.job, __ATOMIC_ACQUIRE ) );
        __atomic_store_n( &hf.finished, posted, __ATOMIC_RELEASE );
        hf_event_signal( &hf.done );
    }
}

static int hf_worker_idle( void )
{
    return __atomic_load_n( &hf.posted, __ATOMIC_ACQUIRE ) == __atomic_load_n( &hf.finished, __ATOMIC_ACQUIRE );
}

/* Only one job at a time: 0 while one runs. */
static int hf_post( int job )
{
    if (!hf_worker_idle()) return 0;
    __atomic_store_n( &hf.job, job, __ATOMIC_RELEASE );
    __atomic_add_fetch( &hf.posted, 1, __ATOMIC_ACQ_REL );
    hf_event_signal( &hf.go );
    return 1;
}

/* Whether the worker is idle again within ms. */
static int hf_job_wait( unsigned int ms )
{
    unsigned long long until = hf_now_ms() + ms;

    while (!hf_worker_idle())
    {
        unsigned long long now = hf_now_ms();

        if (now >= until) return 0;
        hf_event_wait( &hf.done, (unsigned int)(until - now) );
    }
    return 1;
}

static void hf_unlock( void )
{
    if (__atomic_exchange_n( &hf.locked, 0, __ATOMIC_ACQ_REL ) && !hf_applet_unlock())
        hf_log( "[HOME] the exit could not be let go; the system ends the program after its own wait" );
}

/* The HOME menu closes the program. Never returns on the console. */
static void hf_exit_requested( void )
{
    unsigned long long start = hf_now_ms();
    unsigned int left;
    int done = 0;

    if (!__atomic_compare_exchange_n( &hf.state, &(int){ HF_WATCHING }, HF_EXITING, 0, __ATOMIC_ACQ_REL,
                                      __ATOMIC_ACQUIRE ))
        return;  /* the runtime is on its way out and lets the exit go itself */
    __atomic_store_n( &hf.deadline, start + hf.budget_ms, __ATOMIC_RELEASE );
    hf_log( "[HOME] the HOME menu closes the program: what is held goes to the card first, %u ms at most "
            "(home-flush)", hf.budget_ms );
    /* A job of the focus leaving may still run: it is waited for in the budget. */
    if (hf_job_wait( hf.budget_ms ) && (left = hf_since( start )) < hf.budget_ms && hf_post( HF_JOB_FULL ))
        done = hf_job_wait( hf.budget_ms - left );
    if (done)
    {
        hf_log( "[HOME] written out in %u ms: pipelines %u ms, Mesa's queue %u ms (%u shader(s) left), registry "
                "%u ms, card %u ms", hf_since( start ), hf.pipe_ms, hf.mesa_ms, hf.mesa_left, hf.registry_ms,
                hf.card_ms );
        if (hf_post( HF_JOB_TAIL )) hf_job_wait( HOME_FLUSH_TAIL_MS );
    }
    else
        hf_log( "[HOME] not written out after %u ms, still at: %s; the program closes without it",
                hf_since( start ), __atomic_load_n( &hf.step, __ATOMIC_ACQUIRE ) );
    hf_unlock();
    /* The system ends the process once the exit goes; if it has not, this does. */
    hf_sleep_ms( HOME_FLUSH_GRACE_MS );
    hf_exit_process();
}

static const char *hf_message_name( unsigned int msg )
{
    switch (msg)
    {
    case HOME_FLUSH_MESSAGE_FOCUS: return "focus changed";
    case 16: return "resumed";
    case 30: return "operation mode changed";
    case 31: return "performance mode changed";
    default: return "other";
    }
}

static void hf_message( unsigned int msg )
{
    int focus;

    if (msg == HOME_FLUSH_MESSAGE_EXIT)
    {
        hf_exit_requested();
        return;
    }
    focus = hf_focus( msg );
    if (++hf.messages <= HOME_FLUSH_MESSAGE_LINES)
        hf_log( "[HOME] message %u (%s), focus %d", msg, hf_message_name( msg ), focus );
    /* Written out as the focus goes, if it runs before the suspension. */
    if (msg == HOME_FLUSH_MESSAGE_FOCUS && focus != HOME_FLUSH_IN_FOCUS &&
        __atomic_load_n( &hf.state, __ATOMIC_ACQUIRE ) == HF_WATCHING && hf_post( HF_JOB_LIGHT ))
        hf_log( "[HOME] the focus left the program: what is held goes to the card" );
}

static void hf_watch_main( void *arg )
{
    (void)arg;
    if (&wine_nx_thread_name_self) wine_nx_thread_name_self( "home-watch" );
    for (;;)
    {
        unsigned int msg, got = 0;

        if (hf_wait_message( &hf.stop ) == 2) break;
        if (__atomic_load_n( &hf.state, __ATOMIC_ACQUIRE ) != HF_WATCHING) break;
        while (hf_receive( &msg ))
        {
            got++;
            hf_message( msg );
            if (__atomic_load_n( &hf.state, __ATOMIC_ACQUIRE ) != HF_WATCHING) return;
        }
        /* The event may stay set with nothing to take: not a loop at full speed. */
        if (!got) hf_sleep_ms( HOME_FLUSH_IDLE_WAKE_MS );
    }
}

int wine_nx_home_flush_start( const struct home_flush_hooks *hooks, unsigned int budget_ms )
{
    if (__atomic_load_n( &hf.state, __ATOMIC_ACQUIRE ) != HF_OFF) return 1;
    hf.hooks = *hooks;
    hf.budget_ms = budget_ms;
    hf.quitting = hf.worker_quit = 0;
    hf.posted = hf.finished = 0;
    hf.messages = 0;
    hf.step = "none";
    hf_event_init( &hf.stop );
    hf_event_init( &hf.go );
    hf_event_init( &hf.done );
    /* Both log, and a log line may allocate (the file's buffer), which, refused,
     * reclaims through compression (zstd) on the same stack: the size the
     * runtime's other such threads have, not a small one (the
     * libnx stacks have no guard page). */
    if (!hf_thread_start( &hf.worker, hf_worker_main, HOME_FLUSH_STACK ))
    {
        hf_log( "[HOME] no thread to write out with: closing from HOME stays as it was" );
        return 0;
    }
    /* Watching before the exit is held, so a request is never missed. */
    __atomic_store_n( &hf.state, HF_WATCHING, __ATOMIC_RELEASE );
    if (!hf_thread_start( &hf.watch, hf_watch_main, HOME_FLUSH_STACK ))
    {
        hf_log( "[HOME] no thread to watch with: closing from HOME stays as it was" );
        goto fail;
    }
    /* Held before the lock: an exit request may come the moment it is, and
     * the watch lets go only what it knows is held. */
    __atomic_store_n( &hf.locked, 1, __ATOMIC_RELEASE );
    if (!hf_applet_lock())
    {
        __atomic_store_n( &hf.locked, 0, __ATOMIC_RELEASE );
        hf_log( "[HOME] the exit could not be held: closing from HOME stays as it was" );
        hf_event_signal( &hf.stop );
        hf_thread_join( &hf.watch, HOME_FLUSH_JOIN_MS );
        goto fail;
    }
    return 1;

fail:
    __atomic_store_n( &hf.state, HF_OFF, __ATOMIC_RELEASE );
    __atomic_store_n( &hf.worker_quit, 1, __ATOMIC_RELEASE );
    hf_event_signal( &hf.go );
    hf_thread_join( &hf.worker, HOME_FLUSH_JOIN_MS );
    return 0;
}

void wine_nx_home_flush_quitting( void )
{
    __atomic_store_n( &hf.quitting, 1, __ATOMIC_RELEASE );
}

void wine_nx_home_flush_stop( const char *why )
{
    int watching = HF_WATCHING, joined;

    if (__atomic_load_n( &hf.state, __ATOMIC_ACQUIRE ) == HF_OFF) return;
    if (!__atomic_compare_exchange_n( &hf.state, &watching, HF_STOPPING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE ))
    {
        if (watching != HF_EXITING) return;
        /* The HOME menu is closing the program: that ends the process. */
        hf_log( "[HOME] %s waits for the close from HOME under way", why );
        hf_sleep_ms( hf.budget_ms + HOME_FLUSH_TAIL_MS + HOME_FLUSH_GRACE_MS + 1000 );
    }
    hf_event_signal( &hf.stop );
    joined = hf_thread_join( &hf.watch, HOME_FLUSH_JOIN_MS );
    __atomic_store_n( &hf.worker_quit, 1, __ATOMIC_RELEASE );
    hf_event_signal( &hf.go );
    joined += hf_thread_join( &hf.worker, HOME_FLUSH_JOIN_MS );
    hf_unlock();
    __atomic_store_n( &hf.state, HF_OFF, __ATOMIC_RELEASE );
    hf_log( "[HOME] watch ended (%s): %u message(s); closing from HOME is left to the system again%s", why,
            hf.messages, joined == 2 ? "" : "; a thread of it did not end and keeps its stack" );
}
