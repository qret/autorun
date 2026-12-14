#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <stdbool.h>
#include <string.h>
#include <sys/reent.h>
#include "backing_heap.h"
#include "heap_snapshot.h"
#include "native_heap.h"
#ifdef WINE_NX_SHADER_ALLOC_CACHE
#include "shader_alloc_cache.h"
#endif

extern char *fake_heap_start, *fake_heap_end;
extern void *__real__sbrk_r( struct _reent *, ptrdiff_t );
extern void *__real__malloc_r( struct _reent *, size_t );
extern void *__real__calloc_r( struct _reent *, size_t, size_t );
extern void *__real__memalign_r( struct _reent *, size_t, size_t );
extern void *__real__realloc_r( struct _reent *, void *, size_t );
extern void __real__free_r( struct _reent *, void * );
extern struct mallinfo __real__mallinfo_r( struct _reent * );
extern size_t __real__malloc_usable_size_r( struct _reent *, void * );

/* Aligned storage grows down; newlib grows up. Both use newlib's recursive lock. */
static struct backing_block blocks[131072];
static struct backing_heap heap;
static uintptr_t backing_start = UINTPTR_MAX, backing_end;
enum { SMALL_FREE_CACHE_LIMIT = 16 * 1048576 };
static size_t cached_small_free;
static unsigned long long small_allocated, cached_allocated;
static size_t small_used;
static __thread unsigned int allocation_depth;
static int ballast_give( struct _reent *reent, size_t size );
static void *spill_alloc( size_t size, size_t alignment );
static unsigned int spill_slab_locked( const void *pointer );
static void spill_free_locked( void *pointer, unsigned int slab );
static size_t spill_size( unsigned int slab );

/* File pages (dlls/ntdll/unix/horizon.c): memory a game read from its files
 * and left as it was, given up -- the arenas that empties handed back to this
 * heap -- before the reserve goes; then memory it left untouched, compressed
 * into the segment held ahead for it. Only when mapping_mutex is free, and
 * never with this heap's lock held (wine_nx_native_memalign): the reclaim
 * takes virtmemLock, whose holders allocate. horizon.c refuses it as well
 * on a thread that holds a lock the reclaim may wait for. */
extern size_t horizon_file_pages_native_reclaim( size_t size ) __attribute__((weak));
static int file_pages_give( size_t size )
{
    return horizon_file_pages_native_reclaim && horizon_file_pages_native_reclaim( size ) > 0;
}

/* What a crash report says of the heap: Styx's shader compiler wrote
 * through the NULL it was given, and only the count tells that apart from a
 * fault of its own. Where the last refusal was: newlib's small heap (and the
 * slabs after it), or the aligned storage, a block of 64 KB and up. */
static unsigned int refusals;
static size_t refused_size;
static int refused_aligned;

static void note_refusal( size_t size, int aligned )
{
    __atomic_store_n( &refused_size, size, __ATOMIC_RELAXED );
    __atomic_store_n( &refused_aligned, aligned, __ATOMIC_RELAXED );
    __atomic_add_fetch( &refusals, 1, __ATOMIC_RELEASE );
}

int wine_nx_native_heap_refused_aligned( void )
{
    return __atomic_load_n( &refused_aligned, __ATOMIC_RELAXED );
}

unsigned int wine_nx_native_heap_refusals( size_t *last )
{
    unsigned int count = __atomic_load_n( &refusals, __ATOMIC_ACQUIRE );

    *last = __atomic_load_n( &refused_size, __ATOMIC_RELAXED );
    return count;
}

static size_t small_allocation_size( struct _reent *reent, void *pointer )
{
    /* Newlib's usable size excludes one word of the allocated chunk. */
    return pointer ? __real__malloc_usable_size_r( reent, pointer ) + sizeof(size_t) : 0;
}

void *wine_nx_native_malloc( struct _reent *reent, size_t size )
{
    void *result;
#ifdef WINE_NX_SHADER_ALLOC_CACHE
    if (!allocation_depth && wine_nx_shader_alloc_active &&
        (result = wine_nx_shader_alloc_take( size, 16 ))) return result;
retry:
#endif
    allocation_depth++;
    result = __real__malloc_r( reent, size );
    allocation_depth--;
#ifdef WINE_NX_SHADER_ALLOC_CACHE
    if (!result && !allocation_depth && wine_nx_shader_alloc_trim()) goto retry;
#endif
    if (!result && !allocation_depth && file_pages_give( size )) return wine_nx_native_malloc( reent, size );
    if (!result && !allocation_depth && size && (result = spill_alloc( size, 16 ))) return result;
    if (!result && !allocation_depth && ballast_give( reent, size )) return wine_nx_native_malloc( reent, size );
    if (!allocation_depth && result)
        __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );
    else if (!allocation_depth && size) note_refusal( size, 0 );
    return result;
}

