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

Then each of a few mutants of that code must fail the same test."""
from pathlib import Path
import os
import subprocess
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
for name in ('static struct block *find_free_block', 'static NTSTATUS heap_free_block(',
             'static NTSTATUS heap_resize_block('):
    body = function(region, name)
    assert body.count('list_remove( &entry->entry );') == body.count('heap_trap_unlink( heap, entry, ') > 0, name
    for at in range(body.count('list_remove( &entry->entry );')):
        cut = body.split('list_remove( &entry->entry );')[at]
        assert cut.rstrip().endswith('__func__ );'), f'{name}: a list_remove without heap_trap_unlink before it'
assert region.count('unsafe_block_from_ptr( heap, heap_flags, ptr, __builtin_frame_address( 0 ), __func__ )') == 1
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

NTSTATUS WINAPI NtAllocateVirtualMemory( HANDLE process, PVOID *ret, ULONG_PTR zero_bits, SIZE_T *size_ptr,
                                         ULONG type, ULONG protect )
{
    size_t size;
    char *raw;

    if (*ret) return STATUS_SUCCESS;  /* a commit in a region reserved already */
    size = (*size_ptr + 0xffff) & ~(size_t)0xffff;
    raw = mmap( NULL, size + 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0 );
    assert( raw != MAP_FAILED && region_count < 8192 );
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

REGION

NTSTATUS WINAPI RtlSetHeapInformation( HANDLE handle, HEAP_INFORMATION_CLASS info_class, void *info, SIZE_T size )
{
    ((struct heap *)handle)->compat_info = *(ULONG *)info;
    return STATUS_SUCCESS;
}

/* The game's code: frees that the traps tell apart by where they come from. */
extern char __executable_start[], __etext[];
static const void *called_from;
static volatile BOOLEAN freed_result;
static __attribute__((noinline)) BOOLEAN game_free( HANDLE heap, void *ptr )
{
    called_from = __builtin_return_address( 0 );
    freed_result = RtlFreeHeap( heap, 0, ptr );
    return freed_result;
}
static __attribute__((noinline)) BOOLEAN game_free_again( HANDLE heap, void *ptr )
{
    called_from = __builtin_return_address( 0 );
    freed_result = RtlFreeHeap( heap, 0, ptr );
    return freed_result;
}
static const char *exe( const void *addr )
{
    static char buffer[4][32];
    static unsigned int next;
    char *out = buffer[next++ % 4];

    snprintf( out, 32, "exe+%#x", (unsigned int)((const char *)addr - __executable_start) );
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

int main( void )
{
    static struct list loop = { &loop, &loop };
    void *frames[8], *ptrs[4], *x, *y, *z;
    const void *ret0, *ret1, *first_from;
    HANDLE h0, h1, h2, h3, h4, h5, h6, h7, h8;
    char line[512];
    unsigned int lines;
    DWORD *words;
    int i;

    test_teb.Peb = &test_peb;
    test_teb.ClientId.UniqueThread = (HANDLE)0x38;
    test_teb.Tib.StackBase = (char *)__builtin_frame_address( 0 ) + 2 * sizeof(void *);
    test_teb.DeallocationStack = (char *)__builtin_frame_address( 0 ) - (8 << 20);
    test_peb.ImageBaseAddress = (HMODULE)__executable_start;
    test_nt.OptionalHeader.SizeOfImage = __etext - __executable_start;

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
    assert( wine_nx_heap_traps.first_game == (unsigned int)((const char *)called_from - __executable_start) + 1 );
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

    /* A free block's broken link, before it leaves its list to be handed out... */
    h5 = create( 0 );
    ptrs[0] = alloc( h5, 0x400 );
    ptrs[1] = alloc( h5, 0x400 );
    ptrs[2] = alloc( h5, 0x400 );
    assert( RtlFreeHeap( h5, 0, ptrs[1] ) );
    ((struct list **)ptrs[1])[0] = &loop;
    begin();
    alloc( h5, 0x400 );
    say( fmt( "HEAPTRAP unlink #1 heap %p block %p type 0x46 flags 0x1 size 0x", h5, BLOCK( ptrs[1] ) ) );
    say( ": next does not point back; data " );
    say( "; in find_free_block" );

    /* ...and before a free block merges with the one freed after it. */
    h6 = create( 0 );
    ptrs[0] = alloc( h6, 0x400 );
    ptrs[1] = alloc( h6, 0x400 );
    ptrs[2] = alloc( h6, 0x400 );
    assert( RtlFreeHeap( h6, 0, ptrs[0] ) );
    ((struct list **)ptrs[0])[1] = &loop;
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

    assert( !RtlDestroyHeap( h3 ) && !RtlDestroyHeap( h8 ) && !lock_depth );
    if (getenv( "HEAP_TRAPS_LOG" )) fputs( logged, stdout );
    puts( "heap traps: frame walk, self-test, armed at the 4096th free, counts and the [HEAPTRAP] line, "
          "lines with the heap channel off, double free (free, in the ring, two owners), bad pointer, "
          "line limit, LFH (not free, foreign group, bit free), ring exit (written, header), tail, unlink, "
          "random use passed" );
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
     "                 heap_trap_data( info->head, head, sizeof(head) ) );\n        return FALSE;",
     "                 heap_trap_data( info->head, head, sizeof(head) ) );\n        return TRUE;"),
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
     '            heap_trap_unlink( heap, entry, NULL, __func__ );\n            list_remove', '            list_remove'),
    ('a broken link is not seen before a merge', '        heap_trap_unlink( heap, entry, block, __func__ );\n', ''),
    ('every line is said', 'return count <= 16 || !(count & (count - 1)) ? count : 0;', 'return count;'),
    ('the frame walk reads below its frame', 'next <= frame || ', ''),
    ('the frame walk reads past the stack', 'next + 2 * sizeof(void *) > high', '0'),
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
]

# ...and of the runtime's line (unix/horizon_heap_traps.h)
header_mutants = [
    ('the line says the lookups for the frees',
     '__atomic_load_n( &traps->frees, __ATOMIC_RELAXED ),', '__atomic_load_n( &traps->looked, __ATOMIC_RELAXED ),'),
    ('the line leaves out the traps that fired', '        if (count) len += snprintf(', '        if (0) len += snprintf('),
    ('the line runs past its buffer', '    return (unsigned int)len >= size ? (int)size - 1 : len;', '    return len;'),
]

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
                                '-DWINE_UNIX_LIB', f'-I{root / "include"}', '-O1', '-g', '-fno-omit-frame-pointer',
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
    for i, (what, old, new) in enumerate(mutants):
        assert region.count(old) == 1, f'mutant "{what}": {old!r} is not in heap.c once'
        rc, out = run(build_source(region.replace(old, new)), f'mutant{i}')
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
        assert header.count(old) == 1, f'mutant "{what}": {old!r} is not in horizon_heap_traps.h once'
        rc, out = run(build_source(region, header.replace(old, new)), f'header_mutant{i}')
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
    if caught != len(mutants) + len(header_mutants):
        sys.exit('FAIL: a mutant passed')
print('PASS heap traps')
