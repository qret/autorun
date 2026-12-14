/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The watch file (runtime.c, runtime_watch_look; watch_file.c): what the stall
 * watch leaves on the card every five seconds beside the game's log, apart
 * from the kernel and FS calls it makes, so the host tests can run it
 * (tests/watch_rules.c).
 *
 * Why a file of its own: Fallout 4's logs end with neither
 * [STALL] nor the next [PROGRESS], while a player saw the game hang. Every
 * line of the log goes through log_mutex, and log_flusher writes to the card
 * holding it: when the card, or the SD cache's lock under it, does not come
 * back, the flusher keeps log_mutex, every other line is dropped after 50 ms,
 * [STALL] among them, and the log ends just as it would if the whole console
 * had stopped. The watch file is written on an FS session of its own, past
 * newlib, the SD cache and log_mutex: when its records go on past the end of
 * the log the console was alive, and they say which lock stood still; when
 * they end with the log, the whole process or the console stopped.
 *
 * The file has a fixed size and is written in place: WATCH_RECORDS records of
 * WATCH_RECORD_SIZE bytes, record n at (n % WATCH_RECORDS) * WATCH_RECORD_SIZE,
 * each a line of text padded with spaces and numbered; then WATCH_DUMP_SIZE
 * bytes for the last report of where the threads stand. It never grows, and
 * the card sees one record a look.
 */
#ifndef WINE_NX_WATCH_RULES_H
#define WINE_NX_WATCH_RULES_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define WATCH_RECORDS        64u
#define WATCH_RECORD_SIZE    256u
#define WATCH_RING_SIZE      (WATCH_RECORDS * WATCH_RECORD_SIZE)
#define WATCH_DUMP_SIZE      8192u
#define WATCH_FILE_SIZE      (WATCH_RING_SIZE + WATCH_DUMP_SIZE)
#define WATCH_STEP_S         5u    /* the stall watch looks this often */
#define WATCH_FLUSH_LATE_S   5u    /* log_flusher has not had log_mutex for longer: said once */
#define WATCH_STUCK_S        10u   /* log_flusher silent, or log_mutex held, for longer: the report */
#define WATCH_REPORT_AGAIN_S 60u   /* ... again while it lasts, at most this often */
#define WATCH_PHASE_STUCK_S  5u    /* log_flusher in one step this long: the report before [STALL]'s */
/* libnx's Mutex (and so newlib's pthread mutex, its `normal` word) holds the
 * handle of the thread that has it, with this bit set once another waits:
 * mutexLock in libnx.a, read from its code. 0 is free. */
#define WATCH_MUTEX_WAITERS  0x40000000u
/* The locks a record names: log_mutex, the SD cache's, mapping_mutex, the
 * heap's (newlib), libnx's virtmemLock and the server's objects lock. */
#define WATCH_LOCKS          6

/* What log_flusher is doing (runtime.c, log_flusher_at), for a flusher that
 * stops: the step it stopped in. */
enum watch_phase
{
    WATCH_PHASE_ASLEEP,
    WATCH_PHASE_STREAMS,     /* stdout and stderr into the log */
    WATCH_PHASE_MEMORY,      /* [MEMSHORT] and the memory lines */
    WATCH_PHASE_TEN_S,       /* the 5 and 10 s work: reserve, Sync Auto, interpreter */
    WATCH_PHASE_REGISTRY,    /* horizon_registry_flush */
    WATCH_PHASE_BALANCE,     /* the thread balance and ending threads */
    WATCH_PHASE_LOG_LOCK,    /* waiting for log_mutex */
    WATCH_PHASE_LOG_FLUSH,   /* fflush of the logs, holding log_mutex */
    WATCH_PHASE_SD_FLUSH,    /* the SD cache's held writes */
    WATCH_PHASES
};

static const char *const watch_phase_names[WATCH_PHASES] = {
    "asleep", "streams", "memory", "10s-work", "registry", "balance", "log-lock", "log-flush", "sd-flush",
};

static inline const char *watch_phase_name( int phase )
{
    return phase >= 0 && phase < WATCH_PHASES ? watch_phase_names[phase] : "?";
}

/* Where record `seq` goes in the file. */
static inline unsigned int watch_record_offset( unsigned long long seq )
{
    return (unsigned int)(seq % WATCH_RECORDS) * WATCH_RECORD_SIZE;
}

/* `text` made a record (or the report area, `size` bytes): cut to fit, padded
 * with spaces, a newline last, so a record written over a longer one leaves
 * nothing of it and the file reads as lines. */