void *wine_nx_native_calloc( struct _reent *reent, size_t count, size_t size )
{
    void *result;
#ifdef WINE_NX_SHADER_ALLOC_CACHE
    if (!allocation_depth && wine_nx_shader_alloc_active && size && count <= SIZE_MAX / size &&
        (result = wine_nx_shader_alloc_take( count * size, 16 )))
    {
        memset( result, 0, count * size );
        return result;
    }
retry:
#endif
    allocation_depth++;
    result = __real__calloc_r( reent, count, size );
    allocation_depth--;
#ifdef WINE_NX_SHADER_ALLOC_CACHE
    if (!result && size && count <= SIZE_MAX / size && !allocation_depth && wine_nx_shader_alloc_trim()) goto retry;
#endif
    if (!result && !allocation_depth && size && count <= SIZE_MAX / size && file_pages_give( count * size ))
        return wine_nx_native_calloc( reent, count, size );
    if (!result && !allocation_depth && size && count && count <= SIZE_MAX / size &&
        (result = spill_alloc( count * size, 16 )))
    {
        memset( result, 0, count * size );
        return result;
    }
    if (!result && !allocation_depth &&
        ballast_give( reent, size && count > SIZE_MAX / size ? SIZE_MAX : count * size ))
        return wine_nx_native_calloc( reent, count, size );
    if (!allocation_depth && result)
        __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );
    else if (!allocation_depth && count && size)
        note_refusal( count > SIZE_MAX / size ? SIZE_MAX : count * size, 0 );
    return result;
}

static size_t free_lower_bound_locked(void)
{
    uintptr_t floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    uintptr_t limit = heap.blocks ? heap.base + (size_t)heap.bottom * BACKING_UNIT : (uintptr_t)fake_heap_end;
    size_t available = (size_t)(heap.count - heap.bottom) * BACKING_UNIT - heap.used;
    if (limit > floor) available += limit - floor;
    return available;
}

/* An emergency reserve: one large block of the heap held back from everyone,
 * given back the moment an allocation fails, and taken again when the heap
 * has room. Megabonk lost its GPU with 187 MB free in pieces when the driver
 * and the game grew at once (see [MEMUSE]); a reserve given back
 * then is room in one piece. Keeping it from the game alone instead
 * left the game unable to load. */
#ifndef WINE_NX_BALLAST_SIZE
#define WINE_NX_BALLAST_SIZE (192 * (size_t)1048576)
#endif
/* Taken again only with this much more free beside it. */
#ifndef WINE_NX_BALLAST_MARGIN
#define WINE_NX_BALLAST_MARGIN (128 * (size_t)1048576)
#endif
/* FEX's code reserve: 16 MB of those 192, a block of its own, for FEX's code
 * alone. FEX's code buffers are 16 MB and up (fex/code_storage.h, MinChunk),
 * each an arena of one piece of this heap (fex_jit.c), and refused one of 16
 * MB FEX stops the game ("Couldn't allocate ... byte code buffer"). The
 * reserve went to whichever request failed first, and the game's pages had
 * it long before: Mewgenics, entering its first level, had 99 MB free in
 * pieces, the reserve gone in the menu, and stopped there for want of 16 MB
 * in one. So the game is given 176 MB back, and the rest
 * goes only to an arena's block of 16 MB or less (wine_nx_native_code_reserve_use,
 * fex_jit.c) that the heap, file pages given up and all, has no room for --
 * before the 176 MB, which then stays for the game. Taken again, first, when
 * the heap has room, as the 176 MB is: in all the reserve is 192 MB, as before.
 *
 * A block of the heap held back rather than an arena of FEX's made ahead:
 * an arena is one of the ten code memory objects Horizon has for the whole
 * system (box64_code_arena.h) and two reservations of address space, held
 * for good, and it would be counted as FEX's code. The block is 2 MB aligned
 * as the arenas' blocks are (FEX_ARENA_LARGE_ALIGNMENT): freed, it leaves a
 * hole any arena block up to its size fits, whatever the pieces around it.
 *
 * On for a game FEX runs, unless no-fex-code-reserve.txt is in its folder
 * (runtime.c); off, as before, the reserve is 192 MB in one block. */
#ifndef WINE_NX_CODE_RESERVE_SIZE
#define WINE_NX_CODE_RESERVE_SIZE (16 * (size_t)1048576)
#endif
#define WINE_NX_CODE_RESERVE_ALIGNMENT (2 * (size_t)1048576)
int wine_nx_native_code_reserve;
static void *code_reserve;
static unsigned int code_reserve_given, code_reserve_taken;
/* Set by fex_jit.c around an arena's block, as ballast_keep_depth is; and
 * whether the reserve went to this thread's request since. */
