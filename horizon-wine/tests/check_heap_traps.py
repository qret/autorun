#!/usr/bin/env python3
"""Run Wine's heap with the heap traps (dlls/ntdll/heap.c, HEAPTRAP
on the host: the heap code as it is in
the file, from its first definition to RtlReAllocateHeap, over Wine's headers,
with the system calls it makes (virtual memory, locks, SLists) stood in for.

Each trap is made to fire on the fault it is for and must say so with its
reason, the block, its data and who freed it (exe+offset of the caller of the
caller of RtlFreeHeap, read through the frame records): a second free of a
free block, of a block waiting in the ring (with who freed it first), a bad
pointer, a block written to in the ring, one whose header changed there (left
unfreed), an overwritten tail, a group block handed out that is not free (kept
back), a free of another heap's group block and of one whose bit is free
already (refused, FALSE), and a free block's broken links before it leaves its
list. A heap used at random, with and without the heap flags, stays whole and
says nothing; a line is said 16 times, then at 32, 64...

Each line goes to the log by __wine_dbg_write, not as an ERR: the heap
channel is off here (flags 0), as an earlier build's logs say it may be on the console
and an ERR says nothing. The traps' counts
(wine_nx_heap_traps) say what they looked at, and the runtime's [HEAPTRAP]
line made of them (dlls/ntdll/unix/horizon_heap_traps.h) says them right.

A free block with bad links -- a header of two
floats, NULL links, a back pointer out of its subheap, a link of
two floats 1.0 -- is left where it is: the block freed beside it
stays unfreed, a search goes on in new memory, nothing is written through
them. And HEAPTRAP owners: for the process heap with the flags (here a heap
of the test's), each block the game allocates has a record -- thread, the
game's return addresses (the game's code is a section of its own here, as on
the console the heap is no part of the game's image), size, when; the
array's reallocations, moving with it; who freed it -- said after the trap
lines (tail, double free, a group block not free and the overflowed array
before it), when another thread grows an array (cross), and when a block in
use is handed out again; the [HEAPTRAP] line counts them, with the site that
most threads reallocated at.

HEAPTRAP xmm6. The game's realloc to no more than the
block holds, or to past 256 MB, says the x64 caller's xmm6-xmm15 as the
ARM64EC entry thunk saved them below its frame record, and FEX's State.xmm[6]
from the thread's CPU area -- only when the area holds FEX's thread, the frame in
EmulatorData[0] inside and pointing back to the InternalThreadState in [1]
(Box64 leaves [1] empty: "-"). Here a thunk's frame is laid out by hand on the
stack, with the thunk's code as clang emits it (heap.o's entry thunks); the
lines come by the game's site (four, then 8, 16...), a frame that is no thunk
is said once, and the [HEAPTRAP] line counts them; the frame's back pointer
is taken where FEX-2611.1 (our builds) and FEX-2609 (the DLL repository's)
keep it. With FEX's sources (WINE_NX_FEX_DIR or the toolchains' fex-2611-fork
for FEX-2611.1, WINE_NX_FEX_2609_DIR or fex-2609 for FEX-2609), State.xmm[6]'s
offset and the back pointer's are checked against their CoreState.h.

Then each of a few mutants of that code must fail the same test."""
from pathlib import Path
import os
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
heap = (root / 'dlls/ntdll/heap.c').read_text()
header = (root / 'dlls/ntdll/unix/horizon_heap_traps.h').read_text()

# Where the code sits: the traps on the paths they guard.
start = heap.index('/* HeapCompatibilityInformation values */')
end = heap.index('/***********************************************************************\n *           RtlCompactHeap')
region = heap[start:end]


def function(source, name):
    begin = source.index(name)
    brace = source.index('{', begin)
    depth = 1
    stop = brace + 1
    while depth:
        depth += (source[stop] == '{') - (source[stop] == '}')
        stop += 1
    return source[begin:stop]


free = function(region, 'BOOLEAN WINAPI DECLSPEC_HOTPATCH RtlFreeHeap')
assert free.index('const void *fp = __builtin_frame_address( 0 );') < free.index('heap_trap_origin( fp, nth );') < \
    free.index('unsafe_block_from_ptr( heap, heap_flags, ptr, fp, __func__ )') < \
    free.index('heap_delay_free( heap, heap_flags, freed = block, fp )') < \
    free.index('heap_free_block_lfh( heap, heap_flags, block, fp )) == STATUS_INVALID_PARAMETER') < \
    free.index('status = heap_free_block( heap, heap_flags, block );')
delay = function(region, 'static struct block *heap_delay_free')
assert delay.index('heap_trap_tail( heap, flags, block, fp );') < delay.index('if (!heap->pending_free) return block;') < \
    delay.index('memcpy( info.head, block + 1, sizeof(info.head) );') < delay.index('mark_block_free(') < \
    delay.index('heap_lock( heap, flags );') < delay.index('heap_trap_ring( heap )[heap->pending_pos] = info;') < \
    delay.index('heap_unlock( heap, flags );') < delay.index('heap_trap_ring_exit( heap, flags, tmp, &old )')
lfh_free = function(region, 'static NTSTATUS heap_free_block_lfh( struct heap *heap, ULONG flags, struct block *block, const void *fp )\n{')
assert lfh_free.index('heap_trap_lfh_free( heap, block, block_size, group, i, fp )') < \
    lfh_free.index('block_set_type( block, BLOCK_TYPE_FREE );') < lfh_free.index('InterlockedOr( &group->free_bits')
lfh_alloc = function(region, 'static NTSTATUS heap_allocate_block_lfh')
assert lfh_alloc.index('find_free_bin_block(') < lfh_alloc.index('heap_trap_lfh_take( heap, block, block_size, fp )') < \
    lfh_alloc.index('block_set_type( block, BLOCK_TYPE_USED );')
# Every list_remove of a free list's entry comes after heap_trap_unlink said
# its links are good (a bad one is left where it is, not written through).
body = function(region, 'static struct block *find_free_block')
assert body.count('list_remove( &entry->entry );') == 1
assert body.index('if (!heap_trap_entry_ok( entry ))') < body.index('if (!heap_trap_unlink( heap, entry, NULL, __func__ ))\n' \
    '            {\n                ptr = heap_trap_cut( heap, head, last );') < body.index('list_remove( &entry->entry );')
body = function(region, 'static NTSTATUS heap_free_block(')
assert body.count('list_remove( &entry->entry );') == 2
assert body.index('(after && !heap_trap_unlink( heap, after, NULL, __func__ ))') < \
    body.index('(before && !heap_trap_unlink( heap, before, block, __func__ ))') < \
    body.index('return STATUS_SUCCESS;') < body.index('list_remove( &entry->entry );')
body = function(region, 'static NTSTATUS heap_resize_block(')
assert body.count('list_remove( &entry->entry );') == 1
assert 'if (!heap_trap_unlink( heap, entry, NULL, __func__ )) return STATUS_NO_MEMORY;\n        list_remove( &entry->entry );' in body
assert region.count('list_remove( &entry->entry );') == 4
assert region.count('unsafe_block_from_ptr( heap, heap_flags, ptr, fp, __func__ )') == 2
# HEAPTRAP owners: the process heap's table, the hooks on its paths
assert 'heap_owner_start( heap );' in function(region, 'HANDLE WINAPI RtlCreateHeap')
realloc = function(region, 'void *WINAPI RtlReAllocateHeap')
assert realloc.index('memcpy( ret, ptr, min( size, old_size ) );') < \
    realloc.index('heap_owner_realloc( block, (struct block *)ret - 1, size, fp );') < \
    realloc.index('RtlFreeHeap( heap, flags, ptr );') < realloc.index('heap_owner_realloc( block, block, size, fp );')
# A size or user value asked of a pointer that is none stays a WARN (kernelbase asks so of its HGLOBALs).
assert heap.count('unsafe_block_from_ptr( heap, heap_flags, ptr, NULL, NULL )') == 4
assert 'if (err && api) heap_trap_bad_block( heap, flags, block, err, fp, api );' in region
assert 'MAX_FREE_PENDING * (sizeof(*heap->pending_free) +\n' in region
destroy = function(region, 'HANDLE WINAPI RtlDestroyHeap')
assert 'if (!status || status == STATUS_INVALID_PARAMETER) continue;' in destroy

fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define RUNNING_ON_VALGRIND 0
#include "ntstatus.h"
#include "windef.h"
#include "winnt.h"
#include "winternl.h"
#include "wine/list.h"

#undef DECLSPEC_HOTPATCH
#define DECLSPEC_HOTPATCH
static TEB test_teb;
static PEB test_peb;
#define NtCurrentTeb() (&test_teb)
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

TRAPS_COUNTS_H

static char logged[1 << 20];
static void test_log( const char *function, const char *format, ... )
{
    va_list args;
    size_t used = strlen( logged );

    used += snprintf( logged + used, sizeof(logged) - used, "0038:err:heap:%s ", function );
    va_start( args, format );
    vsnprintf( logged + used, sizeof(logged) - used, format, args );
    va_end( args );
}
/* The heap channel as an earlier build may have had it on the console: off. An ERR says
 * nothing; the traps' lines go by __wine_dbg_write. */
struct __wine_debug_channel { unsigned char flags; char name[15]; };
static struct __wine_debug_channel __wine_dbch_heap = { 0, "heap" };
#define ERR(...) do { if (__wine_dbch_heap.flags & 2) test_log( __func__, __VA_ARGS__ ); } while (0)
static unsigned int dbg_writes;
static int __wine_dbg_write( const char *str, unsigned int len )
{
    size_t used = strlen( logged );

    assert( len && str[len - 1] == '\n' && used + len < sizeof(logged) );
    memcpy( logged + used, str, len );
    logged[used + len] = 0;
    dbg_writes++;
    return len;
}
#define WARN(...) do { } while (0)
#define TRACE(...) do { } while (0)
#define TRACE_ON(channel) 0
#define WARN_ON(channel) 0
static const char *wine_dbg_sprintf( const char *format, ... )
{
    static char buffer[512];
    va_list args;

    va_start( args, format );
    vsnprintf( buffer, sizeof(buffer), format, args );
    va_end( args );
    return buffer;
}

/* The system calls the heap makes. */
static ULONG test_global_flags;
static NTSTATUS last_status;
static int lock_depth;
struct region { char *raw; size_t raw_size; char *base; };
static struct region regions[8192];
static unsigned int region_count;

/* The heap's memory lies low, from TEST_SPACE up, and the highest user
 * address said is TEST_TOP, as on the console every address is below 2^39:
 * two u32 indices read as a link lie above it. Above the
 * sanitizer's shadow, which ends at 0x10007fff7fff. */
#define TEST_SPACE ((uintptr_t)0x110000000000)
#define TEST_TOP   ((uintptr_t)0x11ffffffffff)
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
static uintptr_t next_space = TEST_SPACE;
static unsigned int top_asked;

