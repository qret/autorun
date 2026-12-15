/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Waiting for locks on Horizon: what the server's object lock costs ([SYNC]
 * lock) and the lock boost, the parts that need no kernel, which the host tests
 * include directly (horizon-wine/tests/sync_lock.c).
 *
 * A libnx mutex hands itself over in the kernel. svcArbitrateUnlock makes the
 * first waiter the owner, and a condition variable's signal makes the woken
 * thread the owner of its mutex when that is free, before either thread has a
 * core (Mesosphere 1.11.1, KConditionVariable::SignalToAddress and SignalImpl).
 * Every Wine thread runs at priority 59 on one core, and at 59 the kernel takes
 * turns only every 10 ms (KDpcManager). A new owner whose core is busy with
 * another thread at 59 holds the lock without running for up to that long, and
 * every other thread that wants it queues behind: in DmC's fights the game's
 * thread waited for the server's object lock 47 % of the time.
 *
 * The lock boost: a thread at 59 waits for a lock, or for a condition variable
 * and its mutex, at 58. The kernel then hands the lock to a thread that takes
 * its core at once, and a holder with a waiter at 58 inherits 58 and runs too.
 * It is back at 59 as soon as the wait returns: at 58 a thread that kept
 * running would never let the threads at 59 have its core, and a thread that
 * lowers its own priority while running stays first in line at the new one
 * (KPriorityQueue::ChangePriority), so it goes on with the lock it got. Only
 * threads at 59 are moved: the server's threads (57), the audio feeder (56),
 * the profiler (36), graphics workers on core 3 (63) and any priority a
 * program might be given keep theirs.
 */
#ifndef WINE_HORIZON_SYNC_LOCK_H
#define WINE_HORIZON_SYNC_LOCK_H

#include <stddef.h>

#define NX_LOCK_BOOST_FROM 59  /* libnx's pthreads and the runtime's Wine threads */
#define NX_LOCK_BOOST_TO   58

static inline int nx_lock_boost_wanted( int enabled, int priority )
{
    return enabled && priority == NX_LOCK_BOOST_FROM;
}

/* A thread's priority is set by the thread itself for a wait and by the
 * balancer (thread_profile.c) to move a graphics worker to core 3 and back.
 * Whichever claims the thread's word first goes on; the other leaves the
 * priority alone this time. Without it a wait could end by putting back 59
 * over the 63 the balancer had just given, on core 3. */
enum nx_lock_boost_word
{
    NX_LOCK_BOOST_IDLE,
    NX_LOCK_BOOST_WAITING,  /* the thread waits at 58 */
    NX_LOCK_BOOST_SETTING,  /* the balancer sets its priority */
};

static inline int nx_lock_boost_claim( int *word, int as )
{
    int idle = NX_LOCK_BOOST_IDLE;

    return __atomic_compare_exchange_n( word, &idle, as, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED );
}

static inline void nx_lock_boost_release( int *word )
{
    __atomic_store_n( word, NX_LOCK_BOOST_IDLE, __ATOMIC_RELEASE );
}

/* svcGetThreadPriority gives the priority a thread runs at, which a waiter for
 * a lock it holds lends it (the server's 57, a boosted 58). A Wine thread's own
 * is 59: Windows priorities are not passed on to Horizon. */
static inline int nx_lock_boost_base( int priority )
{
    return priority < NX_LOCK_BOOST_FROM ? NX_LOCK_BOOST_FROM : priority;
}

/* The priority a lock wait is counted under in [SYNC] wakes: the server's
 * threads (57), the program's (59), graphics workers on core 3 (63), any other
 * (a lent 58, the audio feeder, Mesa's own threads). */
enum nx_lock_wait_bucket
{
    NX_LOCK_WAIT_57,
    NX_LOCK_WAIT_59,
    NX_LOCK_WAIT_63,
    NX_LOCK_WAIT_OTHER,
    NX_LOCK_WAIT_BUCKETS
};

static inline int nx_lock_wait_bucket( int priority )
{
    switch (priority)
    {
    case 57: return NX_LOCK_WAIT_57;
    case 59: return NX_LOCK_WAIT_59;
    case 63: return NX_LOCK_WAIT_63;
    default: return NX_LOCK_WAIT_OTHER;
    }
}

/* A thread reads its priority again after this many of its lock waits: a
 * system call on each of 170,000 waits a second would cost more than what it
 * counts, and a priority changes seldom (the balancer's 63 and back). */
#define NX_LOCK_WAIT_PRIORITY_EVERY 256

/* Waits through the lock boost's wrappers: every libnx mutex and condition
 * variable wait with contention, boosted or not, and the same waits by the
 * waiting thread's priority once a game runs. */
struct nx_lock_boost_stats
{
    unsigned long long waits, boosted;
    unsigned long long by_priority[NX_LOCK_WAIT_BUCKETS];
};

/* How the server's waits slept and were woken ([SYNC] wakes, horizon.c):
 * sleeps in the queue of waiters, each woken by a change of its own objects
 * (queued), and on the shared condition variable (shared); the broadcasts on
 * it and how many sleeps they ended (all, all_woke); the targeted wake-ups and
 * how many queued sleeps they ended (one, one_woke). Written under the
 * server's object lock, like nx_sync_lock_stats. */
struct nx_sync_wake_stats
{
    unsigned long long queued, shared, broadcasts, broadcast_woken, targeted, targeted_woken;
};

/* Fast waits (horizon_sync_fast.h, [SYNC] fast): sets, resets, pulses,
 * releases and queries answered without the server's object lock (ops); waits
 * there (waits), of which ended at once, slept, were woken with what they
 * waited for, timed out; fast waiters kicked back to the server's lock; the
 * requests it had to take (to_server: a waiter or a select of its own on the
 * object, a thread stopped, a socket operation ready, the quit) and those with
 * a handle not known yet (missed); and the times the fast lock was waited
 * for. Counted from many threads: atomic additions. */
