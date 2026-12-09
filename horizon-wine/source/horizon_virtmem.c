#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>
#include "low_window.h"

extern void *horizon_native_window_start, *horizon_native_window_end;
extern VirtmemReservation *__real_virtmemAddReservation( void *address, size_t size );
extern void __real_virtmemRemoveReservation( VirtmemReservation *reservation );
extern void *__real_virtmemFindStack( size_t size, size_t guard );

/* Accessed under libnx's virtual-memory lock.
 *
 * What the wrappers hand out as the reservation is the node itself, so taking
 * one away is two links mended, as libnx does with its own list, and no
 * search. An earlier build walked from the newest node to the one to remove: its
 * Mewgenics held ~45 000 reservations (41 500 backings with a code mapping
 * each, and Wine's views), and a compressed chunk coming back removes the
 * reservation of its old backing, which lay behind thousands of newer ones.
 * The walk took 1-2.4 ms of the 2.2 ms a chunk took to come back, under
 * mapping_mutex, rising with the count by ~90 ns a node above 4 GB, at 1020
 * and at 1428 MHz alike. Every backing the game frees paid it too.
 *
 * back is the node before, or 0 for the newest, with bit 0 set. libnx keeps
 * its prev pointer in the same place (virtmem.o: next, prev, start, end),
 * 8-aligned or NULL, so a reservation libnx made past the wrappers
 * (low_window.c's, which nobody removes) shows bit 0 clear and goes to libnx
 * as it is. Five words: the same 48-byte block of malloc as the four before. */
static struct reservation_range
{
    struct reservation_range *next;
    uintptr_t back;
    VirtmemReservation *reservation;
    uintptr_t start, end;
} *reservations;
#define RANGE_OURS 1
_Static_assert( offsetof(struct reservation_range, back) == sizeof(void *), "back is where libnx keeps prev" );

/* Packed placement above 4 GB.
 *
 * What Wine maps without an address (horizon.c, horizon_mmap_alloc) libnx
 * places at random in the whole ASLR region: 512 tries, each a random page
 * that has to be clear of the kernel's map and of every reservation. Over
 * 512 GB that scatters a program's views, and each one that lands in free
 * space splits it: a large reservation then needs a run clear of all of
 * them, and a few thousand small views leave no such run long before the
 * space is used up. Mewgenics reserves its object pools a gigabyte at a time,
 * 119 of them and one of 4 GB by the time a level is up -- 129 GB of
 * addresses over 5.8 GB of memory on a PC -- and once the search
 * found no room for one more gigabyte, which the game did not check before
 * writing through NULL. Windows hands such reservations out bottom-up, one
 * next to the other, and so does Linux top-down.
 *
 * So once the program shows it reserves that much -- 8 GB held in libnx
 * reservations above 4 GB, which covers Wine's reservations and the memory
 * committed in them, or the first time the random search finds nothing --
 * Wine's views go
 * packed: next-fit over a map of the reservations by 2 MB slots, each place
 * checked against the kernel's map before it is handed out. Only above 4 GB,
 * which a 32-bit program cannot reach, and out of the kernel's heap, alias
 * and stack regions (libnx puts thread stacks in the last one alone) and the
 * alias window. What it hands out the random search would have taken as well:
 * no reservation and nothing mapped there. A program that reserves less is
 * placed as it always was; no-va-pack.txt keeps it so for any game. */
#define PACK_SHIFT 21
#define PACK_SLOT ((uintptr_t)1 << PACK_SHIFT)
#define PACK_LOW ((uintptr_t)0x100000000ULL)
#define PACK_PRESSURE ((unsigned long long)8 << 30)
/* A slot holds 512 pages, each of which can be a reservation of its own (a
 * pool committing a page at a time), and one being replaced is counted twice
 * for a moment: a byte ran out at 255 and the slot stayed taken for good. */
#define PACK_FULL 0xffff   /* a slot this full stays taken: the count no longer adds up */

