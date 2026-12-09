/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Shared cores, thread placement v2 (thread_profile.c, place_round_locked):
 * the rules, apart from the kernel calls, so the host tests can run them
 * (tests/core_place.c, tests/check_core_place.py).
 *
 * Every Wine thread is pinned to one of cores 0-2 (horizon_pin_current_thread,
 * from the authors). Mesosphere moves a ready thread onto an idle core, but
 * only within its mask (kern_k_scheduler.cpp, UpdateHighestPriorityThreadsImpl:
 * "Idle cores are bad"), so a pinned thread woken on a busy core waits for its
 * neighbour to sleep, or for the 10 ms rotation at priority 59, with the core
 * beside it idle -- the new owner of the server's lock as much as anyone.
 * Nothing relies on the pinning for correctness: each thread has its own TLS
 * (KScheduler::SwitchThread), the runtime asks the kernel its core nowhere but
 * NtGetCurrentProcessorNumber, which may change between calls on Windows too,
 * and DXVK's shader workers have run on cores 0-2 together since 30.09
 * So once frames flow
 * the program's threads share cores 0-2, and the kernel lays them out within
 * microseconds of each change, where the balancer and the spread took 2-4 s.
 *
 * Shared masks alone are not enough. Every 10 ms the kernel's rotation pulls
 * a thread waiting at 59 on another core into the head of a core's queue
 * (RotateScheduledQueue), so with more than three ready threads the busiest
 * loses whole turns of 10 ms -- Carafe's objection to shared masks (its
 * decision 0038). A thread the game cannot do without, busy 75% of a core and
 * more for three rounds running while frames are drawn, gets a core of its
 * own, which no other Wine thread has in its mask and the rotation cannot pull
 * anyone onto: Carafe's decision 0036, one core each for the threads a frame
 * waits on; the rules and numbers here are ours. At most two, one core always
 * shared, and only when the rest fits the shared cores at 85%; given back
 * after five rounds under 50%, or when the shared cores have been full for
 * five rounds and the own core is the less busy. A thread the program pinned
 * keeps its cores, a graphics worker on core 3 its place there (core_spread.h
 * still moves it), and the system's own threads cannot be reached.
 *
 * A frame guard watches. The frames a second over 10 s pinned come first --
 * the game's own pace before anything changes -- then 10 s shared. If shared
 * gives under 80% of that, the threads are pinned again for 10 s: pinned and
 * then shared, both beating the shared window between them (by 20% and 10%),
 * is the placement, not the scene, and the rest of the run stays pinned. A
 * drop of 20% from one shared window to the next is checked the same way --
 * pinned 10 s, then shared 10 s again, and pinned for good only if it beats
 * both shared windows around it by 10% -- once a minute and six times a run
 * at most. And shared is checked so every 5, 10, 20... minutes of frames
 * without a drop, apart from the six. Pinned for good takes pinned winning
 * two comparisons running: a second comes right after the first. A round
 * without frames (a loading screen) restarts the window, and two running
 * while comparing drop the comparison -- its two sides would be two scenes
 * -- three times a run at most.
 */
#ifndef WINE_NX_CORE_PLACE_H
#define WINE_NX_CORE_PLACE_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "core_spread.h"

#define NX_PLACE_CORES       3          /* cores 0-2, the program's */
#define NX_PLACE_OWN_LOAD    750        /* a thread this busy (thousandths, smoothed) ... */
#define NX_PLACE_OWN_ROUNDS  3          /* ... this many rounds running gets a core of its own */
#define NX_PLACE_FREE_LOAD   500        /* under this ... */
#define NX_PLACE_FREE_ROUNDS 5          /* ... this many rounds running it gives it back */
#define NX_PLACE_OWN_MAX     2          /* own cores at most: one is always shared */
#define NX_PLACE_FIT         850        /* the rest must fit the shared cores left at this much each */
#define NX_PLACE_FULL        950        /* the shared cores this busy on average are full */
#define NX_PLACE_HOLD        5          /* rounds before a thread's own core may change again */
#define NX_PLACE_SPAN        5          /* rounds the guard measures at a time: 10 s */
#define NX_PLACE_SETTLE      1          /* rounds not measured after the placement changes */
#define NX_PLACE_FLOW        50         /* tenths: frames flow from 5 a second */
#define NX_PLACE_DROP        800        /* shared under this much of the window before: look again */
#define NX_PLACE_WORSE       900        /* ... under this much of pinned again: pinned for good */
#define NX_PLACE_GAP         30         /* rounds between two checks of a drop: 60 s */
#define NX_PLACE_CHECKS      6          /* checks in a run at most */
#define NX_PLACE_AUDIT       30         /* shared windows with frames before a check all the same: 5 min, */
#define NX_PLACE_AUDITS      5          /* ... twice as long after each, up to 80 min */
#define NX_PLACE_IDLE        2          /* rounds without frames running that drop a comparison */
#define NX_PLACE_CANCELS     3          /* comparisons dropped in a run at most */
#define NX_PLACE_WINS        2          /* comparisons pinned wins running before pinned for good */
#define NX_PLACE_TICK_HZ     19200000ull  /* armGetSystemTick */

