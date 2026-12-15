/* Host test for thread spreading (source/core_spread.h). The threads and their
 * loads are those of [THREADS] lines in early logs
 * of CloverPit, Test Drive Unlimited and The Forest.
 * Early builds did not read the cores' idle time, so each core's busy share here is the
 * sum of the loads listed on it plus 1% for what the list does not show, and
 * core 3 carries 40% of the system's own work beside the graphics worker
 * (Carafe measured up to 60-65% of core 3 taken by the system). Thread 4 is
 * the first Wine thread, the game's main thread.
 *
 * Then the early logs, from their own [THREADS] and [CORES] lines (replay):
 * DmC's and the moves an earlier build made in Fears to Fathom and
 * Gloomwood (207). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_spread.h"
#include "thread_profile.h"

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
    t->main = id == 4;
    w->names[w->count] = name;
    return w->count++;
}

static void cores_of( const struct world *w, struct nx_spread_core *cores )
{
    unsigned int i, c;

    for (c = 0; c < NX_SPREAD_CORES; c++)
    {
        cores[c].busy = w->extra[c];
        cores[c].peak = 0;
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
    if (move->kind == NX_SPREAD_OFF_CORE3) { t->helper = 0; t->spread = 1; t->spilled = 0; t->before = 0; }
    if (move->kind == NX_SPREAD_SPILL) { t->helper = 1; t->spread = 0; t->spilled = 1; t->before = t->load; }
    if (move->kind == NX_SPREAD_BACK_CORE3) { t->helper = 1; t->spread = 0; }
    t->hold = NX_SPREAD_HOLD;
}

/* One round as wine_nx_thread_balance has it: the cores' peaks (spread_measure),
 * holds run down, then a step. */
static enum nx_spread_kind round_with( struct world *w, struct nx_spread_state *state, struct nx_spread_move *move,
                                       struct nx_spread_core *cores )
{
    enum nx_spread_kind kind;
    unsigned int i;

    nx_spread_remember( state, cores );
    for (i = 0; i < w->count; i++) if (w->threads[i].hold) w->threads[i].hold--;
    kind = nx_spread_step( state, cores, w->four, w->threads, w->count, move );
    if (kind != NX_SPREAD_NONE) apply( w, move );
    return kind;
}

static enum nx_spread_kind round_of( struct world *w, struct nx_spread_state *state, struct nx_spread_move *move )
{
    struct nx_spread_core cores[NX_SPREAD_CORES];

