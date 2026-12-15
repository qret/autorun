/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Compressed memory: the program's own memory it has not touched for a while,
 * kept compressed when memory runs short and unpacked when it is touched
 * again. Nothing is written to the card.
 *
 * Windows, macOS, Android and Linux (zram, zswap) all do this. Horizon does
 * not, and has no page cache either: a game that holds what it loaded as it
 * was loaded, as Mewgenics holds 3.4 GB of uncompressed sprite sheets of
 * which 1.5 % are touched in half a minute, simply runs out. Such memory
 * compresses 4.5 to 10 times with zstd at level 1 in 64 KB pieces.
 *
 * Neither the processor nor the kernel can tell what was touched: the
 * Cortex-A57 has no hardware access flag, and Mesosphere sets the flag on
 * every entry it makes. So a chunk is first taken out of the address space
 * with its pages kept (a probe, as VAX BSD did without reference bits and
 * Windows trims a working set): touched, it is mapped back as it was, which
 * costs one exception and no unpacking, and is hot for a while; untouched
 * for CM_PROBE_AGE_NS, it is compressed. Chunks that repeat one word, zeros
 * most of all, keep no data; a chunk that compresses worse than
 * CM_STORED_MAX stays as it was and is not tried again for a while (zram's
 * "huge" pages): long without pressure, briefly with it, and no longer once
 * its memory is freed or allocated again.
 *
 * Unlike file pages there is no second copy anywhere: what is lost here is
 * the program's memory. Every chunk keeps its XXH64 and is checked as it is
 * unpacked. Compressed bytes live in segments of CM_SEGMENT, appended in
 * CM_SLOT steps and copied together when less than half of one is still in
 * use (XNU's c_segments). A spare segment is always kept: a chunk is taken
 * only if it has somewhere to go.
 *
 * The store records and decides; the caller (horizon.c) unmaps, frees and
 * maps, and compresses through cm_pack's compressor, outside its locks when
 * it can. It serialises every call with one lock. What is compressed outside
 * the lock is a copy made under it (cm_job_take): a probed chunk's pages are
 * nobody's only until a touch maps them back, and then the kernel takes them
 * from everyone but the alias (Mesosphere's MapCodeMemory, Perm_None).
 */
#ifndef HORIZON_CMEM_H
#define HORIZON_CMEM_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "wine/list.h"
#include "wine/rbtree.h"
#include "horizon_file_pages.h"   /* fp_xxh64 */

#define CM_CHUNK                ((size_t)64 * 1024)   /* the unit taken out and brought back: one exception */
#define CM_PAGE                 ((size_t)4096)
#define CM_CHUNK_PAGES          16
#define CM_ALL_PAGES            0xffffu
#define CM_STORED_MAX           ((size_t)48 * 1024)   /* compressed worse than this: kept as it is */
#define CM_SEGMENT              ((size_t)2 * 1048576) /* one arena of the page pool */
#define CM_SLOT                 64
#define CM_MAX_SEGMENTS         2048                  /* 4 GB of compressed bytes */
#define CM_COMPACT_LIVE_SHORT   (CM_SEGMENT * 3 / 4)  /* short of memory, segments this full are copied together too */
#define CM_SECOND_NS            UINT64_C(1000000000)
#define CM_PROBE_AGE_NS         (UINT64_C(5) * CM_SECOND_NS)   /* untouched this long after a probe: cold */
#define CM_DIRECT_AGE_NS        (UINT64_C(1) * CM_SECOND_NS)   /* below CM_DIRECT_BELOW, by age alone */
#define CM_PACK_RUSH_NS         (CM_SECOND_NS / 4)             /* untouched this long after a probe, in a rush */
#define CM_HOT_NS               (UINT64_C(60) * CM_SECOND_NS)  /* touched: left alone this long ... */
#define CM_HOT_RUSH_NS          (UINT64_C(5) * CM_SECOND_NS)   /* ... this long in a rush */
#define CM_REGION_PAUSE_RUSH_NS (UINT64_C(5) * CM_SECOND_NS)   /* a region touched often, in a rush */
#define CM_RUSH_U               0.5                            /* the store is in a rush from this pressure */
/* A packed chunk is packed again at the full level (cm_repack_take) only once
 * it has stayed packed this long: an early helper packed 36,000 chunks again on
 * Mewgenics' level for 128 MB, most of them unpacked again soon after. */
#define CM_REPACK_AGE_NS        (UINT64_C(30) * CM_SECOND_NS)
#define CM_INCOMPRESSIBLE_NS    (UINT64_C(300) * CM_SECOND_NS)   /* not compressed, without pressure */
/* ... and with it (cm_pace's u above 0). On a loading screen what is read raw
 * is decoded and freed within seconds, and pictures take its place: an early build left
 * such memory alone for 300 s and ran out. */
#define CM_INCOMPRESSIBLE_SHORT_NS (UINT64_C(10) * CM_SECOND_NS)
/* Soft faults this many in a window make a 2 MB region skipped, for a pause
 * that doubles each time (DAMON adjusts its regions by what it sees). */
#define CM_REGION_SHIFT         21
#define CM_REGIONS              1024
#define CM_REGION_FAULTS        8
#define CM_REGION_WINDOW_NS     (UINT64_C(10) * CM_SECOND_NS)
#define CM_REGION_PAUSE_NS      (UINT64_C(30) * CM_SECOND_NS)
#define CM_REGION_PAUSE_MAX_NS  (UINT64_C(480) * CM_SECOND_NS)
/* So many chunks in a row of a region kept as they are leave it alone as
 * long as such a chunk (btrfs marks a file it could not compress so). */
#define CM_REGION_INCOMPRESSIBLE 8
/* Tried first: 1 KB from four places. Not packed to 3/4 of it, the chunk is
 * taken for incompressible without compressing it whole (btrfs's heuristic). */
#define CM_SAMPLE               ((size_t)4096)
#define CM_ENTROPY_RAW          6.5f                  /* bits a byte of the sample: raw from here (cm_entropy_raw) */
/* Unpacking faster than this for CM_THRASH_SECONDS seconds in a row stops
 * compression and probes for CM_THRASH_PAUSE_NS: the game's working set does
 * not fit, and it is better off running short as before than crawling. */
#define CM_THRASH_BYTES         (UINT64_C(8) << 20)
#define CM_THRASH_SECONDS       3
#define CM_THRASH_PAUSE_NS      (UINT64_C(30) * CM_SECOND_NS)

enum cm_state
{
    CM_PROBED = 1,   /* taken out to see whether it is used; its pages in its backing */
    CM_PACKING,      /* being compressed, outside the caller's lock */
    CM_STORED,       /* compressed into a segment; its pages given back */
    CM_SAME,         /* one word repeated: no data at all */
    CM_KEEP,         /* left alone until since_ns: touched, or incompressible */
};

/* One 64 KB chunk, by its address. out says which of its pages are still
 * given up: a range brought back in part (a protection change split it) or
 * freed in part leaves the rest. */
struct cm_chunk
{
    struct rb_entry entry;
    struct list link;           /* PROBED, PACKING: the probe line, oldest first; STORED: its segment's */
    uintptr_t addr;
    uint64_t check;             /* STORED: XXH64 of the chunk; SAME: the word */
    uint64_t since_ns;          /* PROBED, STORED, SAME: since when; KEEP: until when, or since when if raw */
    uint32_t offset, length;    /* STORED: where in its segment */
    uint32_t attempt;           /* PACKING: which, so a result of an earlier one is not taken */
    uint16_t segment;
    uint16_t out;
    uint8_t state;
    uint8_t raw;                /* KEEP: for not compressing, left alone for the store's hold_ns */
    uint8_t fast;               /* STORED: packed at the fast level, to pack again when idle (cm_repack_take) */
    uint8_t restored;           /* KEEP: unpacked for the program, not just touched on a probe (cm_keep_over) */
};

struct cm_segment
{
    unsigned char *base;
    uint32_t used, live;
    struct list chunks;
};

/* The segments' memory: whole arenas of the page pool (horizon.c). */
struct cm_segment_ops
{
    void *(*alloc)( void *ctx );
    void (*free)( void *ctx, void *segment );
};

/* Compresses size bytes of src into at most capacity bytes of dst; returns the
 * length, or 0 when it does not fit or fails. */
typedef size_t (*cm_compress_fn)( void *ctx, void *dst, size_t capacity, const void *src, size_t size );
/* Unpacks length bytes of src into exactly size bytes of dst; 0 on success. */
typedef int (*cm_decompress_fn)( void *ctx, void *dst, size_t size, const void *src, size_t length );

struct cm_stats
{
    unsigned long long probed, soft_faults, packed, packed_bytes, stored_bytes_total, same, incompressible;
    unsigned long long raced, no_room, restores, restore_bytes, mismatch, thrash, compacted_bytes;
    unsigned long long forgotten, sampled_out;
    unsigned long long presampled;                 /* found not to compress before taking out, left mapped */
    unsigned long long unheld_new, unheld_freed;   /* raw chunks let go: allocated again, freed */
    unsigned long long unheld_regions;             /* regions let go so */
    unsigned long long repacked, repack_saved, repack_raced;   /* packed again at the full level (cm_repack_put) */
    unsigned long long shifts, shifted_bytes;      /* segments moved down in place (cm_shift_segment) */
    /* 2 MB windows that could go whole (cm_window_plan): taken whole, taken in
     * part, passed over to keep them whole */
    unsigned long long windows_whole, windows_part, windows_skipped;
};

struct cm_region
{
    uintptr_t key;
    uint64_t window_ns, until_ns, pause_ns;
    unsigned int faults;
    unsigned int incompressible;   /* in a row: at CM_REGION_INCOMPRESSIBLE the region is left alone */
    uint64_t raw_ns;               /* left alone since then for not compressing, or 0 */
};

struct cm_store
{
    struct rb_tree chunks;
    struct list probed;
    struct list spare_records;
    struct cm_segment segments[CM_MAX_SEGMENTS];
    unsigned int segment_count;      /* slots used, some empty */
    int open;                        /* the segment appended to, or -1 */
    void *spare;                     /* the next segment, held ahead */
    const struct cm_segment_ops *ops;
    void *ctx;
    uint32_t attempts;
    struct cm_region regions[CM_REGIONS];
    uint64_t thrash_second, thrash_bytes, thrash_until_ns;
    unsigned int thrash_seconds;
    size_t probed_bytes;             /* taken out by probes now */
    size_t out_bytes;                /* compressed or same now, as the program sees them */
    size_t stored_bytes;             /* compressed bytes in segments, live */
    size_t segment_bytes;            /* segments held, spare included */
    unsigned int records;
    unsigned int spare_count;        /* records held ahead (cm_reserve_records) */
    unsigned int raw_chunks;         /* chunks left alone for not compressing */
    uint64_t hold_ns;                /* for how long, now: CM_INCOMPRESSIBLE_NS or the short one (cm_pace) */
    int rush;                        /* memory about to run short (cm_pace): what was touched is left alone briefly */
    int acute;                       /* memory running out now: what was unpacked may go again too (cm_keep_over) */
    int no_shift;                    /* never move a segment down in place (cm_shift_segment): a switch */
    int windows;                     /* 2 MB windows whole first (cm_window_plan): a switch */
    int window_part;                 /* this sweep of the probe takes windows in part too */
    struct cm_stats st;
};

static int cm_chunk_compare( const void *key, const struct rb_entry *entry )
{
    uintptr_t addr = *(const uintptr_t *)key;
    const struct cm_chunk *chunk = RB_ENTRY_VALUE( entry, const struct cm_chunk, entry );
    return addr < chunk->addr ? -1 : addr > chunk->addr ? 1 : 0;
}

static inline void cm_store_init( struct cm_store *store, const struct cm_segment_ops *ops, void *ctx )
{
    memset( store, 0, sizeof(*store) );
    rb_init( &store->chunks, cm_chunk_compare );
    list_init( &store->probed );
    list_init( &store->spare_records );
    store->open = -1;
    store->ops = ops;
    store->ctx = ctx;
    store->hold_ns = CM_INCOMPRESSIBLE_NS;
}

static inline uintptr_t cm_chunk_addr( uintptr_t addr ) { return addr & ~(uintptr_t)(CM_CHUNK - 1); }
static inline uint32_t cm_slot( size_t length ) { return (uint32_t)((length + CM_SLOT - 1) & ~(size_t)(CM_SLOT - 1)); }

/* The pages of [addr, addr + size) inside the chunk at chunk, as bits. */
static inline uint16_t cm_pages( uintptr_t chunk, uintptr_t addr, size_t size )
{
    uintptr_t start = addr > chunk ? addr : chunk, end = addr + size;
    unsigned int first, last;
    uint16_t mask = 0;

    if (end > chunk + CM_CHUNK) end = chunk + CM_CHUNK;
    if (end <= start) return 0;
    first = (unsigned int)((start - chunk) / CM_PAGE);
    last = (unsigned int)((end - chunk + CM_PAGE - 1) / CM_PAGE);
    while (first < last) mask |= (uint16_t)(1u << first++);
    return mask;
}

static inline struct cm_chunk *cm_find( const struct cm_store *store, uintptr_t addr )
{
    struct rb_entry *entry;
    uintptr_t key = cm_chunk_addr( addr );

    entry = rb_get( &store->chunks, &key );
    return entry ? RB_ENTRY_VALUE( entry, struct cm_chunk, entry ) : NULL;
}

static inline struct cm_chunk *cm_record( struct cm_store *store, uintptr_t addr )
{
    struct cm_chunk *chunk;

    if (!list_empty( &store->spare_records ))
    {
        chunk = LIST_ENTRY( list_head( &store->spare_records ), struct cm_chunk, link );
        list_remove( &chunk->link );
        store->spare_count--;
    }
    else if (!(chunk = malloc( sizeof(*chunk) ))) return NULL;
    memset( chunk, 0, sizeof(*chunk) );
    chunk->addr = addr;
    list_init( &chunk->link );
    rb_put( &store->chunks, &chunk->addr, &chunk->entry );
    store->records++;
    return chunk;
}

/* Records go to a list of their own, never back to malloc: the fault path
 * frees them, and the faulting thread may hold the heap's lock. */
static inline void cm_record_free( struct cm_store *store, struct cm_chunk *chunk )
{
    if (chunk->state == CM_KEEP && chunk->raw) store->raw_chunks--;
    rb_remove( &store->chunks, &chunk->entry );
    list_remove( &chunk->link );
    list_add_head( &store->spare_records, &chunk->link );
    store->spare_count++;
    store->records--;
}

/* count records held ahead, so that recording them cannot fail later: a
 * probe has them before the kernel takes its range away. 0, or -1 with no
 * memory for them. */
static inline int cm_reserve_records( struct cm_store *store, unsigned int count )
{
    while (store->spare_count < count)
    {
        struct cm_chunk *chunk = malloc( sizeof(*chunk) );

        if (!chunk) return -1;
        list_add_head( &store->spare_records, &chunk->link );
        store->spare_count++;
    }
    return 0;
}

static inline void cm_segment_release( struct cm_store *store, unsigned int index )
{
    struct cm_segment *seg = &store->segments[index];

    if (!store->spare) store->spare = seg->base;
    else
    {
        store->ops->free( store->ctx, seg->base );
        store->segment_bytes -= CM_SEGMENT;
    }
    memset( seg, 0, sizeof(*seg) );
    if ((int)index == store->open) store->open = -1;
    while (store->segment_count && !store->segments[store->segment_count - 1].base) store->segment_count--;
}

/* The compressed bytes of a chunk go; its segment with them once nothing in
 * it is live, unless it is the one being appended to. */
static inline void cm_drop_data( struct cm_store *store, struct cm_chunk *chunk )
{
    struct cm_segment *seg;

    if (chunk->state != CM_STORED) return;
    seg = &store->segments[chunk->segment];
    seg->live -= cm_slot( chunk->length );
    store->stored_bytes -= chunk->length;
    list_remove( &chunk->link );
    list_init( &chunk->link );
    if (!seg->live && (int)chunk->segment != store->open) cm_segment_release( store, chunk->segment );
}

/* Somewhere for length bytes: the open segment, or a new one -- the spare
 * first. 0 and the place, or -1 when there is no room. */
static inline int cm_place( struct cm_store *store, size_t length, uint16_t *segment, uint32_t *offset )
{
    uint32_t slot = cm_slot( length );
    struct cm_segment *seg;
    unsigned int i;

    if (store->open >= 0 && store->segments[store->open].used + slot <= CM_SEGMENT) seg = &store->segments[store->open];
    else
    {
        void *base = store->spare;

        if (store->open >= 0 && !store->segments[store->open].live) cm_segment_release( store, store->open );
        for (i = 0; i < CM_MAX_SEGMENTS && store->segments[i].base; i++) {}
        if (i == CM_MAX_SEGMENTS) return -1;
        if (base) store->spare = NULL;
        else if ((base = store->ops->alloc( store->ctx ))) store->segment_bytes += CM_SEGMENT;
        else return -1;
        seg = &store->segments[i];
        seg->base = base;
        seg->used = seg->live = 0;
        list_init( &seg->chunks );
        store->open = (int)i;
        if (i >= store->segment_count) store->segment_count = i + 1;
    }
    *segment = (uint16_t)(seg - store->segments);
    *offset = seg->used;
    seg->used += slot;
    seg->live += slot;
    return 0;
}

/* Whether a chunk can be taken now: room for its bytes is held already. */
static inline int cm_can_accept( const struct cm_store *store )
{
    return store->spare || (store->open >= 0 && store->segments[store->open].used + CM_STORED_MAX <= CM_SEGMENT);
}

/* The spare taken, a new one is had outside the fault path. */
static inline int cm_refill_spare( struct cm_store *store )
{
    if (store->spare) return 0;
    if (!(store->spare = store->ops->alloc( store->ctx ))) return -1;
    store->segment_bytes += CM_SEGMENT;
    return 0;
}

/* ---- the program's side: probes, soft faults, thrash ---- */

static inline unsigned int cm_region_slot( uintptr_t key )
{
    return (unsigned int)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 54 & (CM_REGIONS - 1));
}

static inline struct cm_region *cm_region_of( struct cm_store *store, uintptr_t addr )
{
    uintptr_t key = (addr >> CM_REGION_SHIFT) + 1;
    struct cm_region *region = &store->regions[cm_region_slot( key )];

    if (region->key != key) memset( region, 0, sizeof(*region) ), region->key = key;
    return region;
}

/* Whether what did not compress at since is left alone still: by the hold of
 * now, so that one set without pressure is cut short when pressure comes. */
static inline int cm_held( const struct cm_store *store, uint64_t since, uint64_t now )
{
    return now < since + store->hold_ns;
}

/* Whether a chunk left alone may be tried again. One touched is left alone
 * until since_ns, CM_HOT_NS after the touch; in a rush only CM_HOT_RUSH_NS
 * of that holds, those set before the rush as well. Mewgenics reads what it
 * just loaded once more, a few seconds later, and is done with it; an early build left
 * 50 to 320 MB of it alone for a minute, and regions of it for 30 s and more,
 * while the game ran out. A chunk unpacked for the program, though,
 * holds its CM_HOT_NS through a rush, short only while memory runs out now
 * (acute): an earlier build packed 13 GB of Mewgenics and unpacked 9.1 GB of it again,
 * each chunk about twice, 0.96 ms each in the game's own threads. */
static inline int cm_keep_over( const struct cm_store *store, const struct cm_chunk *chunk, uint64_t now )
{
    if (chunk->raw) return !cm_held( store, chunk->since_ns, now );
    if (store->rush && (!chunk->restored || store->acute) && now + (CM_HOT_NS - CM_HOT_RUSH_NS) >= chunk->since_ns)
        return 1;
    return now >= chunk->since_ns;
}

/* Whether a region is skipped: touched often, or it did not compress. In a
 * rush a region touched often is left alone CM_REGION_PAUSE_RUSH_NS from its
 * pause's start, however long the pause. */
static inline int cm_region_skipped( const struct cm_store *store, struct cm_region *region, uint64_t now )
{
    uint64_t until = region->until_ns;

    if (region->raw_ns && !cm_held( store, region->raw_ns, now )) region->raw_ns = 0;
    if (store->rush && region->pause_ns > CM_REGION_PAUSE_RUSH_NS && until)
        until -= region->pause_ns - CM_REGION_PAUSE_RUSH_NS;
    return now < until || region->raw_ns;
}

static inline int cm_paused( const struct cm_store *store, uint64_t now )
{
    return now < store->thrash_until_ns;
}

/* Whether the chunk at addr may be taken out now: nothing recorded of it (a
 * KEEP that ran out is forgotten here), and its region not skipped. */
static inline int cm_candidate( struct cm_store *store, uintptr_t addr, uint64_t now )
{
    struct cm_chunk *chunk = cm_find( store, addr );
    struct cm_region *region;

    if (chunk)
    {
        if (chunk->state != CM_KEEP || !cm_keep_over( store, chunk, now )) return 0;
        cm_record_free( store, chunk );
    }
    region = cm_region_of( store, addr );
    return !cm_region_skipped( store, region, now );
}

/* ---- 2 MB windows ----
 *
 * The kernel maps a 2 MB window whose program address and source are aligned
 * alike with one entry, and pays a page table, for good, on each side for
 * every window a mapping splits. A window the probe takes out
 * whole leaves a hole and an arena all given up: when all of it is packed the
 * arena goes back to the pool, or to the heap, in one piece. A window taken
 * in part splits both sides and leaves an arena in pieces, which only a
 * request of 64 KB or so can use. So whole windows go first: a window that
 * begins in a mapping, its source on a 2 MB boundary as the window is (a
 * 64-bit program's large views start on one: virtual.c, map_view), is taken
 * whole when all of it is in the mapping, its chunks all candidates and none
 * found not to compress. Any other such window -- one of them touched or
 * incompressible, or the mapping's last, which ends inside it -- is passed
 * over, and taken in part only by every other sweep of the probe
 * (window_part, cm_window_sweep_end) or when memory runs out now (acute):
 * the whole ones are not kept waiting while the budget goes to the rest. A
 * window that begins before its mapping, or with a source off the boundary,
 * is taken as before: 32-bit programs and small views are not slowed. */
#define CM_WINDOW               ((uintptr_t)2 << 20)
#define CM_WINDOW_CHUNKS        ((unsigned int)(CM_WINDOW / CM_CHUNK))

enum cm_window_plan
{
    CM_WINDOW_ANY,     /* never lines up: taken as before */
    CM_WINDOW_WHOLE,   /* all of it from its start, or nothing in a whole sweep */
    CM_WINDOW_PART,    /* lines up, cannot go whole now; this sweep takes it in part */
    CM_WINDOW_SKIP,    /* lines up, cannot go whole now; passed over */
};

/* Whether the probe may take a window that lines up in part now. */
static inline int cm_window_part_ok( const struct cm_store *store )
{
    return store->window_part || store->acute;
}

/* For the chunk at, the first candidate from where the probe is, in the
 * mapping [map_start, map_end) whose window holding at begins at source in
 * its source. */
static inline enum cm_window_plan cm_window_plan( struct cm_store *store, uintptr_t at, uintptr_t map_start,
                                                  uintptr_t map_end, uintptr_t source, uint64_t now )
{
    uintptr_t window = at & ~(CM_WINDOW - 1);
    unsigned int i;

    if (!store->windows || window < map_start || (source & (CM_WINDOW - 1))) return CM_WINDOW_ANY;
    if (at == window && map_end - window >= CM_WINDOW)
    {
        for (i = 1; i < CM_WINDOW_CHUNKS && cm_candidate( store, window + i * CM_CHUNK, now ); i++) {}
        if (i == CM_WINDOW_CHUNKS) return CM_WINDOW_WHOLE;
    }
    return cm_window_part_ok( store ) ? CM_WINDOW_PART : CM_WINDOW_SKIP;
}

/* The probe went round once: the next sweep takes windows in part if this
 * one did not, and the other way round. */
static inline void cm_window_sweep_end( struct cm_store *store )
{
    store->window_part = !store->window_part;
}

/* The caller took the chunk out (unmapped, pages kept). */
static inline struct cm_chunk *cm_probe_note( struct cm_store *store, uintptr_t addr, uint64_t now )
{
    struct cm_chunk *chunk = cm_record( store, addr );

    if (!chunk) return NULL;
    chunk->state = CM_PROBED;
    chunk->since_ns = now;
    list_add_tail( &store->probed, &chunk->link );
    store->probed_bytes += CM_CHUNK;
    store->st.probed++;
    return chunk;
}

static inline void cm_keep( struct cm_store *store, struct cm_chunk *chunk, uint64_t until )
{
    if (chunk->state == CM_KEEP && chunk->raw) store->raw_chunks--;
    chunk->raw = 0;
    if (chunk->state == CM_PROBED || chunk->state == CM_PACKING) store->probed_bytes -= CM_CHUNK;
    cm_drop_data( store, chunk );
    list_remove( &chunk->link );
    list_init( &chunk->link );
    chunk->state = CM_KEEP;
    chunk->since_ns = until;
}

/* A probed chunk was touched and mapped back as it was: hot for CM_HOT_NS,
 * and a region touched often is skipped for longer each time. */
static inline void cm_touched( struct cm_store *store, uintptr_t addr, uint64_t now )
{
    struct cm_chunk *chunk = cm_find( store, addr );
    struct cm_region *region = cm_region_of( store, addr );

    store->st.soft_faults++;
    if (chunk && (chunk->state == CM_PROBED || chunk->state == CM_PACKING)) cm_keep( store, chunk, now + CM_HOT_NS );
    if (now - region->window_ns >= CM_REGION_WINDOW_NS)
    {
        region->window_ns = now;
        region->faults = 0;
    }
    if (++region->faults >= CM_REGION_FAULTS)
    {
        region->pause_ns = region->pause_ns ? region->pause_ns * 2 : CM_REGION_PAUSE_NS;
        if (region->pause_ns > CM_REGION_PAUSE_MAX_NS) region->pause_ns = CM_REGION_PAUSE_MAX_NS;
        region->until_ns = now + region->pause_ns;
        region->faults = 0;
    }
}

/* The oldest probed chunk untouched for min_age, now being compressed under
 * a new attempt; NULL when there is none. */
static inline struct cm_chunk *cm_pack_next( struct cm_store *store, uint64_t now, uint64_t min_age )
{
    struct cm_chunk *chunk;

    LIST_FOR_EACH_ENTRY( chunk, &store->probed, struct cm_chunk, link )
    {
        if (now - chunk->since_ns < min_age) return NULL;  /* the rest are younger */
        if (chunk->state != CM_PROBED) continue;
        chunk->state = CM_PACKING;
        chunk->attempt = ++store->attempts;
        return chunk;
    }
    return NULL;
}

/* The chunk an attempt was made on, if nothing happened to it since. */
static inline struct cm_chunk *cm_pack_find( struct cm_store *store, uintptr_t addr, uint32_t attempt )
{
    struct cm_chunk *chunk = cm_find( store, addr );

    if (chunk && chunk->state == CM_PACKING && chunk->attempt == attempt) return chunk;
    store->st.raced++;
    return NULL;
}

/* A chunk being compressed: the attempt, where its pages are, and whatever
 * the caller holds to keep them (owner). */
struct cm_job
{
    uintptr_t addr;
    uint32_t attempt;
    const void *source;
    void *owner;
};

/* The caller's part of taking a job, under its lock: finds the chunk's pages
 * and holds them (0), or says they are not the probe's any more (-1). */
typedef int (*cm_job_begin_fn)( void *ctx, struct cm_job *job );

/* Under the caller's lock: the oldest probed chunk min_age old, now being
 * compressed, with a copy of its bytes in copy (CM_CHUNK). Once the lock
 * goes, a touch may map the chunk back, and the kernel then takes its source
 * pages away: the copy is what gets compressed. 0 when there is none. */
static inline int cm_job_take( struct cm_store *store, uint64_t now, uint64_t min_age, cm_job_begin_fn begin,
                               void *ctx, struct cm_job *job, void *copy )
{
    struct cm_chunk *chunk;

    while ((chunk = cm_pack_next( store, now, min_age )))
    {
        job->addr = chunk->addr;
        job->attempt = chunk->attempt;
        job->source = NULL;
        job->owner = NULL;
        if (!begin( ctx, job ))
        {
            memcpy( copy, job->source, CM_CHUNK );
            return 1;
        }
        cm_keep( store, chunk, now + CM_HOT_NS );
    }
    return 0;
}

struct cm_packed;
static inline void cm_pack( const void *src, void *dst, cm_compress_fn compress, void *ctx, struct cm_packed *packed );

/* Outside the lock: compresses the job's copy, never its source. */
static inline void cm_job_pack( const struct cm_job *job, const void *copy, void *dst, cm_compress_fn compress,
                                void *ctx, struct cm_packed *packed )
{
    (void)job;
    (void)copy;
    cm_pack( copy, dst, compress, ctx, packed );
}

/* What compressing a chunk gave. */
enum cm_pack_kind { CM_PACK_DATA, CM_PACK_SAME, CM_PACK_RAW };
struct cm_packed
{
    enum cm_pack_kind kind;
    uint64_t check;
    size_t length;
    int sampled;   /* CM_PACK_RAW from the sample alone */
    int fast;      /* the caller's: packed at the fast level */
};

/* Whether the sample of the chunk at src says it does not compress: four
 * strips of 1 KB, one from each quarter, staged in strip (CM_SAMPLE bytes)
 * and packed into out, which must not fit in three quarters of them. */
static inline int cm_sample_raw( const void *src, unsigned char *strip, void *out, cm_compress_fn compress, void *ctx )
{
    unsigned int k;

    for (k = 0; k < 4; k++)
        memcpy( strip + k * (CM_SAMPLE / 4), (const unsigned char *)src + k * (CM_CHUNK / 4) + CM_CHUNK / 8,
                CM_SAMPLE / 4 );
    return !compress( ctx, out, CM_SAMPLE * 3 / 4, strip, CM_SAMPLE );
}

/* log2 to within 0.002, without libm: the exponent, and a cubic over the
 * mantissa in [1, 2) (least squares). */
static inline float cm_log2( float x )
{
    union { float f; uint32_t i; } u = { x };
    float e = (float)((int)(u.i >> 23) - 127), m;

    u.i = (u.i & 0x7fffff) | 0x3f800000;
    m = u.f;
    return e + ((0.15392465f * m - 1.02955839f) * m + 3.01085100f) * m - 2.13388663f;
}

/* Whether the sample of the chunk at src -- the same four 1 KB strips as
 * cm_sample_raw's -- has the order-0 entropy of data that does not compress:
 * CM_ENTROPY_RAW bits a byte or more. On Mewgenics' memory on a PC,
 * 27,000 chunks three times over its load) that says what zstd-1 does of the
 * whole chunk as well as zstd's own sample, ~98 % right either way, at a
 * fraction of the cost: a histogram instead of compressing 4 KB, under
 * mapping_mutex for every chunk the probe looks at (btrfs's heuristic does
 * the same before compressing). cm_entropy_bits is the entropy itself, for
 * the counts by entropy of [MEMDETAIL]. */
static inline float cm_entropy_bits( const void *src )
{
    static float nlogn[CM_SAMPLE + 1];
    static int ready;
    uint16_t counts[256];
    const unsigned char *at;
    unsigned int k, i;
    float sum = 0;

    if (!ready)
    {
        for (i = 2; i <= CM_SAMPLE; i++) nlogn[i] = (float)i * cm_log2( (float)i );
        ready = 1;
    }
    memset( counts, 0, sizeof(counts) );
    for (k = 0; k < 4; k++)
    {
        at = (const unsigned char *)src + k * (CM_CHUNK / 4) + CM_CHUNK / 8;
        for (i = 0; i < CM_SAMPLE / 4; i++) counts[at[i]]++;
    }
    for (i = 0; i < 256; i++) sum += nlogn[counts[i]];
    /* H = log2(N) - sum(c log2 c) / N, N = 4096 */
    return 12.0f - sum / (float)CM_SAMPLE;
}

static inline int cm_entropy_raw( const void *src )
{
    return cm_entropy_bits( src ) >= CM_ENTROPY_RAW;
}

/* A chunk the sample found not to compress before it was taken out: left
 * mapped, and alone as one that did not compress after its probe. Taking it
 * out and putting it back costs the kernel a table on both sides for nothing
 * -- an early Mewgenics run did that to 1.1 GB. Its 2 MB
 * region is not locked: cm_entropy_raw costs no unmap, and locking the
 * remaining 24 chunks hid compressible memory in mixed regions. */
static inline void cm_note_raw( struct cm_store *store, uintptr_t addr, uint64_t now )
{
    struct cm_chunk *chunk;

    store->st.incompressible++;
    store->st.presampled++;
    if (cm_find( store, addr ) || !(chunk = cm_record( store, addr ))) return;
    chunk->state = CM_KEEP;
    chunk->raw = 1;
    chunk->since_ns = now;
    store->raw_chunks++;
}

/* Compresses the chunk at src (CM_CHUNK bytes nobody can change now: a copy,
 * or a probe's pages under the caller's lock) into dst, CM_STORED_MAX bytes.
 * A chunk of one word repeated is not compressed. */
static inline void cm_pack( const void *src, void *dst, cm_compress_fn compress, void *ctx, struct cm_packed *packed )
{
    const uint64_t *word = src;
    size_t i;

    packed->fast = 0;
    for (i = 1; i < CM_CHUNK / sizeof(*word) && word[i] == word[0]; i++) {}
    if (i == CM_CHUNK / sizeof(*word))
    {
        packed->kind = CM_PACK_SAME;
        packed->check = word[0];
        packed->length = 0;
        packed->sampled = 0;
        return;
    }
    /* The sample, staged at the end of dst and packed to its start. */
    {
        if (cm_sample_raw( src, (unsigned char *)dst + CM_STORED_MAX - CM_SAMPLE, dst, compress, ctx ))
        {
            packed->kind = CM_PACK_RAW;
            packed->check = 0;
            packed->length = 0;
            packed->sampled = 1;
            return;
        }
    }
    packed->sampled = 0;
    packed->length = compress( ctx, dst, CM_STORED_MAX, src, CM_CHUNK );
    packed->kind = packed->length && packed->length <= CM_STORED_MAX ? CM_PACK_DATA : CM_PACK_RAW;
    packed->check = packed->kind == CM_PACK_DATA ? fp_xxh64( src, CM_CHUNK ) : 0;
}

/* Keeps what cm_pack gave for chunk (CM_PACKING or CM_PROBED). 0: the caller
 * now gives its pages up (and calls cm_unstore if that fails); 1: the chunk
 * stays as it is, left alone for the store's hold (incompressible), mapped
 * back by the caller; -1: no room, it stays probed. */
static inline int cm_store_packed( struct cm_store *store, struct cm_chunk *chunk, const struct cm_packed *packed,
                                   const void *data, uint64_t now )
{
    struct cm_region *region = cm_region_of( store, chunk->addr );

    if (packed->kind == CM_PACK_RAW)
    {
        store->st.incompressible++;
        if (packed->sampled) store->st.sampled_out++;
        if (++region->incompressible >= CM_REGION_INCOMPRESSIBLE)
        {
            region->raw_ns = now ? now : 1;
            region->incompressible = 0;
        }
        cm_keep( store, chunk, now );
        chunk->raw = 1;
        store->raw_chunks++;
        return 1;
    }
    region->incompressible = 0;
    if (packed->kind == CM_PACK_DATA)
    {
        struct cm_segment *seg;

        if (cm_place( store, packed->length, &chunk->segment, &chunk->offset ))
        {
            store->st.no_room++;
            if (chunk->state == CM_PACKING) chunk->state = CM_PROBED;
            return -1;
        }
        seg = &store->segments[chunk->segment];
        memcpy( seg->base + chunk->offset, data, packed->length );
        chunk->length = (uint32_t)packed->length;
        chunk->fast = packed->fast ? 1 : 0;
        list_remove( &chunk->link );
        list_add_tail( &seg->chunks, &chunk->link );
        chunk->state = CM_STORED;
        store->stored_bytes += packed->length;
        store->st.packed_bytes += packed->length;
    }
    else
    {
        list_remove( &chunk->link );
        list_init( &chunk->link );
        chunk->state = CM_SAME;
        chunk->length = 0;
        store->st.same++;
    }
    chunk->check = packed->check;
    chunk->out = CM_ALL_PAGES;
    chunk->since_ns = now;
    store->probed_bytes -= CM_CHUNK;
    store->out_bytes += CM_CHUNK;
    store->st.packed++;
    store->st.stored_bytes_total += CM_CHUNK;
    return 0;
}

/* The caller could not give the pages up after all: they are still in the
 * backing, and the chunk is probed again. */
static inline void cm_unstore( struct cm_store *store, struct cm_chunk *chunk, uint64_t now )
{
    cm_drop_data( store, chunk );
    store->out_bytes -= CM_CHUNK;
    chunk->state = CM_PROBED;
    chunk->since_ns = now;
    list_remove( &chunk->link );
    list_add_tail( &store->probed, &chunk->link );
    store->probed_bytes += CM_CHUNK;
}

/* A chunk taken out and kept, or never taken: a direct compression probes
 * and packs it at once (cm_probe_note, then cm_pack_next is not needed). */

enum cm_fill_result { CM_FILL_OK = 0, CM_FILL_NORECORD = 1, CM_FILL_FAILED = 2, CM_FILL_MISMATCH = 3 };

/*
 * Unpacks [addr, addr + size), all of one chunk and all still given up, into
 * dst, the caller's page-aligned buffer, checking the chunk as a whole.
 * scratch holds CM_CHUNK bytes for a part of a chunk. Nothing changes: the
 * caller says cm_restored once the pages are mapped.
 */
static inline enum cm_fill_result cm_fill( struct cm_store *store, uintptr_t addr, size_t size, void *dst,
                                           cm_decompress_fn decompress, void *ctx, void *scratch )
{
    struct cm_chunk *chunk = cm_find( store, addr );
    uintptr_t base = cm_chunk_addr( addr );
    uint16_t want = cm_pages( base, addr, size );
    unsigned char *out;

    if (!chunk || (chunk->state != CM_STORED && chunk->state != CM_SAME) || !want ||
        (chunk->out & want) != want || ((addr | size) & (CM_PAGE - 1)) || addr + size > base + CM_CHUNK)
        return CM_FILL_NORECORD;
    if (chunk->state == CM_SAME)
    {
        uint64_t *word = dst;
        size_t i;

        for (i = 0; i < size / sizeof(*word); i++) word[i] = chunk->check;
        return CM_FILL_OK;
    }
    out = addr == base && size == CM_CHUNK ? dst : scratch;
    if (decompress( ctx, out, CM_CHUNK, store->segments[chunk->segment].base + chunk->offset, chunk->length ))
        return CM_FILL_FAILED;
    if (fp_xxh64( out, CM_CHUNK ) != chunk->check)
    {
        store->st.mismatch++;
        return CM_FILL_MISMATCH;
    }
    if (out != dst) memcpy( dst, out + (addr - base), size );
    return CM_FILL_OK;
}

/* Refaults faster than CM_THRASH_BYTES a second for CM_THRASH_SECONDS in a
 * row pause compression (fp_refaulted's rule). */
static inline void cm_note_unpacked( struct cm_store *store, size_t size, uint64_t now )
{
    uint64_t second = now / CM_SECOND_NS;

    if (second != store->thrash_second)
    {
        if (second == store->thrash_second + 1 && store->thrash_bytes >= CM_THRASH_BYTES) store->thrash_seconds++;
        else store->thrash_seconds = 0;
        store->thrash_second = second;
        store->thrash_bytes = 0;
    }
    store->thrash_bytes += size;
    if (store->thrash_bytes >= CM_THRASH_BYTES && store->thrash_seconds + 1 >= CM_THRASH_SECONDS &&
        now >= store->thrash_until_ns)
    {
        store->thrash_until_ns = now + CM_THRASH_PAUSE_NS;
        store->thrash_seconds = 0;
        store->st.thrash++;
    }
}

/* [addr, addr + size) of a chunk is mapped again: those pages are no longer
 * given up, and the chunk, plainly in use, is left alone for CM_HOT_NS once
 * none of it is. */
static inline void cm_restored( struct cm_store *store, uintptr_t addr, size_t size, uint64_t now )
{
    struct cm_chunk *chunk = cm_find( store, addr );
    uint16_t pages;

    if (!chunk || (chunk->state != CM_STORED && chunk->state != CM_SAME)) return;
    pages = cm_pages( chunk->addr, addr, size ) & chunk->out;
    chunk->out &= (uint16_t)~pages;
    store->st.restores++;
    store->st.restore_bytes += size;
    cm_note_unpacked( store, size, now );
    if (chunk->out) return;
    store->out_bytes -= CM_CHUNK;
    cm_keep( store, chunk, now + CM_HOT_NS );
    chunk->restored = 1;
}

static inline int cm_region_unhold( struct cm_region *region )
{
    int held = region->raw_ns != 0;

    region->raw_ns = 0;
    region->incompressible = 0;
    return held;
}

/* The regions of [addr, addr + size) left alone for not compressing are not
 * any more: memory there was freed or allocated again. */
static inline void cm_unhold_regions( struct cm_store *store, uintptr_t addr, size_t size )
{
    uintptr_t first = (addr >> CM_REGION_SHIFT) + 1, last = ((addr + size - 1) >> CM_REGION_SHIFT) + 1, key;
    unsigned int i;

    if (!size || addr + size < addr) return;
    if (last - first >= CM_REGIONS)
    {
        for (i = 0; i < CM_REGIONS; i++)
            if (store->regions[i].key >= first && store->regions[i].key <= last)
                store->st.unheld_regions += cm_region_unhold( &store->regions[i] );
    }
    else for (key = first; key <= last; key++)
    {
        struct cm_region *region = &store->regions[cm_region_slot( key )];
        if (region->key == key) store->st.unheld_regions += cm_region_unhold( region );
    }
}

/* The first record at addr or above it, or NULL. */
static inline struct cm_chunk *cm_first_from( const struct cm_store *store, uintptr_t addr )
{
    struct rb_entry *entry = store->chunks.root, *found = NULL;

    while (entry)
    {
        if (RB_ENTRY_VALUE( entry, struct cm_chunk, entry )->addr >= addr) found = entry, entry = entry->left;
        else entry = entry->right;
    }
    return found ? RB_ENTRY_VALUE( found, struct cm_chunk, entry ) : NULL;
}

/* [addr, addr + size) is allocated again (NtAllocateVirtualMemory): what did
 * not compress there was something else, and its chunks and regions are
 * tried again. Returns the chunks let go. */
static inline unsigned int cm_unhold( struct cm_store *store, uintptr_t addr, size_t size )
{
    struct cm_chunk *chunk = cm_first_from( store, cm_chunk_addr( addr ) );
    unsigned int count = 0;

    if (!size || addr + size < addr) return 0;
    cm_unhold_regions( store, addr, size );
    while (chunk && chunk->addr < addr + size)
    {
        struct rb_entry *next = rb_next( &chunk->entry );

        if (chunk->state == CM_KEEP && chunk->raw)
        {
            cm_record_free( store, chunk );
            count++;
        }
        chunk = next ? RB_ENTRY_VALUE( next, struct cm_chunk, entry ) : NULL;
    }
    store->st.unheld_new += count;
    return count;
}

/* [addr, addr + size) is unmapped or decommitted: what was recorded there
 * goes, so memory committed there again is zeros, and what did not compress
 * there is tried again. Returns how many pages given up were in it. */
static inline unsigned int cm_forget( struct cm_store *store, uintptr_t addr, size_t size )
{
    uintptr_t end = addr + size;
    unsigned int forgotten = 0;
    struct cm_chunk *chunk, *next;

    cm_unhold_regions( store, addr, size );
    if (!size || end < addr || !store->records) return 0;
    /* The records in the range, along the tree, as cm_unhold walks them: an earlier build
     * looked up every 64 KB of it, 65,536 lookups under mapping_mutex for a
     * reservation of 4 GB freed, most of them for nothing. */
    for (chunk = cm_first_from( store, cm_chunk_addr( addr ) ); chunk && chunk->addr < end; chunk = next)
    {
        struct rb_entry *after = rb_next( &chunk->entry );
        uintptr_t at = chunk->addr;
        uint16_t pages;

        next = after ? RB_ENTRY_VALUE( after, struct cm_chunk, entry ) : NULL;
        if (chunk->state == CM_STORED || chunk->state == CM_SAME)
        {
            pages = cm_pages( at, addr, size ) & chunk->out;
            forgotten += (unsigned int)__builtin_popcount( pages );
            chunk->out &= (uint16_t)~pages;
            if (chunk->out) continue;
            store->out_bytes -= CM_CHUNK;
            cm_drop_data( store, chunk );
        }
        else if (chunk->state == CM_PROBED || chunk->state == CM_PACKING) store->probed_bytes -= CM_CHUNK;
        else if (chunk->state == CM_KEEP && chunk->raw) store->st.unheld_freed++;
        cm_record_free( store, chunk );
        store->st.forgotten++;
    }
    return forgotten;
}

/* What is live in a segment moved down to its start, where nothing else can
 * take it: no spare, no arena for a new segment, the open one full. Copying
 * together needs a segment to copy into, and short of memory there was none:
 * segments half empty stayed so while the probes found no room (raw
 * The chunks go in the order they were placed -- every one
 * is appended at used, so the list is by offset, checked first -- each down
 * over free space only: memmove, as a chunk may overlap where it was. The
 * segment becomes the open one when it then has more room than that. Under
 * the store's lock: a fill reads the bytes under it, and a repack puts its
 * result back only at the offset it took the chunk from (cm_repack_put).
 * Returns the bytes gained. */
static inline uint32_t cm_shift_segment( struct cm_store *store, unsigned int index )
{
    struct cm_segment *seg = &store->segments[index];
    struct cm_chunk *chunk;
    uint32_t at = 0, gained;
    int open = store->open;

    if (store->no_shift || !seg->base || seg->used == seg->live) return 0;
    LIST_FOR_EACH_ENTRY( chunk, &seg->chunks, struct cm_chunk, link )
    {
        if (chunk->offset < at) return 0;   /* not by offset: left as it is */
        at = chunk->offset + cm_slot( chunk->length );
    }
    at = 0;
    LIST_FOR_EACH_ENTRY( chunk, &seg->chunks, struct cm_chunk, link )
    {
        if (chunk->offset != at) memmove( seg->base + at, seg->base + chunk->offset, chunk->length );
        chunk->offset = at;
        at += cm_slot( chunk->length );
    }
    gained = seg->used - at;
    seg->used = at;
    store->st.shifts++;
    store->st.shifted_bytes += at;
    if ((int)index != open && (open < 0 || store->segments[open].used > seg->used))
    {
        if (open >= 0 && !store->segments[open].live) cm_segment_release( store, (unsigned int)open );
        store->open = (int)index;
    }
    return gained;
}

/* Copies what is live in the least used segment, if less than max_live of it
 * is, into the open one, and gives it back (*released). With no room for it
 * anywhere, moves it down in place instead (cm_shift_segment). Returns the
 * bytes copied. */
static inline size_t cm_compact_below( struct cm_store *store, size_t max_live, int *released )
{
    unsigned int i, best = CM_MAX_SEGMENTS;
    struct cm_chunk *chunk, *next;
    size_t copied = 0;

    *released = 0;
    for (i = 0; i < store->segment_count; i++)
    {
        const struct cm_segment *seg = &store->segments[i];
        if (!seg->base || (int)i == store->open || seg->live >= max_live) continue;
        if (best == CM_MAX_SEGMENTS || seg->live < store->segments[best].live) best = i;
    }
    if (best == CM_MAX_SEGMENTS) return 0;
    LIST_FOR_EACH_ENTRY_SAFE( chunk, next, &store->segments[best].chunks, struct cm_chunk, link )
    {
        uint16_t segment;
        uint32_t offset;

        /* Never into itself: it is not the open one, and has a base. */
        if (cm_place( store, chunk->length, &segment, &offset ))
        {
            cm_shift_segment( store, best );
            break;
        }
        memcpy( store->segments[segment].base + offset, store->segments[best].base + chunk->offset, chunk->length );
        store->segments[best].live -= cm_slot( chunk->length );
        chunk->segment = segment;
        chunk->offset = offset;
        list_remove( &chunk->link );
        list_add_tail( &store->segments[segment].chunks, &chunk->link );
        copied += chunk->length;
    }
    if (store->segments[best].base && !store->segments[best].live && (int)best != store->open)
    {
        cm_segment_release( store, best );
        *released = 1;
    }
    store->st.compacted_bytes += copied;
    return copied;
}

/* Segments less than half full are copied together as the background goes. */
static inline size_t cm_compact( struct cm_store *store )
{
    int released;

    return cm_compact_below( store, CM_SEGMENT / 2, &released );
}

/* ---- packing again at the full level what a rush packed at the fast one ----
 * A rush packs at zstd's -3 (80 % saved on Mewgenics' pictures against 84 %
 * at level 1); once the probes stop -- by the kernel's resource at
 * the end of a load -- the helper is idle, and packs such chunks
 * again from their own bytes. Taken under the lock (a copy of the bytes),
 * packed outside it, put back under it only if the chunk is still the same:
 * compaction, an unpack or a forget in between leave it as it was. */
struct cm_repack
{
    uintptr_t addr;
    uint64_t check;
    uint32_t length, offset;
    uint16_t segment;
};

/* The next chunk packed at the fast level from *cursor on, packed
 * CM_REPACK_AGE_NS ago at least, looking at budget records at most; its bytes
 * copied to dst (CM_STORED_MAX). 1 with one. */
static inline int cm_repack_take( struct cm_store *store, uintptr_t *cursor, unsigned int budget, void *dst,
                                  struct cm_repack *job, uint64_t now )
{
    /* From the cursor down the tree, not along it from the first record: an earlier build
     * walked every record before the cursor under the lock, each time
     * */
    struct cm_chunk *first = cm_first_from( store, *cursor );
    struct rb_entry *entry = first ? &first->entry : NULL;

    while (entry && budget--)
    {
        const struct cm_chunk *chunk = RB_ENTRY_VALUE( entry, const struct cm_chunk, entry );

        entry = rb_next( entry );
        *cursor = chunk->addr + CM_CHUNK;
        if (chunk->state != CM_STORED || !chunk->fast || !chunk->length) continue;
        if (now < chunk->since_ns + CM_REPACK_AGE_NS) continue;   /* likely unpacked soon: not worth it yet */
        memcpy( dst, store->segments[chunk->segment].base + chunk->offset, chunk->length );
        job->addr = chunk->addr;
        job->check = chunk->check;
        job->length = chunk->length;
        job->offset = chunk->offset;
        job->segment = chunk->segment;
        return 1;
    }
    if (!entry) *cursor = 0;
    return 0;
}

/* Puts length bytes in place of the job's chunk, if it is still the one
 * taken and they take fewer slot bytes; a chunk that gains nothing is not
 * tried again. 1 when replaced. */
static inline int cm_repack_put( struct cm_store *store, const struct cm_repack *job, const void *data, size_t length )
{
    struct cm_chunk *chunk = cm_find( store, job->addr );
    uint32_t old_length, offset;
    uint16_t old_segment, segment;

    if (!chunk || chunk->state != CM_STORED || chunk->check != job->check || chunk->length != job->length ||
        chunk->segment != job->segment || chunk->offset != job->offset)
    {
        store->st.repack_raced++;
        return 0;
    }
    if (!length || length > CM_STORED_MAX || cm_slot( length ) >= cm_slot( chunk->length ))
    {
        chunk->fast = 0;
        return 0;
    }
    if (cm_place( store, length, &segment, &offset )) return 0;
    memcpy( store->segments[segment].base + offset, data, length );
    old_length = chunk->length;
    old_segment = chunk->segment;
    store->segments[old_segment].live -= cm_slot( old_length );
    store->stored_bytes -= old_length;
    store->stored_bytes += length;
    list_remove( &chunk->link );
    list_add_tail( &store->segments[segment].chunks, &chunk->link );
    chunk->segment = segment;
    chunk->offset = offset;
    chunk->length = (uint32_t)length;
    chunk->fast = 0;
    store->st.repacked++;
    store->st.repack_saved += old_length - length;
    if (!store->segments[old_segment].live && (int)old_segment != store->open)
        cm_segment_release( store, old_segment );
    return 1;
}

/* Forgets up to budget records left alone whose time ran out, from cursor on. */
static inline void cm_expire( struct cm_store *store, uint64_t now, unsigned int budget, uintptr_t *cursor )
{
    /* From the cursor down the tree, as cm_repack_take does: an earlier build walked
     * every record before the cursor first, half the tree a round on average.
     * On Mewgenics' plateau with ~41,000 records that held mapping_mutex
     * ~2.5 ms of every 100 ms round with nothing to compress, 90 s of the
     * lock in an hour. */
    struct cm_chunk *start = cm_first_from( store, *cursor );
    struct rb_entry *entry = start ? &start->entry : NULL;

    while (entry && budget--)
    {
        struct cm_chunk *chunk = RB_ENTRY_VALUE( entry, struct cm_chunk, entry );
        entry = rb_next( entry );
        *cursor = chunk->addr + CM_CHUNK;
        if (chunk->state == CM_KEEP && cm_keep_over( store, chunk, now )) cm_record_free( store, chunk );
    }
    if (!entry) *cursor = 0;
}

/* ---- how fast to work: by the time left until memory runs out
 * ----
 *
 * An early build compressed at most 8 MB/s (32 chunks, then 250 ms asleep) while
 * Mewgenics grew by 70 to 115 MB/s on its loading screen, and ran out at
 * 61.6 s. The pace is now continuous. What the program asks for is measured
 * as demand -- free memory falling plus what compression saved meanwhile, so
 * that compression working does not hide the need for it -- smoothed over
 * one second (a burst) and ten (the steady growth), the larger counting.
 * From it, the time left until free memory reaches CM_FLOOR: below
 * CM_T_HI_NS the pressure u rises, and at CM_T_LO_NS it is full. The
 * background compresses, every 100 ms, what it takes to free 1.25 times the
 * growth at full pressure, given what a byte tried saves (cm_saved_share); with
 * under three seconds left, the threads that allocate help (Linux's direct
 * reclaim, the Go collector's assists). Linux's watermarks count free pages;
 * here growth rivals the compressor, so the margin is counted in seconds.
 * With no growth the time left is endless and nothing works at all.
 */
#define CM_LOW_MIN              ((size_t)512 << 20)   /* slow growth: pressure from here down to CM_FLOOR */
#define CM_HYSTERESIS           ((size_t)128 << 20)
#define CM_OFF_FREE             (CM_LOW_MIN + CM_HYSTERESIS)  /* the background stops only above this ... */
#define CM_DIRECT_BELOW         ((size_t)256 << 20)   /* ... the allocating thread helps below this */
#define CM_ARENAS_KEEP          ((size_t)64 << 20)    /* the runtime's heap kept this much, whole */
#define CM_FLOOR                ((size_t)128 << 20)   /* "out of memory": an arena, a 63 MB piece, the heap's arenas */
/* The heap alone. free counts the page pool's free pages, and
 * those serve the pool's 2 MB arenas only: Mesa, the driver and a backing
 * over 2 MB take the heap, which a chunk compressed feeds only when its
 * whole arena empties. Mewgenics' level saw 639 MB free against a mark of
 * 594 and stopped compressing with 84-91 MB in the heap, its largest piece
 * 16 MB, and a backing of 2-9 MB refused in the next run. Below CM_HEAP_LOW
 * -- the floor's 128 MB, twice what CM_ARENAS_KEEP holds -- the heap
 * presses too, up to CM_HEAP_U: under CM_RUSH_U, so the probe still waits
 * and what was touched waits longer (age_shift), and no thread is made to
 * help. Compression that saved CM_HEAP_TRY with the heap no better by an
 * arena frees holes in arenas still in use, not arenas: it stops for
 * CM_HEAP_RETRY_NS, rather than compress what comes back. */
#define CM_HEAP_LOW             ((size_t)128 << 20)
#define CM_HEAP_OFF             (CM_HEAP_LOW + ((size_t)32 << 20))   /* ... until the heap is back above this */
#define CM_HEAP_U               0.3
#define CM_HEAP_STEP            ((size_t)2 << 20)     /* an arena back in the heap: compression helps */
#define CM_HEAP_TRY             ((unsigned long long)128 << 20)
#define CM_HEAP_RETRY_NS        (UINT64_C(30) * CM_SECOND_NS)
#define CM_SAMPLE_NS            (CM_SECOND_NS / 10)   /* the pace is looked at this often; a round of the background */
#define CM_T_HI_NS              (UINT64_C(30) * CM_SECOND_NS)  /* pressure from this much time left ... */
#define CM_T_LO_NS              (UINT64_C(8) * CM_SECOND_NS)   /* ... full at this much */
#define CM_ASSIST_NS            (UINT64_C(3) * CM_SECOND_NS)   /* the allocating threads help below this */
#define CM_TAU_FAST_NS          CM_SECOND_NS
#define CM_TAU_SLOW_NS          (UINT64_C(10) * CM_SECOND_NS)
#define CM_GAIN                 1.25                  /* free this much faster than the growth at full pressure */
#define CM_SAVED_START          0.6                   /* what a byte compressed saves, until measured */
#define CM_SAVED_FLOOR          0.15
#define CM_RAW_SHARE_MAX        0.75                  /* of what is tried, counted as not compressing at most */
#define CM_PROBE_AGE_LOW_NS     CM_DIRECT_AGE_NS      /* the probe's wait at full pressure */
#define CM_PROBE_AGE_MAX_NS     (UINT64_C(10) * CM_SECOND_NS)
#define CM_FEEDBACK_NS          (UINT64_C(10) * CM_SECOND_NS)
#define CM_HOT_HIGH             0.3                   /* soft faults per chunk probed: the probe waits twice as long */
#define CM_HOT_LOW              0.1
#define CM_STALL_SHARE          0.01                  /* unpacking and helping over 1 % of the time: half the pace */
#define CM_LEARN_SPEED          (70.0 * 1048576)      /* one compressor on a busy console, bytes a second */
#define CM_DEMAND_MAX           (8.0 * 1073741824)    /* a sample of demand, bytes a second, at most */
/* What a run before learned is a head start for the climb, not a level to
 * hold for good: it counts until compression saved as much once, and again
 * while the program grows (g_slow) and CM_LEARN_HOLD_NS after. The earlier
 * Mewgenics stood on its level with 650-890 MB free, needing 1.6-1.7 GB of
 * compression and saving 2.45 GB, and the background still aimed at 2176 MB
 * free: in a rush for good, it packed 4.1 GB there in 194 s and 83 % came
 * back, a quarter of a core of the game's threads unpacking. */
#define CM_LEARN_GROWTH         (16.0 * 1048576)
#define CM_LEARN_HOLD_NS        (UINT64_C(20) * CM_SECOND_NS)
/* Until it saved as much, what was learned counted on a plateau too, and on
 * In Mewgenics it never quite did: growth under 16 MB/s from 107 s, 1531
 * MB saved of the 1536 learned, and the background aimed at 2176 MB free
 * until 189 s, packing 26.5 MB/s, much of which came back; 9.4 MB/s
 * once it stopped. Now that holds for the first minute of compression only,
 * the head start of a load; after it, growth alone (CM_LEARN_GROWTH) brings
 * it back. */
#define CM_LEARN_FIRST_NS       (UINT64_C(60) * CM_SECOND_NS)

/* What the caller counts, since the game started, for the feedback. */
struct cm_feedback
{
    unsigned long long soft_faults, probed, stall_ns;
};

struct cm_policy
{
    uint64_t last_ns, start_ns;
    size_t last_free;
    unsigned long long last_saved;
    double g_fast, g_slow;      /* bytes a second the program asks for */
    double s_est;               /* bytes saved per byte compressed, of chunks that did compress */
    double raw_share;           /* of the chunks tried, the share kept as they are */
    uint64_t hold_ns;           /* how long what did not compress is left alone (cm_store's hold_ns) */
    int rush;                   /* cm_store's rush */
    double t_hi_ns;             /* CM_T_HI_NS, or more after a run that needed it */
    double time_left_ns, u;
    int background, assist, halved;
    unsigned int age_shift;
    unsigned long long budget;  /* bytes to compress in this round of the background */
    uint64_t min_age_ns;        /* how long a probed chunk waits untouched */
    uint64_t window_ns;
    struct cm_feedback window;
    double hot;                 /* soft faults per chunk probed, the last window */
    unsigned long long need;    /* most memory compression had to give, over the floor */
    size_t learned;             /* from a run before that ran short: free memory kept above the watermarks */
    int learning;               /* learned counts now (CM_LEARN_GROWTH) */
    int learned_given;          /* compression saved as much as learned once */
    uint64_t grew_ns;           /* when the program last grew CM_LEARN_GROWTH a second */
    uint64_t active_ns, active_since_ns, first_active_ns;
    /* The heap alone (CM_HEAP_LOW): its pressure now, whether it is low
     * (until CM_HEAP_OFF), the heap and the saving when it last gained an
     * arena, and until when compression gave up on it. */
    double heap_u;
    int heap_low;
    size_t heap_mark;
    unsigned long long heap_saved_mark;
    uint64_t heap_off_until_ns;
    unsigned int heap_gave_up;  /* times, for the log */
};

static inline void cm_pace_init( struct cm_policy *policy, uint64_t now, double t_hi_ns )
{
    memset( policy, 0, sizeof(*policy) );
    policy->start_ns = now;
    policy->s_est = CM_SAVED_START;
    policy->t_hi_ns = t_hi_ns > CM_T_HI_NS ? t_hi_ns : CM_T_HI_NS;
    policy->time_left_ns = 1e18;
    policy->min_age_ns = CM_PROBE_AGE_NS;
    policy->hold_ns = CM_INCOMPRESSIBLE_NS;
}

/* What a run that needed need bytes from compression, saving s a byte, asks
 * of the next: the head start to compress that much with one compressor. */
static inline double cm_learned_t_hi( unsigned long long need, double s )
{
    double t_hi;

    if (s < CM_SAVED_FLOOR) s = CM_SAVED_FLOOR;
    t_hi = (double)need / (s * CM_LEARN_SPEED) * CM_SECOND_NS + CM_T_LO_NS;
    return t_hi > CM_T_HI_NS ? t_hi : CM_T_HI_NS;
}

/* A chunk compressed, saved of its CM_CHUNK bytes gone; or one kept as it is
 * (raw), which says how much of what is tried does not compress, not what a
 * chunk that does saves: an early build counted it as saving nothing, and a loading
 * screen of raw data took s_est to 0. */
static inline void cm_pace_packed( struct cm_policy *policy, size_t saved, int raw )
{
    policy->raw_share += ((raw ? 1.0 : 0.0) - policy->raw_share) / 32;
    if (raw) return;
    policy->s_est += ((double)saved / CM_CHUNK - policy->s_est) / 32;
}

/* What a byte tried saves: s_est of what compresses, nothing of the raw
 * share. That share counts up to CM_RAW_SHARE_MAX: memory that does not
 * compress is tried four times as fast at most, not ever faster for nothing. */
static inline double cm_saved_share( const struct cm_policy *policy )
{
    double saved = policy->s_est > CM_SAVED_FLOOR ? policy->s_est : CM_SAVED_FLOOR;
    double raw = policy->raw_share < CM_RAW_SHARE_MAX ? policy->raw_share : CM_RAW_SHARE_MAX;

    return saved * (1 - raw);
}

static inline double cm_ewma( double average, double sample, uint64_t dt, uint64_t tau )
{
    double a = (double)dt / (double)(dt + tau);   /* 1 - exp(-dt/tau), near enough for dt << tau */
    return average + a * (sample - average);
}

/*
 * Looks at the memory: free (the runtime's heap and the page pool), heap_free
 * (the heap alone, which only whole arenas feed), saved (what compression
 * saves now) and the feedback. Sets the round's budget, the probe's wait and
 * whether allocating threads help; returns whether the background works.
 */
static inline int cm_pace( struct cm_policy *policy, size_t free, size_t heap_free, unsigned long long saved,
                           const struct cm_feedback *feedback, uint64_t now )
{
    double g, demand, budget, time_left, age;
    size_t learned;
    uint64_t dt;

    if (!policy->last_ns)
    {
        policy->last_ns = now;
        policy->last_free = free;
        policy->last_saved = saved;
        policy->window_ns = now;
        policy->window = *feedback;
        return policy->background;
    }
    /* A caller's clock read before it had the lock may be behind the last
     * look: the background took its time before waiting for mapping_mutex,
     * an allocating thread looked meanwhile, and the difference wrapped to
     * 2^64 -- demand of 10^25 bytes a second, in the log as budget_mbs=2^44. */
    if (now <= policy->last_ns) return policy->background;
    dt = now - policy->last_ns;
    if (dt < CM_SAMPLE_NS / 2) return policy->background;
    /* Demand: memory taken, whether or not compression gave it back. */
    demand = ((double)policy->last_free - (double)free + (double)saved - (double)policy->last_saved) *
             CM_SECOND_NS / dt;
    if (demand > CM_DEMAND_MAX) demand = CM_DEMAND_MAX;
    else if (demand < -CM_DEMAND_MAX) demand = -CM_DEMAND_MAX;
    policy->g_fast = cm_ewma( policy->g_fast, demand, dt, CM_TAU_FAST_NS );
    policy->g_slow = cm_ewma( policy->g_slow, demand, dt, CM_TAU_SLOW_NS );
    policy->last_ns = now;
    policy->last_free = free;
    policy->last_saved = saved;
    g = policy->g_fast > policy->g_slow ? policy->g_fast : policy->g_slow;
    if (free <= CM_FLOOR) time_left = 0;
    else if (g <= 1.0) time_left = 1e18;
    else time_left = (double)(free - CM_FLOOR) / g * CM_SECOND_NS;
    policy->time_left_ns = time_left;
    /* What was learned counts on the climb only (CM_LEARN_GROWTH). */
    if (policy->g_slow >= CM_LEARN_GROWTH) policy->grew_ns = now;
    if (saved >= policy->learned) policy->learned_given = 1;
    learned = policy->learned &&
              ((!policy->learned_given &&
                (!policy->first_active_ns || now - policy->first_active_ns < CM_LEARN_FIRST_NS)) ||
               (policy->grew_ns && now - policy->grew_ns < CM_LEARN_HOLD_NS)) ? policy->learned : 0;
    policy->learning = learned != 0;
    policy->u = (policy->t_hi_ns - time_left) / (policy->t_hi_ns - CM_T_LO_NS);
    if (policy->u < 0) policy->u = 0;
    if (policy->u > 1) policy->u = 1;
    /* Slow growth near the end counts too, as a watermark of Linux's; a run
     * that ran short before raises it by what it learned. */
    if (free < CM_LOW_MIN + learned)
    {
        double low = free <= CM_FLOOR ? 1 : (double)(CM_LOW_MIN + learned - free) /
                                            (double)(CM_LOW_MIN + learned - CM_FLOOR);
        if (low > policy->u) policy->u = low;
    }
    /* The heap alone, whatever the pool holds (CM_HEAP_LOW). */
    policy->heap_low = heap_free < (policy->heap_low ? CM_HEAP_OFF : CM_HEAP_LOW);
    policy->heap_u = 0;
    if (!policy->heap_low || now < policy->heap_off_until_ns)
    {
        policy->heap_mark = heap_free;
        policy->heap_saved_mark = saved;
    }
    else
    {
        /* An arena back, or what was saved unpacked again: counted from
         * here. The program taking more of the heap lowers the mark only:
         * compression is no more use for it. */
        if (heap_free >= policy->heap_mark + CM_HEAP_STEP || saved < policy->heap_saved_mark)
        {
            policy->heap_mark = heap_free;
            policy->heap_saved_mark = saved;
        }
        else if (heap_free < policy->heap_mark) policy->heap_mark = heap_free;
        if (saved - policy->heap_saved_mark >= CM_HEAP_TRY)
        {
            policy->heap_off_until_ns = now + CM_HEAP_RETRY_NS;
            policy->heap_gave_up++;
        }
        else
        {
            policy->heap_u = CM_HEAP_U * (double)(CM_HEAP_OFF - heap_free) / (double)(CM_HEAP_OFF - CM_ARENAS_KEEP);
            if (policy->heap_u > CM_HEAP_U) policy->heap_u = CM_HEAP_U;
            if (policy->heap_u > policy->u) policy->u = policy->heap_u;
        }
    }
    {
        /* What compression gives beyond the floor: the next run's head start. */
        double over = (double)saved - (free > CM_FLOOR ? (double)(free - CM_FLOOR) : 0);
        if (over > (double)policy->need) policy->need = (unsigned long long)over;
    }

    /* Feedback, every ten seconds: chunks touched after the probe wait twice
     * as long (MGLRU's refaults); time lost to unpacking and helping halves
     * the pace while there is time (PSI, TMO). */
    if (now - policy->window_ns >= CM_FEEDBACK_NS)
    {
        unsigned long long probed = feedback->probed - policy->window.probed;
        unsigned long long soft = feedback->soft_faults - policy->window.soft_faults;
        unsigned long long stall = feedback->stall_ns - policy->window.stall_ns;

        policy->hot = probed ? (double)soft / probed : 0;
        if (policy->hot > CM_HOT_HIGH && policy->age_shift < 4) policy->age_shift++;
        else if (policy->hot < CM_HOT_LOW) policy->age_shift = 0;
        policy->halved = (double)stall > CM_STALL_SHARE * (double)(now - policy->window_ns);
        policy->window_ns = now;
        policy->window = *feedback;
    }

    if (!policy->background && policy->u > 0)
    {
        policy->background = 1;
        policy->active_since_ns = now;
        if (!policy->first_active_ns) policy->first_active_ns = now;
    }
    else if (policy->background && time_left > policy->t_hi_ns && free > CM_OFF_FREE + learned &&
             heap_free >= CM_ARENAS_KEEP && !policy->heap_u)
    {
        policy->background = 0;
        policy->active_ns += now - policy->active_since_ns;
    }

    budget = CM_GAIN * policy->u * (g > 0 ? g : 0) / cm_saved_share( policy );   /* bytes a second to try */
    /* Below the watermark, whatever the growth: back above it within a second
     * at full pressure. A program refused memory asks for none, and the earlier build's
     * pace by growth alone would then have done nothing at all with
     * Mewgenics stuck at 94 MB free (kswapd works up to its high mark). */
    if (free < CM_OFF_FREE + learned)
    {
        double gap = policy->u * (double)(CM_OFF_FREE + learned - free) / cm_saved_share( policy );
        if (gap > budget) budget = gap;
    }
    if (policy->heap_u)
    {
        double gap = policy->heap_u * (double)(CM_HEAP_OFF - heap_free) / cm_saved_share( policy );
        if (gap > budget) budget = gap;
    }
    if (policy->halved && policy->u < 1 && time_left >= CM_T_LO_NS) budget /= 2;
    if (!policy->background || budget < 0) budget = 0;
    policy->budget = (unsigned long long)(budget * CM_SAMPLE_NS / CM_SECOND_NS);
    age = (double)CM_PROBE_AGE_NS * (1 - policy->u) + (double)CM_PROBE_AGE_LOW_NS * policy->u;
    /* A game that ran short before loads faster than this ages: Mewgenics'
     * pictures come in a burst, all young, and a 3.5 s wait before the probe
     * and as long again before packing kept the compressor idle while ~700 MB
     * went. On a PC, memory a second old changed in 1-4 % of chunks over
     * the next two seconds: a second is enough. */
    if (learned && age > CM_PROBE_AGE_LOW_NS) age = CM_PROBE_AGE_LOW_NS;
    /* Touched after the probe, the wait doubles (MGLRU's refaults), outside a
     * rush: the earlier 2 s wait left 300-465 MB waiting on Mewgenics' load. */
    policy->min_age_ns = (uint64_t)age << (policy->u >= CM_RUSH_U || (learned && policy->background)
                                           ? 0 : policy->age_shift);
    if (policy->min_age_ns > CM_PROBE_AGE_MAX_NS) policy->min_age_ns = CM_PROBE_AGE_MAX_NS;
    policy->assist = policy->background && (time_left < CM_ASSIST_NS || free < CM_DIRECT_BELOW);
    /* Under pressure what did not compress is tried again soon: it may be
     * gone, and something else in its place. */
    policy->hold_ns = policy->u > 0 ? CM_INCOMPRESSIBLE_SHORT_NS : CM_INCOMPRESSIBLE_NS;
    /* A game that ran short before is in a rush whenever the background
     * works: Mewgenics once stayed at a pressure of 0.44 through its first
     * twenty seconds, under CM_RUSH_U, and left 380-430 MB of regions alone
     * while it could still make room. */
    policy->rush = policy->u >= CM_RUSH_U || (learned && policy->background);
    return policy->background;
}

/* What an allocation of size bytes compresses itself in a rush: as much as
 * it takes, given what a byte tried saves. */
static inline size_t cm_assist_bytes( const struct cm_policy *policy, size_t size )
{
    size_t bytes = (size_t)(size / cm_saved_share( policy ));

    return bytes < CM_CHUNK ? CM_CHUNK : bytes;
}

#endif
