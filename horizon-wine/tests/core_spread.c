/* Host test for thread spreading (source/core_spread.h). The threads and their
 * loads are those of [THREADS] lines in early logs
 * of CloverPit, Test Drive Unlimited and The Forest.
 * Early builds did not read the cores' idle time, so each core's busy share here is the
 * sum of the loads listed on it plus 1% for what the list does not show, and
 * core 3 carries 40% of the system's own work beside the graphics worker
 * (Carafe measured up to 60-65% of core 3 taken by the system). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "core_spread.h"

#define SYSTEM_APP   10   /* on each of cores 0-2: what [THREADS] leaves out */
#define SYSTEM_CORE3 400  /* on core 3 */

struct world
{
    struct nx_spread_thread threads[16];
    const char *names[16];
    unsigned int count;
    unsigned int extra[NX_SPREAD_CORES];  /* load on each core that no listed thread explains */
    int four;
};

static unsigned int add( struct world *w, unsigned int id, const char *name, int core, unsigned int load,
                         int graphics )
{
    struct nx_spread_thread *t = &w->threads[w->count];

    memset( t, 0, sizeof(*t) );
    t->id = id;
    t->load = load;
    t->core = core;
    t->graphics = graphics;
    t->helper = graphics && core == NX_SPREAD_CORE3;
    w->names[w->count] = name;
    return w->count++;
}

static void cores_of( const struct world *w, struct nx_spread_core *cores )
{
    unsigned int i, c;

    for (c = 0; c < NX_SPREAD_CORES; c++)
    {
        cores[c].busy = w->extra[c];
        cores[c].known = 1;
    }
    for (i = 0; i < w->count; i++)
        if (w->threads[i].core >= 0) cores[w->threads[i].core].busy += w->threads[i].load;
    for (c = 0; c < NX_SPREAD_CORES; c++) if (cores[c].busy > 1000) cores[c].busy = 1000;
}

static void world_init( struct world *w, int four )
{
    memset( w, 0, sizeof(*w) );
    w->four = four;
    w->extra[0] = w->extra[1] = w->extra[2] = SYSTEM_APP;
    w->extra[3] = four ? SYSTEM_CORE3 : 0;
}

/* What the runtime does with a move: the thread's core, its flags, its hold. */
static void apply( struct world *w, const struct nx_spread_move *move )
{
    struct nx_spread_thread *t = &w->threads[move->thread];

    t->core = move->to;
    if (move->kind == NX_SPREAD_OFF_CORE3) { t->helper = 0; t->spread = 1; }
    if (move->kind == NX_SPREAD_BACK_CORE3) { t->helper = 1; t->spread = 0; }
    t->hold = NX_SPREAD_HOLD;
}

/* One round as wine_nx_thread_balance has it: holds run down, then a step. */
static enum nx_spread_kind round_of( struct world *w, struct nx_spread_state *state, struct nx_spread_move *move )
{
    struct nx_spread_core cores[NX_SPREAD_CORES];
    enum nx_spread_kind kind;
    unsigned int i;

    for (i = 0; i < w->count; i++) if (w->threads[i].hold) w->threads[i].hold--;
    cores_of( w, cores );
    kind = nx_spread_step( state, cores, w->four, w->threads, w->count, move );
    if (kind != NX_SPREAD_NONE) apply( w, move );
    return kind;
}

/* TDU: [THREADS] 16 threads use 1.47 cores: 4w@0 95.9% 20w:wined3d_cs@3 43.7% 40w@2 4.4%
 * 32w:wine_dsound_mixer@0 1.4% 64w@2 0.7% 0s@0 0.5% (the server thread's load joins its client's). */
static void tdu( struct world *w, int four )
{
    world_init( w, four );
    add( w, 4, "", 0, 964, 0 );
    add( w, 20, "wined3d_cs", four ? 3 : 1, 437, 1 );
    add( w, 40, "", 2, 44, 0 );
    add( w, 32, "wine_dsound_mixer", 0, 14, 0 );
    add( w, 64, "", 2, 7, 0 );
}