enum nx_place_mode
{
    NX_PLACE_OFF,      /* shared-cores=0, thread spread or balancing off: pinned, as before */
    NX_PLACE_WAIT,     /* pinned, the guard measuring the game's pace before */
    NX_PLACE_TRIAL,    /* shared, the guard measuring the first 10 s */
    NX_PLACE_SHARED,   /* shared, the guard watching for a drop */
    NX_PLACE_CHECK,    /* pinned again for 10 s, to compare */
    NX_PLACE_CONFIRM,  /* shared again after a check of a drop, to compare */
    NX_PLACE_PINNED,   /* pinned for the rest of the run: the guard found shared worse */
};

static inline int nx_place_sharing( enum nx_place_mode mode )
{
    return mode == NX_PLACE_TRIAL || mode == NX_PLACE_SHARED || mode == NX_PLACE_CONFIRM;
}

enum nx_place_event
{
    NX_PLACE_NONE,
    NX_PLACE_SHARE,     /* the pinned window measured: shared from now */
    NX_PLACE_KEPT,      /* the first shared window held up: shared it stays */
    NX_PLACE_COMPARE,   /* shared dropped: pinned for 10 s */
    NX_PLACE_AGAIN,     /* pinned did no better, or a drop's check goes on: shared again */
    NX_PLACE_SETTLED,   /* shared again held up after a drop's check: shared it stays */
    NX_PLACE_BACK,      /* pinned beat shared on both sides: pinned for the rest of the run */
    NX_PLACE_CANCEL,    /* no frames while comparing: the comparison dropped, not counted */
    NX_PLACE_REPEAT,    /* pinned won a comparison: once more before pinned for good */
};

struct nx_place_state
{
    enum nx_place_mode mode;
    unsigned int rounds;                /* rounds in the window */
    unsigned long long frames, ticks;   /* the window's frames and time */
    unsigned int settle;                /* rounds still not measured */
    unsigned int first;                 /* frames a second, tenths: the pinned window before sharing */
    unsigned int pinned;                /* ... the last pinned window */
    unsigned int shared;                /* ... the last shared window */
    unsigned int earlier;               /* ... the one before it, 0 for none */
    unsigned int dropped;               /* ... the shared window that set off a check */
    unsigned int before;                /* ... the shared window before that one (a drop) */
    unsigned int since;                 /* rounds since the last check */
    unsigned int checks;                /* checks made */
    int drop;                           /* the check is of a drop while shared (1), or one every 5 min (2),
                                           not of the first window (0) */
    unsigned int windows;               /* shared windows with frames since the last check */
    unsigned int audits;                /* checks every 5, 10, 20... min made: not among the six */
    unsigned int idle;                  /* rounds without frames running */
    unsigned int cancels;               /* comparisons dropped */
    unsigned int wins;                  /* comparisons pinned won running */
    unsigned int full;                  /* rounds the shared cores have been full running */
};

/* Frames a second, in tenths, from frames over ticks of the system clock. */
static inline unsigned int nx_place_fps( unsigned long long frames, unsigned long long ticks )
{
    return ticks ? (unsigned int)(frames * 10 * NX_PLACE_TICK_HZ / ticks) : 0;
}

/* a under share thousandths of b */
static inline int nx_place_under( unsigned int a, unsigned int b, unsigned int share )
{
    return (unsigned long long)a * 1000 < (unsigned long long)b * share;
}

