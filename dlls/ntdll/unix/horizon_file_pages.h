/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * File pages: guest memory that still holds what a read of a file put there,
 * given up when memory runs short and read from the same file again when the
 * program touches it. Nothing is ever written to the card.
 *
 * No operating system does this for memory a program read a file into: Linux,
 * Windows, Android and macOS drop and reread only pages *mapped* from a file,
 * and anything read() or ReadFile() copied into a program's own memory is
 * dirty to them. Horizon has no page cache at all, and a Windows game reads
 * its assets with ReadFile into its heap: Mewgenics holds well over a
 * gigabyte read from its own files and runs out of memory at about 3 GB.
 * Such memory is clean as long as it is unchanged, and that can be checked.
 *
 * Each page a read fills whole gets a 64-bit fingerprint (XXH64) as it is
 * read: the read is the file's content. Under memory pressure a page whose
 * fingerprint, computed again in memory, still matches is given up, and when
 * it is touched it is read from the file and its fingerprint checked once
 * more, so a file that changed underneath is seen rather than handed to the
 * program. Checking a page against the card instead would read the card in
 * the middle of a shortage, at 37-50 MB/s and under the SD cache's locks
 * The order of the check is Linux KSM's
 * (mm/ksm.c): a cheap fingerprint filters out changed pages, the page is made
 * unreachable, and only then is the final comparison made, on the source
 * pages nobody can write to any more, so a write that lands in between keeps
 * the page (step 4 of fp_reclaim).
 *
 * The store only records and decides; the caller (horizon.c) holds the
 * mapping tree and does the unmapping, freeing and reading through
 * fp_reclaim_ops and fp_fill's reader. The caller serialises every call with
 * one lock; a reclaim and a refault run under mapping_mutex as well.
 */
#ifndef HORIZON_FILE_PAGES_H
#define HORIZON_FILE_PAGES_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "wine/list.h"
#include "wine/rbtree.h"

#define FP_PAGE                 ((size_t)4096)
#define FP_PAGE_MASK            ((uintptr_t)FP_PAGE - 1)
/* A page read this recently is not given up: what was just read is often
 * about to be used, and an IPC buffer just made resident stays so for the
 * length of the call. alonso's fork keeps the same rule for its SD paging. */
#define FP_MIN_AGE_NS           (UINT64_C(5) * 1000000000)
/* Read again twice within this time: hot for FP_HOT_NS, not given up. */
#define FP_HOT_WINDOW_NS        (UINT64_C(30) * 1000000000)
#define FP_HOT_NS               (UINT64_C(60) * 1000000000)
/* A game's heap commits 64 KB at a time and the page pool hands out runs of
 * contiguous pages, so scattered single pages free nothing it can use. */
#define FP_RUN_PAGES            16
#define FP_SMALL_RUN_PAGES      4    /* a whole mapping this small still goes */
/* 8 bytes a page: 1M fingerprints are 8 MB and cover 4 GB. */
#define FP_MAX_PAGES            (1u << 20)
#define FP_MAX_EXTENTS          65536
#define FP_MAX_SOURCES          512
#define FP_MAX_EXCLUSIONS       64
/* Refaults faster than this for FP_THRASH_SECONDS seconds in a row stop the
 * reclaim for FP_THRASH_PAUSE_NS: the working set is bigger than memory, and
 * a game that would crawl from the card is better off failing as before. */
#define FP_THRASH_BYTES         (UINT64_C(8) << 20)
#define FP_THRASH_SECONDS       3
#define FP_THRASH_PAUSE_NS      (UINT64_C(30) * 1000000000)
/* An extent a whole pass gave nothing to try -- its clean pages only in runs
 * too short, or nothing of it fit to go -- is not looked at again for this
 * long, unless it grows or pages of it come back. Every refused allocation
 * hashed the same short runs again under mapping_mutex: Replaced spent
 * 15.7 s so after memory ran out, ~7.6 MB of hashing a call for nothing
 * */
#define FP_IDLE_NS              (UINT64_C(10) * 1000000000)
#define FP_DIRTY                0    /* a page that no longer matches its file */

enum fp_fill_result { FP_FILL_OK = 0, FP_FILL_NORECORD = 1, FP_FILL_IO = 2, FP_FILL_MISMATCH = 3 };

/* One file, by the path the card knows it by. io is the caller's own handle
 * to it, open only while some of its pages are given up. */
struct fp_source
{
    struct list entry;
    char *path;
    unsigned int extents;
    unsigned int freed_pages;
    unsigned char written;   /* opened for writing, renamed or deleted: never recorded again */
    void *io;
};

/* A run of guest memory and the part of a file it was read from. Reads that
 * follow each other in memory and in the file are one extent, which is how
 * Mewgenics' reads of 5.7 KB on average still cover whole pages. hashes has
 * one entry for every page wholly inside it, from page_addr on. */
struct fp_extent
{
    struct rb_entry entry;
    struct list fifo;           /* oldest read first */
    uintptr_t addr;
    size_t size;
    struct fp_source *source;
    uint64_t offset;
    uint64_t read_ns, refault_ns, hot_until_ns;
    uint64_t idle_until_ns;     /* a pass gave nothing to try: left alone until then (FP_IDLE_NS) */
    uint64_t tail_hash;         /* of the bytes in the last, partial, page */
    unsigned char appendable;   /* the next read may carry on from its end */
    unsigned int pages, capacity, freed;
    uint64_t *hashes;
    uint64_t *freed_map;
};

