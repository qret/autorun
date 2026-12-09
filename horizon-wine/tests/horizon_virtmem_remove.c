/* Reservations taken away without a search (horizon_virtmem.c,
 * __wrap_virtmemRemoveReservation). An earlier version walked its list from the newest
 * node to the one to remove: ~45 000 nodes on Mewgenics' level and 1-2.4 ms
 * a compressed chunk coming back, under mapping_mutex. Here 50 000
 * reservations, the most above 4 GB, are made and taken away in a random
 * order: after every 1 000 the list holds exactly those left, linked both
 * ways, and the packing map and the [VA] counts are what they recount to.
 * A node deep in the list is poisoned for AddressSanitizer while another is
 * removed, so a walk past it fails at once. A reservation libnx made past the
 * wrappers (low_window.c) goes to libnx as it is and leaves the list alone. */
#include <assert.h>
#include <sanitizer/asan_interface.h>
#include <stdio.h>
#include <string.h>
#ifndef VIRTMEM_SOURCE
#define VIRTMEM_SOURCE "../source/horizon_virtmem.c"
#endif
#include VIRTMEM_SOURCE

#define ASLR_START 0x8000000ULL
#define ASLR_END 0x8000000000ULL
#define COUNT 50000

/* libnx's node as virtmem.o lays it out, and a mark that it is live. */
struct VirtmemReservation
{
    VirtmemReservation *next, *prev;
    uintptr_t start, end;
    unsigned int magic;
};
#define LIBNX_LIVE 0x6c69766eu
static unsigned int libnx_live, locked;

void *horizon_native_window_start, *horizon_native_window_end;
int wine_nx_low_window_reserve(void) { return 1; }
int wine_nx_alias_window_range(uint64_t *base, uint64_t *size) { *base = *size = 0; return 0; }
void virtmemLock(void) { assert(!locked); locked = 1; }
void virtmemUnlock(void) { assert(locked); locked = 0; }
void *virtmemFindCodeMemory(size_t size, size_t guard) { (void)size; (void)guard; return NULL; }
void *__real_virtmemFindStack(size_t size, size_t guard) { (void)size; (void)guard; abort(); }
VirtmemReservation *__real_virtmemAddReservation(void *address, size_t size)
{
    VirtmemReservation *reservation = calloc(1, sizeof(*reservation));

    assert(reservation);
    reservation->start = (uintptr_t)address;
    reservation->end = (uintptr_t)address + size;
    reservation->magic = LIBNX_LIVE;
    libnx_live++;
    return reservation;
}
void __real_virtmemRemoveReservation(VirtmemReservation *reservation)
{
    assert(reservation && reservation->magic == LIBNX_LIVE);
    reservation->magic = 0;
    libnx_live--;
    free(reservation);
}
Result svcGetInfo(u64 *out, u32 id0, Handle handle, u64 id1)
{
    (void)handle; (void)id1;
    switch (id0)
    {
    case InfoType_AslrRegionAddress: *out = ASLR_START; return 0;
    case InfoType_AslrRegionSize: *out = ASLR_END - ASLR_START; return 0;
    }
    return 1;
}
Result svcQueryMemory(MemoryInfo *info, u32 *page_info, uint64_t address)
{
    (void)address;
    *page_info = 0;
    *info = (MemoryInfo){0, ASLR_END, MemType_Unmapped};
    return 0;
}

static struct { VirtmemReservation *token; uintptr_t start, end; } made[COUNT];
static unsigned int order[COUNT];
static unsigned char gone[COUNT];
static uint16_t *recount;

static unsigned int rng = 76;
static unsigned int next_random(void) { return rng = rng * 1103515245 + 12345, rng >> 4; }

/* The list holds exactly the reservations left, newest first, each node's
 * back the one before it; the map and [VA]'s counts recount from them. */
static void check_list(unsigned int left)
{
    struct reservation_range *range, *before = NULL;
    unsigned long long above = 0, bytes = 0;
    unsigned int count = 0, i;
    size_t slots = (pack_end - pack_base) >> PACK_SHIFT;

    memset(recount, 0, slots * sizeof(*recount));
    for (i = COUNT; i-- > 0;)
    {
        if (gone[i]) continue;
        pack_mark(recount, made[i].start, made[i].end, 1);
        if (made[i].end > PACK_LOW)
        {
            above++;
            bytes += made[i].end - (made[i].start > PACK_LOW ? made[i].start : PACK_LOW);
        }
    }
    for (range = reservations, i = COUNT; range; before = range, range = range->next)
    {
        assert(range->back == ((uintptr_t)before | RANGE_OURS));
        /* Newest first: the next one left of those made earlier. */
        while (i-- > 0 && gone[i]) {}
        assert(i < COUNT && (struct reservation_range *)made[i].token == range);
        assert(range->start == made[i].start && range->end == made[i].end);
        assert(range->reservation->magic == LIBNX_LIVE && range->reservation->start == made[i].start);
        count++;
    }
    assert(count == left && libnx_live == left && va.live == left);
    assert(va.above_count == above && va.above_bytes == bytes);
    assert(!memcmp(recount, pack_map, slots * sizeof(*recount)));
}