static inline enum nx_place_event nx_place_check( struct nx_place_state *state, int drop )
{
    state->mode = NX_PLACE_CHECK;
    state->settle = NX_PLACE_SETTLE;
    state->drop = drop;
    if (drop == 2) state->audits++;
    else state->checks++;
    state->since = 0;
    state->windows = 0;
    return NX_PLACE_COMPARE;
}

/* Rounds without frames while comparing -- a loading screen, most likely:
 * the side measured after it is another scene. An earlier check had a
 * heavy scene shared at 40, pinned to compare, a load, and the light scene
 * after it pinned at 60: pinned for good on a scene change. The comparison
 * is dropped, no conclusion drawn and not counted among the six: the first
 * one starts over pinned, a later one goes back to shared. */
static inline enum nx_place_event nx_place_cancel( struct nx_place_state *state )
{
    int first = state->mode == NX_PLACE_TRIAL || (state->mode == NX_PLACE_CHECK && !state->drop);

    if (state->mode != NX_PLACE_TRIAL && state->drop == 2 && state->audits) state->audits--;
    else if (state->mode != NX_PLACE_TRIAL && state->checks) state->checks--;
    state->mode = first ? NX_PLACE_WAIT : NX_PLACE_SHARED;
    state->cancels++;
    state->since = state->wins = 0;
    state->rounds = state->settle = state->windows = 0;
    state->frames = state->ticks = 0;
    return NX_PLACE_CANCEL;
}

/* Shared windows before a check every 5, 10, 20... min, after n made. */
static inline unsigned int nx_place_audit( unsigned int n )
{
    return NX_PLACE_AUDIT << (n < NX_PLACE_AUDITS ? n : NX_PLACE_AUDITS - 1);
}

/* One round of the guard: the frames drawn and the ticks the round took.
 * Returns what changes; the caller lays the threads out for the new mode. */
