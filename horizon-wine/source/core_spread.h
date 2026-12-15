/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Thread spreading (thread_profile.c, wine_nx_thread_balance): the rules,
 * apart from the kernel calls, so the host tests can run them
 * (tests/core_spread.c, tests/check_core_spread.py).
 *
 * The balancer only lowers the busiest of cores 0-2, and the graphics workers
 * it put on core 3 it never sees again. In early logs that left two
 * things standing. A graphics worker on core 3, at priority 63 below every
 * thread of the system there, was ready but not running for a good part of its
 * time -- The Forest's dxvk-cs ran 50% of a core and was found ready 77% of the
 * time, Test Drive Unlimited's wined3d_cs 44 against 60 -- while cores 1 and 2
 * stood idle, and the game's main thread waited for it every frame. And
 * CloverPit's three Unity workers shared core 0 while core 1 was empty: the
 * busiest core was the main thread's, alone on core 2, which no move lowers,
 * so the balancer never moved anything.
 *
 * These rules read how idle each core was over the round -- the kernel's idle
 * tick count, which also sees the system's and the GPU driver's threads that
 * the thread list does not -- and make one move a round at most, once the same
 * move has been wanted for NX_SPREAD_CONFIRM rounds; a moved thread then stays
 * NX_SPREAD_HOLD rounds. The idea -- measure each core's idle time, let a
 * graphics worker leave core 3 while there is room on cores 0-2 and send it
 * back when that room runs out -- follows Carafe's decision 0042; the rules and
 * their numbers are our own.
 *
 * In earlier logs every
 * graphics worker taken off core 3 went to the game's main thread's core
 * (DmC's wined3d_cs, Fears to Fathom's and Gloomwood's dxvk-cs): the main
 * thread was waiting for that very worker, or for a load, so its core looked
 * the idlest for a round or two -- core 1 88% idle in DmC against 56% busy over
 * the 10 s before. On cores 0-2 Horizon shares a core between threads at
 * priority 59 only by turns of 10 ms (kern_k_dpc_manager.cpp), and a worker
 * there at 59 beside the thread that feeds it cost DmC 16 frames a second down
 * to 4 until the balancer took it away. So a core's room is what is left by
 * the busiest it has been lately (NX_SPREAD_PEAK_KEEP), and no thread is
 * moved onto the game's main thread's core, however idle: the main thread
 * stays without neighbours at its priority, as in Carafe's decision 0036.
 *
 * And core 3 is not only the graphics workers'. In an early log of Mafia II
 * (a trace) cores 0-2 stood 88-94% busy for minutes at
 * 17-19 frames a second while core 3 was 19-21% busy, all of it the system's:
 * dxvk-cs had left it while the system took 66% of it at the start, and
 * nothing else could go there -- the game's audio mixer (FMOD, 42-66% of a
 * core) shared a full core with the renderer. So a busy thread that is not a
 * graphics worker and not the main thread (NX_SPREAD_SPILL_MIN and more)
 * spills onto core 3, at priority 63,
 * while every one of cores 0-2 is at least NX_SPREAD_SATURATED busy and core 3
 * keeps NX_SPREAD_ROOM after taking it; and it comes back to cores 0-2 once
 * it starves there: core 3 without idle (NX_SPREAD_STARVED) and the thread
 * running less than it did when it spilled.
 */
#ifndef WINE_NX_CORE_SPREAD_H
#define WINE_NX_CORE_SPREAD_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define NX_SPREAD_CORES      4    /* cores 0-2 the program's, 3 the system's and graphics workers' */
#define NX_SPREAD_CORE3      3
#define NX_SPREAD_WAITED     300  /* a graphics worker this busy (thousandths) is waited on every frame */
#define NX_SPREAD_CORE3_FULL 900  /* core 3 this busy: the system takes what the worker would run */
#define NX_SPREAD_LIGHT      100  /* ... and a worker from this load leaves then */
#define NX_SPREAD_STARVED    980  /* core 3 this busy: no idle left, a spilled thread may be starving */
#define NX_SPREAD_ROOM       200  /* idle a core keeps after taking a thread */
#define NX_SPREAD_FULL       950  /* a core this busy has no room left */
#define NX_SPREAD_BUSY       50   /* a thread from 5% of a core counts as busy when neighbours are counted */
#define NX_SPREAD_CROWD      250  /* busy neighbours together this much before one is moved apart */
#define NX_SPREAD_CONFIRM    2    /* rounds the same move is wanted before it is made */
#define NX_SPREAD_HOLD       5    /* rounds a moved thread then stays where it is */
#define NX_SPREAD_PEAK_KEEP  4    /* a core's peak keeps 3/4 of itself a round: half of it is left after ~5 s */
#define NX_SPREAD_SATURATED  850  /* each of cores 0-2 this busy: a busy thread may spill onto core 3 */
#define NX_SPREAD_SPILL_MIN  200  /* ... a thread from this load: less frees too little to be worth core 3 */
/* The game's sound thread first: Mafia II's FMOD
 * mixer, 17-73% of a core, shared full cores 0-2 with the renderer while
 * core 3 kept 30-60% idle. It goes to core 3 already while cores 0-2 are
 * NX_SPREAD_AUDIO_BUSY busy on average, from NX_SPREAD_AUDIO_MIN, before any
 * other spill, and comes back as any spilled thread does when it starves --
 * or when playback gaps (wine_nx_audio_underruns) grow by
 * NX_SPREAD_AUDIO_GAPS over NX_SPREAD_AUDIO_SPAN rounds against the same
 * rounds before it went (nx_spread_audio_round): none goes again for
 * NX_SPREAD_AUDIO_HOLD rounds, and after NX_SPREAD_AUDIO_STRIKES such
 * returns none this run. */