NTSTATUS WINAPI NtQuerySystemInformation( SYSTEM_INFORMATION_CLASS class, void *info, ULONG size, ULONG *ret_size )
{
    SYSTEM_BASIC_INFORMATION *basic = info;

    assert( class == SystemBasicInformation && size == sizeof(*basic) );
    memset( basic, 0, sizeof(*basic) );
    basic->HighestUserAddress = (void *)TEST_TOP;
    top_asked++;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtAllocateVirtualMemory( HANDLE process, PVOID *ret, ULONG_PTR zero_bits, SIZE_T *size_ptr,
                                         ULONG type, ULONG protect )
{
    size_t size;
    char *raw;

    if (*ret) return STATUS_SUCCESS;  /* a commit in a region reserved already */
    size = (*size_ptr + 0xffff) & ~(size_t)0xffff;
    raw = mmap( (void *)next_space, size + 0x10000, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0 );
    assert( raw == (char *)next_space && region_count < 8192 );
    next_space += size + 0x20000;
    assert( next_space < TEST_TOP );
    regions[region_count].raw = raw;
    regions[region_count].raw_size = size + 0x10000;
    regions[region_count].base = (char *)(((uintptr_t)raw + 0xffff) & ~(uintptr_t)0xffff);
    *ret = regions[region_count++].base;
    *size_ptr = size;
    return STATUS_SUCCESS;
}
NTSTATUS WINAPI NtFreeVirtualMemory( HANDLE process, PVOID *addr, SIZE_T *size, ULONG type )
{
    unsigned int i;

    if (!(type & MEM_RELEASE)) return STATUS_SUCCESS;
    for (i = 0; i < region_count; i++)
        if (regions[i].base == *addr)
        {
            munmap( regions[i].raw, regions[i].raw_size );
            regions[i].base = NULL;
            return STATUS_SUCCESS;
        }
    assert( 0 );
    return STATUS_INVALID_PARAMETER;
}
NTSTATUS WINAPI RtlEnterCriticalSection( RTL_CRITICAL_SECTION *cs ) { cs->RecursionCount++; lock_depth++; return 0; }
NTSTATUS WINAPI RtlLeaveCriticalSection( RTL_CRITICAL_SECTION *cs )
{
    assert( cs->RecursionCount > 0 );
    cs->RecursionCount--;
    lock_depth--;
    return 0;
}
NTSTATUS WINAPI RtlInitializeCriticalSectionEx( RTL_CRITICAL_SECTION *cs, ULONG spin, ULONG flags )
{
    memset( cs, 0, sizeof(*cs) );
    cs->DebugInfo = calloc( 1, sizeof(*cs->DebugInfo) );
    return 0;
}
NTSTATUS WINAPI RtlDeleteCriticalSection( RTL_CRITICAL_SECTION *cs ) { free( cs->DebugInfo ); return 0; }
/* SLists without atomics: one thread here. Depth, then the first entry. */
void WINAPI RtlInitializeSListHead( PSLIST_HEADER list ) { memset( list, 0, sizeof(*list) ); }
PSLIST_ENTRY WINAPI RtlInterlockedPushEntrySList( PSLIST_HEADER list, PSLIST_ENTRY entry )
{
    ULONGLONG *head = (ULONGLONG *)list;
    PSLIST_ENTRY first = (PSLIST_ENTRY)(ULONG_PTR)head[1];

    entry->Next = first;
    head[1] = (ULONG_PTR)entry;
    head[0]++;
    return first;
}
PSLIST_ENTRY WINAPI RtlInterlockedPopEntrySList( PSLIST_HEADER list )
{
    ULONGLONG *head = (ULONGLONG *)list;
    PSLIST_ENTRY first = (PSLIST_ENTRY)(ULONG_PTR)head[1];

    if (!first) return NULL;
    head[1] = (ULONG_PTR)first->Next;
    head[0]--;
    return first;
}
WORD WINAPI RtlQueryDepthSList( PSLIST_HEADER list ) { return (WORD)((ULONGLONG *)list)[0]; }
ULONG WINAPI RtlGetNtGlobalFlags(void) { return test_global_flags; }
void WINAPI RtlRaiseStatus( NTSTATUS status ) { abort(); }
void WINAPI RtlSetLastWin32ErrorAndNtStatusFromNtStatus( NTSTATUS status ) { last_status = status; }
NTSTATUS WINAPIV DbgPrint( LPCSTR format, ... ) { return 0; }
void WINAPI DbgBreakPoint(void) { abort(); }
static IMAGE_NT_HEADERS test_nt;
PIMAGE_NT_HEADERS WINAPI RtlImageNtHeader( HMODULE module )
{
    return module == test_peb.ImageBaseAddress ? &test_nt : NULL;
}

#define WINE_NX_HEAP_TRAP_XMM6
REGION

NTSTATUS WINAPI RtlSetHeapInformation( HANDLE handle, HEAP_INFORMATION_CLASS info_class, void *info, SIZE_T size )
{
    ((struct heap *)handle)->compat_info = *(ULONG *)info;
    return STATUS_SUCCESS;
}

/* The game's code: frees that the traps tell apart by where they come from.
 * Its image is a section of its own, so that the heap's code is no part of it,
 * as on the console, where the game is x64 code and the heap is ntdll.dll's
 * (the owners' stack walk passes the heap's frames to the game's first). */
#define GAME __attribute__((noinline, section("game_text")))
extern char __start_game_text[], __stop_game_text[];
static const void *called_from;
static volatile BOOLEAN freed_result;
static GAME BOOLEAN game_free( HANDLE heap, void *ptr )
{
    called_from = __builtin_return_address( 0 );
    freed_result = RtlFreeHeap( heap, 0, ptr );
    return freed_result;
}
static GAME BOOLEAN game_free_again( HANDLE heap, void *ptr )
{
    called_from = __builtin_return_address( 0 );
    freed_result = RtlFreeHeap( heap, 0, ptr );
    return freed_result;
}
/* The game's allocations and reallocations, each on a thread of its own
 * (HEAPTRAP owners): the lines it makes say that thread. */
static void *volatile game_result;
/* HEAPTRAP xmm6: return addresses of the game's, one in its realloc site after
 * a call, and its caller's after the call of that site. */
static const void *volatile xmm6_inner, *volatile xmm6_outer;
static volatile int xmm6_calls;
static GAME void xmm6_call( void ) { xmm6_inner = __builtin_return_address( 0 ); }
static GAME void xmm6_site( void )
{
    xmm6_outer = __builtin_return_address( 0 );
    xmm6_call();
    xmm6_calls++;  /* not a tail call */
}
static void on_thread( unsigned int tid ) { test_teb.ClientId.UniqueThread = (HANDLE)(ULONG_PTR)tid; }
static GAME void *game_alloc( HANDLE heap, SIZE_T size, unsigned int tid )
{
    on_thread( tid );
    called_from = __builtin_return_address( 0 );
    game_result = RtlAllocateHeap( heap, 0, size );
    on_thread( 0x38 );
    return game_result;
}
static GAME void *game_realloc( HANDLE heap, void *ptr, SIZE_T size, unsigned int tid )
{
    on_thread( tid );
    called_from = __builtin_return_address( 0 );
    game_result = RtlReAllocateHeap( heap, 0, ptr, size );
    on_thread( 0x38 );
    return game_result;
}
static const char *exe( const void *addr )
{
    static char buffer[4][32];
    static unsigned int next;
    char *out = buffer[next++ % 4];

    snprintf( out, 32, "exe+%#x", (unsigned int)((const char *)addr - __start_game_text) );
    return out;
}

static const char *mark;
static void begin(void) { mark = logged + strlen( logged ); }
static int traps( const char *what )
{
    int count = 0;
    const char *at;

    for (at = mark; (at = strstr( at, what )); at++) count++;
    return count;
}
static void say( const char *what )
{
    if (!strstr( mark, what ))
    {
        fprintf( stderr, "missing in the log: %s\n--- log since the step ---\n%s\n", what, mark );
        exit( 1 );
    }
}
static void say_not( const char *what )
{
    if (strstr( mark, what ))
    {
        fprintf( stderr, "in the log, and should not be: %s\n--- log since the step ---\n%s\n", what, mark );
        exit( 1 );
    }
}
static char *fmt( const char *format, ... )
{
    static char buffer[8][256];
    static unsigned int next;
    char *out = buffer[next++ % 8];
    va_list args;

    va_start( args, format );
    vsnprintf( out, 256, format, args );
    va_end( args );
    return out;
}
#define BLOCK(ptr) ((char *)(ptr) - 8)
#define TYPE(ptr) (((unsigned char *)(ptr))[-2])
#define FLAGS(ptr) (((unsigned char *)(ptr))[-1])

static void *alloc( HANDLE heap, SIZE_T size )
{
    void *ptr = RtlAllocateHeap( heap, 0, size );
    assert( ptr && !lock_depth );
    return ptr;
}
/* Allocations that turn the LFH on for a size: then one from it. */
static void *lfh_alloc( HANDLE heap, SIZE_T size )
{
    void *ptr;
    int i;

    for (i = 0; i < 40; i++) alloc( heap, size );
    ptr = alloc( heap, size );
    assert( FLAGS( ptr ) & 0x80 );
    return ptr;
}
static HANDLE create( ULONG global_flags )
{
    HANDLE heap;

    test_global_flags = global_flags;
    heap = RtlCreateHeap( HEAP_GROWABLE, NULL, 0, 0, NULL, NULL );
    assert( heap );
    return heap;
}

/* A heap used at random: no block overlaps another, each keeps what was
 * written into it, the heap validates, and no trap says anything. */
static void workload( HANDLE heap, unsigned int seed )
{
    static const SIZE_T sizes[] = { 0x18, 0x40, 0x100, 0x230, 0x1000, 0x9000, 0x30, 0x120000 };
    struct { unsigned char *ptr; SIZE_T size; unsigned char fill; } live[300] = { { 0 } };
    unsigned int i, j, op;

    for (i = 0; i < 20000; i++)
    {
        seed = seed * 1103515245 + 12345;
        j = (seed >> 8) % 300;
        op = (seed >> 20) % 8;
        if (live[j].ptr)
        {
            for (SIZE_T k = 0; k < live[j].size; k += 7) assert( live[j].ptr[k] == live[j].fill );
            if (op == 0)
            {
                SIZE_T size = sizes[(seed >> 4) % 7] + (seed % 13);
                unsigned char *ptr = RtlReAllocateHeap( heap, 0, live[j].ptr, size );
                assert( ptr && !lock_depth );
                for (SIZE_T k = 0; k < (size < live[j].size ? size : live[j].size); k += 7)
                    assert( ptr[k] == live[j].fill );
                memset( ptr, live[j].fill, size );
                live[j].ptr = ptr;
                live[j].size = size;
                continue;
            }
            assert( RtlFreeHeap( heap, 0, live[j].ptr ) && !lock_depth );
            live[j].ptr = NULL;
        }
        else
        {
            live[j].size = sizes[(seed >> 4) % (op ? 7 : 8)] + (seed % 13);
            live[j].ptr = alloc( heap, live[j].size );
            live[j].fill = (unsigned char)(i * 31 + 1);
            memset( live[j].ptr, live[j].fill, live[j].size );
        }
    }
    for (j = 0; j < 300; j++) if (live[j].ptr) assert( RtlFreeHeap( heap, 0, live[j].ptr ) );
    assert( heap_validate( heap ) && !lock_depth );
}

/* The free lists' chain, all of them one ring from free_lists[0]: each link
 * points back. */
static int lists_whole( HANDLE handle )
{
    struct heap *heap = handle;
    struct list *at = &heap->free_lists[0].entry;
    unsigned int steps = 0;

    do
    {
        if (at->next->prev != at) return 0;
        at = at->next;
    } while (at != &heap->free_lists[0].entry && ++steps < 1000000);
    return at == &heap->free_lists[0].entry;
}

int GAME main( void )
{
    struct list *loop;
    void *frames[8], *ptrs[4], *x, *y, *z, *arrays[2];
    const void *ret0, *ret1, *first_from, *site_from;
    HANDLE h0, h1, h2, h3, h4, h5, h6, h7, h8, ho, hu;
    char line[1536];
    unsigned int lines, count;
    SIZE_T size;
    DWORD *words;
    int i;

    test_teb.Peb = &test_peb;
    test_teb.ClientId.UniqueThread = (HANDLE)0x38;
    test_teb.Tib.StackBase = (char *)__builtin_frame_address( 0 ) + 2 * sizeof(void *);
    test_teb.DeallocationStack = (char *)__builtin_frame_address( 0 ) - (8 << 20);
    test_peb.ImageBaseAddress = (HMODULE)__start_game_text;
    test_nt.OptionalHeader.SizeOfImage = __stop_game_text - __start_game_text;

    /* The frame walk: only frames above, below the stack's base. */
    frames[0] = &frames[4]; frames[1] = (void *)0x1111; frames[4] = NULL; frames[5] = (void *)0x2222;
    heap_trap_callers( frames, &ret0, &ret1 );
    assert( ret0 == (void *)0x1111 && ret1 == (void *)0x2222 );
    frames[0] = &frames[0];
    heap_trap_callers( frames, &ret0, &ret1 );
    assert( ret0 == (void *)0x1111 && !ret1 );
    frames[0] = (char *)test_teb.Tib.StackBase + 64;
    heap_trap_callers( frames, &ret0, &ret1 );
    assert( !ret1 );
    frames[0] = (char *)&frames[4] + 1;
    heap_trap_callers( frames, &ret0, &ret1 );
    assert( !ret1 );
    heap_trap_callers( (char *)test_teb.DeallocationStack - 64, &ret0, &ret1 );
    assert( !ret0 && !ret1 );
    /* A frame record at -8 (one run's main thread at start): both walks
     * stop there, nothing is read at address 0. */
    frames[0] = (void *)-8;
    heap_trap_callers( frames, &ret0, &ret1 );
    assert( ret0 == (void *)0x1111 && !ret1 );
    {
        unsigned int at[HEAP_OWNER_DEPTH] = { 1 };
        heap_owner_stack( frames, at );
        assert( !at[0] );
    }

    /* HEAPTRAP xmm6 on frames laid out by hand: RtlReAllocateHeap's frame
     * record, below it the entry thunk's saved q6-q15 and its frame record,
     * the x64 stack above. Before any heap is used: the game's first free
     * must come later. */
    {
        static const DWORD thunk[] = { 0xadba9fe6, 0xad0127e8, 0xad022fea, 0xad0337ec, 0xad043fee, 0xa90a7bfd,
                                       0x910283fd, 0xd63f0120, 0xd503201f };
        static const DWORD moved[] = { 0xadba9fe6, 0xad0127e8, 0xad022fea, 0xad0337ec, 0xad043fee, 0xa90a7bfd,
                                       0x910283fd, 0xa9421488, 0xaa0803e4, 0xd63f0120, 0xd503201f };
        static const DWORD other[] = { 0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f,
                                       0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f, 0xd63f0120,
                                       0xd503201f };
        /* FEX's InternalThreadState, its CpuStateFrame at +0xc0 pointing back
         * (FEXCore Core.cpp, CreateThread); Box64's own thread */
        static ULONG64 fex_thread[0x2000 / 8] __attribute__((aligned(64)));
        static ULONG64 box64_thread[0x240 / 8] __attribute__((aligned(64)));
        ULONG64 *state = fex_thread + 0xc0 / 8;
        CHPE_V2_CPU_AREA_INFO area = { 0 };
        ULONG64 stack[64] __attribute__((aligned(16)));
        char buffer[48], expect[512];
        double minus = -2.5e9;
        ULONG64 bits, seen, framed;
        unsigned int k;

        xmm6_site();
        assert( xmm6_calls == 1 && xmm6_inner && xmm6_outer );
#define XMM6_T 32
#define XMM6_FRAME( ret0, ret1, outer ) do { \
            memset( stack, 0, sizeof(stack) ); \
            stack[0] = (ULONG_PTR)&stack[XMM6_T]; stack[1] = (ULONG_PTR)(ret0); \
            stack[XMM6_T - 20] = 0x3ff8000000000000ull;                     /* q6 = 1.5 */ \
            memcpy( &stack[XMM6_T - 18], &minus, sizeof(minus) );           /* q7 */ \
            stack[XMM6_T - 17] = 7; \
            for (k = 0; k < 8; k++) stack[XMM6_T - 16 + 2 * k] = 0x1008 + k; /* q8-q15 low */ \
            stack[XMM6_T + 1] = (ULONG_PTR)(ret1); stack[XMM6_T + 2] = (ULONG_PTR)(ret1); \
            stack[XMM6_T + 3] = (ULONG_PTR)(outer); } while (0)

        /* doubles as the line says them */
        assert( !strcmp( heap_trap_double( 0x3ff8000000000000ull, buffer, sizeof(buffer) ), "1.5" ) );
        assert( !strcmp( heap_trap_double( 0, buffer, sizeof(buffer) ), "0" ) );
        assert( !strcmp( heap_trap_double( 0x8000000000000000ull, buffer, sizeof(buffer) ), "-0" ) );
        memcpy( &bits, &minus, sizeof(bits) );
        assert( !strcmp( heap_trap_double( bits, buffer, sizeof(buffer) ), "-2.5e9" ) );
        assert( !strcmp( heap_trap_double( 0x3f70101010101010ull, buffer, sizeof(buffer) ), "3.92156863e-3" ) );
        assert( !strcmp( heap_trap_double( 0x43e0000000000000ull, buffer, sizeof(buffer) ), "9.22337204e18" ) );
        assert( !strcmp( heap_trap_double( 0x7ff8000000000000ull, buffer, sizeof(buffer) ), "nan" ) );
        assert( !strcmp( heap_trap_double( 0xfff0000000000000ull, buffer, sizeof(buffer) ), "-inf" ) );
        assert( !strcmp( heap_trap_double( 1, buffer, sizeof(buffer) ), "4.94065646e-324" ) );
        assert( !strcmp( heap_trap_double( 0x0000000140a2fe76ull, buffer, sizeof(buffer) ), "2.65777234e-314" ) );

        /* not the game's caller: nothing */
        begin();
        XMM6_FRAME( &thunk[8], heap_trap_xmm6, xmm6_outer );
        heap_trap_xmm6( stack, (void *)0x1234, 0x50, 0x50 );
        assert( !wine_nx_heap_traps.xmm6_seen && !traps( "HEAPTRAP" ) );

        /* the game's, without a thunk: said once, then counted */
        XMM6_FRAME( &thunk[3], xmm6_inner, xmm6_outer );
        heap_trap_xmm6( stack, (void *)0x1234, 0x50, 0x50 );
        say( fmt( "0038:err:heap:heap_trap_xmm6 HEAPTRAP xmm6 realloc 0x1234 0x50 -> 0x50 (no growth) by %s: "
                  "no entry thunk below (ret0 %p); the game's reallocs are counted, not said\n",
                  exe( xmm6_inner ), &thunk[3] ) );
        XMM6_FRAME( &other[12], xmm6_inner, xmm6_outer );  /* blr x9, no prologue */
        heap_trap_xmm6( stack, (void *)0x1234, 0x50, 0x50 );
        assert( traps( "HEAPTRAP xmm6" ) == 1 );
        assert( wine_nx_heap_traps.xmm6_seen == 2 && !wine_nx_heap_traps.xmm6_framed );

        /* through a thunk: q6, q7 as doubles and whole, q8-q15's low halves,
         * FEX's State.xmm[6] */
        test_teb.ChpeV2CpuAreaInfo = &area;
        area.EmulatorData[0] = state;
        area.EmulatorData[1] = fex_thread;
        state[0x220 / 8] = 0x3ff8000000000000ull;
        state[0x220 / 8 + 1] = 0x77;
        state[0x5e0 / 8] = (ULONG_PTR)fex_thread;
        begin();
        XMM6_FRAME( &thunk[8], xmm6_inner, xmm6_outer );
        heap_trap_xmm6( stack, (void *)0x1234, 0x50, 0x50 );
        snprintf( expect, sizeof(expect), "0038:err:heap:heap_trap_xmm6 HEAPTRAP xmm6 #1 realloc 0x1234 0x50 -> 0x50 "
                  "(no growth) at %s<%s: q6=1.5 [0000000000000000 3ff8000000000000] q7=-2.5e9 [0000000000000007 "
                  "%016llx] q8-q15 low 0000000000001008 0000000000001009 000000000000100a 000000000000100b "
                  "000000000000100c 000000000000100d 000000000000100e 000000000000100f; FEX state xmm6=1.5 "
                  "[0000000000000077 3ff8000000000000]\n", exe( xmm6_inner ), exe( xmm6_outer ),
                  (unsigned long long)bits );
        say( expect );
        assert( wine_nx_heap_traps.xmm6_framed == 1 && wine_nx_heap_traps.xmm6_sites == 1 );
        /* a thunk with moves between its prologue and its call; past 256 MB;
         * the first four of a site, then the 8th */
        XMM6_FRAME( &moved[10], xmm6_inner, xmm6_outer );
        heap_trap_xmm6( stack, (void *)0x1234, 0x50, 0x10000001 );
        say( "HEAPTRAP xmm6 #2 realloc 0x1234 0x50 -> 0x10000001 (past 256 MB) at " );
        XMM6_FRAME( &thunk[8], xmm6_inner, xmm6_outer );
        for (k = 3; k <= 9; k++) heap_trap_xmm6( stack, (void *)0x1234, 0x50, 0x50 );
        assert( traps( "HEAPTRAP xmm6 #3 " ) == 1 && traps( "HEAPTRAP xmm6 #4 " ) == 1 && traps( "HEAPTRAP xmm6 #8 " ) == 1 );
        assert( !traps( "HEAPTRAP xmm6 #5 " ) && !traps( "HEAPTRAP xmm6 #6 " ) && !traps( "HEAPTRAP xmm6 #7 " ) &&
                !traps( "HEAPTRAP xmm6 #9 " ) );
        /* another site (its caller unknown: the realloc's own), on its own count */
        begin();
        XMM6_FRAME( &thunk[8], xmm6_inner, 0 );
        heap_trap_xmm6( stack, (void *)0x5678, 0x8, 0x8 );
        say( fmt( "HEAPTRAP xmm6 #1 realloc 0x5678 0x8 -> 0x8 (no growth) at %s: q6=1.5", exe( xmm6_inner ) ) );
        assert( wine_nx_heap_traps.xmm6_sites == 2 );
        /* FEX's state not where it should be, unaligned (its back pointer
         * where it would be): not read */
        area.EmulatorData[0] = (char *)state + 8;
        state[(8 + 0x5e0) / 8] = (ULONG_PTR)fex_thread;
        heap_trap_xmm6( stack, (void *)0x5678, 0x8, 0x8 );
        say( "HEAPTRAP xmm6 #2 realloc 0x5678 0x8 -> 0x8 (no growth) at " );
        say( "; FEX state xmm6=-\n" );
        state[(8 + 0x5e0) / 8] = 0;
        test_teb.ChpeV2CpuAreaInfo = NULL;
        heap_trap_xmm6( stack, (void *)0x5678, 0x8, 0x8 );
        say( "HEAPTRAP xmm6 #3 realloc 0x5678 0x8 -> 0x8 (no growth) at " );
        /* Whose thread the CPU area holds, each case its site's first line: the
         * table and the counts are put back for what follows. */
        {
            char was_sites[sizeof(heap_trap_xmm6_sites)];
            unsigned int was_seen = wine_nx_heap_traps.xmm6_seen, was_framed = wine_nx_heap_traps.xmm6_framed;
            unsigned int was_count = wine_nx_heap_traps.xmm6_sites;

            memcpy( was_sites, heap_trap_xmm6_sites, sizeof(was_sites) );
#define XMM6_FEX( said ) do { \
                memset( heap_trap_xmm6_sites, 0, sizeof(heap_trap_xmm6_sites) ); \
                begin(); \
                heap_trap_xmm6( stack, (void *)0x5678, 0x8, 0x8 ); \
                say( "HEAPTRAP xmm6 #1 realloc 0x5678 0x8 -> 0x8 (no growth) at " ); \
                say( "; FEX state xmm6=" said "\n" ); } while (0)
            test_teb.ChpeV2CpuAreaInfo = &area;
            /* Box64's thread in EmulatorData[0] (winebox64ec, ThreadInit),
             * aligned, with 1.5 where FEX's xmm6 would be; [1] empty: nothing
             * is read (ASan: FEX's back pointer would lie past the block) */
            memset( box64_thread, 0, sizeof(box64_thread) );
            box64_thread[0x220 / 8] = 0x3ff8000000000000ull;
            area.EmulatorData[0] = box64_thread;
            area.EmulatorData[1] = NULL;
            XMM6_FEX( "-" );
            /* FEX's pair: read, FEX-2609's back pointer (0x5e0) or FEX-2611's (0x528) */
            area.EmulatorData[0] = state;
            area.EmulatorData[1] = fex_thread;
            XMM6_FEX( "1.5 [0000000000000077 3ff8000000000000]" );
            state[0x5e0 / 8] = 0;
            state[0x528 / 8] = (ULONG_PTR)fex_thread;
            XMM6_FEX( "1.5 [0000000000000077 3ff8000000000000]" );
            state[0x528 / 8] = (ULONG_PTR)box64_thread;
            XMM6_FEX( "-" );
            state[0x528 / 8] = 0;
            state[0x5e0 / 8] = (ULONG_PTR)fex_thread;
            /* a frame that does not point back to the thread in [1] */
            state[0x5e0 / 8] = (ULONG_PTR)box64_thread;
            XMM6_FEX( "-" );
            state[0x5e0 / 8] = (ULONG_PTR)fex_thread;
            /* a frame below the thread in [1], or 64 KB past it, even when
             * it points back to that thread */
            area.EmulatorData[1] = (char *)fex_thread + 0x100;
            state[0x5e0 / 8] = (ULONG_PTR)area.EmulatorData[1];
            XMM6_FEX( "-" );
            area.EmulatorData[1] = (char *)state - 0x10000;
            state[0x5e0 / 8] = (ULONG_PTR)area.EmulatorData[1];
            XMM6_FEX( "-" );
            area.EmulatorData[1] = (char *)state - 0xffc0;
            state[0x5e0 / 8] = (ULONG_PTR)area.EmulatorData[1];
            XMM6_FEX( "1.5 [0000000000000077 3ff8000000000000]" );
            state[0x5e0 / 8] = (ULONG_PTR)fex_thread;
#undef XMM6_FEX
            test_teb.ChpeV2CpuAreaInfo = NULL;
            memcpy( heap_trap_xmm6_sites, was_sites, sizeof(was_sites) );
            wine_nx_heap_traps.xmm6_seen = was_seen;
            wine_nx_heap_traps.xmm6_framed = was_framed;
            wine_nx_heap_traps.xmm6_sites = was_count;
        }
        /* a thunk whose saved registers would lie below the stack: not read */
        seen = wine_nx_heap_traps.xmm6_seen;
        framed = wine_nx_heap_traps.xmm6_framed;
        XMM6_FRAME( &thunk[8], xmm6_inner, 0 );
        stack[XMM6_T - 4] = (ULONG_PTR)&stack[XMM6_T];
        stack[XMM6_T - 3] = (ULONG_PTR)&thunk[8];
        {
            void *was = test_teb.DeallocationStack;

            test_teb.DeallocationStack = &stack[XMM6_T - 6];
            heap_trap_xmm6( &stack[XMM6_T - 4], (void *)0x5678, 0x8, 0x8 );
            test_teb.DeallocationStack = was;
        }
        assert( wine_nx_heap_traps.xmm6_seen == seen + 1 && wine_nx_heap_traps.xmm6_framed == framed );
        assert( wine_nx_heap_traps.xmm6_framed == 12 );

        /* HEAPTRAP xmm6 cure: the fixed build's sites, here a table of the
         * test's game code -- one site not this call's (xmm9), one at the
         * outer return address (xmm6). q8-q15 low are not 1.5 in the frame,
         * so every call walks to the site. Nothing is written to the frame. */
        {
            struct heap_trap_cure_site sites[2];
            LONG counts[2] = { 0 };
            const ULONG64 *q6 = &stack[XMM6_T - 20], *q9 = &stack[XMM6_T - 14];

            sites[0].ret = (unsigned int)((const char *)xmm6_inner - __start_game_text) + 0x40;
            sites[0].reg = 9;
            sites[1].ret = (unsigned int)((const char *)xmm6_outer - __start_game_text);
            sites[1].reg = 6;
            /* not the build here: never looked at */
            assert( heap_trap_cure_game() == 1 && heap_trap_cure_image == 1 );
            begin();
            /* 1.5 where the site keeps it: nothing */
            XMM6_FRAME( &thunk[8], xmm6_inner, xmm6_outer );
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_REALLOC, (void *)0x1234, 0x50, 0x78, TRUE, sites, 2, counts );
            assert( !traps( "HEAPTRAP" ) && !counts[0] && !counts[1] );
            /* lost: said, the fix's way, and left as it was */
            stack[XMM6_T - 20] = 0;
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_REALLOC, (void *)0x1234, 0x50, 0x78, TRUE, sites, 2, counts );
            say( fmt( "0038:err:heap:heap_trap_cure_at HEAPTRAP xmm6 cure #1 realloc 0x1234 0x50 -> 0x78 at %s<%s "
                      "(site %s): xmm6=0 [0000000000000000 0000000000000000], not 1.5; the fix counts in integers "
                      "there: spared\n", exe( xmm6_inner ), exe( xmm6_outer ), exe( xmm6_outer ) ) );
            assert( !*q6 && counts[1] == 1 );
            /* garbage, an allocation and frees, without the fix; the first four, then the 8th */
            stack[XMM6_T - 20] = 0x41ed9a63b4000000ull;
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_ALLOC, NULL, 0, 0x700ad3458, FALSE, sites, 2, counts );
            say( "HEAPTRAP xmm6 cure #2 alloc 0x700ad3458 at " );
            say( "): xmm6=3.97325866e9 [0000000000000000 41ed9a63b4000000], not 1.5; no fix in this image: the "
                 "multiply read it\n" );
            for (k = 3; k <= 9; k++)
                heap_trap_cure_at( stack, HEAP_TRAP_CURE_FREE, (void *)0x5678, 0, 0, FALSE, sites, 2, counts );
            say( "HEAPTRAP xmm6 cure #3 free 0x5678 at " );
            assert( traps( "HEAPTRAP xmm6 cure #4 " ) == 1 && traps( "HEAPTRAP xmm6 cure #8 " ) == 1 );
            assert( !traps( "HEAPTRAP xmm6 cure #5 " ) && !traps( "HEAPTRAP xmm6 cure #9 " ) );
            assert( counts[1] == 9 && !counts[0] && *q6 == 0x41ed9a63b4000000ull );
            /* the register of the site: xmm9, its low half */
            sites[1].reg = 9;
            counts[1] = 0;
            begin();
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_FREE, (void *)0x5678, 0, 0, TRUE, sites, 2, counts );
            say( "): xmm9=" );
            say( " [0000000000000000 0000000000001009], not 1.5; the fix counts" );
            stack[XMM6_T - 14] = 0x3ff8000000000000ull;
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_FREE, (void *)0x5678, 0, 0, TRUE, sites, 2, counts );
            assert( traps( "HEAPTRAP" ) == 1 && *q9 == 0x3ff8000000000000ull );
            /* no entry thunk right below (RtlReAllocateHeap's own free): nothing */
            sites[1].reg = 6;
            begin();
            XMM6_FRAME( &other[12], xmm6_inner, xmm6_outer );
            stack[XMM6_T - 20] = 0;
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_FREE, (void *)0x5678, 0, 0, TRUE, sites, 2, counts );
            assert( !traps( "HEAPTRAP" ) );
            /* the real table: its sites lie in the build's code, not this one's */
            XMM6_FRAME( &thunk[8], xmm6_inner, xmm6_outer );
            stack[XMM6_T - 20] = 0;
            heap_trap_cure_at( stack, HEAP_TRAP_CURE_FREE, (void *)0x5678, 0, 0, TRUE, heap_trap_cure_sites,
                               ARRAY_SIZE(heap_trap_cure_sites), heap_trap_cure_counts );
            assert( !traps( "HEAPTRAP" ) );
            assert( ARRAY_SIZE(heap_trap_cure_sites) == 25 );
            for (k = 0; k < ARRAY_SIZE(heap_trap_cure_sites); k++)
                assert( heap_trap_cure_sites[k].reg == 6 || heap_trap_cure_sites[k].reg == 8 ||
                        heap_trap_cure_sites[k].reg == 9 || heap_trap_cure_sites[k].reg == 13 );
        }
