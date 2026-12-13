/* Host test for the lock boost's rules and the object lock's counters
 * (dlls/ntdll/unix/horizon_sync_lock.h). check_sync_lock.py runs it on the tree
 * and on mutants of the header. */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include "../../dlls/ntdll/unix/horizon_sync_lock.h"

#define CLAIMS 200000

static int word;
static unsigned long long owners[2], overlaps;
static int inside;

/* Two threads, the thread itself and the balancer, take the word by turns:
 * never both at once. */
static void *claimer( void *arg )
{
    int as = arg ? NX_LOCK_BOOST_SETTING : NX_LOCK_BOOST_WAITING;
    unsigned int i;

    for (i = 0; i < CLAIMS; i++)
    {
        if (!nx_lock_boost_claim( &word, as )) continue;
        if (__atomic_add_fetch( &inside, 1, __ATOMIC_SEQ_CST ) != 1) __atomic_add_fetch( &overlaps, 1, __ATOMIC_SEQ_CST );
        assert( __atomic_load_n( &word, __ATOMIC_SEQ_CST ) == as );
        owners[arg ? 1 : 0]++;
        __atomic_sub_fetch( &inside, 1, __ATOMIC_SEQ_CST );
        nx_lock_boost_release( &word );
    }
    return NULL;
}

int main( void )
{
    struct nx_sync_lock_stats stats = {0}, last = {0}, delta;
    pthread_t a, b;
    int p;

    /* Only a thread at 59, and only when on. */
    assert( nx_lock_boost_wanted( 1, 59 ) );
    for (p = 0; p < 64; p++) if (p != 59) assert( !nx_lock_boost_wanted( 1, p ) );
    assert( !nx_lock_boost_wanted( 0, 59 ) );
    assert( NX_LOCK_BOOST_TO == 58 && NX_LOCK_BOOST_FROM == 59 );

    /* A priority lent by a waiter is not the thread's own. */
    assert( nx_lock_boost_base( 58 ) == 59 && nx_lock_boost_base( 57 ) == 59 && nx_lock_boost_base( 44 ) == 59 );
    assert( nx_lock_boost_base( 59 ) == 59 && nx_lock_boost_base( 63 ) == 63 );

    /* The word: one owner at a time, the other gives up, free again after. */
    assert( nx_lock_boost_claim( &word, NX_LOCK_BOOST_WAITING ) && word == NX_LOCK_BOOST_WAITING );
    assert( !nx_lock_boost_claim( &word, NX_LOCK_BOOST_SETTING ) && word == NX_LOCK_BOOST_WAITING );
    nx_lock_boost_release( &word );
    assert( word == NX_LOCK_BOOST_IDLE );
    assert( nx_lock_boost_claim( &word, NX_LOCK_BOOST_SETTING ) );
    assert( !nx_lock_boost_claim( &word, NX_LOCK_BOOST_WAITING ) && word == NX_LOCK_BOOST_SETTING );
    nx_lock_boost_release( &word );
    assert( !pthread_create( &a, NULL, claimer, NULL ) && !pthread_create( &b, NULL, claimer, &word ) );
    assert( !pthread_join( a, NULL ) && !pthread_join( b, NULL ) );
    assert( !overlaps && owners[0] && owners[1] && word == NX_LOCK_BOOST_IDLE );

    /* The counters: taken without a wait, with waits of 30 and 10 ticks, held 5 and 7. */
    nx_sync_lock_taken( &stats, 0, 0 );
    nx_sync_lock_taken( &stats, 1, 30 );
    nx_sync_lock_taken( &stats, 1, 10 );
    nx_sync_lock_held( &stats, 5 );
    nx_sync_lock_held( &stats, 7 );
    assert( stats.taken == 3 && stats.waited == 2 && stats.wait_ticks == 40 && stats.wait_max == 30 );
    assert( stats.held_ticks == 12 && stats.held_max == 7 );
    nx_sync_lock_since( &stats, &last, &delta );
    assert( delta.taken == 3 && delta.waited == 2 && delta.wait_ticks == 40 && delta.wait_max == 30 );
    assert( delta.held_ticks == 12 && delta.held_max == 7 );
    /* The next report: only what came after, and the longest since then. */
    nx_sync_lock_taken( &stats, 1, 4 );
    nx_sync_lock_held( &stats, 2 );
    nx_sync_lock_since( &stats, &last, &delta );
    assert( delta.taken == 1 && delta.waited == 1 && delta.wait_ticks == 4 && delta.wait_max == 4 );
    assert( delta.held_ticks == 2 && delta.held_max == 2 );
    nx_sync_lock_since( &stats, &last, &delta );
    assert( !delta.taken && !delta.waited && !delta.wait_ticks && !delta.wait_max && !delta.held_ticks &&
            !delta.held_max );
    assert( stats.taken == 4 && stats.wait_ticks == 44 );

    /* Where the longest hold was: only a longer hold moves it, a report takes
     * it and starts over, a hold of unknown place says none. */
    {
        static const struct nx_sync_lock_site a = { "a", 10 }, a_end = { "a", 20 }, b = { "b", 30 },
                                              b_end = { "c", 40 };

        nx_sync_lock_since( &stats, &last, &delta );
        nx_sync_lock_held_at( &stats, 5, &a, &a_end );
        nx_sync_lock_held_at( &stats, 9, &b, &b_end );
        nx_sync_lock_held_at( &stats, 3, &a, &a_end );
        nx_sync_lock_held_at( &stats, 9, &a, &a_end );
        assert( stats.held_max == 9 && stats.held_max_taken.func == b.func && stats.held_max_taken.line == 30 );
        nx_sync_lock_since( &stats, &last, &delta );
        assert( delta.held_max == 9 && delta.held_max_taken.func == b.func && delta.held_max_taken.line == 30 &&
                delta.held_max_ended.func == b_end.func && delta.held_max_ended.line == 40 );
        assert( !stats.held_max_taken.func && !stats.held_max_taken.line && !stats.held_max_ended.func &&
                !stats.held_max_ended.line );
        nx_sync_lock_held_at( &stats, 2, &a, &a_end );
        nx_sync_lock_held( &stats, 4 );
        nx_sync_lock_since( &stats, &last, &delta );
        assert( delta.held_max == 4 && !delta.held_max_taken.func && !delta.held_max_ended.func );
        nx_sync_lock_since( &stats, &last, &delta );
        assert( !delta.held_max && !delta.held_max_taken.func );
    }

    puts( "sync_lock: lock boost rules, the priority word and lock counters passed" );
    return 0;
}