struct fp_stats
{
    unsigned long long notes, coalesced, refused, evicted;
    unsigned long long hash_bytes;
    unsigned long long freed_pages_total, refaults, refault_bytes;
    unsigned long long reclaim_calls, busy, raced, dirty_pages, mismatch, thrash;
    unsigned long long verify_failed;
    /* the last survey: pages looked at, and how many matched, were changed,
     * and were nothing but zeros */
    unsigned long long survey_pages, survey_clean, survey_dirty, survey_zero;
};

struct fp_store
{
    struct rb_tree extents;
    struct list fifo;
    struct list sources;
    unsigned int source_count, extent_count;
    size_t pages;                /* fingerprints held */
    size_t freed_pages;          /* given up now */
    struct { uintptr_t start, end; } exclusions[FP_MAX_EXCLUSIONS];
    unsigned int exclusion_count;
    uintptr_t survey_cursor;
    uint64_t thrash_window_ns, thrash_window_bytes, thrash_until_ns;
    unsigned int thrash_windows;
    struct fp_stats st;
};

/*
 * XXH64 (Yann Collet's xxHash, 64-bit, seed 0), written from its published
 * description. Its result is never FP_DIRTY: 0 is read as 1.
 */
#define FP_XXH_P1 UINT64_C(0x9E3779B185EBCA87)
#define FP_XXH_P2 UINT64_C(0xC2B2AE3D27D4EB4F)
#define FP_XXH_P3 UINT64_C(0x165667B19E3779F9)
#define FP_XXH_P4 UINT64_C(0x85EBCA77C2B2AE63)
#define FP_XXH_P5 UINT64_C(0x27D4EB2F165667C5)

static inline uint64_t fp_rotl( uint64_t x, int r ) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t fp_read64( const unsigned char *p ) { uint64_t v; memcpy( &v, p, 8 ); return v; }
static inline uint32_t fp_read32( const unsigned char *p ) { uint32_t v; memcpy( &v, p, 4 ); return v; }
static inline uint64_t fp_xxh_round( uint64_t acc, uint64_t input )
{
    acc += input * FP_XXH_P2;
    acc = fp_rotl( acc, 31 );
    return acc * FP_XXH_P1;
}
static inline uint64_t fp_xxh_merge( uint64_t acc, uint64_t val )
{
    acc ^= fp_xxh_round( 0, val );
    return acc * FP_XXH_P1 + FP_XXH_P4;
}

static inline uint64_t fp_xxh64( const void *data, size_t len )
{
    const unsigned char *p = data, *end = p + len;
    uint64_t h;

    if (len >= 32)
    {
        const unsigned char *limit = end - 32;
        uint64_t v1 = FP_XXH_P1 + FP_XXH_P2, v2 = FP_XXH_P2, v3 = 0, v4 = 0 - FP_XXH_P1;
        do
        {
            v1 = fp_xxh_round( v1, fp_read64( p ) );
            v2 = fp_xxh_round( v2, fp_read64( p + 8 ) );
            v3 = fp_xxh_round( v3, fp_read64( p + 16 ) );
            v4 = fp_xxh_round( v4, fp_read64( p + 24 ) );
            p += 32;
        } while (p <= limit);
        h = fp_rotl( v1, 1 ) + fp_rotl( v2, 7 ) + fp_rotl( v3, 12 ) + fp_rotl( v4, 18 );
        h = fp_xxh_merge( h, v1 );
        h = fp_xxh_merge( h, v2 );
        h = fp_xxh_merge( h, v3 );
        h = fp_xxh_merge( h, v4 );
    }
    else h = FP_XXH_P5;
    h += (uint64_t)len;
    while (p + 8 <= end)
    {
        h ^= fp_xxh_round( 0, fp_read64( p ) );
        h = fp_rotl( h, 27 ) * FP_XXH_P1 + FP_XXH_P4;
        p += 8;
    }
    if (p + 4 <= end)
    {
        h ^= (uint64_t)fp_read32( p ) * FP_XXH_P1;
        h = fp_rotl( h, 23 ) * FP_XXH_P2 + FP_XXH_P3;
        p += 4;
    }
    while (p < end)
    {
        h ^= (*p++) * FP_XXH_P5;
        h = fp_rotl( h, 11 ) * FP_XXH_P1;
    }
    h ^= h >> 33;
    h *= FP_XXH_P2;
    h ^= h >> 29;
    h *= FP_XXH_P3;
    h ^= h >> 32;
    return h;
}

static inline uint64_t fp_hash( const void *data, size_t len )
{
    uint64_t h = fp_xxh64( data, len );
    return h == FP_DIRTY ? 1 : h;
}

static inline int fp_page_is_zero( const void *page )
{
    const uint64_t *word = page;
    size_t i;
    for (i = 0; i < FP_PAGE / sizeof(*word); i++) if (word[i]) return 0;
    return 1;
}

static inline uintptr_t fp_page_up( uintptr_t addr ) { return (addr + FP_PAGE_MASK) & ~FP_PAGE_MASK; }
static inline uintptr_t fp_page_down( uintptr_t addr ) { return addr & ~FP_PAGE_MASK; }

/* The first whole page of an extent; hashes[0] is its fingerprint. */
static inline uintptr_t fp_extent_page_addr( const struct fp_extent *ext ) { return fp_page_up( ext->addr ); }

static int fp_extent_compare( const void *key, const struct rb_entry *entry )
{
    uintptr_t addr = *(const uintptr_t *)key;
    const struct fp_extent *ext = RB_ENTRY_VALUE( entry, const struct fp_extent, entry );
    return addr < ext->addr ? -1 : addr > ext->addr ? 1 : 0;
}

static inline void fp_store_init( struct fp_store *store )
{
    memset( store, 0, sizeof(*store) );
    rb_init( &store->extents, fp_extent_compare );
    list_init( &store->fifo );
    list_init( &store->sources );
}