    cores_of( w, cores );
    return round_with( w, state, move, cores );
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

/* A log's [THREADS] line as the runtime lists its threads: tid, w or s,
 * ":name", "@core", share of a core. A server thread's share joins its
 * client's (spread_round_locked); a pool worker's (0s) has none. */
static void from_threads_line( struct world *w, int four, const char *line )
{
    static char names[16][32];
    const char *p = strstr( line, "cores:" );

    world_init( w, four );
    assert( p );
    for (p += 6; *p == ' '; p++) {}
    while (*p)
    {
        const char *pct = strchr( p, '%' ), *at = pct, *name = "";
        unsigned int tid, load, i;
        char kind, *end;
        long core;

        assert( pct && w->count < 16 );
        tid = (unsigned int)strtoul( p, &end, 10 );
        kind = *end++;
        assert( kind == 'w' || kind == 's' );
        while (at > end && *at != '@') at--;
        assert( *at == '@' );
        if (*end == ':')
        {
            char *copy = names[w->count];

            assert( (size_t)(at - end - 1) < sizeof(names[0]) );
            memcpy( copy, end + 1, (size_t)(at - end - 1) );
            copy[at - end - 1] = 0;
            name = copy;
        }
        core = strtol( at + 1, &end, 10 );
        /* A Wine thread free to run on several cores is
         * followed by the cores it was seen on: @-1[0+2]. */
        if (*end == '[') end = strchr( end, ']' ) + 1;
        load = (unsigned int)strtoul( end, &end, 10 ) * 10;
        assert( *end == '.' );
        load += (unsigned int)(end[1] - '0');
        if (kind == 'w') add( w, tid, name, (int)core, load, nx_thread_graphics_worker( name ) );
        else for (i = 0; i < w->count; i++) if (w->threads[i].id == tid) w->threads[i].load += load;
        for (p = pct + 1; *p == ' '; p++) {}
    }
}

/* A log's [CORES] busy line: each core's busy share. */
static void from_cores_line( struct nx_spread_core *cores, const char *line )
{
    const char *p = strstr( line, "s:" );
    unsigned int c;

    assert( p );
    p += 2;
    for (c = 0; c < NX_SPREAD_CORES; c++)
    {
        char *end;

        assert( strtoul( p, &end, 10 ) == c );
        cores[c].busy = (unsigned int)strtoul( end, &end, 10 ) * 10;
        assert( *end == '.' );
        cores[c].busy += (unsigned int)(end[1] - '0');
        cores[c].peak = 0;
        cores[c].known = 1;
        p = end + 3;
    }
}

static unsigned int find( const struct world *w, unsigned int id )
{
    unsigned int i;

    for (i = 0; i < w->count; i++) if (w->threads[i].id == id) return i;
    assert( 0 );
    return 0;
}

/* Rounds of these busy shares on cores 0-3, two threads' loads set first (by
 * id; 0: none), until a move is made. */
static enum nx_spread_kind replay( struct world *w, struct nx_spread_state *state, struct nx_spread_move *move,
                                   const unsigned int busy[NX_SPREAD_CORES], unsigned int rounds,
                                   unsigned int id, unsigned int load, unsigned int id2, unsigned int load2 )
{
    struct nx_spread_core cores[NX_SPREAD_CORES];
    enum nx_spread_kind kind = NX_SPREAD_NONE;
    unsigned int r, c;

    if (id) w->threads[find( w, id )].load = load;
    if (id2) w->threads[find( w, id2 )].load = load2;
    for (r = 0; r < rounds && kind == NX_SPREAD_NONE; r++)
    {
        for (c = 0; c < NX_SPREAD_CORES; c++)
        {
            cores[c].busy = busy[c];
            cores[c].known = 1;
        }
        kind = round_with( w, state, move, cores );
    }
    return kind;
}

/* Replay logs of an earlier build by their lines. A [CORES]
 * line gives 10 s, five rounds; a round's own shares are in the [BALANCE] line
 * of a move made, and the rounds before it are made up to agree with the 10 s
 * shares around them (said where). */
static void old_logs( void )
{
    static const unsigned int dmc_busy[] = { 117, 880, 919, 480 }, dmc_wait[] = { 125, 100, 919, 607 },
                              dmc_move[] = { 125, 119, 919, 607 }, fears_busy[] = { 1000, 148, 53, 546 },
                              fears_wait[] = { 7, 148, 53, 630 }, gloom[] = { 5, 52, 721, 965 };
    struct world w;
    struct nx_spread_state state;
    struct nx_spread_move move;
    struct nx_spread_core cores[NX_SPREAD_CORES];
    char line[300];
    unsigned int r;

    /* 197 (TSO on, Spread threads on), the black screen: the main thread asks
     * the server for messages 180 thousand times a second, a pool worker (0s)
     * answering each request on its core at priority 57 while the main thread
     * waits for it. Core 0 is full, 1 and 2 idle -- and there is nothing to
     * move: one busy thread of the game on core 0, which is the main thread,
     * and the graphics workers on core 3 idle. An earlier build made no move either. */
    from_threads_line( &w, 1, "[THREADS] 28 threads use 1.00 cores: 4w@0 66.7% 0s@0 32.9% "
                              "88w:wine_dsound_mixer@1 0.7%" );
    add( &w, 52, "wined3d_cs", 3, 0, 1 );   /* [CORES] 52 wined3d_cs: core 3, priority 63 */
    add( &w, 112, "dxvk-cs", 3, 0, 1 );     /* [CORES] 112 dxvk-cs: core 3, priority 63 */
    assert( w.count == 4 && w.threads[0].load == 667 && w.threads[0].main && w.threads[1].core == 1 );
    from_cores_line( cores, "[CORES] busy over 10 s: 0 99.9% 1 1.0% 2 0.9% 3 8.6%; moves: 0 off core 3, 0 back, "
                            "0 over, 0 apart" );
    assert( cores[0].busy == 999 && cores[3].busy == 86 );
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 30; r++) assert( round_with( &w, &state, &move, cores ) == NX_SPREAD_NONE );
    /* Nor with the pool worker's share given to the main thread, as a
     * connection thread's would be: still the main thread alone. */
    w.threads[0].load += 329;
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 30; r++) assert( round_with( &w, &state, &move, cores ) == NX_SPREAD_NONE );
    /* Before, while it loaded (86.5% on core 0): one busy thread on each core. */
    from_threads_line( &w, 1, "[THREADS] 19 threads use 1.15 cores: 4w@0 79.7% 68w:RenderingThread@2 21.1% "
                              "28w:PoolThread@1 13.1% 56w:AsyncIOSystem@1 1.4%" );
    add( &w, 52, "wined3d_cs", 3, 0, 1 );
    from_cores_line( cores, "[CORES] busy over 10 s: 0 86.5% 1 29.8% 2 0.6% 3 20.6%; moves: 0 off core 3" );
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 30; r++) assert( round_with( &w, &state, &move, cores ) == NX_SPREAD_NONE );

    /* 196 (Spread threads off), in the game: UE3's RenderingThread alone on
     * core 2 at 88%, dxvk-cs at 6% on core 3 -- it would not move anything. */
    from_threads_line( &w, 1, "[THREADS] 44 threads use 1.23 cores: 116w:RenderingThread@2 85.7% "
                              "92w:AK::EventManager@0 13.8% 4w@1 11.8% 112w:dxvk-cs@3 5.6% 104w:dxvk-submit@1 1.1% "
                              "88w:wine_dsound_mixer@1 1.0% 176w@2 0.7% 108w:dxvk-queue@0 0.6% "
                              "172w:PxWorker00@1 0.6% 184w:PxWorker03@1 0.6% 180w:PxWorker02@0 0.5%" );
    assert( w.count == 11 && w.threads[3].graphics && w.threads[3].helper && !strcmp( w.names[1], "AK::EventManager" ) );
    from_cores_line( cores, "[CORES] busy over 10 s: 0 14.2% 1 16.4% 2 88.7% 3 28.8%; thread spread off" );
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 30; r++) assert( round_with( &w, &state, &move, cores ) == NX_SPREAD_NONE );

    /* 199 (WineD3D): an earlier build sent wined3d_cs to core 1, the main thread's --
     * "[BALANCE] spread 100w:wined3d_cs 3->1 37.9%: waited on at priority 63,
     * core 3 60.7% busy, core 1 88.1% idle" -- after 10 s of core 1 at 55.8%
     * ("0 11.7% 1 55.8% 2 91.9% 3 48.0%"), and the game fell from 16 frames a
     * second to 4 until the balancer took it away. Made up: core 1 at 88%
     * while the main thread ran (52.1% and its server's), then two rounds idle
     * while it waited; wined3d_cs under 30% until then. It goes to core 0. */
    from_threads_line( &w, 1, "[THREADS] 40 threads use 1.82 cores: 104w:RenderingThread@2 86.8% 4w@1 52.1% "
                              "100w:wined3d_cs@3 26.5% 28w:PoolThread@0 6.4% 56w:AsyncIOSystem@0 4.4% "
                              "208w:wine_dsound_mixer@0 3.1% 88w:wine_dsound_mixer@1 0.9% 224w@2 0.7%" );
    memset( &state, 0, sizeof(state) );
    assert( replay( &w, &state, &move, dmc_busy, 3, 100, 200, 0, 0 ) == NX_SPREAD_NONE );
    assert( replay( &w, &state, &move, dmc_wait, 1, 100, 379, 4, 60 ) == NX_SPREAD_NONE );
    assert( replay( &w, &state, &move, dmc_move, 1, 0, 0, 0, 0 ) == NX_SPREAD_OFF_CORE3 );
    assert( move.to == 0 && w.threads[move.thread].id == 100 );
    cores[0].busy = 125; cores[0].peak = 125; cores[0].known = 1;
    cores[3].busy = 607; cores[3].known = 1;
    nx_spread_describe( line, sizeof(line), &move, &w.threads[move.thread], w.names[move.thread], cores, 1 );
    assert( !strcmp( line, "[BALANCE] spread 100w:wined3d_cs 3->0 37.9%: waited on at priority 63, core 3 60.7% "
                           "busy, core 0 87.5% free (#1)" ) );

    /* 202, Fears to Fathom: "[BALANCE] spread 112w:dxvk-cs 3->0 42.5%: waited
     * on at priority 63, core 3 63.0% busy, core 0 99.3% idle", core 0 at
     * 63.1% over the 10 s before -- the main thread's, 60.6%. Made up: three
     * rounds of the main thread busy, then it waits. dxvk-cs goes to core 2
     * (5.3%) instead. */
    from_threads_line( &w, 1, "[THREADS] 44 threads use 1.12 cores: 4w@0 60.6% 112w:dxvk-cs@3 32.2% "
                              "116w:UnityGfxDeviceWorker@1 5.6% 20w:Job.Worker 0@1 3.9% 128w@1 3.6% "
                              "24w:Job.Worker 1@2 2.9% 100w:dxvk-dyasync@0 1.0% 16w:Finalizer@0 0.9%" );
    assert( !strcmp( w.names[3], "Job.Worker 0" ) && w.threads[3].core == 1 );
    memset( &state, 0, sizeof(state) );
    assert( replay( &w, &state, &move, fears_busy, 3, 112, 200, 4, 950 ) == NX_SPREAD_NONE );
    assert( replay( &w, &state, &move, fears_wait, 2, 112, 425, 4, 0 ) == NX_SPREAD_OFF_CORE3 );
    assert( move.to == 2 );

    /* 207, Gloomwood, loading: "[BALANCE] spread 112w:dxvk-cs 3->0 78.5%:
     * waited on at priority 63, core 3 96.5% busy, core 0 99.5% idle". Core 0
     * was the main thread's (4w@0 68.9% ten seconds before), idle while the
     * PreloadManager loaded: dxvk-cs now stays on core 3, as no other core
     * has room for it. */
    from_threads_line( &w, 1, "[THREADS] 41 threads use 1.50 cores: 112w:dxvk-cs@3 72.1% "
                              "172w:Loading.PreloadManager@2 69.2% 96w:Loading.AsyncRead@0 3.2% "
                              "116w:UnityGfxDeviceWorker@1 2.0% 20w:Job.Worker 0@1 1.7% 24w:Job.Worker 1@0 0.9%" );
    add( &w, 4, "", 0, 0, 0 );
    memset( &state, 0, sizeof(state) );
    assert( replay( &w, &state, &move, gloom, 30, 112, 785, 0, 0 ) == NX_SPREAD_NONE );
}