static __thread unsigned int code_reserve_depth, code_reserve_went;
static void *ballast;
/* The size of the block held: 192 MB, or 176 with FEX's code reserve beside it. */
static size_t ballast_size;
static unsigned int ballast_given, ballast_taken, ballast_kept;
static size_t ballast_last_request;
/* Set by a caller whose failure costs only time, around its allocation:
 * FEX's code arenas larger than its least (fex_jit.c), which halve their
 * size or have FEX clear its code cache and translate again. The reserve
 * went to whichever request failed first, and a 128 MB arena asked for ahead
 * of need could take most of it a moment before the game's pages or the GPU
 * driver needed it. */
static __thread unsigned int ballast_keep_depth;

/* Given back only for a request that could then fit: one larger than all
 * that would be free (a program asking for gigabytes to see what it gets,
 * a size gone wrong) would take the reserve and still fail. Nor for a
 * request made under wine_nx_native_ballast_keep, which is only counted. */
static int ballast_give_locked( size_t size )
{
    if (!ballast || size > free_lower_bound_locked() + ballast_size) return 0;
    if (ballast_keep_depth)
    {
        ballast_kept++;
        return 0;
    }
    backing_free( &heap, ballast );
    __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
    ballast = NULL;
    __atomic_add_fetch( &ballast_given, 1, __ATOMIC_RELAXED );
    ballast_last_request = size;
    return 1;
}

/* Between keep(1) and keep(0) on this thread, a failed allocation does not
 * take the reserve; calls nest. */
void wine_nx_native_ballast_keep( int keep )
{
    if (keep) ballast_keep_depth++;
    else if (ballast_keep_depth) ballast_keep_depth--;
}

/* FEX's code reserve given back, for a block it can hold, to a request made
 * under wine_nx_native_code_reserve_use only; the caller asks the heap again. */
static int code_reserve_give_locked( size_t size, size_t alignment )
{
    if (!code_reserve || !code_reserve_depth || size > WINE_NX_CODE_RESERVE_SIZE ||
        alignment > WINE_NX_CODE_RESERVE_ALIGNMENT) return 0;
    backing_free( &heap, code_reserve );
    __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
    code_reserve = NULL;
    code_reserve_given++;
    code_reserve_went = 1;
    return 1;
}

/* Between use(1) and use(0) on this thread, a block of the aligned storage
 * the heap has no room for may take FEX's code reserve; calls nest. use(0)
 * says whether it went to this thread meanwhile. */
int wine_nx_native_code_reserve_use( int use )
{
    if (use)
    {
        if (!code_reserve_depth++) code_reserve_went = 0;
        return 0;
    }
    if (code_reserve_depth) code_reserve_depth--;
    return code_reserve_went;
}

/* For [MEMUSE] and FEX's refused arenas: 0 off, 1 held, 2 on but not held
 * (given, or not taken yet); what of the heap it holds, how often it was
 * given back. */
int wine_nx_native_code_reserve_state( size_t *held, unsigned int *given )
{
    int state;

    __malloc_lock( _REENT );
    state = !wine_nx_native_code_reserve ? 0 : code_reserve ? 1 : 2;
    if (held) *held = code_reserve ? WINE_NX_CODE_RESERVE_SIZE : 0;
    if (given) *given = code_reserve_given;
    __malloc_unlock( _REENT );
    return state;
}

/* For a crash report, which cannot take the heap's lock: how often the
 * reserve was given back, now. The log flusher's copy is from the last
 * [MEMUSE], up to ten seconds old: Fears to Fathom's crash came after it and
 * was said to have had the reserve "given back 0 times". */
unsigned int wine_nx_native_ballast_given( void )
{
    return __atomic_load_n( &ballast_given, __ATOMIC_RELAXED );
}

/* For [MEMUSE]: the size of the request the reserve last went to, and how
 * often a request under wine_nx_native_ballast_keep was refused it. */
void wine_nx_native_ballast_info( size_t *last_request, unsigned int *kept )
{
    __malloc_lock( _REENT );
    *last_request = ballast_last_request;
    *kept = ballast_kept;
    __malloc_unlock( _REENT );
}

static int ballast_give( struct _reent *reent, size_t size )
{
    int given;
    __malloc_lock( reent );
    given = ballast_give_locked( size );
    __malloc_unlock( reent );
    return given;
}

static void init_heap(void);

/* Small allocations once newlib has no room left. newlib grows only by sbrk,
 * up to the lowest block of the aligned storage, which grows down; a hole
 * among those blocks -- a block freed, the reserve given back, an arena the
 * page pool let go -- is out of its reach. Mewgenics ran out with 88 MB free
 * in one such hole: 53,765 requests under 1 KB refused, the runtime's own
 * records among them, while the memory the game was given in compressed
 * pages went back to holes like it. A request newlib
 * refuses is served from 64 KB slabs taken from the aligned storage, cut in
 * objects of one size (16 bytes to 32 KB, a power of two, so aligned to their
 * size); a larger one is a block of its own, freed as any. The slabs stay
 * slabs: their objects are kept for the next refusal. Nothing here runs
 * until newlib has refused. Under newlib's lock. */
