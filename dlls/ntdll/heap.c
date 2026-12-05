/*
 * Win32 heap functions
 *
 * Copyright 1996 Alexandre Julliard
 * Copyright 1998 Ulrich Weigand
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

#include <assert.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define RUNNING_ON_VALGRIND 0  /* FIXME */

#include "ntstatus.h"
#include "windef.h"
#include "winnt.h"
#include "winternl.h"
#include "ntdll_misc.h"
#include "wine/list.h"
#include "wine/debug.h"
#include "unix/horizon_heap_traps.h"

WINE_DEFAULT_DEBUG_CHANNEL(heap);

/* HeapCompatibilityInformation values */

#define HEAP_STD 0
#define HEAP_LAL 1
#define HEAP_LFH 2


/* undocumented RtlWalkHeap structure */

struct rtl_heap_entry
{
    LPVOID lpData;
    SIZE_T cbData; /* differs from PROCESS_HEAP_ENTRY */
    BYTE cbOverhead;
    BYTE iRegionIndex;
    WORD wFlags; /* value differs from PROCESS_HEAP_ENTRY */
    union {
        struct {
            HANDLE hMem;
            DWORD dwReserved[3];
        } Block;
        struct {
            DWORD dwCommittedSize;
            DWORD dwUnCommittedSize;
            LPVOID lpFirstBlock;
            LPVOID lpLastBlock;
        } Region;
    };
};

/* rtl_heap_entry flags, names made up */

#define RTL_HEAP_ENTRY_BUSY         0x0001
#define RTL_HEAP_ENTRY_REGION       0x0002
#define RTL_HEAP_ENTRY_BLOCK        0x0010
#define RTL_HEAP_ENTRY_UNCOMMITTED  0x1000
#define RTL_HEAP_ENTRY_COMMITTED    0x4000
#define RTL_HEAP_ENTRY_LFH          0x8000


/* header for heap blocks */

#define INITIAL_COMMIT_ALIGN  (0x400 * sizeof(void *))
#define REGION_ALIGN  0x10000
#define BLOCK_ALIGN   (2 * sizeof(void *))

struct DECLSPEC_ALIGN(8) block
{
    /* block size in multiple of BLOCK_ALIGN */
    WORD block_size;
    /* unused size (used block) / high size bits (free block) */
    WORD tail_size;
    /* offset to region base / first group block (LFH block) */
    WORD base_offset;
    BYTE block_type;
    BYTE block_flags;
};

C_ASSERT( sizeof(struct block) == 8 );

/* block specific flags */

#define BLOCK_FLAG_FREE        0x01
#define BLOCK_FLAG_PREV_FREE   0x02
#define BLOCK_FLAG_FREE_LINK   0x03
#define BLOCK_FLAG_LARGE       0x04
#define BLOCK_FLAG_LFH         0x80 /* block is handled by the LFH frontend */
#define BLOCK_FLAG_USER_INFO   0x08 /* user flags bits 3-6 */
#define BLOCK_FLAG_USER_MASK   0x78

#define BLOCK_USER_FLAGS( heap_flags ) (((heap_flags) >> 5) & BLOCK_FLAG_USER_MASK)
#define HEAP_USER_FLAGS( block_flags ) (((block_flags) & BLOCK_FLAG_USER_MASK) << 5)

/* entry to link free blocks in free lists */

struct DECLSPEC_ALIGN(BLOCK_ALIGN) entry
{
    struct block block;
    struct list entry;
};

C_ASSERT( sizeof(struct entry) == 2 * BLOCK_ALIGN );

typedef struct
{
    SIZE_T __pad[sizeof(SIZE_T) / sizeof(DWORD)];
    struct list           entry;      /* entry in heap large blocks list */
    SIZE_T                data_size;  /* size of user data */
    SIZE_T                block_size; /* total size of virtual memory block */
    void                 *user_value;
    struct block block;
} ARENA_LARGE;

/* block must be last and aligned */
C_ASSERT( sizeof(ARENA_LARGE) == offsetof(ARENA_LARGE, block) + sizeof(struct block) );
C_ASSERT( sizeof(ARENA_LARGE) == 4 * BLOCK_ALIGN );

#define BLOCK_TYPE_USED        'u'
#define BLOCK_TYPE_DEAD        'D'
#define BLOCK_TYPE_FREE        'F'
#define BLOCK_TYPE_LARGE       'L'

#define BLOCK_FILL_USED        0xbaadf00d
#define BLOCK_FILL_TAIL        0xab
#define BLOCK_FILL_FREE        0xfeeefeee

#define ROUND_ADDR(addr, mask) ((void *)((UINT_PTR)(addr) & ~(UINT_PTR)(mask)))
#define ROUND_SIZE(size, mask) ((((SIZE_T)(size) + (mask)) & ~(SIZE_T)(mask)))
#define FIELD_BITS(type, field) (sizeof(((type *)0)->field) * 8)
#define FIELD_MAX(type, field) (((SIZE_T)1 << FIELD_BITS(type, field)) - 1)

#define HEAP_MIN_BLOCK_SIZE   ROUND_SIZE(sizeof(struct entry) + BLOCK_ALIGN, BLOCK_ALIGN - 1)

C_ASSERT( sizeof(struct block) <= HEAP_MIN_BLOCK_SIZE );
C_ASSERT( sizeof(struct entry) <= HEAP_MIN_BLOCK_SIZE );

/* used block size is coded into block_size */
#define HEAP_MAX_USED_BLOCK_SIZE    (FIELD_MAX( struct block, block_size ) * BLOCK_ALIGN)
/* free block size is coded into block_size + tail_size */
#define HEAP_MAX_FREE_BLOCK_SIZE    (HEAP_MAX_USED_BLOCK_SIZE + (FIELD_MAX( struct block, tail_size ) << 16) * BLOCK_ALIGN)
/* subheap distance is coded into base_offset */
#define HEAP_MAX_BLOCK_REGION_SIZE  (FIELD_MAX( struct block, base_offset ) * REGION_ALIGN)

C_ASSERT( HEAP_MAX_USED_BLOCK_SIZE == 512 * 1024 * (sizeof(void *) / 4) - BLOCK_ALIGN );
C_ASSERT( HEAP_MAX_FREE_BLOCK_SIZE >= 128 * 1024 * 1024 * (sizeof(void *) / 4) - BLOCK_ALIGN );
C_ASSERT( HEAP_MAX_BLOCK_REGION_SIZE >= 128 * 1024 * 1024 * (sizeof(void *) / 4) - BLOCK_ALIGN );
C_ASSERT( HEAP_MAX_FREE_BLOCK_SIZE >= HEAP_MAX_BLOCK_REGION_SIZE );

/* minimum size to start allocating large blocks */
#define HEAP_MIN_LARGE_BLOCK_SIZE  (HEAP_MAX_USED_BLOCK_SIZE - 0x1000)

#define FREE_LIST_LINEAR_BITS 2
#define FREE_LIST_LINEAR_MASK ((1 << FREE_LIST_LINEAR_BITS) - 1)
#define FREE_LIST_COUNT ((FIELD_BITS( struct block, block_size ) - FREE_LIST_LINEAR_BITS + 1) * (1 << FREE_LIST_LINEAR_BITS) + 1)
/* for reference, update this when changing parameters */
C_ASSERT( FREE_LIST_COUNT == 0x3d );

typedef struct DECLSPEC_ALIGN(BLOCK_ALIGN) tagSUBHEAP
{
    SIZE_T __pad[sizeof(SIZE_T) / sizeof(DWORD)];
    SIZE_T block_size;
    SIZE_T data_size;
    struct list entry;
    void *user_value;
    struct block block;
} SUBHEAP;

/* block must be last and aligned */
C_ASSERT( sizeof(SUBHEAP) == offsetof(SUBHEAP, block) + sizeof(struct block) );
C_ASSERT( sizeof(SUBHEAP) == 4 * BLOCK_ALIGN );


/* LFH block size bins */

#define BIN_SIZE_MIN_0        0
#define BIN_SIZE_MIN_1    0x100
#define BIN_SIZE_MIN_2    0x200
#define BIN_SIZE_MIN_3    0x400
#define BIN_SIZE_MIN_4    0x800
#define BIN_SIZE_MIN_5   0x1000
#define BIN_SIZE_MIN_6   0x2000
#define BIN_SIZE_MIN_7   0x4000
#define BIN_SIZE_MAX     0x8000

#define BIN_SIZE_STEP_0                   (16)
#define BIN_SIZE_STEP_1  (BIN_SIZE_MIN_1 >> 4)
#define BIN_SIZE_STEP_2  (BIN_SIZE_MIN_2 >> 4)
#define BIN_SIZE_STEP_3  (BIN_SIZE_MIN_3 >> 4)
#define BIN_SIZE_STEP_4  (BIN_SIZE_MIN_4 >> 4)
#define BIN_SIZE_STEP_5  (BIN_SIZE_MIN_5 >> 4)
#define BIN_SIZE_STEP_6  (BIN_SIZE_MIN_6 >> 4)
#define BIN_SIZE_STEP_7  (BIN_SIZE_MIN_7 >> 4)

#define BLOCK_BIN_SIZE_N( n, bin )   (BIN_SIZE_MIN_##n + (bin + 1) * BIN_SIZE_STEP_##n)
#define BLOCK_SIZE_BIN_N( n, size )  (((size) - 1 - BIN_SIZE_MIN_##n) / BIN_SIZE_STEP_##n)

#define BLOCK_BIN_SIZE( bin )   ((bin) >= 0x80 ? ~(SIZE_T)0 : \
                                 (bin) >= 0x70 ? BLOCK_BIN_SIZE_N( 7, bin - 0x70 ) : \
                                 (bin) >= 0x60 ? BLOCK_BIN_SIZE_N( 6, bin - 0x60 ) : \
                                 (bin) >= 0x50 ? BLOCK_BIN_SIZE_N( 5, bin - 0x50 ) : \
                                 (bin) >= 0x40 ? BLOCK_BIN_SIZE_N( 4, bin - 0x40 ) : \
                                 (bin) >= 0x30 ? BLOCK_BIN_SIZE_N( 3, bin - 0x30 ) : \
                                 (bin) >= 0x20 ? BLOCK_BIN_SIZE_N( 2, bin - 0x20 ) : \
                                 (bin) >= 0x10 ? BLOCK_BIN_SIZE_N( 1, bin - 0x10 ) : \
                                 BLOCK_BIN_SIZE_N( 0, bin ))

#define BLOCK_SIZE_BIN( size )  ((size) > BIN_SIZE_MAX   ? 0x80 : \
                                 (size) > BIN_SIZE_MIN_7 ? 0x70 + BLOCK_SIZE_BIN_N( 7, size ) : \
                                 (size) > BIN_SIZE_MIN_6 ? 0x60 + BLOCK_SIZE_BIN_N( 6, size ) : \
                                 (size) > BIN_SIZE_MIN_5 ? 0x50 + BLOCK_SIZE_BIN_N( 5, size ) : \
                                 (size) > BIN_SIZE_MIN_4 ? 0x40 + BLOCK_SIZE_BIN_N( 4, size ) : \
                                 (size) > BIN_SIZE_MIN_3 ? 0x30 + BLOCK_SIZE_BIN_N( 3, size ) : \
                                 (size) > BIN_SIZE_MIN_2 ? 0x20 + BLOCK_SIZE_BIN_N( 2, size ) : \
                                 (size) > BIN_SIZE_MIN_1 ? 0x10 + BLOCK_SIZE_BIN_N( 1, size ) : \
                                 (size) <= BIN_SIZE_MIN_0 ?   0 : BLOCK_SIZE_BIN_N( 0, size ))

#define BLOCK_SIZE_BIN_COUNT    (BLOCK_SIZE_BIN( BIN_SIZE_MAX + 1 ) + 1)

/* macros sanity checks */
C_ASSERT( BLOCK_SIZE_BIN( 0 ) == 0 );
C_ASSERT( BLOCK_SIZE_BIN( 0x10 ) == 0 );
C_ASSERT( BLOCK_BIN_SIZE( 0 ) == BIN_SIZE_MIN_0 + 1 * BIN_SIZE_STEP_0 );
C_ASSERT( BLOCK_SIZE_BIN( 0x11 ) == 1 );
C_ASSERT( BLOCK_BIN_SIZE( 1 ) == BIN_SIZE_MIN_0 + 2 * BIN_SIZE_STEP_0 );
C_ASSERT( BLOCK_SIZE_BIN( BIN_SIZE_MAX ) == 0x7f );
C_ASSERT( BLOCK_BIN_SIZE( 0x7f ) == BIN_SIZE_MAX );
C_ASSERT( BLOCK_SIZE_BIN( BIN_SIZE_MAX + 1 ) == 0x80 );
C_ASSERT( BLOCK_BIN_SIZE( 0x80 ) == ~(SIZE_T)0 );

/* difference between block classes and all possible validation overhead must fit into block tail_size */
C_ASSERT( BIN_SIZE_STEP_7 + 3 * BLOCK_ALIGN <= FIELD_MAX( struct block, tail_size ) );

static BYTE affinity_mapping[] = {20,6,31,15,14,29,27,4,18,24,26,13,0,9,2,30,17,7,23,25,10,19,12,3,22,21,5,16,1,28,11,8};
static LONG next_thread_affinity;

/* a bin, tracking heap blocks of a certain size */
struct bin
{
    /* counters for LFH activation */
    LONG count_alloc;
    LONG count_freed;
    LONG enabled;

    /* list of groups with free blocks */
    SLIST_HEADER groups;

    /* array of affinity reserved groups, interleaved with other bins to keep
     * all pointers of the same affinity and different bin grouped together,
     * and pointers of the same bin and different affinity away from each other,
     * hopefully in separate cache lines.
     */
    struct group **affinity_group_base;
};

static inline struct group **bin_get_affinity_group( struct bin *bin, BYTE affinity )
{
    return bin->affinity_group_base + affinity * BLOCK_SIZE_BIN_COUNT;
}

struct heap
{                                  /* win32/win64 */
    DWORD_PTR        unknown1[2];   /* 0000/0000 */
    DWORD            ffeeffee;      /* 0008/0010 */
    DWORD            auto_flags;    /* 000c/0014 */
    DWORD_PTR        unknown2[7];   /* 0010/0018 */
    DWORD            unknown3[2];   /* 002c/0050 */
    DWORD_PTR        unknown4[3];   /* 0034/0058 */
    DWORD            flags;         /* 0040/0070 */
    DWORD            force_flags;   /* 0044/0074 */
    /* end of the Windows 10 compatible struct layout */

    LONG             compat_info;   /* HeapCompatibilityInformation / heap frontend type */
    struct list      entry;         /* Entry in process heap list */
    struct list      subheap_list;  /* Sub-heap list */
    struct list      large_list;    /* Large blocks list */
    SIZE_T           grow_size;     /* Size of next subheap for growing heap */
    SIZE_T           min_size;      /* Minimum committed size */
    DWORD            magic;         /* Magic number */
    DWORD            pending_pos;   /* Position in pending free requests ring */
    struct block   **pending_free;  /* Ring buffer for pending free requests */
    RTL_CRITICAL_SECTION cs;
    struct entry     free_lists[FREE_LIST_COUNT];
    struct bin      *bins;
    SUBHEAP          subheap;
};

/* subheap must be last and aligned */
C_ASSERT( sizeof(struct heap) == offsetof(struct heap, subheap) + sizeof(SUBHEAP) );
C_ASSERT( sizeof(struct heap) % BLOCK_ALIGN == 0 );
C_ASSERT( offsetof(struct heap, subheap) <= REGION_ALIGN - 1 );

#define HEAP_MAGIC       ((DWORD)('H' | ('E'<<8) | ('A'<<16) | ('P'<<24)))

#define HEAP_INITIAL_SIZE      0x10000
#define HEAP_INITIAL_GROW_SIZE 0x100000
#define HEAP_MAX_GROW_SIZE     0xfd0000

C_ASSERT( HEAP_MIN_LARGE_BLOCK_SIZE <= HEAP_INITIAL_GROW_SIZE );

#define MAX_FREE_PENDING     1024    /* max number of free requests to delay */

/* some undocumented flags (names are made up) */
#define HEAP_PRIVATE          0x00001000
#define HEAP_ADD_USER_INFO    0x00000100
#define HEAP_USER_FLAGS_MASK  0x00000f00
#define HEAP_PAGE_ALLOCS      0x01000000
#define HEAP_VALIDATE         0x10000000
#define HEAP_VALIDATE_ALL     0x20000000
#define HEAP_VALIDATE_PARAMS  0x40000000
#define HEAP_CHECKING_ENABLED 0x80000000

static struct heap *process_heap;  /* main process heap */

static NTSTATUS heap_free_block_lfh( struct heap *heap, ULONG flags, struct block *block, const void *fp );

/* check if memory range a contains memory range b */
static inline BOOL contains( const void *a, SIZE_T a_size, const void *b, SIZE_T b_size )
{
    const void *a_end = (char *)a + a_size, *b_end = (char *)b + b_size;
    return a <= b && b <= b_end && b_end <= a_end;
}

static inline UINT block_get_flags( const struct block *block )
{
    return block->block_flags;
}

static inline UINT block_get_type( const struct block *block )
{
    return block->block_type;
}

static inline void block_set_base( struct block *block, const void *base )
{
    const char *offset = ROUND_ADDR( block, REGION_ALIGN - 1 );
    block->base_offset = (offset - (char *)base) / REGION_ALIGN;
}

static inline void block_set_type( struct block *block, UINT type )
{
    block->block_type = type;
}

static inline SUBHEAP *block_get_subheap( const struct heap *heap, const struct block *block )
{
    char *offset = ROUND_ADDR( block, REGION_ALIGN - 1 );
    void *base = offset - (SIZE_T)block->base_offset * REGION_ALIGN;
    if (base != (void *)heap) return base;
    else return (SUBHEAP *)&heap->subheap;
}

static inline UINT block_get_overhead( const struct block *block )
{
    if (block_get_flags( block ) & BLOCK_FLAG_FREE) return sizeof(*block) + sizeof(struct list);
    return sizeof(*block) + block->tail_size;
}

/* return the size of a block, including its header */
static inline UINT block_get_size( const struct block *block )
{
    UINT block_size = block->block_size;
    if (block_get_flags( block ) & BLOCK_FLAG_FREE) block_size += (UINT)block->tail_size << 16;
    return block_size * BLOCK_ALIGN;
}

static inline void block_set_size( struct block *block, UINT block_size )
{
    block_size /= BLOCK_ALIGN;
    if (block_get_flags( block ) & BLOCK_FLAG_FREE) block->tail_size = block_size >> 16;
    block->block_size = block_size;
}

static inline void block_set_flags( struct block *block, BYTE clear, BYTE set )
{
    UINT block_size = block_get_size( block );
    block->block_flags &= ~clear;
    block->block_flags |= set;
    block_set_size( block, block_size );
}

static inline void *subheap_base( const SUBHEAP *subheap )
{
    return ROUND_ADDR( subheap, REGION_ALIGN - 1 );
}

static inline SIZE_T subheap_overhead( const SUBHEAP *subheap )
{
    return (char *)&subheap->block - (char *)subheap_base( subheap );
}

static inline SIZE_T subheap_size( const SUBHEAP *subheap )
{
    return subheap->block_size + subheap_overhead( subheap );
}

static inline const void *subheap_commit_end( const SUBHEAP *subheap )
{
    return (char *)(subheap + 1) + subheap->data_size;
}

static void subheap_set_bounds( SUBHEAP *subheap, char *commit_end, char *end )
{
    subheap->block_size = end - (char *)&subheap->block;
    subheap->data_size = commit_end - (char *)(subheap + 1);
}

static inline void *first_block( const SUBHEAP *subheap )
{
    return (void *)&subheap->block;
}

static inline const void *last_block( const SUBHEAP *subheap )
{
    return (char *)subheap_commit_end( subheap ) - sizeof(struct block);
}

static inline struct block *next_block( const SUBHEAP *subheap, const struct block *block )
{
    const char *data = (char *)(block + 1), *next, *last = last_block( subheap );
    next = (char *)block + block_get_size( block );
    if (!contains( data, last - (char *)data, next, sizeof(*block) )) return NULL;
    return (struct block *)next;
}

static inline BOOL check_subheap( const SUBHEAP *subheap, const struct heap *heap )
{
    if (subheap->user_value != heap) return FALSE;

    return contains( &subheap->block, subheap->block_size, subheap + 1, subheap->data_size );
}

static BOOL heap_validate( const struct heap *heap );

/* mark a block of memory as innacessible for debugging purposes */
static inline void valgrind_make_noaccess( void const *ptr, SIZE_T size )
{
#if defined(VALGRIND_MAKE_MEM_NOACCESS)
    VALGRIND_DISCARD( VALGRIND_MAKE_MEM_NOACCESS( ptr, size ) );
#elif defined(VALGRIND_MAKE_NOACCESS)
    VALGRIND_DISCARD( VALGRIND_MAKE_NOACCESS( ptr, size ) );
#endif
}

/* mark a block of memory as uninitialized for debugging purposes */
static inline void valgrind_make_writable( void const *ptr, SIZE_T size )
{
#if defined(VALGRIND_MAKE_MEM_UNDEFINED)
    VALGRIND_DISCARD( VALGRIND_MAKE_MEM_UNDEFINED( ptr, size ) );
#elif defined(VALGRIND_MAKE_WRITABLE)
    VALGRIND_DISCARD( VALGRIND_MAKE_WRITABLE( ptr, size ) );
#endif
}

/* mark a block of memory as free for debugging purposes */
static inline void mark_block_free( void *ptr, SIZE_T size, DWORD flags )
{
    if (flags & HEAP_FREE_CHECKING_ENABLED)
    {
        SIZE_T i;
        for (i = 0; i < size / sizeof(DWORD); i++) ((DWORD *)ptr)[i] = BLOCK_FILL_FREE;
    }
    valgrind_make_noaccess( ptr, size );
}

/* mark a block of memory as a tail block */
static inline void mark_block_tail( struct block *block, DWORD flags )
{
    char *tail = (char *)block + block_get_size( block ) - block->tail_size;
    if (flags & HEAP_TAIL_CHECKING_ENABLED)
    {
        valgrind_make_writable( tail, BLOCK_ALIGN );
        memset( tail, BLOCK_FILL_TAIL, BLOCK_ALIGN );
    }
    valgrind_make_noaccess( tail, BLOCK_ALIGN );
    if (flags & HEAP_ADD_USER_INFO)
    {
        if (flags & HEAP_TAIL_CHECKING_ENABLED || RUNNING_ON_VALGRIND) tail += BLOCK_ALIGN;
        valgrind_make_writable( tail, BLOCK_ALIGN );
        memset( tail, 0, BLOCK_ALIGN );
    }
}

/* initialize contents of a newly created block of memory */
static inline void initialize_block( struct block *block, SIZE_T old_size, SIZE_T size, DWORD flags )
{
    char *data = (char *)(block + 1);
    SIZE_T i, aligned_size;

    if (size <= old_size) return;

    if (flags & HEAP_ZERO_MEMORY)
    {
        aligned_size = ROUND_SIZE( size, sizeof(void *) - 1 );
        valgrind_make_writable( data + old_size, aligned_size - old_size );
        memset( data + old_size, 0, aligned_size - old_size );
        valgrind_make_noaccess( data + size, aligned_size - size );
    }
    else if (flags & HEAP_FREE_CHECKING_ENABLED)
    {
        valgrind_make_writable( data + old_size, size - old_size );
        i = ROUND_SIZE( old_size, sizeof(DWORD) - 1 ) / sizeof(DWORD);
        for (; i < size / sizeof(DWORD); ++i) ((DWORD *)data)[i] = BLOCK_FILL_USED;
    }
}

/* notify that a new block of memory has been allocated for debugging purposes */
static inline void valgrind_notify_alloc( void const *ptr, SIZE_T size, BOOL init )
{
#ifdef VALGRIND_MALLOCLIKE_BLOCK
    VALGRIND_MALLOCLIKE_BLOCK( ptr, size, 0, init );
#endif
}

/* notify that a block of memory has been freed for debugging purposes */
static inline void valgrind_notify_free( void const *ptr )
{
#ifdef VALGRIND_FREELIKE_BLOCK
    VALGRIND_FREELIKE_BLOCK( ptr, 0 );
#endif
}

static inline void valgrind_notify_resize( void const *ptr, SIZE_T size_old, SIZE_T size_new )
{
#ifdef VALGRIND_RESIZEINPLACE_BLOCK
    /* zero is not a valid size */
    VALGRIND_RESIZEINPLACE_BLOCK( ptr, size_old ? size_old : 1, size_new ? size_new : 1, 0 );
#endif
}