static uint16_t *pack_map;   /* reservations touching each slot of [pack_base, pack_end) */
static uintptr_t pack_base, pack_end, pack_cursor;
static struct { uintptr_t start, end; } pack_skip[3];
static unsigned int pack_skips;
/* The alias window (low_window.c) is reserved after the game arms this, in
 * runtime.c, and past the wrappers: it is asked for again under the lock each
 * time a place is looked for. */
static struct { uintptr_t start, end; } pack_window;
static int pack_allowed, pack_on;

/* Read by Wine's map_view (virtual.c, horizon_view_goes_high): a 64-bit
 * program's large views go above 4 GB, not into the area below it that Wine
 * keeps reserved. Set with the packing, and off with it. */
int horizon_virtmem_large_high;

/* For [VA] space; changed under the lock, read without it. */
static struct
{
    unsigned long long above_bytes;   /* in libnx reservations above 4 GB: views and committed memory */
    unsigned int above_count;
    unsigned int random_calls, random_failed;
    unsigned int packed, fallback, packed_failed, low;
    int why;                          /* packing on: 1 by 8 GB in reservations, 2 by a failed search */
    /* The wrappers' reservations at any address; those taken away and
     * how long that took, libnx's part and free() with it -- an earlier walk took
     * 1-2.4 ms of it, seen only as restore_steps_ms' third step;
     * and those handed to libnx as they were, not the wrappers'. */
    unsigned int live, foreign;
    unsigned long long removed, remove_ticks, remove_max_ticks;
} va;

static void pack_mark( uint16_t *map, uintptr_t start, uintptr_t end, int add )
{
    uintptr_t i, last;

    if (!map || end <= pack_base || start >= pack_end) return;
    if (start < pack_base) start = pack_base;
    if (end > pack_end) end = pack_end;
    last = (end - 1 - pack_base) >> PACK_SHIFT;
    for (i = (start - pack_base) >> PACK_SHIFT; i <= last; i++)
    {
        if (map[i] == PACK_FULL) continue;
        if (add) map[i]++;
        else if (map[i]) map[i]--;
    }
}

static void va_note( uintptr_t start, uintptr_t end, int add )
{
    if (end > PACK_LOW)
    {
        unsigned long long bytes = end - (start > PACK_LOW ? start : PACK_LOW);

        if (add)
        {
            va.above_count++;
            va.above_bytes += bytes;
        }
        else
        {
            va.above_count--;
            va.above_bytes -= bytes;
        }
    }
    pack_mark( pack_map, start, end, add );
}
VirtmemReservation *__wrap_virtmemAddReservation( void *address, size_t size )
{
    struct reservation_range *range;
    VirtmemReservation *reservation;

    if (size > UINTPTR_MAX - (uintptr_t)address) return NULL;
    if (!(range = malloc( sizeof(*range) ))) return NULL;
    if (!(reservation = __real_virtmemAddReservation( address, size )))
    {
        free( range );
        return NULL;
    }
    range->start = (uintptr_t)address;
    range->end = range->start + size;
    range->reservation = reservation;
    range->next = reservations;
    range->back = RANGE_OURS;
    if (reservations) reservations->back = (uintptr_t)range | RANGE_OURS;
    reservations = range;
    va.live++;
    va_note( range->start, range->end, 1 );
    return (VirtmemReservation *)range;
}

void __wrap_virtmemRemoveReservation( VirtmemReservation *reservation )
{
    struct reservation_range *range = (struct reservation_range *)reservation, *before;
    u64 start = armGetSystemTick(), ticks;

    if (!range || !(range->back & RANGE_OURS))
    {
        va.foreign++;
        __real_virtmemRemoveReservation( reservation );
        return;
    }
    before = (struct reservation_range *)(range->back & ~(uintptr_t)RANGE_OURS);
    if (before) before->next = range->next;
    else reservations = range->next;
    if (range->next) range->next->back = range->back;
    va.live--;
    va_note( range->start, range->end, 0 );
    __real_virtmemRemoveReservation( range->reservation );
    free( range );
    ticks = armGetSystemTick() - start;
    va.removed++;
    va.remove_ticks += ticks;
    if (ticks > va.remove_max_ticks) va.remove_max_ticks = ticks;
}