#define SPILL_MIN_SHIFT 4
#define SPILL_CLASSES 12
static void *spill_free[SPILL_CLASSES];
static unsigned char spill_class[sizeof(blocks) / sizeof(blocks[0])];  /* class + 1 of a slab, by unit */
static unsigned int spill_slabs;
static unsigned long long spill_allocations;

static int spill_class_of( size_t size, size_t alignment )
{
    size_t want = size > alignment ? size : alignment;
    int c = 0;

    if (want > ((size_t)1 << (SPILL_MIN_SHIFT + SPILL_CLASSES - 1))) return -1;
    while (((size_t)1 << (SPILL_MIN_SHIFT + c)) < want) c++;
    return c;
}

/* The class + 1 of the slab pointer is in, or 0. */
static unsigned int spill_slab_locked( const void *pointer )
{
    uintptr_t address = (uintptr_t)pointer;

    if (!heap.blocks || address < heap.base || address - heap.base >= (size_t)heap.count * BACKING_UNIT) return 0;
    return spill_class[(address - heap.base) / BACKING_UNIT];
}

static void *spill_alloc_locked( size_t size, size_t alignment )
{
    uintptr_t floor;
    void *result;
    int c;

    init_heap();
    if (!heap.blocks || size > SIZE_MAX / 2) return NULL;
    floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    if ((c = spill_class_of( size ? size : 1, alignment )) < 0)
    {
        result = backing_alloc( &heap, floor, alignment > BACKING_UNIT ? alignment : BACKING_UNIT, size );
        if (!result) return NULL;
        __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
        spill_allocations++;
        return result;
    }
    if (!spill_free[c])
    {
        size_t object = (size_t)1 << (SPILL_MIN_SHIFT + c), at;
        unsigned char *slab = backing_alloc( &heap, floor, BACKING_UNIT, BACKING_UNIT );

        if (!slab) return NULL;
        __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
        spill_class[((uintptr_t)slab - heap.base) / BACKING_UNIT] = (unsigned char)(c + 1);
        spill_slabs++;
        for (at = BACKING_UNIT; at >= object; at -= object)
        {
            void *item = slab + at - object;
            memcpy( item, &spill_free[c], sizeof(void *) );
            spill_free[c] = item;
        }
    }
    result = spill_free[c];
    memcpy( &spill_free[c], result, sizeof(void *) );
    spill_allocations++;
    return result;
}

static void *spill_alloc( size_t size, size_t alignment )
{
    void *result;

    __malloc_lock( _REENT );
    result = spill_alloc_locked( size, alignment );
    __malloc_unlock( _REENT );
    return result;
}

static void spill_free_locked( void *pointer, unsigned int slab )
{
    memcpy( pointer, &spill_free[slab - 1], sizeof(void *) );
    spill_free[slab - 1] = pointer;
}

static size_t spill_size( unsigned int slab )
{
    return (size_t)1 << (SPILL_MIN_SHIFT + slab - 1);
}

void wine_nx_native_spill_stats( unsigned int *slabs, unsigned long long *allocations )
{
    __malloc_lock( _REENT );
    *slabs = spill_slabs;
    *allocations = spill_allocations;
    __malloc_unlock( _REENT );
}

static void cache_small_free_locked( size_t available )
{
    cached_small_free = available < SMALL_FREE_CACHE_LIMIT ? available : SMALL_FREE_CACHE_LIMIT;
    cached_allocated = __atomic_load_n( &small_allocated, __ATOMIC_RELAXED );
}

static void init_heap(void)
{
    uintptr_t start = ((uintptr_t)fake_heap_start + BACKING_UNIT - 1) & ~(uintptr_t)(BACKING_UNIT - 1);
    uintptr_t end = (uintptr_t)fake_heap_end & ~(uintptr_t)(BACKING_UNIT - 1);
    size_t count;
    if (heap.blocks || end <= start) return;
    count = (end - start) / BACKING_UNIT;
    if (count > sizeof(blocks) / sizeof(blocks[0])) count = sizeof(blocks) / sizeof(blocks[0]);
    backing_init( &heap, blocks, end - count * BACKING_UNIT, count );
    backing_end = end;
    __atomic_store_n( &backing_start, end, __ATOMIC_RELEASE );
}

static int owns_pointer( const void *pointer )
{
    return (uintptr_t)pointer >= __atomic_load_n( &backing_start, __ATOMIC_ACQUIRE ) &&
           (uintptr_t)pointer < backing_end;
}