/* A [THREADS] line's threads put on their cores as spread_measure puts them
 * (nx_spread_place), over span ticks: a thread on one core there, @-1 free to
 * run on 0-2 and split by the cores it was seen on, [0+2] (equal looks). */
static void ours_from_threads_line( struct nx_spread_ours *ours, const char *line, unsigned long long span )
{
    const char *p = strstr( line, "cores:" );

    assert( p );
    memset( ours, 0, sizeof(*ours) );
    while ((p = strchr( p, '@' )))
    {
        unsigned int seen[NX_SPREAD_CORES] = { 0 }, load;
        char *end;
        long core = strtol( p + 1, &end, 10 );

        if (*end == '[')
        {
            for (end++; *end != ']'; end++) if (*end >= '0' && *end <= '3') seen[*end - '0'] = 1;
            end++;
        }
        load = (unsigned int)strtoul( end, &end, 10 ) * 10;
        assert( *end == '.' );
        load += (unsigned int)(end[1] - '0');
        nx_spread_place( ours, span * load / 1000, core >= 0 ? 1ull << core : 7, seen );
        p = end;
    }
}

/* What the [CORES] line says besides the shares: what else ran
 * on each core, our time on no known core, the frames a second. */
static void diagnostics( void )
{
    static const unsigned int none[NX_SPREAD_KINDS];
    const unsigned long long ten = 10 * NX_SPREAD_TICK_HZ, span[NX_SPREAD_CORES] = { ten, ten, ten, ten };
    const unsigned int seen[NX_SPREAD_CORES] = { 1, 1, 1, 0 }, split[NX_SPREAD_CORES] = { 3, 0, 1, 0 };
    struct nx_spread_core cores[NX_SPREAD_CORES];
    struct nx_spread_ours ours;
    struct world w;
    char line[400];
    int len;

    /* DmC 197, the black screen: core 0 99.9% busy, the main thread 66.7% and
     * the server's pool worker 32.9% on it -- nothing else ran there. */
    ours_from_threads_line( &ours, "[THREADS] 28 threads use 1.00 cores: 4w@0 66.7% 0s@0 32.9% "
                                   "88w:wine_dsound_mixer@1 0.7%", ten );
    from_cores_line( cores, "[CORES] busy over 10 s: 0 99.9% 1 1.0% 2 0.9% 3 8.6%; moves: 0 off core 3, 0 back, "
                            "0 over, 0 apart" );
    len = nx_spread_cores_line( line, sizeof(line), cores, 4, 10, 1, none );
    nx_spread_other_line( line, sizeof(line), len, cores, span, &ours, 4, ten, nx_spread_fps_tenths( 0, ten ) );
    assert( !strcmp( line, "[CORES] busy over 10 s: 0 99.9% 1 1.0% 2 0.9% 3 8.6%; moves: 0 off core 3, 0 back, "
                           "0 over, 0 apart, 0 spilled; other 0 0.3% 1 0.3% 2 0.9% 3 8.6%; fps=0.0" ) );

    /* Made up: the main thread free on 0-2 and seen on 0 and 2 alike, a
     * thread on core 1 busier than the core was over the same 10 s (readings
     * apart: other is 0, not below), one free and never seen (unplaced), core
     * 3 not read, 299 frames. */
    ours_from_threads_line( &ours, "[THREADS] 4 threads use 1.30 cores: 4w@-1[0+2] 80.0% "
                                   "68w:RenderingThread@2 30.0% 41w@1 10.0% 40w@-1 10.0%", ten );
    from_cores_line( cores, "[CORES] busy over 10 s: 0 60.0% 1 5.0% 2 90.0% 3 20.0%" );
    cores[3].known = 0;
    len = nx_spread_cores_line( line, sizeof(line), cores, 4, 10, 0, none );
    nx_spread_other_line( line, sizeof(line), len, cores, span, &ours, 4, ten, nx_spread_fps_tenths( 299, ten ) );
    assert( !strcmp( line, "[CORES] busy over 10 s: 0 60.0% 1 5.0% 2 90.0% 3 ?; thread spread off; "
                           "other 0 20.0% 1 0.0% 2 20.0% 3 ?; ours unplaced 10.0%; fps=29.9" ) );
    /* No frame count: no fps; four-cores off: cores 0-2. */
    len = nx_spread_cores_line( line, sizeof(line), cores, 3, 10, 0, none );
    nx_spread_other_line( line, sizeof(line), len, cores, span, &ours, 3, ten, -1 );
    assert( !strcmp( line, "[CORES] busy over 10 s: 0 60.0% 1 5.0% 2 90.0%; thread spread off; "
                           "other 0 20.0% 1 0.0% 2 20.0%; ours unplaced 10.0%" ) );
    /* The runtime's own threads not in the list: the compression helper on
     * core 3 at 6%, the flusher free on 0-2, a thread at 0.0% left out;
     * "system" is other less them, by the core each is on alone. Mafia II's
     * core 3: 90% busy, dxvk-cs 35% of it. */
    {
        struct nx_spread_native natives[4] =
        {
            { "cmem-helper", ten * 60 / 1000, 8 }, { "flusher", ten * 4 / 1000, 7 },
            { "watch", ten / 5000, 1 }, { "sd-ahead", ten * 12 / 1000, 2 },
        };

        ours_from_threads_line( &ours, "[THREADS] 2 threads use 0.65 cores: 4w@0 30.0% 108w:dxvk-cs@3 35.0%", ten );
        from_cores_line( cores, "[CORES] busy over 10 s: 0 60.0% 1 5.0% 2 90.0% 3 90.0%" );
        assert( nx_spread_native_line( line, sizeof(line), natives, 4, cores, span, &ours, 4, ten, 10 ) > 0 );
        assert( !strcmp( line, "[CORES] runtime threads over 10 s: cmem-helper@3 6.0% flusher@0+1+2 0.4% "
                               "sd-ahead@1 1.2%; system 0 30.0% 1 3.8% 2 90.0% 3 49.0%" ) );
        /* Four-cores off and core 2 not read. */
        cores[2].known = 0;
        nx_spread_native_line( line, sizeof(line), natives, 4, cores, span, &ours, 3, ten, 10 );
        assert( !strcmp( line, "[CORES] runtime threads over 10 s: cmem-helper@3 6.0% flusher@0+1+2 0.4% "
                               "sd-ahead@1 1.2%; system 0 30.0% 1 3.8% 2 ?" ) );
        /* None ran: no line. A thread whose cores are unknown: "?". */
        assert( !nx_spread_native_line( line, sizeof(line), natives + 2, 1, cores, span, &ours, 4, ten, 10 ) &&
                !line[0] );
        natives[0].mask = 0;
        nx_spread_native_line( line, sizeof(line), natives, 1, cores, span, &ours, 2, ten, 10 );
        assert( !strcmp( line, "[CORES] runtime threads over 10 s: cmem-helper@? 6.0%; system 0 30.0% 1 5.0%" ) );
        /* Busier than its core read over the same 10 s (readings apart): 0, not below. */
        natives[3].ticks = ten * 80 / 1000;
        nx_spread_native_line( line, sizeof(line), natives + 3, 1, cores, span, &ours, 2, ten, 10 );
        assert( !strcmp( line, "[CORES] runtime threads over 10 s: sd-ahead@1 8.0%; system 0 30.0% 1 0.0%" ) );
        cores[2].known = 1;
    }

    /* The parser of [THREADS] lines takes the seen cores in its stride. */
    from_threads_line( &w, 1, "[THREADS] 2 threads use 0.90 cores: 4w@-1[0+2] 80.0% 68w:RenderingThread@2 10.0%" );
    assert( w.count == 2 && w.threads[0].core == -1 && w.threads[0].load == 800 && w.threads[1].load == 100 );

    /* A thread's ticks: all on its one core, 3 included; split by its looks,
     * the remainder on the last core seen, none lost; without a look or a
     * known mask, on no core. */
    memset( &ours, 0, sizeof(ours) );
    nx_spread_place( &ours, 10, 7, seen );
    assert( ours.ticks[0] == 3 && ours.ticks[1] == 3 && ours.ticks[2] == 4 && !ours.ticks[3] && !ours.unplaced );
    nx_spread_place( &ours, 100, 8, seen );
    nx_spread_place( &ours, 100, 2, split );
    assert( ours.ticks[3] == 100 && ours.ticks[1] == 103 );
    nx_spread_place( &ours, 1000, 7, split );
    assert( ours.ticks[0] == 3 + 750 && ours.ticks[2] == 4 + 250 );
    nx_spread_place( &ours, 50, 7, none );
    nx_spread_place( &ours, 50, 0, none );
    nx_spread_place( &ours, 0, 7, split );
    assert( ours.unplaced == 100 && ours.ticks[0] == 753 );
    /* Frames a second, in tenths: 30 over 10 s and over 2 s, none without time. */
    assert( nx_spread_fps_tenths( 300, ten ) == 300 && nx_spread_fps_tenths( 60, 2 * NX_SPREAD_TICK_HZ ) == 300 );
    assert( nx_spread_fps_tenths( 5, 0 ) == 0 && nx_spread_fps_tenths( 1, ten ) == 1 );
}

