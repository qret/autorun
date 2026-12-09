/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Reusable storage for mapping objects and page-aligned backing memory.
 * The caller holds mapping_mutex. No live mapped pages may be returned. */
#ifndef HORIZON_POOL_H
#define HORIZON_POOL_H
#include <stdint.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>

/* The table is no limit: past it objects come from the heap, and "spilled"
 * counts those still live, so a log shows how many there really are. */
struct horizon_object_pool
{
    void *storage, *free;
    size_t size, count, used, spilled;
};

static inline void *horizon_object_alloc( struct horizon_object_pool *pool )
{
    void *ptr;
    if ((ptr = pool->free)) memcpy( &pool->free, ptr, sizeof(pool->free) );
    else if (pool->used < pool->count) ptr = (char *)pool->storage + pool->size * pool->used++;
    else
    {
        if ((ptr = calloc( 1, pool->size ))) pool->spilled++;
        return ptr;
    }
    memset( ptr, 0, pool->size );
    return ptr;
}

static inline void horizon_object_free( struct horizon_object_pool *pool, void *ptr )
{
    uintptr_t offset;
    if (!ptr) return;
    offset = (uintptr_t)ptr - (uintptr_t)pool->storage;
    if (offset < pool->size * pool->count && !(offset % pool->size))
    {
        memcpy( ptr, &pool->free, sizeof(pool->free) );
        pool->free = ptr;
    }
    else
    {
        free( ptr );
        pool->spilled--;
    }
}

#define HORIZON_POOL_PAGE 4096
#define HORIZON_POOL_PAGES 512
#define HORIZON_POOL_RETAIN_EMPTY 8
/* One arena is one kernel memory block, and is aligned like one: the pages an
 * alias takes as its source lose their mapping until the alias goes away, and
 * the kernel splits the block they sit in to do it, so a block must hold
 * nothing but arena pages. Sharing one with the general heap leaves another
 * thread's allocation unmapped under it. */
#define HORIZON_POOL_ARENA ((size_t)HORIZON_POOL_PAGES * HORIZON_POOL_PAGE)
struct horizon_page_arena
{
    unsigned char *memory;
    /* A slice of a block taken in whole (horizon_pages_adopt): the block as
     * malloc gave it, and its size. NULL for an arena of the pool's own. */
    unsigned char *block;
    size_t block_size;
    unsigned short free_pages;
    unsigned char used[HORIZON_POOL_PAGES];
};
struct horizon_page_pool
{
    struct horizon_page_arena *arenas;
    size_t capacity;
    unsigned int active_arenas, peak_arenas;
    unsigned long long hits, misses, reclaims, blocks, shared;
    /* What the blocks and shared pages outside the arenas hold now, as malloc
     * gave them ([MEMUSE]: the program's memory). */
    unsigned long long block_bytes;
    /* Which arena an address is in, by its 2 MB slot (every arena is aligned
     * so): arena index + 1, open addressing, at least two entries an arena.
     * NULL when there was no memory for it: the arenas are walked then. */
    uint32_t *index;
    size_t index_size;
};

/* ---- the arena of an address without a walk ----
 *
 * Every page given up or taken back asked which arena it is in, and the
 * answer was a walk of the whole array: 544 bytes an arena, 2048 places for
 * Mewgenics' ~1100 arenas, 8.5 us a walk on a PC with a cold cache
 * A compressed chunk asked three to five times
 * under mapping_mutex, and a block taken in walked it twice more on each
 * free. 16 KB of index for 2048 places finds it in a probe or two. */
static inline size_t horizon_pages_home( const struct horizon_page_pool *pool, uintptr_t slot )
{
    return (size_t)(((unsigned long long)slot * 0x9e3779b97f4a7c15ull) >> 32) & (pool->index_size - 1);
}

static inline uintptr_t horizon_pages_slot( const struct horizon_page_arena *arena )
{
    return (uintptr_t)arena->memory / HORIZON_POOL_ARENA;
}

static inline void horizon_pages_index_put( struct horizon_page_pool *pool, size_t i )
{
    size_t at = horizon_pages_home( pool, horizon_pages_slot( &pool->arenas[i] ) );

    while (pool->index[at]) at = (at + 1) & (pool->index_size - 1);
    pool->index[at] = (uint32_t)(i + 1);
}

/* The index made again for the arenas there are, twice as many places as the
 * array has (a power of two); none when there is no memory for it. */