static inline int fp_bit( const uint64_t *map, unsigned int i ) { return (map[i / 64] >> (i % 64)) & 1; }
static inline void fp_set_bit( uint64_t *map, unsigned int i, int on )
{
    if (on) map[i / 64] |= UINT64_C(1) << (i % 64);
    else map[i / 64] &= ~(UINT64_C(1) << (i % 64));
}

/* The extent holding addr, or the first one after it below end. */
static inline struct fp_extent *fp_find_overlap( const struct fp_store *store, uintptr_t addr, uintptr_t end )
{
    struct rb_entry *ptr = store->extents.root;
    struct fp_extent *found = NULL;

    while (ptr)
    {
        struct fp_extent *ext = RB_ENTRY_VALUE( ptr, struct fp_extent, entry );
        if (ext->addr + ext->size <= addr) ptr = ptr->right;
        else
        {
            found = ext;
            ptr = ptr->left;
        }
    }
    return found && found->addr < end ? found : NULL;
}

static inline struct fp_extent *fp_find( const struct fp_store *store, uintptr_t addr )
{
    struct fp_extent *ext = fp_find_overlap( store, addr, addr + 1 );
    return ext && ext->addr <= addr ? ext : NULL;
}

/* The index of the whole page at page in ext, or -1. */
static inline long fp_page_index( const struct fp_extent *ext, uintptr_t page )
{
    uintptr_t first = fp_extent_page_addr( ext );
    if (page & FP_PAGE_MASK || page < first) return -1;
    if ((page - first) / FP_PAGE >= ext->pages) return -1;
    return (long)((page - first) / FP_PAGE);
}

static inline struct fp_source *fp_source_find( struct fp_store *store, const char *path )
{
    struct fp_source *source;
    LIST_FOR_EACH_ENTRY( source, &store->sources, struct fp_source, entry )
        if (!strcmp( source->path, path )) return source;
    return NULL;
}

static inline void fp_source_free( struct fp_store *store, struct fp_source *source )
{
    list_remove( &source->entry );
    store->source_count--;
    free( source->path );
    free( source );
}

/* The source for path, made if need be; NULL past the limit or with no memory.
 * The list is kept most recently used first. */
static inline struct fp_source *fp_source_get( struct fp_store *store, const char *path )
{
    struct fp_source *source = fp_source_find( store, path );
    size_t length;

    if (source)
    {
        list_remove( &source->entry );
        list_add_head( &store->sources, &source->entry );
        return source;
    }
    if (store->source_count >= FP_MAX_SOURCES)
    {
        struct fp_source *old, *next;
        /* Forget a file nothing is recorded from any more, the oldest first.
         * One written to is kept: it must stay unrecorded. */
        LIST_FOR_EACH_ENTRY_SAFE_REV( old, next, &store->sources, struct fp_source, entry )
            if (!old->extents && !old->freed_pages && !old->io && !old->written)
            {
                fp_source_free( store, old );
                break;
            }
        if (store->source_count >= FP_MAX_SOURCES) return NULL;
    }
    length = strlen( path ) + 1;
    if (!(source = calloc( 1, sizeof(*source) ))) return NULL;
    if (!(source->path = malloc( length )))
    {
        free( source );
        return NULL;
    }
    memcpy( source->path, path, length );
    list_add_head( &store->sources, &source->entry );
    store->source_count++;
    return source;
}

static inline void fp_extent_free( struct fp_store *store, struct fp_extent *ext )
{
    rb_remove( &store->extents, &ext->entry );
    list_remove( &ext->fifo );
    store->extent_count--;
    store->pages -= ext->pages;
    store->freed_pages -= ext->freed;
    ext->source->extents--;
    ext->source->freed_pages -= ext->freed;
    free( ext->hashes );
    free( ext->freed_map );
    free( ext );
}

static inline int fp_extent_reserve( struct fp_extent *ext, unsigned int pages )
{
    unsigned int capacity = ext->capacity ? ext->capacity : 4;
    uint64_t *hashes, *map;

    if (pages <= ext->capacity) return 0;
    while (capacity < pages) capacity *= 2;
    if (!(hashes = realloc( ext->hashes, capacity * sizeof(*hashes) ))) return -1;
    ext->hashes = hashes;
    if (!(map = realloc( ext->freed_map, ((capacity + 63) / 64) * sizeof(*map) ))) return -1;
    memset( map + (ext->capacity + 63) / 64, 0, ((capacity + 63) / 64 - (ext->capacity + 63) / 64) * sizeof(*map) );
    ext->freed_map = map;
    ext->capacity = capacity;
    return 0;
}

static inline struct fp_extent *fp_extent_new( struct fp_store *store, uintptr_t addr, size_t size,
                                               struct fp_source *source, uint64_t offset, unsigned int pages )
{
    struct fp_extent *ext = calloc( 1, sizeof(*ext) );

    if (!ext) return NULL;
    if (fp_extent_reserve( ext, pages ? pages : 1 ))
    {
        free( ext->hashes );
        free( ext->freed_map );
        free( ext );
        return NULL;
    }
    ext->addr = addr;
    ext->size = size;
    ext->source = source;
    ext->offset = offset;
    ext->pages = pages;
    rb_put( &store->extents, &ext->addr, &ext->entry );
    list_add_tail( &store->fifo, &ext->fifo );
    store->extent_count++;
    store->pages += pages;
    source->extents++;
    return ext;
}

/* Drops everything recorded in [addr, addr + size): the memory is being read
 * into again, unmapped, or handed to a device. Extents are cut, and a page
 * that is no longer whole inside one loses its fingerprint. Returns how many
 * given-up pages were in the range, which the caller has dealt with. */
