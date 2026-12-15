/* Where map_view (dlls/ntdll/unix/virtual.c) puts a view without an address:
 * horizon_view_goes_high and the branch of map_view that uses it, cut out of
 * virtual.c by check_va_pack.py into VIEW_HIGH_SOURCE and VIEW_BRANCH_SOURCE,
 * with Wine's mapping functions replaced by ones that say which was asked.
 *
 * Mewgenics with 64 MB pools would fill the 2 GB Wine keeps
 * reserved below 4 GB for a 64-bit high-entropy ASLR program, and leave
 * nothing there for zero_bits.
 *
 * A 64-bit program's view of 2 MB and more (large, from
 * horizon_large_view_aligned) goes on 2 MB in the free space above, never
 * below 4 GB, and on 64 KB when there is no room for one on 2 MB. */
#define __SWITCH__ 1
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef int BOOL;
typedef uintptr_t ULONG_PTR;
typedef unsigned int NTSTATUS;
#define FALSE 0
#define TRUE 1
#define STATUS_NO_MEMORY 0xc0000017
#define STATUS_INVALID_PARAMETER 0xc000000d
#define ROUND_SIZE(addr, size, mask) (((size_t)(size) + ((uintptr_t)(addr) & (mask)) + (mask)) & ~(size_t)(mask))
#define TRACE(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define ERR(...) do { if (0) printf(__VA_ARGS__); } while (0)
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif

#define MB ((size_t)1 << 20)
#define RESERVED_AT ((void *)0x80000000)     /* the reserved area from 0x7ffe0000 */
#define FREE_LOW_AT ((void *)0x20000000)
#define HIGH_AT ((void *)0x2000000000ULL)

static const ULONG_PTR limit_4g = 0x100000000ULL;
static const size_t host_page_mask = 0xfff;
static int is_win64 = 1, wow64, aslr = 1;
static void *address_space_start = (void *)0x10000;
static void *host_addr_space_limit = (void *)0x8000000000ULL;
static void *user_space_limit = (void *)0x8000000000ULL;
static int reserved_room, high_room;
static size_t high_most = ~(size_t)0;   /* the largest anon_mmap_alloc that finds room */
static size_t reserved_align, anon_size, trim_align;
static unsigned int reserved_calls, free_calls, anon_calls;
#define HORIZON_LARGE_VIEW ((size_t)2 << 20)
static BOOL large;
unsigned int wine_nx_large_views[2];

static BOOL is_wow64(void) { return wow64; }
static BOOL use_aslr(void) { return aslr; }

static void *map_reserved_area(void *start, void *end, size_t size, int top_down, int prot, size_t align)
{
    uintptr_t low = (uintptr_t)start > 0x7ffe0000 ? (uintptr_t)start : 0x7ffe0000;
    uintptr_t high = (uintptr_t)end < limit_4g ? (uintptr_t)end : limit_4g;

    (void)top_down; (void)prot;
    reserved_calls++;
    reserved_align = align;
    if (!reserved_room || high <= low || high - low < size)
    {
        errno = EINVAL;   /* as anon_mmap_fixed refusing, or anything else on the way */
        return NULL;
    }
    return RESERVED_AT;
}

static void *map_free_area(void *start, void *end, size_t size, int top_down, int prot, size_t align)
{
    (void)start; (void)end; (void)size; (void)top_down; (void)prot; (void)align;
    free_calls++;
    return FREE_LOW_AT;
}

static void *anon_mmap_alloc(size_t size, int prot)
{
    (void)prot;
    anon_calls++;
    anon_size = size;
    if (high_room && size <= high_most) return HIGH_AT;
    errno = ENOMEM;
    return MAP_FAILED;
}

static BOOL is_beyond_limit(const void *addr, size_t size, const void *limit)
{
    return (uintptr_t)addr + size > (uintptr_t)limit;
}

static size_t unmap_area_above_user_limit(void *addr, size_t size) { (void)addr; (void)size; return 0; }
static void *unmap_extra_space(void *ptr, size_t total, size_t wanted, size_t align)
{
    (void)total; (void)wanted;
    trim_align = align;
    return ptr;
}

#include VIEW_HIGH_SOURCE

int horizon_virtmem_large_high;

static NTSTATUS place(size_t size, ULONG_PTR limit_low, ULONG_PTR limit_high, int top_down, void **ret)
{
    size_t align_mask = 0xffff;
    int unix_prot = PROT_READ | PROT_WRITE;
    NTSTATUS status = 0;
    void *ptr;

    reserved_calls = free_calls = anon_calls = 0;
    {
#include VIEW_BRANCH_SOURCE
    }
done:
    *ret = ptr;
    return status;
}

