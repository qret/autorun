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
 *
 * Version 2 adds the owners' counts at the end (heap.c, HEAPTRAP
 * owners: who allocated and grew each block of the process heap), and the
 * blocks and searches the traps left alone rather than write through a bad
 * link. A version 1 ntdll.dll's counts are said as before.
 *
 * Version 3 adds HEAPTRAP xmm6's counts at the end (heap.c: the game's
 * reallocations that did not grow or asked for past 256 MB, with the x64
 * caller's xmm6 as its entry thunk kept it). Versions 1 and 2 are said as
 * before.
 */

#ifndef __WINE_HORIZON_HEAP_TRAPS_H
#define __WINE_HORIZON_HEAP_TRAPS_H

#include <stdio.h>

#define HEAP_TRAPS_VERSION 3
#define HEAP_TRAPS_REASONS 8
#define HEAP_TRAPS_SITE_DEPTH 3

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
    /* version 2 */
    unsigned int leaked;           /* blocks left unfreed: a neighbour to merge with had bad links */
    unsigned int lists_cut;        /* free list searches stopped at an entry with bad links */
    unsigned int owners;           /* blocks of the process heap given an owner record (the heap flags) */
    unsigned int owners_lost;      /* records of blocks in use given up for newer ones, their set full */
    unsigned int owners_again;     /* blocks handed out while their record said in use */
    unsigned int sites;            /* the game's call sites seen */
    unsigned int cross;            /* reallocations of an array by another thread than its last */
    unsigned int cross_most;       /* the most of them at one site */
    unsigned int cross_site[HEAP_TRAPS_SITE_DEPTH]; /* that site: the game's return addresses, offsets + 1 */
    unsigned int threads_most;     /* the most threads that reallocated arrays at one site */
    unsigned int threads_site[HEAP_TRAPS_SITE_DEPTH]; /* that site */
    /* version 3 */
    unsigned int xmm6_seen;        /* the game's reallocs to no more than the block held, or past 256 MB */
    unsigned int xmm6_framed;      /* of them said with the entry thunk's q6 (the others: no thunk below) */
    unsigned int xmm6_sites;       /* the game's sites in HEAPTRAP xmm6's table */
};

/* A site as the game's return addresses, its own first: exe+0x..<exe+0x... */
static inline int heap_traps_site( const unsigned int *site, char *out, unsigned int size )
{
    unsigned int i;
    int len = 0;

    if (size) *out = 0;
    for (i = 0; i < HEAP_TRAPS_SITE_DEPTH && site[i] && (unsigned int)len < size; i++)
        len += snprintf( out + len, size - len, "%sexe+%#x", i ? "<" : "", site[i] - 1 );
    if (!len && size) len = snprintf( out, size, "-" );
    if ((unsigned int)len >= size) len = size ? (int)size - 1 : 0;
    return len;
}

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

    if (!traps || !traps->version || traps->version > HEAP_TRAPS_VERSION) return 0;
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
    if ((unsigned int)len >= size || traps->version < 2) return (unsigned int)len >= size ? (int)size - 1 : len;
    {
        char cross[64], threads[64];

        heap_traps_site( traps->cross_site, cross, sizeof(cross) );
        heap_traps_site( traps->threads_site, threads, sizeof(threads) );
        len += snprintf( line + len, size - len, "; left alone: leaked=%u lists_cut=%u; owners=%u (lost=%u again=%u "
                         "sites=%u); cross-thread reallocs=%u, most %u at %s; most threads reallocating at one "
                         "site %u at %s",
                         __atomic_load_n( &traps->leaked, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->lists_cut, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->owners, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->owners_lost, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->owners_again, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->sites, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->cross, __ATOMIC_RELAXED ),
                         __atomic_load_n( &traps->cross_most, __ATOMIC_RELAXED ), cross,
                         __atomic_load_n( &traps->threads_most, __ATOMIC_RELAXED ), threads );
    }
    if ((unsigned int)len >= size || traps->version < 3) return (unsigned int)len >= size ? (int)size - 1 : len;
    len += snprintf( line + len, size - len, "; xmm6: seen=%u framed=%u sites=%u",
                     __atomic_load_n( &traps->xmm6_seen, __ATOMIC_RELAXED ),
                     __atomic_load_n( &traps->xmm6_framed, __ATOMIC_RELAXED ),
                     __atomic_load_n( &traps->xmm6_sites, __ATOMIC_RELAXED ) );
    return (unsigned int)len >= size ? (int)size - 1 : len;
}

#endif /* __WINE_HORIZON_HEAP_TRAPS_H */