static inline size_t fp_forget( struct fp_store *store, uintptr_t addr, size_t size )
{
    uintptr_t end = addr + size;
    struct fp_extent *ext;
    size_t freed = 0;

    if (!size || end < addr) return 0;
    while ((ext = fp_find_overlap( store, addr, end )))
    {
        uintptr_t ext_end = ext->addr + ext->size;
        uintptr_t first = fp_extent_page_addr( ext );
        unsigned int i, keep_left = 0, keep_from = ext->pages;

        /* Pages wholly left of addr, and wholly right of end, survive. */
        if (addr > ext->addr && fp_page_down( addr ) > first)
            keep_left = (unsigned int)((fp_page_down( addr ) - first) / FP_PAGE);
        if (end < ext_end)
        {
            uintptr_t right = fp_page_up( end );
            keep_from = right < first ? 0 : (unsigned int)((right - first) / FP_PAGE);
            if (keep_from > ext->pages) keep_from = ext->pages;
        }
        if (keep_left > ext->pages) keep_left = ext->pages;
        for (i = keep_left; i < keep_from; i++)
            if (fp_bit( ext->freed_map, i )) freed++;

        if (end < ext_end)
        {
            /* The right part as an extent of its own. */
            unsigned int count = ext->pages - keep_from;
            struct fp_extent *right = fp_extent_new( store, end, ext_end - end, ext->source,
                                                     ext->offset + (end - ext->addr), 0 );
            if (right)
            {
                /* end may not be page aligned: its first page is partial and
                 * has no fingerprint, which keep_from accounts for. */
                if (count && !fp_extent_reserve( right, count ))
                {
                    unsigned int j;
                    memcpy( right->hashes, ext->hashes + keep_from, count * sizeof(uint64_t) );
                    for (j = 0; j < count; j++)
                        if (fp_bit( ext->freed_map, keep_from + j ))
                        {
                            fp_set_bit( right->freed_map, j, 1 );
                            right->freed++;
                        }
                    right->pages = count;
                    store->pages += count;
                    store->freed_pages += right->freed;
                    right->source->freed_pages += right->freed;
                }
                else if (count)
                {
                    /* No memory to keep it: given-up pages must keep their
                     * record, so they count as forgotten here and the caller
                     * is told. */
                    unsigned int j;
                    for (j = keep_from; j < ext->pages; j++)
                        if (fp_bit( ext->freed_map, j )) freed++;
                }
                right->read_ns = ext->read_ns;
                right->refault_ns = ext->refault_ns;
                right->hot_until_ns = ext->hot_until_ns;
                right->tail_hash = ext->tail_hash;
                right->appendable = ext->appendable;
            }
        }
        if (addr > ext->addr)
        {
            /* The left part stays, shortened. */
            unsigned int j, dropped_freed = 0;
            for (j = keep_left; j < ext->pages; j++)
                if (fp_bit( ext->freed_map, j ))
                {
                    fp_set_bit( ext->freed_map, j, 0 );
                    dropped_freed++;
                }
            store->pages -= ext->pages - keep_left;
            store->freed_pages -= dropped_freed;
            ext->source->freed_pages -= dropped_freed;
            ext->freed -= dropped_freed;
            ext->pages = keep_left;
            ext->size = addr - ext->addr;
            ext->appendable = 0;
            if (!ext->size) fp_extent_free( store, ext );
            /* The next overlapping extent starts after this one's new end. */
            continue;
        }
        fp_extent_free( store, ext );
    }
    return freed;
}

/* Forgets the oldest extents with nothing given up until pages more
 * fingerprints and one more extent fit. */
static inline int fp_make_room( struct fp_store *store, size_t pages )
{
    struct fp_extent *ext, *next;

    if (pages > FP_MAX_PAGES) return -1;
    LIST_FOR_EACH_ENTRY_SAFE( ext, next, &store->fifo, struct fp_extent, fifo )
    {
        if (store->pages + pages <= FP_MAX_PAGES && store->extent_count < FP_MAX_EXTENTS) return 0;
        if (ext->freed) continue;
        fp_extent_free( store, ext );
        store->st.evicted++;
    }
    return store->pages + pages <= FP_MAX_PAGES && store->extent_count < FP_MAX_EXTENTS ? 0 : -1;
}

static inline int fp_excluded( const struct fp_store *store, uintptr_t addr, size_t size )
{
    unsigned int i;
    for (i = 0; i < store->exclusion_count; i++)
        if (store->exclusions[i].start < addr + size && addr < store->exclusions[i].end) return 1;
    return 0;
}

/* Memory a device or another process may use: never recorded again until
 * unmapped. The caller made its given-up pages resident first. Returns -1
 * when the table is full, which leaves it to the kernel's refusal to unmap
 * pages lent to a device or locked by IPC. */
static inline int fp_exclude( struct fp_store *store, uintptr_t addr, size_t size )
{
    uintptr_t start = fp_page_down( addr ), end = fp_page_up( addr + size );
    unsigned int i;

    fp_forget( store, start, end - start );
    for (i = 0; i < store->exclusion_count; )
    {
        if (store->exclusions[i].start <= end && start <= store->exclusions[i].end)
        {
            if (store->exclusions[i].start < start) start = store->exclusions[i].start;
            if (store->exclusions[i].end > end) end = store->exclusions[i].end;
            store->exclusions[i] = store->exclusions[--store->exclusion_count];
            i = 0;
            continue;
        }
        i++;
    }
    if (store->exclusion_count == FP_MAX_EXCLUSIONS) return -1;
    store->exclusions[store->exclusion_count].start = start;
    store->exclusions[store->exclusion_count].end = end;
    store->exclusion_count++;
    return 0;
}