/* Mafia II, an earlier build: minutes of
 * [CORES] 0 94.5% 1 90.8% 2 92.0% 3 18.4% at 17-19 frames a second, and
 * [THREADS] 108w:Render thread 66.8% 144w (FMOD's mixer) 55.6%
 * 4w:MafiaMainThread 53.8% 124w:dxvk-cs 38.2% 96w 11.2% 80w:Worker#1 10.6%
 * 44w 7.7% 100w 7.2% 84w:TMWorker 5.4% 120w:dxvk-queue 3.1%. Laid out on one
 * core each as the balancer had them, the rest of each core's share unlisted.
 * dxvk-cs left core 3 at the start, when the system took 66% of it. */
static void mafia2( struct world *w, unsigned int fmod )
{
    world_init( w, 1 );
    add( w, 4, "MafiaMainThread", 0, 538, 0 );
    add( w, 144, "", 0, fmod, 0 );
    add( w, 124, "dxvk-cs", 1, 382, 1 );
    w->threads[2].spread = 1;
    add( w, 80, "Worker#1", 1, 106, 0 );
    add( w, 44, "", 1, 77, 0 );
    add( w, 84, "TMWorker", 1, 54, 0 );
    add( w, 120, "dxvk-queue", 1, 31, 0 );
    add( w, 108, "Render thread", 2, 668, 0 );
    add( w, 96, "", 2, 112, 0 );
    add( w, 100, "", 2, 72, 0 );
    w->extra[0] = 945 - 538 - fmod;
    w->extra[1] = 908 - 382 - 106 - 77 - 54 - 31;
    w->extra[2] = 920 - 668 - 112 - 72;
    w->extra[3] = 184;
}