static void valgrind_notify_free_all( SUBHEAP *subheap, const struct heap *heap )
{
#ifdef VALGRIND_FREELIKE_BLOCK
    struct block *block;

    if (!RUNNING_ON_VALGRIND) return;
    if (!check_subheap( subheap, heap )) return;

    for (block = first_block( subheap ); block; block = next_block( subheap, block ))
    {
        if (block_get_flags( block ) & BLOCK_FLAG_FREE) continue;
        if (block_get_type( block ) == BLOCK_TYPE_USED) valgrind_notify_free( block + 1 );
    }
#endif
}

/* get the memory protection type to use for a given heap */
static inline ULONG get_protection_type( DWORD flags )
{
    return (flags & HEAP_CREATE_ENABLE_EXECUTE) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
}

static RTL_CRITICAL_SECTION_DEBUG process_heap_cs_debug =
{
    0, 0, NULL,  /* will be set later */
    { &process_heap_cs_debug.ProcessLocksList, &process_heap_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": main process heap section") }
};

static inline ULONG heap_get_flags( const struct heap *heap, ULONG flags )
{
    if (flags & (HEAP_TAIL_CHECKING_ENABLED | HEAP_FREE_CHECKING_ENABLED)) flags |= HEAP_CHECKING_ENABLED;
    flags &= HEAP_GENERATE_EXCEPTIONS | HEAP_NO_SERIALIZE | HEAP_ZERO_MEMORY | HEAP_REALLOC_IN_PLACE_ONLY | HEAP_CHECKING_ENABLED | HEAP_USER_FLAGS_MASK;
    return heap->flags | flags;
}

static inline void heap_lock( struct heap *heap, ULONG flags )
{
    if (flags & HEAP_NO_SERIALIZE) return;
    RtlEnterCriticalSection( &heap->cs );
}

static inline void heap_unlock( struct heap *heap, ULONG flags )
{
    if (flags & HEAP_NO_SERIALIZE) return;
    RtlLeaveCriticalSection( &heap->cs );
}

static void heap_set_status( const struct heap *heap, ULONG flags, NTSTATUS status )
{
    if (status == STATUS_NO_MEMORY && (flags & HEAP_GENERATE_EXCEPTIONS)) RtlRaiseStatus( status );
    if (status) RtlSetLastWin32ErrorAndNtStatusFromNtStatus( status );
}

/* HEAPTRAP: checks that name what spoils the heap when a block ends up in two
 * owners' hands, as Mewgenics' did (an earlier build failed on a free block of
 * the process heap's last free list, and stopped failing with the heap flags,
 * which hide a second free and a write after a free). The design is
 * This ntdll.dll reaches
 * a game only through fork-dlls, with fork-ntdll.txt in its folder (runtime.c,
 * runtime_prepare_arm64ec); every other game runs the DLL repository's.
 *
 * Without the heap flags they cost a few reads on the paths they guard and
 * allocate nothing, so the heap's layout and a correct program's run stay as
 * they were. An operation known to be wrong -- freeing a group block of
 * another heap or one whose bit says it is free already, handing out a group
 * block whose header is not free -- is refused, a free as Windows refuses a
 * bad one (FALSE, STATUS_INVALID_PARAMETER), where Wine would set a bit in
 * memory that is not that block's group. With the free check (heap-check.txt,
 * 0x20) a freed block waits in pending_free for 1024 frees, and beside the
 * ring lies who freed each block (struct heap_trap_free): a second free and a
 * block written to while it waited are told with that.
 *
 * Each line reads as an ERR of the heap channel with HEAPTRAP and its reason,
 * but goes to the log straight (heap_trap_line); the first 16 of each reason
 * are said, then the 32nd, the 64th... What the traps looked at and found is
 * counted as well (wine_nx_heap_traps), and the runtime writes those counts
 * as its own [HEAPTRAP] line (unix/horizon_heap_traps.h). */
enum heap_trap
{
    HEAP_TRAP_DOUBLE_FREE,      /* a block freed again: waiting in the ring, or free already */
    HEAP_TRAP_BAD_POINTER,      /* a pointer that is no block of this heap */
    HEAP_TRAP_UAF_WRITE,        /* a block written to while it waited in the ring */
    HEAP_TRAP_TAIL,             /* the 16 bytes past a block's data overwritten */
    HEAP_TRAP_LFH_NOT_FREE,     /* a group block about to be handed out whose header is not free */
    HEAP_TRAP_LFH_BIT,          /* a group block freed whose bit says it is free already */
    HEAP_TRAP_LFH_FOREIGN,      /* a group block freed whose group is not this heap's */
    HEAP_TRAP_UNLINK,           /* a free block leaving its list whose links do not point back */
    HEAP_TRAP_COUNT
};

C_ASSERT( HEAP_TRAP_COUNT == HEAP_TRAPS_REASONS );

/* The traps' counts, for the runtime (unix/horizon_heap_traps.h), with the
 * heap channel's flags, which tell whether an ERR of this file would be said:
 * The logs had none of its lines. */
struct heap_traps wine_nx_heap_traps = { HEAP_TRAPS_VERSION, .channel = &__wine_dbch_heap.flags };

/* A free's callers are looked at for all of the first HEAP_TRAP_LOOK_ALL
 * frees and then for one in HEAP_TRAP_LOOK_EVERY; the traps say they are in
 * at the HEAP_TRAP_ARMED_AT-th free and again at 1 << 20, when the loader's
 * frees are long past and the log is known to take lines (heap_trap_armed). */
#define HEAP_TRAP_LOOK_ALL 4096
#define HEAP_TRAP_LOOK_EVERY 64
#define HEAP_TRAP_ARMED_AT 4096

#define HEAP_TRAP_COUNT_UP(field) __atomic_store_n( &wine_nx_heap_traps.field, \
    __atomic_load_n( &wine_nx_heap_traps.field, __ATOMIC_RELAXED ) + 1, __ATOMIC_RELAXED )

/* A HEAPTRAP line, as an ERR of the heap channel reads ("0038:err:heap:
 * function HEAPTRAP ..."), written straight to the log the way loader.c's
 * [NXLDR] lines are (__wine_dbg_write): ERR lines of this file never
 * reached the log, while the loader's did, from the same ntdll.dll. No
 * channel's flags are asked. */
static void __attribute__((format(printf, 2, 3))) heap_trap_line( const char *function, const char *format, ... )
{
    char buffer[1024];
    va_list args;
    int len, more;

    len = snprintf( buffer, sizeof(buffer), "%04x:err:heap:%s ",
                    (unsigned int)HandleToULong( NtCurrentTeb()->ClientId.UniqueThread ), function );
    va_start( args, format );
    more = vsnprintf( buffer + len, sizeof(buffer) - len, format, args );
    va_end( args );
    /* cut short, still one line */
    if (more < 0 || len + more >= (int)sizeof(buffer))
    {
        len = sizeof(buffer) - 1;
        buffer[len - 1] = '\n';
    }
    else len += more;
    __atomic_add_fetch( &wine_nx_heap_traps.lines, 1, __ATOMIC_RELAXED );
    __wine_dbg_write( buffer, len );
}
#define TRAP(...) heap_trap_line( __func__, __VA_ARGS__ )

/* Who freed a block in the ring, kept beside pending_free (heap_trap_ring). */
struct heap_trap_free
{
    const void *ret0;     /* the return address into RtlFreeHeap's caller */
    const void *ret1;     /* and into that one's caller: the game's code for a free from x64 */
    ULONG64     head[2];  /* the block's first 16 bytes before the fill: a C++ object's vtable */
    DWORD       tid;
    DWORD       size;     /* block_get_size() at the free */
};

static inline struct heap_trap_free *heap_trap_ring( const struct heap *heap )
{
    return (struct heap_trap_free *)(heap->pending_free + MAX_FREE_PENDING);
}

/* This trap's count when the line is to be said, else 0. */
static unsigned int heap_trap_said( enum heap_trap trap )
{
    unsigned int count = __atomic_add_fetch( &wine_nx_heap_traps.said[trap], 1, __ATOMIC_RELAXED );
    return count <= 16 || !(count & (count - 1)) ? count : 0;
}

/* The return addresses of a heap function's caller (ret0) and of its caller
 * (ret1), from the frame record at fp, the function's own
 * (__builtin_frame_address). From x64 the call goes through an entry thunk:
 * FEX puts the x64 return address in lr and the thunk keeps it in its frame
 * record, so ret0 lies in the thunk and ret1 in the game.
 * Only frame records above fp and below the thread's stack base are read, so
 * a frame pointer that is none (an x64 rbp) gives NULL, never a fault. */
static inline BOOL heap_trap_frame_ok( const char *frame, const char *low, const char *high )
{
    /* Measured from the top, not as frame + 16 > high: a record near the
     * address space's end wraps that sum (one run walked to a frame record
     * at -8 on the main thread and read address 0). */
    return frame && !((ULONG_PTR)frame % sizeof(void *)) && frame >= low && frame < high &&
           (ULONG_PTR)(high - frame) >= 2 * sizeof(void *);
}

static void heap_trap_callers( const void *fp, const void **ret0, const void **ret1 )
{
    const NT_TIB *tib = &NtCurrentTeb()->Tib;
    const char *low = NtCurrentTeb()->DeallocationStack ? NtCurrentTeb()->DeallocationStack : tib->StackLimit;
    const char *high = tib->StackBase, *frame = fp, *next;

    *ret0 = *ret1 = NULL;
    if (!heap_trap_frame_ok( frame, low, high )) return;
    *ret0 = ((const void * const *)frame)[1];
    next = ((const void * const *)frame)[0];
    if (next <= frame || !heap_trap_frame_ok( next, low, high )) return;
    *ret1 = ((const void * const *)next)[1];
}

/* The offset of an address in the game's image, or -1. */
static LONG_PTR heap_trap_exe_offset( const void *addr )
{
    static const char *exe;
    static SIZE_T exe_size;
    const IMAGE_NT_HEADERS *nt;
    const char *base;

    /* The image stays where it is: the first look that finds it is kept. */
    if (!exe_size && (base = (const char *)NtCurrentTeb()->Peb->ImageBaseAddress) &&
        (nt = RtlImageNtHeader( (HMODULE)base )))
    {
        exe = base;
        exe_size = nt->OptionalHeader.SizeOfImage;
    }
    if (!exe_size || (const char *)addr < exe || (const char *)addr >= exe + exe_size) return -1;
    return (const char *)addr - exe;
}

/* An address as exe+offset when it lies in the game's image, else as is. */
static const char *heap_trap_where( const void *addr, char *buffer, size_t size )
{
    LONG_PTR offset = heap_trap_exe_offset( addr );

    if (offset >= 0) snprintf( buffer, size, "exe+%#x", (unsigned int)offset );
    else snprintf( buffer, size, "%p", addr );
    return buffer;
}

/* Four DWORDs at ptr, for a line. */
static const char *heap_trap_data( const void *ptr, char *buffer, size_t size )
{
    const DWORD *data = ptr;

    snprintf( buffer, size, "%08x %08x %08x %08x", (unsigned int)data[0], (unsigned int)data[1],
              (unsigned int)data[2], (unsigned int)data[3] );
    return buffer;
}

/* HEAPTRAP owners. Earlier traps caught Mewgenics writing far past two
 * arrays of its own, a mesh's vertices and its indices, each asked for two
 * elements: its mesh builder grows an
 * array only when the size equals the capacity, and counts with an "inc"
 * that takes no lock, so two threads building one mesh would leave the size
 * past the capacity and the array never grown again. Which threads built it
 * the traps could not say. Now, for the process heap with the heap flags
 * (heap-check.txt: the tail or the free check), each block the game asks for
 * has a record: who allocated it (thread, the game's return addresses,
 * size, when), the last reallocations of the array -- an array grows by
 * realloc, which moves a group block every time, and the record goes with
 * it -- and who freed it. A trap line about a block is followed by the
 * records of that block, of the one after it or of the nearest ones before
 * it (heap_owner_say, heap_owner_before). A reallocation by another thread
 * than the array's last is said when it happens (owner cross), and so is a
 * block handed out while its record says it is in use (owner again).
 *
 * The records lie in a table of their own, not in the heap: an overflow
 * writes past a block, where a record in its tail would be the first thing
 * it spoils, and the heap's layout stays as it was. Without the flags there
 * is no table, and each path costs one compare. The table holds
 * HEAP_OWNER_COUNT records of 80 bytes (10 MB) in sets of HEAP_OWNER_WAYS by
 * the block's address; in a full set the oldest freed record goes first,
 * then the oldest. A free marks its record and keeps it, so a second free or
 * a realloc of a freed block finds who freed it. No lock: a slot is taken by
 * a compare and swap of its key, and only the thread that holds a block
 * writes its record. "When" is the count of frees so far (frees). */
#define HEAP_OWNER_COUNT    (1 << 17)
#define HEAP_OWNER_WAYS     8
#define HEAP_OWNER_SITES    8192
#define HEAP_OWNER_DEPTH    HEAP_TRAPS_SITE_DEPTH
#define HEAP_OWNER_FRAMES   4       /* frame records walked to the game's first return address */
#define HEAP_OWNER_SCAN     160     /* pointers on the stack above it looked at for the next ones */
#define HEAP_OWNER_BACK     0x20000 /* how far before a block records are looked for (one run: tens of KB) */
#define HEAP_OWNER_BUSY     ((ULONG_PTR)1)
#define HEAP_OWNER_FREED    0x01    /* its block was freed */
#define HEAP_OWNER_NO_ALLOC 0x02    /* its array grew from a block that had no record */

/* The stack walk reads what lies on the stack, a sanitizer's poisoned
 * guards between a test's locals as well. */
#if defined(__GNUC__) || defined(__clang__)
#define HEAP_OWNER_NO_ASAN __attribute__((no_sanitize_address))
#else
#define HEAP_OWNER_NO_ASAN
#endif

struct heap_owner_event
{
    WORD  site;   /* in heap_owner_sites, 0 unknown */
    WORD  tid;
    DWORD size;   /* asked */
    DWORD when;   /* frees so far */
};

struct heap_owner
{
    ULONG_PTR block;      /* its block's header; 0 a free slot, HEAP_OWNER_BUSY being written */
    DWORD     threads;    /* bit (tid / 4) % 32 of each thread that allocated or reallocated it */
    WORD      reallocs;   /* all reallocations of the array */
    BYTE      kept;       /* of them in realloc[], the last ones */
    BYTE      flags;
    struct heap_owner_event alloc, realloc[3], freed;
};

struct heap_owner_site
{
    LONG  state;                  /* 0 free, 1 being written, 2 ready */
    unsigned int at[HEAP_OWNER_DEPTH];   /* the game's return addresses, offsets + 1, its own first */
    LONG  reallocs;
    LONG  cross;                  /* reallocations by another thread than the array's last */
    DWORD threads[2];             /* bit (tid / 4) % 64 of each thread that reallocated here */
};

static struct heap *heap_owner_heap;  /* the process heap with the flags, else NULL: no records */
static struct heap_owner *heap_owners;
static struct heap_owner_site *heap_owner_sites;

/* The table, for the process heap when it has the tail or the free check
 * (RtlCreateHeap); once. */
static void heap_owner_start( struct heap *heap )
{
    SIZE_T size = HEAP_OWNER_COUNT * sizeof(struct heap_owner) + HEAP_OWNER_SITES * sizeof(struct heap_owner_site);
    void *addr = NULL;

    if (heap_owner_heap || !(heap->flags & (HEAP_TAIL_CHECKING_ENABLED | HEAP_FREE_CHECKING_ENABLED))) return;
    if (NtAllocateVirtualMemory( NtCurrentProcess(), &addr, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE ))
        return;
    heap_owners = addr;
    heap_owner_sites = (struct heap_owner_site *)(heap_owners + HEAP_OWNER_COUNT);
    heap_owner_heap = heap;
}

static inline WORD heap_owner_tid(void)
{
    return HandleToULong( NtCurrentTeb()->ClientId.UniqueThread );
}

/* Whether ret, an address in the game's image, follows a call: a direct one
 * to the function callee lies in (the return address one frame in: it
 * starts before callee, less than 256 KB before; a stale pointer left on the
 * stack seldom calls that one), through a jmp to it if that is what it
 * calls (realloc's to _realloc_base), or an indirect one. */
static BOOL heap_owner_after_call( const unsigned char *ret, const unsigned char *callee )
{
    const unsigned char *target;
    int rel;

    if (heap_trap_exe_offset( ret ) < 8) return FALSE;
    if (ret[-5] == 0xe8)
    {
        memcpy( &rel, ret - 4, sizeof(rel) );
        target = (const unsigned char *)((ULONG_PTR)ret + rel);
        if (heap_trap_exe_offset( target ) >= 0 && heap_trap_exe_offset( target + 5 ) >= 0 && target[0] == 0xe9)
        {
            memcpy( &rel, target + 1, sizeof(rel) );
            target = (const unsigned char *)((ULONG_PTR)target + 5 + rel);
        }
        return target <= callee && callee - target < 0x40000;
    }
    if (ret[-6] == 0xff && ret[-5] == 0x15) return TRUE;                          /* call [rip+disp32] */
    if (ret[-2] == 0xff && ((ret[-1] & 0xf8) == 0xd0 || (ret[-1] & 0xf8) == 0x10)) return TRUE; /* reg, [reg] */
    if (ret[-3] == 0xff && ((ret[-2] & 0xf8) == 0x50 || ret[-2] == 0x14)) return TRUE; /* [reg+disp8], [sib] */
    if (ret[-4] == 0xff && ret[-3] == 0x54) return TRUE;                          /* [sib+disp8] */
    if (ret[-6] == 0xff && (ret[-5] & 0xf8) == 0x90) return TRUE;                 /* [reg+disp32] */
    if (ret[-7] == 0xff && ret[-6] == 0x94) return TRUE;                          /* [sib+disp32] */
    return FALSE;
}

/* The game's return addresses of a call into the heap whose frame is fp,
 * as offsets in its image + 1, 0 for none. The first lies in the frame
 * record of the entry thunk the x64 code came through (heap_trap_callers),
 * a few of the heap's own frames below it walked past (RtlReAllocateHeap's
 * call of RtlAllocateHeap). The x64 stack above that record has no frame
 * records: the next ones are pointers into the image that follow a call
 * (heap_owner_after_call), from the CRT's malloc or realloc out to the
 * game's code that called it. Only the thread's stack is read. */
static void HEAP_OWNER_NO_ASAN heap_owner_stack( const void *fp, unsigned int at[HEAP_OWNER_DEPTH] )
{
    const NT_TIB *tib = &NtCurrentTeb()->Tib;
    const char *low = NtCurrentTeb()->DeallocationStack ? NtCurrentTeb()->DeallocationStack : tib->StackLimit;
    const char *high = tib->StackBase, *frame = fp, *next, *stop;
    const unsigned char *ret = NULL, *value;
    const void * const *slot;
    LONG_PTR offset = -1;
    unsigned int i, n = 0;

    for (i = 0; i < HEAP_OWNER_DEPTH; i++) at[i] = 0;
    for (i = 0; i < HEAP_OWNER_FRAMES; i++)
    {
        if (!heap_trap_frame_ok( frame, low, high )) return;
        ret = ((const void * const *)frame)[1];
        if ((offset = heap_trap_exe_offset( ret )) >= 0) break;
        next = ((const void * const *)frame)[0];
        if (next <= frame) return;
        frame = next;
    }
    if (offset < 0) return;
    at[n++] = offset + 1;
    stop = (ULONG_PTR)(high - frame) > (2 + HEAP_OWNER_SCAN) * sizeof(void *) ? frame + (2 + HEAP_OWNER_SCAN) * sizeof(void *) : high;
    for (slot = (const void * const *)(frame + 2 * sizeof(void *)); (const char *)(slot + 1) <= stop; slot++)
    {
        value = *slot;
        if (value == ret || heap_trap_exe_offset( value ) < 8 || !heap_owner_after_call( value, ret )) continue;
        at[n++] = heap_trap_exe_offset( value ) + 1;
        ret = value;
        if (n == HEAP_OWNER_DEPTH) break;
    }
}

/* The site of these return addresses in heap_owner_sites, 0 when none or
 * the table is full. */
static WORD heap_owner_site( const unsigned int at[HEAP_OWNER_DEPTH] )
{
    struct heap_owner_site *site;
    ULONG64 hash = 0;
    unsigned int i, index;
    LONG state;

    if (!at[0]) return 0;
    for (i = 0; i < HEAP_OWNER_DEPTH; i++) hash = (hash + at[i]) * 0x9e3779b97f4a7c15ull;
    index = (unsigned int)((hash >> 32) % (HEAP_OWNER_SITES - 1)) + 1;
    for (i = 0; i < 64; i++, index = index % (HEAP_OWNER_SITES - 1) + 1)
    {
        site = heap_owner_sites + index;
        if (!(state = __atomic_load_n( &site->state, __ATOMIC_ACQUIRE )) &&
            __sync_bool_compare_and_swap( &site->state, 0, 1 ))
        {
            memcpy( site->at, at, sizeof(site->at) );
            __atomic_store_n( &site->state, 2, __ATOMIC_RELEASE );
            __atomic_add_fetch( &wine_nx_heap_traps.sites, 1, __ATOMIC_RELAXED );
            return index;
        }
        if (!state) state = __atomic_load_n( &site->state, __ATOMIC_ACQUIRE );
        if (state == 2 && !memcmp( site->at, at, sizeof(site->at) )) return index;
    }
    return 0;
}

static struct heap_owner *heap_owner_set( const void *block )
{
    ULONG64 hash = ((ULONG64)(ULONG_PTR)block >> 3) * 0x9e3779b97f4a7c15ull;
    return heap_owners + (unsigned int)((hash >> 32) % (HEAP_OWNER_COUNT / HEAP_OWNER_WAYS)) * HEAP_OWNER_WAYS;
}

static struct heap_owner *heap_owner_find( const void *block )
{
    struct heap_owner *set = heap_owner_set( block );
    unsigned int i;

    for (i = 0; i < HEAP_OWNER_WAYS; i++)
        if (__atomic_load_n( &set[i].block, __ATOMIC_ACQUIRE ) == (ULONG_PTR)block) return set + i;
    return NULL;
}

/* The last event of a record: its last reallocation, else its allocation. */
static const struct heap_owner_event *heap_owner_last( const struct heap_owner *owner )
{
    unsigned int kept = min( owner->kept, ARRAY_SIZE(owner->realloc) );
    return kept ? &owner->realloc[kept - 1] : &owner->alloc;
}

/* How much a record is worth keeping: a free slot least, then a freed
 * record, then one in use; the older the less. */
static ULONG64 heap_owner_worth( const struct heap_owner *owner, ULONG_PTR key )
{
    const struct heap_owner_event *last = heap_owner_last( owner );

    if (!key) return 0;
    if (owner->flags & HEAP_OWNER_FREED) return ((ULONG64)1 << 32) + owner->freed.when;
    return ((ULONG64)2 << 32) + last->when;
}

/* A slot for block's record, held (HEAP_OWNER_BUSY) until its key is
 * stored: its own old record, else the least worth keeping in its set. */
static struct heap_owner *heap_owner_take( const void *block )
{
    struct heap_owner *set = heap_owner_set( block ), *pick;
    ULONG_PTR key, pick_key;
    ULONG64 worth, pick_worth;
    unsigned int i, tries;

    for (tries = 0; tries < 4; tries++)
    {
        pick = NULL;
        pick_key = 0;
        pick_worth = ~(ULONG64)0;
        for (i = 0; i < HEAP_OWNER_WAYS; i++)
        {
            key = __atomic_load_n( &set[i].block, __ATOMIC_ACQUIRE );
            if (key == (ULONG_PTR)block)
            {
                pick = set + i;
                pick_key = key;
                break;
            }
            if (key == HEAP_OWNER_BUSY || (worth = heap_owner_worth( set + i, key )) >= pick_worth) continue;
            pick = set + i;
            pick_key = key;
            pick_worth = worth;
        }
        if (!pick) return NULL;
        if (!__sync_bool_compare_and_swap( &pick->block, pick_key, HEAP_OWNER_BUSY )) continue;
        if (pick_key && pick_key != (ULONG_PTR)block && !(pick->flags & HEAP_OWNER_FREED))
            HEAP_TRAP_COUNT_UP( owners_lost );
        return pick;
    }
    return NULL;
}

static void heap_owner_event_set( struct heap_owner_event *event, const unsigned int at[HEAP_OWNER_DEPTH], SIZE_T size )
{
    event->site = heap_owner_site( at );
    event->tid = heap_owner_tid();
    event->size = (ULONG64)size > 0xffffffff ? 0xffffffff : size;
    event->when = __atomic_load_n( &wine_nx_heap_traps.frees, __ATOMIC_RELAXED );
}

/* One event of a record, for a line: "alloc 0x50 by 0048 at #123 from
 * exe+0xd6d23c<exe+0xd6d1a6<exe+0xa00cff". */