/* The range is unmapped: what was excluded there goes with it. */
static inline void fp_unexclude( struct fp_store *store, uintptr_t addr, size_t size )
{
    uintptr_t end = addr + size;
    unsigned int i;

    for (i = 0; i < store->exclusion_count; )
    {
        if (store->exclusions[i].start >= addr && store->exclusions[i].end <= end)
            store->exclusions[i] = store->exclusions[--store->exclusion_count];
        else i++;
    }
}

/*
 * A read, fingerprinted where it landed before the store's lock is taken:
 * the program's memory may fault, and a fault takes locks of its own.
 */
struct fp_note
{
    uintptr_t addr;
    size_t size;
    uint64_t offset;
    unsigned int pages;          /* whole pages inside [addr, addr + size) */
    uint64_t *hashes;
    int head_partial;            /* addr is inside a page */
    int head_complete;           /* ... and the read reaches that page's end */
    uint64_t head_prefix_hash;   /* the bytes of that page before addr */
    uint64_t head_page_hash;     /* the whole page, if head_complete */
    uint64_t tail_hash;          /* the bytes of the last, partial, page */
};

static inline int fp_note_prepare( struct fp_note *note, uintptr_t addr, size_t size, uint64_t offset )
{
    uintptr_t first = fp_page_up( addr ), end = addr + size, last = fp_page_down( end );
    unsigned int i;

    memset( note, 0, sizeof(*note) );
    note->addr = addr;
    note->size = size;
    note->offset = offset;
    if (!size || end < addr) return -1;
    note->pages = last > first ? (unsigned int)((last - first) / FP_PAGE) : 0;
    if (note->pages && !(note->hashes = malloc( note->pages * sizeof(uint64_t) ))) return -1;
    for (i = 0; i < note->pages; i++) note->hashes[i] = fp_hash( (const void *)(first + i * FP_PAGE), FP_PAGE );
    if (addr & FP_PAGE_MASK)
    {
        uintptr_t page = fp_page_down( addr );
        note->head_partial = 1;
        note->head_prefix_hash = fp_hash( (const void *)page, addr - page );
        if (end >= page + FP_PAGE)
        {
            note->head_complete = 1;
            note->head_page_hash = fp_hash( (const void *)page, FP_PAGE );
        }
    }
    /* From the page's start, bytes of an earlier read included: the next read
     * compares it with what it finds before itself (head_prefix_hash). */
    if (end & FP_PAGE_MASK)
        note->tail_hash = fp_hash( (const void *)fp_page_down( end ), end - fp_page_down( end ) );
    return 0;
}

static inline void fp_note_release( struct fp_note *note )
{
    free( note->hashes );
    note->hashes = NULL;
}

/* Records a read the caller fingerprinted with fp_note_prepare. A read that
 * carries on where an extent ended, in memory and in the same file, joins it;
 * the page they share is fingerprinted whole only if the extent's part of it
 * is still what was read (tail_hash), so a change made between the two reads
 * is never taken for the file's content. */
static inline int fp_note_commit( struct fp_store *store, struct fp_note *note, struct fp_source *source,
                                  uint64_t now )
{
    struct fp_extent *ext = NULL;
    uintptr_t end = note->addr + note->size;
    unsigned int i;
    int shared;

    if (!source || source->written || fp_excluded( store, note->addr, note->size ))
    {
        store->st.refused++;
        return -1;
    }
    /* What was there is overwritten; the caller made given-up pages resident
     * and forgot the range before the read, so this finds only a race. */
    {
        struct fp_extent *old;
        for (old = fp_find_overlap( store, note->addr, end ); old; old = fp_find_overlap( store, note->addr, end ))
        {
            uintptr_t first = fp_extent_page_addr( old ), stop = fp_page_up( end );
            unsigned int j, busy = 0;
            for (j = 0; j < old->pages; j++)
            {
                uintptr_t page = first + j * FP_PAGE;
                if (page + FP_PAGE > fp_page_down( note->addr ) && page < stop && fp_bit( old->freed_map, j )) busy = 1;
            }
            if (busy)
            {
                store->st.refused++;
                return -1;
            }
            fp_forget( store, note->addr, note->size );
        }
    }

    /* The page they share is the extent's next whole page only if it lies
     * wholly inside the extent: one that starts before it holds bytes that are
     * not the file's, and the extent then has no whole page yet. */
    if (note->addr && (ext = fp_find( store, note->addr - 1 )) &&
        !(ext->appendable && ext->source == source && ext->addr + ext->size == note->addr &&
          ext->offset + ext->size == note->offset &&
          (!note->head_partial || fp_page_down( note->addr ) < ext->addr ||
           ext->tail_hash == note->head_prefix_hash)))
        ext = NULL;
    shared = ext && note->head_complete && fp_page_down( note->addr ) >= ext->addr;

    if (fp_make_room( store, note->pages + 1 ))
    {
        store->st.refused++;
        return -1;
    }
    if (ext)
    {
        unsigned int add = note->pages + (shared ? 1 : 0);
        if (fp_extent_reserve( ext, ext->pages + add ))
        {
            store->st.refused++;
            return -1;
        }
        if (shared) ext->hashes[ext->pages++] = note->head_page_hash;
        for (i = 0; i < note->pages; i++) ext->hashes[ext->pages++] = note->hashes[i];
        store->pages += add;
        ext->size += note->size;
        ext->tail_hash = note->tail_hash;
        ext->read_ns = now;
        ext->idle_until_ns = 0;   /* longer runs may be there now */
        list_remove( &ext->fifo );
        list_add_tail( &store->fifo, &ext->fifo );
        store->st.coalesced++;
    }
    else
    {
        if (!(ext = fp_extent_new( store, note->addr, note->size, source, note->offset, note->pages )))
        {
            store->st.refused++;
            return -1;
        }
        if (note->pages) memcpy( ext->hashes, note->hashes, note->pages * sizeof(uint64_t) );
        ext->tail_hash = note->tail_hash;
        ext->appendable = 1;
        ext->read_ns = now;
    }
    store->st.notes++;
    store->st.hash_bytes += (unsigned long long)note->pages * FP_PAGE;
    return 0;
}