static void spill( void )
{
    struct world w;
    struct nx_spread_state state;
    struct nx_spread_move move;
    struct nx_spread_core cores[NX_SPREAD_CORES];
    enum nx_spread_kind kind = NX_SPREAD_NONE;
    char line[300];
    unsigned int r, i;

    /* Cores 0-2 full, core 3 81.6% free: FMOD's mixer spills onto core 3 --
     * not the renderer (it would leave core 3 less than NX_SPREAD_ROOM), not
     * the main thread (heavier, and it fits), not dxvk-cs. Confirmed first. */
    mafia2( &w, 400 );
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_SPILL );
    assert( move.thread == 1 && move.from == 0 && move.to == 3 );
    assert( w.threads[1].helper && w.threads[1].spilled && w.threads[1].core == 3 && w.threads[1].before == 400 );
    mafia2( &w, 400 );
    cores_of( &w, cores );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 1 );
    assert( !strcmp( line, "[BALANCE] spill 144w 0->3 40.0%: cores 0-2 94.5% 90.8% 92.0% busy, core 3 81.6% "
                           "free, priority 63 (#1)" ) );

    /* One is enough: core 0 has room now, and nothing else spills or moves;
     * nor does the mixer come back while core 3 is not full, room on core 2
     * as there may be. */
    mafia2( &w, 400 );
    w.threads[1].core = 3;
    w.threads[1].helper = w.threads[1].spilled = 1;
    w.threads[1].before = 400;
    w.extra[0] = 945 - 538 - 400;
    w.threads[7].load = 100;
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 12; r++) assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    /* Nor with core 3 92% busy, the mixer's 40% of it: it runs all it ran
     * on cores 0-2 (a review: back and spilled again, round after
     * round). */
    w.extra[3] = 520;
    for (r = 0; r < 12; r++) assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );

    /* No idle on core 3, the system at 60% of it: the mixer still runs its
     * 40%, so it stays. */
    w.extra[3] = 600;
    for (r = 0; r < 12; r++) assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    /* Nor when it runs less there with idle left (core 3 94% busy): it
     * wants less now, nothing takes it from it. */
    w.extra[3] = 600;
    w.threads[1].load = 340;
    for (r = 0; r < 12; r++) assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    w.threads[1].load = 400;

    /* The system takes the rest of core 3, no idle left, and the mixer gets
     * 30% there against its 40% before: back to a core of 0-2 with room,
     * never the main thread's; the line says it was spilled. */
    w.extra[3] = 700;
    w.threads[1].load = 300;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OFF_CORE3 && move.thread == 1 && move.to == 2 );
    assert( !w.threads[1].helper && !w.threads[1].spilled && !w.threads[1].before );
    w.threads[1].spilled = 1;
    cores_of( &w, cores );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 2 );
    assert( strstr( line, "[BALANCE] spread 144w 3->2 30.0%: spilled, back at priority 63, core 3 " ) );

    /* Not while one of cores 0-2 has room (core 1 at 70%), not without core 3
     * (four-cores=0), not onto a core 3 that would keep less than its room. */
    mafia2( &w, 400 );
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    no_moves_for( &w, &state, 6 );
    mafia2( &w, 400 );
    w.four = 0;
    w.extra[3] = 0;
    no_moves_for( &w, &state, 6 );
    mafia2( &w, 400 );
    w.extra[3] = 450;  /* 55% free: 40% + 20% does not fit, the rest are under 20% */
    no_moves_for( &w, &state, 6 );

    /* The main thread is never spilled, nor a graphics worker: with the mixer
     * light, the main thread (53.8%) and dxvk-cs (38.2%) would be the
     * heaviest that fit. */
    mafia2( &w, 60 );
    no_moves_for( &w, &state, 6 );

    /* Spilled, brought back (marked spread as a graphics
     * worker is), then its core 2 fills up with no room on cores 0-2. Rule 1
     * sent it back to core 3 unmarked, and nothing brought it back after:
     * 5, 1, 2, then NONE with core 1 10% busy and core 3 100%. Now rule 1
     * leaves it -- a thread of the program, not a graphics worker -- and with
     * room on core 3 it is spilled again, marked. */
    mafia2( &w, 400 );
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_SPILL && move.thread == 1 );
    w.extra[3] = 700;
    w.threads[1].load = 300;
    w.threads[7].load = 100;
    for (r = 0; r < 12 && (kind = round_of( &w, &state, &move )) == NX_SPREAD_NONE; r++);
    assert( kind == NX_SPREAD_OFF_CORE3 && move.thread == 1 && w.threads[1].core == 2 && w.threads[1].spread );
    w.extra[3] = 184;
    w.extra[0] = 945 - 538;
    w.threads[7].load = 668;
    for (r = 0; r < 12 && (kind = round_of( &w, &state, &move )) == NX_SPREAD_NONE; r++);
    assert( kind == NX_SPREAD_SPILL && move.thread == 1 && w.threads[1].spilled && w.threads[1].helper );

    /* One left on core 3 unmarked all the same (a build before the fix, or a
     * flag lost) is a thread of the program there: back once core 3 fills. */
    mafia2( &w, 400 );
    w.threads[1].core = 3;
    w.threads[1].helper = 1;
    w.extra[0] = 945 - 538;
    w.extra[3] = 1000;
    for (i = 2; i < 7; i++) w.threads[i].load = 0;  /* core 1 10% busy */
    w.extra[1] = 100;
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 4 && (kind = round_of( &w, &state, &move )) == NX_SPREAD_NONE; r++);
    assert( kind == NX_SPREAD_OFF_CORE3 && move.thread == 1 && move.to == 1 );

    /* Core 3 full and no room on cores 0-2: a spilled thread starves at 63
     * under the system (a mixer would crackle), so it goes back to the least
     * busy of cores 0-2, never the main thread's; a graphics worker waits
     * for room as before. The main thread's core 0 is the least busy here
     * (90.0% against 90.8% and 92.0%): core 1 it is. */
    mafia2( &w, 400 );
    w.threads[1].core = 3;
    w.threads[1].helper = w.threads[1].spilled = 1;
    w.threads[1].before = 400;
    w.threads[1].load = 300;
    w.extra[0] = 900 - 538;
    w.extra[3] = 1000 - 300;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OFF_CORE3 && move.thread == 1 && move.to == 1 );
    mafia2( &w, 400 );
    w.threads[1].core = 0;
    w.threads[2].core = 3;
    w.threads[2].helper = 1;
    w.threads[2].spread = 0;
    w.extra[1] = 908 - 106 - 77 - 54 - 31;
    w.extra[3] = 950 - 382;
    no_moves_for( &w, &state, 6 );

    /* The system at 45% of core 3, the mixer wanting 50%
     * and running all of it there (core 3 95% busy). It spills once and
     * stays: before, 90% busy sent it back, core 3 emptied, and 2b spilled
     * it again -- 12 moves in 80 rounds. */
    mafia2( &w, 300 );
    w.extra[3] = 450;
    memset( &state, 0, sizeof(state) );
    for (r = i = 0; r < 80; r++)
    {
        w.threads[1].load = w.threads[1].core == 3 ? 500 : 300;
        i += round_of( &w, &state, &move ) != NX_SPREAD_NONE;
    }
    assert( i == 1 && w.threads[1].core == 3 );

    /* Nor is a graphics worker sent back to a core 3 the system has filled:
     * dxvk-cs off core 3, its core 1 at 98%, no room on cores 0-2, core 3 95%. */
    mafia2( &w, 400 );
    w.extra[1] = 980 - 382 - 106 - 77 - 54 - 31;
    w.extra[3] = 950;
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 6 );
    w.extra[3] = 184;
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_BACK_CORE3 && move.thread == 2 );
}

