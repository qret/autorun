/* Host test for shared cores (source/core_place.h) and the spread's rules
 * while cores are shared (source/core_spread.h, nx_spread_state.shared).
 *
 * The loads are those of [THREADS] and [CORES] lines in the logs:
 * CloverPit: 4w alone on core 0 at
 * 89-92%, Unity's workers on the others, dxvk-cs on core 3 at 7-12%, 24-25
 * frames a second; Test Drive Unlimited: 4w 96.4%, wined3d_cs on
 * core 3 43.7%; DmC, the black screen: 4w 66.9% and its server
 * thread 32.7% on core 0, no frames; Mafia II: cores 0-2 at
 * 94.5/90.8/92.0% at 17-19 frames a second, the renderer 72-77% in the heavy
 * scenes; Megabonk: 4w 68-80%;
 * BALDI: the main thread's cores chosen by Unity. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_place.h"

#define SECOND (NX_PLACE_TICK_HZ)
#define ROUND  (2 * SECOND)

/* One round of the guard at fps frames a second (tenths): as many frames
 * over ten seconds, for whole frames. */
static enum nx_place_event guard_at( struct nx_place_state *s, unsigned int tenths )
{
    return nx_place_guard( s, tenths, 10 * SECOND );
}

/* Rounds at fps until an event; returns it, the rounds it took in *rounds. */
static enum nx_place_event guard_until( struct nx_place_state *s, unsigned int tenths, unsigned int limit,
                                        unsigned int *rounds )
{
    enum nx_place_event event = NX_PLACE_NONE;
    unsigned int r;

    for (r = 1; r <= limit && (event = guard_at( s, tenths )) == NX_PLACE_NONE; r++);
    if (rounds) *rounds = r;
    return event;
}

static void line_is( const char *line, const char *want )
{
    if (strcmp( line, want ))
    {
        fprintf( stderr, "line:\n%s\nwanted:\n%s\n", line, want );
        abort();
    }
}

static void guard_line_is( const struct nx_place_state *s, enum nx_place_event event, const char *want )
{
    char line[320];

    nx_place_guard_line( line, sizeof(line), event, s );
    line_is( line, want );
}