static int heap_owner_event_text( const char *what, const struct heap_owner_event *event, char *out, int size )
{
    char site[64] = "-";

    if (size <= 0) return 0;
    if (event->site && event->site < HEAP_OWNER_SITES &&
        __atomic_load_n( &heap_owner_sites[event->site].state, __ATOMIC_ACQUIRE ) == 2)
        heap_traps_site( heap_owner_sites[event->site].at, site, sizeof(site) );
    return snprintf( out, size, "%s %#x by %04x at #%u from %s", what, (unsigned int)event->size,
                     (unsigned int)event->tid, (unsigned int)event->when, site );
}

/* A record, for a line: how the array came and grew, who freed it, how many
 * threads allocated and reallocated it. */
static void heap_owner_text( const struct heap_owner *owner, char *out, int size )
{
    unsigned int i, kept = min( owner->kept, ARRAY_SIZE(owner->realloc) );
    int len = 0;

    if (owner->flags & HEAP_OWNER_NO_ALLOC)
        len += snprintf( out + len, size - len, "alloc unknown (grew from a block with no record)" );
    else
        len += heap_owner_event_text( "alloc", &owner->alloc, out + len, size - len );
    if (owner->reallocs > kept && len < size)
        len += snprintf( out + len, size - len, "; %u reallocs, the last %u:", owner->reallocs, kept );
    for (i = 0; i < kept && len < size; i++)
    {
        len += snprintf( out + len, size - len, "; " );
        if (len < size) len += heap_owner_event_text( "realloc", &owner->realloc[i], out + len, size - len );
    }
    if ((owner->flags & HEAP_OWNER_FREED) && len < size)
    {
        len += snprintf( out + len, size - len, "; " );
        if (len < size) len += heap_owner_event_text( "freed", &owner->freed, out + len, size - len );
    }
    if (len < size)
        snprintf( out + len, size - len, "; %s, %u thread%s", owner->flags & HEAP_OWNER_FREED ? "freed" : "in use",
                  __builtin_popcount( owner->threads ), __builtin_popcount( owner->threads ) == 1 ? "" : "s" );
}

/* A block's record as a line after a trap's: "HEAPTRAP owner <context>
 * block <its header>: <record>". */
static void DECLSPEC_NOINLINE heap_owner_say( const void *block, const char *context )
{
    struct heap_owner *owner, copy;
    char text[640];

    if (!heap_owner_heap) return;
    if (!(owner = heap_owner_find( block )))
    {
        TRAP( "HEAPTRAP owner %s block %p: no record (not the game's, from before the records, or given up)\n",
              context, block );
        return;
    }
    copy = *owner;
    heap_owner_text( &copy, text, sizeof(text) );
    TRAP( "HEAPTRAP owner %s block %p: %s\n", context, block, text );
}

/* Whether the 16 bytes past a block's data, by its record's size, are still
 * the tail check's 0xab; a block in use only, and only when they lie before
 * limit, the block the trap names, which is mapped: a size that is not this
 * block's (a record torn by another thread) is not followed elsewhere
 * */
static const char *heap_owner_tail( const struct heap_owner *owner, const char *limit )
{
    const struct heap_owner_event *last = heap_owner_last( owner );
    const unsigned char *tail = (const unsigned char *)owner->block + sizeof(struct block) + last->size;
    unsigned int i;

    if (owner->flags & HEAP_OWNER_FREED) return "freed";
    if (!(heap_owner_heap->flags & HEAP_TAIL_CHECKING_ENABLED) || last->size >= HEAP_MIN_LARGE_BLOCK_SIZE ||
        (const char *)tail + BLOCK_ALIGN > limit)
        return "in use";
    for (i = 0; i < BLOCK_ALIGN; i++) if (tail[i] != BLOCK_FILL_TAIL) return "in use, its tail overwritten";
    return "in use, its tail whole";
}

/* The records before a block that a trap names, up to HEAP_OWNER_BACK:
 * the nearest of any; the nearest block in use with its tail overwritten,
 * if that one is not it -- what wrote over this one, if it was an overflow;
 * and the farthest such block, when another: where an overflow of tens of
 * KB began (indices over 0xD552B000-0xD5533000, a group of
 * blocks 0x60 and its neighbours, the block in use in it overwritten too).
 * Only the table is read for the addresses in between, and only a block in
 * use for its tail. */
static void DECLSPEC_NOINLINE heap_owner_before( const void *block, const char *trap, unsigned int count )
{
    static const char overwritten[] = "in use, its tail overwritten";
    const char *at, *start = block, *farthest = NULL, *state;
    struct heap_owner *owner, copy;
    char context[160];
    BOOL said = FALSE, nearest = FALSE;

    if (!heap_owner_heap) return;
    for (at = start - BLOCK_ALIGN; at >= start - HEAP_OWNER_BACK && at < start; at -= BLOCK_ALIGN)
    {
        if (!(owner = heap_owner_find( at ))) continue;
        copy = *owner;
        /* the key read again after the copy: a slot taken meanwhile is torn */
        if (copy.block != (ULONG_PTR)at || __atomic_load_n( &owner->block, __ATOMIC_ACQUIRE ) != (ULONG_PTR)at)
            continue;
        state = heap_owner_tail( &copy, start );
        if (!strcmp( state, overwritten ))
        {
            if (nearest)
            {
                farthest = at;
                continue;
            }
            nearest = TRUE;
        }
        else if (said) continue;
        snprintf( context, sizeof(context), "before %s #%u (%#x back, %s)", trap, count,
                  (unsigned int)(start - at), state );
        heap_owner_say( at, context );
        said = TRUE;
    }
    if (farthest)
    {
        snprintf( context, sizeof(context), "before %s #%u (%#x back, the farthest %s)", trap, count,
                  (unsigned int)(start - farthest), overwritten );
        heap_owner_say( farthest, context );
    }
    if (!said)
        TRAP( "HEAPTRAP owner before %s #%u block %p: no record within %#x before it\n", trap, count, block,
              HEAP_OWNER_BACK );
}

/* RtlAllocateHeap of the owner heap: a block handed out. One whose record
 * says it is in use is said (owner again); the game's gets its record,
 * another's only drops a stale one. The game's: one with a return address
 * in its image within HEAP_OWNER_FRAMES frames (Wine's own DLLs have none). */
static void DECLSPEC_NOINLINE heap_owner_alloc( const void *ptr, SIZE_T size, const void *fp )
{
    const struct block *block = (const struct block *)ptr - 1;
    struct heap_owner *owner;
    unsigned int at[HEAP_OWNER_DEPTH];
    char context[64];
    unsigned int count;

    if (block_get_flags( block ) & BLOCK_FLAG_LARGE) return;
    if ((owner = heap_owner_find( block )) && !(owner->flags & HEAP_OWNER_FREED))
    {
        count = __atomic_add_fetch( &wine_nx_heap_traps.owners_again, 1, __ATOMIC_RELAXED );
        if (count <= 16 || !(count & (count - 1)))
        {
            snprintf( context, sizeof(context), "again #%u (handed out while its record says in use)", count );
            heap_owner_say( block, context );
        }
    }
    heap_owner_stack( fp, at );
    if (!at[0])
    {
        if (owner) __sync_bool_compare_and_swap( &owner->block, (ULONG_PTR)block, 0 );
        return;
    }
    if (!(owner = heap_owner_take( block ))) return;
    memset( (char *)owner + sizeof(owner->block), 0, sizeof(*owner) - sizeof(owner->block) );
    heap_owner_event_set( &owner->alloc, at, size );
    owner->threads = 1u << ((owner->alloc.tid >> 2) % 32);
    __atomic_store_n( &owner->block, (ULONG_PTR)block, __ATOMIC_RELEASE );
    HEAP_TRAP_COUNT_UP( owners );
}

/* The site's count of threads that reallocated there, and of reallocations
 * by another thread than the array's last; the most of each, for the
 * [HEAPTRAP] line. */
static void heap_owner_site_count( WORD index, WORD tid, BOOL cross )
{
    struct heap_owner_site *site = heap_owner_sites + index;
    DWORD bit = 1u << ((tid >> 2) % 32), *word = &site->threads[((tid >> 2) / 32) % 2];
    unsigned int threads, crossed;

    if (!index || index >= HEAP_OWNER_SITES) return;
    __atomic_add_fetch( &site->reallocs, 1, __ATOMIC_RELAXED );
    if (!(__atomic_load_n( word, __ATOMIC_RELAXED ) & bit))
    {
        __atomic_or_fetch( word, bit, __ATOMIC_RELAXED );
        threads = __builtin_popcount( site->threads[0] ) + __builtin_popcount( site->threads[1] );
        if (threads > wine_nx_heap_traps.threads_most)
        {
            memcpy( wine_nx_heap_traps.threads_site, site->at, sizeof(site->at) );
            wine_nx_heap_traps.threads_most = threads;
        }
    }
    if (!cross) return;
    crossed = __atomic_add_fetch( &site->cross, 1, __ATOMIC_RELAXED );
    if (crossed > wine_nx_heap_traps.cross_most)
    {
        memcpy( wine_nx_heap_traps.cross_site, site->at, sizeof(site->at) );
        wine_nx_heap_traps.cross_most = crossed;
    }
}

/* A reallocation at the end of a record's; the last ones are kept. */
static void heap_owner_append( struct heap_owner *owner, const struct heap_owner_event *event )
{
    /* kept read once and bounded: two threads may append to one record at once */
    unsigned int kept = min( owner->kept, ARRAY_SIZE(owner->realloc) );

    if (kept == ARRAY_SIZE(owner->realloc))
    {
        memmove( owner->realloc, owner->realloc + 1, sizeof(owner->realloc) - sizeof(owner->realloc[0]) );
        kept--;
    }
    owner->realloc[kept] = *event;
    owner->kept = kept + 1;
    if (owner->reallocs < 0xffff) owner->reallocs++;
    owner->threads |= 1u << ((event->tid >> 2) % 32);
}

/* RtlReAllocateHeap of the owner heap, done: the array's record goes from
 * block old to block now (the same when it was resized in place) with this
 * reallocation, which for a moved block is the allocation RtlAllocateHeap
 * just recorded for it; the old block's record gets it too, as the free
 * that follows will say who freed it. A reallocation by another thread than
 * the array's last (owner cross) is said with the array's record. */
static void DECLSPEC_NOINLINE heap_owner_realloc( const struct block *old, const struct block *now, SIZE_T size,
                                                  const void *fp )
{
    struct heap_owner *from, *owner, copy;
    struct heap_owner_event event;
    unsigned int at[HEAP_OWNER_DEPTH];
    unsigned int count, last = 0;
    char text[640];
    BOOL cross;

    if (block_get_flags( now ) & BLOCK_FLAG_LARGE) return;
    from = heap_owner_find( old );
    if (!(owner = old == now ? from : heap_owner_find( now ))) return;
    if (old == now)
    {
        heap_owner_stack( fp, at );
        heap_owner_event_set( &event, at, size );
    }
    else
    {
        event = owner->alloc;
        if (from && !(from->flags & HEAP_OWNER_FREED))
        {
            owner->alloc = from->alloc;
            memcpy( owner->realloc, from->realloc, sizeof(owner->realloc) );
            owner->kept = from->kept;
            owner->reallocs = from->reallocs;
            owner->threads = from->threads;
            owner->flags = from->flags & HEAP_OWNER_NO_ALLOC;
        }
        else
        {
            memset( &owner->alloc, 0, sizeof(owner->alloc) );
            owner->kept = owner->reallocs = 0;
            owner->threads = 0;
            owner->flags = HEAP_OWNER_NO_ALLOC;
        }
    }
    if (owner->kept) last = heap_owner_last( owner )->tid + 1;
    else if (!(owner->flags & HEAP_OWNER_NO_ALLOC)) last = owner->alloc.tid + 1;
    cross = last && last != event.tid + 1u;
    heap_owner_append( owner, &event );
    if (from && from != owner && !(from->flags & HEAP_OWNER_FREED)) heap_owner_append( from, &event );
    heap_owner_site_count( event.site, event.tid, cross );
    if (!cross) return;
    count = __atomic_add_fetch( &wine_nx_heap_traps.cross, 1, __ATOMIC_RELAXED );
    if (count > 16 && (count & (count - 1))) return;
    copy = *owner;
    heap_owner_text( &copy, text, sizeof(text) );
    TRAP( "HEAPTRAP owner cross #%u block %p (was %p): reallocated by %04x, its last by %04x; %s\n",
          count, now, old, (unsigned int)event.tid, last - 1, text );
}

/* A free of the owner heap: its record says who freed it, and is kept. */
static void DECLSPEC_NOINLINE heap_owner_free( const struct block *block, const void *fp )
{
    struct heap_owner *owner;
    unsigned int at[HEAP_OWNER_DEPTH];

    if (!(owner = heap_owner_find( block ))) return;
    heap_owner_stack( fp, at );
    heap_owner_event_set( &owner->freed, at, block_get_size( block ) - sizeof(*block) - block->tail_size );
    __atomic_or_fetch( &owner->flags, HEAP_OWNER_FREED, __ATOMIC_RELEASE );
}

/* HEAPTRAP xmm6. Mewgenics' mesh builder keeps its
 * arrays' growth factor, the double 1.5, in xmm6 through its loops and grows
 * an array to its capacity times xmm6 with realloc. Traps saw arrays
 * "grown" to the size they had (alloc 0x50, then realloc 0x50) and an earlier build asked
 * for tens of GB: the factor in xmm6 was wrong, and nothing told where it
 * went wrong. A realloc by the game's code to no more than the block holds,
 * or to past 256 MB, is looked at here. x64 code calls RtlReAllocateHeap
 * through an entry thunk, which saves q6-q15 whole on the stack below its
 * frame record (stp q6, q7, [sp, #-0xb0]! ... add x29, sp, #0xa0): those are
 * the x64 caller's xmm6-xmm15 as they were at the call, and what it gets back.
 * The thunk is known by its code, word by word as clang emits it, before the
 * return address into it: "blr x9", and above that its prologue; without it
 * nothing below is read, and the first such realloc says the trap is blind
 * (the rest are only counted: [HEAPTRAP] xmm6 seen against framed). Beside
 * them, FEX's State.xmm[6], where FEX last put the guest's xmm6 when
 * translated code left the JIT (a compile, a helper, a syscall, an
 * exception): the thread's CpuStateFrame is EmulatorData[0] of its CPU area,
 * and State.xmm is laid out as SSE on a host without SVE256, as the Switch is
 * (HEAP_TRAP_FEX_XMM6, which tests/check_heap_traps.py checks against FEX's
 * CoreState.h). Box64 (winebox64ec, ThreadInit) keeps a thread of its own in
 * EmulatorData[0] and leaves [1] empty; FEX keeps its InternalThreadState in
 * [1], the frame lies inside it and points back to it (Core.cpp, CreateThread:
 * CurrentFrame->Thread). Only such a frame is read; any other says "-".
 *
 * Reading the line: q6 not 1.5 in the thunk means xmm6 was wrong in the x64
 * code before the call; FEX's state xmm6 the same wrong value means it came
 * back so from FEX's thread state; 1.5 in q6 at a realloc that did not grow
 * means the factor was not what the multiply read. q8-q15 are their low
 * halves: the kernel zeroes q0-q7 and q16-q31 when it switches a thread in a
 * system call, never q8-q15, and Mewgenics keeps 1/255
 * in xmm13 and 2^63 in xmm14 there.
 *
 * Lines are counted by the game's site (the caller of its realloc, from
 * heap_owner_stack): the first four of each, then the 8th, the 16th...; a
 * site not in the table shares one count, said 16 times, then at 32, 64...
 * Nothing is allocated and no lock taken: the sites lie in a table of their
 * own, taken by a compare and swap. */
#if defined(__arm64ec__) || defined(WINE_NX_HEAP_TRAP_XMM6)
#define HEAP_TRAP_XMM6
#define HEAP_TRAP_XMM6_HUGE   ((SIZE_T)256 << 20)
#define HEAP_TRAP_XMM6_SITES  64
#define HEAP_TRAP_FEX_XMM6    0x220   /* offsetof(CpuStateFrame, State.xmm.sse.data[6]) */
#define HEAP_TRAP_FEX_THREAD  0x528   /* offsetof(CpuStateFrame, Thread), FEX-2611.1: our builds */
#define HEAP_TRAP_FEX_THREAD_2609 0x5e0 /* the same in FEX-2609: the DLL repository's FEX */
#define HEAP_TRAP_FEX_SPAN    0x10000 /* the frame lies this near its InternalThreadState */
#define HEAP_TRAP_THUNK_Q6    0xa0    /* the thunk's q6 lies this far below its frame record */

static struct { LONG site, count; } heap_trap_xmm6_sites[HEAP_TRAP_XMM6_SITES];
static LONG heap_trap_xmm6_other, heap_trap_xmm6_blind;

/* Whether ret, a return address, follows the call of an entry thunk. */
static BOOL heap_trap_entry_thunk( const DWORD *ret )
{
    static const DWORD prologue[] =
    {
        0xadba9fe6, /* stp q6, q7, [sp, #-0xb0]! */
        0xad0127e8, /* stp q8, q9, [sp, #0x20] */
        0xad022fea, /* stp q10, q11, [sp, #0x40] */
        0xad0337ec, /* stp q12, q13, [sp, #0x60] */
        0xad043fee, /* stp q14, q15, [sp, #0x80] */
        0xa90a7bfd, /* stp x29, x30, [sp, #0xa0] */
        0x910283fd, /* add x29, sp, #0xa0 */
    };
    unsigned int k;

    if (!ret || ((ULONG_PTR)ret & 3) || ret[-1] != 0xd63f0120 /* blr x9 */) return FALSE;
    /* a few moves of the arguments may lie between the prologue and the call */
    for (k = 1; k <= 4; k++)
        if (!memcmp( ret - k - ARRAY_SIZE(prologue), prologue, sizeof(prologue) )) return TRUE;
    return FALSE;
}

/* This site's count when its line is to be said, else 0. */
static unsigned int heap_trap_xmm6_said( unsigned int site )
{
    unsigned int i, count;
    LONG now;

    for (i = 0; site && i < HEAP_TRAP_XMM6_SITES; i++)
    {
        if (!(now = __atomic_load_n( &heap_trap_xmm6_sites[i].site, __ATOMIC_ACQUIRE )) &&
            __sync_bool_compare_and_swap( &heap_trap_xmm6_sites[i].site, 0, (LONG)site ))
        {
            __atomic_add_fetch( &wine_nx_heap_traps.xmm6_sites, 1, __ATOMIC_RELAXED );
            now = site;
        }
        else if (!now) now = __atomic_load_n( &heap_trap_xmm6_sites[i].site, __ATOMIC_ACQUIRE );
        if ((unsigned int)now != site) continue;
        count = __atomic_add_fetch( &heap_trap_xmm6_sites[i].count, 1, __ATOMIC_RELAXED );
        return count <= 4 || !(count & (count - 1)) ? count : 0;
    }
    count = __atomic_add_fetch( &heap_trap_xmm6_other, 1, __ATOMIC_RELAXED );
    return (count <= 16 || !(count & (count - 1))) ? count : 0;
}

/* A double as a line reads it, nine digits (ntdll's printf has no %g). */
static const char *heap_trap_double( ULONG64 bits, char *buffer, size_t size )
{
    const char *sign = (bits >> 63) ? "-" : "";
    unsigned int exponent = (bits >> 52) & 0x7ff;
    ULONG64 digits;
    double value;
    char *end;
    int e10 = 0;

    if (exponent == 0x7ff)
    {
        snprintf( buffer, size, "%s%s", sign, (bits << 12) ? "nan" : "inf" );
        return buffer;
    }
    if (!(bits << 1))
    {
        snprintf( buffer, size, "%s0", sign );
        return buffer;
    }
    memcpy( &value, &bits, sizeof(value) );
    if (value < 0) value = -value;
    while (value >= 10) { value /= 10; e10++; }
    while (value < 1) { value *= 10; e10--; }
    digits = (ULONG64)(value * 100000000.0 + 0.5);
    if (digits >= 1000000000) { digits /= 10; e10++; }
    snprintf( buffer, size, "%s%u.%08u", sign, (unsigned int)(digits / 100000000), (unsigned int)(digits % 100000000) );
    /* 1.50000000 reads as 1.5 */
    end = buffer + strlen( buffer );
    while (end[-1] == '0') *--end = 0;
    if (end[-1] == '.') *--end = 0;
    if (e10) snprintf( end, size - (end - buffer), "e%d", e10 );
    return buffer;
}

/* FEX's State.xmm[6] of this thread, or NULL when the CPU area holds no FEX
 * thread (Box64's, none yet). Nothing is read before EmulatorData[1] and the
 * frame are known to be FEX's pair. */
static const ULONG64 *heap_trap_fex_xmm6( void )
{
    const CHPE_V2_CPU_AREA_INFO *area = NtCurrentTeb()->ChpeV2CpuAreaInfo;
    const char *frame, *thread;

    if (!area || !(frame = area->EmulatorData[0]) || !(thread = area->EmulatorData[1])) return NULL;
    /* unsigned: a frame below the thread is as far as one past its span */
    if (((ULONG_PTR)frame % 64) || (ULONG_PTR)(frame - thread) >= HEAP_TRAP_FEX_SPAN) return NULL;
    /* State.xmm lies where it did; the back pointer moved in FEX-2611 (its
     * CPUState lost private_gdt and gained the debug registers), and a 64-bit
     * game runs either FEX: ours, or the DLL repository's (runtime.c,
     * runtime_choose_fex_arm64ec_fork). */
    if (*(const char * const *)(frame + HEAP_TRAP_FEX_THREAD) != thread &&
        *(const char * const *)(frame + HEAP_TRAP_FEX_THREAD_2609) != thread) return NULL;
    return (const ULONG64 *)(frame + HEAP_TRAP_FEX_XMM6);
}

/* RtlReAllocateHeap's caller, or RtlAllocateHeap's (ptr NULL), when it is the
 * game's x64 code: what xmm6 was. The allocation is there for the game's
 * reserve, which frees its array and allocates anew: a run asked 6.6 GB
 * that way (a garbage growth factor) and the realloc trap saw nothing. */
static void DECLSPEC_NOINLINE heap_trap_xmm6( const void *fp, const void *ptr, SIZE_T old_size, SIZE_T size )
{
    const NT_TIB *tib = &NtCurrentTeb()->Tib;
    const char *low = NtCurrentTeb()->DeallocationStack ? NtCurrentTeb()->DeallocationStack : tib->StackLimit;
    const char *high = tib->StackBase, *frame = fp, *thunk;
    const char *kind = size > HEAP_TRAP_XMM6_HUGE ? "past 256 MB" : "no growth";
    const ULONG64 *q, *state;
    unsigned int at[HEAP_OWNER_DEPTH], count, i;
    char where[64], q6[32], q7[32], s6[32], rest[8 * 17 + 1], fex[96], what[64];

    if (ptr) snprintf( what, sizeof(what), "realloc %p %#llx -> %#llx", ptr, (unsigned long long)old_size,
                       (unsigned long long)size );
    else snprintf( what, sizeof(what), "alloc %#llx", (unsigned long long)size );
    if (!heap_trap_frame_ok( frame, low, high )) return;
    thunk = ((const char * const *)frame)[0];
    if (thunk <= frame || !heap_trap_frame_ok( thunk, low, high ) ||
        heap_trap_exe_offset( ((const void * const *)thunk)[1] ) < 0)
        return;
    __atomic_add_fetch( &wine_nx_heap_traps.xmm6_seen, 1, __ATOMIC_RELAXED );
    if (!heap_trap_entry_thunk( ((const DWORD * const *)frame)[1] ) ||
        (ULONG_PTR)(thunk - low) < HEAP_TRAP_THUNK_Q6)
    {
        /* Said once: the trap is blind here, and [HEAPTRAP] counts the rest. */
        if (!__sync_bool_compare_and_swap( &heap_trap_xmm6_blind, 0, 1 )) return;
        TRAP( "HEAPTRAP xmm6 %s (%s) by %s: no entry thunk below (ret0 %p); the game's "
              "reallocs are counted, not said\n", what, kind,
              heap_trap_where( ((const void * const *)thunk)[1], where, sizeof(where) ),
              ((const void * const *)frame)[1] );
        return;
    }
    __atomic_add_fetch( &wine_nx_heap_traps.xmm6_framed, 1, __ATOMIC_RELAXED );
    heap_owner_stack( fp, at );
    if (!(count = heap_trap_xmm6_said( at[1] ? at[1] : at[0] ))) return;
    heap_traps_site( at, where, sizeof(where) );
    q = (const ULONG64 *)(thunk - HEAP_TRAP_THUNK_Q6);  /* q6 low, q6 high, q7 low, ... q15 high */
    for (i = 0; i < 8; i++)
        snprintf( rest + 17 * i, sizeof(rest) - 17 * i, "%016llx%s", (unsigned long long)q[4 + 2 * i],
                  i < 7 ? " " : "" );
    if ((state = heap_trap_fex_xmm6()))
        snprintf( fex, sizeof(fex), "%s [%016llx %016llx]", heap_trap_double( state[0], s6, sizeof(s6) ),
                  (unsigned long long)state[1], (unsigned long long)state[0] );
    else snprintf( fex, sizeof(fex), "-" );
    TRAP( "HEAPTRAP xmm6 #%u %s (%s) at %s: q6=%s [%016llx %016llx] q7=%s [%016llx %016llx] "
          "q8-q15 low %s; FEX state xmm6=%s\n", count, what, kind, where, heap_trap_double( q[0], q6, sizeof(q6) ), (unsigned long long)q[1], (unsigned long long)q[0],
          heap_trap_double( q[2], q7, sizeof(q7) ), (unsigned long long)q[3], (unsigned long long)q[2], rest, fex );
}