/* The game's sound thread first: FMOD's mixer
 * marked ~audio. */
static void audio_spill( void )
{
    struct world w;
    struct nx_spread_state state;
    struct nx_spread_move move;
    struct nx_spread_core cores[NX_SPREAD_CORES];
    struct nx_spread_audio a;
    char line[300];
    unsigned int r;

    /* Cores 0-2 94.5%, 65.0%, 92.0%: not all full, but 83.8% on average:
     * the mixer goes to core 3 -- the old rule would wait. */
    mafia2( &w, 400 );
    w.threads[1].audio = 1;
    w.extra[1] = 0;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_SPILL && move.thread == 1 && move.to == 3 );
    mafia2( &w, 400 );
    w.threads[1].audio = 1;
    w.extra[1] = 0;
    cores_of( &w, cores );
    nx_spread_describe( line, sizeof(line), &move, &w.threads[1], w.names[1], cores, 1 );
    assert( !strcmp( line, "[BALANCE] spill 144w 0->3 40.0%: the game's sound thread, audio-core3=0 keeps it; "
                           "cores 0-2 94.5% 65.0% 92.0% busy, core 3 81.6% free, priority 63 (#1)" ) );
    /* A core not read: nothing. */
    memset( &state, 0, sizeof(state) );
    for (r = 0; r < 4; r++)
    {
        cores_of( &w, cores );
        cores[1].known = 0;
        assert( round_with( &w, &state, &move, cores ) == NX_SPREAD_NONE );
    }
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    /* Under 80% on average, 78.0% (the renderer at 44.3%, core 2 69.5%): it
     * stays. */
    w.threads[7].load = 443;
    no_moves_for( &w, &state, 6 );
    /* Lighter than NX_SPREAD_AUDIO_MIN, the main thread, a thread the gap
     * guard keeps, or too heavy for core 3's room: it stays. */
    mafia2( &w, 90 );
    w.threads[1].audio = 1;
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    no_moves_for( &w, &state, 6 );
    mafia2( &w, 400 );
    w.threads[1].audio = 1;
    w.threads[1].main = 1;
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    no_moves_for( &w, &state, 6 );
    mafia2( &w, 400 );
    w.threads[1].audio = w.threads[1].stay = 1;
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    no_moves_for( &w, &state, 6 );
    mafia2( &w, 400 );
    w.threads[1].audio = 1;
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    w.extra[3] = 450;  /* 55% free: 40% + 20% does not fit */
    no_moves_for( &w, &state, 6 );
    /* Kept by the guard with every core full: no other rule spills it. */
    mafia2( &w, 400 );
    w.threads[1].audio = w.threads[1].stay = 1;
    no_moves_for( &w, &state, 6 );
    /* Every core full: the sound thread before a heavier one. Worker#1 at
     * 35% would spill by the old rule; the mixer at 15% goes. Not marked,
     * Worker#1 it is. */
    mafia2( &w, 150 );
    w.threads[1].audio = 1;
    w.threads[3].load = 350;
    w.extra[1] = 0;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_SPILL && move.thread == 1 );
    mafia2( &w, 150 );
    w.threads[3].load = 350;
    w.extra[1] = 0;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_SPILL && move.thread == 3 );
    /* Of two sound threads the heavier. */
    mafia2( &w, 300 );
    w.threads[1].audio = w.threads[8].audio = 1;
    w.extra[1] = 700 - 382 - 106 - 77 - 54 - 31;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_SPILL && move.thread == 1 );

    /* The gap guard: 2 gaps over the 5 rounds before; on core 3 a window
     * with 3 is no worse than 2 + NX_SPREAD_AUDIO_GAPS, 4 brings it back. */
    memset( &a, 0, sizeof(a) );
    assert( nx_spread_audio_allowed( &a ) );
    {
        static const unsigned int before[] = { 10, 10, 11, 11, 12 }, first[] = { 12, 13, 14, 14, 15 },
                                  second[] = { 16, 17, 18 };

        /* The first count read is no gap: 10 so far is from before. */
        for (r = 0; r < 5; r++) assert( nx_spread_audio_round( &a, before[r], 0 ) == NX_SPREAD_AUDIO_NONE );
        for (r = 0; r < 5; r++) assert( nx_spread_audio_round( &a, first[r], 1 ) == NX_SPREAD_AUDIO_NONE );
        assert( a.before == 2 && nx_spread_audio_allowed( &a ) );
        for (r = 0; r < 2; r++) assert( nx_spread_audio_round( &a, second[r], 1 ) == NX_SPREAD_AUDIO_NONE );
        assert( nx_spread_audio_round( &a, second[2], 1 ) == NX_SPREAD_AUDIO_NONE );
        assert( nx_spread_audio_round( &a, 19, 1 ) == NX_SPREAD_AUDIO_BACK );
        assert( a.told == 4 && a.before == 2 && !nx_spread_audio_allowed( &a ) );
    }
    /* A minute without; then the count read back to 0 (a new stream) is no gap. */
    for (r = 0; r < NX_SPREAD_AUDIO_HOLD - 1; r++)
    {
        assert( nx_spread_audio_round( &a, 19, 0 ) == NX_SPREAD_AUDIO_NONE );
        assert( !nx_spread_audio_allowed( &a ) );
    }
    assert( nx_spread_audio_round( &a, 0, 0 ) == NX_SPREAD_AUDIO_NONE && nx_spread_audio_allowed( &a ) );
    /* None before (the count read back to 0 among them): 2 gaps on core 3
     * bring it back; the second time, none this run. */
    assert( nx_spread_audio_round( &a, 1, 1 ) == NX_SPREAD_AUDIO_NONE );
    assert( nx_spread_audio_round( &a, 2, 1 ) == NX_SPREAD_AUDIO_OFF && a.off );
    for (r = 0; r < 100; r++) nx_spread_audio_round( &a, 2, 0 );
    assert( !nx_spread_audio_allowed( &a ) );
}