#undef XMM6_FRAME
    }

    /* The process heap, without the flags: the game's first free, the
     * self-test, through __wine_dbg_write with the heap channel off. */
    h1 = create( 0 );
    ptrs[0] = alloc( h1, 0x100 );
    ptrs[1] = alloc( h1, 0x100 );
    ptrs[2] = alloc( h1, 0x100 );
    begin();
    assert( game_free( h1, ptrs[1] ) );
    say( fmt( "0038:err:heap:heap_trap_origin HEAPTRAP self-test: free #1 is the first from the game's image: %s, "
              "by ret1 (ret0 ", exe( called_from ) ) );
    assert( wine_nx_heap_traps.frees == 1 && wine_nx_heap_traps.looked == 1 && wine_nx_heap_traps.game_ret1 == 1 );
    assert( wine_nx_heap_traps.first_game == (unsigned int)((const char *)called_from - __start_game_text) + 1 );
    assert( wine_nx_heap_traps.heap_flags == ((struct heap *)h1)->flags );
    assert( wine_nx_heap_traps.version == HEAP_TRAPS_VERSION && wine_nx_heap_traps.channel == &__wine_dbch_heap.flags );

    /* The 4096th free: the traps say they are in, with what they looked at. */
    h0 = create( 0 );
    for (i = 4095 - wine_nx_heap_traps.frees; i > 0; i--) assert( RtlFreeHeap( h0, 0, alloc( h0, 0x30 ) ) );
    begin();
    assert( RtlFreeHeap( h0, 0, alloc( h0, 0x30 ) ) );
    say( fmt( "0038:err:heap:heap_trap_armed HEAPTRAP armed: this ntdll.dll checks the heap; free #4096; "
              "process heap %p flags 0x2, no delayed free (no free check); 4096 frees looked at, 1+4095 from the "
              "game's image; checked: ring 0, tail 0, lfh-free ", h1 ) );
    say( "; fired 0; heap channel 0" );
    assert( traps( "HEAPTRAP armed" ) == 1 );
    assert( wine_nx_heap_traps.lfh_frees + wine_nx_heap_traps.list_frees == 4096 );
    assert( wine_nx_heap_traps.lfh_frees && wine_nx_heap_traps.lfh_free_checked && wine_nx_heap_traps.lfh_take_checked );

    /* A second free of a free block: refused, said with who freed it. */
    begin();
    assert( !game_free_again( h1, ptrs[1] ) && last_status == STATUS_INVALID_PARAMETER );
    say( fmt( "HEAPTRAP double-free #1 heap %p block %p size 0x", h1, BLOCK( ptrs[1] ) ) );
    say( "type 0x46 flags 0x1: already freed block; data " );
    say( fmt( "; RtlFreeHeap by %s (ret0 ", exe( called_from ) ) );

    /* A bad pointer, and the 16 first lines of a reason, then at 32. */
    begin();
    assert( !game_free( h1, (char *)ptrs[0] + 1 ) );
    /* out of alignment: its header is not read, so none is said */
    say( fmt( "HEAPTRAP bad-pointer #1 heap %p ptr %p: invalid ptr alignment; RtlFreeHeap by ", h1, (char *)ptrs[0] + 1 ) );
    say( fmt( "; RtlFreeHeap by %s (ret0 ", exe( called_from ) ) );
    for (i = 0; i < 40; i++) assert( !RtlFreeHeap( h1, 0, (char *)ptrs[0] + 1 ) );
    assert( traps( "HEAPTRAP bad-pointer #" ) == 17 );
    say( "HEAPTRAP bad-pointer #16 " );
    say( "HEAPTRAP bad-pointer #32 " );
    say_not( "HEAPTRAP bad-pointer #17 " );

    /* Two owners: a block freed, handed out again, freed by its old owner
     * (no trap can tell that one), then by its new one: said. */
    x = lfh_alloc( h1, 0x40 );
    assert( RtlFreeHeap( h1, 0, x ) );
    y = alloc( h1, 0x40 );
    assert( y == x );
    begin();
    assert( game_free( h1, x ) );
    say_not( "HEAPTRAP" );
    assert( !game_free_again( h1, y ) );
    say( fmt( "HEAPTRAP double-free #2 heap %p block %p size 0x", h1, BLOCK( y ) ) );
    say( "type 0x46 flags 0x81: already freed block; data " );

    /* A group block whose header is not free: kept back, the allocation
     * goes to the lists. */
    x = lfh_alloc( h1, 0x80 );
    assert( RtlFreeHeap( h1, 0, x ) );
    TYPE( x ) = 'u';
    begin();
    z = alloc( h1, 0x80 );
    assert( z != x && !(FLAGS( z ) & 0x80) );
    say( fmt( "HEAPTRAP lfh-block-not-free #1 heap %p block %p type 0x75 flags 0x81 size 0x", h1, BLOCK( x ) ) );
    say( ": kept back; data " );

    /* Another heap's group block freed with this one: refused. */
    h2 = create( 0 );
    x = lfh_alloc( h2, 0x60 );
    begin();
    assert( !game_free( h1, x ) && last_status == STATUS_INVALID_PARAMETER );
    say( fmt( "HEAPTRAP lfh-foreign-group #1 heap %p block %p size 0x", h1, BLOCK( x ) ) );
    say( fmt( ": its group is another heap's; refused; data " ) );
    say( fmt( "freed by %s (ret0 ", exe( called_from ) ) );
    assert( RtlFreeHeap( h2, 0, x ) );

    /* A group block freed whose bit is free already (its header put back as
     * in use): refused. */
    x = alloc( h2, 0x60 );
    assert( FLAGS( x ) & 0x80 );
    assert( RtlFreeHeap( h2, 0, x ) );
    TYPE( x ) = 'u';
    FLAGS( x ) = 0x80;
    begin();
    assert( !game_free_again( h2, x ) && last_status == STATUS_INVALID_PARAMETER );
    say( fmt( "HEAPTRAP lfh-bit-already-free #1 heap %p block %p size 0x", h2, BLOCK( x ) ) );
    say( ": refused; data " );
    say( fmt( "freed by %s (ret0 ", exe( called_from ) ) );
    say_not( "freed twice at once" );
    TYPE( x ) = 'F';
    FLAGS( x ) = 0x81;
    assert( heap_validate( h2 ) );

    /* The free check: a second free of a block waiting in the ring, with who
     * freed it first and what it held. */
    h3 = create( FLG_HEAP_ENABLE_FREE_CHECK );
    x = alloc( h3, 0x200 );
    words = x;
    words[0] = 0x11111111;
    words[1] = 0x22222222;
    words[2] = 0x33333333;
    words[3] = 0x44444444;
    assert( game_free( h3, x ) );
    first_from = called_from;
    begin();
    assert( !game_free_again( h3, x ) );
    say( fmt( "HEAPTRAP double-free #3 heap %p block %p size 0x", h3, BLOCK( x ) ) );
    say( fmt( ": waiting in the ring (slot 0, 0 frees ago); first by tid 0038 %s (ret0 ", exe( first_from ) ) );
    say( "head 11111111 22222222 33333333 44444444; again: RtlFreeHeap by " );
    say( fmt( "again: RtlFreeHeap by %s (ret0 ", exe( called_from ) ) );

    /* A write into a block waiting in the ring: said when it leaves, with who
     * freed it; it is freed as before. */
    x = alloc( h3, 0x100 );
    memset( x, 0xaa, 0x100 );
    assert( game_free( h3, x ) );
    first_from = called_from;
    ((DWORD *)x)[5] = 0x12345678;
    begin();
    for (i = 0; i < 1100; i++) assert( RtlFreeHeap( h3, 0, alloc( h3, 0x30 ) ) );
    say( fmt( "HEAPTRAP uaf-write #1 heap %p block %p size 0x", h3, BLOCK( x ) ) );
    say( ": 1 dwords written from +0x14 to +0x14, at +0x10 feeefeee 12345678 feeefeee feeefeee; " );
    say( fmt( "freed by tid 0038 %s (ret0 ", exe( first_from ) ) );
    say( "head aaaaaaaa aaaaaaaa aaaaaaaa aaaaaaaa" );
    assert( traps( "HEAPTRAP uaf-write" ) == 1 );
    /* 1024 wait in the ring: those past it left, looked at */
    assert( wine_nx_heap_traps.ring_frees == 1102 && wine_nx_heap_traps.ring_checked == 1102 - 1024 );

    /* A block queued twice (its header put back as in use between): the
     * second leaves the ring with a changed header and stays unfreed, so its
     * bit is not set twice. */
    x = lfh_alloc( h3, 0x50 );
    assert( game_free( h3, x ) );
    TYPE( x ) = 'u';
    assert( game_free( h3, x ) );
    begin();
    for (i = 0; i < 2100; i++) assert( RtlFreeHeap( h3, 0, alloc( h3, 0x30 ) ) );
    say( fmt( "HEAPTRAP uaf-write #2 heap %p block %p: its header changed in the ring (type 0x46 flags 0x81 ",
              h3, BLOCK( x ) ) );
    say( "); left unfreed; freed by tid 0038 " );
    say_not( "lfh-bit-already-free" );
    assert( traps( "HEAPTRAP uaf-write" ) == 1 );
    assert( heap_validate( h3 ) );

    /* The tail check: one byte past a block's data. */
    h4 = create( FLG_HEAP_ENABLE_TAIL_CHECK );
    x = alloc( h4, 20 );
    ((char *)x)[20] = 0;
    begin();
    assert( game_free( h4, x ) );
    say( fmt( "HEAPTRAP tail-overwritten #1 heap %p block %p size 0x", h4, BLOCK( x ) ) );
    say( " (asked 0x14): +0x14 ababab00 abababab abababab abababab; head " );
    say( fmt( "freed by %s (ret0 ", exe( called_from ) ) );
    x = alloc( h4, 20 );
    begin();
    assert( game_free( h4, x ) );
    say_not( "HEAPTRAP" );
    assert( wine_nx_heap_traps.tail_checked >= 2 );

    /* A free block's broken link, before it leaves its list to be handed out:
     * it is cut off with the rest of its list, the chain stays whole... */
    loop = alloc( create( 0 ), sizeof(*loop) );  /* a list of one, in the heap's memory */
    loop->next = loop->prev = loop;
    h5 = create( 0 );
    ptrs[0] = alloc( h5, 0x400 );
    ptrs[1] = alloc( h5, 0x400 );
    ptrs[2] = alloc( h5, 0x400 );
    assert( RtlFreeHeap( h5, 0, ptrs[1] ) );
    ((struct list **)ptrs[1])[0] = loop;
    begin();
    alloc( h5, 0x400 );
    say( fmt( "HEAPTRAP unlink #1 heap %p block %p type 0x46 flags 0x1 size 0x", h5, BLOCK( ptrs[1] ) ) );
    say( ": next does not point back; data " );
    say( "; in find_free_block" );
    assert( lists_whole( h5 ) && wine_nx_heap_traps.lists_cut == 1 );

    /* ...and before a free block merges with the one freed after it. */
    h6 = create( 0 );
    ptrs[0] = alloc( h6, 0x400 );
    ptrs[1] = alloc( h6, 0x400 );
    ptrs[2] = alloc( h6, 0x400 );
    assert( RtlFreeHeap( h6, 0, ptrs[0] ) );
    ((struct list **)ptrs[0])[1] = loop;
    begin();
    assert( RtlFreeHeap( h6, 0, ptrs[1] ) );
    say( fmt( "HEAPTRAP unlink #2 heap %p block %p type 0x46 flags 0x1 size 0x", h6, BLOCK( ptrs[0] ) ) );
    say( ": prev does not point back; data " );
    say( "; in heap_free_block" );
    assert( wine_nx_heap_traps.unlink_checked >= 2 );

    /* Used at random, with and without the flags: whole, and silent. */
    h7 = create( 0 );
    h8 = create( FLG_HEAP_ENABLE_TAIL_CHECK | FLG_HEAP_ENABLE_FREE_CHECK | FLG_HEAP_VALIDATE_PARAMETERS );
    begin();
    workload( h7, 1 );
    workload( h8, 2 );
    say_not( "HEAPTRAP" );
    say_not( ":err:" );
    assert( wine_nx_heap_traps.large_frees && wine_nx_heap_traps.list_frees );

    /* The runtime's line: the counts as they are, every trap that fired by
     * its name, the lines written -- each of them one __wine_dbg_write. */
    mark = logged;
    lines = traps( ":err:heap:" );
    assert( lines == wine_nx_heap_traps.lines && lines == dbg_writes );
    assert( heap_traps_format( &wine_nx_heap_traps, line, sizeof(line) ) == (int)strlen( line ) );
    if (!strstr( line, fmt( "[HEAPTRAP] frees=%u (large=%u ring=%u lfh=%u lists=%u) looked=%u game=%u+%u (first exe+%#x) "
                            "checked: ring=%u tail=%u lfh_free=%u lfh_take=%u unlink=%u; fired=%u",
                            wine_nx_heap_traps.frees, wine_nx_heap_traps.large_frees, wine_nx_heap_traps.ring_frees,
                            wine_nx_heap_traps.lfh_frees, wine_nx_heap_traps.list_frees, wine_nx_heap_traps.looked,
                            wine_nx_heap_traps.game_ret1, wine_nx_heap_traps.game_ret0, wine_nx_heap_traps.first_game - 1,
                            wine_nx_heap_traps.ring_checked, wine_nx_heap_traps.tail_checked,
                            wine_nx_heap_traps.lfh_free_checked, wine_nx_heap_traps.lfh_take_checked,
                            wine_nx_heap_traps.unlink_checked, 3 + 41 + 2 + 1 + 1 + 1 + 1 + 2 ) ) ||
        !strstr( line, fmt( " double-free=3 bad-pointer=41 uaf-write=2 tail=1 lfh-not-free=1 lfh-bit=1 lfh-foreign=1 "
                            "unlink=2; lines=%u; process heap flags=0x2; heap channel=0", lines ) ))
    {
        fprintf( stderr, "the [HEAPTRAP] line: %s\n", line );
        exit( 1 );
    }
    /* cut to the buffer, still a string, at its end and early on */
    i = strlen( line );
    assert( heap_traps_format( &wine_nx_heap_traps, line, i - 4 ) == i - 5 && strlen( line ) == (size_t)i - 5 );
    assert( heap_traps_format( &wine_nx_heap_traps, line, 40 ) == 39 && strlen( line ) == 39 );
    assert( !heap_traps_format( NULL, line, sizeof(line) ) );

    /* A free block's bad links are left alone. A merge with the block
     * after the one freed, whose header is two floats (0.6549, 1.0: a trace,
     * its flags say free) and whose links are NULL: the freed block stays
     * unfreed, where list_remove wrote to NULL + 8 under the heap's lock. */
    hu = create( 0 );
    ptrs[0] = alloc( hu, 0x400 );
    ptrs[1] = alloc( hu, 0x400 );
    ptrs[2] = alloc( hu, 0x400 );
    assert( RtlFreeHeap( hu, 0, ptrs[1] ) );
    words = (DWORD *)BLOCK( ptrs[1] );
    words[0] = 0x3f27a7a8;
    words[1] = 0x3f800000;
    ((void **)ptrs[1])[0] = ((void **)ptrs[1])[1] = NULL;
    count = wine_nx_heap_traps.leaked;
    begin();
    assert( RtlFreeHeap( hu, 0, ptrs[0] ) && !lock_depth );
    say( fmt( "heap %p block %p type 0x80 flags 0x3f size ", hu, BLOCK( ptrs[1] ) ) );
    say( ": not a free block; data -; in heap_free_block, left where it is\n" );
    assert( wine_nx_heap_traps.leaked == count + 1 );

    /* ...a back pointer out of its subheap (a header's PREV_FREE written
     * over): not followed */
    hu = create( 0 );
    ptrs[0] = alloc( hu, 0x400 );
    ptrs[1] = alloc( hu, 0x400 );
    ptrs[2] = alloc( hu, 0x400 );
    FLAGS( ptrs[1] ) |= 0x02;
    ((void **)BLOCK( ptrs[1] ))[-1] = (void *)0x40;
    begin();
    assert( RtlFreeHeap( hu, 0, ptrs[1] ) && !lock_depth );
    say( fmt( "block %p (the back pointer of %p): the free block before it is not in its subheap; "
              "in heap_free_block, left where it is\n", (void *)0x40, BLOCK( ptrs[1] ) ) );
    assert( wine_nx_heap_traps.leaked == count + 2 );

    /* ...and a search passing a free block too small for it, whose link on
     * is two floats 1.0: its list is cut short before it, once,
     * and the search goes on with the next list. A hundred more searches
     * that would have met it make no subheap of their own (
     * breaking off made one each time), and the chain is whole. */
    hu = create( 0 );
    ptrs[0] = alloc( hu, 0x400 );
    ptrs[1] = alloc( hu, 0x400 );
    ptrs[2] = alloc( hu, 0x400 );
    assert( RtlFreeHeap( hu, 0, ptrs[1] ) );
    ((void **)ptrs[1])[0] = (void *)(ULONG_PTR)0x3f8000003f800000ull;
    count = wine_nx_heap_traps.lists_cut;
    lines = list_count( &((struct heap *)hu)->subheap_list );
    begin();
    x = alloc( hu, 0x4e0 );
    say( fmt( "heap %p block %p type 0x46 flags 0x1 size 0x410 next 0x3f8000003f800000 prev ", hu, BLOCK( ptrs[1] ) ) );
    say( ": a link points nowhere; data " );
    say( "; in find_free_block, left where it is\n" );
    assert( wine_nx_heap_traps.lists_cut == count + 1 );
    for (i = 0; i < 100; i++) assert( alloc( hu, 0x4e0 ) );
    assert( list_count( &((struct heap *)hu)->subheap_list ) <= lines + 2 );
    assert( wine_nx_heap_traps.lists_cut == count + 1 && traps( "HEAPTRAP unlink" ) == 1 && lists_whole( hu ) );

    /* ...and a link of two u32 indices, 0000220c00002208 (one run): a
     * pointer's alignment and below 2^47, but above the highest user address
     * asked of the system once */
    hu = create( 0 );
    ptrs[0] = alloc( hu, 0x400 );
    ptrs[1] = alloc( hu, 0x400 );
    ptrs[2] = alloc( hu, 0x400 );
    assert( RtlFreeHeap( hu, 0, ptrs[1] ) );
    ((void **)ptrs[1])[0] = (void *)(ULONG_PTR)0x0000220c00002208ull;
    begin();
    x = alloc( hu, 0x4e0 );
    say( fmt( "block %p type 0x46 flags 0x1 size 0x410 next 0x220c00002208 prev ", BLOCK( ptrs[1] ) ) );
    say( ": a link points nowhere; data " );
    assert( lists_whole( hu ) && top_asked == 1 );

    /* HEAPTRAP owners: no table for a heap without the flags; one for the
     * process heap with them -- here a heap of the test's, as its process
     * heap (h1) has none. Used at random it stays whole and says nothing. */
    heap_owner_start( h7 );
    assert( !heap_owner_heap );
    ho = create( FLG_HEAP_ENABLE_TAIL_CHECK | FLG_HEAP_ENABLE_FREE_CHECK );
    heap_owner_start( ho );
    assert( heap_owner_heap == ho && heap_owners );
    begin();
    workload( ho, 3 );
    say_not( "HEAPTRAP" );
    assert( wine_nx_heap_traps.owners > 1000 );

    /* An array the game allocates on one thread and grows on another: said
     * as it grows, with where each came from (the game's return addresses,
     * its caller's among them). Then an overflow of it, at its free. */
    begin();
    x = game_alloc( ho, 0x50, 0x48 );
    site_from = called_from;
    count = wine_nx_heap_traps.frees;
    say_not( "HEAPTRAP" );
    y = game_realloc( ho, x, 0x78, 0xc4 );
    say( fmt( "00c4:err:heap:heap_owner_realloc HEAPTRAP owner cross #1 block %p (was %p): reallocated by 00c4, "
              "its last by 0048; alloc 0x50 by 0048 at #", BLOCK( y ), BLOCK( x ) ) );
    /* the game's first return address is in game_alloc, the next its caller's */
    say( fmt( "alloc 0x50 by 0048 at #%u from exe+", count ) );
    say( fmt( "<%s", exe( site_from ) ) );
    say( fmt( "; realloc 0x78 by 00c4 at #%u from exe+", count ) );
    say( fmt( "<%s", exe( called_from ) ) );
    say( "; in use, 2 threads\n" );
    size = block_get_size( (struct block *)BLOCK( y ) );
    memset( (char *)y + 0x78, 0x11, 4 );
    begin();
    assert( game_free( ho, y ) );
    say( fmt( "HEAPTRAP tail-overwritten #2 heap %p block %p", ho, BLOCK( y ) ) );
    say( fmt( "0038:err:heap:heap_owner_say HEAPTRAP owner of tail-overwritten #2 block %p: alloc 0x50 by 0048 at #",
              BLOCK( y ) ) );
    say( "; realloc 0x78 by 00c4 at #" );
    say( "; in use, 2 threads\n" );
    say( fmt( "HEAPTRAP owner after tail-overwritten #2 (+%#x) block %p: no record", (unsigned int)size,
              BLOCK( y ) + size ) );

    /* Two threads growing one array: the second reallocates the block the
     * first one's realloc moved and freed. Refused, with that block's record:
     * who allocated it, who moved it and freed it. */
    for (i = 0; i < 40; i++) alloc( ho, 0x30 );
    x = game_alloc( ho, 0x30, 0x48 );
    assert( FLAGS( x ) & 0x80 );
    y = game_realloc( ho, x, 0x200, 0x50 );
    assert( y && y != x );
    begin();
    assert( !game_realloc( ho, x, 0x300, 0x60 ) );
    say( "0060:err:heap:heap_trap_bad_block HEAPTRAP double-free #" );
    say( ": waiting in the ring (slot " );
    say( "first by tid 0050 " );
    say( fmt( "again: RtlReAllocateHeap by %s (ret0 ", exe( called_from ) ) );
    say( fmt( "0060:err:heap:heap_owner_say HEAPTRAP owner of double-free #" ) );
    say( fmt( " block %p: alloc 0x30 by 0048 at #", BLOCK( x ) ) );
    say( "; realloc 0x200 by 0050 at #" );
    say( "; freed 0x30 by 0050 at #" );
    say( "; freed, 2 threads\n" );

    /* An array of two indices (8 bytes) written past, over the free group
     * block after it: that block is kept back when it comes to be handed
     * out, and the array before it is named, its tail overwritten. */
    for (i = 0; i < 40; i++) alloc( ho, 0x8 );
    x = game_alloc( ho, 0x8, 0x48 );
    assert( FLAGS( x ) & 0x80 );
    size = block_get_size( (struct block *)BLOCK( x ) );
    words = x;
    for (i = 0; i < 24; i++) words[i] = i;
    begin();
    z = alloc( ho, 0x8 );
    say( fmt( "HEAPTRAP lfh-block-not-free #2 heap %p block %p", ho, BLOCK( x ) + size ) );
    say( fmt( "HEAPTRAP owner of lfh-block-not-free #2 block %p: no record", BLOCK( x ) + size ) );
    say( fmt( "HEAPTRAP owner before lfh-block-not-free #2 (%#x back, in use, its tail overwritten) block %p: "
              "alloc 0x8 by 0048 at #", (unsigned int)size, BLOCK( x ) ) );

    /* An overflow over a block in use as well (one run: tens of KB of
     * indices over a group): the nearest block overwritten is named, and
     * the farthest, where it began. */
    for (i = 0; i < 40; i++) alloc( ho, 0x18 );
    x = game_alloc( ho, 0x18, 0x48 );
    y = game_alloc( ho, 0x18, 0x50 );
    size = block_get_size( (struct block *)BLOCK( x ) );
    assert( (FLAGS( x ) & 0x80) && BLOCK( y ) == BLOCK( x ) + size );
    words = x;
    for (i = 0; i < (int)(2 * size / 4); i++) words[i] = 0x181a + i;
    begin();
    z = alloc( ho, 0x18 );
    say( fmt( "HEAPTRAP owner before lfh-block-not-free #3 (%#x back, in use, its tail overwritten) block %p: "
              "alloc 0x18 by 0050 at #", (unsigned int)size, BLOCK( y ) ) );
    say( fmt( "HEAPTRAP owner before lfh-block-not-free #3 (%#x back, the farthest in use, its tail overwritten) "
              "block %p: alloc 0x18 by 0048 at #", (unsigned int)(2 * size), BLOCK( x ) ) );

    /* A record whose size is not its block's (torn by another thread): the
     * tail it gives lies past the block the trap names, and is not read
     * */
    x = game_alloc( ho, 0x2a0, 0x48 );
    size = block_get_size( (struct block *)BLOCK( x ) );
    heap_owner_find( BLOCK( x ) )->alloc.size = 0xf0000;
    begin();
    heap_owner_before( BLOCK( x ) + size, "test", 1 );
    say( fmt( "HEAPTRAP owner before test #1 (%#x back, in use) block %p: alloc 0xf0000 by 0048 at #",
              (unsigned int)size, BLOCK( x ) ) );

    /* A block handed out while its record says it is in use. */
    x = game_alloc( ho, 0x60, 0x48 );
    begin();
    heap_owner_alloc( x, 0x60, __builtin_frame_address( 0 ) );
    say( fmt( "HEAPTRAP owner again #1 (handed out while its record says in use) block %p: alloc 0x60 by 0048 at #",
              BLOCK( x ) ) );
    assert( wine_nx_heap_traps.owners_again == 1 );

    /* Two arrays grown at one site by two threads, after a third allocated
     * them: the most threads reallocating at one site, and the most
     * reallocations by another thread than the array's last. */
    for (i = 0; i < 2; i++) arrays[i] = game_alloc( ho, 0x30, 0x48 );
    begin();
    for (i = 0; i < 2; i++)
    {
        arrays[i] = game_realloc( ho, arrays[i], 0x38, 0x74 + 4 * i );
        site_from = called_from;
    }
    say( "HEAPTRAP owner cross #3 block " );
    say( ": reallocated by 0074, its last by 0048; alloc 0x30 by 0048 at #" );
    say( ": reallocated by 0078, its last by 0048; alloc 0x30 by 0048 at #" );
    assert( wine_nx_heap_traps.cross == 4 && wine_nx_heap_traps.threads_most == 2 &&
            wine_nx_heap_traps.cross_most == 2 );

    /* HEAPTRAP xmm6 through RtlReAllocateHeap: the game's realloc that does
     * not grow, or asks past 256 MB, is looked at; one that grows is not.
     * The host has no entry thunk: counted, not said (said once above). */
    {
        unsigned int seen = wine_nx_heap_traps.xmm6_seen, said = wine_nx_heap_traps.lines;

        x = game_alloc( h1, 0x50, 0x38 );
        x = game_realloc( h1, x, 0x50, 0x38 );
        assert( x && wine_nx_heap_traps.xmm6_seen == seen + 1 );
        x = game_realloc( h1, x, 0x20, 0x38 );
        assert( x && wine_nx_heap_traps.xmm6_seen == seen + 2 );
        x = game_realloc( h1, x, 0x78, 0x38 );
        assert( x && wine_nx_heap_traps.xmm6_seen == seen + 2 );
        assert( !game_realloc( h1, x, ~(SIZE_T)0 - 0x10, 0x38 ) && wine_nx_heap_traps.xmm6_seen == seen + 3 );
        /* ...and through RtlAllocateHeap (a run: the game's reserve asked
         * 6.6 GB that way): past 256 MB is looked at, granted or not */
        assert( !game_alloc( h1, ~(SIZE_T)0 - 0x10, 0x38 ) && wine_nx_heap_traps.xmm6_seen == seen + 4 );
        assert( wine_nx_heap_traps.lines == said && wine_nx_heap_traps.xmm6_framed == 12 );
        assert( game_free( h1, x ) );
    }

    /* The runtime's line says them. */
    assert( heap_traps_format( &wine_nx_heap_traps, line, sizeof(line) ) == (int)strlen( line ) );
    if (!strstr( line, fmt( "; left alone: leaked=%u lists_cut=%u; owners=%u (lost=0 again=1 sites=%u); "
                            "cross-thread reallocs=4, most 2 at exe+", wine_nx_heap_traps.leaked,
                            wine_nx_heap_traps.lists_cut, wine_nx_heap_traps.owners, wine_nx_heap_traps.sites ) ) ||
        !strstr( strstr( line, "cross-thread reallocs=" ), fmt( "<%s", exe( site_from ) ) ) ||
        !strstr( strstr( line, "; most threads reallocating at one site 2 at exe+" ), fmt( "<%s", exe( site_from ) ) ))
    {
        fprintf( stderr, "the [HEAPTRAP] line: %s\n", line );
        exit( 1 );
    }
    if (!strstr( line, fmt( "; xmm6: seen=%u framed=12 sites=2", wine_nx_heap_traps.xmm6_seen ) ))
    {
        fprintf( stderr, "the [HEAPTRAP] line: %s\n", line );
        exit( 1 );
    }
    /* an ntdll.dll of version 2 has no xmm6 counts */
    wine_nx_heap_traps.version = 2;
    assert( heap_traps_format( &wine_nx_heap_traps, line, sizeof(line) ) == (int)strlen( line ) );
    assert( strstr( line, "owners=" ) && !strstr( line, "xmm6" ) );
    /* an ntdll.dll of version 1 is said as before */
    wine_nx_heap_traps.version = 1;
    assert( heap_traps_format( &wine_nx_heap_traps, line, sizeof(line) ) == (int)strlen( line ) );
    assert( !strstr( line, "owners=" ) && strstr( line, "; heap channel=0" ) );
    wine_nx_heap_traps.version = HEAP_TRAPS_VERSION;

    assert( !RtlDestroyHeap( h3 ) && !RtlDestroyHeap( h8 ) && !lock_depth );
    if (getenv( "HEAP_TRAPS_LOG" )) fputs( logged, stdout );
    puts( "heap traps: frame walk, self-test, armed at the 4096th free, counts and the [HEAPTRAP] line, "
          "lines with the heap channel off, double free (free, in the ring, two owners), bad pointer, "
          "line limit, LFH (not free, foreign group, bit free), ring exit (written, header), tail, unlink, "
          "random use, HEAPTRAP xmm6 passed" );
    return 0;
}
'''


def build_source(text, traps_header=header):
    # A string's address is no constant initializer for the host's compiler.
    text = text.replace('(DWORD_PTR)(__FILE__ ": main process heap section")', '0')
    return fixture.replace('TRAPS_COUNTS_H', traps_header).replace('REGION', text)


# Each mutant takes one trap away (or one guard of it), and the test must
# fail without it.
mutants = [
    ('a bad free is not said', 'if (err && api) heap_trap_bad_block( heap, flags, block, err, fp, api );',
     'if (0) heap_trap_bad_block( heap, flags, block, err, fp, api );'),
    ('the first freer is not looked for in the ring', 'if (heap->pending_free[i] == block) break;', 'if (0) break;'),
    ('who freed is not kept beside the ring', '    heap_trap_ring( heap )[heap->pending_pos] = info;\n', ''),
    ('a block out of the ring is not looked at',
     '    if (tmp && !heap_trap_ring_exit( heap, flags, tmp, &old )) return NULL;\n', ''),
    ('a write in the ring is not seen', 'if (data[i] == BLOCK_FILL_FREE) continue;', 'continue;'),
    ('a changed header in the ring is freed again',
     "            }\n        }\n        return FALSE;\n    }\n    if (!(flags & HEAP_FREE_CHECKING_ENABLED)) return TRUE;",
     "            }\n        }\n        return TRUE;\n    }\n    if (!(flags & HEAP_FREE_CHECKING_ENABLED)) return TRUE;"),
    ('the tail is not looked at', '    heap_trap_tail( heap, flags, block, fp );\n', ''),
    ('a group block not free is handed out',
     '        if (!heap_trap_lfh_take( heap, block, block_size, fp )) return STATUS_UNSUCCESSFUL;\n', ''),
    ("another heap's group is taken",
     "    else if (block_get_subheap( heap, group_block )->user_value != heap) why = \"its group is another heap's\";\n",
     ''),
    ('a free bit is set again', 'if (!why && !((bits = ReadNoFence( &group->free_bits )) & (1 << index))) return TRUE;',
     'if (!why) return TRUE;'),
    ('a refused group block goes to the lists',
     'heap_free_block_lfh( heap, heap_flags, block, fp )) == STATUS_INVALID_PARAMETER)',
     'heap_free_block_lfh( heap, heap_flags, block, fp )) == STATUS_NO_MEMORY)'),
    ('a broken link is not seen before a block is handed out',
     '            if (!heap_trap_unlink( heap, entry, NULL, __func__ ))\n            {',
     '            if (0)\n            {'),
    ('a broken link is not seen before a merge', '(before && !heap_trap_unlink( heap, before, block, __func__ ))',
     '(0)'),
    ('every line is said', 'return count <= 16 || !(count & (count - 1)) ? count : 0;', 'return count;'),
    ('the frame walk reads below its frame', 'next <= frame || ', ''),
    ('the frame walk reads past the stack', 'next <= frame || !heap_trap_frame_ok( next, low, high )', 'next <= frame'),
    ('no self-test line',
     'if (!__sync_bool_compare_and_swap( &wine_nx_heap_traps.first_game, 0, (unsigned int)offset + 1 )) return;',
     'return;'),
    # the lines whatever the heap channel says,
    # and the counts the runtime's [HEAPTRAP] line is made of
    ('a line asks the heap channel', '    __wine_dbg_write( buffer, len );\n', '    ERR( "%s", buffer );\n'),
    ('frees not counted', '    __atomic_store_n( &wine_nx_heap_traps.frees, nth, __ATOMIC_RELAXED );\n', ''),
    ('armed at the first free again', 'if (nth == HEAP_TRAP_ARMED_AT || nth == 1 << 20)', 'if (nth == 1 || nth == 1 << 20)'),
    ('a ring exit not counted', '    HEAP_TRAP_COUNT_UP( ring_checked );\n', ''),
    ('a group block taken not counted', '    HEAP_TRAP_COUNT_UP( lfh_take_checked );\n', ''),
    ('a large free not counted', '        HEAP_TRAP_COUNT_UP( large_frees );\n', ''),
    ('a line not counted', '    __atomic_add_fetch( &wine_nx_heap_traps.lines, 1, __ATOMIC_RELAXED );\n', ''),
    # bad links left alone (earlier runs hung or failed through them)
    ('a bad neighbour is unlinked all the same', '        HEAP_TRAP_COUNT_UP( leaked );\n        return STATUS_SUCCESS;\n',
     '        HEAP_TRAP_COUNT_UP( leaked );\n'),
    ('a back pointer out of its subheap is followed', '    outside = end && (', '    outside = 0 && ('),
    ('a search follows a link it cannot', '        if (!heap_trap_entry_ok( entry ))\n', '        if (0)\n'),
    #
    ('a link is bounded by 2^47, not the highest user address', 'addr <= heap_trap_user_top();', '!(addr >> 47);'),
    ('a bad link passed breaks the search off',
     '            heap_trap_unlink( heap, entry, NULL, __func__ );\n            ptr = heap_trap_cut( heap, head, last );\n'
     '            continue;\n',
     '            heap_trap_unlink( heap, entry, NULL, __func__ );\n            HEAP_TRAP_COUNT_UP( lists_cut );\n'
     '            break;\n'),
    ('a bad entry to take breaks the search off',
     '            {\n                ptr = heap_trap_cut( heap, head, last );\n                continue;\n            }\n',
     '            {\n                break;\n            }\n'),
    ('the cut leaves the next list pointing back at the bad entry', '    next->entry.prev = &last->entry;\n', ''),
    ('a tail past the block the trap names is read', ' ||\n        (const char *)tail + BLOCK_ALIGN > limit)', ')'),
    ('a link to nowhere is taken for one', '    ULONG_PTR addr = (ULONG_PTR)link;\n', '    ULONG_PTR addr = (ULONG_PTR)link;\n    return 1;\n'),
    # ...and HEAPTRAP owners: who allocated, grew and freed a block
    ('owners without the heap flags',
     '    if (heap_owner_heap || !(heap->flags & (HEAP_TAIL_CHECKING_ENABLED | HEAP_FREE_CHECKING_ENABLED))) return;',
     '    if (heap_owner_heap) return;'),
    ('no record at an allocation', '    if (!status && heap == heap_owner_heap) heap_owner_alloc( ptr, size, fp );\n', ''),
    ('the stack walk stops at the first return address', '        at[n++] = heap_trap_exe_offset( value ) + 1;\n',
     '        break;\n'),
    ('a moved array leaves its record behind', '            owner->alloc = from->alloc;\n', ''),
    ('the moved block keeps no realloc',
     '    if (from && from != owner && !(from->flags & HEAP_OWNER_FREED)) heap_owner_append( from, &event );\n', ''),
    ('a free is not in the record', '    if (heap == heap_owner_heap) heap_owner_free( block, fp );\n', ''),
    ('a realloc by another thread is not said', '    if (count > 16 && (count & (count - 1))) return;\n    copy = *owner;',
     '    return;\n    copy = *owner;'),
    ('a tail overwritten names no owner',
     '    snprintf( context, sizeof(context), "of tail-overwritten #%u", count );\n    heap_owner_say( block, context );\n',
     ''),
    ('a second free names no owner',
     '    snprintf( context, sizeof(context), "of double-free #%u", count );\n    heap_owner_say( block, context );\n', ''),
    ('a group block not free names none before it', '    heap_owner_before( block, "lfh-block-not-free", count );\n', ''),
    ('the tail of a block before is not looked at',
     'for (i = 0; i < BLOCK_ALIGN; i++) if (tail[i] != BLOCK_FILL_TAIL) return "in use, its tail overwritten";',
     'for (i = 0; i < BLOCK_ALIGN; i++) if (0) return "in use, its tail overwritten";'),
    ('where a long overflow began is not said', '            {\n                farthest = at;\n                continue;\n',
     '            {\n                continue;\n'),
    ('a block handed out again is not said', '        if (count <= 16 || !(count & (count - 1)))\n        {\n'
     '            snprintf( context, sizeof(context), "again #%u', '        if (0)\n        {\n'
     '            snprintf( context, sizeof(context), "again #%u'),
    ('the site with the most threads is not kept', '            wine_nx_heap_traps.threads_most = threads;\n', ''),
    ('a frame record near the end wraps the bound',
     'frame >= low && frame < high &&\n           (ULONG_PTR)(high - frame) >= 2 * sizeof(void *);',
     'frame >= low && frame + 2 * sizeof(void *) <= high;'),
    ('a cross-thread realloc is not counted at its site','    if (!cross) return;\n    crossed =', '    return;\n    crossed ='),
    # HEAPTRAP xmm6
    ('the realloc does not look at xmm6',
     '    if (size <= old_size || size > HEAP_TRAP_XMM6_HUGE) heap_trap_xmm6( fp, ptr, old_size, size );\n', ''),
    ('an allocation past 256 MB does not look at xmm6',
     '    if (size > HEAP_TRAP_XMM6_HUGE) heap_trap_xmm6( fp, NULL, 0, size );\n', ''),
    ('a realloc that shrinks is not looked at', 'if (size <= old_size || size > HEAP_TRAP_XMM6_HUGE)',
     'if (size == old_size || size > HEAP_TRAP_XMM6_HUGE)'),
    ('a realloc past 256 MB is not looked at', '    const char *kind = size > HEAP_TRAP_XMM6_HUGE ? "past 256 MB" : "no growth";',
     '    const char *kind = size > HEAP_TRAP_XMM6_HUGE ? "past 256 MB" : "no growth";\n'
     '    if (size > HEAP_TRAP_XMM6_HUGE) return;'),
    ('a caller not the game\'s taken', '        heap_trap_exe_offset( ((const void * const *)thunk)[1] ) < 0)\n        return;',
     '        0)\n        return;'),
    ('any return address taken for a thunk\'s', 'ret[-1] != 0xd63f0120 /* blr x9 */) return FALSE;',
     '0) return FALSE;'),
    ('a thunk without its prologue', 'if (!memcmp( ret - k - ARRAY_SIZE(prologue), prologue, sizeof(prologue) )) return TRUE;',
     'return TRUE;'),
    ('no moves between the prologue and the call', 'for (k = 1; k <= 4; k++)', 'for (k = 1; k <= 1; k++)'),
    ('q6 read off its place', '#define HEAP_TRAP_THUNK_Q6    0xa0', '#define HEAP_TRAP_THUNK_Q6    0x90'),
    ('saved registers below the stack read', '        (ULONG_PTR)(thunk - low) < HEAP_TRAP_THUNK_Q6)', '        0)'),
    ('no thunk said every time', '        if (!__sync_bool_compare_and_swap( &heap_trap_xmm6_blind, 0, 1 )) return;\n', ''),
    ('every xmm6 line said', '        return count <= 4 || !(count & (count - 1)) ? count : 0;', '        return count;'),
    ('one count for every site', '    for (i = 0; site && i < HEAP_TRAP_XMM6_SITES; i++)', '    for (i = 0; 0 && i < HEAP_TRAP_XMM6_SITES; i++)'),
    ('the site is the realloc\'s own', 'heap_trap_xmm6_said( at[1] ? at[1] : at[0] )', 'heap_trap_xmm6_said( at[0] )'),
    ('FEX\'s state read off its place', '#define HEAP_TRAP_FEX_XMM6    0x220', '#define HEAP_TRAP_FEX_XMM6    0x230'),
    ('FEX\'s state read unaligned', 'if (((ULONG_PTR)frame % 64) || (ULONG_PTR)', 'if ((ULONG_PTR)'),
    ('Box64\'s thread read as FEX\'s state (no thread in [1] asked for)',
     '!(frame = area->EmulatorData[0]) || !(thread = area->EmulatorData[1])) return NULL;',
     '!(frame = area->EmulatorData[0])) return NULL;\n'
     '    if (!(thread = area->EmulatorData[1])) return (const ULONG64 *)(frame + HEAP_TRAP_FEX_XMM6);'),
    ('FEX\'s back pointer not compared',
     '    if (*(const char * const *)(frame + HEAP_TRAP_FEX_THREAD) != thread &&\n'
     '        *(const char * const *)(frame + HEAP_TRAP_FEX_THREAD_2609) != thread) return NULL;\n', ''),
    ('FEX-2609\'s back pointer alone', '    if (*(const char * const *)(frame + HEAP_TRAP_FEX_THREAD) != thread &&\n'
     '        *(const char', '    if (*(const char'),
    ('FEX-2611\'s back pointer alone', ' != thread &&\n        *(const char * const *)(frame + HEAP_TRAP_FEX_THREAD_2609) != thread)',
     ' != thread)'),
    ('FEX\'s back pointer read off its place', '#define HEAP_TRAP_FEX_THREAD  0x528', '#define HEAP_TRAP_FEX_THREAD  0x530'),
    ('FEX-2609\'s back pointer read off its place', '#define HEAP_TRAP_FEX_THREAD_2609 0x5e0', '#define HEAP_TRAP_FEX_THREAD_2609 0x5e8'),
    ('a frame far from its thread taken', ' || (ULONG_PTR)(frame - thread) >= HEAP_TRAP_FEX_SPAN) return NULL;',
     ') return NULL;'),
    ('the double loses its exponent', '    if (e10) snprintf( end, size - (end - buffer), "e%d", e10 );', ''),
    ('a framed realloc not counted', '    __atomic_add_fetch( &wine_nx_heap_traps.xmm6_framed, 1, __ATOMIC_RELAXED );\n', ''),
    # HEAPTRAP xmm6 cure: a sensor, never a hand in the game's frame
    ('the cure writes 1.5 back', '    said = __atomic_add_fetch( &counts[site], 1, __ATOMIC_RELAXED );\n',
     '    ((ULONG64 *)q)[reg < 8 ? 2 * (reg - 6) : 4 + 2 * (reg - 8)] = HEAP_TRAP_ONE_AND_HALF;\n'
     '    said = __atomic_add_fetch( &counts[site], 1, __ATOMIC_RELAXED );\n'),
    ('the cure takes any call for a site', '            if (at[k] == sites[i].ret + 1) return i;', '            return i;'),
    ('the cure reads the high half', '    return reg < 8 ? q[2 * (reg - 6)] : q[4 + 2 * (reg - 8)];',
     '    return reg < 8 ? q[2 * (reg - 6)] : q[5 + 2 * (reg - 8)];'),
    ('the cure without the entry thunk below',
     '        !heap_trap_entry_thunk( ((const DWORD * const *)frame)[1] ) || (ULONG_PTR)(thunk - low) < HEAP_TRAP_THUNK_Q6)',
     '        (ULONG_PTR)(thunk - low) < HEAP_TRAP_THUNK_Q6)'),
    ('the cure says every line', '    if (said > 4 && (said & (said - 1))) return;\n', ''),
    ('the cure says 1.5 lost where it is not', '    if ((bits = heap_trap_cure_low( q, reg )) == HEAP_TRAP_ONE_AND_HALF) return;\n',
     '    bits = heap_trap_cure_low( q, reg );\n'),
]

# ...and of the runtime's line (unix/horizon_heap_traps.h)
header_mutants = [
    ('the line says the lookups for the frees',
     '__atomic_load_n( &traps->frees, __ATOMIC_RELAXED ),', '__atomic_load_n( &traps->looked, __ATOMIC_RELAXED ),'),
    ('the line leaves out the traps that fired', '        if (count) len += snprintf(', '        if (0) len += snprintf('),
    ('the line runs past its buffer', '    return (unsigned int)len >= size ? (int)size - 1 : len;', '    return len;'),
    ('the line leaves out the owners', 'traps->version < 2) return', 'traps->version < 4) return'),
    ('a version 1 ntdll.dll is said with counts it has not', 'if ((unsigned int)len >= size || traps->version < 2)',
     'if ((unsigned int)len >= size)'),
    ('a site is said from its last return address', '"%sexe+%#x", i ? "<" : "", site[i] - 1', '"%sexe+%#x", i ? "<" : "", site[0] - 1'),
    ('the line leaves out xmm6', '    len += snprintf( line + len, size - len, "; xmm6: seen=%u framed=%u sites=%u",',
     '    if (0) len += snprintf( line + len, size - len, "; xmm6: seen=%u framed=%u sites=%u",'),
    ('a version 2 ntdll.dll is said with xmm6 counts', '|| traps->version < 3) return', ') return'),
]



def fex_state_offset(source, variable, thread_define):
    """HEAP_TRAP_FEX_XMM6 against FEX's CoreState.h: State.xmm[6] in the SSE
    layout of a host without SVE256, State first in CpuStateFrame, the frame
    aligned to 64 (heap.c checks that before it reads); the frame's back
    pointer at thread_define."""
    if not (source / 'FEXCore/include/FEXCore/Core/CoreState.h').exists():
        print(f'FEX state offset ({thread_define}): skipped, no FEX source at {source} (set {variable})')
        return
    offset = re.search(r'#define HEAP_TRAP_FEX_XMM6 +(0x[0-9a-f]+)', heap).group(1)
    thread = re.search(r'#define ' + thread_define + r' +(0x[0-9a-f]+)', heap).group(1)
    span = re.search(r'#define HEAP_TRAP_FEX_SPAN +(0x[0-9a-f]+)', heap).group(1)
    # FEX's CPU area: the frame in [0], its thread in [1] (ARM64EC/Module.cpp);
    # the frame the thread's own, pointing back to it (Core.cpp, CreateThread).
    module = (source / 'Source/Windows/ARM64EC/Module.cpp').read_text()
    core = (source / 'FEXCore/Source/Interface/Core/Core.cpp').read_text()
    its = (source / 'FEXCore/include/FEXCore/Debug/InternalThreadState.h').read_text()
    if ('CpuStateFrame*&>(Area->EmulatorData[0])' not in module or
            'InternalThreadState*&>(Area->EmulatorData[1])' not in module or
            'Thread->CurrentFrame->Thread = Thread;' not in core or
            'CpuStateFrame* const CurrentFrame = &BaseFrameState;' not in its):
        sys.exit('FAIL: FEX keeps its thread in the CPU area otherwise than heap_trap_fex_xmm6 reads it')
    program = '#include <cstddef>\n#include <FEXCore/Core/CoreState.h>\n' \
        '#include <FEXCore/Debug/InternalThreadState.h>\n' \
        'using FEXCore::Core::CpuStateFrame;\n' \
        f'static_assert(offsetof(CpuStateFrame, State.xmm.sse.data[6]) == {offset}, "State.xmm[6]");\n' \
        'static_assert(offsetof(CpuStateFrame, State) == 0 && alignof(CpuStateFrame) == 64, "the frame");\n' \
        f'static_assert(offsetof(CpuStateFrame, Thread) == {thread}, "the frame\'s back pointer");\n' \
        'static_assert(offsetof(FEXCore::Core::InternalThreadState, BaseFrameState) + sizeof(CpuStateFrame) <= ' \
        f'{span}, "the frame inside its thread");\n' \
        'int main() { return 0; }\n'
    with tempfile.TemporaryDirectory() as temp:
        unit = Path(temp) / 'state.cpp'
        unit.write_text(program)
        built = subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-fsyntax-only', '-DFMT_HEADER_ONLY',
                                f'-I{source / "FEXCore/include"}', f'-I{source / "FEXHeaderUtils"}',
                                f'-I{source / "External/fmt/include"}', str(unit)], capture_output=True, text=True)
    if built.returncode:
        sys.exit('FAIL: HEAP_TRAP_FEX_XMM6 is not State.xmm[6] in FEX\'s CpuStateFrame:\n' + built.stderr[-1500:])
    print(f'FEX state offset: State.xmm.sse.data[6] at {offset}, Thread at {thread} ({thread_define}) in '
          f'CpuStateFrame, the frame within {span} of its InternalThreadState ({source})')


fex_state_offset(Path(os.environ.get('WINE_NX_FEX_DIR', root / 'horizon-wine/toolchains/fex-2611-fork')),
                 'WINE_NX_FEX_DIR', 'HEAP_TRAP_FEX_THREAD')
fex_state_offset(Path(os.environ.get('WINE_NX_FEX_2609_DIR', root / 'horizon-wine/toolchains/fex-2609')),
                 'WINE_NX_FEX_2609_DIR', 'HEAP_TRAP_FEX_THREAD_2609')
compiler = os.environ.get('CC', 'clang')
with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)

    def run(source, name):
        c = temp / f'{name}.c'
        c.write_text(source)
        exe = temp / name
        built = subprocess.run([compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                                '-Wno-unused-parameter', '-Wno-sign-compare', '-Wno-unused-but-set-variable',
                                '-Wno-missing-field-initializers', '-Wno-unused-variable',
                                '-DWINE_UNIX_LIB', '-D__WINESRC__', f'-I{root / "include"}', '-O1', '-g', '-fno-omit-frame-pointer',
                                '-fsanitize=address,undefined', '-fno-sanitize=alignment', '-fno-sanitize-recover=all',
                                str(c), '-o', str(exe)], capture_output=True, text=True)
        if built.returncode:
            return 'build', built.stderr
        env = dict(os.environ, ASAN_OPTIONS='detect_stack_use_after_return=0:detect_leaks=0')
        ran = subprocess.run([str(exe)], capture_output=True, text=True, env=env, timeout=300)
        return ran.returncode, ran.stdout + ran.stderr

    rc, out = run(build_source(region), 'heap_traps')
    print(out.strip()[-3000:])
    if rc != 0:
        sys.exit(f'FAIL: the heap traps test does not pass ({rc})')
    caught = 0
    # Mutants build and run side by side, each its own files; read back in order.
    pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))
    for what, old, new in mutants:
        assert region.count(old) == 1, f'mutant "{what}": {old!r} is not in heap.c once'
    for what, old, new in header_mutants:
        assert header.count(old) == 1, f'mutant "{what}": {old!r} is not in horizon_heap_traps.h once'
    runs = [pool.submit(run, build_source(region.replace(old, new)), f'mutant{i}')
            for i, (what, old, new) in enumerate(mutants)]
    header_runs = [pool.submit(run, build_source(region, header.replace(old, new)), f'header_mutant{i}')
                   for i, (what, old, new) in enumerate(header_mutants)]
    for i, (what, old, new) in enumerate(mutants):
        rc, out = runs[i].result()
        if rc == 'build':
            sys.exit(f'FAIL: mutant "{what}" does not build:\n{out}')
        if rc == 0:
            print(f'MISSED: mutant "{what}" passes the test')
        else:
            caught += 1
            why = next((line for line in out.splitlines() if 'missing in the log' in line or 'should not be' in line
                        or 'Assertion' in line or 'ERROR: AddressSanitizer' in line or 'runtime error' in line),
                       f'exit {rc}')
            print(f'caught: {what} -- {why.strip()[:150]}')
    for i, (what, old, new) in enumerate(header_mutants):
        rc, out = header_runs[i].result()
        if rc == 'build':
            sys.exit(f'FAIL: mutant "{what}" does not build:\n{out}')
        if rc == 0:
            print(f'MISSED: mutant "{what}" passes the test')
        else:
            caught += 1
            why = next((line for line in out.splitlines() if 'missing in the log' in line or 'should not be' in line
                        or 'Assertion' in line or 'ERROR: AddressSanitizer' in line or 'runtime error' in line
                        or '[HEAPTRAP] line' in line), f'exit {rc}')
            print(f'caught: {what} -- {why.strip()[:150]}')
    print(f'mutants caught: {caught} of {len(mutants) + len(header_mutants)}')
    pool.shutdown()
    if caught != len(mutants) + len(header_mutants):
        sys.exit('FAIL: a mutant passed')
print('PASS heap traps')