/* HEAPTRAP xmm6 cure.
 * The runtime fixes Mewgenics' image in memory so that its arrays grow by
 * (3x) >> 1, not by the 1.5 it keeps in xmm6, xmm8, xmm9 or xmm13
 * (dlls/ntdll/unix/horizon_game_fix.h). The register is still loaded and
 * still crosses each call into the heap in the entry thunk's frame, so that
 * is where a lost 1.5 can still be seen: at each allocation, reallocation and
 * free from the 25 calls that follow the fixed multiplies, the thunk's copy
 * of that one register is compared with 1.5, and a line says when it is not
 * -- with the fix in, a crash it spared; without it, what the multiply read.
 * Nothing is written back: the frame is the game's. Lines come by site as
 * HEAPTRAP xmm6's do (four, then 8, 16...). Only the build the fix is for is
 * looked at; for any other image one compare a call. */
struct heap_trap_cure_site
{
    unsigned int ret;   /* the return address of the game's call to realloc or free, an offset in its image */
    unsigned int reg;   /* the xmm register holding 1.5 there */
};

static const struct heap_trap_cure_site heap_trap_cure_sites[] =
{
    /* 0x140a2f900, meshes, its first branch: xmm6 */
    { 0xa2fb70, 6 }, { 0xa2fbe8, 6 }, { 0xa2fd60, 6 }, { 0xa2fd89, 6 },
    { 0xa2fe76, 6 }, { 0xa2ff82, 6 }, { 0xa2ff99, 6 }, { 0xa3000a, 6 },
    /* its second branch: xmm13 */
    { 0xa304c1, 13 }, { 0xa3053a, 13 }, { 0xa306a5, 13 }, { 0xa306c1, 13 },
    { 0xa30938, 13 }, { 0xa30950, 13 }, { 0xa309bc, 13 },
    /* 0x140a57720: xmm6 */
    { 0xa57853, 6 },
    /* 0x140a57a50: xmm9 */
    { 0xa57b19, 9 }, { 0xa57d1c, 9 }, { 0xa580ec, 9 }, { 0xa5819d, 9 },
    /* 0x140b7ea60: xmm8 */
    { 0xb7eba8, 8 }, { 0xb7ec2e, 8 }, { 0xb7ecd6, 8 }, { 0xb7ed82, 8 }, { 0xb7ee4d, 8 },
};

#define HEAP_TRAP_CURE_STAMP   0x6a9c51e5  /* Mewgenics.exe's TimeDateStamp, as horizon_game_fix.h's */
#define HEAP_TRAP_CURE_SIZE    0x1574000   /* and its SizeOfImage */
#define HEAP_TRAP_CURE_FIXED   0xa2fb45    /* "lea r14, [rax + rax*2]" here once the fix is in */
#define HEAP_TRAP_ONE_AND_HALF 0x3ff8000000000000ull

enum heap_trap_cure_api { HEAP_TRAP_CURE_ALLOC, HEAP_TRAP_CURE_REALLOC, HEAP_TRAP_CURE_FREE };

static LONG heap_trap_cure_counts[ARRAY_SIZE(heap_trap_cure_sites)];
static LONG heap_trap_cure_image;  /* 0 not looked yet, 1 not the build, 2 the build as its file, 3 fixed */

/* Whether the game's image is the build the cure's sites are for, and fixed. */
static int heap_trap_cure_game( void )
{
    int state = __atomic_load_n( &heap_trap_cure_image, __ATOMIC_RELAXED );
    const IMAGE_NT_HEADERS *nt;
    const char *base;

    if (state) return state;
    if (!(base = (const char *)NtCurrentTeb()->Peb->ImageBaseAddress) || !(nt = RtlImageNtHeader( (HMODULE)base )))
        return 0;  /* asked again later */
    if (nt->FileHeader.TimeDateStamp != HEAP_TRAP_CURE_STAMP || nt->OptionalHeader.SizeOfImage != HEAP_TRAP_CURE_SIZE)
        state = 1;
    else state = memcmp( base + HEAP_TRAP_CURE_FIXED, "\x4c\x8d\x34\x40", 4 ) ? 2 : 3;
    __atomic_store_n( &heap_trap_cure_image, state, __ATOMIC_RELAXED );
    return state;
}

/* The thunk's saved low half of xmm<reg> (6, 8, 9 or 13): q holds q6 low,
 * q6 high, q7 low, ... q15 high. */
static inline ULONG64 heap_trap_cure_low( const ULONG64 *q, unsigned int reg )
{
    return reg < 8 ? q[2 * (reg - 6)] : q[4 + 2 * (reg - 8)];
}

/* The site among the game's return addresses at (offsets + 1), or -1. */
static int heap_trap_cure_find( const unsigned int at[HEAP_OWNER_DEPTH], const struct heap_trap_cure_site *sites,
                                unsigned int count )
{
    unsigned int i, k;

    for (k = 0; k < HEAP_OWNER_DEPTH && at[k]; k++)
        for (i = 0; i < count; i++)
            if (at[k] == sites[i].ret + 1) return i;
    return -1;
}

static void DECLSPEC_NOINLINE heap_trap_cure_at( const void *fp, enum heap_trap_cure_api api, const void *ptr,
                                                 SIZE_T old_size, SIZE_T size, BOOL fixed,
                                                 const struct heap_trap_cure_site *sites, unsigned int count,
                                                 LONG *counts )
{
    const NT_TIB *tib = &NtCurrentTeb()->Tib;
    const char *low = NtCurrentTeb()->DeallocationStack ? NtCurrentTeb()->DeallocationStack : tib->StackLimit;
    const char *high = tib->StackBase, *frame = fp, *thunk;
    unsigned int at[HEAP_OWNER_DEPTH], said, reg;
    char where[64], what[64], value[32];
    const ULONG64 *q;
    ULONG64 bits;
    int site;

    /* the x64 caller's entry thunk right below this frame, as HEAPTRAP xmm6
     * reads it; RtlReAllocateHeap's own free of the old block has none */
    if (!heap_trap_frame_ok( frame, low, high )) return;
    thunk = ((const char * const *)frame)[0];
    if (thunk <= frame || !heap_trap_frame_ok( thunk, low, high ) ||
        heap_trap_exe_offset( ((const void * const *)thunk)[1] ) < 0 ||
        !heap_trap_entry_thunk( ((const DWORD * const *)frame)[1] ) || (ULONG_PTR)(thunk - low) < HEAP_TRAP_THUNK_Q6)
        return;
    q = (const ULONG64 *)(thunk - HEAP_TRAP_THUNK_Q6);
    /* the walk to the game's site only when one of the four is not 1.5 */
    if (heap_trap_cure_low( q, 6 ) == HEAP_TRAP_ONE_AND_HALF && heap_trap_cure_low( q, 8 ) == HEAP_TRAP_ONE_AND_HALF &&
        heap_trap_cure_low( q, 9 ) == HEAP_TRAP_ONE_AND_HALF && heap_trap_cure_low( q, 13 ) == HEAP_TRAP_ONE_AND_HALF)
        return;
    heap_owner_stack( fp, at );
    if ((site = heap_trap_cure_find( at, sites, count )) < 0) return;
    reg = sites[site].reg;
    if ((bits = heap_trap_cure_low( q, reg )) == HEAP_TRAP_ONE_AND_HALF) return;
    said = __atomic_add_fetch( &counts[site], 1, __ATOMIC_RELAXED );
    if (said > 4 && (said & (said - 1))) return;
    if (api == HEAP_TRAP_CURE_FREE) snprintf( what, sizeof(what), "free %p", ptr );
    else if (api == HEAP_TRAP_CURE_REALLOC)
        snprintf( what, sizeof(what), "realloc %p %#llx -> %#llx", ptr, (unsigned long long)old_size,
                  (unsigned long long)size );
    else snprintf( what, sizeof(what), "alloc %#llx", (unsigned long long)size );
    heap_traps_site( at, where, sizeof(where) );
    TRAP( "HEAPTRAP xmm6 cure #%u %s at %s (site exe+%#x): xmm%u=%s [%016llx %016llx], not 1.5; %s\n", said, what,
          where, sites[site].ret, reg, heap_trap_double( bits, value, sizeof(value) ),
          (unsigned long long)q[reg < 8 ? 2 * (reg - 6) + 1 : 5 + 2 * (reg - 8)], (unsigned long long)bits,
          fixed ? "the fix counts in integers there: spared" : "no fix in this image: the multiply read it" );
}

/* At each of the heap's calls from x64: for the fixed build only. */
static inline void heap_trap_cure( const void *fp, enum heap_trap_cure_api api, const void *ptr, SIZE_T old_size,
                                   SIZE_T size )
{
    int game = heap_trap_cure_game();

    if (game < 2) return;
    heap_trap_cure_at( fp, api, ptr, old_size, size, game == 3, heap_trap_cure_sites,
                       ARRAY_SIZE(heap_trap_cure_sites), heap_trap_cure_counts );
}
#endif

/* Who called RtlFreeHeap, looked at for all of the first frees and then for
 * one in HEAP_TRAP_LOOK_EVERY: how many came from the game's image, and once,
 * the first of them (the self-test: it shows the frame walk points into the
 * game). From x64 the game's address is ret1 (heap_trap_callers); a free
 * through the game's CRT, if that is Wine's ucrtbase, comes from neither. */
static void DECLSPEC_NOINLINE heap_trap_origin( const void *fp, unsigned int nth )
{
    const void *ret0, *ret1, *from;
    LONG_PTR offset;
    char where[32];

    heap_trap_callers( fp, &ret0, &ret1 );
    HEAP_TRAP_COUNT_UP( looked );
    if ((offset = heap_trap_exe_offset( from = ret1 )) >= 0) HEAP_TRAP_COUNT_UP( game_ret1 );
    else if ((offset = heap_trap_exe_offset( from = ret0 )) >= 0) HEAP_TRAP_COUNT_UP( game_ret0 );
    else return;
    if (!__sync_bool_compare_and_swap( &wine_nx_heap_traps.first_game, 0, (unsigned int)offset + 1 )) return;
    TRAP( "HEAPTRAP self-test: free #%u is the first from the game's image: %s, by %s (ret0 %p ret1 %p)\n",
          nth, heap_trap_where( from, where, sizeof(where) ), from == ret1 ? "ret1" : "ret0", ret0, ret1 );
}

/* At the HEAP_TRAP_ARMED_AT-th free and at the 1 << 20th: the traps are in,
 * with what they have looked at so far. The runtime's [HEAPTRAP] line says
 * the same every ten seconds without this ntdll.dll's help. */
static void DECLSPEC_NOINLINE heap_trap_armed( unsigned int nth )
{
    const struct heap_traps *t = &wine_nx_heap_traps;
    unsigned int i, fired = 0;

    for (i = 0; i < HEAP_TRAP_COUNT; i++) fired += t->said[i];
    if (process_heap) wine_nx_heap_traps.heap_flags = process_heap->flags;
    TRAP( "HEAPTRAP armed: this ntdll.dll checks the heap; free #%u; process heap %p flags %#x, %s; "
          "%u frees looked at, %u+%u from the game's image; checked: ring %u, tail %u, lfh-free %u, "
          "lfh-take %u, unlink %u; fired %u; heap channel %#x\n",
          nth, process_heap, process_heap ? (unsigned int)process_heap->flags : 0,
          process_heap && process_heap->pending_free ? "freed blocks wait for 1024 frees, who freed each kept"
                                                     : "no delayed free (no free check)",
          t->looked, t->game_ret1, t->game_ret0, t->ring_checked, t->tail_checked, t->lfh_free_checked,
          t->lfh_take_checked, t->unlink_checked, fired, (unsigned int)__wine_dbch_heap.flags );
}

/* A pointer unsafe_block_from_ptr does not take, said: a second free of a
 * block waiting in the ring with who freed it first (the slot is looked for
 * under the lock, on this error path only), of a free block, or a pointer
 * that is none of this heap's. Its 8-byte header is read, which that function
 * read already; the data only of a block that has the header of one. */
static void DECLSPEC_NOINLINE heap_trap_bad_block( struct heap *heap, ULONG flags, const struct block *block,
                                                   const char *err, const void *fp, const char *api )
{
    struct heap_trap_free first = { 0 };
    const void *ret0, *ret1;
    char where[32], first_where[32], data[48], head[48], context[64];
    unsigned int count, i = MAX_FREE_PENDING, age = 0;

    heap_trap_callers( fp, &ret0, &ret1 );
    /* A pointer out of alignment: Wine refuses it without reading its header
     * (unsafe_block_from_ptr), and so does this -- a stray odd pointer may
     * point at nothing mapped. */
    if ((ULONG_PTR)(block + 1) % BLOCK_ALIGN)
    {
        if (!(count = heap_trap_said( HEAP_TRAP_BAD_POINTER ))) return;
        TRAP( "HEAPTRAP bad-pointer #%u heap %p ptr %p: %s; %s by %s (ret0 %p)\n", count, heap, block + 1, err, api,
              heap_trap_where( ret1, where, sizeof(where) ), ret0 );
        return;
    }
    if (block_get_type( block ) != BLOCK_TYPE_DEAD && block_get_type( block ) != BLOCK_TYPE_FREE)
    {
        if (!(count = heap_trap_said( HEAP_TRAP_BAD_POINTER ))) return;
        TRAP( "HEAPTRAP bad-pointer #%u heap %p ptr %p: %s; header %02x%02x %04x %04x %04x; %s by %s (ret0 %p)\n",
              count, heap, block + 1, err, block->block_flags, block->block_type, block->base_offset,
              block->tail_size, block->block_size, api, heap_trap_where( ret1, where, sizeof(where) ), ret0 );
        /* HEAPTRAP owners: whose the block was, and what lay before its header */
        if (heap != heap_owner_heap) return;
        snprintf( context, sizeof(context), "of bad-pointer #%u", count );
        heap_owner_say( block, context );
        heap_owner_before( block, "bad-pointer", count );
        return;
    }
    if (!(count = heap_trap_said( HEAP_TRAP_DOUBLE_FREE ))) return;
    if (block_get_type( block ) == BLOCK_TYPE_DEAD && heap->pending_free)
    {
        heap_lock( heap, flags );
        for (i = 0; i < MAX_FREE_PENDING; i++) if (heap->pending_free[i] == block) break;
        if (i < MAX_FREE_PENDING)
        {
            first = heap_trap_ring( heap )[i];
            age = (heap->pending_pos + MAX_FREE_PENDING - 1 - i) % MAX_FREE_PENDING;
        }
        heap_unlock( heap, flags );
    }
    if (i < MAX_FREE_PENDING)
        TRAP( "HEAPTRAP double-free #%u heap %p block %p size %#x: waiting in the ring (slot %u, %u frees ago); "
              "first by tid %04x %s (ret0 %p) head %s; again: %s by %s (ret0 %p)\n",
              count, heap, block, block_get_size( block ), i, age, (unsigned int)first.tid,
              heap_trap_where( first.ret1, first_where, sizeof(first_where) ), first.ret0,
              heap_trap_data( first.head, head, sizeof(head) ), api, heap_trap_where( ret1, where, sizeof(where) ), ret0 );
    else
        TRAP( "HEAPTRAP double-free #%u heap %p block %p size %#x type %#x flags %#x: %s; data %s; %s by %s (ret0 %p)\n",
              count, heap, block, block_get_size( block ), block_get_type( block ), block_get_flags( block ), err,
              heap_trap_data( block + 1, data, sizeof(data) ), api, heap_trap_where( ret1, where, sizeof(where) ), ret0 );
    /* HEAPTRAP owners: how the array came, grew and was freed -- a realloc
     * of a block another thread's realloc moved and freed lands here */
    if (heap != heap_owner_heap) return;
    snprintf( context, sizeof(context), "of double-free #%u", count );
    heap_owner_say( block, context );
}

/* With the tail check (0x10) the 16 bytes past a block's data are 0xab from
 * its allocation on; Wine looks at them only with 0x80 or HeapValidate
 * At the free they name an overflow of up to 16 bytes and
 * whose block it was, with the records of the block and of the one after it
 * (HEAPTRAP owners). The free goes on as before. */
static void heap_trap_tail( const struct heap *heap, ULONG flags, const struct block *block, const void *fp )
{
    const unsigned char *tail;
    const void *ret0, *ret1;
    char where[32], data[48], head[48], context[64];
    unsigned int i, count;

    if (!(flags & HEAP_TAIL_CHECKING_ENABLED) || block->tail_size < BLOCK_ALIGN ||
        block->tail_size > block_get_size( block ) - sizeof(*block))
        return;
    HEAP_TRAP_COUNT_UP( tail_checked );
    tail = (const unsigned char *)block + block_get_size( block ) - block->tail_size;
    for (i = 0; i < BLOCK_ALIGN; i++) if (tail[i] != BLOCK_FILL_TAIL) break;
    if (i == BLOCK_ALIGN || !(count = heap_trap_said( HEAP_TRAP_TAIL ))) return;
    heap_trap_callers( fp, &ret0, &ret1 );
    TRAP( "HEAPTRAP tail-overwritten #%u heap %p block %p size %#x (asked %#x): +%#x %s; head %s; freed by %s (ret0 %p)\n",
          count, heap, block, block_get_size( block ), (unsigned int)(tail - (const unsigned char *)(block + 1)),
          (unsigned int)(tail + i - (const unsigned char *)(block + 1)), heap_trap_data( tail, data, sizeof(data) ),
          heap_trap_data( block + 1, head, sizeof(head) ), heap_trap_where( ret1, where, sizeof(where) ), ret0 );
    if (heap != heap_owner_heap) return;
    snprintf( context, sizeof(context), "of tail-overwritten #%u", count );
    heap_owner_say( block, context );
    snprintf( context, sizeof(context), "after tail-overwritten #%u (+%#x)", count, block_get_size( block ) );
    heap_owner_say( (const char *)block + block_get_size( block ), context );
}

/* A block leaving the ring is as heap_delay_free left it: 'D', the size it
 * had, filled with 0xfeeefeee. Wine frees it as it comes (it looks only with
 * 0x80 or HeapValidate). Written to while it waited: said with who freed it
 * and what it held, and freed as before. Its header changed (a write before
 * it, or the block queued twice by two frees at once): said and left
 * unfreed, as its header can no longer say what to free (FALSE). */
static BOOL heap_trap_ring_exit( const struct heap *heap, ULONG flags, const struct block *block,
                                 const struct heap_trap_free *info )
{
    const DWORD *data = (const DWORD *)(block + 1);
    unsigned int i, words, changed = 0, first = 0, last = 0, count, size = info->size;
    char where[32], at[48], head[48], context[64];

    HEAP_TRAP_COUNT_UP( ring_checked );
    if (!size) size = block_get_size( block );
    if (block_get_type( block ) != BLOCK_TYPE_DEAD || (block_get_flags( block ) & BLOCK_FLAG_FREE) ||
        block_get_size( block ) != size)
    {
        if ((count = heap_trap_said( HEAP_TRAP_UAF_WRITE )))
        {
            TRAP( "HEAPTRAP uaf-write #%u heap %p block %p: its header changed in the ring (type %#x flags %#x "
                  "size %#x, %#x at the free); left unfreed; freed by tid %04x %s (ret0 %p) head %s\n",
                  count, heap, block, block_get_type( block ), block_get_flags( block ), block_get_size( block ),
                  size, (unsigned int)info->tid, heap_trap_where( info->ret1, where, sizeof(where) ), info->ret0,
                  heap_trap_data( info->head, head, sizeof(head) ) );
            if (heap == heap_owner_heap)
            {
                snprintf( context, sizeof(context), "of uaf-write #%u", count );
                heap_owner_say( block, context );
                heap_owner_before( block, "uaf-write", count );
            }
        }
        return FALSE;
    }
    if (!(flags & HEAP_FREE_CHECKING_ENABLED)) return TRUE;
    words = (size - sizeof(*block)) / sizeof(DWORD);
    for (i = 0; i < words; i++)
    {
        if (data[i] == BLOCK_FILL_FREE) continue;
        if (!changed++) first = i;
        last = i;
    }
    if (!changed || !(count = heap_trap_said( HEAP_TRAP_UAF_WRITE ))) return TRUE;
    i = min( first & ~3u, words - 4 );
    TRAP( "HEAPTRAP uaf-write #%u heap %p block %p size %#x: %u dwords written from +%#x to +%#x, at +%#x %s; "
          "freed by tid %04x %s (ret0 %p) head %s\n",
          count, heap, block, size, changed, first * 4, last * 4, i * 4, heap_trap_data( data + i, at, sizeof(at) ),
          (unsigned int)info->tid, heap_trap_where( info->ret1, where, sizeof(where) ), info->ret0,
          heap_trap_data( info->head, head, sizeof(head) ) );
    if (heap == heap_owner_heap)
    {
        snprintf( context, sizeof(context), "of uaf-write #%u", count );
        heap_owner_say( block, context );
    }
    return TRUE;
}

/* The highest user address, asked once (SystemBasicInformation). On the
 * Switch it is the process's ASLR region, 0x7fffffffff for an ARM64EC game
 * (unix/virtual.c, cap_horizon_arm64ec_address_space): two u32 indices read
 * as a link, 0000182100001820, lie far above it, where a bound of 2^47 let
 * one in eight through. */
static ULONG_PTR heap_trap_top;

static ULONG_PTR heap_trap_user_top(void)
{
    SYSTEM_BASIC_INFORMATION info;
    ULONG_PTR top = heap_trap_top;

    if (top) return top;
    if (!NtQuerySystemInformation( SystemBasicInformation, &info, sizeof(info), NULL ))
        top = (ULONG_PTR)info.HighestUserAddress;
#ifdef _WIN64
    if (!top) top = ((ULONG_PTR)1 << 47) - 1;
#else
    if (!top) top = ~(ULONG_PTR)0;
#endif
    heap_trap_top = top;
    return top;
}

/* A link of a free list's entry that can be followed: not NULL, a pointer's
 * alignment, at most the highest user address. One run read one of
 * 3f8000003f800000 (two floats 1.0), one run wrote through one of NULL. */
static inline BOOL heap_trap_link_ok( const struct list *link )
{
    ULONG_PTR addr = (ULONG_PTR)link;

    return addr && !(addr % sizeof(void *)) && addr <= heap_trap_user_top();
}

/* A free list's entry as a search passes it, with what it reads anyway: a
 * free block, and a link on to follow. */
static inline BOOL heap_trap_entry_ok( const struct entry *entry )
{
    return block_get_type( &entry->block ) == BLOCK_TYPE_FREE && (block_get_flags( &entry->block ) & BLOCK_FLAG_FREE) &&
           heap_trap_link_ok( entry->entry.next );
}

/* A free block about to leave its list: links that can be followed and
 * point back at it, and for the free block before a freed one (end), that
 * it lies in that one's subheap and ends where that one starts. One run
 * failed in heap code reading a bad link (ntdll+0x9B88C); one run hung,
 * list_remove writing through a NULL link under the heap's lock. Only what
 * list_remove reads is read, each once it is known to be there, and nothing
 * changes. FALSE when one is bad: the caller leaves the entry where it is --
 * the block it frees is left unfreed, a leak, and a search for a free block
 * goes on in new memory -- rather than write through it. */