/* Under the lock: where the alias window is, once it is reserved. */
static void pack_window_update(void)
{
    u64 base, size;

    if (wine_nx_alias_window_range( &base, &size ) && size <= UINT64_MAX - base)
    {
        pack_window.start = base;
        pack_window.end = base + size;
    }
}

/* Made for the game: the map starts from every reservation there is.
 * allowed is whether packing may turn on (no-va-pack.txt clears it); the map
 * is made either way, for [VA] space. 0 when there is no address space above
 * 4 GB or no memory for the map. Takes the lock itself, after the map's
 * memory: malloc is not asked for a quarter of a megabyte under it. */
int horizon_virtmem_pack_arm( int allowed )
{
    static const InfoType regions[][2] = { { InfoType_HeapRegionAddress, InfoType_HeapRegionSize },
                                           { InfoType_AliasRegionAddress, InfoType_AliasRegionSize },
                                           { InfoType_StackRegionAddress, InfoType_StackRegionSize } };
    struct reservation_range *range;
    uintptr_t map_base, map_end;
    uint16_t *map = NULL;
    unsigned int i;
    u64 base, size;

    if (!__atomic_load_n( &pack_map, __ATOMIC_ACQUIRE ))
    {
        if (R_FAILED(svcGetInfo( &base, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0 )) ||
            R_FAILED(svcGetInfo( &size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 )) ||
            size > UINT64_MAX - base || base + size <= PACK_LOW + PACK_SLOT) return 0;
        map_base = base > PACK_LOW ? (base + PACK_SLOT - 1) & ~(PACK_SLOT - 1) : PACK_LOW;
        map_end = (base + size) & ~(PACK_SLOT - 1);
        if (map_end <= map_base || !(map = calloc( (map_end - map_base) >> PACK_SHIFT, sizeof(*map) ))) return 0;
    }
    virtmemLock();
    if (map && !pack_map)
    {
        pack_base = map_base;
        pack_end = map_end;
        pack_skips = 0;
        for (i = 0; i < sizeof(regions) / sizeof(regions[0]); i++)
            if (R_SUCCEEDED(svcGetInfo( &base, regions[i][0], CUR_PROCESS_HANDLE, 0 )) &&
                R_SUCCEEDED(svcGetInfo( &size, regions[i][1], CUR_PROCESS_HANDLE, 0 )) &&
                size && size <= UINT64_MAX - base)
            {
                pack_skip[pack_skips].start = base;
                pack_skip[pack_skips++].end = base + size;
            }
        for (range = reservations; range; range = range->next) pack_mark( map, range->start, range->end, 1 );
        pack_cursor = pack_base;
        __atomic_store_n( &pack_map, map, __ATOMIC_RELEASE );
        map = NULL;
    }
    pack_window_update();
    pack_allowed = allowed;
    __atomic_store_n( &horizon_virtmem_large_high, allowed, __ATOMIC_RELAXED );
    virtmemUnlock();
    free( map );
    return 1;
}

/* The end of a region to keep out of that [start, end) touches, or 0. */
static uintptr_t pack_skipped( uintptr_t start, uintptr_t end )
{
    unsigned int i;

    for (i = 0; i < pack_skips; i++)
        if (start < pack_skip[i].end && pack_skip[i].start < end) return pack_skip[i].end;
    if (start < pack_window.end && pack_window.start < end) return pack_window.end;
    return 0;
}

/* 1 when the kernel has nothing in [at, end); else 0 and *next past what is
 * there, or 0 when the kernel cannot be asked. */