#define NX_SPREAD_AUDIO_BUSY    800
#define NX_SPREAD_AUDIO_MIN     100
#define NX_SPREAD_AUDIO_SPAN    5   /* rounds of gaps compared: 10 s */
#define NX_SPREAD_AUDIO_GAPS    2   /* gaps more than before over as long: back */
#define NX_SPREAD_AUDIO_HOLD    30  /* rounds none goes to core 3 after: 60 s */
#define NX_SPREAD_AUDIO_STRIKES 2   /* returns before none goes this run */

struct nx_spread_core
{
    unsigned int busy;  /* thousandths of the round the core was not idle */
    unsigned int peak;  /* the busiest it has been lately (nx_spread_remember) */
    int known;          /* read from the kernel; a core not read takes no thread */
};

struct nx_spread_thread
{
    unsigned int id;    /* the same from round to round: the thread's id */
    unsigned int load;  /* thousandths of a core, its server connection thread's included */
    int core;           /* the one core it may run on, or -1 */
    int graphics;       /* a graphics worker (nx_thread_graphics_worker) */
    int helper;         /* on core 3 at priority 63 */
    int spread;         /* taken off core 3 by these rules */
    int spilled;        /* put on core 3 by NX_SPREAD_SPILL, not a graphics worker */
    unsigned int before; /* a spilled thread's load when it spilled, or 0 */
    int fixed;          /* its cores chosen by the program, or a shader worker's */
    int main;           /* the game's main thread, the first Wine thread */
    unsigned int hold;  /* rounds before it may move again */
    int audio;          /* the game's sound thread (thread_profile.h, NX_AUDIO_*): spilled first */
    int stay;           /* a sound thread the gap guard brought back: never spilled for now */
};

enum nx_spread_kind
{
    NX_SPREAD_NONE,
    NX_SPREAD_OFF_CORE3,   /* a graphics worker waited on: to the idlest of cores 0-2 */
    NX_SPREAD_BACK_CORE3,  /* its core filled up and no other has room: back to core 3 */
    NX_SPREAD_OVER,        /* its core filled up: over to another of cores 0-2 with room */
    NX_SPREAD_APART,       /* busy threads sharing a core while another has room: one moves */
    NX_SPREAD_SPILL,       /* cores 0-2 all full, room on core 3: a busy thread goes there */
};
#define NX_SPREAD_KINDS (NX_SPREAD_SPILL + 1)

struct nx_spread_move
{
    enum nx_spread_kind kind;
    unsigned int thread;  /* an index into the threads */
    int from, to;
    unsigned int crowd;   /* NX_SPREAD_APART: busy threads on the core it leaves */
};

/* What was wanted in the rounds before: the same move counts towards making
 * it. And each core's peak busy share, kept from round to round. */
struct nx_spread_state
{
    enum nx_spread_kind kind;
    unsigned int id, confirm;
    int to;
    unsigned int peak[NX_SPREAD_CORES];
    /* Shared cores (core_place.h): the cores of 0-2 the program's threads
     * share, 0 while they are pinned. Then the kernel lays them out over
     * those cores itself: no thread is moved over or apart, a thread's core
     * is where it was seen most, and the cores no thread is moved to are the
     * own cores, the shared ones' complement. */
    unsigned int shared;
};

/* Every round, whether or not a move is looked for: each core's peak is this
 * round's busy share, or what is left of the last peak, whichever is more; a
 * core not read keeps losing its peak. Into the cores' `peak`. */
static inline void nx_spread_remember( struct nx_spread_state *state, struct nx_spread_core *cores )
{
    unsigned int c, kept;

    for (c = 0; c < NX_SPREAD_CORES; c++)
    {
        kept = state->peak[c] - state->peak[c] / NX_SPREAD_PEAK_KEEP;
        state->peak[c] = cores[c].known && cores[c].busy > kept ? cores[c].busy : kept;
        cores[c].peak = state->peak[c];
    }
}