static void guard( void )
{
    struct nx_place_state s;
    unsigned int r;

    /* Pinned until frames flow: DmC's black screen (197) never shares. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    for (r = 0; r < 100; r++) assert( nx_place_guard( &s, 0, ROUND ) == NX_PLACE_NONE );
    assert( s.mode == NX_PLACE_WAIT );
    /* Nor while they come at a few a second, nor with a round without them
     * in the window: it starts again. */
    for (r = 0; r < 4; r++) assert( guard_at( &s, 245 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 30 ) == NX_PLACE_NONE );
    for (r = 0; r < 4; r++) assert( guard_at( &s, 245 ) == NX_PLACE_NONE );

    /* CloverPit: 10 s pinned at 24.5, then shared. */
    assert( guard_at( &s, 245 ) == NX_PLACE_SHARE && s.mode == NX_PLACE_TRIAL && s.pinned == 245 );
    guard_line_is( &s, NX_PLACE_SHARE, "[PLACE] shared cores on: 24.5 fps pinned over 10 s; the game's threads now "
                                       "share cores 0-2, and one 75%+ busy gets a core of its own" );
    /* The round of the change is not measured, then 10 s: as good, kept. */
    assert( guard_until( &s, 251, 20, &r ) == NX_PLACE_KEPT && r == NX_PLACE_SETTLE + NX_PLACE_SPAN );
    assert( s.mode == NX_PLACE_SHARED && s.shared == 251 );
    guard_line_is( &s, NX_PLACE_KEPT, "[PLACE] guard: shared 25.1 fps against 24.5 pinned: kept" );
    /* A 10% swing is the scene's: nothing. */
    for (r = 0; r < 40; r++) assert( guard_at( &s, r % 10 < 5 ? 251 : 226 ) == NX_PLACE_NONE );

    /* The first window shared draws a third fewer (DmC lost 16 frames
     * of 20 with a worker on the main thread's core): pinned again to
     * compare, and pinned again does as well as before -- twice running,
     * against noise: the placement it is, pinned for the rest of the run. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 300, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 200, 10, NULL ) == NX_PLACE_COMPARE && s.mode == NX_PLACE_CHECK && s.checks == 1 );
    guard_line_is( &s, NX_PLACE_COMPARE, "[PLACE] guard: shared 20.0 fps against 30.0 pinned: pinned for 10 s to "
                                         "compare (check 1 of 6)" );
    assert( guard_until( &s, 290, 10, &r ) == NX_PLACE_REPEAT && r == NX_PLACE_SETTLE + NX_PLACE_SPAN );
    assert( s.mode == NX_PLACE_TRIAL && s.wins == 1 );
    guard_line_is( &s, NX_PLACE_REPEAT, "[PLACE] guard: pinned again 29.0 fps, 30.0 before, against 20.0 shared: "
                                        "shared once more to be sure" );
    assert( guard_until( &s, 210, 10, NULL ) == NX_PLACE_COMPARE && s.mode == NX_PLACE_CHECK );
    assert( guard_until( &s, 290, 10, NULL ) == NX_PLACE_BACK && s.mode == NX_PLACE_PINNED );
    guard_line_is( &s, NX_PLACE_BACK, "[PLACE] guard: pinned again 29.0 fps, 30.0 before, against 21.0 shared: "
                                      "pinned for the rest of this run" );
    for (r = 0; r < 100; r++) assert( guard_at( &s, r & 1 ? 500 : 100 ) == NX_PLACE_NONE );
    assert( s.mode == NX_PLACE_PINNED );
    /* Pinned wins once, then shared holds up: shared it stays. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 300, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 200, 10, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 290, 10, NULL ) == NX_PLACE_REPEAT );
    assert( guard_until( &s, 280, 10, NULL ) == NX_PLACE_KEPT && s.mode == NX_PLACE_SHARED && !s.wins );

    /* ... but pinned again no better than shared (22.0 against 20.0): the
     * scene got heavier, shared again. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 300, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 200, 10, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 220, 10, NULL ) == NX_PLACE_AGAIN && s.mode == NX_PLACE_SHARED );
    guard_line_is( &s, NX_PLACE_AGAIN, "[PLACE] guard: pinned again 22.0 fps against 20.0 shared: the scene, not "
                                       "the placement; shared again" );

    /* A drop while shared, from one window to the next. Not within a minute
     * of the last check: the windows go on. */
    for (r = 0; r < NX_PLACE_SPAN + NX_PLACE_SETTLE; r++) assert( guard_at( &s, 400 ) == NX_PLACE_NONE );
    assert( s.shared == 400 );
    for (r = 0; r < NX_PLACE_SPAN; r++) assert( guard_at( &s, 300 ) == NX_PLACE_NONE );
    assert( s.shared == 300 && s.mode == NX_PLACE_SHARED );
    /* A minute on: the drop is checked -- pinned 10 s, then shared 10 s. */
    for (r = 0; r < NX_PLACE_GAP; r++) guard_at( &s, 300 );
    assert( guard_until( &s, 200, 10, NULL ) == NX_PLACE_COMPARE && s.mode == NX_PLACE_CHECK && s.drop );
    guard_line_is( &s, NX_PLACE_COMPARE, "[PLACE] guard: shared 20.0 fps against 30.0 shared before: pinned for 10 s "
                                         "to compare (check 2 of 6)" );
    assert( guard_until( &s, 290, 10, NULL ) == NX_PLACE_AGAIN && s.mode == NX_PLACE_CONFIRM );
    guard_line_is( &s, NX_PLACE_AGAIN, "[PLACE] guard: pinned 29.0 fps against 20.0 shared: shared again for 10 s to "
                                       "compare" );
    /* Shared again as good as pinned: the scene's, kept. */
    assert( guard_until( &s, 280, 10, NULL ) == NX_PLACE_SETTLED && s.mode == NX_PLACE_SHARED );
    guard_line_is( &s, NX_PLACE_SETTLED, "[PLACE] guard: shared again 28.0 fps, 20.0 before, pinned 29.0 between: "
                                         "kept" );
    /* A scene growing heavier: pinned no better than the drop, shared after
     * lower still. Pinned beats only one side: the scene's, kept. */
    for (r = 0; r < NX_PLACE_GAP; r++) guard_at( &s, 280 );
    assert( guard_until( &s, 200, 10, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 210, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 170, 10, NULL ) == NX_PLACE_SETTLED && s.mode == NX_PLACE_SHARED );
    /* Next time shared after is as low as before: once more, and pinned
     * again wins again -- pinned for good. */
    for (r = 0; r < NX_PLACE_GAP; r++) guard_at( &s, 280 );
    assert( guard_until( &s, 200, 10, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 290, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 210, 10, NULL ) == NX_PLACE_REPEAT && s.mode == NX_PLACE_CHECK );
    guard_line_is( &s, NX_PLACE_REPEAT, "[PLACE] guard: pinned 29.0 fps against shared 20.0 before and 21.0 after: "
                                        "pinned once more to be sure" );
    assert( guard_until( &s, 300, 10, NULL ) == NX_PLACE_AGAIN && s.mode == NX_PLACE_CONFIRM && s.dropped == 210 );
    assert( guard_until( &s, 220, 10, NULL ) == NX_PLACE_BACK && s.mode == NX_PLACE_PINNED );
    guard_line_is( &s, NX_PLACE_BACK, "[PLACE] guard: pinned 30.0 fps against shared 21.0 before and 22.0 after: "
                                      "pinned for the rest of this run" );

    /* A menu at 60 pinned, a heavy scene at 40 shared,
     * pinned to compare -- then a load, and the light scene after it pinned
     * at 60 was pinned for good. A round without frames while comparing
     * drops the comparison, uncounted; the first one starts over pinned. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 600, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_COMPARE && s.mode == NX_PLACE_CHECK && s.checks == 1 );
    assert( guard_at( &s, 400 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 0 ) == NX_PLACE_NONE && s.mode == NX_PLACE_CHECK );
    assert( guard_at( &s, 0 ) == NX_PLACE_CANCEL && s.mode == NX_PLACE_WAIT && !s.checks );
    guard_line_is( &s, NX_PLACE_CANCEL, "[PLACE] guard: no frames while comparing (a loading screen?): the "
                                        "comparison dropped, pinned and measuring again" );
    for (r = 0; r < 3; r++) assert( guard_at( &s, 0 ) == NX_PLACE_NONE );
    /* Not shared again for a minute. */
    assert( guard_until( &s, 600, 40, &r ) == NX_PLACE_SHARE && r >= NX_PLACE_GAP - 3 );
    assert( guard_until( &s, 600, 10, NULL ) == NX_PLACE_KEPT );
    /* The same in the first shared window, and after a drop's check: back
     * to shared, the check not counted. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 600, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_at( &s, 600 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 0 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 0 ) == NX_PLACE_CANCEL && s.mode == NX_PLACE_WAIT );
    assert( guard_until( &s, 600, 40, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 600, 10, NULL ) == NX_PLACE_KEPT );
    for (r = 0; r < NX_PLACE_GAP; r++) guard_at( &s, 600 );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_COMPARE && s.checks == 1 && s.drop == 1 );
    assert( guard_until( &s, 600, 10, NULL ) == NX_PLACE_AGAIN && s.mode == NX_PLACE_CONFIRM );
    assert( guard_at( &s, 600 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 0 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 0 ) == NX_PLACE_CANCEL && s.mode == NX_PLACE_SHARED && !s.checks );
    guard_line_is( &s, NX_PLACE_CANCEL, "[PLACE] guard: no frames while comparing (a loading screen?): the "
                                        "comparison dropped, shared" );
    for (r = 0; r < 4 * NX_PLACE_SPAN; r++) assert( guard_at( &s, 600 ) == NX_PLACE_NONE );
    assert( s.shared == 600 && s.mode == NX_PLACE_SHARED );

    /* Shared 15% worse than pinned (34 against 40) is no
     * drop of 20%, and stayed for good. Every 5 minutes of frames it is
     * checked all the same: pinned 40, shared 34 again -- pinned for good. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 340, 10, NULL ) == NX_PLACE_KEPT );
    assert( guard_until( &s, 340, 1000, &r ) == NX_PLACE_COMPARE && r == NX_PLACE_AUDIT * NX_PLACE_SPAN );
    assert( s.drop == 2 && s.audits == 1 && !s.checks );
    guard_line_is( &s, NX_PLACE_COMPARE, "[PLACE] guard: shared 34.0 fps for 5 min: pinned for 10 s to compare "
                                         "(checks every 5, 10, 20... min)" );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN && s.mode == NX_PLACE_CONFIRM );
    assert( guard_until( &s, 340, 10, NULL ) == NX_PLACE_REPEAT && s.mode == NX_PLACE_CHECK );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 340, 10, NULL ) == NX_PLACE_BACK && s.mode == NX_PLACE_PINNED );
    /* As good shared: kept, and the next check 10 minutes on, then 20. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 390, 10, NULL ) == NX_PLACE_KEPT );
    assert( guard_until( &s, 390, 1000, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 390, 10, NULL ) == NX_PLACE_SETTLED );
    assert( guard_until( &s, 390, 1000, &r ) == NX_PLACE_COMPARE && r == 2 * NX_PLACE_AUDIT * NX_PLACE_SPAN );
    guard_line_is( &s, NX_PLACE_COMPARE, "[PLACE] guard: shared 39.0 fps for 10 min: pinned for 10 s to compare "
                                         "(checks every 5, 10, 20... min)" );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 390, 10, NULL ) == NX_PLACE_SETTLED );
    assert( guard_until( &s, 390, 2000, &r ) == NX_PLACE_COMPARE && r == 4 * NX_PLACE_AUDIT * NX_PLACE_SPAN );
    /* Six drops checked, then a drop of 20% still is, every 5, 10... min. */
    assert( s.audits == 3 && !s.checks );

    /* Frames missing one round in nine. One round
     * without frames restarts the window but drops no comparison: a
     * change in, and two for each check every 5, 10, 20 min: 7 in 2000
     * rounds, not 444. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    {
        unsigned int changes = 0;
        int was = 0;

        for (r = 0; r < 2000; r++)
        {
            guard_at( &s, r % 9 == 8 ? 0 : nx_place_sharing( s.mode ) ? 300 : 300 );
            changes += nx_place_sharing( s.mode ) != was;
            was = nx_place_sharing( s.mode );
        }
        assert( changes == 1 + 2 * s.audits && s.audits <= 3 && !s.cancels );
    }
    /* Loads two rounds long, every 12 rounds, while comparing: three
     * dropped at most, then the window restarts as ever. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    {
        unsigned int changes = 0;
        int was = 0;

        for (r = 0; r < 2000; r++)
        {
            guard_at( &s, r % 12 >= 10 ? 0 : nx_place_sharing( s.mode ) ? 200 : 300 );
            changes += nx_place_sharing( s.mode ) != was;
            was = nx_place_sharing( s.mode );
        }
        assert( s.cancels == NX_PLACE_CANCELS && changes <= 40 );
    }

    /* Pinned wins once, then loses: the count starts again, one win later
     * is not two. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 390, 10, NULL ) == NX_PLACE_KEPT );
    assert( guard_until( &s, 340, 1000, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 340, 10, NULL ) == NX_PLACE_REPEAT && s.wins == 1 );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_SETTLED && !s.wins );
    assert( guard_until( &s, 340, 2000, NULL ) == NX_PLACE_COMPARE );
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_AGAIN );
    assert( guard_until( &s, 340, 10, NULL ) == NX_PLACE_REPEAT && s.mode == NX_PLACE_CHECK );

    /* A check every 5 min dropped by a load: not counted, the next one 5
     * minutes on again, not 10. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 400, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 390, 10, NULL ) == NX_PLACE_KEPT );
    assert( guard_until( &s, 390, 1000, NULL ) == NX_PLACE_COMPARE && s.audits == 1 );
    assert( guard_at( &s, 0 ) == NX_PLACE_NONE );
    assert( guard_at( &s, 0 ) == NX_PLACE_CANCEL && s.mode == NX_PLACE_SHARED && !s.audits );
    assert( guard_until( &s, 390, 1000, &r ) == NX_PLACE_COMPARE && r == NX_PLACE_AUDIT * NX_PLACE_SPAN );

    /* Six checks a run at most: a game whose scenes swing by a third every
     * 80 s, pinned no better, stays shared and stops checking. */
    memset( &s, 0, sizeof(s) );
    s.mode = NX_PLACE_WAIT;
    assert( guard_until( &s, 300, 10, NULL ) == NX_PLACE_SHARE );
    assert( guard_until( &s, 300, 10, NULL ) == NX_PLACE_KEPT );
    for (r = 0; r < 1000; r++)
    {
        enum nx_place_event event = guard_at( &s, (r / 40) % 2 ? 200 : 300 );

        assert( event != NX_PLACE_BACK );
        if (r == 500) assert( s.checks == NX_PLACE_CHECKS );
    }
    assert( s.checks == NX_PLACE_CHECKS && s.mode == NX_PLACE_SHARED );
    /* After the six only the checks every 5, 10... min: not each drop. */
    assert( s.audits <= 2 );
}