static BOOL heap_trap_unlink( const struct heap *heap, const struct entry *entry, const struct block *end,
                              const char *site )
{
    const struct list *next = NULL, *prev = NULL;
    const char *why;
    char data[48];
    unsigned int count;
    BOOL free_block = FALSE, outside;

    HEAP_TRAP_COUNT_UP( unlink_checked );
    outside = end && ((const char *)entry < (const char *)first_block( block_get_subheap( heap, end ) ) ||
                      (const char *)(entry + 1) > (const char *)end ||
                      ((const char *)end - (const char *)entry) % BLOCK_ALIGN);
    if (outside) why = "the free block before it is not in its subheap";
    else if (!(free_block = block_get_type( &entry->block ) == BLOCK_TYPE_FREE &&
                            (block_get_flags( &entry->block ) & BLOCK_FLAG_FREE)))
        why = "not a free block";
    else if (!heap_trap_link_ok( next = entry->entry.next ) || !heap_trap_link_ok( prev = entry->entry.prev ))
        why = "a link points nowhere";
    else if (next->prev != &entry->entry) why = "next does not point back";
    else if (prev->next != &entry->entry) why = "prev does not point back";
    else if (end && (const char *)entry + block_get_size( &entry->block ) != (const char *)end)
        why = "it does not end where the next block starts";
    else return TRUE;
    if (!(count = heap_trap_said( HEAP_TRAP_UNLINK ))) return FALSE;
    if (outside)
        TRAP( "HEAPTRAP unlink #%u heap %p block %p (the back pointer of %p): %s; in %s, left where it is\n",
              count, heap, entry, end, why, site );
    else
        TRAP( "HEAPTRAP unlink #%u heap %p block %p type %#x flags %#x size %#x next %p prev %p: %s; data %s; "
              "in %s, left where it is\n",
              count, heap, entry, block_get_type( &entry->block ), block_get_flags( &entry->block ),
              block_get_size( &entry->block ), entry->entry.next, entry->entry.prev, why,
              free_block ? heap_trap_data( entry + 1, data, sizeof(data) ) : "-", site );
    if (heap != heap_owner_heap) return FALSE;
    /* HEAPTRAP owners: what lies before it, which may have written over it */
    heap_owner_before( outside ? end : &entry->block, "unlink", count );
    return FALSE;
}

static SIZE_T get_free_list_block_size( unsigned int index )
{
    DWORD log = index >> FREE_LIST_LINEAR_BITS;
    DWORD linear = index & FREE_LIST_LINEAR_MASK;

    if (log == 0) return index * BLOCK_ALIGN;

    return (((1 << FREE_LIST_LINEAR_BITS) + linear) << (log - 1)) * BLOCK_ALIGN;
}

/*
 * Given a size, return its index in the block size list for freelists.
 *
 * With FREE_LIST_LINEAR_BITS=2, the list looks like this
 * (with respect to size / BLOCK_ALIGN):
 *   0,
 *   1,   2,   3,   4,   5,   6,   7,   8,
 *  10,  12,  14,  16,  20,  24,  28,  32,
 *  40,  48,  56,  64,  80,  96, 112, 128,
 * 160, 192, 224, 256, 320, 384, 448, 512,
 * ...
 */
static unsigned int get_free_list_index( SIZE_T block_size )
{
    DWORD bit, log, linear;

    if (block_size > get_free_list_block_size( FREE_LIST_COUNT - 1 ))
        return FREE_LIST_COUNT - 1;

    block_size /= BLOCK_ALIGN;
    /* find the highest bit */
    if (!BitScanReverse( &bit, block_size ) || bit < FREE_LIST_LINEAR_BITS)
    {
        /* for small values, the index is same as block_size. */
        log = 0;
        linear = block_size;
    }
    else
    {
        /* the highest bit is always set, ignore it and encode the next FREE_LIST_LINEAR_BITS bits
         * as a linear scale, combined with the shift as a log scale, in the free list index. */
        log = bit - FREE_LIST_LINEAR_BITS + 1;
        linear = (block_size >> (bit - FREE_LIST_LINEAR_BITS)) & FREE_LIST_LINEAR_MASK;
    }

    return (log << FREE_LIST_LINEAR_BITS) + linear;
}

/* locate a free list entry of the appropriate size */
static inline struct entry *find_free_list( struct heap *heap, SIZE_T block_size, BOOL last )
{
    unsigned int index = get_free_list_index( block_size );
    if (last && ++index == FREE_LIST_COUNT) index = 0;
    return &heap->free_lists[index];
}

static void heap_dump( const struct heap *heap )
{
    const struct block *block;
    const ARENA_LARGE *large;
    const SUBHEAP *subheap;
    unsigned int i;

    TRACE( "heap: %p\n", heap );
    TRACE( "  next %p\n", LIST_ENTRY( heap->entry.next, struct heap, entry ) );

    TRACE( "  bins:\n" );
    for (i = 0; heap->bins && i < BLOCK_SIZE_BIN_COUNT; i++)
    {
        const struct bin *bin = heap->bins + i;
        ULONG alloc = ReadNoFence( &bin->count_alloc ), freed = ReadNoFence( &bin->count_freed );
        if (!alloc && !freed) continue;
        TRACE( "    %3u: size %#4Ix, alloc %ld, freed %ld, enabled %lu\n", i, BLOCK_BIN_SIZE( i ),
               alloc, freed, ReadNoFence( &bin->enabled ) );
    }

    TRACE( "  free_lists: %p\n", heap->free_lists );
    for (i = 0; i < FREE_LIST_COUNT; i++)
        TRACE( "    %p: size %#8Ix, prev %p, next %p\n", heap->free_lists + i, get_free_list_block_size( i ),
               LIST_ENTRY( heap->free_lists[i].entry.prev, struct entry, entry ),
               LIST_ENTRY( heap->free_lists[i].entry.next, struct entry, entry ) );

    TRACE( "  subheaps: %p\n", &heap->subheap_list );
    LIST_FOR_EACH_ENTRY( subheap, &heap->subheap_list, SUBHEAP, entry )
    {
        SIZE_T free_size = 0, used_size = 0, overhead = 0;
        const char *base = subheap_base( subheap );

        TRACE( "    %p: base %p first %p last %p end %p\n", subheap, base, first_block( subheap ),
               last_block( subheap ), base + subheap_size( subheap ) );

        if (!check_subheap( subheap, heap )) return;

        overhead += subheap_overhead( subheap );
        for (block = first_block( subheap ); block; block = next_block( subheap, block ))
        {
            if (block_get_flags( block ) & BLOCK_FLAG_FREE)
            {
                TRACE( "      %p: (free) type %#10x, size %#8x, flags %#4x, prev %p, next %p\n", block,
                       block_get_type( block ), block_get_size( block ), block_get_flags( block ),
                       LIST_ENTRY( ((struct entry *)block)->entry.prev, struct entry, entry ),
                       LIST_ENTRY( ((struct entry *)block)->entry.next, struct entry, entry ) );

                overhead += block_get_overhead( block );
                free_size += block_get_size( block ) - block_get_overhead( block );
            }
            else
            {
                TRACE( "      %p: (used) type %#10x, size %#8x, flags %#4x, unused %#4x", block,
                       block_get_type( block ), block_get_size( block ), block_get_flags( block ),
                       block->tail_size );
                if (!(block_get_flags( block ) & BLOCK_FLAG_PREV_FREE)) TRACE( "\n" );
                else TRACE( ", back %p\n", *((struct block **)block - 1) );

                overhead += block_get_overhead( block );
                used_size += block_get_size( block ) - block_get_overhead( block );
            }
        }

        TRACE( "      total %#Ix, used %#Ix, free %#Ix, overhead %#Ix (%Iu%%)\n", used_size + free_size + overhead,
               used_size, free_size, overhead, (overhead * 100) / subheap_size( subheap ) );
    }

    TRACE( "  large blocks: %p\n", &heap->large_list );
    LIST_FOR_EACH_ENTRY( large, &heap->large_list, ARENA_LARGE, entry )
    {
        TRACE( "    %p: (large) type %#10x, size %#8x, flags %#4x, total_size %#10Ix, alloc_size %#10Ix, prev %p, next %p\n",
               large, block_get_type( &large->block ), block_get_size( &large->block ), block_get_flags( &large->block ), large->block_size,
               large->data_size, LIST_ENTRY( large->entry.prev, ARENA_LARGE, entry ), LIST_ENTRY( large->entry.next, ARENA_LARGE, entry ) );
    }

    if (heap->pending_free)
    {
        TRACE( "  pending blocks: %p\n", heap->pending_free );
        for (i = 0; i < MAX_FREE_PENDING; ++i)
        {
            if (!(block = heap->pending_free[i])) break;

            TRACE( "   %c%p: (pend) type %#10x, size %#8x, flags %#4x, unused %#4x", i == heap->pending_pos ? '*' : ' ',
                   block, block_get_type( block ), block_get_size( block ), block_get_flags( block ), block->tail_size );
            if (!(block_get_flags( block ) & BLOCK_FLAG_PREV_FREE)) TRACE( "\n" );
            else TRACE( ", back %p\n", *((struct block **)block - 1) );
        }
    }
}

static const char *debugstr_heap_entry( struct rtl_heap_entry *entry )
{
    const char *str = wine_dbg_sprintf( "data %p, size %#Ix, overhead %#x, region %#x, flags %#x", entry->lpData,
                                        entry->cbData, entry->cbOverhead, entry->iRegionIndex, entry->wFlags );
    if (!(entry->wFlags & RTL_HEAP_ENTRY_REGION)) return str;
    return wine_dbg_sprintf( "%s, commit %#lx, uncommit %#lx, first %p, last %p", str, entry->Region.dwCommittedSize,
                             entry->Region.dwUnCommittedSize, entry->Region.lpFirstBlock, entry->Region.lpLastBlock );
}

static struct heap *unsafe_heap_from_handle( HANDLE handle, ULONG flags, ULONG *heap_flags )
{
    struct heap *heap = handle;
    BOOL valid = TRUE;

    if (!heap || (heap->magic != HEAP_MAGIC))
    {
        ERR( "Invalid handle %p!\n", handle );
        return NULL;
    }
    if (heap->flags & HEAP_VALIDATE_ALL)
    {
        heap_lock( heap, 0 );
        valid = heap_validate( heap );
        heap_unlock( heap, 0 );

        if (!valid && TRACE_ON(heap))
        {
            heap_dump( heap );
            assert( FALSE );
        }
    }

    *heap_flags = heap_get_flags( heap, flags );
    return valid ? heap : NULL;
}


static SUBHEAP *find_subheap( const struct heap *heap, const struct block *block, BOOL heap_walk )
{
    SUBHEAP *subheap;

    LIST_FOR_EACH_ENTRY( subheap, &heap->subheap_list, SUBHEAP, entry )
    {
        SIZE_T blocks_size = (char *)last_block( subheap ) - (char *)first_block( subheap );
        if (!check_subheap( subheap, heap )) return NULL;
        if (contains( first_block( subheap ), blocks_size, block, sizeof(*block) )) return subheap;
        /* outside of blocks region, possible corruption or heap_walk */
        if (contains( subheap_base( subheap ), subheap_size( subheap ), block, 1 )) return heap_walk ? subheap : NULL;
    }

    return NULL;
}


static inline BOOL subheap_commit( const struct heap *heap, SUBHEAP *subheap, const struct block *block, SIZE_T block_size )
{
    const char *end = (char *)subheap_base( subheap ) + subheap_size( subheap ), *commit_end;
    SIZE_T size;
    void *addr;

    commit_end = (char *)block + block_size + sizeof(struct entry);
    commit_end = ROUND_ADDR( (char *)commit_end + REGION_ALIGN - 1, REGION_ALIGN - 1 );

    if (commit_end > end) commit_end = end;
    if (commit_end <= (char *)subheap_commit_end( subheap )) return TRUE;

    addr = (void *)subheap_commit_end( subheap );
    size = commit_end - (char *)addr;

    if (NtAllocateVirtualMemory( NtCurrentProcess(), &addr, 0, &size, MEM_COMMIT,
                                 get_protection_type( heap->flags ) ))
    {
        WARN( "Could not commit %#Ix bytes at %p for heap %p\n", size, addr, heap );
        return FALSE;
    }

    subheap->data_size = (char *)commit_end - (char *)(subheap + 1);
    return TRUE;
}

static inline BOOL subheap_decommit( const struct heap *heap, SUBHEAP *subheap, const void *commit_end )
{
    char *base = subheap_base( subheap );
    SIZE_T size;
    void *addr;

    commit_end = ROUND_ADDR( (char *)commit_end + REGION_ALIGN - 1, REGION_ALIGN - 1 );
    if (subheap == &heap->subheap) commit_end = max( (char *)commit_end, (char *)base + heap->min_size );
    if (commit_end >= subheap_commit_end( subheap )) return TRUE;

    size = (char *)subheap_commit_end( subheap ) - (char *)commit_end;
    addr = (void *)commit_end;

    if (NtFreeVirtualMemory( NtCurrentProcess(), &addr, &size, MEM_DECOMMIT ))
    {
        WARN( "Could not decommit %#Ix bytes at %p for heap %p\n", size, addr, heap );
        return FALSE;
    }

    subheap->data_size = (char *)commit_end - (char *)(subheap + 1);
    return TRUE;
}

static void block_init_free( struct block *block, ULONG flags, SUBHEAP *subheap, SIZE_T block_size )
{
    const char *end = (char *)block + block_size, *commit_end = subheap_commit_end( subheap );
    struct entry *entry = (struct entry *)block;

    valgrind_make_writable( block, sizeof(*entry) );
    block_set_type( block, BLOCK_TYPE_FREE );
    block_set_base( block, subheap_base( subheap ) );
    block_set_flags( block, ~0, BLOCK_FLAG_FREE );
    block_set_size( block, block_size );

    /* If debugging, erase the freed block content */

    if (end > commit_end) end = commit_end;
    if (end > (char *)(entry + 1)) mark_block_free( entry + 1, end - (char *)(entry + 1), flags );
}

static void insert_free_block( struct heap *heap, ULONG flags, SUBHEAP *subheap, struct block *block )
{
    struct entry *entry = (struct entry *)block, *list;
    struct block *next;

    if ((next = next_block( subheap, block )))
    {
        /* set the next block PREV_FREE flag and back pointer */
        block_set_flags( next, 0, BLOCK_FLAG_PREV_FREE );
        valgrind_make_writable( (struct block **)next - 1, sizeof(struct block *) );
        *((struct block **)next - 1) = block;
    }

    list = find_free_list( heap, block_get_size( block ), !next );
    if (!next) list_add_before( &list->entry, &entry->entry );
    else list_add_after( &list->entry, &entry->entry );
}


/* fp: RtlFreeHeap's frame, for who frees (HEAPTRAP). NULL when a block that
 * left the ring is not to be freed (heap_trap_ring_exit). */
static struct block *heap_delay_free( struct heap *heap, ULONG flags, struct block *block, const void *fp )
{
    struct heap_trap_free info, old;
    struct block *tmp;

    heap_trap_tail( heap, flags, block, fp );
    if (heap == heap_owner_heap) heap_owner_free( block, fp );
    if (!heap->pending_free) return block;
    HEAP_TRAP_COUNT_UP( ring_frees );

    /* HEAPTRAP: who frees it and what it held, kept beside it in the ring */
    heap_trap_callers( fp, &info.ret0, &info.ret1 );
    memcpy( info.head, block + 1, sizeof(info.head) );
    info.tid = HandleToULong( NtCurrentTeb()->ClientId.UniqueThread );
    info.size = block_get_size( block );

    block_set_type( block, BLOCK_TYPE_DEAD );
    mark_block_free( block + 1, block_get_size( block ) - sizeof(*block), flags );

    heap_lock( heap, flags );

    tmp = heap->pending_free[heap->pending_pos];
    old = heap_trap_ring( heap )[heap->pending_pos];
    heap->pending_free[heap->pending_pos] = block;
    heap_trap_ring( heap )[heap->pending_pos] = info;
    heap->pending_pos = (heap->pending_pos + 1) % MAX_FREE_PENDING;

    heap_unlock( heap, flags );

    if (tmp && !heap_trap_ring_exit( heap, flags, tmp, &old )) return NULL;
    return tmp;
}


static NTSTATUS heap_free_block( struct heap *heap, ULONG flags, struct block *block )
{
    SUBHEAP *subheap = block_get_subheap( heap, block );
    SIZE_T block_size = block_get_size( block );
    struct entry *entry, *after = NULL, *before = NULL;
    struct block *next;

    if ((next = next_block( subheap, block )) && (block_get_flags( next ) & BLOCK_FLAG_FREE))
        after = (struct entry *)next;
    if (block_get_flags( block ) & BLOCK_FLAG_PREV_FREE) before = *((struct entry **)block - 1);

    /* HEAPTRAP: both free blocks to merge with are looked at before either
     * leaves its list. One with bad links is left where it is, and so is this
     * block, unfreed: a leak, where list_remove would write through those
     * links under the heap's lock (one run hung so). */
    if ((after && !heap_trap_unlink( heap, after, NULL, __func__ )) ||
        (before && !heap_trap_unlink( heap, before, block, __func__ )))
    {
        HEAP_TRAP_COUNT_UP( leaked );
        return STATUS_SUCCESS;
    }

    if (after)
    {
        /* merge with next block if it is free */
        entry = after;
        block_size += block_get_size( &entry->block );
        list_remove( &entry->entry );
        next = next_block( subheap, next );
    }

    if (before)
    {
        /* merge with previous block if it is free */
        entry = before;
        block_size += block_get_size( &entry->block );
        list_remove( &entry->entry );
        block = &entry->block;
    }

    if (block == first_block( subheap ) && !next && subheap != &heap->subheap)
    {
        /* free the subheap if it's empty and not the main one */
        void *addr = subheap_base( subheap );
        SIZE_T size = 0;

        list_remove( &subheap->entry );
        NtFreeVirtualMemory( NtCurrentProcess(), &addr, &size, MEM_RELEASE );
        return STATUS_SUCCESS;
    }

    block_init_free( block, flags, subheap, block_size );
    insert_free_block( heap, flags, subheap, block );

    /* keep room for a full committed block as hysteresis */
    if (!next) subheap_decommit( heap, subheap, (char *)((struct entry *)block + 1) + REGION_ALIGN );

    return STATUS_SUCCESS;
}


static struct block *split_block( struct heap *heap, ULONG flags, struct block *block,
                                  SIZE_T old_block_size, SIZE_T block_size )
{
    SUBHEAP *subheap = block_get_subheap( heap, block );

    if (old_block_size >= block_size + HEAP_MIN_BLOCK_SIZE)
    {
        block_set_size( block, block_size );
        return next_block( subheap, block );
    }

    block_set_size( block, old_block_size );
    return NULL;
}


static void *allocate_region( struct heap *heap, ULONG flags, SIZE_T *region_size, SIZE_T *commit_size )
{
    const SIZE_T align = 0x400 * sizeof(void*);  /* minimum alignment for virtual allocations */
    void *addr = NULL;
    NTSTATUS status;

    if (heap && !(flags & HEAP_GROWABLE) && (NtCurrentTeb()->Peb->OSPlatformId != VER_PLATFORM_WIN32_WINDOWS))
    {
        WARN( "Heap %p isn't growable, cannot allocate %#Ix bytes\n", heap, *region_size );
        return NULL;
    }

    *region_size = ROUND_SIZE( *region_size, align - 1 );
    *commit_size = ROUND_SIZE( *commit_size, align - 1 );

    /* allocate the memory block */
    if ((status = NtAllocateVirtualMemory( NtCurrentProcess(), &addr, 0, region_size, MEM_RESERVE,
                                           get_protection_type( flags ) )))
    {
        WARN( "Could not allocate %#Ix bytes, status %#lx\n", *region_size, status );
        return NULL;
    }
    if ((status = NtAllocateVirtualMemory( NtCurrentProcess(), &addr, 0, commit_size, MEM_COMMIT,
                                           get_protection_type( flags ) )))
    {
        WARN( "Could not commit %#Ix bytes, status %#lx\n", *commit_size, status );
        return NULL;
    }

    return addr;
}


static NTSTATUS heap_allocate_large( struct heap *heap, ULONG flags, SIZE_T block_size,
                                     SIZE_T size, void **ret )
{
    ARENA_LARGE *arena;
    SIZE_T total_size = ROUND_SIZE( sizeof(*arena) + size, REGION_ALIGN - 1 );
    struct block *block;

    if (total_size < size) return STATUS_NO_MEMORY;  /* overflow */
    if (!(arena = allocate_region( heap, flags, &total_size, &total_size ))) return STATUS_NO_MEMORY;

    block = &arena->block;
    arena->data_size = size;
    arena->block_size = (char *)arena + total_size - (char *)block;

    block_set_type( block, BLOCK_TYPE_LARGE );
    block_set_base( block, arena );
    block_set_flags( block, ~0, BLOCK_FLAG_LARGE | BLOCK_USER_FLAGS( flags ) );
    block_set_size( block, 0 );

    heap_lock( heap, flags );
    list_add_tail( &heap->large_list, &arena->entry );
    heap_unlock( heap, flags );

    valgrind_make_noaccess( (char *)block + sizeof(*block) + arena->data_size,
                            arena->block_size - sizeof(*block) - arena->data_size );

    *ret = block + 1;
    return STATUS_SUCCESS;
}


static NTSTATUS heap_free_large( struct heap *heap, ULONG flags, struct block *block )
{
    ARENA_LARGE *arena = CONTAINING_RECORD( block, ARENA_LARGE, block );
    LPVOID address = arena;
    SIZE_T size = 0;

    heap_lock( heap, flags );
    list_remove( &arena->entry );
    heap_unlock( heap, flags );

    return NtFreeVirtualMemory( NtCurrentProcess(), &address, &size, MEM_RELEASE );
}


static ARENA_LARGE *find_arena_large( const struct heap *heap, const struct block *block, BOOL heap_walk )
{
    ARENA_LARGE *arena;

    LIST_FOR_EACH_ENTRY( arena, &heap->large_list, ARENA_LARGE, entry )
    {
        if (contains( &arena->block, arena->block_size, block, 1 ))
            return !heap_walk || block == &arena->block ? arena : NULL;
    }

    return NULL;
}

static BOOL validate_large_block( const struct heap *heap, const struct block *block )
{
    const ARENA_LARGE *arena = CONTAINING_RECORD( block, ARENA_LARGE, block );
    const char *err = NULL;

    if (ROUND_ADDR( block, REGION_ALIGN - 1 ) != arena)
        err = "invalid block BLOCK_ALIGN";
    else if (block_get_size( block ))
        err = "invalid block size";
    else if (!(block_get_flags( block ) & BLOCK_FLAG_LARGE))
        err = "invalid block flags";
    else if (block_get_type( block ) != BLOCK_TYPE_LARGE)
        err = "invalid block type";
    else if (!contains( block, arena->block_size, block + 1, arena->data_size ))
        err = "invalid block size";

    if (err)
    {
        ERR( "heap %p, block %p: %s\n", heap, block, err );
        if (TRACE_ON(heap)) heap_dump( heap );
    }

    return !err;
}


static SUBHEAP *create_subheap( struct heap *heap, DWORD flags, SIZE_T total_size, SIZE_T commit_size )
{
    SIZE_T block_size;
    SUBHEAP *subheap;

    commit_size = ROUND_SIZE( max( commit_size, REGION_ALIGN ), REGION_ALIGN - 1 );
    total_size = min( max( commit_size, total_size ), 0xffff0000 );  /* don't allow a heap larger than 4GB */

    if (!(subheap = allocate_region( heap, flags, &total_size, &commit_size ))) return NULL;

    subheap->user_value = heap;
    subheap_set_bounds( subheap, (char *)subheap + commit_size, (char *)subheap + total_size );
    block_size = (SIZE_T)ROUND_ADDR( subheap_size( subheap ) - subheap_overhead( subheap ), BLOCK_ALIGN - 1 );
    block_init_free( first_block( subheap ), flags, subheap, block_size );

    list_add_head( &heap->subheap_list, &subheap->entry );

    return subheap;
}


/* HEAPTRAP: a free list cut short before a bad entry. The last good entry
 * the search passed (last, or its list's head) is linked to the head of the
 * next list, both of them known whole: the bad entry and the rest of its
 * list are left out for good, a leak, and every list after stays as it was.
 * Breaking off the search instead (the first take) made each later search
 * meet the same entry and make a new subheap, growing until memory ran out
 * Returns where the search goes on. */
static struct list *heap_trap_cut( struct heap *heap, struct entry *head, struct entry *last )
{
    unsigned int index = head - heap->free_lists;
    struct entry *next = index + 1 < FREE_LIST_COUNT ? &heap->free_lists[index + 1] : &heap->free_lists[0];

    last->entry.next = &next->entry;
    next->entry.prev = &last->entry;
    HEAP_TRAP_COUNT_UP( lists_cut );
    return &last->entry;
}

static struct block *find_free_block( struct heap *heap, ULONG flags, SIZE_T block_size )
{
    struct entry *head = find_free_list( heap, block_size, FALSE ), *last = head;
    struct list *ptr = &head->entry;
    struct entry *entry;
    struct block *block;
    SIZE_T total_size;
    SUBHEAP *subheap;

    /* Find a suitable free list, and in it find a block large enough */