static inline void watch_pad( char *out, size_t size, const char *text )
{
    size_t len = strlen( text );

    if (!size) return;
    if (len > size - 1) len = size - 1;
    if (out != text) memmove( out, text, len );
    memset( out + len, ' ', size - 1 - len );
    out[size - 1] = '\n';
}

static inline unsigned int watch_mutex_owner( unsigned int word )
{
    return word & ~WATCH_MUTEX_WAITERS;
}

/* How long a lock has been held by the thread that has it now, as seen at
 * looks WATCH_STEP_S apart. The owner is the mutex's own word, exact for
 * every holder; when it was taken, from the holder's own note (the handle and
 * tick it wrote right after taking it) if the note names the same thread and
 * is newer than the last look that saw the lock free or with someone else --
 * a note older than that is from an earlier hold. Otherwise, at least since
 * the first look that saw this owner: `exact` says which. */
struct watch_held
{
    unsigned int owner;            /* at the last look */
    unsigned long long first;      /* tick of the first look with this owner */
    unsigned long long other;      /* tick of the last look with another owner, or free */
    unsigned long long last;       /* tick of the last look */
};

static inline unsigned long long watch_held_since( struct watch_held *h, unsigned int word, unsigned int noted,
                                                   unsigned long long noted_tick, unsigned long long now,
                                                   int *exact )
{
    unsigned int owner = watch_mutex_owner( word );

    if (owner != h->owner)
    {
        h->other = h->last;
        h->owner = owner;
        h->first = now;
    }
    h->last = now;
    *exact = 0;
    if (!owner) return now;
    if (noted == owner && noted_tick > h->other && noted_tick <= now)
    {
        *exact = 1;
        return noted_tick;
    }
    return h->first;
}

/* log_flusher's hold on log_mutex, taken within a bound (runtime.c,
 * log_flusher_lock): when it was first not had, how many passes went without
 * it. A pass that has it ends the wait. */
struct watch_flush
{
    unsigned long long waiting_since;   /* 0: it had the lock last time */
    unsigned int skipped;               /* passes without the lock, in the run */
};

static inline void watch_flush_result( struct watch_flush *f, int taken, unsigned long long now )
{
    if (taken)
    {
        f->waiting_since = 0;
        return;
    }
    if (!f->waiting_since) f->waiting_since = now ? now : 1;
    f->skipped++;
}

/* One look: what to leave besides the record. A flusher that has not had
 * log_mutex for over WATCH_FLUSH_LATE_S is said once each time it happens;
 * a flusher silent, or log_mutex held, for over WATCH_STUCK_S has the report
 * of every thread written, and again every WATCH_REPORT_AGAIN_S while it
 * lasts -- the report area holds the last only. */
#define WATCH_SAY_FLUSH_LATE 1u
#define WATCH_SAY_REPORT     2u

struct watch_state
{
    int late, stuck;
    unsigned long long reported_s;
    unsigned int waited[WATCH_LOCKS];   /* each lock's holder at the last look, when others waited */
};

static inline unsigned int watch_step( struct watch_state *s, unsigned long long now_s, unsigned int flusher_s,
                                       unsigned int log_held_s, unsigned int flush_wait_s )
{
    unsigned int say = 0;

    if (flush_wait_s > WATCH_FLUSH_LATE_S)
    {
        if (!s->late) say |= WATCH_SAY_FLUSH_LATE;
        s->late = 1;
    }
    else s->late = 0;
    if (flusher_s > WATCH_STUCK_S || log_held_s > WATCH_STUCK_S)
    {
        if (!s->stuck || now_s - s->reported_s >= WATCH_REPORT_AGAIN_S)
        {
            say |= WATCH_SAY_REPORT;
            s->reported_s = now_s;
        }
        s->stuck = 1;
    }
    else s->stuck = 0;
    return say;
}

/* Whether the report of where the threads stand goes into the file before
 * the [STALL] report of the log, which waits for locks of its own (it names
 * addresses and asks the server for its waiters). In a QueensDomain run
 * had the watch go into that report at t=13 and write nothing more: its last
 * record had mapping_mutex held by the main thread with others waiting and
 * the flusher 4.7 s into its 10 s work, both short of WATCH_STUCK_S, so the
 * report that reads lock words without taking them was never written
 * At each look: a lock held, with others waiting,
 * by the thread that held it so at the look before; or the flusher in one
 * step for WATCH_PHASE_STUCK_S. `waited` is each lock's holder when others
 * wait for it, 0 otherwise. */