/* What a core has to give: what its busiest lately leaves. */
static inline unsigned int nx_spread_room( const struct nx_spread_core *core )
{
    unsigned int busy = core->peak > core->busy ? core->peak : core->busy;

    return busy < 1000 ? 1000 - busy : 0;
}

/* The cores of cores 0-2 that no thread is moved to: the game's main
 * thread's. */
static inline unsigned int nx_spread_led( const struct nx_spread_thread *threads, unsigned int count )
{
    unsigned int i, led = 0;

    for (i = 0; i < count; i++)
        if (threads[i].main && threads[i].core >= 0 && threads[i].core < NX_SPREAD_CORE3)
            led |= 1u << threads[i].core;
    return led;
}

/* The roomiest of cores 0-2 read from the kernel, but `except` and the cores
 * in `led`, that keeps at least NX_SPREAD_ROOM after taking `load`; -1 if
 * none does. */
static inline int nx_spread_roomiest( const struct nx_spread_core *cores, int except, unsigned int led,
                                      unsigned int load )
{
    int c, best = -1;

    for (c = 0; c < NX_SPREAD_CORE3; c++)
    {
        if (c == except || (led & (1u << c)) || !cores[c].known ||
            nx_spread_room( &cores[c] ) < load + NX_SPREAD_ROOM) continue;
        if (best < 0 || nx_spread_room( &cores[c] ) > nx_spread_room( &cores[best] )) best = c;
    }
    return best;
}

/* The least busy of cores 0-2 read from the kernel, room or none, but the
 * cores in `led`; -1 if none is read. */
static inline int nx_spread_least( const struct nx_spread_core *cores, unsigned int led )
{
    int c, best = -1;

    for (c = 0; c < NX_SPREAD_CORE3; c++)
    {
        if ((led & (1u << c)) || !cores[c].known) continue;
        if (best < 0 || cores[c].busy < cores[best].busy) best = c;
    }
    return best;
}

static inline int nx_spread_movable( const struct nx_spread_thread *thread )
{
    return !thread->fixed && !thread->hold;
}

/* The move this round's numbers call for, before any confirming. four: the
 * graphics workers may use core 3 (four-cores); shared: see nx_spread_state.
 * Returns its kind. */
static inline enum nx_spread_kind nx_spread_want_shared( const struct nx_spread_core *cores, int four,
                                                         unsigned int shared,
                                                         const struct nx_spread_thread *threads, unsigned int count,
                                                         struct nx_spread_move *move )
{
    unsigned int crowd[NX_SPREAD_CORE3] = {0}, sum[NX_SPREAD_CORE3] = {0}, i, best_crowd = 0;
    unsigned int led = shared ? 7u & ~shared : nx_spread_led( threads, count );
    int top[NX_SPREAD_CORE3] = { -1, -1, -1 }, main = -1, c, from = -1, pick = -1, to;

    move->kind = NX_SPREAD_NONE;

    /* 1. A graphics worker taken off core 3 whose core has filled up with
     * others' work goes where there is room, or back to core 3: the program's
     * own threads come first on cores 0-2. Alone on a full core it stays;
     * core 3 would give it less, and a full core 3 next to nothing.
     *
     * A graphics worker only: a thread spilled onto core 3 and brought back
     * is one of the program's own. A review found the chain: the
     * mixer spilled, came back by rule 2 marked `spread`, and this rule sent
     * it to core 3 as it would a graphics worker -- not marked `spilled`, so
     * no rule looked at it again, and it stayed at priority 63 under the
     * system with core 1 10% busy and core 3 100%. */
    for (i = 0; i < count; i++)
    {
        const struct nx_spread_thread *t = &threads[i];
        const struct nx_spread_core *core;
        unsigned int others;

        if (!t->graphics || !t->spread || t->helper || !nx_spread_movable( t ) || t->core < 0 ||
            t->core >= NX_SPREAD_CORE3) continue;
        core = &cores[t->core];
        others = core->busy > t->load ? core->busy - t->load : 0;
        if (!core->known || core->busy < NX_SPREAD_FULL || others < NX_SPREAD_ROOM) continue;
        move->thread = i;
        move->from = t->core;
        if ((to = nx_spread_roomiest( cores, t->core, led, t->load )) >= 0)
        {
            if (shared) continue;  /* the kernel takes it there */
            move->kind = NX_SPREAD_OVER;
            move->to = to;
            return move->kind;
        }
        if (four && !(cores[NX_SPREAD_CORE3].known && cores[NX_SPREAD_CORE3].busy >= NX_SPREAD_CORE3_FULL))
        {
            move->kind = NX_SPREAD_BACK_CORE3;
            move->to = NX_SPREAD_CORE3;
            return move->kind;
        }
    }