    while ((ptr = list_next( &heap->free_lists[0].entry, ptr )))
    {
        entry = LIST_ENTRY( ptr, struct entry, entry );
        block = &entry->block;
        /* HEAPTRAP: an entry whose link on cannot be followed, or one about to
         * be taken whose links are bad, is cut off with the rest of its list,
         * and the search goes on with the next list (one run failed
         * following two floats 1.0) */
        if (!heap_trap_entry_ok( entry ))
        {
            heap_trap_unlink( heap, entry, NULL, __func__ );
            ptr = heap_trap_cut( heap, head, last );
            continue;
        }
        if (block_get_flags( block ) == BLOCK_FLAG_FREE_LINK)
        {
            if (entry >= heap->free_lists && entry < heap->free_lists + FREE_LIST_COUNT) head = entry;
            last = entry;
            continue;
        }
        if (block_get_size( block ) >= block_size)
        {
            if (!subheap_commit( heap, block_get_subheap( heap, block ), block, block_size )) return NULL;
            if (!heap_trap_unlink( heap, entry, NULL, __func__ ))
            {
                ptr = heap_trap_cut( heap, head, last );
                continue;
            }
            list_remove( &entry->entry );
            return block;
        }
        last = entry;
    }

    /* make sure we can fit the block and a free entry at the end */
    total_size = sizeof(SUBHEAP) + block_size + sizeof(struct entry);
    if (total_size < block_size) return NULL;  /* overflow */

    if ((subheap = create_subheap( heap, flags, max( heap->grow_size, total_size ), total_size )))
    {
        heap->grow_size = min( heap->grow_size * 2, HEAP_MAX_GROW_SIZE );
    }
    else while (!subheap)  /* shrink the grow size again if we are running out of space */
    {
        if (heap->grow_size <= total_size || heap->grow_size <= 4 * 1024 * 1024) return NULL;
        heap->grow_size /= 2;
        subheap = create_subheap( heap, flags, max( heap->grow_size, total_size ), total_size );
    }

    TRACE( "created new sub-heap %p of %#Ix bytes for heap %p\n", subheap, subheap_size( subheap ), heap );

    return first_block( subheap );
}


static BOOL is_valid_free_block( const struct heap *heap, const struct block *block )
{
    unsigned int i;

    if (find_subheap( heap, block, FALSE )) return TRUE;
    for (i = 0; i < FREE_LIST_COUNT; i++) if (block == &heap->free_lists[i].block) return TRUE;
    return FALSE;
}

static BOOL validate_free_block( const struct heap *heap, const SUBHEAP *subheap, const struct block *block )
{
    const char *err = NULL, *base = subheap_base( subheap ), *commit_end = subheap_commit_end( subheap );
    const struct entry *entry = (struct entry *)block;
    const struct block *prev, *next;
    DWORD flags = heap->flags;

    if ((ULONG_PTR)(block + 1) % BLOCK_ALIGN)
        err = "invalid block BLOCK_ALIGN";
    else if (block_get_type( block ) != BLOCK_TYPE_FREE)
        err = "invalid block header";
    else if (!(block_get_flags( block ) & BLOCK_FLAG_FREE) || (block_get_flags( block ) & BLOCK_FLAG_PREV_FREE))
        err = "invalid block flags";
    else if (!contains( base, subheap_size( subheap ), block, block_get_size( block ) ))
        err = "invalid block size";
    else if (!is_valid_free_block( heap, (next = &LIST_ENTRY( entry->entry.next, struct entry, entry )->block) ))
        err = "invalid next free block pointer";
    else if (!(block_get_flags( next ) & BLOCK_FLAG_FREE) || block_get_type( next ) != BLOCK_TYPE_FREE)
        err = "invalid next free block header";
    else if (!is_valid_free_block( heap, (prev = &LIST_ENTRY( entry->entry.prev, struct entry, entry )->block) ))
        err = "invalid previous free block pointer";
    else if (!(block_get_flags( prev ) & BLOCK_FLAG_FREE) || block_get_type( prev ) != BLOCK_TYPE_FREE)
        err = "invalid previous free block header";
    else if ((next = next_block( subheap, block )))
    {
        if (!(block_get_flags( next ) & BLOCK_FLAG_PREV_FREE))
            err = "invalid next block flags";
        if (*((struct block **)next - 1) != block)
            err = "invalid next block back pointer";
    }

    if (!err && (flags & HEAP_FREE_CHECKING_ENABLED))
    {
        const char *ptr = (char *)(entry + 1), *end = (char *)block + block_get_size( block );
        if (next) end -= sizeof(struct block *);
        if (end > commit_end) end = commit_end;
        while (!err && ptr < end)
        {
            if (*(DWORD *)ptr != BLOCK_FILL_FREE) err = "free block overwritten";
            ptr += sizeof(DWORD);
        }
    }

    if (err)
    {
        ERR( "heap %p, block %p: %s\n", heap, block, err );
        if (TRACE_ON(heap)) heap_dump( heap );
    }

    return !err;
}


static BOOL validate_used_block( const struct heap *heap, const SUBHEAP *subheap, const struct block *block,
                                 unsigned int expected_block_type )
{
    const char *err = NULL, *base = NULL, *commit_end;
    DWORD flags = heap->flags;
    const struct block *next;
    ARENA_LARGE *arena_large;
    int i;

    if (subheap)
    {
        base = subheap_base( subheap );
        commit_end = subheap_commit_end( subheap );
    }
    else if ((arena_large = find_arena_large( heap, block, FALSE )))
    {
        if (!validate_large_block( heap, &arena_large->block )) return FALSE;
        if (block == &arena_large->block) return TRUE;

        if (contains( &arena_large->block + 1, arena_large->data_size, block, sizeof(*block) )
            && block_get_flags( block ) & BLOCK_FLAG_LFH)
        {
            base = (char *)arena_large;
            commit_end = (char *)(arena_large + 1) + arena_large->data_size;
        }
    }
    if (!base)
    {
        WARN( "heap %p, ptr %p: block region not found.\n", heap, block + 1 );
        return FALSE;
    }

    if ((ULONG_PTR)(block + 1) % BLOCK_ALIGN)
        err = "invalid block BLOCK_ALIGN";
    else if (block_get_type( block ) != BLOCK_TYPE_USED && block_get_type( block ) != BLOCK_TYPE_DEAD)
        err = "invalid block header";
    else if (expected_block_type && block_get_type( block ) != expected_block_type)
        err = "invalid block type";
    else if (block_get_flags( block ) & BLOCK_FLAG_FREE)
        err = "invalid block flags";
    else if (!contains( base, commit_end - base, block, block_get_size( block ) ))
        err = "invalid block size";
    else if (block->tail_size > block_get_size( block ) - sizeof(*block))
        err = "invalid block unused size";
    else if (!(block_get_flags( block ) & BLOCK_FLAG_LFH) /* LFH blocks do not use BLOCK_FLAG_PREV_FREE or back pointer */
             && (next = next_block( subheap, block )) && (block_get_flags( next ) & BLOCK_FLAG_PREV_FREE))
        err = "invalid next block flags";
    else if (block_get_flags( block ) & BLOCK_FLAG_PREV_FREE)
    {
        const struct block *prev = *((struct block **)block - 1);
        if (!is_valid_free_block( heap, prev ))
            err = "invalid previous block pointer";
        else if (!(block_get_flags( prev ) & BLOCK_FLAG_FREE) || block_get_type( prev ) != BLOCK_TYPE_FREE)
            err = "invalid previous block flags";
        if ((char *)prev + block_get_size( prev ) != (char *)block)
            err = "invalid previous block size";
    }

    if (!err && block_get_type( block ) == BLOCK_TYPE_DEAD)
    {
        const char *ptr = (char *)(block + 1), *end = (char *)block + block_get_size( block );
        while (!err && ptr < end)
        {
            if (*(DWORD *)ptr != BLOCK_FILL_FREE) err = "free block overwritten";
            ptr += sizeof(DWORD);
        }
    }
    else if (!err && (flags & HEAP_TAIL_CHECKING_ENABLED))
    {
        const unsigned char *tail = (unsigned char *)block + block_get_size( block ) - block->tail_size;
        for (i = 0; !err && i < BLOCK_ALIGN; i++) if (tail[i] != BLOCK_FILL_TAIL) err = "invalid block tail";
    }

    if (err)
    {
        ERR( "heap %p, block %p: %s\n", heap, block, err );
        if (TRACE_ON(heap)) heap_dump( heap );
    }

    return !err;
}


static BOOL heap_validate_ptr( const struct heap *heap, const void *ptr )
{
    const struct block *block = (struct block *)ptr - 1;

    return validate_used_block( heap, find_subheap( heap, block, FALSE ), block, BLOCK_TYPE_USED );
}

static BOOL heap_validate( const struct heap *heap )
{
    const ARENA_LARGE *large_arena;
    const struct block *block;
    const SUBHEAP *subheap;

    LIST_FOR_EACH_ENTRY( subheap, &heap->subheap_list, SUBHEAP, entry )
    {
        if (!check_subheap( subheap, heap ))
        {
            ERR( "heap %p, subheap %p corrupted sizes or user_value\n", heap, subheap );
            if (TRACE_ON(heap)) heap_dump( heap );
            return FALSE;
        }

        for (block = first_block( subheap ); block; block = next_block( subheap, block ))
        {
            if (block_get_flags( block ) & BLOCK_FLAG_FREE)
            {
                if (!validate_free_block( heap, subheap, block )) return FALSE;
            }
            else
            {
                if (!validate_used_block( heap, subheap, block, 0 )) return FALSE;
            }
        }
    }

    if (heap->pending_free)
    {
        unsigned int i;

        for (i = 0; i < MAX_FREE_PENDING; i++)
        {
            if (!(block = heap->pending_free[i])) break;

            if (!validate_used_block( heap, find_subheap( heap, block, FALSE ), block, BLOCK_TYPE_DEAD ))
            {
                ERR( "heap %p: failed to to validate delayed free block %p\n", heap, block );
                return FALSE;
            }
        }

        for (; i < MAX_FREE_PENDING; i++)
        {
            if ((block = heap->pending_free[i]))
            {
                ERR( "heap %p: unexpected delayed freed block %p at slot %u\n", heap, block, i );
                if (TRACE_ON(heap)) heap_dump( heap );
                return FALSE;
            }
        }
    }

    LIST_FOR_EACH_ENTRY( large_arena, &heap->large_list, ARENA_LARGE, entry )
        if (!validate_large_block( heap, &large_arena->block )) return FALSE;

    return TRUE;
}

/* fp and api: the heap function's frame and name, for HEAPTRAP's line */
static inline struct block *unsafe_block_from_ptr( struct heap *heap, ULONG flags, const void *ptr,
                                                   const void *fp, const char *api )
{
    struct block *block = (struct block *)ptr - 1;
    const char *err = NULL;
    SUBHEAP *subheap;

    if (flags & HEAP_VALIDATE)
    {
        heap_lock( heap, flags );
        if (!heap_validate_ptr( heap, ptr )) block = NULL;
        heap_unlock( heap, flags );
        return block;
    }

    if ((ULONG_PTR)ptr % BLOCK_ALIGN)
        err = "invalid ptr alignment";
    else if (block_get_type( block ) == BLOCK_TYPE_DEAD)
        err = "delayed freed block";
    else if (block_get_type( block ) == BLOCK_TYPE_FREE)
        err = "already freed block";
    else if (block_get_flags( block ) & BLOCK_FLAG_LFH)
    {
        /* LFH block base_offset points to the group, not the subheap */
        if (block_get_type( block ) != BLOCK_TYPE_USED)
            err = "invalid block type";
    }
    else if ((subheap = block_get_subheap( heap, block )) >= (SUBHEAP *)block)
        err = "invalid base offset";
    else if (block_get_type( block ) == BLOCK_TYPE_USED)
    {
        const char *base = subheap_base( subheap ), *commit_end = subheap_commit_end( subheap );
        if (subheap->user_value != heap) err = "mismatching heap";
        else if (!contains( base, commit_end - base, block, block_get_size( block ) )) err = "invalid block size";
    }
    else if (block_get_type( block ) == BLOCK_TYPE_LARGE)
    {
        ARENA_LARGE *large = subheap_base( subheap );
        if (block != &large->block) err = "invalid large block";
    }
    else
    {
        err = "invalid block type";
    }

    /* HEAPTRAP double-free, bad-pointer: a free or a reallocation refused as
     * before, now said aloud; a size or user value asked of a pointer that is
     * none (kernelbase asks so of its HGLOBALs) is left to WARN as it was */
    if (err && api) heap_trap_bad_block( heap, flags, block, err, fp, api );
    else if (err) WARN( "heap %p, block %p: %s\n", heap, block, err );
    return err ? NULL : block;
}

static DWORD heap_flags_from_global_flag( DWORD flag )
{
    DWORD ret = 0;

    if (flag & FLG_HEAP_ENABLE_TAIL_CHECK)
        ret |= HEAP_TAIL_CHECKING_ENABLED;
    if (flag & FLG_HEAP_ENABLE_FREE_CHECK)
        ret |= HEAP_FREE_CHECKING_ENABLED;
    if (flag & FLG_HEAP_VALIDATE_PARAMETERS)
        ret |= HEAP_VALIDATE_PARAMS | HEAP_TAIL_CHECKING_ENABLED | HEAP_FREE_CHECKING_ENABLED;
    if (flag & FLG_HEAP_VALIDATE_ALL)
        ret |= HEAP_VALIDATE_ALL | HEAP_TAIL_CHECKING_ENABLED | HEAP_FREE_CHECKING_ENABLED;
    if (flag & FLG_HEAP_DISABLE_COALESCING)
        ret |= HEAP_DISABLE_COALESCE_ON_FREE;
    if (flag & FLG_HEAP_PAGE_ALLOCS)
        ret |= HEAP_PAGE_ALLOCS;

    return ret;
}

/***********************************************************************
 *           heap_set_debug_flags
 */
static void heap_set_debug_flags( HANDLE handle )
{
    ULONG global_flags = RtlGetNtGlobalFlags();
    DWORD dummy, flags, force_flags;
    struct heap *heap;

    if (TRACE_ON(heap)) global_flags |= FLG_HEAP_VALIDATE_ALL;
    if (WARN_ON(heap)) global_flags |= FLG_HEAP_VALIDATE_PARAMETERS;

    heap = unsafe_heap_from_handle( handle, 0, &dummy );
    flags = heap_flags_from_global_flag( global_flags );
    force_flags = (heap->flags | flags) & ~(HEAP_SHARED|HEAP_DISABLE_COALESCE_ON_FREE);

    if (global_flags & FLG_HEAP_ENABLE_TAGGING) flags |= HEAP_SHARED;
    if (!(global_flags & FLG_HEAP_PAGE_ALLOCS)) force_flags &= ~(HEAP_GROWABLE|HEAP_PRIVATE);

    if (RUNNING_ON_VALGRIND) flags = 0; /* no sense in validating since Valgrind catches accesses */

    heap->flags |= flags;
    heap->force_flags |= force_flags;

    if (flags & (HEAP_FREE_CHECKING_ENABLED | HEAP_TAIL_CHECKING_ENABLED))  /* fix existing blocks */
    {
        struct block *block;
        SUBHEAP *subheap;

        LIST_FOR_EACH_ENTRY( subheap, &heap->subheap_list, SUBHEAP, entry )
        {
            const char *commit_end = subheap_commit_end( subheap );

            if (!check_subheap( subheap, heap )) break;

            for (block = first_block( subheap ); block; block = next_block( subheap, block ))
            {
                if (block_get_flags( block ) & BLOCK_FLAG_FREE)
                {
                    char *data = (char *)block + block_get_overhead( block ), *end = (char *)block + block_get_size( block );
                    if (next_block( subheap, block )) end -= sizeof(struct block *);
                    if (end > commit_end) mark_block_free( data, commit_end - data, flags );
                    else mark_block_free( data, end - data, flags );
                }
                else
                {
                    if (block_get_type( block ) == BLOCK_TYPE_DEAD) mark_block_free( block + 1, block_get_size( block ) - sizeof(*block), flags );
                    else mark_block_tail( block, flags );
                }
            }
        }
    }

    if ((heap->flags & HEAP_GROWABLE) && !heap->pending_free &&
        ((flags & HEAP_FREE_CHECKING_ENABLED) || RUNNING_ON_VALGRIND))
    {
        /* with who freed each block after the ring (heap_trap_ring): 40 KB
         * more a heap, and only a heap with the free check has one */
        heap->pending_free = RtlAllocateHeap( handle, HEAP_ZERO_MEMORY,
                                              MAX_FREE_PENDING * (sizeof(*heap->pending_free) +
                                                                  sizeof(struct heap_trap_free)) );
        heap->pending_pos = 0;
    }
}


/***********************************************************************
 *           RtlCreateHeap   (NTDLL.@)
 */
HANDLE WINAPI RtlCreateHeap( ULONG flags, void *addr, SIZE_T total_size, SIZE_T commit_size,
                             void *lock, RTL_HEAP_PARAMETERS *params )
{
    struct entry *entry;
    struct heap *heap;
    SIZE_T block_size;
    SUBHEAP *subheap;
    unsigned int i;

    TRACE( "flags %#lx, addr %p, total_size %#Ix, commit_size %#Ix, lock %p, params %p\n",
           flags, addr, total_size, commit_size, lock, params );

    flags &= ~(HEAP_TAIL_CHECKING_ENABLED|HEAP_FREE_CHECKING_ENABLED);
    if (process_heap) flags |= HEAP_PRIVATE;
    if (!process_heap || !total_size || (flags & HEAP_SHARED)) flags |= HEAP_GROWABLE;
    commit_size = ROUND_SIZE( commit_size, INITIAL_COMMIT_ALIGN - 1 );
    if (!total_size) total_size = ROUND_SIZE( commit_size + 1 /* + 1 is intentional */, REGION_ALIGN - 1 );

    if (!(heap = addr))
    {
        if (!commit_size) commit_size = REGION_ALIGN;
        total_size = min( max( total_size, commit_size ), 0xffff0000 );  /* don't allow a heap larger than 4GB */
        commit_size = min( total_size, ROUND_SIZE( commit_size, REGION_ALIGN - 1 ) );
        if (!(heap = allocate_region( NULL, flags, &total_size, &commit_size ))) return 0;
    }

    heap->ffeeffee      = 0xffeeffee;
    heap->auto_flags    = (flags & HEAP_GROWABLE);
    heap->flags         = (flags & ~HEAP_SHARED);
    heap->compat_info   = HEAP_STD;
    heap->magic         = HEAP_MAGIC;
    heap->grow_size     = HEAP_INITIAL_GROW_SIZE;
    heap->min_size      = commit_size;
    list_init( &heap->subheap_list );
    list_init( &heap->large_list );

    list_init( &heap->free_lists[0].entry );
    for (i = 0, entry = heap->free_lists; i < FREE_LIST_COUNT; i++, entry++)
    {
        block_set_flags( &entry->block, ~0, BLOCK_FLAG_FREE_LINK );
        block_set_size( &entry->block, 0 );
        block_set_type( &entry->block, BLOCK_TYPE_FREE );
        block_set_base( &entry->block, heap );
        if (i) list_add_after( &entry[-1].entry, &entry->entry );
    }

    if (!process_heap)  /* do it by hand to avoid memory allocations */
    {
        heap->cs.DebugInfo      = &process_heap_cs_debug;
        heap->cs.LockCount      = -1;
        heap->cs.RecursionCount = 0;
        heap->cs.OwningThread   = 0;
        heap->cs.LockSemaphore  = 0;
        heap->cs.SpinCount      = 0;
        process_heap_cs_debug.CriticalSection = &heap->cs;
    }
    else
    {
        RtlInitializeCriticalSectionEx( &heap->cs, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO );
        heap->cs.DebugInfo->Spare[0] = (DWORD_PTR)(__FILE__ ": heap.cs");
    }

    subheap = &heap->subheap;
    subheap->user_value = heap;
    subheap_set_bounds( subheap, (char *)heap + commit_size, (char *)heap + total_size );
    block_size = (SIZE_T)ROUND_ADDR( subheap_size( subheap ) - subheap_overhead( subheap ), BLOCK_ALIGN - 1 );
    block_init_free( first_block( subheap ), flags, subheap, block_size );

    insert_free_block( heap, flags, subheap, first_block( subheap ) );
    list_add_head( &heap->subheap_list, &subheap->entry );

    heap_set_debug_flags( heap );

    if (heap->flags & HEAP_GROWABLE)
    {
        SIZE_T size = (sizeof(struct bin) + sizeof(struct group *) * ARRAY_SIZE(affinity_mapping)) * BLOCK_SIZE_BIN_COUNT;
        NtAllocateVirtualMemory( NtCurrentProcess(), (void *)&heap->bins,
                                 0, &size, MEM_COMMIT, PAGE_READWRITE );

        for (i = 0; heap->bins && i < BLOCK_SIZE_BIN_COUNT; ++i)
        {
            RtlInitializeSListHead( &heap->bins[i].groups );
            /* offset affinity_group_base to interleave the bin affinity group pointers */
            heap->bins[i].affinity_group_base = (struct group **)(heap->bins + BLOCK_SIZE_BIN_COUNT) + i;
        }
    }

    /* link it into the per-process heap list */
    if (process_heap)
    {
        RtlEnterCriticalSection( &process_heap->cs );
        list_add_head( &process_heap->entry, &heap->entry );
        RtlLeaveCriticalSection( &process_heap->cs );
    }
    else if (!addr)
    {
        process_heap = heap;  /* assume the first heap we create is the process main heap */
        list_init( &process_heap->entry );
        wine_nx_heap_traps.heap_flags = heap->flags;  /* HEAPTRAP: for the runtime's line */
        heap_owner_start( heap );                     /* HEAPTRAP owners, with the heap flags */
    }

    return heap;
}


/***********************************************************************
 *           RtlDestroyHeap   (NTDLL.@)
 *
 * Destroy a Heap created with RtlCreateHeap().
 *
 * PARAMS
 *  heap [I] Heap to destroy.
 *
 * RETURNS
 *  Success: A NULL HANDLE, if heap is NULL or it was destroyed
 *  Failure: The Heap handle, if heap is the process heap.
 */
HANDLE WINAPI RtlDestroyHeap( HANDLE handle )
{
    SUBHEAP *subheap, *next;
    ARENA_LARGE *arena, *arena_next;
    struct block **pending, **tmp;
    struct heap *heap;
    ULONG heap_flags;
    SIZE_T size;
    void *addr;

    TRACE( "handle %p\n", handle );

    if (!(heap = unsafe_heap_from_handle( handle, 0, &heap_flags )) && handle &&
        (((struct heap *)handle)->flags & HEAP_VALIDATE_PARAMS) &&
        NtCurrentTeb()->Peb->BeingDebugged)
    {
        DbgPrint( "Attempt to destroy an invalid heap\n" );
        DbgBreakPoint();
    }
    if (!heap) return handle;

    if ((pending = heap->pending_free))
    {
        heap->pending_free = NULL;
        for (tmp = pending; *tmp && tmp != pending + MAX_FREE_PENDING; ++tmp)
        {
            NTSTATUS status = heap_free_block_lfh( heap, heap->flags, *tmp, NULL );

            /* a group block it refused is no block of the subheaps (HEAPTRAP) */
            if (!status || status == STATUS_INVALID_PARAMETER) continue;
            heap_free_block( heap, heap->flags, *tmp );
        }
        RtlFreeHeap( handle, 0, pending );
    }

    if (heap == process_heap) return handle; /* cannot delete the main process heap */

    /* remove it from the per-process list */
    RtlEnterCriticalSection( &process_heap->cs );
    list_remove( &heap->entry );
    RtlLeaveCriticalSection( &process_heap->cs );

    heap->cs.DebugInfo->Spare[0] = 0;
    RtlDeleteCriticalSection( &heap->cs );

    LIST_FOR_EACH_ENTRY_SAFE( arena, arena_next, &heap->large_list, ARENA_LARGE, entry )
    {
        list_remove( &arena->entry );
        size = 0;
        addr = arena;
        NtFreeVirtualMemory( NtCurrentProcess(), &addr, &size, MEM_RELEASE );
    }
    LIST_FOR_EACH_ENTRY_SAFE( subheap, next, &heap->subheap_list, SUBHEAP, entry )
    {
        if (subheap == &heap->subheap) continue;  /* do this one last */
        valgrind_notify_free_all( subheap, heap );
        list_remove( &subheap->entry );
        size = 0;
        addr = ROUND_ADDR( subheap, REGION_ALIGN - 1 );
        NtFreeVirtualMemory( NtCurrentProcess(), &addr, &size, MEM_RELEASE );
    }
    valgrind_notify_free_all( &heap->subheap, heap );
    if ((addr = heap->bins))
    {
        size = 0;
        NtFreeVirtualMemory( NtCurrentProcess(), &addr, &size, MEM_RELEASE );
    }
    size = 0;
    addr = heap;
    NtFreeVirtualMemory( NtCurrentProcess(), &addr, &size, MEM_RELEASE );
    return 0;
}