static void *placed(size_t size, ULONG_PTR limit_high, int top_down)
{
    void *ptr = NULL;

    assert(!place(size, 0, limit_high, top_down, &ptr));
    return ptr;
}

int main(void)
{
    void *ptr;

    reserved_room = high_room = 1;

    /* Before the game arms it, and with no-va-pack.txt: below 4 GB first, as always. */
    assert(placed(64 * MB, 0, 0) == RESERVED_AT && !anon_calls);

    horizon_virtmem_large_high = 1;
    /* A 64 MB pool of a 64-bit ASLR program: above, the area below not even looked at. */
    assert(placed(64 * MB, 0, 0) == HIGH_AT && !reserved_calls && anon_calls == 1);
    assert(placed(32 * MB, 0, 0) == HIGH_AT && !reserved_calls);
    /* Small views keep the area below. */
    assert(placed(32 * MB - 64 * 1024, 0, 0) == RESERVED_AT && !anon_calls);
    assert(placed(1 * MB, 0, 0) == RESERVED_AT && !anon_calls);
    /* zero_bits and other limits below 4 GB: there, however large. */
    assert(placed(64 * MB, limit_4g - 1, 0) == RESERVED_AT && !anon_calls);
    assert(placed(64 * MB, 0x7fffffff, 0) == FREE_LOW_AT && !anon_calls);   /* below 2 GB: free area */
    /* Top-down asks for the top of the range, as it did. */
    assert(placed(64 * MB, 0, 1) == RESERVED_AT && !anon_calls);
    /* A WoW64 process or one without high-entropy ASLR: below 4 GB first, as on Windows. */
    wow64 = 1;
    assert(placed(64 * MB, 0, 0) == RESERVED_AT && !anon_calls);
    wow64 = 0;
    aslr = 0;
    assert(placed(64 * MB, 0, 0) == RESERVED_AT && !anon_calls);
    aslr = 1;
    /* An address space of 4 GB has nothing above. */
    host_addr_space_limit = (void *)limit_4g;
    assert(placed(64 * MB, 0, 0) == RESERVED_AT && !anon_calls);
    host_addr_space_limit = user_space_limit;

    /* No room above: the area below is the last resort, not a failure. */
    high_room = 0;
    assert(placed(64 * MB, 0, 0) == RESERVED_AT && anon_calls == 1 && reserved_calls == 1);
    reserved_room = 0;
    assert(place(64 * MB, 0, 0, 0, &ptr) == STATUS_NO_MEMORY);   /* and so [VA] out of address space */
    /* Below full, room above: above, whether the switch is on or off. */
    high_room = 1;
    assert(placed(64 * MB, 0, 0) == HIGH_AT);
    horizon_virtmem_large_high = 0;
    assert(placed(64 * MB, 0, 0) == HIGH_AT && reserved_calls == 1);
    (void)free_calls;

    /* A view of 2 MB and more of a 64-bit program, on 2 MB above 4 GB. */
    reserved_room = high_room = 1;
    horizon_virtmem_large_high = 1;
    large = 1;
    assert(placed(64 * MB, 0, 0) == HIGH_AT && anon_size == 66 * MB && trim_align == 2 * MB - 1 &&
           wine_nx_large_views[0] == 1 && !wine_nx_large_views[1]);
    /* Below 4 GB it keeps Wine's 64 KB: the area is not filled with gaps. */
    assert(placed(4 * MB, 0, 0) == RESERVED_AT && reserved_align == 0xffff && wine_nx_large_views[0] == 1);
    /* Below full: above on 2 MB. */
    reserved_room = 0;
    assert(placed(4 * MB, 0, 0) == HIGH_AT && anon_size == 6 * MB && trim_align == 2 * MB - 1 &&
           wine_nx_large_views[0] == 2);
    /* No room for one on 2 MB: on 64 KB, counted, not a failure. */
    high_most = 64 * MB + 64 * 1024;
    assert(placed(64 * MB, 0, 0) == HIGH_AT && anon_calls == 2 && anon_size == 64 * MB + 64 * 1024 &&
           trim_align == 0xffff && wine_nx_large_views[0] == 2 && wine_nx_large_views[1] == 1);
    high_most = ~(size_t)0;
    large = 0;
    assert(placed(64 * MB, 0, 0) == HIGH_AT && anon_size == 64 * MB + 64 * 1024 && trim_align == 0xffff);

    printf("map_view: large views of a 64-bit ASLR program above 4 GB, the rest as before; views of 2 MB and "
           "more on 2 MB above 4 GB only, on 64 KB when there is no room\n");
    return 0;
}