int main(void)
{
    struct world w;
    struct nx_spread_state state;
    struct nx_spread_move move;
    struct nx_spread_core cores[NX_SPREAD_CORES];
    unsigned int moves[NX_SPREAD_KINDS] = { 0, 2, 1, 0, 3, 1 }, r;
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
                           "busy, core 1 99.0% free (#1)" ) );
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
    assert( strstr( line, "waited on at priority 63, core 3 not read, core 1 99.0% free (#1)" ) );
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

    /* A core that fills and empties every 12 s: the worker moves, but never
     * twice within NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1 rounds; it goes
     * again each time the core's peak has faded, a few rounds into its quiet. */
    tdu( &w, 1 );
    memset( &state, 0, sizeof(state) );
    {
        unsigned int last = 0, made = 0;

        for (r = 1; r <= 200; r++)
        {
            w.extra[1] = w.extra[2] = (r / 6) % 2 ? 900 : 10;
            if (round_of( &w, &state, &move ) == NX_SPREAD_NONE) continue;
            assert( !made || r - last >= NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1 );
            last = r;
            made++;
        }
        assert( made >= 20 && made <= 200 / (NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1) + 1 );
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
                           "0 over, 3 apart, 1 spilled" ) );
    nx_spread_cores_line( line, sizeof(line), cores, 3, 10, 0, moves );
    assert( !strcmp( line, "[CORES] busy over 10 s: 0 96.4% 1 5.2% 2 6.1%; thread spread off" ) );

    /* Room is what a core's busiest lately leaves. TDU's main thread on core
     * 0, a worker of the game at 85% on core 1 that stops for a round, core 2
     * 30% busy: wined3d_cs goes to core 2, not to the core idle a moment. */
    tdu( &w, 1 );
    add( &w, 44, "Job.Worker 0", 1, 850, 0 );
    w.extra[2] = 300 - 44 - 7;
    w.threads[1].load = 200;  /* not waited on yet */
    memset( &state, 0, sizeof(state) );
    no_moves_for( &w, &state, 3 );
    w.threads[1].load = 437;
    w.threads[5].load = 0;
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_OFF_CORE3 && move.to == 2 );

    /* A worker apart: not to the main thread's core, roomy as it may be.
     * CloverPit with its main thread at 30% on core 2: the Unity worker goes
     * to core 1 (50% busy). */
    cloverpit( &w, 1 );
    w.threads[0].load = 300;
    w.extra[1] = 500 - 35 - 17;
    memset( &state, 0, sizeof(state) );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_NONE );
    assert( round_of( &w, &state, &move ) == NX_SPREAD_APART && move.to == 1 );

    old_logs();
    diagnostics();
    spill();
    audio_spill();

    puts( "thread spread: the game's sound thread to core 3 first and back on more gaps; "
          "TDU's and The Forest's graphics workers off core 3, back when cores 0-2 fill, "
          "CloverPit's workers apart, the main thread never moved, no move before it is confirmed or while held; "
          "nothing to move in DmC's black screen, no worker sent to the main thread's core; "
          "[CORES] other, unplaced and fps from DmC's lines and made-up ones; Mafia II's FMOD mixer spills onto "
          "core 3 while cores 0-2 are full and comes back when the system fills it" );
    return 0;
}