void *__wrap__sbrk_r( struct _reent *reent, ptrdiff_t increment )
{
    void *result;
    uintptr_t current, limit;
    __malloc_lock( reent );
    current = (uintptr_t)__real__sbrk_r( reent, 0 );
    limit = heap.blocks ? heap.base + (size_t)heap.bottom * BACKING_UNIT : (uintptr_t)fake_heap_end;
    if (increment > 0 && (current > limit || (size_t)increment > limit - current))
    {
        reent->_errno = ENOMEM;
        result = (void *)-1;
    }
    else result = __real__sbrk_r( reent, increment );
    __malloc_unlock( reent );
    return result;
}

/* An aligned block the aligned storage has no room for is tried in newlib's
 * free room before the reserve goes (wine_nx_native_memalign), unless the
 * runtime turns it off (heap-aligned-in-small=0 in its configuration). How
 * often it was tried and how often newlib had the room, for [MEMUSE]. */
int wine_nx_native_aligned_small = 1;
static unsigned int aligned_small_tried, aligned_small_taken;

void wine_nx_native_aligned_small_stats( unsigned int *tried, unsigned int *taken )
{
    __malloc_lock( _REENT );
    *tried = aligned_small_tried;
    *taken = aligned_small_taken;
    __malloc_unlock( _REENT );
}

void *wine_nx_native_memalign( struct _reent *reent, size_t alignment, size_t size )
{
    void *result;
    uintptr_t floor;
    if (alignment < 4096 || (alignment & (alignment - 1)) || size < BACKING_UNIT)
    {
#ifdef WINE_NX_SHADER_ALLOC_CACHE
        if (!allocation_depth && wine_nx_shader_alloc_active &&
            (result = wine_nx_shader_alloc_take( size, alignment ))) return result;
retry:
#endif
        allocation_depth++;
        result = __real__memalign_r( reent, alignment, size );
        allocation_depth--;
#ifdef WINE_NX_SHADER_ALLOC_CACHE
        if (!result && !allocation_depth && wine_nx_shader_alloc_trim()) goto retry;
#endif
        if (!result && !allocation_depth && file_pages_give( size ))
            return wine_nx_native_memalign( reent, alignment, size );
        if (!result && !allocation_depth && size && alignment && !(alignment & (alignment - 1)) &&
            (result = spill_alloc( size, alignment )))
            return result;
        if (!result && !allocation_depth && ballast_give( reent, size ))
            return wine_nx_native_memalign( reent, alignment, size );
        if (!allocation_depth && result)
            __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );
        else if (!allocation_depth && size) note_refusal( size, 0 );
        return result;
    }
    __malloc_lock( reent );
    init_heap();
    floor = (uintptr_t)__real__sbrk_r( reent, 0 );
    result = heap.blocks ? backing_alloc( &heap, floor, alignment, size ) : NULL;
    /* File pages are given up with this heap's lock let go. Giving them up
     * holds mapping_mutex and takes libnx's virtmemLock (a restored chunk's
     * backing goes, free_backing); a thread made, or code mapped, holds
     * virtmemLock and allocates its records from this heap. With the lock
     * kept here the two waited for each other, and every thread that
     * allocated after them, the log flusher too (RE2). Once
     * this lock is no one's while they wait, the heap takes no other lock. */
    if (!result && heap.blocks && !allocation_depth)
    {
        __malloc_unlock( reent );
        file_pages_give( size );
        __malloc_lock( reent );
        /* newlib's break may have moved meanwhile, and another thread may have
         * freed blocks while the lock was let go: tried again whatever the
         * reclaim gave, before the reserve goes. */
        floor = (uintptr_t)__real__sbrk_r( reent, 0 );
        result = backing_alloc( &heap, floor, alignment, size );
    }
    /* FEX's code reserve before the game's: an arena's block it fits leaves
     * the 176 MB to the game (code_reserve). */
    if (!result && heap.blocks && code_reserve_give_locked( size, alignment ))
        result = backing_alloc( &heap, floor, alignment, size );
    /* Then newlib's free room, before the reserve goes: the aligned blocks
     * cannot use it, and it can be most of what is free. RE2 on VKD3D
     * had its GPU driver refused 5 MB with 148 MB free, 133 MB of
     * it newlib's. A block from there is newlib's to free
     * (owns_pointer) and counted as its. */
    if (!result && heap.blocks && !allocation_depth && wine_nx_native_aligned_small)
    {
        aligned_small_tried++;
        allocation_depth++;
        result = __real__memalign_r( reent, alignment, size );
        allocation_depth--;
        if (result)
        {
            aligned_small_taken++;
            __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );
            __malloc_unlock( reent );
            return result;
        }
        /* newlib may have moved its break before it gave up. */
        floor = (uintptr_t)__real__sbrk_r( reent, 0 );
    }
    if (!result && heap.blocks && ballast_give_locked( size )) result = backing_alloc( &heap, floor, alignment, size );
    if (result)
        __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
    else
    {
        reent->_errno = ENOMEM;
        note_refusal( size, 1 );
    }
    __malloc_unlock( reent );
    return result;
}

