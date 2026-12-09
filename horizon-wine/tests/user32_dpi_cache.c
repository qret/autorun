/* user32's kept process DPI awareness context (dlls/user32/sysparams.c,
 * get_process_dpi_awareness_context) over win32u's own setter and getter
 * (dlls/win32u/sysparams.c), both cut out by check_user32_dpi_cache.py into
 * win32u_cut.c and user32_cut.c beside this file. A thread without a context
 * of its own asks win32u once, not once a call; a set, by either of user32's
 * setters, is seen at once; a refused one changes nothing; and an answer
 * asked before a set is never kept after it. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef unsigned int UINT;
typedef int LONG;
typedef unsigned int ULONG;
typedef int BOOL;
typedef void *HANDLE;
typedef uintptr_t UINT_PTR, ULONG_PTR;
typedef HANDLE DPI_AWARENESS_CONTEXT;
typedef enum { DPI_AWARENESS_INVALID = -1, DPI_AWARENESS_UNAWARE, DPI_AWARENESS_SYSTEM_AWARE,
               DPI_AWARENESS_PER_MONITOR_AWARE } DPI_AWARENESS;
typedef pthread_mutex_t RTL_SRWLOCK;

#define WINAPI
#define TRUE 1
#define FALSE 0
#define USER_DEFAULT_SCREEN_DPI 96
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_PARAMETER 87
#define DPI_AWARENESS_CONTEXT_UNAWARE              ((DPI_AWARENESS_CONTEXT)-1)
#define DPI_AWARENESS_CONTEXT_SYSTEM_AWARE         ((DPI_AWARENESS_CONTEXT)-2)
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE    ((DPI_AWARENESS_CONTEXT)-3)
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#define DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED    ((DPI_AWARENESS_CONTEXT)-5)
#define RTL_SRWLOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define RtlAcquireSRWLockExclusive( lock ) pthread_mutex_lock( lock )
#define RtlReleaseSRWLockExclusive( lock ) pthread_mutex_unlock( lock )
#define ReadAcquire( p ) __atomic_load_n( (p), __ATOMIC_ACQUIRE )
#define WriteRelease( p, v ) __atomic_store_n( (p), (v), __ATOMIC_RELEASE )
#define ReadNoFence( p ) __atomic_load_n( (p), __ATOMIC_RELAXED )
#define InterlockedCompareExchange( p, v, c ) __sync_val_compare_and_swap( (p), (c), (v) )
#define ULongToHandle( v ) ((HANDLE)(ULONG_PTR)(ULONG)(v))
#define GetCurrentProcess() ((HANDLE)~(UINT_PTR)0)
#define NtCompareObjects( a, b ) ((a) != (b))
#define TRACE( ... ) do { } while (0)
#define WARN( ... ) do { } while (0)

/* include/ntuser.h's NTUSER_DPI_* (cut by the script) */
NTUSER_DPI_DEFINES

struct ntuser_thread_info { UINT dpi_context; };
static __thread struct ntuser_thread_info thread_info;
static __thread UINT last_error;
#define NtUserGetThreadInfo() (&thread_info)
#define RtlSetLastWin32Error( e ) (last_error = (e))
#define SetLastError( e ) (last_error = (e))

static UINT system_dpi = 96;

/* win32u, its names given a prefix (the script renames them) */
#include "win32u_cut.c"

/* The syscalls user32 makes, counted. after_get runs once, inside the first
 * one, for the race below. */
static int get_calls, set_calls;
static void (*after_get)(void);

static ULONG NtUserGetProcessDpiAwarenessContext( HANDLE process )
{
    ULONG ret = win32u_NtUserGetProcessDpiAwarenessContext( process );
    void (*hook)(void) = after_get;

    __atomic_add_fetch( &get_calls, 1, __ATOMIC_SEQ_CST );
    if (hook)
    {
        after_get = NULL;
        hook();
    }
    return ret;
}

static BOOL NtUserSetProcessDpiAwarenessContext( ULONG context, ULONG unknown )
{
    __atomic_add_fetch( &set_calls, 1, __ATOMIC_SEQ_CST );
    return win32u_NtUserSetProcessDpiAwarenessContext( context, unknown );
}

#include "user32_cut.c"

#define UNAWARE   NTUSER_DPI_UNAWARE
#define SYSTEM    NTUSER_DPI_SYSTEM_AWARE
#define PM_V2     NTUSER_DPI_PER_MONITOR_AWARE_V2

static void fresh_process(void)
{
    win32u_dpi_context = 0;
    process_dpi_context = 0;
    thread_info.dpi_context = 0;
    get_calls = set_calls = 0;
    after_get = NULL;
}

static UINT thread_context(void)
{
    return (UINT)(UINT_PTR)GetThreadDpiAwarenessContext();
}

/* the race: a reader asks win32u before a set, the setter runs while the
 * reader has the answer and has not kept it yet */
