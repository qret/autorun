/* Host test of source/home_flush.c (tests/check_home_flush.py): the applet,
 * the steps it writes out and the runtime's log are stand-ins that record
 * what happened, in order and when. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "home_flush.h"

typedef struct
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int set;
} hf_event;

#define MAX_EVENTS 512
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char events[MAX_EVENTS][200];
static unsigned long long event_ms[MAX_EVENTS];
static int event_count;
static unsigned int queue[16];
static int queue_head, queue_tail;
static volatile int spurious, lock_fails, card_hang, focus_value = 1, receive_delay_ms, exit_at_lock;
static volatile unsigned int empty_receives, mesa_limit = ~0u, mesa_sleep_ms = 50;
static int failures;

static unsigned long long now_ms( void )
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return (unsigned long long)now.tv_sec * 1000ull + (unsigned long long)now.tv_nsec / 1000000ull;
}

static void record( const char *fmt, ... )
{
    va_list args;

    pthread_mutex_lock( &lock );
    if (event_count < MAX_EVENTS)
    {
        va_start( args, fmt );
        vsnprintf( events[event_count], sizeof(events[0]), fmt, args );
        va_end( args );
        event_ms[event_count++] = now_ms();
    }
    pthread_mutex_unlock( &lock );
}

/* The index of the first event starting with what, from 'from'; -1 if none. */
static int find_from( const char *what, int from )
{
    int i, found = -1;

    pthread_mutex_lock( &lock );
    for (i = from; i < event_count && found < 0; i++)
        if (!strncmp( events[i], what, strlen( what ) )) found = i;
    pthread_mutex_unlock( &lock );
    return found;
}

static int find( const char *what ) { return find_from( what, 0 ); }

static int count( const char *what )
{
    int i, n = 0;

    pthread_mutex_lock( &lock );
    for (i = 0; i < event_count; i++)
        if (!strncmp( events[i], what, strlen( what ) )) n++;
    pthread_mutex_unlock( &lock );
    return n;
}

static void reset( void )
{
    pthread_mutex_lock( &lock );
    event_count = 0;
    queue_head = queue_tail = 0;
    pthread_mutex_unlock( &lock );
    spurious = lock_fails = card_hang = 0;
    focus_value = 1;
    empty_receives = 0;
    mesa_limit = ~0u;
}

static int wait_for( const char *what, unsigned int ms )
{
    unsigned long long until = now_ms() + ms;

    while (find( what ) < 0)
    {
        if (now_ms() > until) return 0;
        usleep( 2000 );
    }
    return 1;
}

static void dump( void )
{
    int i;

    for (i = 0; i < event_count; i++) fprintf( stderr, "    %llu %s\n", event_ms[i] - event_ms[0], events[i] );
}

#define CHECK(cond, ...) do { if (!(cond)) { fprintf( stderr, "FAIL %s: ", scenario ); \
    fprintf( stderr, __VA_ARGS__ ); fprintf( stderr, "\n" ); dump(); failures++; } } while (0)

static void post( unsigned int msg )
{
    pthread_mutex_lock( &lock );
    queue[queue_tail++ % 16] = msg;
    pthread_mutex_unlock( &lock );
}

/* The applet. */
static int wait_for( const char *what, unsigned int ms );

int hf_host_lock( void )
{
    if (lock_fails) return 0;
    record( "lock" );
    /* The exit asked for the moment it is held, handled before the lock
     * returns. */
    if (exit_at_lock)
    {
        post( 4 );
        wait_for( "exit", 3000 );
    }
    return 1;
}

int hf_host_unlock( void )
{
    record( "unlock" );
    return 1;
}

int hf_host_wait_message( hf_event *stop )
{
    for (;;)
    {
        int message;

        pthread_mutex_lock( &stop->mutex );
        if (stop->set)
        {
            stop->set = 0;
            pthread_mutex_unlock( &stop->mutex );
            return 2;
        }
        pthread_mutex_unlock( &stop->mutex );
        pthread_mutex_lock( &lock );
        message = queue_head != queue_tail || spurious;
        pthread_mutex_unlock( &lock );
        if (message) return 1;
        usleep( 1000 );
    }
}

int hf_host_receive( unsigned int *msg )
{
    int got = 0;

    if (receive_delay_ms) usleep( receive_delay_ms * 1000 );

    pthread_mutex_lock( &lock );
    if (queue_head != queue_tail)
    {
        *msg = queue[queue_head++ % 16];
        got = 1;
    }
    pthread_mutex_unlock( &lock );
    if (!got) __atomic_add_fetch( &empty_receives, 1, __ATOMIC_RELAXED );
    return got;
}

int hf_host_focus( unsigned int msg )
{
    (void)msg;
    return focus_value;
}

void hf_host_exit_process( void ) { record( "exit" ); }