struct nx_sync_fast_stats
{
    unsigned long long ops, waits, at_once, slept, woken, timed_out, kicked, to_server, missed, lock_waited;
};

/* A place in horizon.c that took or let go the server's object lock: the
 * function and line of the call (func NULL: not known). */
struct nx_sync_lock_site
{
    const char *func;
    unsigned int line;
};

/* The server's object lock (horizon.c): how often it was taken, how often that
 * meant waiting, for how long in all and at most, and how long it was held, in
 * system ticks; and where the longest hold took the lock and let it go
 * ([SYNC] lock held_max_at=, held_max_end=): a hold of 42 ms came back in RE2
 * with nothing to say whose. Written by the
 * holder, under the lock, and read by the report without it: single stores
 * and loads, no read-modify-write needed. The report may now and then pair a
 * longest hold with the place of another, which a diagnosis can bear. */
struct nx_sync_lock_stats
{
    unsigned long long taken, waited, wait_ticks, wait_max, held_ticks, held_max;
    struct nx_sync_lock_site held_max_taken, held_max_ended;
};

static inline void nx_sync_lock_add( unsigned long long *counter, unsigned long long value )
{
    __atomic_store_n( counter, __atomic_load_n( counter, __ATOMIC_RELAXED ) + value, __ATOMIC_RELAXED );
}

static inline void nx_sync_lock_peak( unsigned long long *peak, unsigned long long value )
{
    if (value > __atomic_load_n( peak, __ATOMIC_RELAXED )) __atomic_store_n( peak, value, __ATOMIC_RELAXED );
}

/* The lock taken; waited: whether it had to be waited for, and ticks how long. */
static inline void nx_sync_lock_taken( struct nx_sync_lock_stats *stats, int waited, unsigned long long ticks )
{
    nx_sync_lock_add( &stats->taken, 1 );
    if (!waited) return;
    nx_sync_lock_add( &stats->waited, 1 );
    nx_sync_lock_add( &stats->wait_ticks, ticks );
    nx_sync_lock_peak( &stats->wait_max, ticks );
}

static inline void nx_sync_lock_site_store( struct nx_sync_lock_site *to, const struct nx_sync_lock_site *from )
{
    __atomic_store_n( &to->func, from ? from->func : NULL, __ATOMIC_RELAXED );
    __atomic_store_n( &to->line, from ? from->line : 0, __ATOMIC_RELAXED );
}

/* A hold of ticks ended; taken and ended: where it began and ended, or NULL. */
static inline void nx_sync_lock_held_at( struct nx_sync_lock_stats *stats, unsigned long long ticks,
                                         const struct nx_sync_lock_site *taken,
                                         const struct nx_sync_lock_site *ended )
{
    nx_sync_lock_add( &stats->held_ticks, ticks );
    if (ticks > __atomic_load_n( &stats->held_max, __ATOMIC_RELAXED ))
    {
        nx_sync_lock_site_store( &stats->held_max_taken, taken );
        nx_sync_lock_site_store( &stats->held_max_ended, ended );
    }
    nx_sync_lock_peak( &stats->held_max, ticks );
}

static inline void nx_sync_lock_held( struct nx_sync_lock_stats *stats, unsigned long long ticks )
{
    nx_sync_lock_held_at( stats, ticks, NULL, NULL );
}

/* The socket poller's questions to the bsd service asked outside the server's
 * object lock (horizon.c, horizon_sock_poller_thread; [SYNC] lock
 * sock_poll_ms=, sock_poll_max_us=): rounds with any, their time in all and
 * the longest, in system ticks. Before, this time was a hold of the lock. */
struct nx_sock_poll_stats
{
    unsigned long long rounds, ticks, max;
};

/* For a report: the counts since *last, which then holds the counts now, and
 * the longest wait and hold since the last report, which start over. */
static inline void nx_sync_lock_since( struct nx_sync_lock_stats *stats, struct nx_sync_lock_stats *last,
                                       struct nx_sync_lock_stats *delta )
{
    struct nx_sync_lock_stats now;

    now.taken = __atomic_load_n( &stats->taken, __ATOMIC_RELAXED );
    now.waited = __atomic_load_n( &stats->waited, __ATOMIC_RELAXED );
    now.wait_ticks = __atomic_load_n( &stats->wait_ticks, __ATOMIC_RELAXED );
    now.held_ticks = __atomic_load_n( &stats->held_ticks, __ATOMIC_RELAXED );
    delta->taken = now.taken - last->taken;
    delta->waited = now.waited - last->waited;
    delta->wait_ticks = now.wait_ticks - last->wait_ticks;
    delta->held_ticks = now.held_ticks - last->held_ticks;
    delta->wait_max = __atomic_exchange_n( &stats->wait_max, 0, __ATOMIC_RELAXED );
    delta->held_max = __atomic_exchange_n( &stats->held_max, 0, __ATOMIC_RELAXED );
    delta->held_max_taken.func = __atomic_exchange_n( &stats->held_max_taken.func, NULL, __ATOMIC_RELAXED );
    delta->held_max_taken.line = __atomic_exchange_n( &stats->held_max_taken.line, 0, __ATOMIC_RELAXED );
    delta->held_max_ended.func = __atomic_exchange_n( &stats->held_max_ended.func, NULL, __ATOMIC_RELAXED );
    delta->held_max_ended.line = __atomic_exchange_n( &stats->held_max_ended.line, 0, __ATOMIC_RELAXED );
    *last = now;
}

#endif