/* A thread as the runtime gives it to the rules. */
static struct nx_place_thread *add( struct nx_place_thread *threads, unsigned int *count, unsigned int id, int core,
                                    unsigned int load )
{
    struct nx_place_thread *t = &threads[(*count)++];

    memset( t, 0, sizeof(*t) );
    t->id = id;
    t->load = load;
    t->own = -1;
    t->core = core;
    t->seen = core >= 0 && core < NX_PLACE_CORES ? core : -1;
    t->movable = t->candidate = core < NX_PLACE_CORES;
    t->main = id == 4;
    return t;
}

static void busy_cores( struct nx_spread_core *cores, unsigned int b0, unsigned int b1, unsigned int b2,
                        unsigned int b3 )
{
    const unsigned int busy[4] = { b0, b1, b2, b3 };
    unsigned int c;

    for (c = 0; c < 4; c++)
    {
        cores[c].busy = busy[c];
        cores[c].peak = 0;
        cores[c].known = 1;
    }
}

/* One round while shared, as place_round_locked has it: observe, choose,
 * apply. Returns the kind. */
static enum nx_place_kind own_round( struct nx_place_state *s, const struct nx_spread_core *cores, int flowing,
                                     struct nx_place_thread *threads, unsigned int count,
                                     struct nx_place_change *change )
{
    enum nx_place_kind kind;