static SIZE_T heap_get_block_size( const struct heap *heap, ULONG flags, SIZE_T size )
{
    static const ULONG padd_flags = HEAP_VALIDATE | HEAP_VALIDATE_ALL | HEAP_VALIDATE_PARAMS | HEAP_ADD_USER_INFO;
    static const ULONG check_flags = HEAP_TAIL_CHECKING_ENABLED | HEAP_FREE_CHECKING_ENABLED | HEAP_CHECKING_ENABLED;
    SIZE_T overhead, block_size;

    if ((flags & check_flags)) overhead = BLOCK_ALIGN;
    else overhead = sizeof(struct block);

    if ((flags & HEAP_TAIL_CHECKING_ENABLED) || RUNNING_ON_VALGRIND) overhead += BLOCK_ALIGN;
    if (flags & padd_flags) overhead += BLOCK_ALIGN;

    if (size < BLOCK_ALIGN) size = BLOCK_ALIGN;
    block_size = ROUND_SIZE( size + overhead, BLOCK_ALIGN - 1 );

    if (block_size < size) return ~0U;  /* overflow */
    if (block_size < HEAP_MIN_BLOCK_SIZE) block_size = HEAP_MIN_BLOCK_SIZE;
    return block_size;
}

static NTSTATUS heap_allocate_block( struct heap *heap, ULONG flags, SIZE_T block_size, SIZE_T size, void **ret )
{
    struct block *block, *next;
    SIZE_T old_block_size;
    SUBHEAP *subheap;

    /* Locate a suitable free block */

    if (!(block = find_free_block( heap, flags, block_size ))) return STATUS_NO_MEMORY;
    /* read the free block size, changing block type or flags may alter it */
    old_block_size = block_get_size( block );
    subheap = block_get_subheap( heap, block );

    if ((next = split_block( heap, flags, block, old_block_size, block_size )))
    {
        block_init_free( next, flags, subheap, old_block_size - block_size );
        insert_free_block( heap, flags, subheap, next );
    }

    block_set_type( block, BLOCK_TYPE_USED );
    block_set_flags( block, ~0, BLOCK_USER_FLAGS( flags ) );
    block->tail_size = block_get_size( block ) - sizeof(*block) - size;
    initialize_block( block, 0, size, flags );
    mark_block_tail( block, flags );

    if ((next = next_block( subheap, block ))) block_set_flags( next, BLOCK_FLAG_PREV_FREE, 0 );

    *ret = block + 1;
    return STATUS_SUCCESS;
}

/* Low Fragmentation Heap frontend */

/* header for every LFH block group */
struct DECLSPEC_ALIGN(BLOCK_ALIGN) group
{
    SLIST_ENTRY entry;
    /* one bit for each free block and the highest bit for GROUP_FLAG_FREE */
    LONG free_bits;
    /* affinity of the thread which last allocated from this group */
    LONG affinity;
    /* first block of a group, required for alignment */
    struct block first_block;
};

#define GROUP_BLOCK_COUNT     (sizeof(((struct group *)0)->free_bits) * 8 - 1)
#define GROUP_FLAG_FREE       (1u << GROUP_BLOCK_COUNT)

static inline UINT block_get_group_index( const struct block *block )
{
    return block->base_offset;
}

static inline struct group *block_get_group( const struct block *block )
{
    SIZE_T block_size = block_get_size( block );
    void *first_block = (char *)block - block_get_group_index( block ) * block_size;
    return CONTAINING_RECORD( first_block, struct group, first_block );
}

static inline void block_set_group( struct block *block, SIZE_T block_size, const struct group *group )
{
    SIZE_T offset = (char *)block - (char *)&group->first_block;
    block->base_offset = offset / block_size;
}

static inline struct block *group_get_block( struct group *group, SIZE_T block_size, UINT index )
{
    char *first_block = (char *)&group->first_block;
    return (struct block *)(first_block + index * block_size);
}

/* lookup a free block using the group free_bits, the current thread must own the group */
static inline struct block *group_find_free_block( struct group *group, SIZE_T block_size )
{
    ULONG i, free_bits = ReadNoFence( &group->free_bits );
    /* free_bits will never be 0 as the group is unlinked when it's fully used */
    BitScanForward( &i, free_bits );
    InterlockedAnd( &group->free_bits, ~(1 << i) );
    return group_get_block( group, block_size, i );
}

/* allocate a new group block using non-LFH allocation, returns a group owned by current thread */
static struct group *group_allocate( struct heap *heap, ULONG flags, SIZE_T block_size )
{
    SIZE_T i, group_size, group_block_size;
    struct group *group;
    NTSTATUS status;

    group_size = offsetof( struct group, first_block ) + GROUP_BLOCK_COUNT * block_size;
    group_block_size = heap_get_block_size( heap, flags, group_size );

    heap_lock( heap, flags );

    if (group_block_size >= HEAP_MIN_LARGE_BLOCK_SIZE)
        status = heap_allocate_large( heap, flags & ~HEAP_ZERO_MEMORY, group_block_size, group_size, (void **)&group );
    else
        status = heap_allocate_block( heap, flags & ~HEAP_ZERO_MEMORY, group_block_size, group_size, (void **)&group );

    heap_unlock( heap, flags );

    if (status) return NULL;

    block_set_flags( (struct block *)group - 1, 0, BLOCK_FLAG_LFH );
    group->free_bits = ~GROUP_FLAG_FREE;

    for (i = 0; i < GROUP_BLOCK_COUNT; ++i)
    {
        struct block *block = group_get_block( group, block_size, i );
        valgrind_make_writable( block, sizeof(*block) );
        block_set_type( block, BLOCK_TYPE_FREE );
        block_set_flags( block, ~0, BLOCK_FLAG_FREE | BLOCK_FLAG_LFH );
        block_set_group( block, block_size, group );
        block_set_size( block, block_size );
        mark_block_free( block + 1, (char *)block + block_size - (char *)(block + 1), flags );
    }

    return group;
}

/* release a fully freed group to the non-LFH subheap, group must be owned by current thread */
static NTSTATUS group_release( struct heap *heap, ULONG flags, struct bin *bin, struct group *group )
{
    struct block *block = (struct block *)group - 1;
    NTSTATUS status;

    heap_lock( heap, flags );

    block_set_flags( block, BLOCK_FLAG_LFH, 0 );

    if (block_get_flags( block ) & BLOCK_FLAG_LARGE)
        status = heap_free_large( heap, flags, block );
    else
        status = heap_free_block( heap, flags, block );

    heap_unlock( heap, flags );

    return status;
}

static inline ULONG heap_current_thread_affinity(void)
{
    ULONG affinity;

    if (!(affinity = NtCurrentTeb()->HeapVirtualAffinity))
    {
        affinity = InterlockedIncrement( &next_thread_affinity );
        affinity = affinity_mapping[affinity % ARRAY_SIZE(affinity_mapping)];
        NtCurrentTeb()->HeapVirtualAffinity = affinity;
    }

    return affinity;
}

/* acquire a group from the bin, thread takes ownership of a shared group or allocates a new one */
static struct group *heap_acquire_bin_group( struct heap *heap, ULONG flags, SIZE_T block_size, struct bin *bin )
{
    ULONG affinity = NtCurrentTeb()->HeapVirtualAffinity;
    struct group *group;
    SLIST_ENTRY *entry;

    if ((group = InterlockedExchangePointer( (void *)bin_get_affinity_group( bin, affinity ), NULL )))
        return group;

    if ((entry = RtlInterlockedPopEntrySList( &bin->groups )))
        return CONTAINING_RECORD( entry, struct group, entry );

    return group_allocate( heap, flags, block_size );
}

/* release a thread owned and fully freed group to the bin shared group, or free its memory */
static NTSTATUS heap_release_bin_group( struct heap *heap, ULONG flags, struct bin *bin, struct group *group )
{
    ULONG affinity = group->affinity;

    /* using InterlockedExchangePointer here would possibly return a group that has used blocks,
     * we prefer keeping our fully freed group instead for reduced memory consumption.
     */
    if (!InterlockedCompareExchangePointer( (void *)bin_get_affinity_group( bin, affinity ), group, NULL ))
        return STATUS_SUCCESS;

    /* try re-using the block group instead of releasing it */
    if (RtlQueryDepthSList( &bin->groups ) <= ARRAY_SIZE(affinity_mapping))
    {
        RtlInterlockedPushEntrySList( &bin->groups, &group->entry );
        return STATUS_SUCCESS;
    }

    return group_release( heap, flags, bin, group );
}

static struct block *find_free_bin_block( struct heap *heap, ULONG flags, SIZE_T block_size, struct bin *bin )
{
    ULONG affinity = heap_current_thread_affinity();
    struct block *block;
    struct group *group;

    /* acquire a group, the thread will own it and no other thread can clear free bits.
     * some other thread might still set the free bits if they are freeing blocks.
     */
    if (!(group = heap_acquire_bin_group( heap, flags, block_size, bin ))) return NULL;
    group->affinity = affinity;

    block = group_find_free_block( group, block_size );

    /* serialize with heap_free_block_lfh: atomically set GROUP_FLAG_FREE when the free bits are all 0. */
    if (ReadNoFence( &group->free_bits ) || InterlockedCompareExchange( &group->free_bits, GROUP_FLAG_FREE, 0 ))
    {
        /* if GROUP_FLAG_FREE isn't set, thread is responsible for putting it back into group list. */
        if ((group = InterlockedExchangePointer( (void *)bin_get_affinity_group( bin, affinity ), group )))
            RtlInterlockedPushEntrySList( &bin->groups, &group->entry );
    }

    return block;
}

/* HEAPTRAP lfh-block-not-free: the block find_free_bin_block took by its
 * bit, which only a free of it sets, has the header a free puts there. When
 * not, the bit was set by no free of this block (a write into the group, a
 * header overwritten from the block before it, or a fault of the LFH), and
 * handing it out would give it a second owner: it is said and kept back, and
 * the allocation goes to the heap's lists, as one does when the LFH has none.
 * One compare a block. */
static BOOL heap_trap_lfh_take( const struct heap *heap, const struct block *block, SIZE_T block_size,
                                const void *fp )
{
    const void *ret0, *ret1;
    char where[32], data[48], context[64];
    unsigned int count;

    HEAP_TRAP_COUNT_UP( lfh_take_checked );
    if (block_get_type( block ) == BLOCK_TYPE_FREE &&
        (block_get_flags( block ) & (BLOCK_FLAG_FREE | BLOCK_FLAG_LFH)) == (BLOCK_FLAG_FREE | BLOCK_FLAG_LFH) &&
        block_get_size( block ) == block_size)
        return TRUE;
    if (!(count = heap_trap_said( HEAP_TRAP_LFH_NOT_FREE ))) return FALSE;
    heap_trap_callers( fp, &ret0, &ret1 );
    TRAP( "HEAPTRAP lfh-block-not-free #%u heap %p block %p type %#x flags %#x size %#x (bin %#x) "
          "index %u: kept back; data %s; for %s (ret0 %p)\n",
          count, heap, block, block_get_type( block ), block_get_flags( block ), block_get_size( block ),
          (unsigned int)block_size, block_get_group_index( block ),
          heap_trap_data( block + 1, data, sizeof(data) ), heap_trap_where( ret1, where, sizeof(where) ), ret0 );
    /* HEAPTRAP owners: whose it was last, and the blocks before it in use
     * that may have written over it (a trace: the array just before) */
    if (heap != heap_owner_heap) return FALSE;
    snprintf( context, sizeof(context), "of lfh-block-not-free #%u", count );
    heap_owner_say( block, context );
    heap_owner_before( block, "lfh-block-not-free", count );
    return FALSE;
}

/* HEAPTRAP lfh-foreign-group, lfh-bit-already-free: before a group block's
 * bit is set, its group is one of this heap's in use (a large one is only
 * looked at for its header) and the block lies in it, and its bit is not set
 * already. Wine looks only at the block's own type: a block of another heap
 * freed with this one, or one whose header points into another group (an
 * overflow of the block before it), would set a bit there and make a block
 * in use "free". A few reads; the block is refused and left as it is. */
static BOOL heap_trap_lfh_free( const struct heap *heap, const struct block *block, SIZE_T block_size,
                                struct group *group, UINT index, const void *fp )
{
    const struct block *group_block = (const struct block *)group - 1;
    const void *ret0, *ret1;
    const char *why = NULL;
    char where[32], data[48];
    unsigned int count;
    LONG bits = 0;

    HEAP_TRAP_COUNT_UP( lfh_free_checked );
    if (index >= GROUP_BLOCK_COUNT) why = "its index is past a group";
    else if (!(block_get_flags( group_block ) & BLOCK_FLAG_LFH)) why = "its group is no LFH group";
    else if (block_get_flags( group_block ) & BLOCK_FLAG_LARGE)
    {
        if (block_get_type( group_block ) != BLOCK_TYPE_LARGE) why = "its group's large block is none";
    }
    else if (block_get_type( group_block ) != BLOCK_TYPE_USED) why = "its group's block is not in use";
    else if ((const char *)block + block_size > (const char *)group_block + block_get_size( group_block ))
        why = "it lies past its group";
    else if (block_get_subheap( heap, group_block )->user_value != heap) why = "its group is another heap's";
    if (!why && !((bits = ReadNoFence( &group->free_bits )) & (1 << index))) return TRUE;

    if (!(count = heap_trap_said( why ? HEAP_TRAP_LFH_FOREIGN : HEAP_TRAP_LFH_BIT ))) return FALSE;
    heap_trap_callers( fp, &ret0, &ret1 );
    if (why)
        TRAP( "HEAPTRAP lfh-foreign-group #%u heap %p block %p size %#x group %p index %u: %s; refused; data %s; "
              "freed by %s (ret0 %p)\n", count, heap, block, (unsigned int)block_size, group, index, why,
              heap_trap_data( block + 1, data, sizeof(data) ), heap_trap_where( ret1, where, sizeof(where) ), ret0 );
    else
        TRAP( "HEAPTRAP lfh-bit-already-free #%u heap %p block %p size %#x group %p index %u bits %#x: refused; "
              "data %s; freed by %s (ret0 %p)\n", count, heap, block, (unsigned int)block_size, group, index,
              (unsigned int)bits, heap_trap_data( block + 1, data, sizeof(data) ),
              heap_trap_where( ret1, where, sizeof(where) ), ret0 );
    return FALSE;
}