#ifdef WINE_NX_SHADER_ALLOC_CACHE
void wine_nx_native_free_cached( void *const *pointers, unsigned int count, size_t bytes )
{
    struct _reent *current_reent = _REENT;
    __malloc_lock( current_reent );
    for (unsigned int i = 0; i < count; i++) __real__free_r( current_reent, pointers[i] );
    __atomic_fetch_sub( &small_used, bytes, __ATOMIC_RELAXED );
    __malloc_unlock( current_reent );
}
#endif

void __wrap__free_r( struct _reent *reent, void *pointer )
{
    unsigned int slab;

    if (!owns_pointer( pointer ))
    {
        if (!allocation_depth && pointer)
        {
            size_t size = small_allocation_size( reent, pointer );
#ifdef WINE_NX_SHADER_ALLOC_CACHE
            if (wine_nx_shader_alloc_active && wine_nx_shader_alloc_put( pointer, size - sizeof(size_t) )) return;
#endif
            __atomic_fetch_sub( &small_used, size, __ATOMIC_RELAXED );
        }
        __real__free_r( reent, pointer );
        return;
    }
    __malloc_lock( reent );
    if ((slab = spill_slab_locked( pointer ))) spill_free_locked( pointer, slab );
    else
    {
        backing_free( &heap, pointer );
        __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
    }
    __malloc_unlock( reent );
}

size_t __wrap__malloc_usable_size_r( struct _reent *reent, void *pointer )
{
    unsigned int slab;
    size_t size;
    if (!owns_pointer( pointer )) return __real__malloc_usable_size_r( reent, pointer );
    __malloc_lock( reent );
    size = (slab = spill_slab_locked( pointer )) ? spill_size( slab ) : backing_size( &heap, pointer );
    __malloc_unlock( reent );
    return size;
}

void *wine_nx_native_realloc( struct _reent *reent, void *pointer, size_t size )
{
    void *result;
    size_t previous;
    unsigned int slab;
    if (!owns_pointer( pointer ))
    {
        previous = allocation_depth ? 0 : small_allocation_size( reent, pointer );
#ifdef WINE_NX_SHADER_ALLOC_CACHE
        if (!allocation_depth && wine_nx_shader_alloc_active && size)
        {
            size_t usable = pointer ? previous - sizeof(size_t) : 0;
            if (size <= usable && usable <= 65536 && size > usable / 2) return pointer;
            if ((result = wine_nx_shader_alloc_take( size, 16 )))
            {
                if (pointer) memcpy( result, pointer, size < usable ? size : usable );
                __wrap__free_r( reent, pointer );
                return result;
            }
        }
retry:
#endif
        allocation_depth++;
        result = __real__realloc_r( reent, pointer, size );
        allocation_depth--;
#ifdef WINE_NX_SHADER_ALLOC_CACHE
        if (!result && size && !allocation_depth && wine_nx_shader_alloc_trim()) goto retry;
#endif
        /* A failed realloc keeps the old block, so it can be asked again; the
         * malloc newlib makes inside it is too deep to give the reserve. */
        if (!result && size && !allocation_depth && file_pages_give( size ))
            return wine_nx_native_realloc( reent, pointer, size );
        /* Then a slab, as malloc does, before the reserve: Mesa's shader
         * compiler (nv50_ir's DynArray) grew a list to 16 KB, newlib had no
         * room, the 192 MB reserve went back for it into a hole newlib could
         * not reach either, and the next refusal was NULL to a caller that
         * wrote through it, with 345 MB free (Mewgenics).
         * The old block is newlib's: previous is its chunk, one word more
         * than it holds. */
        if (!result && size && !allocation_depth && (result = spill_alloc( size, 16 )))
        {
            if (pointer)
            {
                size_t usable = previous - sizeof(size_t);
                memcpy( result, pointer, size < usable ? size : usable );
                __wrap__free_r( reent, pointer );
            }
            return result;
        }
        if (!result && size && !allocation_depth && ballast_give( reent, size ))
            return wine_nx_native_realloc( reent, pointer, size );
        if (!allocation_depth && (result || !size))
            __atomic_fetch_add( &small_used, small_allocation_size( reent, result ) - previous, __ATOMIC_RELAXED );
        else if (!allocation_depth) note_refusal( size, 0 );
        return result;
    }
    if (!size) { __wrap__free_r( reent, pointer ); return NULL; }
    __malloc_lock( reent );
    if ((slab = spill_slab_locked( pointer )))
    {
        /* Moved, as newlib would: to newlib if it has room again. */
        previous = spill_size( slab );
        __malloc_unlock( reent );
        if (size <= previous && size > previous / 2) return pointer;
        if (!(result = wine_nx_native_malloc( reent, size ))) return NULL;
        memcpy( result, pointer, size < previous ? size : previous );
        __wrap__free_r( reent, pointer );
        return result;
    }
    previous = backing_size( &heap, pointer );
    result = backing_resize( &heap, pointer, size ) ? pointer : NULL;
    __malloc_unlock( reent );
    if (result) return result;
    if (!(result = wine_nx_native_memalign( reent, BACKING_UNIT, size ))) return NULL;
    memcpy( result, pointer, previous );
    __wrap__free_r( reent, pointer );
    return result;
}