static inline enum nx_place_event nx_place_guard( struct nx_place_state *state, unsigned int frames,
                                                  unsigned long long ticks )
{
    unsigned int fps, before;

    if (state->mode == NX_PLACE_OFF || state->mode == NX_PLACE_PINNED) return NX_PLACE_NONE;
    if (state->since < NX_PLACE_GAP) state->since++;
    /* Two rounds running, not one: frames missing a round now and then
     * (one in nine) dropped the first comparison each
     * time and swung shared and pinned 444 times in 2000 rounds. And three
     * times a run at most; after that one restarts the window as ever. */
    state->idle = nx_place_fps( frames, ticks ) < NX_PLACE_FLOW ? state->idle + 1 : 0;
    if (state->idle >= NX_PLACE_IDLE && state->cancels < NX_PLACE_CANCELS &&
        (state->mode == NX_PLACE_TRIAL || state->mode == NX_PLACE_CHECK || state->mode == NX_PLACE_CONFIRM))
        return nx_place_cancel( state );
    if (state->settle)
    {
        state->settle--;
        return NX_PLACE_NONE;
    }
    /* No frames, or a few: a loading screen, a menu waiting. The window
     * starts again once they flow. */
    if (nx_place_fps( frames, ticks ) < NX_PLACE_FLOW)
    {
        state->rounds = 0;
        state->frames = state->ticks = 0;
        return NX_PLACE_NONE;
    }
    state->frames += frames;
    state->ticks += ticks;
    if (++state->rounds < NX_PLACE_SPAN) return NX_PLACE_NONE;
    fps = nx_place_fps( state->frames, state->ticks );
    state->rounds = 0;
    state->frames = state->ticks = 0;
    switch (state->mode)
    {
    case NX_PLACE_WAIT:
        /* Dropped before: not again for a minute. */
        if (state->cancels && state->since < NX_PLACE_GAP) return NX_PLACE_NONE;
        state->first = state->pinned = fps;
        state->mode = NX_PLACE_TRIAL;
        state->settle = NX_PLACE_SETTLE;
        return NX_PLACE_SHARE;
    case NX_PLACE_TRIAL:
        state->shared = fps;
        if (nx_place_under( fps, state->pinned, NX_PLACE_DROP ) && state->checks < NX_PLACE_CHECKS)
        {
            state->dropped = fps;
            return nx_place_check( state, 0 );
        }
        state->mode = NX_PLACE_SHARED;
        state->wins = 0;
        return NX_PLACE_KEPT;
    case NX_PLACE_SHARED:
        /* Against the better of the two windows before: a drop that falls
         * across a window's end shows in neither step alone (300, 240, 200). */
        before = state->shared > state->earlier ? state->shared : state->earlier;
        /* And every 5, 10, 20... minutes of frames all the same, apart from
         * the six: shared 15% worse than pinned all along (34 against 40)
         * never drops, and would stay. Each such check is 10 s pinned, a dip
         * if shared is the better: further apart each time. */
        state->windows++;
        if (state->since >= NX_PLACE_GAP &&
            ((nx_place_under( fps, before, NX_PLACE_DROP ) && state->checks < NX_PLACE_CHECKS) ||
             state->windows >= nx_place_audit( state->audits )))
        {
            int drop = nx_place_under( fps, before, NX_PLACE_DROP ) && state->checks < NX_PLACE_CHECKS ? 1 : 2;

            state->before = before;
            state->shared = state->dropped = fps;
            state->earlier = 0;
            return nx_place_check( state, drop );
        }
        state->earlier = state->shared;
        state->shared = fps;
        return NX_PLACE_NONE;
    case NX_PLACE_CHECK:
        state->pinned = fps;
        state->settle = NX_PLACE_SETTLE;
        if (state->drop)
        {
            /* Once more: against the shared window after the first time. */
            if (state->wins) state->dropped = state->shared;
            state->mode = NX_PLACE_CONFIRM;
            return NX_PLACE_AGAIN;
        }
        /* The first window: pinned before and pinned again both beat it --
         * twice running, against noise in either (a review: fps
         * 15% apart from window to window pinned for good 38% of two-hour
         * runs on a 10% mark once). The second time from shared again. */
        if (nx_place_under( state->dropped, fps, NX_PLACE_WORSE ))
        {
            if (++state->wins < NX_PLACE_WINS)
            {
                state->mode = NX_PLACE_TRIAL;
                return NX_PLACE_REPEAT;
            }
            state->mode = NX_PLACE_PINNED;
            state->settle = 0;
            return NX_PLACE_BACK;
        }
        state->mode = NX_PLACE_SHARED;
        state->wins = 0;
        return NX_PLACE_AGAIN;
    case NX_PLACE_CONFIRM:
        state->shared = fps;
        if (nx_place_under( state->dropped, state->pinned, NX_PLACE_WORSE ) &&
            nx_place_under( fps, state->pinned, NX_PLACE_WORSE ))
        {
            if (++state->wins < NX_PLACE_WINS)
            {
                state->mode = NX_PLACE_CHECK;
                state->settle = NX_PLACE_SETTLE;
                return NX_PLACE_REPEAT;
            }
            state->mode = NX_PLACE_PINNED;
            return NX_PLACE_BACK;
        }
        state->mode = NX_PLACE_SHARED;
        state->earlier = state->wins = 0;
        return NX_PLACE_SETTLED;
    default:
        return NX_PLACE_NONE;
    }
}

struct nx_place_thread
{
    unsigned int id;      /* the thread's id */
    unsigned int load;    /* thousandths of a core over the round, its server connection thread's with it */
    unsigned int smooth;  /* kept: the load, half of it the last round's (nx_place_observe) */
    unsigned int high;    /* kept: rounds running smoothed at NX_PLACE_OWN_LOAD or more */
    unsigned int low;     /* kept: rounds running smoothed under NX_PLACE_FREE_LOAD */
    unsigned int hold;    /* kept: rounds before its own core may change */
    int own;              /* kept: its own core, or -1 */
    int core;             /* the one core it may run on now, or -1 */
    int seen;             /* the one of cores 0-2 it was seen on most in the round, or -1 */
    int pinned;           /* its cores chosen by the program: never given any */
    int movable;          /* the placement gives it cores: not pinned, not on core 3, not compiling */
    int paused;          /* compiling a pipeline on all cores for a moment: its own core kept */
    int candidate;        /* ... and may have a core of its own: not a graphics or shader worker */
    int main;             /* the game's main thread: first among equals */
};

/* Every round, in every mode: the smoothed loads and their runs. */
static inline void nx_place_observe( struct nx_place_thread *threads, unsigned int count )
{
    unsigned int i;

    for (i = 0; i < count; i++)
    {
        struct nx_place_thread *t = &threads[i];

        t->smooth = (t->smooth + t->load + 1) / 2;
        t->high = t->smooth >= NX_PLACE_OWN_LOAD ? t->high + 1 : 0;
        t->low = t->smooth < NX_PLACE_FREE_LOAD ? t->low + 1 : 0;
        if (t->hold) t->hold--;
    }
}

