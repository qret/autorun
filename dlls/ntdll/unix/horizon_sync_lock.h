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

/* Waits through the lock boost's wrappers: every libnx mutex and condition
 * variable wait with contention, boosted or not. */
struct nx_lock_boost_stats
{
    unsigned long long waits, boosted;
};

/* The server's object lock (horizon.c): how often it was taken, how often that
 * meant waiting, for how long in all and at most, and how long it was held, in
 * system ticks. Written by the holder, under the lock, and read by the report
 * without it: single stores and loads, no read-modify-write needed. */
struct nx_sync_lock_stats
{
    unsigned long long taken, waited, wait_ticks, wait_max, held_ticks, held_max;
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

static inline void nx_sync_lock_held( struct nx_sync_lock_stats *stats, unsigned long long ticks )
{
    nx_sync_lock_add( &stats->held_ticks, ticks );
    nx_sync_lock_peak( &stats->held_max, ticks );
}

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
    *last = now;
}

#endif