    nx_place_observe( threads, count );
    kind = nx_place_choose( s, cores, 7, flowing, threads, count, change );
    if (kind != NX_PLACE_KEEP)
    {
        threads[change->thread].own = kind == NX_PLACE_GIVE ? change->core : -1;
        threads[change->thread].hold = NX_PLACE_HOLD;
    }
    return kind;
}

static unsigned int rounds_to( struct nx_place_state *s, const struct nx_spread_core *cores, int flowing,
                               struct nx_place_thread *threads, unsigned int count, struct nx_place_change *change,
                               enum nx_place_kind want, unsigned int limit )
{
    unsigned int r;

    for (r = 1; r <= limit; r++)
        if (own_round( s, cores, flowing, threads, count, change ) == want) return r;
    return 0;
}

static void own_cores( void )
{
    struct nx_place_thread threads[16];
    struct nx_place_state s;
    struct nx_place_change change;
    struct nx_spread_core cores[4];
    unsigned int count, r;
    char line[320];

    /* CloverPit: the main thread alone on core 0 at 91%, Unity's workers
     * 14% 13% 12% on core 1, a few small ones on core 2. It keeps core 0
     * for itself once smoothed over 75% three rounds running: from a start
     * at nothing that is round 5. The rest is the shared cores'. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 4, 0, 910 );
    add( threads, &count, 116, 1, 143 );
    add( threads, &count, 20, 1, 126 );
    add( threads, &count, 24, 1, 121 );
    add( threads, &count, 128, 2, 35 );
    add( threads, &count, 112, 3, 102 );  /* dxvk-cs on core 3: not the placement's */
    busy_cores( cores, 920, 400, 50, 320 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 20 ) == 5 );
    assert( change.thread == 0 && change.core == 0 && threads[0].own == 0 && nx_place_owned( threads, count ) == 1 );
    nx_place_change_line( line, sizeof(line), &change, &threads[0], "", 6 );
    line_is( line, "[PLACE] own core 0 for 4w 88.2% (3 rounds over 75%); the shared cores 137.0% busy "
                   "together before, shared now 1+2" );
    /* Kept 30 rounds: nothing else is busy enough. */
    for (r = 0; r < 30; r++) assert( own_round( &s, cores, 1, threads, count, &change ) == NX_PLACE_KEEP );

    /* It eases off under 50% for five rounds (a menu): given back. */
    threads[0].load = 300;
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_TAKE, 20 ) == 6 );
    assert( change.why == NX_PLACE_EASED && threads[0].own < 0 );
    nx_place_change_line( line, sizeof(line), &change, &threads[0], "", 7 );
    line_is( line, "[PLACE] own core 0 back from 4w 31.0%: under 50% for 5 rounds; shared cores 0+1+2" );
    /* Busy again right away: not before its hold is over. */
    threads[0].load = 1000;
    for (r = 0; r < NX_PLACE_HOLD - 1; r++) assert( own_round( &s, cores, 1, threads, count, &change ) == NX_PLACE_KEEP );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 5 ) );

    /* Not without frames: DmC's black screen, 4w with its server thread at
     * 99.6% of core 0, polling for messages. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 4, 0, 996 );
    add( threads, &count, 28, 1, 120 );
    busy_cores( cores, 999, 150, 40, 300 );
    assert( !rounds_to( &s, cores, 0, threads, count, &change, NX_PLACE_GIVE, 30 ) );

    /* Not a thread whose cores the program chose (BALDI's main thread), and
     * not onto the core a busy one of those keeps (core 0): TDU's 4w, busy
     * on core 0 beside it, gets core 1, the least busy. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 8, 0, 990 )->candidate = 0;
    threads[0].pinned = 1;
    threads[0].movable = 0;
    add( threads, &count, 4, 0, 964 );
    add( threads, &count, 40, 2, 300 );
    busy_cores( cores, 1000, 100, 320, 830 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 20 ) );
    assert( change.thread == 1 && change.core == 1 );

    /* A thread free on the shared cores gets where it was seen most. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 4, -1, 900 )->seen = 2;
    add( threads, &count, 40, -1, 200 )->seen = 0;
    busy_cores( cores, 300, 100, 950, 300 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 20 ) && change.core == 2 );

    /* Mafia II's heavy scenes: the renderer 76% would get a core, but the
     * rest (cores 0-2 at 2773 thousandths together) would not fit the two
     * left at 85%: everyone shares. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 108, 2, 760 );
    add( threads, &count, 4, 0, 538 );
    add( threads, &count, 144, 0, 400 );
    add( threads, &count, 80, 1, 106 );
    busy_cores( cores, 945, 908, 920, 184 );
    assert( !rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 30 ) );
    /* Lighter around it (cores at 60%, 40%), it does. */
    busy_cores( cores, 600, 400, 800, 184 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 30 ) && change.thread == 0 );

    /* Megabonk's 4w at 68-80%: smoothed it stays under 75% three rounds
     * running, so it shares. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 4, 0, 740 );
    add( threads, &count, 36, 1, 300 );
    busy_cores( cores, 760, 320, 200, 300 );
    for (r = 0; r < 40; r++)
    {
        threads[0].load = r % 3 == 2 ? 680 : r % 3 ? 800 : 740;
        assert( own_round( &s, cores, 1, threads, count, &change ) == NX_PLACE_KEEP );
    }

    /* Two own cores at most and one always shared: three threads at 90%,
     * light around them -- the third shares. The main thread first among
     * equals. */
    memset( &s, 0, sizeof(s) );
    count = 0;
    add( threads, &count, 44, 1, 900 );
    add( threads, &count, 4, 0, 900 );
    add( threads, &count, 48, 2, 900 );
    busy_cores( cores, 400, 400, 400, 300 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 20 ) && change.thread == 1 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 3 ) );
    assert( !rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_GIVE, 30 ) );
    assert( __builtin_popcount( nx_place_owned( threads, count ) ) == 2 );

    /* The shared core full for five rounds while an own core is less busy:
     * the lighter own core is given back. */
    busy_cores( cores, 400, 400, 990, 300 );
    for (r = 0; r < 3; r++) threads[r].load = r == 1 ? 900 : 800;
    threads[2].own = -1;
    threads[0].own = 1;
    threads[1].own = 0;
    threads[0].hold = threads[1].hold = 0;
    busy_cores( cores, 400, 400, 990, 300 );
    assert( rounds_to( &s, cores, 1, threads, count, &change, NX_PLACE_TAKE, 20 ) == NX_PLACE_FREE_ROUNDS );
    assert( change.why == NX_PLACE_CROWDED && change.thread == 0 );

    /* Compiling a pipeline on all cores for a moment: its own core kept,
     * not taken back and given again. */
    threads[1].paused = 1;
    threads[1].candidate = threads[1].movable = 0;
    for (r = 0; r < 10; r++) assert( own_round( &s, cores, 1, threads, count, &change ) != NX_PLACE_TAKE ||
                                     change.thread != 1 );
    assert( threads[1].own == 0 );
    threads[1].paused = 0;
    threads[1].candidate = threads[1].movable = 1;

    /* An own core's thread the program pins, or that leaves for core 3: its
     * core back at once, hold or not. */
    threads[1].candidate = 0;
    threads[1].hold = NX_PLACE_HOLD;
    assert( own_round( &s, cores, 1, threads, count, &change ) == NX_PLACE_TAKE );
    assert( change.thread == 1 && change.why == NX_PLACE_UNPLACED );
}

