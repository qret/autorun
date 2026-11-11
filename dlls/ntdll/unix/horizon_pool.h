/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Reusable storage for mapping objects and page-aligned backing memory.
 * The caller holds mapping_mutex. No live mapped pages may be returned. */
#ifndef HORIZON_POOL_H
#define HORIZON_POOL_H
#include <stdint.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>

/* The program's pages come from the bottom of the runtime's heap
 * (horizon-wine/source/native_heap.c, wine_nx_native_memalign_low), apart
 * from the GPU's buffers at its top. Undefined, as in the host tests, they
 * come from aligned_alloc. */
extern void *wine_nx_native_memalign_low( size_t alignment, size_t size ) __attribute__((weak));

static inline void *horizon_pool_heap_alloc( size_t align, size_t size )
{
    return wine_nx_native_memalign_low ? wine_nx_native_memalign_low( align, size ) : aligned_alloc( align, size );
}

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
};

/* Arena pages, or NULL for a request larger than an arena or an allocation
 * failure, which horizon_pages_alloc_any serves instead. Each arena is independent of
 * the general heap's small allocation metadata. */
static inline void *horizon_pages_alloc( struct horizon_page_pool *pool, size_t size )
{
    size_t pages = size / HORIZON_POOL_PAGE;
    size_t i;
    unsigned int j, run;
    if (!size || size % HORIZON_POOL_PAGE || pages > HORIZON_POOL_PAGES) return NULL;
    for (i = 0; i < pool->capacity; i++)
    {
        struct horizon_page_arena *arena = &pool->arenas[i];
        if (!arena->memory) continue;
        if (arena->free_pages < pages) continue;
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

        arena->memory = horizon_pool_heap_alloc( HORIZON_POOL_ARENA, HORIZON_POOL_ARENA );
        if (!arena->memory) return NULL;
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
    ptr = horizon_pool_heap_alloc( HORIZON_POOL_ARENA, rounded );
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
    if (!ptr && size && !(size % HORIZON_POOL_PAGE) && (ptr = horizon_pool_heap_alloc( HORIZON_POOL_PAGE, size )))
    {
        pool->shared++;
        pool->block_bytes += malloc_usable_size( ptr );
    }
    return ptr;
}

/* Returns zero for a direct allocation, which the caller must free normally. */
static inline int horizon_pages_free( struct horizon_page_pool *pool, void *ptr, size_t size )
{
    size_t i;

    if (!ptr || !size || size % HORIZON_POOL_PAGE) return 0;
    for (i = 0; i < pool->capacity; i++)
    {
        struct horizon_page_arena *arena = &pool->arenas[i];
        uintptr_t offset;

        if (!arena->memory) continue;
        offset = (uintptr_t)ptr - (uintptr_t)arena->memory;
        if (offset < HORIZON_POOL_ARENA && !(offset % HORIZON_POOL_PAGE) &&
            size <= HORIZON_POOL_ARENA - offset)
        {
            size_t pages = size / HORIZON_POOL_PAGE;
            memset( arena->used + offset / HORIZON_POOL_PAGE, 0, pages );
            arena->free_pages += pages;
            if (arena->free_pages == HORIZON_POOL_PAGES &&
                pool->active_arenas > HORIZON_POOL_RETAIN_EMPTY)
            {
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
    }
    return freed;
}
#endif