/* Whether any page touching [addr, addr + size) is given up. */
static inline int fp_freed_in( const struct fp_store *store, uintptr_t addr, size_t size )
{
    uintptr_t at = fp_page_down( addr ), stop = fp_page_up( addr + size );
    struct fp_extent *ext;

    if (!store->freed_pages || !size) return 0;
    for (ext = fp_find_overlap( store, at, stop ); ext && ext->addr < stop; )
    {
        struct rb_entry *next = rb_next( &ext->entry );
        uintptr_t first = fp_extent_page_addr( ext );
        unsigned int i;

        for (i = 0; ext->freed && i < ext->pages; i++)
        {
            uintptr_t page = first + (uintptr_t)i * FP_PAGE;
            if (page + FP_PAGE > at && page < stop && fp_bit( ext->freed_map, i )) return 1;
        }
        ext = next ? RB_ENTRY_VALUE( next, struct fp_extent, entry ) : NULL;
    }
    return 0;
}

/* Marks [addr, addr + size) given up (on) or resident again (off); every page
 * must be a whole recorded page. Returns how many changed. */
static inline size_t fp_set_freed( struct fp_store *store, uintptr_t addr, size_t size, int on )
{
    uintptr_t page;
    size_t changed = 0;

    for (page = addr; page < addr + size; page += FP_PAGE)
    {
        struct fp_extent *ext = fp_find( store, page );
        long i = ext ? fp_page_index( ext, page ) : -1;

        if (i < 0 || fp_bit( ext->freed_map, (unsigned int)i ) == !!on) continue;
        fp_set_bit( ext->freed_map, (unsigned int)i, on );
        if (on)
        {
            ext->freed++;
            ext->source->freed_pages++;
            store->freed_pages++;
            store->st.freed_pages_total++;
        }
        else
        {
            ext->freed--;
            ext->source->freed_pages--;
            store->freed_pages--;
            ext->idle_until_ns = 0;   /* a page back may join a run again */
        }
        changed++;
    }
    return changed;
}

static inline void fp_mark_dirty( struct fp_store *store, struct fp_extent *ext, unsigned int i )
{
    if (ext->hashes[i] == FP_DIRTY) return;
    ext->hashes[i] = FP_DIRTY;
    store->st.dirty_pages++;
}

/* Pages read again (a fault, or made resident for a system call): the
 * extent goes to the back of the line, and one read again twice within
 * FP_HOT_WINDOW_NS is not given up for FP_HOT_NS. Refaults faster than
 * FP_THRASH_BYTES a second for FP_THRASH_SECONDS seconds stop the reclaim. */
static inline void fp_refaulted( struct fp_store *store, uintptr_t addr, size_t size, uint64_t now )
{
    struct fp_extent *ext = fp_find( store, addr );
    uint64_t second = now / 1000000000;

    store->st.refaults++;
    store->st.refault_bytes += size;
    if (ext)
    {
        if (ext->refault_ns && now - ext->refault_ns < FP_HOT_WINDOW_NS) ext->hot_until_ns = now + FP_HOT_NS;
        ext->refault_ns = now;
        ext->read_ns = now;
        list_remove( &ext->fifo );
        list_add_tail( &store->fifo, &ext->fifo );
    }
    if (second != store->thrash_window_ns)
    {
        if (second == store->thrash_window_ns + 1 && store->thrash_window_bytes >= FP_THRASH_BYTES)
            store->thrash_windows++;
        else store->thrash_windows = 0;
        store->thrash_window_ns = second;
        store->thrash_window_bytes = 0;
    }
    store->thrash_window_bytes += size;
    if (store->thrash_window_bytes >= FP_THRASH_BYTES && store->thrash_windows + 1 >= FP_THRASH_SECONDS &&
        now >= store->thrash_until_ns)
    {
        store->thrash_until_ns = now + FP_THRASH_PAUSE_NS;
        store->thrash_windows = 0;
        store->st.thrash++;
    }
}

/*
 * Giving pages up. The caller (horizon.c) knows its mappings:
 *  piece:   the part of one mapping at or after addr, inside [addr, limit),
 *           that could go -- private memory that is readable, not code, not
 *           already given up, of plain pages; 0 and *next when there is none
 *           at addr. whole: it goes all at once or not at all (a block the
 *           pool cannot free in part, or a mapping smaller than a run, which
 *           then goes from FP_SMALL_RUN_PAGES); anything else goes in runs of
 *           FP_RUN_PAGES or more.
 *  detach:  takes the range out of the address space (svcUnmapProcessCodeMemory);
 *           *source is where its pages can be read now. Fails when the kernel
 *           refuses: pages lent to IPC or a device stay.
 *  attach:  puts it back as it was.
 *  release: gives the pages up for good; the range now refaults from the file.
 *  usable:  optional: whether pages of this source can go now -- the caller
 *           must be able to read it back (an open file, within its limit).
 *  verify:  optional, for the debugging mode: compares with the file itself.
 *  expired: the time budget is spent.
 */
struct fp_reclaim_ops
{
    int (*piece)( void *ctx, uintptr_t addr, uintptr_t limit, uintptr_t *start, size_t *size, int *whole,
                  uintptr_t *next );
    int (*detach)( void *ctx, uintptr_t addr, size_t size, const void **source );
    void (*attach)( void *ctx, uintptr_t addr, size_t size, const void *source );
    int (*release)( void *ctx, uintptr_t addr, size_t size, const void *source );
    int (*usable)( void *ctx, struct fp_source *source );
    int (*verify)( void *ctx, struct fp_source *source, uint64_t offset, const void *data, size_t size );
    int (*expired)( void *ctx );
};