/* The spread's rules while cores are shared: no thread moved over or apart
 * (the kernel's own work then), a graphics worker off core 3 not onto an own
 * core. */
static void spread_shared( void )
{
    struct nx_spread_thread threads[8];
    struct nx_spread_state state;
    struct nx_spread_core cores[4];
    struct nx_spread_move move;
    unsigned int r;

    /* CloverPit: Unity's three workers on core 0, core 1 empty -- moved
     * apart when pinned, left to the kernel when shared. */
    memset( threads, 0, sizeof(threads) );
    threads[0] = (struct nx_spread_thread){ .id = 4, .load = 796, .core = 2, .main = 1 };
    threads[1] = (struct nx_spread_thread){ .id = 116, .load = 143, .core = 0 };
    threads[2] = (struct nx_spread_thread){ .id = 20, .load = 126, .core = 0 };
    threads[3] = (struct nx_spread_thread){ .id = 24, .load = 121, .core = 0 };
    busy_cores( cores, 400, 10, 806, 300 );
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 2; r++) nx_spread_step( &state, cores, 1, threads, 4, &move );
    assert( move.kind == NX_SPREAD_APART );
    memset( &state, 0, sizeof(state) );
    state.shared = 3;
    for (r = 0; r < 10; r++) assert( nx_spread_step( &state, cores, 1, threads, 4, &move ) == NX_SPREAD_NONE );

    /* A worker taken off core 3 whose core filled up: over to core 1 when
     * pinned, left where it is when shared. */
    memset( threads, 0, sizeof(threads) );
    threads[0] = (struct nx_spread_thread){ .id = 4, .load = 900, .core = 2, .main = 1 };
    threads[1] = (struct nx_spread_thread){ .id = 20, .load = 400, .core = 0, .graphics = 1, .spread = 1 };
    threads[2] = (struct nx_spread_thread){ .id = 40, .load = 560, .core = 0 };
    busy_cores( cores, 990, 100, 900, 300 );
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 2; r++) nx_spread_step( &state, cores, 1, threads, 3, &move );
    assert( move.kind == NX_SPREAD_OVER && move.to == 1 );
    memset( &state, 0, sizeof(state) );
    state.shared = 3;
    for (r = 0; r < 10; r++) assert( nx_spread_step( &state, cores, 1, threads, 3, &move ) == NX_SPREAD_NONE );

    /* TDU's wined3d_cs waited on on core 3; core 1 the main thread's own,
     * core 0 another thread's, both idle as they wait: to the shared core 2,
     * never an own core -- not only the main thread's, as pinned. */
    memset( threads, 0, sizeof(threads) );
    threads[0] = (struct nx_spread_thread){ .id = 4, .load = 900, .core = 1, .main = 1 };
    threads[1] = (struct nx_spread_thread){ .id = 20, .load = 437, .core = 3, .graphics = 1, .helper = 1 };
    threads[2] = (struct nx_spread_thread){ .id = 40, .load = 100, .core = 0 };
    busy_cores( cores, 100, 50, 200, 837 );
    memset( &state, 0, sizeof(state) );
    state.shared = 4;
    for (r = 0; r < 2; r++) nx_spread_step( &state, cores, 1, threads, 3, &move );
    assert( move.kind == NX_SPREAD_OFF_CORE3 && move.to == 2 );
}

