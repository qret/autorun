/*
 * Critical section waits, looked at while they last (Autorun, Horizon)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#ifndef __WINE_NTDLL_UNIX_HORIZON_CS_WAIT_H
#define __WINE_NTDLL_UNIX_HORIZON_CS_WAIT_H

#include <stdint.h>
#include <stdio.h>

/* A critical section without a semaphore of its own waits in ntdll's
 * wait_semaphore: RtlWaitOnAddress( &crit->LockSemaphore, &zero, 4, &time )
 * while the flag is 0, then takes the flag. RtlpUnWaitCriticalSection sets
 * the flag and wakes one waiter: RtlWakeAddressSingle takes its entry out of
 * the table and NtAlertThreadByThreadId alerts it. In DmC
 * a thread waited the whole first 5 s while the section had no
 * owner: the flag was given, the alert never came, and Wine's ERR "wait
 * timed out ... blocked by 0000" was the game's 5 s pause, five of them in
 * two runs. The ntdll that runs it is the DLL repository's (the 32-bit one
 * always), so the unix side is where a wait can be looked at for every game:
 * it gets no address (NULL) but the wait's time, which the section's waiter
 * keeps on its stack beside RtlWaitOnAddress's entry (struct futex_entry:
 * list next, list prev, addr, tid). Found there by its own links and its
 * section's shape, the flag is read every HORIZON_CS_WAIT_SLICE_NS: given
 * and not followed by an alert, the wait returns as a spurious wake, which
 * wait_semaphore takes as one (it loops and takes the flag). A flag still 0
 * leaves the wait as it was. Only a wait of 5, 60 or 300 s is looked at:
 * RtlpWaitForCriticalSection's, no other caller of Wine's uses them. */
#define HORIZON_CS_WAIT_SLICE_NS   50000000LL   /* 50 ms */
#define HORIZON_CS_WAIT_SEARCH     0x400        /* bytes each side of the wait's time */
#define HORIZON_CS_WAIT_TICKS_SEC  10000000LL   /* 100 ns units */

/* Guest memory as the waiter's ntdll sees it: addresses are the program's,
 * the reader maps them (a fixed-low game's window) and says what it cannot
 * read. */
struct horizon_cs_wait_memory
{
    int      (*readable)( uint64_t address, uint64_t size );
    uint32_t (*read32)( uint64_t address );
    uint64_t (*read64)( uint64_t address );
};

struct horizon_cs_wait_look
{
    int on;                 /* sliced: the switch, a section's time, no address */
    int looked;             /* the search was made */
    int found;              /* entry and section found */
    unsigned int pointer;   /* 4: a 32-bit ntdll's, 8: a 64-bit one's */
    uint64_t time;          /* the wait's time, where the waiter keeps it */
    uint64_t entry;         /* its struct futex_entry */
    uint64_t crit;          /* the RTL_CRITICAL_SECTION */
    uint32_t tid;
    int wow64;
    unsigned int alerts;    /* the thread's alert count when the wait began */
    long long seconds;      /* the wait asked for; 0: no section's wait */
    unsigned long long start; /* when it began, in 100 ns */
};

struct horizon_cs_wait_state
{
    uint32_t flag;          /* LockSemaphore, as 32 bits */
    int32_t lock_count;
    int32_t recursion;
    uint64_t owner;
    int queued;             /* the entry still names the flag: no waker took it out */
    int linked;             /* its neighbours still point at it */
};

/* A relative time of 5, 60 or 300 s: RtlpWaitForCriticalSection's first
 * wait, its later ones and those under relay tracing. Seconds, or 0. */
static inline long long horizon_cs_wait_seconds( long long relative )
{
    if (relative == -5 * HORIZON_CS_WAIT_TICKS_SEC) return 5;
    if (relative == -60 * HORIZON_CS_WAIT_TICKS_SEC) return 60;
    if (relative == -300 * HORIZON_CS_WAIT_TICKS_SEC) return 300;
    return 0;
}

/* Offsets in RTL_CRITICAL_SECTION by pointer size: DebugInfo, LockCount,
 * RecursionCount, OwningThread, LockSemaphore, SpinCount. */
static inline uint64_t horizon_cs_wait_flag_offset( unsigned int pointer ) { return 2 * pointer + 8; }