    /* 2. A graphics worker on core 3 that the game waits on, or one the system
     * leaves too little of core 3, to the roomiest of cores 0-2 but the main
     * thread's: the heaviest such worker first. A thread spilled onto core 3
     * -- any of the program's threads there that is not a graphics worker --
     * goes back the same way, but only when it starves there: core 3 left no
     * idle (NX_SPREAD_STARVED) and it runs less than it did on cores 0-2 when
     * it spilled. Then to the least busy of cores 0-2 if none has room. At
     * priority 63 under the system it gets what a full core 3 leaves, under
     * a tenth of a core, and FMOD's mixer in Mafia II needed 42-66% of
     * one: starved, the sound would crackle. On cores 0-2 at 59 it shares a
     * core by turns of 10 ms, as it did before it spilled.
     *
     * Not merely once core 3 is 90% busy: the spilled thread makes much of
     * that itself. A review had the system at 45% of core 3 and the
     * mixer at 50%: core 3 95% busy, the mixer back, core 3 empty, spilled
     * again 7 rounds on -- 12 moves in 80 rounds for a thread that ran all
     * it wanted there. */
    for (i = 0; four && i < count; i++)
    {
        const struct nx_spread_thread *t = &threads[i];
        int waited, full = cores[NX_SPREAD_CORE3].known && cores[NX_SPREAD_CORE3].busy >= NX_SPREAD_CORE3_FULL;
        int starved = cores[NX_SPREAD_CORE3].known && cores[NX_SPREAD_CORE3].busy >= NX_SPREAD_STARVED;

        if (!t->helper || t->core != NX_SPREAD_CORE3 || !nx_spread_movable( t )) continue;
        /* One with no load from before (left there unmarked) comes back once
         * core 3 has no idle. */
        waited = t->graphics ? t->load >= NX_SPREAD_WAITED || (full && t->load >= NX_SPREAD_LIGHT)
                             : starved && (!t->before || t->load < t->before);
        if (!waited) continue;
        if ((to = nx_spread_roomiest( cores, -1, led, t->load )) < 0 &&
            (t->graphics || (to = nx_spread_least( cores, led )) < 0)) continue;
        if (move->kind != NX_SPREAD_NONE && threads[move->thread].load >= t->load) continue;
        move->kind = NX_SPREAD_OFF_CORE3;
        move->thread = i;
        move->from = NX_SPREAD_CORE3;
        move->to = to;
    }
    if (move->kind != NX_SPREAD_NONE) return move->kind;

    /* 2b. Every one of cores 0-2 full and room on core 3: the heaviest busy
     * thread that fits there spills onto it -- not the main thread, not a
     * graphics worker (rules 1 and 2 are theirs: it would be wanted straight
     * back off core 3), not one the program pinned. The game's sound thread
     * first, already while cores 0-2 are NX_SPREAD_AUDIO_BUSY on average. */
    if (four && cores[NX_SPREAD_CORE3].known)
    {
        unsigned int all = 0;

        for (c = 0; c < NX_SPREAD_CORE3 && cores[c].known; c++) all += cores[c].busy;
        for (i = 0; c == NX_SPREAD_CORE3 && all >= NX_SPREAD_AUDIO_BUSY * NX_SPREAD_CORE3 && i < count; i++)
        {
            const struct nx_spread_thread *t = &threads[i];

            if (!t->audio || t->stay || t->main || t->graphics || t->helper || !nx_spread_movable( t ) ||
                t->core < 0 || t->core >= NX_SPREAD_CORE3 || t->load < NX_SPREAD_AUDIO_MIN ||
                nx_spread_room( &cores[NX_SPREAD_CORE3] ) < t->load + NX_SPREAD_ROOM) continue;
            if (pick < 0 || t->load > threads[pick].load) pick = (int)i;
        }
        if (pick < 0)
            for (c = 0; c < NX_SPREAD_CORE3; c++)
                if (!cores[c].known || cores[c].busy < NX_SPREAD_SATURATED) break;
        for (i = 0; pick < 0 && c == NX_SPREAD_CORE3 && i < count; i++)
        {
            const struct nx_spread_thread *t = &threads[i];

            if (t->main || t->graphics || t->helper || t->stay || !nx_spread_movable( t ) || t->core < 0 ||
                t->core >= NX_SPREAD_CORE3 || t->load < NX_SPREAD_SPILL_MIN ||
                nx_spread_room( &cores[NX_SPREAD_CORE3] ) < t->load + NX_SPREAD_ROOM) continue;
            if (pick < 0 || t->load > threads[pick].load) pick = (int)i;
        }
        if (pick >= 0)
        {
            move->kind = NX_SPREAD_SPILL;
            move->thread = (unsigned int)pick;
            move->from = threads[pick].core;
            move->to = NX_SPREAD_CORE3;
            return move->kind;
        }
    }