static void lines( void )
{
    char line[200];
    int len;

    strcpy( line, "[CORES] x" );
    len = nx_place_cores_line( line, sizeof(line), (int)strlen( line ), NX_PLACE_OFF, 0, 0 );
    assert( !strcmp( line, "[CORES] x" ) && len == 9 );
    nx_place_cores_line( line, sizeof(line), 9, NX_PLACE_WAIT, 0, 0 );
    assert( !strcmp( line, "[CORES] x; placement pinned, measuring" ) );
    nx_place_cores_line( line, sizeof(line), 9, NX_PLACE_SHARED, 7, 0 );
    assert( !strcmp( line, "[CORES] x; placement shared 0+1+2" ) );
    nx_place_cores_line( line, sizeof(line), 9, NX_PLACE_TRIAL, 6, 1 );
    assert( !strcmp( line, "[CORES] x; placement shared 1+2, own 0" ) );
    nx_place_cores_line( line, sizeof(line), 9, NX_PLACE_CHECK, 0, 0 );
    assert( !strcmp( line, "[CORES] x; placement pinned to compare" ) );
    nx_place_cores_line( line, sizeof(line), 9, NX_PLACE_PINNED, 0, 0 );
    assert( !strcmp( line, "[CORES] x; placement pinned (the guard)" ) );
}

/* An idle own core opened: Mafia II's heavy
 * scenes, the renderer 108w at 57.5% on its own core 1, the shared cores 0
 * and 2 at 90.8% and 90.2%. One round at fps frames a second. */
static struct nx_spread_core open_cores_busy[4];

static enum nx_place_open_event open_at( struct nx_place_open *o, int sharing, unsigned int b0, unsigned int b1,
                                         unsigned int b2, unsigned int fps, struct nx_place_thread *threads,
                                         unsigned int count )
{
    busy_cores( open_cores_busy, b0, b1, b2, 300 );
    return nx_place_open_round( o, sharing, open_cores_busy, 7, 2ull * fps, ROUND, threads, count );
}

/* Rounds until want, 0 if not within limit; another event fails. */
static unsigned int open_until( struct nx_place_open *o, enum nx_place_open_event want, unsigned int b0,
                                unsigned int b1, unsigned int b2, unsigned int fps, struct nx_place_thread *threads,
                                unsigned int count, unsigned int limit )
{
    unsigned int r;

    for (r = 1; r <= limit; r++)
    {
        enum nx_place_open_event event = open_at( o, 1, b0, b1, b2, fps, threads, count );

        if (event == want) return r;
        assert( event == NX_PLACE_OPEN_NONE );
    }
    return 0;
}

static void mafia( struct nx_place_thread *threads, unsigned int *count )
{
    *count = 0;
    add( threads, count, 4, -1, 908 )->smooth = 908;
    add( threads, count, 108, 1, 575 )->smooth = 575;
    threads[1].own = 1;
    add( threads, count, 20, -1, 430 )->smooth = 430;  /* FMOD's mixer */
}