static pthread_mutex_t race_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t race_cond = PTHREAD_COND_INITIALIZER;
static int race_asked;

static void reader_asked(void)
{
    pthread_mutex_lock( &race_lock );
    race_asked = 1;
    pthread_cond_signal( &race_cond );
    pthread_mutex_unlock( &race_lock );
    usleep( 200 * 1000 );  /* the setter has long finished, unless it waits for the lock */
}

static void *race_reader( void *arg )
{
    (void)arg;
    assert( thread_context() == UNAWARE );
    return NULL;
}

static void *race_setter( void *arg )
{
    (void)arg;
    pthread_mutex_lock( &race_lock );
    while (!race_asked) pthread_cond_wait( &race_cond, &race_lock );
    pthread_mutex_unlock( &race_lock );
    assert( SetProcessDpiAwarenessContext( DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ) );
    return NULL;
}

/* many threads at once ask win32u once between them */
static pthread_barrier_t many_barrier;

static void slow_answer(void)
{
    usleep( 100 * 1000 );
}

static void *many_reader( void *arg )
{
    int i;

    (void)arg;
    pthread_barrier_wait( &many_barrier );
    for (i = 0; i < 10000; i++) assert( thread_context() == PM_V2 );
    return NULL;
}

int main(void)
{
    pthread_t a, b, many[8];
    UINT prev;
    int i;

    /* A thread without a context asks once, not once a call: the second half
     * of every GetClientRect's pair. Unset, the process is DPI unaware. */
    fresh_process();
    for (i = 0; i < 1000; i++) assert( thread_context() == UNAWARE );
    assert( get_calls == 1 );

    /* Set: seen at once, then kept. */
    assert( SetProcessDpiAwarenessContext( DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ) );
    for (i = 0; i < 1000; i++) assert( thread_context() == PM_V2 );
    assert( get_calls == 2 && set_calls == 1 );

    /* A second set is refused, as on Windows, and changes nothing. */
    last_error = 0;
    assert( !SetProcessDpiAwarenessContext( DPI_AWARENESS_CONTEXT_SYSTEM_AWARE ) );
    assert( last_error == ERROR_ACCESS_DENIED );
    assert( SetProcessDPIAware() );
    for (i = 0; i < 1000; i++) assert( thread_context() == PM_V2 );
    assert( get_calls == 3 && set_calls == 3 );

    /* A thread's own context comes first; setting it asks nothing new, and
     * the process's comes back when the thread gives its own up. */
    get_calls = 0;
    prev = (UINT)(UINT_PTR)SetThreadDpiAwarenessContext( DPI_AWARENESS_CONTEXT_UNAWARE );
    assert( prev == (PM_V2 | NTUSER_DPI_CONTEXT_FLAG_PROCESS) );
    for (i = 0; i < 1000; i++) assert( thread_context() == UNAWARE );
    assert( (UINT)(UINT_PTR)SetThreadDpiAwarenessContext( (DPI_AWARENESS_CONTEXT)(UINT_PTR)prev ) == UNAWARE );
    assert( thread_context() == PM_V2 );
    assert( get_calls == 0 );

    /* SetProcessDPIAware after an unset context was kept. */
    fresh_process();
    assert( thread_context() == UNAWARE );
    assert( SetProcessDPIAware() );
    assert( thread_context() == SYSTEM );
    assert( thread_context() == SYSTEM );
    assert( get_calls == 2 );

    /* An invalid context is refused and forgets nothing it should keep. */
    last_error = 0;
    assert( !SetProcessDpiAwarenessContext( (DPI_AWARENESS_CONTEXT)(UINT_PTR)0x12345 ) );
    assert( last_error == ERROR_INVALID_PARAMETER );
    assert( thread_context() == SYSTEM );

    /* The race: the reader's UNAWARE, asked before the set, is not kept after it. */
    fresh_process();
    race_asked = 0;
    after_get = reader_asked;
    assert( !pthread_create( &a, NULL, race_reader, NULL ) );
    assert( !pthread_create( &b, NULL, race_setter, NULL ) );
    pthread_join( a, NULL );
    pthread_join( b, NULL );
    assert( thread_context() == PM_V2 );

    /* Threads that meet on an empty value ask win32u once between them. */
    fresh_process();
    assert( win32u_NtUserSetProcessDpiAwarenessContext( PM_V2, 0 ) );
    after_get = slow_answer;
    assert( !pthread_barrier_init( &many_barrier, NULL, 8 ) );
    for (i = 0; i < 8; i++) assert( !pthread_create( &many[i], NULL, many_reader, NULL ) );
    for (i = 0; i < 8; i++) pthread_join( many[i], NULL );
    assert( get_calls == 1 );

    puts( "user32 DPI cache: asked once, a set seen at once, a refused one changes nothing, no stale answer kept" );
    return 0;
}