static inline void horizon_pages_reindex( struct horizon_page_pool *pool )
{
    size_t size = 64, i;

    free( pool->index );
    pool->index = NULL;
    pool->index_size = 0;
    if (!pool->capacity || pool->capacity >= UINT32_MAX) return;
    while (size < 2 * pool->capacity) size *= 2;
    if (!(pool->index = calloc( size, sizeof(*pool->index) ))) return;
    pool->index_size = size;
    for (i = 0; i < pool->capacity; i++) if (pool->arenas[i].memory) horizon_pages_index_put( pool, i );
}

/* An arena given its memory: in the index, made anew when the array grew past it. */
static inline void horizon_pages_index_add( struct horizon_page_pool *pool, struct horizon_page_arena *arena )
{
    if (pool->index_size < 2 * pool->capacity) horizon_pages_reindex( pool );
    else horizon_pages_index_put( pool, (size_t)(arena - pool->arenas) );
}

/* An arena about to lose its memory: out of the index, the run after it
 * moved up where it may go (linear probing keeps no tombstones). */
static inline void horizon_pages_index_drop( struct horizon_page_pool *pool, const struct horizon_page_arena *arena )
{
    uint32_t entry = (uint32_t)(arena - pool->arenas) + 1;
    size_t mask = pool->index_size - 1, at, next, home;

    if (!pool->index) return;
    for (at = horizon_pages_home( pool, horizon_pages_slot( arena ) ); pool->index[at] != entry; at = (at + 1) & mask)
        if (!pool->index[at]) return;
    for (next = (at + 1) & mask; pool->index[next]; next = (next + 1) & mask)
    {
        home = horizon_pages_home( pool, horizon_pages_slot( &pool->arenas[pool->index[next] - 1] ) );
        /* It stays if its home lies after the gap, up to where it is. */
        if (at < next ? at < home && home <= next : at < home || home <= next) continue;
        pool->index[at] = pool->index[next];
        at = next;
    }
    pool->index[at] = 0;
}

/* Arena pages, or NULL for a request larger than an arena or an allocation
 * failure, which horizon_pages_alloc_any serves instead. Each arena is independent of
 * the general heap's small allocation metadata. */
static inline void *horizon_pages_alloc( struct horizon_page_pool *pool, size_t size )
{
    size_t pages = size / HORIZON_POOL_PAGE;
    size_t i;
    unsigned int j, run;
    unsigned int pass;
    if (!size || size % HORIZON_POOL_PAGE || pages > HORIZON_POOL_PAGES) return NULL;
    /* Arenas begun first, whole ones only then: a whole arena stays one, for
     * a 2 MB request or to go back to the heap, and the pieces the kernel
     * maps one by one pile up in the windows already split rather than
     * splitting new ones (the kernel's page tables). */
    for (pass = 0; pass < 2; pass++)
    for (i = 0; i < pool->capacity; i++)
    {
        struct horizon_page_arena *arena = &pool->arenas[i];
        if (!arena->memory) continue;
        if (arena->free_pages < pages) continue;
        if (pages < HORIZON_POOL_PAGES && (arena->free_pages == HORIZON_POOL_PAGES) != pass) continue;
        if (pages == HORIZON_POOL_PAGES && pass) break;
        for (j = run = 0; j < HORIZON_POOL_PAGES; j++)
        {
            run = arena->used[j] ? 0 : run + 1;
            if (run == pages)
            {
                unsigned int first = j + 1 - run;
                memset( arena->used + first, 1, pages );
                arena->free_pages -= pages;
                pool->hits++;
                return arena->memory + first * HORIZON_POOL_PAGE;
            }
        }
    }
    for (i = 0; i < pool->capacity; i++)
        if (!pool->arenas[i].memory) break;
    if (i == pool->capacity)
    {
        size_t capacity = pool->capacity ? pool->capacity * 2 : 32;
        struct horizon_page_arena *arenas;

        if (capacity <= pool->capacity || capacity > SIZE_MAX / sizeof(*arenas)) return NULL;
        if (!(arenas = realloc( pool->arenas, capacity * sizeof(*arenas) ))) return NULL;
        memset( arenas + pool->capacity, 0, (capacity - pool->capacity) * sizeof(*arenas) );
        pool->arenas = arenas;
        pool->capacity = capacity;
    }
    {
        struct horizon_page_arena *arena = &pool->arenas[i];

        arena->memory = aligned_alloc( HORIZON_POOL_ARENA, HORIZON_POOL_ARENA );
        if (!arena->memory) return NULL;
        horizon_pages_index_add( pool, arena );
        arena->free_pages = HORIZON_POOL_PAGES - pages;
        memset( arena->used, 1, pages );
        pool->active_arenas++;
        if (pool->active_arenas > pool->peak_arenas) pool->peak_arenas = pool->active_arenas;
        pool->misses++;
        pool->hits++;
        return arena->memory;
    }
}