static int pack_unmapped( uintptr_t at, uintptr_t end, uintptr_t *next )
{
    *next = 0;
    while (at < end)
    {
        MemoryInfo info;
        u32 page_info;
        uintptr_t block_end;

        if (R_FAILED(svcQueryMemory( &info, &page_info, at )) || !info.size || info.addr > at) return 0;
        block_end = info.addr + info.size;
        if (info.type != MemType_Unmapped)
        {
            if (block_end > at) *next = block_end;
            return 0;
        }
        if (block_end <= at) return 1;   /* the last block reaches the top and wraps */
        at = block_end;
    }
    return 1;
}

static uintptr_t pack_round_up( uintptr_t addr )
{
    return addr > UINTPTR_MAX - PACK_SLOT ? UINTPTR_MAX & ~(PACK_SLOT - 1) : (addr + PACK_SLOT - 1) & ~(PACK_SLOT - 1);
}

/* Next-fit from where the last one went, then once more from 4 GB. */
static void *pack_find( size_t size )
{
    uintptr_t length, at, next;
    int pass;

    if (!pack_map || !size || size > pack_end - pack_base - PACK_SLOT) return NULL;
    pack_window_update();
    length = pack_round_up( size );
    for (pass = 0; pass < 2; pass++)
    {
        if (pass && pack_cursor == pack_base) break;
        at = pass ? pack_base : pack_cursor;
        while (at >= pack_base && at < pack_end && length <= pack_end - at)
        {
            uintptr_t first = (at - pack_base) >> PACK_SHIFT, i = first + (length >> PACK_SHIFT);

            if ((next = pack_skipped( at, at + length )))
            {
                at = pack_round_up( next );
                continue;
            }
            while (i > first && !pack_map[i - 1]) i--;
            if (i > first)
            {
                at = pack_base + (i << PACK_SHIFT);
                continue;
            }
            if (!pack_unmapped( at, at + size, &next ))
            {
                if (!next) return NULL;
                at = pack_round_up( next );
                continue;
            }
            pack_cursor = at + length;
            return (void *)at;
        }
    }
    return NULL;
}

/* Where horizon_mmap_alloc puts size bytes that Wine maps without an
 * address, under the lock. *how: 0 the random search, 1 packed, 2 packed and
 * packing turned on by this call, 3 nothing found; 1 and 2 only for an
 * address that packing gave. */
void *horizon_virtmem_place( size_t size, int *how )
{
    int tried = 0, turned = 0;
    void *addr;

    *how = 0;
    if (pack_allowed && !pack_on && va.above_bytes >= PACK_PRESSURE)
    {
        pack_on = 1;
        va.why = 1;
        turned = 1;
    }
    if (pack_allowed && pack_on)
    {
        tried = 1;
        if ((addr = pack_find( size )))
        {
            va.packed++;
            *how = turned ? 2 : 1;
            return addr;
        }
    }
    va.random_calls++;
    if ((addr = virtmemFindCodeMemory( size, 0x1000 )))
    {
        void *high;

        /* The random search starts at 128 MB, and below 4 GB a 64-bit
         * high-entropy program's own reservation is lifted under 0x7ffe0000
         * (set_large_address_space): a view landing there takes room that
         * zero_bits and other limits below 4 GB need. Placed above instead,
         * packing on or not; there or as before when there is none. */
        if ((uintptr_t)addr >= PACK_LOW || !pack_allowed || tried || !(high = pack_find( size ))) return addr;
        va.packed++;
        va.low++;
        *how = 1;
        return high;
    }
    va.random_failed++;
    if (pack_allowed && !tried && (addr = pack_find( size )))
    {
        va.packed++;
        va.fallback++;
        if (!pack_on)
        {
            pack_on = 1;
            va.why = 2;
            *how = 2;
        }
        else if (!*how) *how = 1;
        return addr;
    }
    if (pack_allowed) va.packed_failed++;
    *how = 3;
    return NULL;
}

/* [VA] space: what is reserved above 4 GB, the longest run there clear of
 * reservations, of the kernel's map and of the regions to keep out of, and
 * how the views were placed. Without the lock: numbers of the moment, the map
 * is only read and never freed. 0 before the map is made. */