static inline uint64_t horizon_cs_wait_word( const struct horizon_cs_wait_memory *mem, uint64_t address,
                                             unsigned int pointer )
{
    return pointer == 4 ? mem->read32( address ) : mem->read64( address );
}

/* Whether entry, of the given pointer size and thread, is a queued
 * futex_entry of a critical section's flag; its section in *crit. */
static inline int horizon_cs_wait_entry( const struct horizon_cs_wait_memory *mem, uint64_t entry,
                                         unsigned int pointer, uint32_t tid, uint64_t *crit )
{
    uint64_t next, prev, flag, section, debug, all = pointer == 4 ? 0xffffffffull : ~0ull;
    uint32_t value;

    if (mem->read32( entry + 3 * pointer ) != tid) return 0;
    next = horizon_cs_wait_word( mem, entry, pointer );
    prev = horizon_cs_wait_word( mem, entry + pointer, pointer );
    flag = horizon_cs_wait_word( mem, entry + 2 * pointer, pointer );
    if (!next || !prev || (next | prev) % pointer || !flag || flag % 4 || flag < horizon_cs_wait_flag_offset( pointer ))
        return 0;
    /* Its own list: the queue's head or another waiter on each side. */
    if (!mem->readable( next, 2 * pointer ) || horizon_cs_wait_word( mem, next + pointer, pointer ) != entry) return 0;
    if (!mem->readable( prev, pointer ) || horizon_cs_wait_word( mem, prev, pointer ) != entry) return 0;
    section = flag - horizon_cs_wait_flag_offset( pointer );
    if (!mem->readable( section, horizon_cs_wait_flag_offset( pointer ) + pointer )) return 0;
    /* A section's flag is 0 or 1; a handle there would be waited for in
     * NtWaitForSingleObject, not here. The waiter is counted in LockCount. */
    value = mem->read32( flag );
    if (value > 1 || (pointer == 8 && mem->read32( flag + 4 ))) return 0;
    if ((int32_t)mem->read32( section + pointer ) < 0) return 0;
    /* DebugInfo: none, Wine's marker for none, or one that names it. */
    debug = horizon_cs_wait_word( mem, section, pointer );
    if (debug && debug != all &&
        (debug % pointer || !mem->readable( debug, 2 * pointer ) ||
         horizon_cs_wait_word( mem, debug + pointer, pointer ) != section))
        return 0;
    *crit = section;
    return 1;
}

/* The words from lo to hi, or the largest part around the time that can be
 * read: the stack may end within the reach. */
static inline int horizon_cs_wait_span( const struct horizon_cs_wait_memory *mem, uint64_t time, uint64_t *lo,
                                        uint64_t *hi )
{
    uint64_t page = time & ~0xfffull;

    if (mem->readable( *lo, *hi - *lo )) return 1;
    if (page > *lo && mem->readable( page, *hi - page )) { *lo = page; return 1; }
    if (page + 0x1000 < *hi && mem->readable( *lo, page + 0x1000 - *lo )) { *hi = page + 0x1000; return 1; }
    if (page < *lo || page + 0x1000 > *hi || !mem->readable( page, 0x1000 )) return 0;
    *lo = page;
    *hi = page + 0x1000;
    return 1;
}

/* Finds the waiter's entry near its time: a 32-bit ntdll's first in a WoW64
 * thread, a 64-bit one's otherwise or after it. */
static inline int horizon_cs_wait_find( const struct horizon_cs_wait_memory *mem, struct horizon_cs_wait_look *look )
{
    static const unsigned int sizes[2] = { 4, 8 };
    unsigned int s, pointer;
    uint64_t lo, hi, at, crit;

    look->looked = 1;
    look->found = 0;
    for (s = look->wow64 && look->time < 0x100000000ull ? 0 : 1; s < 2; s++)
    {
        pointer = sizes[s];
        if (look->time % pointer) continue;
        lo = look->time > HORIZON_CS_WAIT_SEARCH ? look->time - HORIZON_CS_WAIT_SEARCH : 0;
        hi = look->time + HORIZON_CS_WAIT_SEARCH;
        if (!lo || !horizon_cs_wait_span( mem, look->time, &lo, &hi )) continue;
        for (at = lo; at + 4 * pointer <= hi; at += pointer)
        {
            /* The time itself, eight bytes, is no entry. */
            if (at + 4 * pointer > look->time && at < look->time + 8) continue;
            if (!horizon_cs_wait_entry( mem, at, pointer, look->tid, &crit )) continue;
            look->pointer = pointer;
            look->entry = at;
            look->crit = crit;
            look->found = 1;
            return 1;
        }
    }
    return 0;
}