static inline void *horizon_pages_alloc_dedicated( struct horizon_page_pool *pool, size_t size )
{
    void *ptr;
    size_t rounded;

    if (!size || size % HORIZON_POOL_PAGE || size > SIZE_MAX - (HORIZON_POOL_ARENA - 1)) return NULL;
    if ((ptr = horizon_pages_alloc( pool, size ))) return ptr;

    rounded = ((size + HORIZON_POOL_ARENA - 1) / HORIZON_POOL_ARENA) * HORIZON_POOL_ARENA;
    ptr = aligned_alloc( HORIZON_POOL_ARENA, rounded );
    if (ptr)
    {
        pool->blocks++;
        pool->block_bytes += malloc_usable_size( ptr );
    }
    return ptr;
}

/* The legacy fallback may share a kernel block with unrelated heap allocations. */
static inline void *horizon_pages_alloc_any( struct horizon_page_pool *pool, size_t size )
{
    void *ptr = horizon_pages_alloc_dedicated( pool, size );
    if (!ptr && size && !(size % HORIZON_POOL_PAGE) && (ptr = aligned_alloc( HORIZON_POOL_PAGE, size )))
    {
        pool->shared++;
        pool->block_bytes += malloc_usable_size( ptr );
    }
    return ptr;
}

static inline struct horizon_page_arena *horizon_pages_arena( struct horizon_page_pool *pool, const void *ptr )
{
    size_t i;

    if (pool->index)
    {
        uint32_t entry;

        for (i = horizon_pages_home( pool, (uintptr_t)ptr / HORIZON_POOL_ARENA ); (entry = pool->index[i]);
             i = (i + 1) & (pool->index_size - 1))
            if (horizon_pages_slot( &pool->arenas[entry - 1] ) == (uintptr_t)ptr / HORIZON_POOL_ARENA)
                return &pool->arenas[entry - 1];
        return NULL;
    }
    for (i = 0; i < pool->capacity; i++)
    {
        struct horizon_page_arena *arena = &pool->arenas[i];
        if (arena->memory && (uintptr_t)ptr - (uintptr_t)arena->memory < HORIZON_POOL_ARENA) return arena;
    }
    return NULL;
}

/* A block goes back to the heap in one piece, and only once no page of any of
 * its slices is in use: the pages of a slice are not a block malloc knows.
 * Its slices are where it is, one an arena on (horizon_pages_adopt), looked
 * up one by one: on each free in it with more than 8 arenas, two walks of
 * the whole array before. */
static inline size_t horizon_pages_drop_block( struct horizon_page_pool *pool, unsigned char *block )
{
    struct horizon_page_arena *arena = horizon_pages_arena( pool, block );
    size_t i, size = 0, count = arena && arena->block == block ? arena->block_size / HORIZON_POOL_ARENA : 0;

    for (i = 0; i < count; i++)
        if ((arena = horizon_pages_arena( pool, block + i * HORIZON_POOL_ARENA )) && arena->block == block &&
            arena->free_pages != HORIZON_POOL_PAGES)
            return 0;
    for (i = 0; i < count; i++)
    {
        if (!(arena = horizon_pages_arena( pool, block + i * HORIZON_POOL_ARENA )) || arena->block != block) continue;
        size = arena->block_size;
        horizon_pages_index_drop( pool, arena );
        memset( arena, 0, sizeof(*arena) );
        pool->active_arenas--;
        pool->reclaims++;
    }
    free( block );
    return size;
}

/* Takes a block of horizon_pages_alloc_dedicated, of which size bytes are in
 * use, into the pool as arenas, so that its pages can go back in part. The
 * caller has seen that the block is aligned and sized like arenas. */