static void open_line_is( enum nx_place_open_event event, const struct nx_place_open *o, const char *name,
                          const char *want )
{
    char line[400];

    nx_place_open_line( line, sizeof(line), event, o, name );
    line_is( line, want );
}

static void open_own( void )
{
    struct nx_place_thread threads[8];
    struct nx_place_open o;
    unsigned int count, r;

    /* Opened once the frames closed are measured, 10 s: round 5. */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    assert( threads[1].open && !threads[0].open && !threads[2].open && o.core == 1 && o.mode == NX_PLACE_OPEN_TRIAL );
    assert( nx_place_open_cores( threads, count ) == 2 );
    open_line_is( NX_PLACE_OPEN_OPENED, &o, "RenderThread",
                  "[PLACE] own core 1 of 108w:RenderThread opened to the other threads: it ran 57.5%, the shared "
                  "cores 90.5% busy; it runs first there at priority 58 (30.0 fps before; own-core-open=0 turns it "
                  "off)" );
    /* Open, the others spread over three cores: their work is what the
     * shared two would carry, (850 + 850 + 950 - 575) / 2. Not calm. The
     * guard: a round to settle, then 10 s at 33 fps: kept. */
    assert( open_until( &o, NX_PLACE_OPEN_HELD, 850, 950, 850, 33, threads, count, 20 ) == 6 );
    assert( o.others == 1037 && o.mode == NX_PLACE_OPEN_KEPT && threads[1].open );
    open_line_is( NX_PLACE_OPEN_HELD, &o, "", "[PLACE] guard: own core 1 open 33.0 fps against 30.0 closed: kept open" );
    /* Kept while the others are busy, 30 rounds. */
    assert( !open_until( &o, NX_PLACE_OPEN_CALMED, 850, 950, 850, 33, threads, count, 30 ) );
    /* A core not read: not taken for calm. */
    for (r = 0; r < 10; r++)
    {
        busy_cores( open_cores_busy, 850, 950, 850, 300 );
        open_cores_busy[0].known = 0;
        assert( nx_place_open_round( &o, 1, open_cores_busy, 7, 66, ROUND, threads, count ) == NX_PLACE_OPEN_NONE );
    }
    /* A lighter scene: their work 56.2% of a shared core, five rounds. */
    assert( open_until( &o, NX_PLACE_OPEN_CALMED, 500, 700, 500, 33, threads, count, 20 ) == 5 );
    assert( !threads[1].open && o.core < 0 && o.was == 1 && o.mode == NX_PLACE_OPEN_SHUT );
    assert( !nx_place_open_cores( threads, count ) );
    open_line_is( NX_PLACE_OPEN_CALMED, &o, "RenderThread",
                  "[PLACE] own core 1 of 108w:RenderThread closed: the others' work fits the shared cores (56.2% "
                  "each)" );
    /* Heavy again: opened again once 10 s closed are measured. */
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 6 );

    /* The guard: fewer frames open. Closed, none opened for 60 s, then once
     * more, and after the second close none this run. */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    assert( open_until( &o, NX_PLACE_OPEN_GUARD, 850, 950, 850, 26, threads, count, 20 ) == 6 );
    assert( !threads[1].open && o.fails == 1 && o.mode == NX_PLACE_OPEN_SHUT );
    open_line_is( NX_PLACE_OPEN_GUARD, &o, "",
                  "[PLACE] guard: own core 1 open 26.0 fps, under 90% of closed: closed again (1 of 2; after the "
                  "last none is opened)" );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 40 ) == NX_PLACE_GAP );
    /* 27 of 30: not under 90%. */
    {
        struct nx_place_open copy = o;
        struct nx_place_thread kept[8];

        memcpy( kept, threads, sizeof(kept) );
        assert( open_until( &copy, NX_PLACE_OPEN_HELD, 850, 950, 850, 27, kept, count, 20 ) == 6 );
    }
    assert( open_until( &o, NX_PLACE_OPEN_GUARD, 850, 950, 850, 26, threads, count, 20 ) == 6 );
    assert( o.fails == 2 && o.mode == NX_PLACE_OPEN_OFF );
    assert( !open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 100 ) );
    /* Picked, its owner not raised to 58: not opened, the frames closed
     * kept, none opened for 60 s; then opened, the frames closed measured
     * meanwhile (a build said opened, closed it the next round). */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    assert( nx_place_open_refused( &o, threads, count ) == NX_PLACE_OPEN_REFUSED );
    assert( !threads[1].open && o.core < 0 && o.was == 1 && o.mode == NX_PLACE_OPEN_SHUT && o.closed == 300 );
    assert( !nx_place_open_cores( threads, count ) && !o.fails );
    open_line_is( NX_PLACE_OPEN_REFUSED, &o, "RenderThread",
                  "[PLACE] own core 1 of 108w:RenderThread not opened: it is not at 59 to raise to 58 (a lock or the "
                  "program has it); none opened for 30 rounds" );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 40 ) == NX_PLACE_GAP );
    assert( threads[1].open && o.core == 1 && o.mode == NX_PLACE_OPEN_TRIAL );
    /* Rounds without frames while open restart the guard's window. */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    assert( open_until( &o, NX_PLACE_OPEN_NONE, 850, 950, 850, 33, threads, count, 4 ) == 1 );
    for (r = 0; r < 3; r++) assert( open_at( &o, 1, 850, 950, 850, 33, threads, count ) == NX_PLACE_OPEN_NONE );
    assert( open_at( &o, 1, 850, 950, 850, 0, threads, count ) == NX_PLACE_OPEN_NONE );
    assert( open_at( &o, 1, 850, 950, 850, 0, threads, count ) == NX_PLACE_OPEN_NONE );
    assert( open_until( &o, NX_PLACE_OPEN_HELD, 850, 950, 850, 33, threads, count, 20 ) == 5 );

    /* The owner busy enough for its whole core: closed at once. */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    /* A second open mark (none should be): cleared, the first kept. */
    threads[2].open = 1;
    assert( open_at( &o, 1, 850, 950, 850, 30, threads, count ) == NX_PLACE_OPEN_NONE );
    assert( threads[1].open && !threads[2].open );
    threads[1].smooth = 920;
    assert( open_at( &o, 1, 850, 999, 850, 30, threads, count ) == NX_PLACE_OPEN_OWNED && !threads[1].open );
    open_line_is( NX_PLACE_OPEN_OWNED, &o, "RenderThread",
                  "[PLACE] own core 1 of 108w:RenderThread closed: it runs 92.0% of it" );
    /* Idle again: not before 10 s closed are measured anew. */
    threads[1].smooth = 575;
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 6 );
    /* Its core taken back, compiling, or the placement pinned: closed. */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    threads[1].own = -1;
    assert( open_at( &o, 1, 850, 950, 850, 30, threads, count ) == NX_PLACE_OPEN_GONE && !threads[1].open );
    open_line_is( NX_PLACE_OPEN_GONE, &o, "", "[PLACE] own core 1 of 108w closed: taken back, pinned, or not at 59 to raise" );
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    threads[1].paused = 1;
    assert( open_at( &o, 1, 850, 950, 850, 30, threads, count ) == NX_PLACE_OPEN_GONE && !threads[1].open );
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    assert( open_at( &o, 0, 850, 950, 850, 30, threads, count ) == NX_PLACE_OPEN_GONE && !threads[1].open );
    assert( open_at( &o, 0, 908, 599, 902, 30, threads, count ) == NX_PLACE_OPEN_NONE );
    /* The thread that held it gone: closed. */
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 20 ) == 5 );
    threads[1] = threads[2];
    count = 2;
    assert( open_at( &o, 1, 850, 950, 850, 30, threads, count ) == NX_PLACE_OPEN_GONE );

    /* Not opened: the owner at 70%; the shared cores at 89.9% on average;
     * a core not read; no frames (never measured closed); off. */
    mafia( threads, &count );
    threads[1].smooth = 700;
    nx_place_open_reset( &o, 1 );
    assert( !open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 40 ) );
    mafia( threads, &count );
    nx_place_open_reset( &o, 1 );
    assert( !open_until( &o, NX_PLACE_OPEN_OPENED, 900, 599, 898, 30, threads, count, 40 ) );
    nx_place_open_reset( &o, 1 );
    for (r = 0; r < 40; r++)
    {
        busy_cores( open_cores_busy, 908, 599, 902, 300 );
        open_cores_busy[2].known = 0;
        assert( nx_place_open_round( &o, 1, open_cores_busy, 7, 60, ROUND, threads, count ) == NX_PLACE_OPEN_NONE );
    }
    nx_place_open_reset( &o, 1 );
    assert( !open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 0, threads, count, 40 ) );
    nx_place_open_reset( &o, 0 );
    assert( !open_until( &o, NX_PLACE_OPEN_OPENED, 908, 599, 902, 30, threads, count, 40 ) );
    /* Busy one round in two: never two running. */
    nx_place_open_reset( &o, 1 );
    for (r = 0; r < 40; r++)
        assert( open_at( &o, 1, r % 2 ? 908 : 700, 599, 902, 30, threads, count ) == NX_PLACE_OPEN_NONE );
    /* Two own cores: the less busy one opened. Core 2 the only one shared. */
    mafia( threads, &count );
    threads[0].own = 0;
    threads[0].smooth = 650;
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 650, 599, 950, 30, threads, count, 20 ) == 5 );
    assert( o.core == 1 && threads[1].open && !threads[0].open && o.others == 950 );
    /* ... unless it compiles a pipeline on all cores: the other one. */
    mafia( threads, &count );
    threads[0].own = 0;
    threads[0].smooth = 650;
    threads[1].paused = 1;
    nx_place_open_reset( &o, 1 );
    assert( open_until( &o, NX_PLACE_OPEN_OPENED, 650, 599, 950, 30, threads, count, 20 ) == 5 );
    assert( o.core == 0 && threads[0].open && !threads[1].open );
    /* An open mark the state does not know of (a reset since): cleared. */
    mafia( threads, &count );
    threads[1].open = 1;
    nx_place_open_reset( &o, 1 );
    assert( open_at( &o, 1, 600, 599, 600, 30, threads, count ) == NX_PLACE_OPEN_NONE && !threads[1].open );
}

int main( void )
{
    guard();
    own_cores();
    spread_shared();
    lines();
    open_own();
    puts( "shared cores: pinned until frames flow, then shared; the guard pins again only when pinned beats shared "
          "on both sides, six checks a run at most; an own core for CloverPit's main thread, none without frames "
          "(DmC's black screen), for a thread the program pinned, for Mafia II's renderer while the rest would not "
          "fit, for Megabonk's 68-80% main thread; two at most, given back when eased or crowded; the spread "
          "leaves over and apart to the kernel and keeps own cores free; Mafia II's idle own core opened to the others, "
          "closed by its frame guard, when calm, when its owner fills it or loses it" );
    return 0;
}