static inline void horizon_cs_wait_read( const struct horizon_cs_wait_memory *mem,
                                         const struct horizon_cs_wait_look *look, struct horizon_cs_wait_state *state )
{
    unsigned int p = look->pointer;
    uint64_t flag = look->crit + horizon_cs_wait_flag_offset( p ), next, prev;

    state->flag = mem->read32( flag );
    state->lock_count = (int32_t)mem->read32( look->crit + p );
    state->recursion = (int32_t)mem->read32( look->crit + p + 4 );
    state->owner = horizon_cs_wait_word( mem, look->crit + p + 8, p );
    state->queued = horizon_cs_wait_word( mem, look->entry + 2 * p, p ) == flag;
    next = horizon_cs_wait_word( mem, look->entry, p );
    prev = horizon_cs_wait_word( mem, look->entry + p, p );
    state->linked = next && prev && !(next % p) && !(prev % p) && mem->readable( next, 2 * p ) &&
                    mem->readable( prev, p ) && horizon_cs_wait_word( mem, next + p, p ) == look->entry &&
                    horizon_cs_wait_word( mem, prev, p ) == look->entry;
}

/* How long to sleep now, in 100 ns, of what is left. */
static inline long long horizon_cs_wait_slice( const struct horizon_cs_wait_look *look, long long left )
{
    return look->on && left > HORIZON_CS_WAIT_SLICE_NS / 100 ? HORIZON_CS_WAIT_SLICE_NS / 100 : left;
}

enum horizon_cs_wait_end
{
    HORIZON_CS_WAIT_GIVEN,     /* the flag was given and no alert came: woken by the look */
    HORIZON_CS_WAIT_TIMED_OUT, /* the whole wait, ntdll's ERR follows */
};

/* The [CSWAIT] line: what the section, the entry and the alerts said. */
static inline int horizon_cs_wait_format( char *line, size_t size, enum horizon_cs_wait_end end,
                                          const struct horizon_cs_wait_look *look,
                                          const struct horizon_cs_wait_state *state, unsigned int number,
                                          unsigned long long waited_ms, unsigned int alerts, const char *switch_note )
{
    char section[48];

    if (look->found)
        snprintf( section, sizeof(section), "section %0*llX", look->pointer == 4 ? 8 : 16,
                  (unsigned long long)look->crit );
    else
        snprintf( section, sizeof(section), "a section's wait (not found on the stack)" );
    if (!look->found)
        return snprintf( line, size, "[CSWAIT] #%u tid=%04x %s: the %lld s wait timed out after %llu ms; %u alerts "
                         "to the thread during it; %s", number, look->tid, section, look->seconds, waited_ms, alerts,
                         switch_note );
    return snprintf( line, size, "[CSWAIT] #%u tid=%04x %s: %s after %llu ms: LockSemaphore=%u LockCount=%d "
                     "RecursionCount=%d OwningThread=%04llx; the wait's entry %s, %s; %u alerts to the thread during "
                     "the wait; %s", number, look->tid, section,
                     end == HORIZON_CS_WAIT_GIVEN ? "given and no wake came, woken by the look"
                                                  : "the wait timed out",
                     waited_ms, state->flag, state->lock_count, state->recursion, (unsigned long long)state->owner,
                     state->queued ? "still queued (no waker took it out)" : "taken out by a waker",
                     state->linked ? "its list intact" : "its list not pointing at it", alerts, switch_note );
}

/* Said lines: every one of the first 16, then the 32nd, 64th... */
static inline int horizon_cs_wait_said( unsigned int number )
{
    return number <= 16 || !(number & (number - 1));
}

#endif  /* __WINE_NTDLL_UNIX_HORIZON_CS_WAIT_H */