    /* 3. Busy threads sharing one of cores 0-2 while another has room (the
     * kernel's own work while cores are shared): the
     * heaviest of them but the one that leads its core moves, never the
     * busiest thread but the graphics workers (the game's main thread, or
     * whichever thread draws). Only to a core with at least two busy threads fewer, so that
     * the move cannot simply be made back, and not to the main thread's core. */
    if (shared) return NX_SPREAD_NONE;
    for (i = 0; i < count; i++)
    {
        const struct nx_spread_thread *t = &threads[i];

        if (!t->graphics && (main < 0 || t->load > threads[main].load)) main = (int)i;
        if (t->core < 0 || t->core >= NX_SPREAD_CORE3 || t->load < NX_SPREAD_BUSY) continue;
        crowd[t->core]++;
        sum[t->core] += t->load;
        if (top[t->core] < 0 || t->load > threads[top[t->core]].load) top[t->core] = (int)i;
    }
    for (c = 0; c < NX_SPREAD_CORE3; c++)
        if (crowd[c] >= 2 && sum[c] >= NX_SPREAD_CROWD &&
            (from < 0 || crowd[c] > best_crowd || (crowd[c] == best_crowd && sum[c] > sum[from])))
        {
            from = c;
            best_crowd = crowd[c];
        }
    if (from < 0) return NX_SPREAD_NONE;
    for (i = 0; i < count; i++)
    {
        const struct nx_spread_thread *t = &threads[i];

        if (t->core != from || (int)i == main || (int)i == top[from] || t->helper || !nx_spread_movable( t ) ||
            t->load < NX_SPREAD_BUSY) continue;
        if (pick < 0 || t->load > threads[pick].load) pick = (int)i;
    }
    if (pick < 0) return NX_SPREAD_NONE;
    to = -1;
    for (c = 0; c < NX_SPREAD_CORE3; c++)
    {
        if (c == from || (led & (1u << c)) || !cores[c].known || crowd[c] + 2 > crowd[from] ||
            nx_spread_room( &cores[c] ) < threads[pick].load + NX_SPREAD_ROOM) continue;
        if (to < 0 || nx_spread_room( &cores[c] ) > nx_spread_room( &cores[to] )) to = c;
    }
    if (to < 0) return NX_SPREAD_NONE;
    move->kind = NX_SPREAD_APART;
    move->thread = (unsigned int)pick;
    move->from = from;
    move->to = to;
    move->crowd = crowd[from];
    return move->kind;
}

static inline enum nx_spread_kind nx_spread_want( const struct nx_spread_core *cores, int four,
                                                  const struct nx_spread_thread *threads, unsigned int count,
                                                  struct nx_spread_move *move )
{
    return nx_spread_want_shared( cores, four, 0, threads, count, move );
}

/* One round: the move to make now, once it has been wanted NX_SPREAD_CONFIRM
 * rounds running, or NX_SPREAD_NONE. The caller holds the moved thread for
 * NX_SPREAD_HOLD rounds. */
static inline enum nx_spread_kind nx_spread_step( struct nx_spread_state *state, const struct nx_spread_core *cores,
                                                  int four, const struct nx_spread_thread *threads,
                                                  unsigned int count, struct nx_spread_move *move )
{
    enum nx_spread_kind kind = nx_spread_want_shared( cores, four, state->shared, threads, count, move );

    if (kind == NX_SPREAD_NONE)
    {
        state->kind = NX_SPREAD_NONE;
        state->confirm = 0;
        return NX_SPREAD_NONE;
    }
    if (state->kind == kind && state->id == threads[move->thread].id && state->to == move->to) state->confirm++;
    else
    {
        state->kind = kind;
        state->id = threads[move->thread].id;
        state->to = move->to;
        state->confirm = 1;
    }
    if (state->confirm < NX_SPREAD_CONFIRM) return NX_SPREAD_NONE;
    state->kind = NX_SPREAD_NONE;
    state->confirm = 0;
    return kind;
}

/* A core's busy share over a round from its idle tick counts; 0 when the
 * readings make no sense. */
static inline unsigned int nx_spread_busy( unsigned long long idle, unsigned long long last_idle,
                                           unsigned long long interval )
{
    unsigned long long spent;

    if (!interval || idle < last_idle) return 0;
    spent = (idle - last_idle) * 1000 / interval;
    return spent >= 1000 ? 0 : (unsigned int)(1000 - spent);
}

