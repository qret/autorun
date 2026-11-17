/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * When the stall watch (runtime.c, stall_watch) speaks, apart from the kernel
 * calls it makes, so the host tests can run it (tests/stall_rules.c).
 */
#ifndef WINE_NX_STALL_RULES_H
#define WINE_NX_STALL_RULES_H

#include <stddef.h>
#include <stdio.h>

/* Frames drawn, nothing read. Mafia II drew its loading screen at 60 frames a
 * second while nothing more was read from the card for six minutes, and the
 * watch for frames that stop never spoke: the log had no word of where its
 * loader stood. A game standing in its menu looks the same from outside, so
 * this one waits for half a minute, says where the threads are, and says it
 * again only after 2 and 8 minutes of the same, and at most
 * STALL_READS_MAX_RUN times in a run. Not before a program has run for
 * STALL_READS_START seconds, nor before it has read anything. */
#define STALL_READS_FIRST     30u
#define STALL_READS_FACTOR    4u
#define STALL_READS_PER_QUIET 3u
#define STALL_READS_START     60u
#define STALL_READS_MAX_RUN   6u

struct stall_reads
{
    unsigned int io, frames;   /* the counts at the last look */
    unsigned int quiet;        /* seconds of frames without reads */
    unsigned int next;         /* quiet seconds the next report waits for */
    unsigned int reports;      /* in this quiet stretch */
    unsigned int total;        /* in the run */
    int looked, read;
};

/* One look, every `step` seconds, `running` seconds into the program, with
 * the frames drawn so far and the reads, opens and file lookups made so far.
 * The quiet seconds to report, or 0. Frames that stop end the stretch: the
 * other watch speaks for those. */
static inline unsigned int stall_reads_step( struct stall_reads *s, unsigned int running, unsigned int step,
                                             unsigned int frames, unsigned int io )
{
    int drawn = s->looked && frames != s->frames, fresh = !s->looked || io != s->io;

    if (s->looked && io != s->io) s->read = 1;
    s->looked = 1;
    s->io = io;
    s->frames = frames;
    if (fresh || !drawn)
    {
        s->quiet = 0;
        s->reports = 0;
        s->next = STALL_READS_FIRST;
        return 0;
    }
    s->quiet += step;
    if (!s->read || running < STALL_READS_START || s->quiet < s->next) return 0;
    if (s->reports >= STALL_READS_PER_QUIET || s->total >= STALL_READS_MAX_RUN) return 0;
    s->reports++;
    s->total++;
    s->next *= STALL_READS_FACTOR;
    return s->quiet;
}

/* A fault in the runtime's own code that nothing handles: Styx's shader
 * compiler (Mesa) wrote through the NULL malloc gave it with 317 MB of the
 * heap free in pieces, and its thread was parked; the game waited on it for
 * ever on a still screen. The thread still parks -- returning from the
 * handler only takes the fault again -- but the run ends: the watch thread
 * asks every thread to stop, and the program goes back to the launcher, which
 * shows why. If they will not all stop within STALL_CRASH_STOP seconds, or
 * the program is not gone STALL_CRASH_GONE seconds after the crash, the
 * process is closed instead, with the log written out. */
#define STALL_CRASH_STOP 20u
#define STALL_CRASH_GONE 60u

enum stall_crash_action
{
    STALL_CRASH_WAIT,       /* nothing to do, or wait on */
    STALL_CRASH_ASK_QUIT,   /* note it for the launcher and ask the threads to stop */
    STALL_CRASH_CLOSE,      /* they will not: close the process */
};

struct stall_crash
{
    unsigned int since;    /* seconds since the crash was seen */
    int asked, closing;
};

/* One look, every `step` seconds: whether a crash is pending, whether a quit
 * is still asked for, and whether the threads have been let go (quit_go). */
static inline enum stall_crash_action stall_crash_step( struct stall_crash *s, unsigned int step, int crashed,
                                                        int quit_requested, int quit_go )
{
    if (!crashed || s->closing) return STALL_CRASH_WAIT;
    if (!s->asked)
    {
        s->asked = 1;
        s->since = 0;
        return STALL_CRASH_ASK_QUIT;
    }
    s->since += step;
    /* Asked, and taken back: not every thread stopped. */
    if ((!quit_requested && !quit_go) || (!quit_go && s->since >= STALL_CRASH_STOP) || s->since >= STALL_CRASH_GONE)
    {
        s->closing = 1;
        return STALL_CRASH_CLOSE;
    }
    return STALL_CRASH_WAIT;
}

/* What the heap says of a crash: it ran out -- an allocation was refused or
 * the 192 MB reserve given back, both counted as they happen -- or it was
 * only low, less than this free at the last [MEMUSE] with nothing refused,
 * which does not show that memory was the cause, or neither. No I'm Not A
 * Human's run ended with 381 MB free and nothing refused, DXVK having kept
 * itself to the 1024 MB a setting allowed it, and was said to have run out
 * of memory. */
#define STALL_CRASH_LOW_FREE_MB    384u
#define STALL_CRASH_LOW_LARGEST_MB 64u

enum stall_crash_memory
{
    STALL_CRASH_MEMORY_SUFFICIENT,
    STALL_CRASH_MEMORY_LOW,
    STALL_CRASH_MEMORY_OUT,
};

static inline enum stall_crash_memory stall_crash_memory_low( unsigned int refused, unsigned int reserve_given,
                                                              unsigned int free_mb, unsigned int largest_mb,
                                                              int measured )
{
    if (refused || reserve_given) return STALL_CRASH_MEMORY_OUT;
    if (measured && (free_mb < STALL_CRASH_LOW_FREE_MB || largest_mb < STALL_CRASH_LOW_LARGEST_MB))
        return STALL_CRASH_MEMORY_LOW;
    return STALL_CRASH_MEMORY_SUFFICIENT;
}

/* What the launcher says when it opens: plain words, the memory if it ran
 * out or was low, and the log to send. */
static inline int stall_crash_note( char *note, size_t size, const char *program, unsigned int status,
                                    enum stall_crash_memory memory, unsigned int free_mb, unsigned int largest_mb )
{
    if (memory == STALL_CRASH_MEMORY_OUT)
        return snprintf( note, size, "%.120s stopped: the graphics driver or Autorun itself crashed (status %08x), "
                         "probably because memory ran out (%u MB free, largest piece %u MB). Lower the game's "
                         "settings or resolution. The log in switch/wine/logs says more.",
                         program, status, free_mb, largest_mb );
    if (memory == STALL_CRASH_MEMORY_LOW)
        return snprintf( note, size, "%.120s stopped: the graphics driver or Autorun itself crashed (status %08x). "
                         "Memory was low (%u MB free, largest piece %u MB), but none was refused. "
                         "The log in switch/wine/logs says where.", program, status, free_mb, largest_mb );
    return snprintf( note, size, "%.120s stopped: the graphics driver or Autorun itself crashed (status %08x). "
                     "The log in switch/wine/logs says where.", program, status );
}

#endif
