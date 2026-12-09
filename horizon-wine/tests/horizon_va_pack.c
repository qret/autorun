/* Packed placement above 4 GB (horizon_virtmem.c, horizon_virtmem_place) on
 * The 39-bit layout: libnx's random search stands in as a script, the
 * kernel's map as a list of blocks. Nothing changes before the game arms it,
 * nor after with no-va-pack.txt; once 8 GB are in reservations above 4 GB, or the
 * random search finds nothing, views go one after the other, never on a
 * reservation, a block the kernel has, below 4 GB, or in the heap, alias or
 * stack region or the alias window -- and Mewgenics' 119 gigabyte pools and
 * one of 4 GB fit where scattered views had left no gigabyte free. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifndef VIRTMEM_SOURCE
#define VIRTMEM_SOURCE "../source/horizon_virtmem.c"
#endif
#include VIRTMEM_SOURCE

#define GB (1ULL << 30)
#define MB (1ULL << 20)
#define ASLR_START 0x8000000ULL
#define ASLR_END 0x8000000000ULL
#define HEAP_START 0x3bde00000ULL
#define HEAP_SIZE (8 * GB)
#define ALIAS_START 0x13a5800000ULL
#define ALIAS_SIZE (64 * GB)
#define STACK_START 0x68a8e00000ULL
#define STACK_SIZE (2 * GB)
#define WINDOW_START 0x100000000ULL
#define WINDOW_SIZE (128 * MB)

/* libnx's node (virtmem.o): prev where the wrappers' node keeps back. */
struct VirtmemReservation { VirtmemReservation *next, *prev; uintptr_t start, end; };
/* The wrappers hand out their own node: where a reservation starts. */
#define START(token) (((struct reservation_range *)(token))->start)
void *horizon_native_window_start, *horizon_native_window_end;

/* The kernel's map: blocks it has, sorted; the rest of the region unmapped. */
static struct { uint64_t start, end; } blocks[64];
static unsigned int block_count, query_fail;
/* libnx's random search: what it hands out next, 0 for nothing. */
static uintptr_t random_next[512];
static unsigned int random_count, random_calls;

static int locked, window_reserved;
int wine_nx_low_window_reserve(void) { return 1; }
void virtmemLock(void) { assert(!locked); locked = 1; }
void virtmemUnlock(void) { assert(locked); locked = 0; }
/* Reserved by runtime.c after the game arms packing, as there. */
int wine_nx_alias_window_range(uint64_t *base, uint64_t *size)
{
    assert(locked);
    *base = window_reserved ? WINDOW_START : 0;
    *size = window_reserved ? WINDOW_SIZE : 0;
    return window_reserved;
}
VirtmemReservation *__real_virtmemAddReservation(void *address, size_t size)
{
    VirtmemReservation *reservation = calloc(1, sizeof(*reservation));
    assert(reservation);
    reservation->start = (uintptr_t)address;
    reservation->end = (uintptr_t)address + size;
    return reservation;
}
void __real_virtmemRemoveReservation(VirtmemReservation *reservation) { free(reservation); }
void *__real_virtmemFindStack(size_t size, size_t guard) { (void)size; (void)guard; abort(); }
void *virtmemFindCodeMemory(size_t size, size_t guard)
{
    (void)size;
    assert(guard == 0x1000);
    random_calls++;
    return random_count ? (void *)random_next[--random_count] : NULL;
}
Result svcGetInfo(u64 *out, u32 id0, Handle handle, u64 id1)
{
    assert(handle == CUR_PROCESS_HANDLE && !id1);
    switch (id0)
    {
    case InfoType_AslrRegionAddress: *out = ASLR_START; return 0;
    case InfoType_AslrRegionSize: *out = ASLR_END - ASLR_START; return 0;
    case InfoType_HeapRegionAddress: *out = HEAP_START; return 0;
    case InfoType_HeapRegionSize: *out = HEAP_SIZE; return 0;
    case InfoType_AliasRegionAddress: *out = ALIAS_START; return 0;
    case InfoType_AliasRegionSize: *out = ALIAS_SIZE; return 0;
    case InfoType_StackRegionAddress: *out = STACK_START; return 0;
    case InfoType_StackRegionSize: *out = STACK_SIZE; return 0;
    }
    return 1;
}
Result svcQueryMemory(MemoryInfo *info, u32 *page_info, uint64_t address)
{
    uint64_t low = 0, high = ASLR_END;
    unsigned int i;

    *page_info = 0;
    if (query_fail) return 1;
    if (address >= ASLR_END)
    {
        *info = (MemoryInfo){ASLR_END, 0 - ASLR_END, 0x10};   /* inaccessible to the top */
        return 0;
    }
    for (i = 0; i < block_count; i++)
    {
        if (blocks[i].start <= address && address < blocks[i].end)
        {
            *info = (MemoryInfo){blocks[i].start, blocks[i].end - blocks[i].start, 3};
            return 0;
        }
        if (blocks[i].end <= address && blocks[i].end > low) low = blocks[i].end;
        if (blocks[i].start > address && blocks[i].start < high) high = blocks[i].start;
    }
    *info = (MemoryInfo){low, high - low, MemType_Unmapped};
    return 0;
}