static inline int horizon_pages_adopt( struct horizon_page_pool *pool, void *block, size_t size )
{
    size_t rounded = ((size + HORIZON_POOL_ARENA - 1) / HORIZON_POOL_ARENA) * HORIZON_POOL_ARENA;
    size_t count = rounded / HORIZON_POOL_ARENA, empty = 0, i, n;
    size_t held = malloc_usable_size( block );

    if (!size || size % HORIZON_POOL_PAGE || (uintptr_t)block % HORIZON_POOL_ARENA || held < rounded) return 0;
    for (i = 0; i < pool->capacity; i++) if (!pool->arenas[i].memory) empty++;
    if (empty < count)
    {
        size_t capacity = pool->capacity ? pool->capacity : 32;
        struct horizon_page_arena *arenas;

        while (capacity - pool->capacity + empty < count) capacity *= 2;
        if (capacity > SIZE_MAX / sizeof(*arenas)) return 0;
        if (!(arenas = realloc( pool->arenas, capacity * sizeof(*arenas) ))) return 0;
        memset( arenas + pool->capacity, 0, (capacity - pool->capacity) * sizeof(*arenas) );
        pool->arenas = arenas;
        pool->capacity = capacity;
    }
    for (i = n = 0; n < count; i++)
    {
        struct horizon_page_arena *arena = &pool->arenas[i];
        size_t used = size > n * HORIZON_POOL_ARENA ? (size - n * HORIZON_POOL_ARENA) / HORIZON_POOL_PAGE : 0;

        if (arena->memory) continue;
        if (used > HORIZON_POOL_PAGES) used = HORIZON_POOL_PAGES;
        arena->memory = (unsigned char *)block + n * HORIZON_POOL_ARENA;
        horizon_pages_index_add( pool, arena );
        arena->block = block;
        arena->block_size = rounded;
        arena->free_pages = (unsigned short)(HORIZON_POOL_PAGES - used);
        memset( arena->used, 1, used );
        n++;
    }
    pool->active_arenas += count;
    if (pool->active_arenas > pool->peak_arenas) pool->peak_arenas = pool->active_arenas;
    pool->block_bytes -= held < pool->block_bytes ? held : pool->block_bytes;
    return 1;
}

/* Returns zero for a direct allocation, which the caller must free normally.
 * Pages of a block taken in may run on into its next slices. */
static inline int horizon_pages_free( struct horizon_page_pool *pool, void *ptr, size_t size )
{
    struct horizon_page_arena *arena;

    if (!ptr || !size || size % HORIZON_POOL_PAGE) return 0;
    if ((arena = horizon_pages_arena( pool, ptr )) && arena->block)
    {
        unsigned char *block = arena->block, *cursor = ptr, *end = cursor + size;

        if ((uintptr_t)(cursor - block) % HORIZON_POOL_PAGE || end > block + arena->block_size) return 1;
        while (cursor < end)
        {
            size_t offset = (size_t)(cursor - block) % HORIZON_POOL_ARENA;
            size_t pages = (size_t)(end - cursor) / HORIZON_POOL_PAGE;

            arena = horizon_pages_arena( pool, cursor );
            if (pages > HORIZON_POOL_PAGES - offset / HORIZON_POOL_PAGE)
                pages = HORIZON_POOL_PAGES - offset / HORIZON_POOL_PAGE;
            memset( arena->used + offset / HORIZON_POOL_PAGE, 0, pages );
            arena->free_pages += pages;
            cursor += pages * HORIZON_POOL_PAGE;
        }
        if (pool->active_arenas > HORIZON_POOL_RETAIN_EMPTY) horizon_pages_drop_block( pool, block );
        return 1;
    }
    if (arena)
    {
        uintptr_t offset = (uintptr_t)ptr - (uintptr_t)arena->memory;

        if (!(offset % HORIZON_POOL_PAGE) && size <= HORIZON_POOL_ARENA - offset)
        {
            size_t pages = size / HORIZON_POOL_PAGE;
            memset( arena->used + offset / HORIZON_POOL_PAGE, 0, pages );
            arena->free_pages += pages;
            if (arena->free_pages == HORIZON_POOL_PAGES &&
                pool->active_arenas > HORIZON_POOL_RETAIN_EMPTY)
            {
                horizon_pages_index_drop( pool, arena );
                free( arena->memory );
                memset( arena, 0, sizeof(*arena) );
                pool->active_arenas--;
                pool->reclaims++;
            }
            return 1;
        }
    }
    {
        /* The caller frees it: a block or shared pages, or none of the pool's. */
        size_t held = malloc_usable_size( ptr );
        pool->block_bytes -= held < pool->block_bytes ? held : pool->block_bytes;
    }
    return 0;
}

static inline size_t horizon_pages_trim( struct horizon_page_pool *pool )
{
    size_t i;
    size_t freed = 0;
    for (i = 0; i < pool->capacity; i++)
    {
        struct horizon_page_arena *arena = &pool->arenas[i];
        if (!arena->memory || arena->free_pages != HORIZON_POOL_PAGES) continue;
        if (arena->block)
        {
            freed += horizon_pages_drop_block( pool, arena->block );
            continue;
        }
        horizon_pages_index_drop( pool, arena );
        free( arena->memory );
        memset( arena, 0, sizeof(*arena) );
        pool->active_arenas--;
        pool->reclaims++;
        freed += HORIZON_POOL_ARENA;
    }
    if (!pool->active_arenas)
    {
        free( pool->arenas );
        pool->arenas = NULL;
        pool->capacity = 0;
        free( pool->index );
        pool->index = NULL;
        pool->index_size = 0;
    }
    return freed;
}
#endif