int horizon_virtmem_space_report( char *line, size_t size )
{
    uint16_t *map = __atomic_load_n( &pack_map, __ATOMIC_ACQUIRE );
    unsigned long long largest = 0, run = 0, free_total = 0;
    uintptr_t at;

    if (!map || !size) return 0;
    at = pack_base;
    while (at < pack_end)
    {
        MemoryInfo info;
        u32 page_info;
        uintptr_t block_end, slot;

        if (R_FAILED(svcQueryMemory( &info, &page_info, at )) || !info.size || info.addr > at) break;
        block_end = info.addr + info.size;
        if (block_end <= at || block_end > pack_end) block_end = pack_end;
        if (info.type != MemType_Unmapped)
        {
            run = 0;
            at = block_end;
            continue;
        }
        /* Slots wholly in this free block; a slot cut by its edges is taken. */
        if ((slot = pack_round_up( at )) != at) run = 0;
        for (; slot < block_end && PACK_SLOT <= block_end - slot; slot += PACK_SLOT)
        {
            if (map[(slot - pack_base) >> PACK_SHIFT] || pack_skipped( slot, slot + PACK_SLOT ))
            {
                run = 0;
                continue;
            }
            run += PACK_SLOT;
            free_total += PACK_SLOT;
            if (run > largest) largest = run;
        }
        if (slot != block_end) run = 0;
        at = block_end;
    }
    snprintf( line, size, "[VA] space above 4 GB: %u reservations, %llu MB in them (views and memory committed "
              "there); largest free run %llu MB, free %llu MB of %llu MB; random search %u, found nothing %u; "
              "packed %u (%u after the random search found nothing, %u for one it put below 4 GB), found nothing "
              "%u; packing %s; removed %llu in %llu ms (longest %llu us), held %u, libnx's own %u",
              va.above_count, va.above_bytes >> 20, largest >> 20, free_total >> 20,
              (unsigned long long)(pack_end - pack_base) >> 20, va.random_calls, va.random_failed, va.packed,
              va.fallback, va.low, va.packed_failed,
              !pack_allowed ? "off (no-va-pack.txt)" :
              !pack_on ? "waiting (on at 8 GB in reservations or when the random search finds nothing)" :
              va.why == 1 ? "on since 8 GB were in reservations" : "on since the random search found nothing",
              va.removed, (unsigned long long)armTicksToNs( va.remove_ticks ) / 1000000,
              (unsigned long long)armTicksToNs( va.remove_max_ticks ) / 1000, va.live, va.foreign );
    return 1;
}

void *__wrap_virtmemFindStack( size_t size, size_t guard )
{
    uintptr_t start = (uintptr_t)horizon_native_window_start;
    uintptr_t end = (uintptr_t)horizon_native_window_end;
    size_t total;

    if (!wine_nx_low_window_reserve()) return NULL;
    if (!start || end <= start || end > 0x100000000ULL) return __real_virtmemFindStack( size, guard );
    if (size > SIZE_MAX - 4095 || guard > SIZE_MAX - 4095) return NULL;
    size = (size + 4095) & ~(size_t)4095;
    guard = (guard + 4095) & ~(size_t)4095;
    if (!size || guard > (SIZE_MAX - size) / 2) return NULL;
    total = size + 2 * guard;
    while (end > start && total <= end - start)
    {
        struct reservation_range *range;
        uintptr_t base = end - total;
        MemoryInfo info;
        u32 page_info;

        for (range = reservations; range; range = range->next)
            if (range->start < end && base < range->end) break;
        if (range) { end = range->start & ~(uintptr_t)4095; continue; }
        if (R_FAILED(svcQueryMemory( &info, &page_info, end - 1 )) ||
            info.addr >= end || !info.size || info.size > UINT64_MAX - info.addr ||
            info.addr + info.size < end) return NULL;
        if (info.type == MemType_Unmapped && info.addr <= base) return (void *)(base + guard);
        end = info.addr & ~(uintptr_t)4095;
    }
    return NULL;
}