/* fp: RtlAllocateHeap's frame, for HEAPTRAP's line */
static NTSTATUS heap_allocate_block_lfh( struct heap *heap, ULONG flags, SIZE_T block_size,
                                         SIZE_T size, void **ret, const void *fp )
{
    struct bin *bin, *last = heap->bins + BLOCK_SIZE_BIN_COUNT - 1;
    struct block *block;

    bin = heap->bins + BLOCK_SIZE_BIN( block_size );
    if (bin == last) return STATUS_UNSUCCESSFUL;

    /* paired with WriteRelease in bin_try_enable. */
    if (!ReadAcquire( &bin->enabled )) return STATUS_UNSUCCESSFUL;

    block_size = BLOCK_BIN_SIZE( BLOCK_SIZE_BIN( block_size ) );

    if ((block = find_free_bin_block( heap, flags, block_size, bin )))
    {
        if (!heap_trap_lfh_take( heap, block, block_size, fp )) return STATUS_UNSUCCESSFUL;
        block_set_type( block, BLOCK_TYPE_USED );
        block_set_flags( block, (BYTE)~BLOCK_FLAG_LFH, BLOCK_USER_FLAGS( flags ) );
        block->tail_size = block_size - sizeof(*block) - size;
        initialize_block( block, 0, size, flags );
        mark_block_tail( block, flags );
        *ret = block + 1;
    }

    return block ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

/* fp: RtlFreeHeap's frame, for HEAPTRAP's line; STATUS_INVALID_PARAMETER
 * when the block is refused (heap_trap_lfh_free) */
static NTSTATUS heap_free_block_lfh( struct heap *heap, ULONG flags, struct block *block, const void *fp )
{
    struct bin *bin, *last = heap->bins + BLOCK_SIZE_BIN_COUNT - 1;
    SIZE_T i, block_size = block_get_size( block );
    struct group *group = block_get_group( block );
    NTSTATUS status = STATUS_SUCCESS;
    LONG bits;

    if (!(block_get_flags( block ) & BLOCK_FLAG_LFH)) return STATUS_UNSUCCESSFUL;

    bin = heap->bins + BLOCK_SIZE_BIN( block_size );
    if (bin == last) return STATUS_UNSUCCESSFUL;

    i = block_get_group_index( block );
    if (!heap_trap_lfh_free( heap, block, block_size, group, i, fp )) return STATUS_INVALID_PARAMETER;
    valgrind_make_writable( block, sizeof(*block) );
    block_set_type( block, BLOCK_TYPE_FREE );
    block_set_flags( block, (BYTE)~BLOCK_FLAG_LFH, BLOCK_FLAG_FREE );
    mark_block_free( block + 1, (char *)block + block_size - (char *)(block + 1), flags );

    /* if this was the last used block in a group and GROUP_FLAG_FREE was set */
    if ((bits = InterlockedOr( &group->free_bits, 1 << i )) == ~(1 << i))
    {
        /* thread now owns the group, and can release it to its bin */
        group->free_bits = ~GROUP_FLAG_FREE;
        status = heap_release_bin_group( heap, flags, bin, group );
    }
    else if ((bits & (1 << i)) && heap_trap_said( HEAP_TRAP_LFH_BIT ))
    {
        /* HEAPTRAP: set between heap_trap_lfh_free and here, by a free of the
         * same block at the same time; too late to refuse */
        TRAP( "HEAPTRAP lfh-bit-already-free heap %p block %p group %p index %u bits %#x: "
              "freed twice at once\n", heap, block, group, (unsigned int)i, (unsigned int)bits );
    }

    return status;
}

static void bin_try_enable( struct heap *heap, struct bin *bin )
{
    ULONG alloc = ReadNoFence( &bin->count_alloc ), freed = ReadNoFence( &bin->count_freed );
    SIZE_T block_size = BLOCK_BIN_SIZE( bin - heap->bins );
    BOOL enable = FALSE;

    if (bin == heap->bins && alloc > 0x10) enable = TRUE;
    else if (bin - heap->bins < 0x30 && alloc > 0x800) enable = TRUE;
    else if (bin - heap->bins < 0x30 && alloc - freed > 0x10) enable = TRUE;
    else if (alloc - freed > 0x400000 / block_size) enable = TRUE;
    if (!enable) return;

    if (ReadNoFence( &heap->compat_info ) != HEAP_LFH)
    {
        ULONG info = HEAP_LFH;
        RtlSetHeapInformation( heap, HeapCompatibilityInformation, &info, sizeof(info) );
    }

    /* paired with ReadAcquire in heap_allocate_block_lfh.
     *
     * The acq/rel barrier on the enabled flag is protecting compat_info
     * (i.e. compat_info := LFH happens-before enabled := TRUE), so that
     * a caller that observes LFH block allocation (alloc request
     * succeeds without heap lock) will never observe HEAP_STD when it
     * queries the heap.
     */
    WriteRelease( &bin->enabled, TRUE );
}

static void heap_thread_detach_bin_groups( struct heap *heap )
{
    ULONG i, affinity = NtCurrentTeb()->HeapVirtualAffinity;

    if (!heap->bins) return;

    for (i = 0; i < BLOCK_SIZE_BIN_COUNT; ++i)
    {
        struct bin *bin = heap->bins + i;
        struct group *group;
        if (!(group = InterlockedExchangePointer( (void *)bin_get_affinity_group( bin, affinity ), NULL ))) continue;
        RtlInterlockedPushEntrySList( &bin->groups, &group->entry );
    }
}

void heap_thread_detach(void)
{
    struct heap *heap;

    RtlEnterCriticalSection( &process_heap->cs );

    LIST_FOR_EACH_ENTRY( heap, &process_heap->entry, struct heap, entry )
        heap_thread_detach_bin_groups( heap );

    heap_thread_detach_bin_groups( process_heap );

    RtlLeaveCriticalSection( &process_heap->cs );
}

/***********************************************************************
 *           RtlAllocateHeap   (NTDLL.@)
 */
void *WINAPI DECLSPEC_HOTPATCH RtlAllocateHeap( HANDLE handle, ULONG flags, SIZE_T size )
{
    /* HEAPTRAP: this frame's record leads to who allocates (heap_owner_stack) */
    const void *fp = __builtin_frame_address( 0 );
    struct heap *heap;
    SIZE_T block_size;
    void *ptr = NULL;
    ULONG heap_flags;
    NTSTATUS status;

    heap = unsafe_heap_from_handle( handle, flags, &heap_flags );
    if ((block_size = heap_get_block_size( heap, heap_flags, size )) == ~0U)
        status = STATUS_NO_MEMORY;
    else if (block_size >= HEAP_MIN_LARGE_BLOCK_SIZE)
        status = heap_allocate_large( heap, heap_flags, block_size, size, &ptr );
    else if (heap->bins && !heap_allocate_block_lfh( heap, heap_flags, block_size, size, &ptr, fp ))
        status = STATUS_SUCCESS;
    else
    {
        heap_lock( heap, heap_flags );
        status = heap_allocate_block( heap, heap_flags, block_size, size, &ptr );
        heap_unlock( heap, heap_flags );

        if (!status && heap->bins)
        {
            SIZE_T bin = BLOCK_SIZE_BIN( block_get_size( (struct block *)ptr - 1 ) );
            InterlockedIncrement( &heap->bins[bin].count_alloc );
            if (!ReadNoFence( &heap->bins[bin].enabled )) bin_try_enable( heap, &heap->bins[bin] );
        }
    }

    if (!status) valgrind_notify_alloc( ptr, size, flags & HEAP_ZERO_MEMORY );
    if (!status && heap == heap_owner_heap) heap_owner_alloc( ptr, size, fp );
#ifdef HEAP_TRAP_XMM6
    /* HEAPTRAP xmm6: the game's allocation past 256 MB, granted or not */
    if (size > HEAP_TRAP_XMM6_HUGE) heap_trap_xmm6( fp, NULL, 0, size );
    /* HEAPTRAP xmm6 cure: the fixed build's growth factor at its own calls */
    heap_trap_cure( fp, HEAP_TRAP_CURE_ALLOC, NULL, 0, size );
#endif

    TRACE( "handle %p, flags %#lx, size %#Ix, return %p, status %#lx.\n", handle, flags, size, ptr, status );
    heap_set_status( heap, flags, status );
    return ptr;
}


/***********************************************************************
 *           RtlFreeHeap   (NTDLL.@)
 */
BOOLEAN WINAPI DECLSPEC_HOTPATCH RtlFreeHeap( HANDLE handle, ULONG flags, void *ptr )
{
    /* HEAPTRAP: this frame's record leads to who frees (heap_trap_callers) */
    const void *fp = __builtin_frame_address( 0 );
    struct block *block, *freed = NULL;
    struct heap *heap;
    ULONG heap_flags;
    NTSTATUS status;
    unsigned int nth;

    if (!ptr) return TRUE;

    valgrind_notify_free( ptr );
#ifdef HEAP_TRAP_XMM6
    /* HEAPTRAP xmm6 cure: a reserve frees the array it is about to grow */
    heap_trap_cure( fp, HEAP_TRAP_CURE_FREE, ptr, 0, 0 );
#endif
    /* HEAPTRAP: counted, who frees looked at, the traps said to be in */
    nth = __atomic_load_n( &wine_nx_heap_traps.frees, __ATOMIC_RELAXED ) + 1;
    __atomic_store_n( &wine_nx_heap_traps.frees, nth, __ATOMIC_RELAXED );
    if (nth <= HEAP_TRAP_LOOK_ALL || !(nth % HEAP_TRAP_LOOK_EVERY)) heap_trap_origin( fp, nth );
    if (nth == HEAP_TRAP_ARMED_AT || nth == 1 << 20) heap_trap_armed( nth );

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        status = STATUS_INVALID_PARAMETER;
    else if (!(block = unsafe_block_from_ptr( heap, heap_flags, ptr, fp, __func__ )))
        status = STATUS_INVALID_PARAMETER;
    else if (block_get_flags( block ) & BLOCK_FLAG_LARGE)
    {
        HEAP_TRAP_COUNT_UP( large_frees );
        status = heap_free_large( heap, heap_flags, block );
    }
    else if (!(block = heap_delay_free( heap, heap_flags, freed = block, fp )))
        status = STATUS_SUCCESS;
    else if ((status = heap_free_block_lfh( heap, heap_flags, block, fp )) == STATUS_INVALID_PARAMETER)
    {
        /* refused (HEAPTRAP lfh-*); a block out of the ring is not this call's to answer for */
        if (block != freed) status = STATUS_SUCCESS;
    }
    else if (!status) HEAP_TRAP_COUNT_UP( lfh_frees );
    else
    {
        SIZE_T block_size = block_get_size( block ), bin = BLOCK_SIZE_BIN( block_size );

        HEAP_TRAP_COUNT_UP( list_frees );
        heap_lock( heap, heap_flags );
        status = heap_free_block( heap, heap_flags, block );
        heap_unlock( heap, heap_flags );

        if (!status && heap->bins) InterlockedIncrement( &heap->bins[bin].count_freed );
    }

    TRACE( "handle %p, flags %#lx, ptr %p, return %u, status %#lx.\n", handle, flags, ptr, !status, status );
    heap_set_status( heap, flags, status );
    return !status;
}

static NTSTATUS heap_resize_large( struct heap *heap, ULONG flags, struct block *block, SIZE_T block_size,
                                   SIZE_T size, SIZE_T *old_size, void **ret )
{
    ARENA_LARGE *large = CONTAINING_RECORD( block, ARENA_LARGE, block );
    SIZE_T old_block_size = large->block_size;
    *old_size = large->data_size;

    if (old_block_size < block_size) return STATUS_NO_MEMORY;

    /* FIXME: we could remap zero-pages instead */
    valgrind_notify_resize( block + 1, *old_size, size );
    initialize_block( block, *old_size, size, flags );

    large->data_size = size;
    valgrind_make_noaccess( (char *)block + sizeof(*block) + large->data_size,
                            old_block_size - sizeof(*block) - large->data_size );

    *ret = block + 1;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_resize_block( struct heap *heap, ULONG flags, struct block *block, SIZE_T block_size,
                                   SIZE_T size, SIZE_T old_block_size, SIZE_T *old_size, void **ret )
{
    SUBHEAP *subheap = block_get_subheap( heap, block );
    struct block *next;

    if (block_size > old_block_size)
    {
        /* need to grow block, make sure it's followed by large enough free block */
        if (!(next = next_block( subheap, block ))) return STATUS_NO_MEMORY;
        if (!(block_get_flags( next ) & BLOCK_FLAG_FREE)) return STATUS_NO_MEMORY;
        if (block_size > old_block_size + block_get_size( next )) return STATUS_NO_MEMORY;
        if (!subheap_commit( heap, subheap, block, block_size )) return STATUS_NO_MEMORY;
    }

    if ((next = next_block( subheap, block )) && (block_get_flags( next ) & BLOCK_FLAG_FREE))
    {
        /* merge with next block if it is free */
        struct entry *entry = (struct entry *)next;
        /* HEAPTRAP: bad links: the block is moved instead, and its free leaves it be */
        if (!heap_trap_unlink( heap, entry, NULL, __func__ )) return STATUS_NO_MEMORY;
        list_remove( &entry->entry );
        old_block_size += block_get_size( next );
    }

    if ((next = split_block( heap, flags, block, old_block_size, block_size )))
    {
        block_init_free( next, flags, subheap, old_block_size - block_size );
        insert_free_block( heap, flags, subheap, next );
    }

    valgrind_notify_resize( block + 1, *old_size, size );
    block_set_flags( block, BLOCK_FLAG_USER_MASK & ~BLOCK_FLAG_USER_INFO, BLOCK_USER_FLAGS( flags ) );
    block->tail_size = block_get_size( block ) - sizeof(*block) - size;
    initialize_block( block, *old_size, size, flags );
    mark_block_tail( block, flags );

    if ((next = next_block( subheap, block ))) block_set_flags( next, BLOCK_FLAG_PREV_FREE, 0 );

    *ret = block + 1;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_resize_block_lfh( struct block *block, ULONG flags, SIZE_T block_size, SIZE_T size, SIZE_T *old_size, void **ret )
{
    /* as native LFH does it with different block size: refuse to resize even though we could */
    if (ROUND_SIZE( *old_size, BLOCK_ALIGN - 1) != ROUND_SIZE( size, BLOCK_ALIGN - 1)) return STATUS_NO_MEMORY;
    if (size >= *old_size) return STATUS_NO_MEMORY;

    block_size = BLOCK_BIN_SIZE( BLOCK_SIZE_BIN( block_size ) );
    block_set_flags( block, BLOCK_FLAG_USER_MASK & ~BLOCK_FLAG_USER_INFO, BLOCK_USER_FLAGS( flags ) );
    block->tail_size = block_size - sizeof(*block) - size;
    initialize_block( block, *old_size, size, flags );
    mark_block_tail( block, flags );

    *ret = block + 1;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_resize_in_place( struct heap *heap, ULONG flags, struct block *block, SIZE_T block_size,
                                      SIZE_T size, SIZE_T *old_size, void **ret )
{
    SIZE_T old_bin, old_block_size;
    NTSTATUS status;

    if (block_get_flags( block ) & BLOCK_FLAG_LARGE)
        return heap_resize_large( heap, flags, block, block_size, size, old_size, ret );

    old_block_size = block_get_size( block );
    *old_size = old_block_size - block_get_overhead( block );
    old_bin = BLOCK_SIZE_BIN( old_block_size );

    if (block_size >= HEAP_MIN_LARGE_BLOCK_SIZE) return STATUS_NO_MEMORY;  /* growing small block to large block */

    if (block_get_flags( block ) & BLOCK_FLAG_LFH)
        return heap_resize_block_lfh( block, flags, block_size, size, old_size, ret );

    heap_lock( heap, flags );
    status = heap_resize_block( heap, flags, block, block_size, size, old_block_size, old_size, ret );
    heap_unlock( heap, flags );

    if (!status && heap->bins)
    {
        SIZE_T new_bin = BLOCK_SIZE_BIN( block_size );
        InterlockedIncrement( &heap->bins[old_bin].count_freed );
        InterlockedIncrement( &heap->bins[new_bin].count_alloc );
        if (!ReadNoFence( &heap->bins[new_bin].enabled )) bin_try_enable( heap, &heap->bins[new_bin] );
    }

    return status;
}

/***********************************************************************
 *           RtlReAllocateHeap   (NTDLL.@)
 */
void *WINAPI RtlReAllocateHeap( HANDLE handle, ULONG flags, void *ptr, SIZE_T size )
{
    /* HEAPTRAP: this frame's record leads to who reallocates */
    const void *fp = __builtin_frame_address( 0 );
    SIZE_T block_size, old_size = 0;
    struct block *block;
    struct heap *heap;
    ULONG heap_flags;
    void *ret = NULL;
    NTSTATUS status;

    if (!ptr) return NULL;

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        status = STATUS_INVALID_HANDLE;
    else if ((block_size = heap_get_block_size( heap, heap_flags, size )) == ~0U)
        status = STATUS_NO_MEMORY;
    else if (!(block = unsafe_block_from_ptr( heap, heap_flags, ptr, fp, __func__ )))
        status = STATUS_INVALID_PARAMETER;
    else if ((status = heap_resize_in_place( heap, heap_flags, block, block_size, size,
                                        &old_size, &ret )))
    {
        if (flags & HEAP_REALLOC_IN_PLACE_ONLY)
            status = STATUS_NO_MEMORY;
        else if (!(ret = RtlAllocateHeap( heap, flags, size )))
            status = STATUS_NO_MEMORY;
        else
        {
            memcpy( ret, ptr, min( size, old_size ) );
            /* HEAPTRAP owners: the array's record goes with it, before the free marks the old one's */
            if (heap == heap_owner_heap) heap_owner_realloc( block, (struct block *)ret - 1, size, fp );
            RtlFreeHeap( heap, flags, ptr );
            status = STATUS_SUCCESS;
        }
    }
    else if (heap == heap_owner_heap) heap_owner_realloc( block, block, size, fp );
#ifdef HEAP_TRAP_XMM6
    /* HEAPTRAP xmm6: the game's array grown to no more than it holds, or to past 256 MB */
    if (size <= old_size || size > HEAP_TRAP_XMM6_HUGE) heap_trap_xmm6( fp, ptr, old_size, size );
    heap_trap_cure( fp, HEAP_TRAP_CURE_REALLOC, ptr, old_size, size );
#endif

    TRACE( "handle %p, flags %#lx, ptr %p, size %#Ix, return %p, status %#lx.\n", handle, flags, ptr, size, ret, status );
    heap_set_status( heap, flags, status );
    return ret;
}


/***********************************************************************
 *           RtlCompactHeap   (NTDLL.@)
 *
 * Compact the free space in a Heap.
 *
 * PARAMS
 *  heap  [I] Heap that block was allocated from
 *  flags [I] HEAP_ flags from "winnt.h"
 *
 * RETURNS
 *  The number of bytes compacted.
 *
 * NOTES
 *  This function is a harmless stub.
 */
ULONG WINAPI RtlCompactHeap( HANDLE handle, ULONG flags )
{
    static BOOL reported;
    if (!reported++) FIXME( "handle %p, flags %#lx stub!\n", handle, flags );
    return 0;
}


/***********************************************************************
 *           RtlLockHeap   (NTDLL.@)
 *
 * Lock a Heap.
 *
 * PARAMS
 *  heap  [I] Heap to lock
 *
 * RETURNS
 *  Success: TRUE. The Heap is locked.
 *  Failure: FALSE, if heap is invalid.
 */
BOOLEAN WINAPI RtlLockHeap( HANDLE handle )
{
    struct heap *heap;
    ULONG heap_flags;
    if (!(heap = unsafe_heap_from_handle( handle, 0, &heap_flags ))) return FALSE;
    heap_lock( heap, heap_flags );
    return TRUE;
}


/***********************************************************************
 *           RtlUnlockHeap   (NTDLL.@)
 *
 * Unlock a Heap.
 *
 * PARAMS
 *  heap  [I] Heap to unlock
 *
 * RETURNS
 *  Success: TRUE. The Heap is unlocked.
 *  Failure: FALSE, if heap is invalid.
 */
BOOLEAN WINAPI RtlUnlockHeap( HANDLE handle )
{
    struct heap *heap;
    ULONG heap_flags;
    if (!(heap = unsafe_heap_from_handle( handle, 0, &heap_flags ))) return FALSE;
    heap_unlock( heap, heap_flags );
    return TRUE;
}


static NTSTATUS heap_size( const struct heap *heap, struct block *block, SIZE_T *size )
{
    if (block_get_flags( block ) & BLOCK_FLAG_LARGE)
    {
        const ARENA_LARGE *large_arena = CONTAINING_RECORD( block, ARENA_LARGE, block );
        *size = large_arena->data_size;
    }
    else *size = block_get_size( block ) - block_get_overhead( block );

    return STATUS_SUCCESS;
}

/***********************************************************************
 *           RtlSizeHeap   (NTDLL.@)
 */
SIZE_T WINAPI RtlSizeHeap( HANDLE handle, ULONG flags, const void *ptr )
{
    SIZE_T size = ~(SIZE_T)0;
    struct block *block;
    struct heap *heap;
    ULONG heap_flags;
    NTSTATUS status;

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        status = STATUS_INVALID_PARAMETER;
    else if (!(block = unsafe_block_from_ptr( heap, heap_flags, ptr, NULL, NULL )))
        status = STATUS_INVALID_PARAMETER;
    else
    {
        heap_lock( heap, heap_flags );
        status = heap_size( heap, block, &size );
        heap_unlock( heap, heap_flags );
    }

    TRACE( "handle %p, flags %#lx, ptr %p, return %#Ix, status %#lx.\n", handle, flags, ptr, size, status );
    heap_set_status( heap, flags, status );
    return size;
}


/***********************************************************************
 *           RtlValidateHeap   (NTDLL.@)
 */
BOOLEAN WINAPI RtlValidateHeap( HANDLE handle, ULONG flags, const void *ptr )
{
    struct heap *heap;
    ULONG heap_flags;
    BOOLEAN ret;

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        ret = FALSE;
    else
    {
        heap_lock( heap, heap_flags );
        if (ptr) ret = heap_validate_ptr( heap, ptr );
        else ret = heap_validate( heap );
        heap_unlock( heap, heap_flags );
    }

    TRACE( "handle %p, flags %#lx, ptr %p, return %u.\n", handle, flags, ptr, !!ret );
    return ret;
}

static NTSTATUS heap_walk_blocks( const struct heap *heap, const SUBHEAP *subheap,
                                  const struct block *block, struct rtl_heap_entry *entry )
{
    const char *base = subheap_base( subheap ), *commit_end = subheap_commit_end( subheap ), *end = base + subheap_size( subheap );
    const struct block *blocks = first_block( subheap );

    if (entry->lpData == commit_end) return STATUS_NO_MORE_ENTRIES;
    if (entry->lpData == base) block = blocks;
    else if (!(block = next_block( subheap, block )))
    {
        entry->lpData = (void *)commit_end;
        entry->cbData = end - commit_end;
        entry->cbOverhead = 0;
        entry->iRegionIndex = 0;
        entry->wFlags = RTL_HEAP_ENTRY_UNCOMMITTED;
        return STATUS_SUCCESS;
    }

    if (block_get_flags( block ) & BLOCK_FLAG_FREE)
    {
        entry->lpData = (char *)block + block_get_overhead( block );
        entry->cbData = block_get_size( block ) - block_get_overhead( block );
        /* FIXME: last free block should not include uncommitted range, which also has its own overhead */
        if (!contains( blocks, commit_end - 4 * BLOCK_ALIGN - (char *)blocks, block, block_get_size( block ) ))
            entry->cbData = commit_end - 4 * BLOCK_ALIGN - (char *)entry->lpData;
        entry->cbOverhead = 2 * BLOCK_ALIGN;
        entry->iRegionIndex = 0;
        entry->wFlags = 0;
    }
    else
    {
        entry->lpData = (void *)(block + 1);
        entry->cbData = block_get_size( block ) - block_get_overhead( block );
        entry->cbOverhead = block_get_overhead( block );
        entry->iRegionIndex = 0;
        entry->wFlags = RTL_HEAP_ENTRY_COMMITTED|RTL_HEAP_ENTRY_BLOCK|RTL_HEAP_ENTRY_BUSY;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS heap_walk( const struct heap *heap, struct rtl_heap_entry *entry )
{
    const char *data = entry->lpData;
    const ARENA_LARGE *large;
    const struct block *block;
    const struct list *next;
    const SUBHEAP *subheap;
    NTSTATUS status;
    char *base;

    if (!data || entry->wFlags & RTL_HEAP_ENTRY_REGION) block = (struct block *)data;
    else if (entry->wFlags & RTL_HEAP_ENTRY_BUSY) block = (struct block *)data - 1;
    else block = (struct block *)(data - sizeof(struct list)) - 1;

    if ((large = find_arena_large( heap, block, TRUE )))
    {
        next = &large->entry;
    }
    else if ((subheap = find_subheap( heap, block, TRUE )))
    {
        if (!(status = heap_walk_blocks( heap, subheap, block, entry ))) return STATUS_SUCCESS;
        else if (status != STATUS_NO_MORE_ENTRIES) return status;
        next = &subheap->entry;
    }
    else
    {
        if (entry->lpData) return STATUS_INVALID_PARAMETER;
        next = &heap->subheap_list;
    }

    if (!large && (next = list_next( &heap->subheap_list, next )))
    {
        subheap = LIST_ENTRY( next, SUBHEAP, entry );
        base = subheap_base( subheap );
        entry->lpData = base;
        entry->cbData = subheap_overhead( subheap );
        entry->cbOverhead = 0;
        entry->iRegionIndex = 0;
        entry->wFlags = RTL_HEAP_ENTRY_REGION;
        entry->Region.dwCommittedSize = (char *)subheap_commit_end( subheap ) - base;
        entry->Region.dwUnCommittedSize = subheap_size( subheap ) - entry->Region.dwCommittedSize;
        entry->Region.lpFirstBlock = base + entry->cbData;
        entry->Region.lpLastBlock = base + subheap_size( subheap );
        return STATUS_SUCCESS;
    }

    if (!next) next = &heap->large_list;
    if ((next = list_next( &heap->large_list, next )))
    {
        large = LIST_ENTRY( next, ARENA_LARGE, entry );
        entry->lpData = (void *)(large + 1);
        entry->cbData = large->data_size;
        entry->cbOverhead = 0;
        entry->iRegionIndex = 64;
        entry->wFlags = RTL_HEAP_ENTRY_COMMITTED|RTL_HEAP_ENTRY_BLOCK|RTL_HEAP_ENTRY_BUSY;
        return STATUS_SUCCESS;
    }

    return STATUS_NO_MORE_ENTRIES;
}

/***********************************************************************
 *           RtlWalkHeap    (NTDLL.@)
 */
NTSTATUS WINAPI RtlWalkHeap( HANDLE handle, void *entry_ptr )
{
    struct rtl_heap_entry *entry = entry_ptr;
    struct heap *heap;
    ULONG heap_flags;
    NTSTATUS status;

    if (!entry) return STATUS_INVALID_PARAMETER;

    if (!(heap = unsafe_heap_from_handle( handle, 0, &heap_flags )))
        status = STATUS_INVALID_HANDLE;
    else
    {
        heap_lock( heap, heap_flags );
        status = heap_walk( heap, entry );
        heap_unlock( heap, heap_flags );
    }

    TRACE( "handle %p, entry %p %s, return %#lx\n", handle, entry,
           status ? "<empty>" : debugstr_heap_entry(entry), status );
    return status;
}


/***********************************************************************
 *           RtlGetProcessHeaps    (NTDLL.@)
 *
 * Get the Heaps belonging to the current process.
 *
 * PARAMS
 *  count [I] size of heaps
 *  heaps [O] Destination array for heap HANDLE's
 *
 * RETURNS
 *  Success: The number of Heaps allocated by the process.
 *  Failure: 0.
 */
ULONG WINAPI RtlGetProcessHeaps( ULONG count, HANDLE *heaps )
{
    ULONG total = 1;  /* main heap */
    struct list *ptr;

    RtlEnterCriticalSection( &process_heap->cs );
    LIST_FOR_EACH( ptr, &process_heap->entry ) total++;
    if (total <= count)
    {
        *heaps++ = process_heap;
        LIST_FOR_EACH( ptr, &process_heap->entry )
            *heaps++ = LIST_ENTRY( ptr, struct heap, entry );
    }
    RtlLeaveCriticalSection( &process_heap->cs );
    return total;
}

/***********************************************************************
 *           RtlQueryHeapInformation    (NTDLL.@)
 */
NTSTATUS WINAPI RtlQueryHeapInformation( HANDLE handle, HEAP_INFORMATION_CLASS info_class,
                                         void *info, SIZE_T size_in, SIZE_T *size_out )
{
    struct heap *heap;
    ULONG flags;

    TRACE( "handle %p, info_class %u, info %p, size_in %Iu, size_out %p.\n", handle, info_class, info, size_in, size_out );

    switch (info_class)
    {
    case HeapCompatibilityInformation:
        if (!(heap = unsafe_heap_from_handle( handle, 0, &flags ))) return STATUS_ACCESS_VIOLATION;
        if (size_out) *size_out = sizeof(ULONG);
        if (size_in < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        *(ULONG *)info = ReadNoFence( &heap->compat_info );
        return STATUS_SUCCESS;

    default:
        FIXME( "HEAP_INFORMATION_CLASS %u not implemented!\n", info_class );
        return STATUS_INVALID_INFO_CLASS;
    }
}

/***********************************************************************
 *           RtlQueryProcessHeapInformation    (NTDLL.@)
 */
NTSTATUS WINAPI RtlQueryProcessHeapInformation( PDEBUG_BUFFER debug_buffer )
{
    FIXME("(%p): stub\n", debug_buffer);
    return STATUS_NOT_IMPLEMENTED;
}

/***********************************************************************
 *           RtlSetHeapInformation    (NTDLL.@)
 */
NTSTATUS WINAPI RtlSetHeapInformation( HANDLE handle, HEAP_INFORMATION_CLASS info_class, void *info, SIZE_T size )
{
    struct heap *heap;
    ULONG flags;

    TRACE( "handle %p, info_class %u, info %p, size %Iu.\n", handle, info_class, info, size );

    switch (info_class)
    {
    case HeapCompatibilityInformation:
    {
        ULONG compat_info;

        if (size < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        if (!(heap = unsafe_heap_from_handle( handle, 0, &flags ))) return STATUS_INVALID_HANDLE;
        if (heap->flags & HEAP_NO_SERIALIZE) return STATUS_INVALID_PARAMETER;

        compat_info = *(ULONG *)info;
        if (compat_info != HEAP_STD && compat_info != HEAP_LFH)
        {
            FIXME( "HeapCompatibilityInformation %lu not implemented!\n", compat_info );
            return STATUS_UNSUCCESSFUL;
        }
        if (InterlockedCompareExchange( &heap->compat_info, compat_info, HEAP_STD ) != HEAP_STD)
            return STATUS_UNSUCCESSFUL;
        return STATUS_SUCCESS;
    }

    default:
        FIXME( "HEAP_INFORMATION_CLASS %u not implemented!\n", info_class );
        return STATUS_SUCCESS;
    }
}

/***********************************************************************
 *           RtlGetUserInfoHeap    (NTDLL.@)
 */
BOOLEAN WINAPI RtlGetUserInfoHeap( HANDLE handle, ULONG flags, void *ptr, void **user_value, ULONG *user_flags )
{
    NTSTATUS status = STATUS_SUCCESS;
    struct block *block;
    struct heap *heap;
    ULONG heap_flags;
    char *tmp;

    TRACE( "handle %p, flags %#lx, ptr %p, user_value %p, user_flags %p semi-stub!\n",
           handle, flags, ptr, user_value, user_flags );

    *user_flags = 0;

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        status = STATUS_SUCCESS;
    else if (!(block = unsafe_block_from_ptr( heap, heap_flags, ptr, NULL, NULL )))
    {
        status = STATUS_INVALID_PARAMETER;
        *user_value = 0;
    }
    else if (!(*user_flags = HEAP_USER_FLAGS(block_get_flags( block ))))
        WARN( "Block %p wasn't allocated with user info\n", ptr );
    else if (block_get_flags( block ) & BLOCK_FLAG_LARGE)
    {
        const ARENA_LARGE *large = CONTAINING_RECORD( block, ARENA_LARGE, block );
        *user_flags = *user_flags & ~HEAP_ADD_USER_INFO;
        *user_value = large->user_value;
    }
    else
    {
        heap_lock( heap, heap_flags );

        tmp = (char *)block + block_get_size( block ) - block->tail_size + sizeof(void *);
        if ((heap_flags & HEAP_TAIL_CHECKING_ENABLED) || RUNNING_ON_VALGRIND) tmp += BLOCK_ALIGN;
        *user_flags = *user_flags & ~HEAP_ADD_USER_INFO;
        *user_value = *(void **)tmp;

        heap_unlock( heap, heap_flags );
    }

    heap_set_status( heap, flags, status );
    return !status;
}

/***********************************************************************
 *           RtlSetUserValueHeap    (NTDLL.@)
 */
BOOLEAN WINAPI RtlSetUserValueHeap( HANDLE handle, ULONG flags, void *ptr, void *user_value )
{
    struct block *block;
    struct heap *heap;
    ULONG heap_flags;
    BOOLEAN ret;
    char *tmp;

    TRACE( "handle %p, flags %#lx, ptr %p, user_value %p.\n", handle, flags, ptr, user_value );

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        ret = TRUE;
    else if (!(block = unsafe_block_from_ptr( heap, heap_flags, ptr, NULL, NULL )))
        ret = FALSE;
    else if (!(block_get_flags( block ) & BLOCK_FLAG_USER_INFO))
        ret = FALSE;
    else if (block_get_flags( block ) & BLOCK_FLAG_LARGE)
    {
        ARENA_LARGE *large = CONTAINING_RECORD( block, ARENA_LARGE, block );
        large->user_value = user_value;
        ret = TRUE;
    }
    else
    {
        heap_lock( heap, heap_flags );

        tmp = (char *)block + block_get_size( block ) - block->tail_size + sizeof(void *);
        if ((heap_flags & HEAP_TAIL_CHECKING_ENABLED) || RUNNING_ON_VALGRIND) tmp += BLOCK_ALIGN;
        *(void **)tmp = user_value;
        ret = TRUE;

        heap_unlock( heap, heap_flags );
    }

    return ret;
}

/***********************************************************************
 *           RtlSetUserFlagsHeap    (NTDLL.@)
 */
BOOLEAN WINAPI RtlSetUserFlagsHeap( HANDLE handle, ULONG flags, void *ptr, ULONG clear, ULONG set )
{
    struct block *block;
    struct heap *heap;
    ULONG heap_flags;
    BOOLEAN ret;

    TRACE( "handle %p, flags %#lx, ptr %p, clear %#lx, set %#lx.\n", handle, flags, ptr, clear, set );

    if ((clear | set) & ~(0xe00))
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }

    if (!(heap = unsafe_heap_from_handle( handle, flags, &heap_flags )))
        ret = TRUE;
    else if (!(block = unsafe_block_from_ptr( heap, heap_flags, ptr, NULL, NULL )))
        ret = FALSE;
    else if (!(block_get_flags( block ) & BLOCK_FLAG_USER_INFO))
        ret = FALSE;
    else
    {
        block_set_flags( block, BLOCK_USER_FLAGS( clear ), BLOCK_USER_FLAGS( set ) );
        ret = TRUE;
    }

    return ret;
}