/* What is written out. */
void wine_nx_pipeline_record_flush( void ) { record( "pipelines" ); }

unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms )
{
    unsigned int sleep = mesa_sleep_ms < limit_ms ? mesa_sleep_ms : limit_ms;

    record( "mesa %u", limit_ms );
    mesa_limit = limit_ms;
    usleep( sleep * 1000 );
    *waited_ms = sleep;
    return 3;
}

int horizon_registry_flush( void )
{
    record( "registry" );
    return 0;
}

void wine_nx_sd_cache_flush( void )
{
    record( "card" );
    while (card_hang) usleep( 1000 );
}

void wine_nx_thread_name_self( const char *name ) { (void)name; }

static void test_log( const char *line ) { record( "log %s", line ); }
static void test_log_flush( void ) { record( "logflush" ); }
static const struct home_flush_hooks hooks = { test_log, test_log_flush };

#define BUDGET 600

static void *release_card( void *arg )
{
    (void)arg;
    usleep( (BUDGET + 300) * 1000 );
    card_hang = 0;
    return NULL;
}

int main( void )
{
    const char *scenario;
    unsigned long long start;
    int a, b;

    /* The exit request: everything written, in order, then the exit let go,
     * then the process ended. */
    scenario = "exit request";
    reset();
    CHECK( wine_nx_home_flush_start( &hooks, 2 * BUDGET ) == 1, "start refused" );
    CHECK( find( "lock" ) >= 0, "the exit was not held" );
    post( 4 );
    CHECK( wait_for( "exit", 3000 ), "the process was not ended" );
    a = find( "pipelines" );
    CHECK( a >= 0 && a < find( "mesa" ) && find( "mesa" ) < find( "registry" ) &&
           find( "registry" ) < find( "card" ), "not pipelines, Mesa, registry, card in that order" );
    /* 1200 ms, 700 of them kept for the card. */
    CHECK( mesa_limit >= 300 && mesa_limit <= 2 * BUDGET - 700, "Mesa's queue given %u ms of %u", mesa_limit,
           2 * BUDGET );
    b = find( "log [HOME] written out in" );
    CHECK( b > find( "card" ), "no [HOME] line after the card" );
    CHECK( find_from( "logflush", b ) > b && find_from( "card", find_from( "logflush", b ) ) > 0,
           "the log not flushed and sent after the [HOME] line" );
    CHECK( find( "unlock" ) > find_from( "card", b ) && find( "exit" ) > find( "unlock" ),
           "the exit not let go after the card, or the process not ended after it" );
    CHECK( event_ms[find( "exit" )] - event_ms[find( "unlock" )] >= 40, "the process ended before the grace" );
    wine_nx_home_flush_stop( "test" );
    CHECK( count( "unlock" ) == 1, "the exit let go %d times", count( "unlock" ) );

    /* A card that does not answer: the exit goes when the budget is spent. */
    scenario = "card hangs";
    reset();
    card_hang = 1;
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    start = now_ms();
    post( 4 );
    CHECK( wait_for( "exit", 4000 ), "the process was not ended" );
    a = find( "unlock" );
    /* Measured against the give-up line, not the wall clock alone: a loaded
     * host oversleeps a timed wait by seconds, which is no fault of the code. */
    {
        int gave_up = find( "log [HOME] not written out" );
        CHECK( a >= 0 && gave_up >= 0 && event_ms[gave_up] - start >= BUDGET - 50,
               "gave up before the budget was spent" );
        CHECK( a >= 0 && gave_up >= 0 && event_ms[a] - event_ms[gave_up] <= 300,
               "the exit let go %llu ms after it gave up", a >= 0 && gave_up >= 0 ? event_ms[a] - event_ms[gave_up] : 0ull );
        CHECK( a >= 0 && event_ms[a] - start <= BUDGET + 3000, "the exit let go after %llu ms",
               a >= 0 ? event_ms[a] - start : 0ull );
    }
    CHECK( find( "log [HOME] not written out" ) >= 0 && find( "log [HOME] not written out" ) < a,
           "no line that it was not written out, before the exit" );
    {
        int line = find( "log [HOME] not written out" );
        CHECK( line >= 0 && strstr( events[line], "still at: card" ), "the step not named" );
    }
    card_hang = 0;
    wine_nx_home_flush_stop( "test" );
    CHECK( count( "unlock" ) == 1, "the exit let go %d times", count( "unlock" ) );

    /* The program ends by itself: the exit let go, nothing written, no end. */
    scenario = "stop";
    reset();
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    usleep( 50000 );
    wine_nx_home_flush_stop( "test" );
    CHECK( count( "unlock" ) == 1, "the exit let go %d times", count( "unlock" ) );
    CHECK( find( "exit" ) < 0 && find( "pipelines" ) < 0 && find( "card" ) < 0, "written or ended on a stop" );
    CHECK( find( "log [HOME] watch ended (test)" ) > find( "unlock" ), "no line after the stop" );
    wine_nx_home_flush_stop( "again" );
    CHECK( count( "unlock" ) == 1, "a second stop let the exit go again" );

    /* The focus leaving: written out without Mesa's queue; coming back: nothing. */
    scenario = "focus";
    reset();
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    focus_value = 3;
    post( 15 );
    CHECK( wait_for( "card", 2000 ), "nothing written as the focus left" );
    usleep( 50000 );
    CHECK( find( "pipelines" ) >= 0 && find( "registry" ) >= 0 && find( "logflush" ) >= 0 && find( "mesa" ) < 0,
           "not the light write-out" );
    CHECK( find( "log [HOME] message 15 (focus changed), focus 3" ) >= 0, "the message not said" );
    focus_value = 1;
    post( 15 );
    post( 30 );
    usleep( 100000 );
    CHECK( count( "card" ) == 1, "written out as the focus came back" );
    CHECK( find( "log [HOME] message 30 (operation mode changed)" ) >= 0, "other message not said" );
    CHECK( find( "exit" ) < 0 && find( "unlock" ) < 0, "ended on a focus change" );
    wine_nx_home_flush_stop( "test" );

    /* The exit cannot be held: nothing watches, nothing is let go. */
    scenario = "lock refused";
    reset();
    lock_fails = 1;
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 0, "started without the exit held" );
    wine_nx_home_flush_stop( "test" );
    CHECK( find( "unlock" ) < 0, "let go an exit never held" );
    lock_fails = 0;
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "no start after a refused one" );
    wine_nx_home_flush_stop( "test" );

    /* An exit request the moment the exit is held: let go before the end. */
    scenario = "exit at the lock";
    reset();
    exit_at_lock = 1;
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    exit_at_lock = 0;
    CHECK( find( "exit" ) >= 0 && find( "unlock" ) >= 0 && find( "unlock" ) < find( "exit" ),
           "the exit not let go before the process ended" );
    wine_nx_home_flush_stop( "test" );
    CHECK( count( "unlock" ) == 1, "the exit let go %d times", count( "unlock" ) );

    /* On the runtime's own way out, Mesa's queue is its own. */
    scenario = "quitting";
    reset();
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    wine_nx_home_flush_quitting();
    post( 4 );
    CHECK( wait_for( "exit", 3000 ), "the process was not ended" );
    CHECK( find( "mesa" ) < 0 && find( "card" ) >= 0, "waited for Mesa's queue on the way out" );
    wine_nx_home_flush_stop( "test" );

    /* An event set with nothing to take is not a loop at full speed. */
    scenario = "idle wakes";
    reset();
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    spurious = 1;
    usleep( 500000 );
    spurious = 0;
    CHECK( empty_receives <= 12, "%u empty receives in 500 ms", empty_receives );
    wine_nx_home_flush_stop( "test" );

    /* The runtime leaving while HOME closes the program: it waits for that. */
    scenario = "stop during the close";
    reset();
    card_hang = 1;
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    post( 4 );
    CHECK( wait_for( "card", 2000 ), "not writing" );
    {
        pthread_t releaser;

        /* The card answers again once the close has given up on it. */
        pthread_create( &releaser, NULL, release_card, NULL );
        wine_nx_home_flush_stop( "test" );
        pthread_join( releaser, NULL );
    }
    a = find( "log [HOME] not written out" );
    b = find( "unlock" );
    CHECK( a >= 0 && b > a, "the exit let go before the close from HOME had its budget" );
    CHECK( find( "log [HOME] test waits for the close from HOME under way" ) >= 0, "no line of the wait" );
    CHECK( count( "unlock" ) == 1, "the exit let go %d times", count( "unlock" ) );
    CHECK( find( "log [HOME] watch ended (test)" ) >= 0 && !strstr( events[find( "log [HOME] watch ended" )],
                                                                     "did not end" ), "a thread not joined" );

    /* Last, as it leaves the watch's thread behind: an exit request taken
     * once the runtime's stop has begun is the runtime's to let go. */
    scenario = "exit request as the stop begins";
    reset();
    CHECK( wine_nx_home_flush_start( &hooks, BUDGET ) == 1, "start refused" );
    receive_delay_ms = 300;
    post( 4 );
    usleep( 100000 );
    wine_nx_home_flush_stop( "test" );
    usleep( 600000 );
    receive_delay_ms = 0;
    CHECK( find( "pipelines" ) < 0 && find( "exit" ) < 0, "the close went on after the stop" );
    CHECK( count( "unlock" ) == 1, "the exit let go %d times", count( "unlock" ) );

    if (failures) return 1;
    printf( "home_flush: all scenarios passed\n" );
    return 0;
}