/* CloverPit: [THREADS] 56 threads use 1.39 cores: 4w@2 79.6% 116w:UnityGfxDeviceWorker@0 14.3%
 * 20w:Job.Worker 0@0 12.6% 24w:Job.Worker 1@0 12.1% 112w:dxvk-cs@3 10.2% 128w@1 3.5%
 * 108w:dxvk-queue@1 1.7% 168w@0 1.3% 104w:dxvk-submit@0 0.7% 172w@2 0.7% */
static void cloverpit( struct world *w, int four )
{
    world_init( w, four );
    add( w, 4, "", 2, 796, 0 );
    add( w, 116, "UnityGfxDeviceWorker", 0, 143, 0 );
    add( w, 20, "Job.Worker 0", 0, 126, 0 );
    add( w, 24, "Job.Worker 1", 0, 121, 0 );
    add( w, 112, "dxvk-cs", four ? 3 : 1, 102, 1 );
    add( w, 128, "", 1, 35, 0 );
    add( w, 108, "dxvk-queue", 1, 17, 0 );
    add( w, 168, "", 0, 13, 0 );
    add( w, 104, "dxvk-submit", 0, 7, 0 );
    add( w, 172, "", 2, 7, 0 );
}

/* The Forest: [THREADS] 39 threads use 1.41 cores: 36w:UnityGfxDeviceWorker@2 39.5%
 * 32w:dxvk-cs@3 36.9% 4w@0 22.8% 40w:Worker Thread@0 20.2% 44w:Worker Thread@1 18.8% 0s@0 0.7%
 * 16w:AsyncReadManager@0 0.6% 20w:dxvk-dyasync@1 0.6% */
static void forest( struct world *w )
{
    world_init( w, 1 );
    add( w, 36, "UnityGfxDeviceWorker", 2, 395, 0 );
    add( w, 32, "dxvk-cs", 3, 369, 1 );
    add( w, 4, "", 0, 235, 0 );
    add( w, 40, "Worker Thread", 0, 202, 0 );
    add( w, 44, "Worker Thread", 1, 188, 0 );
    add( w, 16, "AsyncReadManager", 0, 6, 0 );
    add( w, 20, "dxvk-dyasync", 1, 6, 0 );
}

static void no_moves_for( struct world *w, struct nx_spread_state *state, unsigned int rounds )
{
    struct nx_spread_move move;
    unsigned int r;

    for (r = 0; r < rounds; r++) assert( round_of( w, state, &move ) == NX_SPREAD_NONE );
}