/* Steps 3 to 5 for one run of pages the in-place fingerprints said match. */
static inline size_t fp_try_free( struct fp_store *store, struct fp_extent *ext, unsigned int first,
                                  unsigned int count, const struct fp_reclaim_ops *ops, void *ctx )
{
    uintptr_t addr = fp_extent_page_addr( ext ) + (uintptr_t)first * FP_PAGE;
    size_t size = (size_t)count * FP_PAGE;
    const void *source;
    unsigned int i;

    if (ops->detach( ctx, addr, size, &source ))
    {
        store->st.busy++;
        return 0;
    }
    /* Step 4: again, on pages nobody can write to now. A write that landed
     * after the in-place check would otherwise be lost. */
    for (i = 0; i < count; i++)
    {
        if (fp_hash( (const char *)source + (size_t)i * FP_PAGE, FP_PAGE ) == ext->hashes[first + i]) continue;
        ops->attach( ctx, addr, size, source );
        fp_mark_dirty( store, ext, first + i );
        store->st.raced++;
        return 0;
    }
    store->st.hash_bytes += size;
    if (ops->verify && ops->verify( ctx, ext->source, ext->offset + (addr - ext->addr), source, size ))
    {
        ops->attach( ctx, addr, size, source );
        store->st.verify_failed++;
        for (i = 0; i < count; i++) fp_mark_dirty( store, ext, first + i );
        return 0;
    }
    if (ops->release( ctx, addr, size, source ))
    {
        ops->attach( ctx, addr, size, source );
        return 0;
    }
    fp_set_freed( store, addr, size, 1 );
    return size;
}

/* Gives up to target bytes, oldest reads first. Returns what was given up. */
static inline size_t fp_reclaim( struct fp_store *store, size_t target, uint64_t now,
                                 const struct fp_reclaim_ops *ops, void *ctx )
{
    struct fp_extent *ext, *next_ext;
    size_t freed = 0;

    store->st.reclaim_calls++;
    if (now < store->thrash_until_ns) return 0;
    LIST_FOR_EACH_ENTRY_SAFE( ext, next_ext, &store->fifo, struct fp_extent, fifo )
    {
        uintptr_t first = fp_extent_page_addr( ext ), end = first + (uintptr_t)ext->pages * FP_PAGE;
        uintptr_t cursor = first;
        unsigned int dirty = 0, tried = 0, i;

        if (freed >= target || ops->expired( ctx )) break;
        if (now - ext->read_ns < FP_MIN_AGE_NS) break;  /* the rest are younger */
        if (ext->hot_until_ns > now || ext->idle_until_ns > now || ext->pages < FP_SMALL_RUN_PAGES ||
            ext->source->written)
            continue;
        if (ops->usable && !ops->usable( ctx, ext->source )) continue;
        while (cursor < end && freed < target && !ops->expired( ctx ))
        {
            uintptr_t start, after;
            size_t size;
            int whole;
            unsigned int lo, hi, run;

            if (!ops->piece( ctx, cursor, end, &start, &size, &whole, &after ))
            {
                cursor = after > cursor ? after : cursor + FP_PAGE;
                continue;
            }
            if (start < cursor || start + size > end || (start | size) & FP_PAGE_MASK || !size)
            {
                cursor = start + size > cursor ? start + size : cursor + FP_PAGE;
                continue;
            }
            lo = (unsigned int)((start - first) / FP_PAGE);
            hi = lo + (unsigned int)(size / FP_PAGE);
            cursor = start + size;
            /* Step 2: in place, the cheap filter. */
            for (i = lo, run = 0; i <= hi; i++)
            {
                int clean = 0;
                if (i < hi && ext->hashes[i] != FP_DIRTY && !fp_bit( ext->freed_map, i ))
                {
                    clean = fp_hash( (const void *)(first + (uintptr_t)i * FP_PAGE), FP_PAGE ) == ext->hashes[i];
                    store->st.hash_bytes += FP_PAGE;
                    if (!clean) fp_mark_dirty( store, ext, i );
                }
                if (clean)
                {
                    run++;
                    continue;
                }
                if (run && !whole && run >= FP_RUN_PAGES)
                    freed += fp_try_free( store, ext, i - run, run, ops, ctx ), tried++;
                else if (run && whole && run == hi - lo && run >= FP_SMALL_RUN_PAGES)
                    freed += fp_try_free( store, ext, lo, run, ops, ctx ), tried++;
                run = 0;
                if (whole && i < hi) break;  /* all or nothing, and this one is out */
            }
        }
        /* Looked at to its end with nothing to try: the same pages would be
         * hashed again for nothing at the next refusal (FP_IDLE_NS). A try
         * that failed -- lent to the kernel, raced -- may do better soon. */
        if (cursor >= end && !tried) ext->idle_until_ns = now + FP_IDLE_NS;
        for (i = 0; i < ext->pages; i++) if (ext->hashes[i] == FP_DIRTY) dirty++;
        /* Nothing left that could go: the record is only a cost now. */
        if (dirty == ext->pages && !ext->freed) fp_extent_free( store, ext );
    }
    return freed;
}

/*
 * Reads [addr, addr + size) back into dst, a page-aligned buffer of the
 * caller's (never the program's memory), and checks every page against its
 * fingerprint. read reads from a source at an offset, all of it or failing.
 */
typedef int (*fp_read_fn)( void *ctx, struct fp_source *source, uint64_t offset, void *dst, size_t size );