/* The [BALANCE] line for a move made: the thread, its cores, its load and why;
 * "free" is the room the move went by (nx_spread_room). */
static inline int nx_spread_describe( char *line, size_t size, const struct nx_spread_move *move,
                                      const struct nx_spread_thread *thread, const char *name,
                                      const struct nx_spread_core *cores, unsigned int number )
{
    const struct nx_spread_core *from = &cores[move->from], *to = &cores[move->to];
    const char *sep = name && name[0] ? ":" : "";
    char core3[24];

    if (!name) name = "";
    switch (move->kind)
    {
    case NX_SPREAD_OFF_CORE3:
        if (from->known) snprintf( core3, sizeof(core3), "%u.%u%% busy", from->busy / 10, from->busy % 10 );
        else snprintf( core3, sizeof(core3), "not read" );
        return snprintf( line, size, "[BALANCE] spread %uw%s%s 3->%d %u.%u%%: %s at priority 63, core 3 "
                         "%s, core %d %u.%u%% free (#%u)", thread->id, sep, name, move->to, thread->load / 10,
                         thread->load % 10, thread->spilled ? "spilled, back" : "waited on", core3, move->to,
                         nx_spread_room( to ) / 10, nx_spread_room( to ) % 10, number );
    case NX_SPREAD_BACK_CORE3:
        return snprintf( line, size, "[BALANCE] spread %uw%s%s %d->3 %u.%u%%: core %d %u.%u%% busy, no room on "
                         "cores 0-2 (#%u)", thread->id, sep, name, move->from, thread->load / 10, thread->load % 10,
                         move->from, from->busy / 10, from->busy % 10, number );
    case NX_SPREAD_OVER:
        return snprintf( line, size, "[BALANCE] spread %uw%s%s %d->%d %u.%u%%: core %d %u.%u%% busy, core %d "
                         "%u.%u%% free (#%u)", thread->id, sep, name, move->from, move->to, thread->load / 10,
                         thread->load % 10, move->from, from->busy / 10, from->busy % 10, move->to,
                         nx_spread_room( to ) / 10, nx_spread_room( to ) % 10, number );
    case NX_SPREAD_APART:
        return snprintf( line, size, "[BALANCE] apart %uw%s%s %d->%d %u.%u%%: %u busy threads on core %d, core %d "
                         "%u.%u%% free (#%u)", thread->id, sep, name, move->from, move->to, thread->load / 10,
                         thread->load % 10, move->crowd, move->from, move->to, nx_spread_room( to ) / 10,
                         nx_spread_room( to ) % 10, number );
    case NX_SPREAD_SPILL:
        return snprintf( line, size, "[BALANCE] spill %uw%s%s %d->3 %u.%u%%: %scores 0-2 %u.%u%% %u.%u%% %u.%u%% "
                         "busy, core 3 %u.%u%% free, priority 63 (#%u)", thread->id, sep, name, move->from,
                         thread->load / 10, thread->load % 10,
                         thread->audio ? "the game's sound thread, audio-core3=0 keeps it; " : "",
                         cores[0].busy / 10, cores[0].busy % 10,
                         cores[1].busy / 10, cores[1].busy % 10, cores[2].busy / 10, cores[2].busy % 10,
                         nx_spread_room( to ) / 10, nx_spread_room( to ) % 10, number );
    default:
        if (size) line[0] = 0;
        return 0;
    }
}

/* The [CORES] line every few rounds: each core's busy share over `seconds`
 * ("?" where it could not be read) and the moves made so far. */
static inline int nx_spread_cores_line( char *line, size_t size, const struct nx_spread_core *cores,
                                        unsigned int count, unsigned int seconds, int enabled,
                                        const unsigned int moves[NX_SPREAD_KINDS] )
{
    int len = snprintf( line, size, "[CORES] busy over %u s:", seconds );
    unsigned int c;

    for (c = 0; c < count && len >= 0 && (size_t)len < size; c++)
        len += cores[c].known ? snprintf( line + len, size - len, " %u %u.%u%%", c, cores[c].busy / 10,
                                          cores[c].busy % 10 )
                              : snprintf( line + len, size - len, " %u ?", c );
    if (len < 0 || (size_t)len >= size) return len;
    if (!enabled) return len + snprintf( line + len, size - len, "; thread spread off" );
    return len + snprintf( line + len, size - len, "; moves: %u off core 3, %u back, %u over, %u apart, %u spilled",
                           moves[NX_SPREAD_OFF_CORE3], moves[NX_SPREAD_BACK_CORE3], moves[NX_SPREAD_OVER],
                           moves[NX_SPREAD_APART], moves[NX_SPREAD_SPILL] );
}