int main(void)
{
    struct world w;
    struct nx_spread_state state;
    struct nx_spread_move move;
    struct nx_spread_core cores[NX_SPREAD_CORES];
    unsigned int moves[5] = { 0, 2, 1, 0, 3 }, r;
    char line[300];

    /* TDU: wined3d_cs, 43.7% at priority 63 beside the system on core 3, while
     * cores 1 and 2 idle and the main thread spins on core 0 waiting for it.
     * Wanted at once, made in the second round, to the idlest core: 1. */
    tdu( &w, 1 );
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OFF_CORE3 );
    assert( move.thread == 1 && move.from == 3 && move.to == 1 );
    cores_of( &w, cores );
    cores[3].busy = 837;  /* as it was before the move */
    cores[1].busy = 10;
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 1 );
    assert( !strcmp( line, "[BALANCE] spread 20w:wined3d_cs 3->1 43.7%: waited on at priority 63, core 3 83.7% "
                           "busy, core 1 99.0% idle (#1)" ) );
    /* Given a core of its own it runs more (60%); nothing moves after that,
     * the main thread least of all. */
    w.threads[1].load = 600;
    no_moves_for( &w, &state, 30 );
    assert( w.threads[0].core == 0 && w.threads[1].core == 1 );

    /* Its core fills up with the game's work (a 50% thread put beside it):
     * with core 2 idle it goes over there... */
    add( &w, 70, "", 1, 500, 0 );
    w.extra[2] = 50;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OVER && move.thread == 1 && move.from == 1 && move.to == 2 );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 2 );
    assert( strstr( line, "[BALANCE] spread 20w:wined3d_cs 1->2 60.0%: core 1 " ) && strstr( line, "(#2)" ) );
    /* ... and once core 2 is full too, back to core 3 -- not before its hold
     * is over, and only when it has been wanted two rounds running. */
    w.extra[1] = w.extra[2] = 500;
    w.threads[5].core = 2;      /* the 50% thread follows it */
    for (r = 1; r < NX_SPREAD_HOLD; r++) assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_BACK_CORE3 && move.to == 3 && w.threads[1].helper );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 3 );
    assert( strstr( line, "[BALANCE] spread 20w:wined3d_cs 2->3 60.0%: core 2 " ) &&
            strstr( line, "no room on cores 0-2 (#3)" ) );
    /* With no room on cores 0-2 it stays on core 3, whatever its load. */
    no_moves_for( &w, &state, 30 );
    assert( w.threads[1].core == 3 );

    /* Alone on a full core a worker taken off core 3 stays: core 3 gives less. */
    tdu( &w, 1 );
    w.threads[1].core = 1;
    w.threads[1].helper = 0;
    w.threads[1].spread = 1;
    w.threads[1].load = 980;
    w.extra[2] = 900;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 20 );

    /* With four-cores=0 wined3d_cs is an ordinary thread on core 1: nothing moves. */
    tdu( &w, 0 );
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 20 );
    /* Nor does a worker on core 3 move when core 3 is not ours to use. */
    tdu( &w, 0 );
    w.threads[1].core = 3;
    w.threads[1].helper = 1;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 20 );

    /* The Forest: dxvk-cs at 63% on core 3, the main thread at a third of core
     * 0, cores 1 and 2 empty: off to core 1. */
    world_init( &w, 1 );
    add( &w, 32, "dxvk-cs", 3, 630, 1 );
    add( &w, 4, "", 0, 336, 0 );
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OFF_CORE3 && move.to == 1 );
    /* Later, loading: the busiest core room enough is 1 (79.6% idle); the two
     * threads on core 0 stay, as no core has two busy threads fewer. */
    forest( &w );
    cores_of( &w, cores );
    assert( nx_spread_want( cores, 1, w.threads, w.count, &move ) == NX_SPREAD_OFF_CORE3 );
    assert( move.thread == 1 && move.to == 1 );
    w.threads[1].core = 1;
    w.threads[1].helper = 0;
    w.threads[1].spread = 1;
    cores_of( &w, cores );
    assert( nx_spread_want( cores, 1, w.threads, w.count, &move ) == NX_SPREAD_NONE );

    /* CloverPit: the three Unity threads share core 0, core 1 is all but empty,
     * the main thread runs alone on core 2. One worker -- not the one leading
     * core 0 -- goes to core 1; with two busy threads left on core 0 and one
     * on core 1 nothing more moves, and the main thread never does. */
    cloverpit( &w, 1 );
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_APART );
    assert( move.thread == 2 && move.from == 0 && move.to == 1 && move.crowd == 3 );
    cores_of( &w, cores );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[2], w.names[2], cores, 1 );
    assert( strstr( line, "[BALANCE] apart 20w:Job.Worker 0 0->1 12.6%: 3 busy threads on core 0, core 1 " ) );
    no_moves_for( &w, &state, 60 );
    assert( w.threads[0].core == 2 && w.threads[1].core == 0 && w.threads[3].core == 0 && w.threads[4].core == 3 );
    /* The same with four-cores=0: dxvk-cs is on core 1 at 10%, and the worker still goes there. */
    cloverpit( &w, 0 );
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_APART && move.to == 1 );
    no_moves_for( &w, &state, 60 );
    /* With core 3 taken up by the system, CloverPit's dxvk-cs (10%) leaves it
     * first; the worker follows two rounds later. */
    cloverpit( &w, 1 );
    w.extra[3] = 860;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OFF_CORE3 && move.thread == 4 && move.to == 1 );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_APART && move.thread == 2 && move.to == 1 );
    no_moves_for( &w, &state, 60 );

    /* Threads the program pinned, and threads still held, stay; a core not
     * read from the kernel takes nobody. */
    cloverpit( &w, 1 );
    w.threads[2].fixed = w.threads[3].fixed = 1;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 10 );
    tdu( &w, 1 );
    w.threads[1].fixed = 1;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 10 );
    tdu( &w, 1 );
    cores_of( &w, cores );
    cores[0].known = cores[1].known = cores[2].known = 0;
    memset( &state, 0, sizeof(state) );
    assert( nx_spread_step( &state, cores, 1, w.threads, w.count, &move ) == NX_SPREAD_NONE );
    assert( nx_spread_step( &state, cores, 1, w.threads, w.count, &move ) == NX_SPREAD_NONE );
    tdu( &w, 1 );
    w.threads[1].hold = 3;
    cores_of( &w, cores );
    assert( nx_spread_want( cores, 1, w.threads, w.count, &move ) == NX_SPREAD_NONE );
    /* Cores 0-2 half busy each: wined3d_cs (43.7%) would leave less than
     * NX_SPREAD_ROOM idle on any of them, so it stays on core 3. */
    tdu( &w, 1 );
    w.extra[1] = 500;
    w.extra[2] = 450;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 10 );
    /* Core 3 not read: the line says so. */
    tdu( &w, 1 );
    cores_of( &w, cores );
    cores[3].known = 0;
    assert( nx_spread_want( cores, 1, w.threads, w.count, &move ) == NX_SPREAD_OFF_CORE3 );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 1 );
    assert( strstr( line, "waited on at priority 63, core 3 not read, core 1 99.0% idle (#1)" ) );
    /* A graphics worker taken off core 3 may lead the main thread's core: the
     * main thread still stays, and the other worker there moves. */
    world_init( &w, 1 );
    add( &w, 32, "dxvk-cs", 0, 500, 1 );
    w.threads[0].spread = 1;
    add( &w, 4, "", 0, 300, 0 );
    add( &w, 40, "Worker Thread", 0, 120, 0 );
    cores_of( &w, cores );
    assert( nx_spread_want( cores, 1, w.threads, w.count, &move ) == NX_SPREAD_APART );
    assert( move.thread == 2 && move.to == 1 && move.crowd == 3 );
    /* A light worker on a core 3 with room stays there. */
    tdu( &w, 1 );
    w.threads[1].load = 150;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 10 );

    /* A move wanted one round and another the next is never made. */
    tdu( &w, 1 );
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 20; r++)
    {
        w.extra[1] = r & 1 ? 10 : 500;
        w.extra[2] = r & 1 ? 500 : 10;
        assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    }

    /* A core that fills and empties every few rounds: the worker moves, but
     * never twice within NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1 rounds. */
    tdu( &w, 1 );
    memset( &state, 0, sizeof(state) );
    {
        unsigned int last = 0, made = 0;

        for (r = 1; r <= 200; r++)
        {
            w.extra[1] = w.extra[2] = (r / 3) % 2 ? 900 : 10;
            if (round_of( &w, &state, &move ) == NX_SPREAD_NONE) continue;
            assert( !made || r - last >= NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1 );
            last = r;
            made++;
        }
        assert( made >= 2 && made <= 200 / (NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1) + 1 );
    }

    /* Busy shares from idle ticks: 2 s at 19.2 MHz, half of it idle. */
    assert( nx_spread_busy( 19200000ull + 5, 5, 38400000ull ) == 500 );
    assert( nx_spread_busy( 38400000ull, 0, 38400000ull ) == 0 );
    assert( nx_spread_busy( 0, 0, 38400000ull ) == 1000 );
    assert( nx_spread_busy( 4, 5, 38400000ull ) == 0 );
    assert( nx_spread_busy( 5, 0, 0 ) == 0 );

    /* The [CORES] line: a core not read is "?". */
    cores[0].busy = 964; cores[0].known = 1;
    cores[1].busy = 52; cores[1].known = 1;
    cores[2].busy = 61; cores[2].known = 1;
    cores[3].known = 0;
    nx_spread_cores_line( line, sizeof(line), cores, 4, 10, 1, moves );
    assert( !strcmp( line, "[CORES] busy over 10 s: 0 96.4% 1 5.2% 2 6.1% 3 ?; moves: 2 off core 3, 1 back, "
                           "0 over, 3 apart" ) );
    nx_spread_cores_line( line, sizeof(line), cores, 3, 10, 0, moves );
    assert( !strcmp( line, "[CORES] busy over 10 s: 0 96.4% 1 5.2% 2 6.1%; thread spread off" ) );

    puts( "thread spread: TDU's and The Forest's graphics workers off core 3, back when cores 0-2 fill, "
          "CloverPit's workers apart, the main thread never moved, no move before it is confirmed or while held" );
    return 0;
}