static inline enum fp_fill_result fp_fill( struct fp_store *store, uintptr_t addr, size_t size, void *dst,
                                          fp_read_fn read, void *ctx )
{
    uintptr_t page = addr, end = addr + size;

    if ((addr | size) & FP_PAGE_MASK) return FP_FILL_NORECORD;
    while (page < end)
    {
        struct fp_extent *ext = fp_find( store, page );
        long i = ext ? fp_page_index( ext, page ) : -1;
        uintptr_t stop = page;
        unsigned int count, j;

        if (i < 0 || ext->hashes[i] == FP_DIRTY) return FP_FILL_NORECORD;
        /* One read for every run of the same extent: consecutive in the file too. */
        while (stop < end && (long)((stop - page) / FP_PAGE) + i < (long)ext->pages &&
               ext->hashes[i + (stop - page) / FP_PAGE] != FP_DIRTY)
            stop += FP_PAGE;
        count = (unsigned int)((stop - page) / FP_PAGE);
        if (read( ctx, ext->source, ext->offset + (page - ext->addr), (char *)dst + (page - addr),
                  (size_t)count * FP_PAGE ))
            return FP_FILL_IO;
        for (j = 0; j < count; j++)
            if (fp_hash( (char *)dst + (page - addr) + (size_t)j * FP_PAGE, FP_PAGE ) != ext->hashes[i + j])
            {
                store->st.mismatch++;
                return FP_FILL_MISMATCH;
            }
        store->st.hash_bytes += (unsigned long long)count * FP_PAGE;
        page = stop;
    }
    return FP_FILL_OK;
}

/* The source was opened for writing, renamed or deleted: nothing more is
 * recorded from it. Returns it if anything of it is given up or recorded,
 * for the caller to make resident (fp_freed_run) and then forget. */
static inline struct fp_source *fp_source_written( struct fp_store *store, const char *path )
{
    struct fp_source *source = fp_source_find( store, path );

    if (!source)
    {
        /* Recorded later it must not be either: remember it. */
        if ((source = fp_source_get( store, path ))) source->written = 1;
        return NULL;
    }
    source->written = 1;
    return source->extents || source->freed_pages || source->io ? source : NULL;
}

/* The first run of given-up pages of source, or 0. */
static inline int fp_freed_run( const struct fp_store *store, const struct fp_source *source,
                                uintptr_t *addr, size_t *size )
{
    struct rb_entry *cursor;

    for (cursor = rb_head( store->extents.root ); cursor; cursor = rb_next( cursor ))
    {
        const struct fp_extent *ext = RB_ENTRY_VALUE( cursor, const struct fp_extent, entry );
        unsigned int i, j;
        if (ext->source != source || !ext->freed) continue;
        for (i = 0; i < ext->pages && !fp_bit( ext->freed_map, i ); i++) {}
        for (j = i; j < ext->pages && fp_bit( ext->freed_map, j ); j++) {}
        *addr = fp_extent_page_addr( ext ) + (uintptr_t)i * FP_PAGE;
        *size = (size_t)(j - i) * FP_PAGE;
        return 1;
    }
    return 0;
}

static inline void fp_forget_source( struct fp_store *store, struct fp_source *source )
{
    struct fp_extent *ext, *next;
    LIST_FOR_EACH_ENTRY_SAFE( ext, next, &store->fifo, struct fp_extent, fifo )
        if (ext->source == source && !ext->freed) fp_extent_free( store, ext );
}

/*
 * How much of what is recorded still matches, for [FILEPAGE] clean_mb: the
 * one number that says whether a game keeps what it reads as it was read.
 * Up to budget pages from where the last survey stopped; readable says how
 * much of the memory from addr can be read now.
 */
static inline void fp_survey( struct fp_store *store, unsigned int budget,
                              size_t (*readable)( void *ctx, uintptr_t addr, size_t size ), void *ctx )
{
    struct fp_extent *ext = fp_find_overlap( store, store->survey_cursor, UINTPTR_MAX );
    unsigned long long pages = 0, clean = 0, dirty = 0, zero = 0;
    int wrapped = 0;

    while (pages < budget)
    {
        uintptr_t first, page;
        unsigned int i;

        if (!ext)
        {
            if (wrapped || !store->extent_count) break;
            wrapped = 1;
            ext = fp_find_overlap( store, 0, UINTPTR_MAX );
            continue;
        }
        first = fp_extent_page_addr( ext );
        for (i = 0; i < ext->pages && pages < budget; i++)
        {
            page = first + (uintptr_t)i * FP_PAGE;
            if (page < store->survey_cursor && !wrapped) continue;
            if (fp_bit( ext->freed_map, i )) continue;
            pages++;
            if (ext->hashes[i] == FP_DIRTY)
            {
                dirty++;
                continue;
            }
            if (readable( ctx, page, FP_PAGE ) < FP_PAGE) continue;
            if (fp_hash( (const void *)page, FP_PAGE ) == ext->hashes[i])
            {
                clean++;
                if (fp_page_is_zero( (const void *)page )) zero++;
            }
            else
            {
                fp_mark_dirty( store, ext, i );
                dirty++;
            }
            store->st.hash_bytes += FP_PAGE;
        }
        store->survey_cursor = i < ext->pages ? first + (uintptr_t)i * FP_PAGE : ext->addr + ext->size;
        if (i >= ext->pages)
        {
            struct rb_entry *next = rb_next( &ext->entry );
            ext = next ? RB_ENTRY_VALUE( next, struct fp_extent, entry ) : NULL;
        }
    }
    store->st.survey_pages = pages;
    store->st.survey_clean = clean;
    store->st.survey_dirty = dirty;
    store->st.survey_zero = zero;
}

#endif