struct mallinfo __wrap__mallinfo_r( struct _reent *reent )
{
    struct mallinfo info;
    size_t reserved;
    __malloc_lock( reent );
    info = __real__mallinfo_r( reent );
    cache_small_free_locked( info.fordblks > 0 ? info.fordblks : 0 );
    reserved = (size_t)(heap.count - heap.bottom) * BACKING_UNIT;
    info.arena += reserved;
    info.uordblks += heap.used;
    info.fordblks += reserved - heap.used;
    info.ordblks += heap.holes;
    __malloc_unlock( reent );
    return info;
}

bool __wrap_os_get_available_system_memory( uint64_t *available )
{
    size_t used;
    uint64_t capacity = (uintptr_t)fake_heap_end > (uintptr_t)fake_heap_start ?
                        (uintptr_t)fake_heap_end - (uintptr_t)fake_heap_start : 0;
    __malloc_lock( _REENT );
    used = heap.used + __atomic_load_n( &small_used, __ATOMIC_RELAXED );
    __malloc_unlock( _REENT );
    *available = used < capacity ? capacity - used : 0;
    return capacity != 0;
}

/* Takes the reserve when the heap has room for it and some to spare, FEX's
 * code reserve first; says how much of the heap the game's reserve holds (0
 * or all of it), how often it was given back and taken, and the largest free
 * piece of the heap. */
size_t wine_nx_native_ballast_tick( unsigned int *given, unsigned int *taken, size_t *largest )
{
    uintptr_t floor, limit;
    size_t held, wanted;
    int code = WINE_NX_CODE_RESERVE_SIZE && WINE_NX_CODE_RESERVE_SIZE < WINE_NX_BALLAST_SIZE &&
               wine_nx_native_code_reserve;
    int relaid = 0;
    __malloc_lock( _REENT );
    init_heap();
    /* The split changed -- the reserve was taken while the launcher ran, and
     * the game is FEX's, or not -- so the blocks are laid out again. The
     * game's is taken again without the margin, its room the block just let
     * go: with it, a game that had the heap down to less than the margin
     * beside the reserve before this tick would have the 176 MB instead,
     * until the heap had 304 MB free. FEX's 16 MB need
     * no such leave: the 192 let go are more than them and the margin. */
    wanted = WINE_NX_BALLAST_SIZE - (code ? WINE_NX_CODE_RESERVE_SIZE : 0);
    if (ballast && ballast_size != wanted)
    {
        backing_free( &heap, ballast );
        ballast = NULL;
        relaid = 1;
    }
    if (code_reserve && !code)
    {
        backing_free( &heap, code_reserve );
        code_reserve = NULL;
    }
    floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    if (code && !code_reserve && heap.blocks &&
        free_lower_bound_locked() >= WINE_NX_CODE_RESERVE_SIZE + WINE_NX_BALLAST_MARGIN &&
        (code_reserve = backing_alloc( &heap, floor, WINE_NX_CODE_RESERVE_ALIGNMENT, WINE_NX_CODE_RESERVE_SIZE )))
        code_reserve_taken++;
    if (!ballast && heap.blocks && (relaid || free_lower_bound_locked() >= wanted + WINE_NX_BALLAST_MARGIN) &&
        (ballast = backing_alloc( &heap, floor, BACKING_UNIT, wanted )))
    {
        ballast_size = wanted;
        ballast_taken++;
    }
    if (heap.blocks)
        __atomic_store_n( &backing_start, heap.base + (size_t)heap.bottom * BACKING_UNIT, __ATOMIC_RELEASE );
    held = ballast ? ballast_size : 0;
    *given = ballast_given;
    *taken = ballast_taken;
    floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    limit = heap.blocks ? heap.base + (size_t)heap.bottom * BACKING_UNIT : (uintptr_t)fake_heap_end;
    *largest = heap.blocks ? backing_largest( &heap ) : 0;
    if (limit > floor && limit - floor > *largest) *largest = limit - floor;
    __malloc_unlock( _REENT );
    return held;
}