/* What else ran on each core: its busy share less the time of the threads the
 * runtime lists (thread_profile.c). The rest is the system's threads, the GPU
 * driver's, the audio's and the runtime's own helpers. A thread's time goes to
 * the one core its mask allows; one free to run on several is split by where
 * it was seen at its system calls (nx_prof_seen_cores), and without a look its
 * time is on no known core: "unplaced". Only diagnostics: no rule reads it. */
#define NX_SPREAD_TICK_HZ 19200000ull  /* armGetSystemTick */

struct nx_spread_ours
{
    unsigned long long ticks[NX_SPREAD_CORES];  /* our threads' ticks on each core */
    unsigned long long unplaced;                /* ... on no known core */
};

/* One thread's ticks over a round: mask, the cores it may run on; seen, its
 * looks by core in the round. */
static inline void nx_spread_place( struct nx_spread_ours *ours, unsigned long long ticks, unsigned long long mask,
                                    const unsigned int seen[NX_SPREAD_CORES] )
{
    unsigned long long total = 0, given = 0, part;
    unsigned int c, last = 0;

    if (!ticks) return;
    if (mask && !(mask & (mask - 1)) && mask < (1ull << NX_SPREAD_CORES))
    {
        ours->ticks[__builtin_ctzll( mask )] += ticks;
        return;
    }
    for (c = 0; c < NX_SPREAD_CORES; c++) total += seen[c];
    if (!total)
    {
        ours->unplaced += ticks;
        return;
    }
    for (c = 0; c < NX_SPREAD_CORES; c++)
    {
        if (!seen[c]) continue;
        part = ticks * seen[c] / total;
        ours->ticks[c] += part;
        given += part;
        last = c;
    }
    ours->ticks[last] += ticks - given;
}

/* Frames a second, in tenths, from frames drawn over ticks of the system clock. */
static inline unsigned int nx_spread_fps_tenths( unsigned int frames, unsigned long long ticks )
{
    return ticks ? (unsigned int)((unsigned long long)frames * 10 * NX_SPREAD_TICK_HZ / ticks) : 0;
}

/* Appended to the [CORES] busy line: "; other 0 1.2% 1 3.0% 2 0.5% 3 25.0%",
 * "?" for a core not read; "; ours unplaced 8.3%" of a core when some was;
 * "; fps=29.8" unless fps_tenths is negative (no frame count). span: ticks
 * each core was measured over; window: ticks the line covers. */
static inline int nx_spread_other_line( char *line, size_t size, int len, const struct nx_spread_core *shown,
                                        const unsigned long long *span, const struct nx_spread_ours *ours,
                                        unsigned int count, unsigned long long window, long fps_tenths )
{
    unsigned long long mine;
    unsigned int c, other;

    if (len < 0 || (size_t)len >= size) return len;
    len += snprintf( line + len, size - len, "; other" );
    for (c = 0; c < count && (size_t)len < size; c++)
    {
        if (!shown[c].known || !span[c])
        {
            len += snprintf( line + len, size - len, " %u ?", c );
            continue;
        }
        mine = ours->ticks[c] * 1000 / span[c];
        other = mine >= shown[c].busy ? 0 : shown[c].busy - (unsigned int)mine;
        len += snprintf( line + len, size - len, " %u %u.%u%%", c, other / 10, other % 10 );
    }
    if (ours->unplaced && window && (size_t)len < size)
    {
        mine = ours->unplaced * 1000 / window;
        len += snprintf( line + len, size - len, "; ours unplaced %llu.%llu%%", mine / 10, mine % 10 );
    }
    if (fps_tenths >= 0 && (size_t)len < size)
        len += snprintf( line + len, size - len, "; fps=%ld.%ld", fps_tenths / 10, fps_tenths % 10 );
    return len;
}

/* The gap guard of a sound thread on core 3 (NX_SPREAD_AUDIO_*). */
struct nx_spread_audio
{
    int off;                                /* audio-core3=0, or struck out */
    int read;                               /* a gap count read before */
    int on;                                 /* a sound thread was on core 3 last round */
    unsigned int last;                      /* the gap count read last round */
    unsigned int ring[NX_SPREAD_AUDIO_SPAN];  /* gaps a round, the last rounds with none on core 3 */
    unsigned int at;
    unsigned int before;                    /* their sum when it went */
    unsigned int during, rounds;            /* gaps and rounds on core 3 in the window */
    unsigned int told;                      /* the gaps of the window that brought it back */
    unsigned int hold, strikes;
};

enum nx_spread_audio_event
{
    NX_SPREAD_AUDIO_NONE,
    NX_SPREAD_AUDIO_BACK,  /* more gaps: the sound thread back, none for NX_SPREAD_AUDIO_HOLD rounds */
    NX_SPREAD_AUDIO_OFF,   /* ... and the last strike: none this run */
};