static void add_block(uint64_t start, uint64_t size)
{
    assert(block_count < 64);
    blocks[block_count].start = start;
    blocks[block_count++].end = start + size;
}

/* What a view placed at addr must keep out of. */
static void check_clear(uintptr_t addr, size_t size)
{
    uint64_t end = (uint64_t)addr + size;
    struct reservation_range *range;
    unsigned int i;

    assert(addr >= 0x100000000ULL && end <= ASLR_END);
    assert(end <= HEAP_START || addr >= HEAP_START + HEAP_SIZE);
    assert(end <= ALIAS_START || addr >= ALIAS_START + ALIAS_SIZE);
    assert(end <= STACK_START || addr >= STACK_START + STACK_SIZE);
    assert(end <= WINDOW_START || addr >= WINDOW_START + WINDOW_SIZE);
    for (i = 0; i < block_count; i++) assert(end <= blocks[i].start || addr >= blocks[i].end);
    for (range = reservations; range; range = range->next) assert(end <= range->start || addr >= range->end);
}

/* Under the lock, as horizon_mmap_alloc asks. */
static void *locked_place(size_t size, int *how)
{
    void *addr;

    virtmemLock();
    addr = horizon_virtmem_place(size, how);
    virtmemUnlock();
    return addr;
}

/* As horizon_mmap_alloc does: place, then reserve what was placed. */
static VirtmemReservation *place(size_t size, int *how)
{
    void *addr = locked_place(size, how);

    if (!addr) return NULL;
    if (*how == 1 || *how == 2) check_clear((uintptr_t)addr, size);
    return __wrap_virtmemAddReservation(addr, size);
}

static unsigned long long report_number(const char *line, const char *after)
{
    const char *at = strstr(line, after);
    assert(at);
    return strtoull(at + strlen(after), NULL, 10);
}

static unsigned int rng = 2026;
static unsigned int next_random(void) { return rng = rng * 1103515245 + 12345, rng >> 8; }