/* The own cores. */
static inline unsigned int nx_place_owned( const struct nx_place_thread *threads, unsigned int count )
{
    unsigned int i, owned = 0;

    for (i = 0; i < count; i++)
        if (threads[i].own >= 0 && threads[i].own < NX_PLACE_CORES) owned |= 1u << threads[i].own;
    return owned;
}

/* The cores a thread the program pinned keeps busy (5% and more): no thread
 * is given one of them for its own. */
static inline unsigned int nx_place_taken( const struct nx_place_thread *threads, unsigned int count )
{
    unsigned int i, taken = 0;

    for (i = 0; i < count; i++)
        if (threads[i].pinned && threads[i].core >= 0 && threads[i].core < NX_PLACE_CORES && threads[i].load >= 50)
            taken |= 1u << threads[i].core;
    return taken;
}

enum nx_place_kind { NX_PLACE_KEEP, NX_PLACE_GIVE, NX_PLACE_TAKE };
enum nx_place_why { NX_PLACE_BUSY, NX_PLACE_EASED, NX_PLACE_CROWDED, NX_PLACE_UNPLACED };

struct nx_place_change
{
    enum nx_place_kind kind;
    enum nx_place_why why;
    unsigned int thread;  /* an index into the threads */
    int core;
    unsigned int busy;    /* the shared cores' busy share together before the change */
};

/* One round while shared: at most one own core given or taken back. cores:
 * each core's busy share (core_spread.h); allowed: the process's cores of
 * 0-2; flowing: frames were drawn this round. The caller sets the thread's
 * own core and its hold. */
static inline enum nx_place_kind nx_place_choose( struct nx_place_state *state, const struct nx_spread_core *cores,
                                                  unsigned int allowed, int flowing,
                                                  const struct nx_place_thread *threads, unsigned int count,
                                                  struct nx_place_change *change )
{
    unsigned int owned = nx_place_owned( threads, count ), shared = allowed & ~owned, avoid, busy = 0, n = 0;
    unsigned int i, known = 1;
    int c, pick = -1, at = -1;

    change->kind = NX_PLACE_KEEP;
    for (c = 0; c < NX_PLACE_CORES; c++)
    {
        if (!(shared & (1u << c))) continue;
        n++;
        if (cores[c].known) busy += cores[c].busy;
        else known = 0;
    }
    change->busy = busy;
    state->full = known && n && busy >= NX_PLACE_FULL * n ? state->full + 1 : 0;

    /* 1. Back: a thread the program has since pinned, or that went to core 3
     * (no longer movable); one that eased off; or, with the shared cores full
     * for long, the lightest that leaves its own core the less busy. */
    for (i = 0; i < count; i++)
    {
        const struct nx_place_thread *t = &threads[i];

        /* Compiling a pipeline: back where it was after, its core kept. */
        if (t->own < 0 || t->paused) continue;
        change->thread = i;
        change->core = t->own;
        if (!t->candidate) change->why = NX_PLACE_UNPLACED;
        else if (!t->hold && t->low >= NX_PLACE_FREE_ROUNDS) change->why = NX_PLACE_EASED;
        else
        {
            if (!t->hold && state->full >= NX_PLACE_FREE_ROUNDS && (unsigned long long)t->smooth * n < busy &&
                (pick < 0 || t->smooth < threads[pick].smooth)) pick = (int)i;
            continue;
        }
        return change->kind = NX_PLACE_TAKE;
    }
    if (pick >= 0)
    {
        state->full = 0;
        change->thread = (unsigned int)pick;
        change->core = threads[pick].own;
        change->why = NX_PLACE_CROWDED;
        return change->kind = NX_PLACE_TAKE;
    }