static inline int watch_standing( struct watch_state *s, const unsigned int waited[WATCH_LOCKS], int flusher,
                                  unsigned int phase_s )
{
    int i, standing = flusher && phase_s >= WATCH_PHASE_STUCK_S;

    for (i = 0; i < WATCH_LOCKS; i++)
    {
        if (waited[i] && waited[i] == s->waited[i]) standing = 1;
        s->waited[i] = waited[i];
    }
    return standing;
}

/* A lock as a record says it: "free", or who has it and for how long --
 * "12w/7s" when its holder noted when, "12w/7s+" for at least that long --
 * and "!" when others wait for it. */
struct watch_lock_view
{
    const char *name;
    char who[24];        /* "" when free */
    unsigned int held_s;
    int exact, waiters;
};

/* What one record says. Integers only: newlib's formatting of a double may
 * allocate, and the heap's lock may be what stopped. */
struct watch_sample
{
    unsigned long long seq;
    unsigned int t_s;              /* seconds since the watch file opened, as the game started */
    char kind;                     /* see watch_format */
    unsigned int frames, noframe_s;
    int flusher;                   /* log_flusher runs */
    unsigned int flusher_ms;       /* since its last pass began */
    int phase;                     /* where it is (enum watch_phase) */
    unsigned int flush_wait_s, flush_skipped, dropped;
    struct watch_lock_view locks[WATCH_LOCKS];
    const char *note;              /* the rest of the line, or NULL */
};

/* "#000042 t=210 W frames=12345 noframe=0 flusher=180ms/asleep logwait=0
 * skips=0 dropped=0 log=free sd=7w/1s! map=free heap=free vm=free obj=free"
 * and the note. Kinds: S the
 * watch file opened, W a look, L log_flusher has not had log_mutex for over
 * 5 s, R the threads' report written below, T the watch goes into the [STALL]
 * report of the log, E the end. */
static inline int watch_format( char *out, size_t size, const struct watch_sample *s )
{
    int len, i;

    len = snprintf( out, size, "#%06llu t=%u %c frames=%u noframe=%u", s->seq, s->t_s, s->kind, s->frames,
                    s->noframe_s );
    if (len < 0 || (size_t)len >= size) return (int)size - 1;
    if (s->flusher)
        len += snprintf( out + len, size - len, " flusher=%ums/%s", s->flusher_ms, watch_phase_name( s->phase ) );
    else len += snprintf( out + len, size - len, " flusher=none" );
    if ((size_t)len >= size) return (int)size - 1;
    len += snprintf( out + len, size - len, " logwait=%u skips=%u dropped=%u", s->flush_wait_s, s->flush_skipped,
                     s->dropped );
    if ((size_t)len >= size) return (int)size - 1;
    for (i = 0; i < WATCH_LOCKS; i++)
    {
        const struct watch_lock_view *l = &s->locks[i];

        if (!l->name) continue;
        if (!l->who[0]) len += snprintf( out + len, size - len, " %s=free", l->name );
        else len += snprintf( out + len, size - len, " %s=%s/%us%s%s", l->name, l->who, l->held_s,
                              l->exact ? "" : "+", l->waiters ? "!" : "" );
        if ((size_t)len >= size) return (int)size - 1;
    }
    if (s->note) len += snprintf( out + len, size - len, " %s", s->note );
    return (size_t)len >= size ? (int)size - 1 : len;
}

/* The address an "adrp x0, page; add x0, x0, #off" pair at pc loads: how
 * the heap's lock function in newlib and libnx's virtmemLock name their
 * lock, which is static to its library, so the watch can read who holds it
 * (runtime.c, runtime_lock_word_of). 0 if the code is not that pair. */
static inline unsigned long long watch_adrp_add_x0( unsigned long long pc, unsigned int adrp, unsigned int add )
{
    long long page;

    if ((adrp & 0x9f00001fu) != 0x90000000u) return 0;           /* adrp x0 */
    if ((add & 0xffc003ffu) != 0x91000000u) return 0;            /* add x0, x0, #imm12 */
    page = (long long)(((adrp >> 5) & 0x7ffffu) << 2 | ((adrp >> 29) & 3u));
    if (page & (1ll << 20)) page -= 1ll << 21;                    /* 21 bits, signed */
    return (pc & ~0xfffull) + (unsigned long long)(page * 4096) + ((add >> 10) & 0xfffu);
}

#endif
