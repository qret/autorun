#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include "../source/low_window.c"

struct VirtmemReservation { uintptr_t base; size_t size; };
static struct VirtmemReservation reservations[4];
#define reservation reservations[0]
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static u64 aslr_base, aslr_end, heap_base, occupied;
static u64 heap_size, alias_base, alias_size, stack_base, stack_size, tls_override, occupied_low;
static unsigned int reserved_count, find_count, mapped_count, logs;
static int info_fail, reservation_fail, map_fail, permission_fail, query_fail;
static void *mapped_address, *mapped_backing;
static u32 mapped_perm;

static void locked(void) { assert(pthread_mutex_trylock(&mutex) != 0); }
void virtmemLock(void) { assert(!pthread_mutex_lock(&mutex)); }
void virtmemUnlock(void) { assert(!pthread_mutex_unlock(&mutex)); }
VirtmemReservation *__real_virtmemAddReservation(void *address, size_t size)
{
    locked();
    if (reservation_fail) return NULL;
    assert(reserved_count < 4);
    reservations[reserved_count] = (struct VirtmemReservation){ (uintptr_t)address, size };
    return &reservations[reserved_count++];
}
static void *find_memory(size_t size, size_t guard)
{
    locked();
    assert(size == 0x1000 && guard == 0x1000);
    find_count++;
    if (aslr_base == WINE_NX_GUEST_BASE && aslr_end == WINE_NX_HOST_LIMIT)
    {
        assert(reserved_count == 1);
        assert(reservation.base == WINE_NX_GUEST_BASE);
        assert(reservation.base + reservation.size == WINE_NX_NATIVE_BASE);
    }
    return (void *)0x700000000ULL;
}
void *__real_virtmemFindAslr(size_t size, size_t guard) { return find_memory(size, guard); }
void *__real_virtmemFindCodeMemory(size_t size, size_t guard) { return find_memory(size, guard); }
Result svcGetInfo(u64 *value, InfoType type, Handle process, u64 sub)
{
    assert(process == CUR_PROCESS_HANDLE && sub == 0);
    if (info_fail) return 1;
    if (type == InfoType_AslrRegionAddress) *value = aslr_base;
    else if (type == InfoType_AslrRegionSize) *value = aslr_end - aslr_base;
    else if (type == InfoType_HeapRegionSize) *value = heap_size;
    else if (type == InfoType_AliasRegionAddress) *value = alias_base;
    else if (type == InfoType_AliasRegionSize) *value = alias_size;
    else if (type == InfoType_StackRegionAddress) *value = stack_base;
    else if (type == InfoType_StackRegionSize) *value = stack_size;
    else *value = heap_base;
    return 0;
}
Result svcQueryMemory(MemoryInfo *info, u32 *page_info, u64 address)
{
    locked();
    *page_info = 0;
    if (query_fail) return 1;
    if (mapped_address && address == (uintptr_t)mapped_address)
        *info = (MemoryInfo){ address, 0x1000, 1, mapped_perm };
    else if (occupied_low && address < 0x100000000)
        *info = (MemoryInfo){ 0, 0x100000000, 1, 0 };
    else *info = (MemoryInfo){ 0, WINE_NX_HOST_LIMIT, occupied ? 1 : 0, 0 };
    return 0;
}
Result svcMapProcessCodeMemory(Handle process, u64 address, u64 backing, size_t size)
{
    locked();
    assert(process == 1 && !mapped_address && size == 0x1000);
    assert(address == 0x400000 || address == 0xffff0000 ||
           ((address & 0xffffffff) == 0x400000 || (address & 0xffffffff) == WINE_NX_ALIAS_WINDOW_SIZE - 0x10000));
    assert(!(backing & 0xfff));
    mapped_count++;
    if (map_fail) return 2;
    mapped_address = mmap((void *)(uintptr_t)address, size, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    assert(mapped_address == (void *)(uintptr_t)address);
    mapped_backing = (void *)(uintptr_t)backing;
    memcpy(mapped_address, mapped_backing, size);
    return 0;
}
Result svcSetProcessMemoryPermission(Handle process, u64 address, size_t size, u32 perm)
{
    assert(process == 1 && (uintptr_t)mapped_address == address);
    if (permission_fail) return 3;
    mapped_perm = perm;
    assert(!mprotect(mapped_address, size, perm == Perm_Rx ? PROT_READ | PROT_EXEC : PROT_READ | PROT_WRITE));
    return 0;
}
Result svcUnmapProcessCodeMemory(Handle process, u64 address, u64 backing, size_t size)
{
    assert(process == 1 && (uintptr_t)mapped_address == address && (uintptr_t)mapped_backing == backing);
    if (mapped_perm == Perm_Rw) memcpy(mapped_backing, mapped_address, size);
    assert(!munmap(mapped_address, size));
    mapped_address = mapped_backing = NULL;
    mapped_perm = 0;
    return 0;
}
void *armGetTls(void) { return tls_override ? (void *)(uintptr_t)tls_override : (void *)&mutex; }
void armDCacheFlush(void *address, size_t size) { __builtin___clear_cache(address, (char *)address + size); }
void armICacheInvalidate(void *address, size_t size) { __builtin___clear_cache(address, (char *)address + size); }
Handle envGetOwnProcessHandle(void) { return 1; }
static void report(const char *message)
{
    assert(!pthread_mutex_trylock(&mutex));
    pthread_mutex_unlock(&mutex);
    assert(strstr(message, "[LOWVA]"));
    logs++;
}
static void report_window(const char *message)
{
    assert(!pthread_mutex_trylock(&mutex));
    pthread_mutex_unlock(&mutex);
    assert(strstr(message, "[WINDOW]"));
    logs++;
}
static void reset(u64 base, u64 end)
{
    assert(!mapped_address);
    profile_checked = low_window = reserved_count = find_count = mapped_count = logs = 0;
    info_fail = reservation_fail = map_fail = permission_fail = query_fail = 0;
    guest_reservation = NULL;
    aslr_base = base;
    aslr_end = end;
    heap_base = 0x1000000000;
    heap_size = 0x200000000;
    alias_base = stack_base = 0x1000000000;
    alias_size = stack_size = 0x1000;
    tls_override = 0;
    occupied = occupied_low = 0;
    alias_reserved = 0;
    alias_reserved_size = 0;
}
/* Heap 4-12 GiB, alias 64 GiB, stack 128 GiB, a thread-local page at 256 GiB:
 * of the powers of two only 16 GiB is left. */
static void alias_layout_with_gaps(void)
{
    reset(0x8000000, WINE_NX_HOST_LIMIT);
    heap_base = 0x100000000;
    heap_size = 0x200000000;
    alias_base = alias_size = 0x1000000000;
    stack_base = 0x2000000000;
    stack_size = 0x80000000;
    tls_override = 0x4000000000;
}
/* An image past 128 MiB (Cryostasis: 0x400000-0x887d000) gets a window of the
 * next power of two, and the same addresses above 128 MiB outside it are kept
 * free, or there is no window. */
static void larger_window_tests(void)
{
    assert(wine_nx_alias_window_size_for(0x28f1000) == WINE_NX_ALIAS_WINDOW_SIZE);
    assert(wine_nx_alias_window_size_for(0x8000000) == WINE_NX_ALIAS_WINDOW_SIZE);
    assert(wine_nx_alias_window_size_for(0x887d000) == 0x10000000);
    assert(wine_nx_alias_window_size_for(0x10000001) == 0x20000000);
    assert(wine_nx_alias_window_size_for(WINE_NX_ALIAS_WINDOW_MAX) == WINE_NX_ALIAS_WINDOW_MAX);
    assert(!wine_nx_alias_window_size_for(WINE_NX_ALIAS_WINDOW_MAX + 1));

    alias_layout_with_gaps();
    assert(wine_nx_alias_window_reserve(0x10000000) == 0x400000000 && reserved_count == 2);
    assert(reservations[0].base == 0x400000000 && reservations[0].size == 0x10000000);
    assert(reservations[1].base == WINE_NX_ALIAS_WINDOW_SIZE &&
           reservations[1].base + reservations[1].size == 0x10000000);
    assert(wine_nx_alias_window_reserve(0x10000000) == 0x400000000 && reserved_count == 2);
    /* Another size is not what was kept. */
    assert(!wine_nx_alias_window_reserve(WINE_NX_ALIAS_WINDOW_SIZE) && reserved_count == 2);

    /* Something mapped below 4 GB: the 128 MiB window is still there, a larger
     * one is not, and nothing is reserved for it. */
    alias_layout_with_gaps();
    occupied_low = 1;
    assert(!wine_nx_alias_window_reserve(0x10000000) && !reserved_count);
    assert(wine_nx_alias_window_reserve(WINE_NX_ALIAS_WINDOW_SIZE) == 0x400000000 && reserved_count == 1);

    /* The kernel's alias region from 0x13400000 (Test Drive Unlimited's launch)
     * covers what a 512 MiB window would keep free. */
    alias_layout_with_gaps();
    alias_base = 0x13400000;
    alias_size = 0x1000000000;
    assert(!wine_nx_alias_window_reserve(0x20000000) && !reserved_count);
    /* A thread-local page within 64 GiB of the low addresses: the kernel may put
     * the next one there. */
    alias_layout_with_gaps();
    tls_override = 0x800000000;
    assert(!wine_nx_alias_window_reserve(0x10000000) && !reserved_count);

    /* Sizes that are no window's. */
    alias_layout_with_gaps();
    assert(!wine_nx_alias_window_reserve(0x18000000) && !wine_nx_alias_window_reserve(0x4000000) &&
           !wine_nx_alias_window_reserve(2 * WINE_NX_ALIAS_WINDOW_MAX) && !reserved_count);
    puts("Alias window: a larger window for a larger image, the same addresses kept free below it, or none passed");
}
/* What a 32-bit guest has left below 2 GB: a healthy launch, Test Drive
 * Unlimited's (the alias region from 0x13400000: 180 MB), The Witcher's (from
 * 0xa1c00000: all of the low 2 GB), and something mapped there. */
static void guest_room_tests(void)
{
    reset(0x8000000, WINE_NX_HOST_LIMIT);
    assert(wine_nx_guest_room_below(0x80000000) == 0x78000000);
    alias_base = 0x13400000;
    alias_size = 0x1000000000;
    assert(wine_nx_guest_room_below(0x80000000) == 180ull << 20);
    assert(wine_nx_guest_room_below(0x80000000) < WINE_NX_GUEST_ROOM_MIN);
    alias_base = 0xa1c00000;
    assert(wine_nx_guest_room_below(0x80000000) == 0x78000000);
    assert(wine_nx_guest_room_below(0x100000000) == 0xa1c00000 - 0x8000000);
    /* The stack region inside, and the heap across the limit. */
    alias_base = 0x1000000000;
    stack_base = 0x40000000;
    stack_size = 0x10000000;
    heap_base = 0x70000000;
    heap_size = 0x100000000;
    assert(wine_nx_guest_room_below(0x80000000) == 0x78000000 - 0x10000000 - 0x10000000);
    occupied_low = 1;
    assert(!wine_nx_guest_room_below(0x80000000));
    info_fail = 1;
    assert(!wine_nx_guest_room_below(0x80000000));
    puts("Guest room: the low 2 GB less the kernel's regions and mapped memory passed");
}
static void alias_window_tests(void)
{
    struct alias_layout layout;
    unsigned int tried;
    u64 base;

    alias_layout_with_gaps();
    virtmemLock();
    assert(alias_window_layout(&layout));
    assert(alias_window_choose(&layout, WINE_NX_ALIAS_WINDOW_SIZE, &base, &tried) && base == 0x400000000 && tried == 3);
    /* The heap over 4-36 GiB takes 16 and 32 GiB too: the first multiple of
     * 4 GiB past it that no region holds is 36 GiB. */
    heap_size = 0x800000000;
    assert(alias_window_layout(&layout));
    assert(alias_window_choose(&layout, WINE_NX_ALIAS_WINDOW_SIZE, &base, &tried) && base == 0x900000000);
    assert(base + WINE_NX_ALIAS_WINDOW_SIZE <= tls_override - 64 * ALIAS_GIB || base >= tls_override + 64 * ALIAS_GIB);
    occupied = 1;
    assert(!alias_window_choose(&layout, WINE_NX_ALIAS_WINDOW_SIZE, &base, &tried) && tried == 7 + 127 - 2 - 5);
    occupied = 0;
    info_fail = 1;
    assert(!alias_window_layout(&layout));
    info_fail = 0;
    virtmemUnlock();

    alias_layout_with_gaps();
    occupied = 1;
    assert(!wine_nx_alias_window_probe(report_window) && !mapped_count && logs == 1);
    alias_layout_with_gaps();
    info_fail = 1;
    assert(!wine_nx_alias_window_probe(report_window) && !mapped_count && logs == 1);
    alias_layout_with_gaps();
    map_fail = 1;
    assert(!wine_nx_alias_window_probe(report_window) && mapped_count == 1 && !mapped_address && logs == 3);
    alias_layout_with_gaps();
    permission_fail = 1;
    assert(!wine_nx_alias_window_probe(report_window) && !mapped_address && logs == 3);
    /* The reservation keeps the probe's choice for the rest of the process, once. */
    alias_layout_with_gaps();
    assert(wine_nx_alias_window_reserve(WINE_NX_ALIAS_WINDOW_SIZE) == 0x400000000 && reserved_count == 1);
    assert(reservation.base == 0x400000000 && reservation.size == WINE_NX_ALIAS_WINDOW_SIZE);
    assert(wine_nx_alias_window_reserve(WINE_NX_ALIAS_WINDOW_SIZE) == 0x400000000 && reserved_count == 1);
    larger_window_tests();
#ifdef __aarch64__
    alias_layout_with_gaps();
    assert(wine_nx_alias_window_probe(report_window) && mapped_count == 2 && !mapped_address && logs == 4);
    puts("Alias window: AArch64 execution at base + 0x400000 and a writable page at its top passed (mock SVCs)");
#endif
    puts("Alias window: base choice around heap, alias, stack and thread-local pages, reservation and failure cleanup passed");
}
static void *worker(void *unused)
{
    (void)unused;
    virtmemLock();
    assert(__wrap_virtmemFindAslr(0x1000, 0x1000));
    assert(__wrap_virtmemFindCodeMemory(0x1000, 0x1000));
    virtmemUnlock();
    return NULL;
}
int main(void)
{
    pthread_t workers[16];
    const u64 profiles[][2] = { {0x200000, 0x100000000}, {0x8000000, 0x1000000000},
                               {0x8000000, WINE_NX_HOST_LIMIT} };
    for (unsigned int i = 0; i < sizeof(profiles) / sizeof(profiles[0]); i++)
    {
        reset(profiles[i][0], profiles[i][1]);
        worker(NULL);
        assert(!wine_nx_low_window_probe(report));
        assert(!reserved_count && !mapped_count && logs == 1);
    }
    reset(WINE_NX_GUEST_BASE, WINE_NX_HOST_LIMIT);
    for (unsigned int i = 0; i < 16; i++) assert(!pthread_create(&workers[i], NULL, worker, NULL));
    for (unsigned int i = 0; i < 16; i++) assert(!pthread_join(workers[i], NULL));
    assert(reserved_count == 1 && find_count == 32);
    reset(WINE_NX_GUEST_BASE, WINE_NX_HOST_LIMIT);
    virtmemLock();
    info_fail = 1;
    assert(!__wrap_virtmemFindAslr(0x1000, 0x1000) && !find_count);
    info_fail = 0;
    reservation_fail = 1;
    assert(!__wrap_virtmemFindCodeMemory(0x1000, 0x1000) && !find_count);
    reservation_fail = 0;
    assert(__wrap_virtmemFindAslr(0x1000, 0x1000));
    virtmemUnlock();
    heap_base = 0x40000000;
    assert(!wine_nx_low_window_probe(report) && !mapped_count);
    heap_base = 0x1000000000;
    occupied = 1;
    assert(!wine_nx_low_window_probe(report) && !mapped_count);
    occupied = 0;
    query_fail = 1;
    assert(!wine_nx_low_window_probe(report) && !mapped_count);
    query_fail = 0;
    map_fail = 1;
    assert(!wine_nx_low_window_probe(report) && mapped_count == 1);
    map_fail = 0;
    permission_fail = 1;
    assert(!wine_nx_low_window_probe(report) && !mapped_address);
    permission_fail = 0;
#ifdef __aarch64__
    assert(wine_nx_low_window_probe(report));
    assert(!mapped_address);
    puts("Low window: AArch64 execution at 0x400000 and high-edge writable mapping passed (mock SVCs)");
#endif
    puts("Low window: stock profiles, reservation, concurrency and failure cleanup passed");
    alias_window_tests();
    guest_room_tests();
}