    /* 2. Given: the busiest thread busy long enough, the main thread first
     * among equals, while frames flow and two shared cores are left to give
     * from; the rest must fit the shared cores left. */
    if (!flowing || !known || n < 2 || (unsigned int)__builtin_popcount( owned ) >= NX_PLACE_OWN_MAX) return NX_PLACE_KEEP;
    for (i = 0; i < count; i++)
    {
        const struct nx_place_thread *t = &threads[i];

        if (!t->candidate || t->own >= 0 || t->hold || t->high < NX_PLACE_OWN_ROUNDS) continue;
        if (pick < 0 || t->smooth > threads[pick].smooth || (t->smooth == threads[pick].smooth && t->main))
            pick = (int)i;
    }
    if (pick < 0) return NX_PLACE_KEEP;
    if (busy - (threads[pick].smooth < busy ? threads[pick].smooth : busy) > NX_PLACE_FIT * (n - 1))
        return NX_PLACE_KEEP;
    /* Where it runs already, if it may have that one: no move for it. */
    avoid = ~shared | nx_place_taken( threads, count );
    if (threads[pick].core >= 0 && threads[pick].core < NX_PLACE_CORES && !(avoid & (1u << threads[pick].core)))
        at = threads[pick].core;
    else if (threads[pick].seen >= 0 && threads[pick].seen < NX_PLACE_CORES && !(avoid & (1u << threads[pick].seen)))
        at = threads[pick].seen;
    else
        for (c = 0; c < NX_PLACE_CORES; c++)
            if (!(avoid & (1u << c)) && (at < 0 || cores[c].busy < cores[at].busy)) at = c;
    if (at < 0) return NX_PLACE_KEEP;
    change->thread = (unsigned int)pick;
    change->core = at;
    change->why = NX_PLACE_BUSY;
    return change->kind = NX_PLACE_GIVE;
}

/* "0+1+2" for a mask of cores. */
static inline const char *nx_place_cores_text( unsigned int mask, char *text, size_t size )
{
    int c, len = 0;

    text[0] = 0;
    for (c = 0; c < NX_PLACE_CORES && (size_t)len < size; c++)
        if (mask & (1u << c)) len += snprintf( text + len, size - len, "%s%d", len ? "+" : "", c );
    if (!mask) snprintf( text, size, "none" );
    return text;
}

/* The [PLACE] line of an own core given or taken back. shared: the shared
 * cores after it. */
static inline int nx_place_change_line( char *line, size_t size, const struct nx_place_change *change,
                                        const struct nx_place_thread *thread, const char *name, unsigned int shared )
{
    static const char *const why[] = { "busy", "under 50% for 5 rounds", "the shared cores full for 5 rounds",
                                       "no longer the placement's (the program's cores, or core 3)" };
    const char *sep = name && name[0] ? ":" : "";
    char cores[16];

    if (!name) name = "";
    nx_place_cores_text( shared, cores, sizeof(cores) );
    if (change->kind == NX_PLACE_GIVE)
        return snprintf( line, size, "[PLACE] own core %d for %uw%s%s %u.%u%% (%u rounds over 75%%); the shared "
                         "cores %u.%u%% busy together before, shared now %s", change->core, thread->id, sep, name,
                         thread->smooth / 10, thread->smooth % 10, thread->high, change->busy / 10, change->busy % 10,
                         cores );
    if (change->kind == NX_PLACE_TAKE)
        return snprintf( line, size, "[PLACE] own core %d back from %uw%s%s %u.%u%%: %s; shared cores %s",
                         change->core, thread->id, sep, name, thread->smooth / 10, thread->smooth % 10,
                         why[change->why], cores );
    if (size) line[0] = 0;
    return 0;
}

