/*
 * HEAPTRAP's counters (dlls/ntdll/heap.c), kept by the fork's ntdll.dll and
 * read by the runtime.
 *
 * Four logs of Mewgenics with the fork's ntdll.dll have no HEAPTRAP
 * line at all, not even the one its first free says, while lines the same
 * ntdll.dll writes from its loader ([NXLDR]) are there
 * A line said once, by the first free of the
 * process, cannot tell whether the traps ran, so their counts live here as
 * well: the ntdll.dll exports this (wine_nx_heap_traps), the runtime finds it
 * when it maps that ntdll.dll (loader.c, wine_nx_prepare_arm64ec_ntdll) and
 * writes it as a [HEAPTRAP] line every ten seconds and when the program ends,
 * with no part of the line's way through the ntdll.dll's debug channels.
 *
 * The counts are bumped without a lock where a free or an allocation goes by:
 * one lost now and then only makes them a little low. The layout is the
 * same for the ARM64EC ntdll.dll and the runtime: 32-bit counts and one
 * pointer, all of them aligned.
 */

#ifndef __WINE_HORIZON_HEAP_TRAPS_H
#define __WINE_HORIZON_HEAP_TRAPS_H

#include <stdio.h>

#define HEAP_TRAPS_VERSION 1
#define HEAP_TRAPS_REASONS 8

struct heap_traps
{
    unsigned int version;          /* HEAP_TRAPS_VERSION */
    unsigned int frees;            /* RtlFreeHeap with a pointer */
    unsigned int large_frees;      /* of them, of a large block */
    unsigned int ring_frees;       /* put into the ring (the free check) */
    unsigned int lfh_frees;        /* to the LFH */
    unsigned int list_frees;       /* to the free lists */
    unsigned int looked;           /* frees whose callers were looked at */
    unsigned int game_ret1;        /* of them from the game's image, a caller's caller (x64 through a thunk) */
    unsigned int game_ret0;        /* of them from the game's image, the caller */
    unsigned int first_game;       /* the first such caller, its offset in the image + 1 */
    unsigned int ring_checked;     /* blocks looked at as they left the ring */
    unsigned int tail_checked;     /* tails looked at (the tail check) */
    unsigned int lfh_free_checked; /* group blocks looked at before their free */
    unsigned int lfh_take_checked; /* group blocks looked at before they were handed out */
    unsigned int unlink_checked;   /* free blocks looked at before they left their list */
    unsigned int said[HEAP_TRAPS_REASONS]; /* traps fired, by reason (enum heap_trap) */
    unsigned int lines;            /* HEAPTRAP lines written */
    unsigned int heap_flags;       /* the process heap's flags */
    unsigned int pad;
    const volatile unsigned char *channel; /* the heap channel's flags: 0xff not looked at yet, 0x02 err */
};

/* The [HEAPTRAP] line for the counts as they are; its length, 0 when there
 * is nothing to say. */
static inline int heap_traps_format( const struct heap_traps *traps, char *line, unsigned int size )
{
    static const char *const names[HEAP_TRAPS_REASONS] =
    {
        "double-free", "bad-pointer", "uaf-write", "tail", "lfh-not-free", "lfh-bit", "lfh-foreign", "unlink"
    };
    unsigned int i, fired = 0, channel;
    int len;

    if (!traps || traps->version != HEAP_TRAPS_VERSION) return 0;
    for (i = 0; i < HEAP_TRAPS_REASONS; i++) fired += __atomic_load_n( &traps->said[i], __ATOMIC_RELAXED );
    channel = traps->channel ? *traps->channel : 0x100;
    len = snprintf( line, size, "[HEAPTRAP] frees=%u (large=%u ring=%u lfh=%u lists=%u) looked=%u game=%u+%u",
                    __atomic_load_n( &traps->frees, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->large_frees, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->ring_frees, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->lfh_frees, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->list_frees, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->looked, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->game_ret1, __ATOMIC_RELAXED ),
                    __atomic_load_n( &traps->game_ret0, __ATOMIC_RELAXED ) );
    if (len < 0 || (unsigned int)len >= size) return len < 0 ? 0 : (int)size - 1;
    if (traps->first_game)
        len += snprintf( line + len, size - len, " (first exe+%#x)", traps->first_game - 1 );
    if ((unsigned int)len >= size) return size - 1;
    len += snprintf( line + len, size - len, " checked: ring=%u tail=%u lfh_free=%u lfh_take=%u unlink=%u; fired=%u",
                     __atomic_load_n( &traps->ring_checked, __ATOMIC_RELAXED ),
                     __atomic_load_n( &traps->tail_checked, __ATOMIC_RELAXED ),
                     __atomic_load_n( &traps->lfh_free_checked, __ATOMIC_RELAXED ),
                     __atomic_load_n( &traps->lfh_take_checked, __ATOMIC_RELAXED ),
                     __atomic_load_n( &traps->unlink_checked, __ATOMIC_RELAXED ), fired );
    for (i = 0; i < HEAP_TRAPS_REASONS && (unsigned int)len < size; i++)
    {
        unsigned int count = __atomic_load_n( &traps->said[i], __ATOMIC_RELAXED );

        if (count) len += snprintf( line + len, size - len, " %s=%u", names[i], count );
    }
    if ((unsigned int)len >= size) return size - 1;
    len += snprintf( line + len, size - len, "; lines=%u; process heap flags=%#x; heap channel=%#x",
                     __atomic_load_n( &traps->lines, __ATOMIC_RELAXED ), traps->heap_flags, channel );
    return (unsigned int)len >= size ? (int)size - 1 : len;
}

#endif /* __WINE_HORIZON_HEAP_TRAPS_H */