int main(void)
{
    struct reservation_range *deep;
    VirtmemReservation *foreign;
    unsigned int i, left = COUNT;

    assert(horizon_virtmem_pack_arm(1));
    assert(pack_map && (recount = calloc((pack_end - pack_base) >> PACK_SHIFT, sizeof(*recount))));
    /* 64 KB backings above 4 GB, packed slot by slot as they were placed before, a
     * few up to 4 MB across slots, and one in 25 below 4 GB. */
    for (i = 0; i < COUNT; i++)
    {
        size_t size = (i % 97) ? 0x10000 : (size_t)(1 + next_random() % 64) << 16;
        uintptr_t start = (i % 25) ? PACK_LOW + ((uintptr_t)i << 16) + ((uintptr_t)(i % 7) << 30)
                                   : 0x10000000 + ((uintptr_t)i << 12);

        made[i].token = __wrap_virtmemAddReservation((void *)start, size);
        assert(made[i].token);
        made[i].start = start;
        made[i].end = start + size;
        order[i] = i;
    }
    check_list(left);

    /* The oldest goes while a node in the middle is poisoned: unlinking it
     * touches it and the one made after it, nothing between. */
    deep = (struct reservation_range *)made[COUNT / 2].token;
    __asan_poison_memory_region(deep, sizeof(*deep));
    __wrap_virtmemRemoveReservation(made[0].token);
    __asan_unpoison_memory_region(deep, sizeof(*deep));
    gone[0] = 1;
    left--;
    /* And the newest, past a poisoned node that is now the oldest. */
    deep = (struct reservation_range *)made[1].token;
    __asan_poison_memory_region(deep, sizeof(*deep));
    __wrap_virtmemRemoveReservation(made[COUNT - 1].token);
    __asan_unpoison_memory_region(deep, sizeof(*deep));
    gone[COUNT - 1] = 1;
    left--;
    check_list(left);

    /* One libnx made past the wrappers: libnx's, as it is, the list untouched. */
    foreign = __real_virtmemAddReservation((void *)(PACK_LOW + ((uintptr_t)3 << 30)), 0x10000);
    __wrap_virtmemRemoveReservation(foreign);
    check_list(left);

    /* The rest in a random order, checked every 1 000. */
    for (i = COUNT; i > 1; i--)
    {
        unsigned int j = next_random() % i, swap = order[i - 1];
        order[i - 1] = order[j];
        order[j] = swap;
    }
    for (i = 0; i < COUNT; i++)
    {
        unsigned int k = order[i];

        if (gone[k]) continue;
        __wrap_virtmemRemoveReservation(made[k].token);
        gone[k] = 1;
        if (!(--left % 1000)) check_list(left);
    }
    assert(!reservations && !left && !libnx_live && !va.above_count && !va.above_bytes);

    /* Made again after all were gone: the list starts over. */
    made[0].start = PACK_LOW + 0x10000;
    made[0].end = made[0].start + 0x10000;
    made[0].token = __wrap_virtmemAddReservation((void *)made[0].start, 0x10000);
    gone[0] = 0;
    check_list(1);
    __wrap_virtmemRemoveReservation(made[0].token);
    assert(!reservations && !libnx_live);
    free(recount);

    /* [VA]'s counts of it: every one taken away, timed; libnx's own apart. */
    {
        char line[512];

        assert(va.removed == COUNT + 1 && va.foreign == 1 && !va.live);
        assert(va.remove_ticks && va.remove_max_ticks && va.remove_max_ticks <= va.remove_ticks);
        assert(horizon_virtmem_space_report(line, sizeof(line)));
        puts(line);
        assert(strstr(line, "; removed 50001 in ") && strstr(line, " us), held 0, libnx's own 1"));
        /* virtual.c prints it into 512 bytes: with the longest packing state,
         * room for 60 more digits than these small numbers have. */
        assert(strlen(line) + 60 < 512);
    }
    printf("Reservations: %u made and taken away in a random order without a search, both links and the map "
           "kept, one of libnx's own handed to libnx passed\n", COUNT);
    return 0;
}