/* The [PLACE] line of a guard event. */
static inline int nx_place_guard_line( char *line, size_t size, enum nx_place_event event,
                                       const struct nx_place_state *s )
{
#define NX_PLACE_FPS(v) (v) / 10, (v) % 10
    switch (event)
    {
    case NX_PLACE_SHARE:
        return snprintf( line, size, "[PLACE] shared cores on: %u.%u fps pinned over 10 s; the game's threads now "
                         "share cores 0-2, and one 75%%+ busy gets a core of its own", NX_PLACE_FPS( s->pinned ) );
    case NX_PLACE_KEPT:
        return snprintf( line, size, "[PLACE] guard: shared %u.%u fps against %u.%u pinned: kept",
                         NX_PLACE_FPS( s->shared ), NX_PLACE_FPS( s->pinned ) );
    case NX_PLACE_COMPARE:
        if (s->drop == 2)
            return snprintf( line, size, "[PLACE] guard: shared %u.%u fps for %u min: pinned for 10 s to compare "
                             "(checks every 5, 10, 20... min)", NX_PLACE_FPS( s->dropped ),
                             nx_place_audit( s->audits - 1 ) * NX_PLACE_SPAN * 2 / 60 );
        return snprintf( line, size, "[PLACE] guard: shared %u.%u fps against %u.%u %s: pinned for 10 s to compare "
                         "(check %u of %u)", NX_PLACE_FPS( s->dropped ),
                         NX_PLACE_FPS( s->drop ? s->before : s->pinned ), s->drop ? "shared before" : "pinned",
                         s->checks, NX_PLACE_CHECKS );
    case NX_PLACE_AGAIN:
        if (s->drop)
            return snprintf( line, size, "[PLACE] guard: pinned %u.%u fps against %u.%u shared: shared again for "
                             "10 s to compare", NX_PLACE_FPS( s->pinned ), NX_PLACE_FPS( s->dropped ) );
        return snprintf( line, size, "[PLACE] guard: pinned again %u.%u fps against %u.%u shared: the scene, not "
                         "the placement; shared again", NX_PLACE_FPS( s->pinned ), NX_PLACE_FPS( s->dropped ) );
    case NX_PLACE_SETTLED:
        return snprintf( line, size, "[PLACE] guard: shared again %u.%u fps, %u.%u before, pinned %u.%u between: "
                         "kept", NX_PLACE_FPS( s->shared ), NX_PLACE_FPS( s->dropped ), NX_PLACE_FPS( s->pinned ) );
    case NX_PLACE_BACK:
        if (s->drop)
            return snprintf( line, size, "[PLACE] guard: pinned %u.%u fps against shared %u.%u before and %u.%u "
                             "after: pinned for the rest of this run", NX_PLACE_FPS( s->pinned ),
                             NX_PLACE_FPS( s->dropped ), NX_PLACE_FPS( s->shared ) );
        return snprintf( line, size, "[PLACE] guard: pinned again %u.%u fps, %u.%u before, against %u.%u shared: "
                         "pinned for the rest of this run", NX_PLACE_FPS( s->pinned ), NX_PLACE_FPS( s->first ),
                         NX_PLACE_FPS( s->dropped ) );
    case NX_PLACE_REPEAT:
        if (s->mode == NX_PLACE_TRIAL)
            return snprintf( line, size, "[PLACE] guard: pinned again %u.%u fps, %u.%u before, against %u.%u shared: "
                             "shared once more to be sure", NX_PLACE_FPS( s->pinned ), NX_PLACE_FPS( s->first ),
                             NX_PLACE_FPS( s->dropped ) );
        return snprintf( line, size, "[PLACE] guard: pinned %u.%u fps against shared %u.%u before and %u.%u after: "
                         "pinned once more to be sure", NX_PLACE_FPS( s->pinned ), NX_PLACE_FPS( s->dropped ),
                         NX_PLACE_FPS( s->shared ) );
    case NX_PLACE_CANCEL:
        return snprintf( line, size, "[PLACE] guard: no frames while comparing (a loading screen?): the comparison "
                         "dropped, %s", s->mode == NX_PLACE_WAIT ? "pinned and measuring again" : "shared" );
    default:
        if (size) line[0] = 0;
        return 0;
    }
#undef NX_PLACE_FPS
}

/* Appended to the [CORES] line: the placement now. */
static inline int nx_place_cores_line( char *line, size_t size, int len, enum nx_place_mode mode, unsigned int shared,
                                       unsigned int owned )
{
    char a[16], b[16];

    if (len < 0 || (size_t)len >= size || mode == NX_PLACE_OFF) return len;
    if (nx_place_sharing( mode ))
        return len + (owned ? snprintf( line + len, size - len, "; placement shared %s, own %s",
                                        nx_place_cores_text( shared, a, sizeof(a) ),
                                        nx_place_cores_text( owned, b, sizeof(b) ) )
                            : snprintf( line + len, size - len, "; placement shared %s",
                                        nx_place_cores_text( shared, a, sizeof(a) ) ));
    return len + snprintf( line + len, size - len, "; placement pinned%s",
                           mode == NX_PLACE_WAIT ? ", measuring" : mode == NX_PLACE_CHECK ? " to compare"
                                                                                           : " (the guard)" );
}

#endif