/* One round: gaps, wine_nx_audio_underruns now; spilled, a sound thread is
 * on core 3 by a spill. */
static inline enum nx_spread_audio_event nx_spread_audio_round( struct nx_spread_audio *a, unsigned int gaps,
                                                               int spilled )
{
    unsigned int added = a->read && gaps >= a->last ? gaps - a->last : 0, i, sum = 0;

    a->read = 1;
    a->last = gaps;
    if (a->hold) a->hold--;
    if (!spilled)
    {
        a->ring[a->at++ % NX_SPREAD_AUDIO_SPAN] = added;
        a->on = 0;
        return NX_SPREAD_AUDIO_NONE;
    }
    /* Its first round there: the rounds before are what it is held to. */
    if (!a->on)
    {
        for (i = 0; i < NX_SPREAD_AUDIO_SPAN; i++) sum += a->ring[i];
        a->before = sum;
        a->during = a->rounds = 0;
        a->on = 1;
    }
    a->during += added;
    if (a->during < a->before + NX_SPREAD_AUDIO_GAPS)
    {
        /* A window without: the next one from nothing. */
        if (++a->rounds >= NX_SPREAD_AUDIO_SPAN) a->during = a->rounds = 0;
        return NX_SPREAD_AUDIO_NONE;
    }
    a->on = 0;
    a->told = a->during;
    memset( a->ring, 0, sizeof(a->ring) );
    a->hold = NX_SPREAD_AUDIO_HOLD;
    if (++a->strikes < NX_SPREAD_AUDIO_STRIKES) return NX_SPREAD_AUDIO_BACK;
    a->off = 1;
    return NX_SPREAD_AUDIO_OFF;
}

/* A sound thread may go to core 3 now. */
static inline int nx_spread_audio_allowed( const struct nx_spread_audio *a )
{
    return !a->off && !a->hold;
}

/* A second [CORES] line: what of "other" was the runtime's own threads that
 * are not in the thread list -- the log's flusher, the socket poller, the
 * compression worker and its helper, the card's read-ahead, the watches
 * (thread_profile.c, wine_nx_thread_name_self) -- and what is left: the
 * system's, the GPU driver's. Mafia II's core 3 was 64-93% busy with 34-43%
 * of it "other": whose, nothing said. A thread free on
 * several cores is named but put on none. Only diagnostics. */
#define NX_SPREAD_NATIVES 24

struct nx_spread_native
{
    char name[16];
    unsigned long long ticks;  /* over the window */
    unsigned long long mask;   /* the cores it may run on */
};

static inline int nx_spread_native_line( char *line, size_t size, const struct nx_spread_native *natives,
                                         unsigned int n, const struct nx_spread_core *shown,
                                         const unsigned long long *span, const struct nx_spread_ours *ours,
                                         unsigned int count, unsigned long long window, unsigned int seconds )
{
    unsigned long long on[NX_SPREAD_CORES] = {0}, mine;
    unsigned int i, c, share, left;
    int len, named = 0;

    if (!size) return 0;
    line[0] = 0;
    if (!window) return 0;
    len = snprintf( line, size, "[CORES] runtime threads over %u s:", seconds );
    for (i = 0; i < n && len >= 0 && (size_t)len < size; i++)
    {
        const struct nx_spread_native *t = &natives[i];
        unsigned long long cores = t->mask & ((1ull << NX_SPREAD_CORES) - 1);
        char where[16];
        int w = 0;

        if (cores && !(cores & (cores - 1))) on[__builtin_ctzll( cores )] += t->ticks;
        share = (unsigned int)(t->ticks * 1000 / window);
        if (!share) continue;
        for (c = 0; c < NX_SPREAD_CORES; c++)
            if (cores & (1ull << c)) w += snprintf( where + w, sizeof(where) - w, "%s%u", w ? "+" : "", c );
        if (!cores) snprintf( where, sizeof(where), "?" );
        len += snprintf( line + len, size - len, " %s@%s %u.%u%%", t->name, where, share / 10, share % 10 );
        named++;
    }
    if (!named || len < 0 || (size_t)len >= size)
    {
        line[0] = 0;
        return 0;
    }
    len += snprintf( line + len, size - len, "; system" );
    for (c = 0; c < count && (size_t)len < size; c++)
    {
        if (!shown[c].known || !span[c])
        {
            len += snprintf( line + len, size - len, " %u ?", c );
            continue;
        }
        mine = (ours->ticks[c] + on[c]) * 1000 / span[c];
        left = mine >= shown[c].busy ? 0 : shown[c].busy - (unsigned int)mine;
        len += snprintf( line + len, size - len, " %u %u.%u%%", c, left / 10, left % 10 );
    }
    return len;
}

#endif