size_t wine_nx_native_heap_free_lower_bound(void)
{
    size_t available;
    __malloc_lock( _REENT );
    available = free_lower_bound_locked();
    __malloc_unlock( _REENT );
    return available;
}

size_t wine_nx_native_heap_free_estimate( size_t *lower_bound )
{
    unsigned long long allocated, spent;
    size_t available;
    __malloc_lock( _REENT );
    available = free_lower_bound_locked();
    if (lower_bound) *lower_bound = available;
    allocated = __atomic_load_n( &small_allocated, __ATOMIC_RELAXED );
    spent = allocated >= cached_allocated ? allocated - cached_allocated : ULLONG_MAX;
    if (spent < cached_small_free) available += cached_small_free - spent;
    __malloc_unlock( _REENT );
    return available;
}

size_t wine_nx_native_heap_free_exact(void)
{
    struct mallinfo info;
    size_t available, small_free;
    __malloc_lock( _REENT );
    info = __real__mallinfo_r( _REENT );
    small_free = info.fordblks > 0 ? info.fordblks : 0;
    available = free_lower_bound_locked() + small_free;
    cache_small_free_locked( small_free );
    __malloc_unlock( _REENT );
    return available;
}

void wine_nx_native_heap_note_small_allocation( size_t size )
{
    size_t charge = size < SMALL_FREE_CACHE_LIMIT - 64 ? size + 64 : SMALL_FREE_CACHE_LIMIT;
    __atomic_add_fetch( &small_allocated, charge, __ATOMIC_RELAXED );
}

void wine_nx_native_heap_stats( struct wine_nx_native_heap_stats *stats )
{
    uintptr_t floor, limit;
    struct mallinfo info;
    __malloc_lock( _REENT );
    info = __real__mallinfo_r( _REENT );
    floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    limit = heap.blocks ? heap.base + (size_t)heap.bottom * BACKING_UNIT : (uintptr_t)fake_heap_end;
    *stats = (struct wine_nx_native_heap_stats){
        .reserved = (size_t)(heap.count - heap.bottom) * BACKING_UNIT,
        .used = heap.used, .largest = backing_largest( &heap ),
        .gap = limit > floor ? limit - floor : 0, .holes = heap.holes,
        .small_free = info.fordblks, .small_largest = info.keepcost, .small_holes = info.ordblks
    };
    stats->free = stats->reserved - stats->used;
    if (stats->gap > stats->largest) stats->largest = stats->gap;
    stats->small_largest += stats->gap;
    stats->complete = horizon_heap_largest( (uintptr_t)fake_heap_start, floor, info.ordblks, &stats->small_largest );
    __malloc_unlock( _REENT );
}

/* The largest piece the aligned storage could give now, or the gap below it:
 * the line of a refused backing says it (2-9 MB refused with the
 * largest at 10 MB and ~413 MB free in the page pool). */
size_t wine_nx_native_heap_largest( void )
{
    uintptr_t floor, limit;
    size_t largest;
    __malloc_lock( _REENT );
    floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    limit = heap.blocks ? heap.base + (size_t)heap.bottom * BACKING_UNIT : (uintptr_t)fake_heap_end;
    largest = heap.blocks ? backing_largest( &heap ) : 0;
    if (limit > floor && limit - floor > largest) largest = limit - floor;
    __malloc_unlock( _REENT );
    return largest;
}

/* For [MEMUSE]: what newlib holds free, and how far it may still grow by sbrk
 * before the lowest block of the aligned storage. free_mb= counts the holes
 * among the aligned blocks as well, which newlib cannot reach: 345 MB were
 * free when it refused 16 KB. */
void wine_nx_native_small_room( size_t *small_free, size_t *gap )
{
    uintptr_t floor, limit;
    struct mallinfo info;
    __malloc_lock( _REENT );
    info = __real__mallinfo_r( _REENT );
    floor = (uintptr_t)__real__sbrk_r( _REENT, 0 );
    limit = heap.blocks ? heap.base + (size_t)heap.bottom * BACKING_UNIT : (uintptr_t)fake_heap_end;
    *small_free = info.fordblks > 0 ? (size_t)info.fordblks : 0;
    *gap = limit > floor ? limit - floor : 0;
    __malloc_unlock( _REENT );
}

#ifndef WINE_NX_SWAP_POC
void *__wrap__malloc_r( struct _reent *reent, size_t size )
{
    return wine_nx_native_malloc( reent, size );
}

void *__wrap__calloc_r( struct _reent *reent, size_t count, size_t size )
{
    return wine_nx_native_calloc( reent, count, size );
}

void *__wrap__memalign_r( struct _reent *reent, size_t alignment, size_t size )
{
    return wine_nx_native_memalign( reent, alignment, size );
}

void *__wrap__realloc_r( struct _reent *reent, void *pointer, size_t size )
{
    return wine_nx_native_realloc( reent, pointer, size );
}
#endif