int main(void)
{
    VirtmemReservation *held[200], *small[3000], *pepper[2000];
    char line[512];
    unsigned int i, n = 0, count;
    int how;
    void *addr;

    /* The launcher, before the game arms it: the random search alone, even when it finds nothing. */
    assert(!horizon_virtmem_large_high);   /* map_view keeps the launcher's views where they were */
    random_next[random_count++] = 0x5000000000ULL;
    assert(locked_place(GB, &how) == (void *)0x5000000000ULL && how == 0);
    assert(!locked_place(GB, &how) && how == 3 && random_calls == 2);
    assert(!horizon_virtmem_space_report(line, sizeof(line)));

    /* What the launcher left reserved is in the map once it is made. */
    held[n++] = __wrap_virtmemAddReservation((void *)(WINDOW_START + WINDOW_SIZE), 64 * MB);
    assert(held[0]);
    add_block(WINDOW_START + WINDOW_SIZE + 66 * MB, 1 * MB);   /* a native mapping, not reserved */
    assert(horizon_virtmem_pack_arm(1));
    assert(horizon_virtmem_space_report(line, sizeof(line)));
    assert(strstr(line, "packing waiting"));
    assert(horizon_virtmem_large_high);   /* large 64-bit views above 4 GB from here (virtual.c) */
    assert(report_number(line, "space above 4 GB: ") == 1 && report_number(line, "reservations, ") == 64);
    /* The alias window of a 32-bit game comes after (runtime.c), past the wrappers, at 4 GB: still kept out of. */
    window_reserved = 1;

    /* Under 8 GB with the random search finding room: as before. */
    random_next[random_count++] = 0x2000000000ULL;
    held[n] = place(GB, &how);
    assert(held[n++] && how == 0 && START(held[n - 1]) == 0x2000000000ULL);

    /* It finds nothing: packed from 4 GB, past the window, the reservation and the native block. */
    count = random_calls;
    held[n] = place(GB + 64 * 1024, &how);
    assert(held[n] && how == 2 && random_calls == count + 1);
    assert(START(held[n]) == WINDOW_START + WINDOW_SIZE + 68 * MB);
    n++;
    /* From then on packed without asking libnx, next to the last one. */
    held[n] = place(GB + 64 * 1024, &how);
    assert(held[n] && how == 1 && random_calls == count + 1);
    assert(START(held[n]) == START(held[n - 1]) + GB + 2 * MB);
    n++;
    /* A small one from 4 GB on: not in the alias window, the reservation or the native block. */
    pack_cursor = pack_base;
    held[n] = place(64 * 1024, &how);
    assert(held[n] && how == 1 && START(held[n]) == WINDOW_START + WINDOW_SIZE + 64 * MB);
    n++;
    assert(horizon_virtmem_space_report(line, sizeof(line)));
    assert(strstr(line, "packing on since the random search found nothing"));
    assert(strstr(line, "random search 4, found nothing 2; packed 3 (1 after the random search found nothing, "
                        "0 for one it put below 4 GB)"));

    /* Mewgenics on a level: views scattered by the random search before it,
     * then 119 gigabyte pools, one of 4 GB and small views in between. */
    for (i = 0; i < 300; i++)
    {
        uint64_t at = 0x100000000ULL + ((uint64_t)next_random() % ((ASLR_END - 0x100000000ULL) >> 16) << 16);
        if (at + (1 << 16) > ASLR_END || (at < HEAP_START + HEAP_SIZE && at + (1 << 16) > HEAP_START) ||
            (at < ALIAS_START + ALIAS_SIZE && at + (1 << 16) > ALIAS_START) ||
            (at < STACK_START + STACK_SIZE && at + (1 << 16) > STACK_START) || at < 16 * GB)
        {
            pepper[i] = NULL;
            continue;
        }
        pepper[i] = __wrap_virtmemAddReservation((void *)at, 1 << 16);
    }
    held[n] = place(4 * GB, &how);
    assert(held[n++] && how == 1);
    for (i = 0; i < 119; i++)
    {
        small[i] = place((1 + next_random() % 16) * 64 * 1024, &how);
        assert(small[i] && how == 1);
        held[n] = place(GB + 64 * 1024, &how);
        assert(held[n++] && how == 1);
    }
    assert(random_calls == count + 1);
    assert(horizon_virtmem_space_report(line, sizeof(line)));
    printf("%s\n", line);
    assert(report_number(line, "reservations, ") >= 124 * 1024);
    assert(report_number(line, "MB in them (views and memory committed there); largest free run ") >= 1024);

    /* Freed, a place is used again once the cursor comes round. */
    {
        uintptr_t freed = START(held[3]);
        __wrap_virtmemRemoveReservation(held[3]);
        held[3] = NULL;
        pack_cursor = pack_end - PACK_SLOT;
        addr = locked_place(GB, &how);
        assert(addr == (void *)freed && how == 1);
        held[3] = __wrap_virtmemAddReservation(addr, GB);
    }

    /* The stack region is libnx's for thread stacks alone: stepped over. */
    pack_cursor = (STACK_START - 512 * MB) & ~(PACK_SLOT - 1);
    held[n] = place(GB, &how);
    assert(held[n] && how == 1 && START(held[n]) >= STACK_START + STACK_SIZE);
    n++;

    /* Asked of the kernel and refused: nothing, and libnx is asked as before. */
    query_fail = 1;
    count = random_calls;
    assert(!locked_place(GB, &how) && how == 3 && random_calls == count + 1);
    query_fail = 0;

    /* A slot of 512 one-page reservations, a pool committing a page at a
     * time: counted exactly, taken while they are there, free once they go. */
    {
        VirtmemReservation *many[512];
        uintptr_t slot = 0x7000000000ULL;
        for (i = 0; i < 512; i++) many[i] = __wrap_virtmemAddReservation((void *)(slot + i * 0x1000), 0x1000);
        assert(pack_map[(slot - pack_base) >> PACK_SHIFT] == 512);
        pack_cursor = slot;
        addr = locked_place(PACK_SLOT, &how);
        assert(addr && addr != (void *)slot && how == 1);
        for (i = 0; i < 512; i++) __wrap_virtmemRemoveReservation(many[i]);
        assert(pack_map[(slot - pack_base) >> PACK_SHIFT] == 0);
        pack_cursor = slot;
        assert(locked_place(PACK_SLOT, &how) == (void *)slot && how == 1);
    }

    /* no-va-pack.txt: random only, even when it finds nothing. */
    assert(horizon_virtmem_pack_arm(0));
    assert(!horizon_virtmem_large_high);   /* and below 4 GB first again */
    count = random_calls;
    random_next[random_count++] = 0x6000000000ULL;
    assert(locked_place(GB, &how) == (void *)0x6000000000ULL && how == 0);
    assert(!locked_place(GB, &how) && how == 3 && random_calls == count + 2);
    assert(horizon_virtmem_space_report(line, sizeof(line)) && strstr(line, "packing off (no-va-pack.txt)"));

    for (i = 0; i < n; i++) if (held[i]) __wrap_virtmemRemoveReservation(held[i]);
    for (i = 0; i < 119; i++) __wrap_virtmemRemoveReservation(small[i]);
    for (i = 0; i < 300; i++) if (pepper[i]) __wrap_virtmemRemoveReservation(pepper[i]);
    assert(!reservations && !va.above_count && !va.above_bytes);

    /* Pressure alone turns it on: 8 GB in reservations above 4 GB, no failure needed. */
    pack_on = 0;
    assert(horizon_virtmem_pack_arm(1));
    for (i = 0; i < 5; i++) held[i] = __wrap_virtmemAddReservation((void *)(0x4000000000ULL + i * 2 * GB), GB + GB / 2);
    count = random_calls;
    random_next[random_count++] = 0x7100000000ULL;
    held[5] = place(GB, &how);   /* 7.5 GB reserved: the random search */
    assert(held[5] && how == 0 && random_calls == count + 1);
    /* 8.5 GB: on, but the kernel cannot be asked and libnx places it: not
     * called packed, so that "packing is on from here" names a packed one. */
    query_fail = 1;
    random_next[random_count++] = 0x7200000000ULL;
    held[6] = place(GB, &how);
    assert(held[6] && how == 0 && pack_on && random_calls == count + 2);
    query_fail = 0;
    held[7] = place(GB, &how);   /* packed, libnx not asked */
    assert(held[7] && how == 1 && random_calls == count + 2);
    assert(horizon_virtmem_space_report(line, sizeof(line)) && strstr(line, "packing on since 8 GB were in reservations"));
    for (i = 0; i < 8; i++) __wrap_virtmemRemoveReservation(held[i]);
    assert(!reservations);

    /* Before packing is on, the random search puts a view below 4 GB, where a
     * 64-bit ASLR program's own reservation is lifted: placed above instead,
     * packing still off. With no-va-pack.txt: where libnx put it. */
    pack_on = 0;
    assert(horizon_virtmem_pack_arm(1));
    random_next[random_count++] = 0x10000000ULL;
    held[0] = place(64 * MB, &how);
    assert(held[0] && how == 1 && START(held[0]) >= WINDOW_START + WINDOW_SIZE && !pack_on);
    assert(horizon_virtmem_space_report(line, sizeof(line)) && strstr(line, ", 1 for one it put below 4 GB)"));
    assert(horizon_virtmem_pack_arm(0));
    random_next[random_count++] = 0x10000000ULL;
    held[1] = place(64 * MB, &how);
    assert(held[1] && how == 0 && START(held[1]) == 0x10000000ULL);
    for (i = 0; i < 2; i++) __wrap_virtmemRemoveReservation(held[i]);
    assert(!reservations);
    puts("Packing above 4 GB: launcher untouched, fallback, packed placement past regions, reservations and "
         "kernel blocks, an alias window reserved after arming, 129 GB of pools, reuse, refusals, exact slot counts, "
         "no-va-pack.txt, below 4 GB passed");
    return 0;
}
