from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'source/native_heap.c').read_text()
source = source.replace('#include <malloc.h>', '').replace('#include <sys/reent.h>', '')
fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include "heap_snapshot.h"
struct _reent { int _errno; };
static _Thread_local struct _reent reent;
#define _REENT (&reent)
#define mallinfo native_test_mallinfo
struct mallinfo { size_t arena, fordblks, keepcost, ordblks, uordblks; };
static unsigned char area[128 * 1048576] __attribute__((aligned(2097152)));
char *fake_heap_start = (char *)area, *fake_heap_end = (char *)area + sizeof(area);
static uintptr_t heap_break = (uintptr_t)area;
static size_t small_free;
static unsigned long mallinfo_calls;
static pthread_mutex_t mutex;
static _Thread_local unsigned int locks;
static _Thread_local unsigned int fail_allocations;
/* The spill (native_heap.c) is off in the tests written before it, which see
 * the reserve given back to a small request; its own test turns it on. */
static int spill_off = 1;
#define WINE_NX_BALLAST_SIZE (32 * (size_t)1048576)
#define WINE_NX_BALLAST_MARGIN (16 * (size_t)1048576)
struct horizon_heap_chunk *__malloc_av_[258];
static void __malloc_lock(struct _reent *r)
{ (void)r; assert(!pthread_mutex_lock(&mutex)); locks++; }
static void __malloc_unlock(struct _reent *r)
{ (void)r; assert(locks); locks--; assert(!pthread_mutex_unlock(&mutex)); }
void *__real__sbrk_r(struct _reent *r, ptrdiff_t increment)
{
    uintptr_t previous = heap_break;
    (void)r;
    assert(locks);
    if (increment > 0 && (size_t)increment > (uintptr_t)fake_heap_end - heap_break) return (void *)-1;
    assert(increment >= 0 || (size_t)-increment <= heap_break - (uintptr_t)fake_heap_start);
    heap_break += increment;
    return (void *)previous;
}
void *__real__memalign_r(struct _reent *r, size_t alignment, size_t size)
{ void *result = NULL; (void)r; if (fail_allocations) { fail_allocations--; return NULL; }
  if (posix_memalign(&result, alignment, size)) return NULL; return result; }
void *__real__malloc_r(struct _reent *r, size_t size)
{ (void)r; if (fail_allocations) { fail_allocations--; return NULL; } return malloc(size); }
void *__real__calloc_r(struct _reent *r, size_t count, size_t size)
{ (void)r; if (fail_allocations) { fail_allocations--; return NULL; } return calloc(count, size); }
void *__real__realloc_r(struct _reent *r, void *pointer, size_t size)
{ (void)r; if (fail_allocations) { fail_allocations--; return NULL; } return realloc(pointer, size); }
void __real__free_r(struct _reent *r, void *pointer) { (void)r; free(pointer); }
size_t __real__malloc_usable_size_r(struct _reent *r, void *pointer)
{ (void)r; return malloc_usable_size(pointer); }
struct mallinfo __real__mallinfo_r(struct _reent *r)
{
    (void)r;
    assert(locks);
    mallinfo_calls++;
    return (struct mallinfo){.arena = heap_break - (uintptr_t)fake_heap_start, .fordblks = small_free};
}
/* IMPLEMENTATION */
/* horizon.c's reclaim, as far as its locks go: it waits for
 * libnx's virtmemLock, as when a restored chunk's backing goes
 * (free_backing). Off but for reclaim_lock_order. */
static pthread_mutex_t virtmem = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t steps = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t step = PTHREAD_COND_INITIALIZER;
static int reclaim_model, reclaim_in, virtmem_had;
static void step_wait(int *flag)
{ assert(!pthread_mutex_lock(&steps)); while (!*flag) pthread_cond_wait(&step, &steps); pthread_mutex_unlock(&steps); }
static void step_set(int *flag)
{ assert(!pthread_mutex_lock(&steps)); *flag = 1; pthread_cond_broadcast(&step); pthread_mutex_unlock(&steps); }
size_t horizon_file_pages_native_reclaim(size_t size)
{
    (void)size;
    if (!reclaim_model) return 0;
    step_set(&reclaim_in);
    step_wait(&virtmem_had);
    assert(!pthread_mutex_lock(&virtmem));
    pthread_mutex_unlock(&virtmem);
    return 0;
}
/* libnx's threadCreate: virtmemLock, then its records from the heap. */
static void *thread_create(void *argument)
{
    (void)argument;
    assert(!pthread_mutex_lock(&virtmem));
    step_set(&virtmem_had);
    step_wait(&reclaim_in);
    __malloc_lock(_REENT);
    __malloc_unlock(_REENT);
    pthread_mutex_unlock(&virtmem);
    return NULL;
}
/* An aligned block refused, its reclaim waiting for virtmemLock while a
 * thread made holds that and wants the heap: no deadlock, the heap's lock
 * let go meanwhile (an earlier build hung RE2 so). */
static void reclaim_lock_order(void)
{
    pthread_t thread;

    reclaim_model = 1;
    alarm(20);
    assert(!pthread_create(&thread, NULL, thread_create, NULL));
    wine_nx_native_ballast_keep(1);
    assert(!__wrap__memalign_r(_REENT, 65536, 2 * sizeof(area)) && !locks);
    wine_nx_native_ballast_keep(0);
    assert(!pthread_join(thread, NULL));
    alarm(0);
    reclaim_model = 0;
    puts("native heap: a reclaim waiting for virtmemLock does not hold the heap");
}
static void check_available(void)
{
    struct wine_nx_native_heap_stats stats;
    __malloc_lock(_REENT);
    unsigned long calls = mallinfo_calls;
    size_t available = wine_nx_native_heap_free_lower_bound();
    assert(calls == mallinfo_calls);
    wine_nx_native_heap_stats(&stats);
    assert(stats.complete && stats.used <= stats.reserved && locks == 1);
    assert(available == stats.free + stats.gap);
    /* A refused backing's line: the same largest piece, the lock given back. */
    assert(wine_nx_native_heap_largest() == stats.largest && locks == 1);
    __malloc_unlock(_REENT);
}

static void available_bounds(void)
{
    void *p[3];
    size_t initial = sizeof(area);
    assert(wine_nx_native_heap_free_lower_bound() == initial);
    fake_heap_end = (char *)((uintptr_t)fake_heap_start + (UINT64_C(8) << 30));
    assert(wine_nx_native_heap_free_lower_bound() == (UINT64_C(8) << 30));
    uint64_t budget;
    assert(__wrap_os_get_available_system_memory(&budget) && budget == (UINT64_C(8) << 30));
    fake_heap_end = (char *)area + sizeof(area);
    for (unsigned int i = 0; i < 3; i++)
    {
        p[i] = __wrap__memalign_r(_REENT, 65536, 1048576);
        assert(p[i]);
    }
    assert(wine_nx_native_heap_free_lower_bound() == initial - 3 * 1048576);
    __wrap__free_r(_REENT, p[1]);
    assert(wine_nx_native_heap_free_lower_bound() == initial - 2 * 1048576);
    assert(__wrap__sbrk_r(_REENT, 65536) == fake_heap_start);
    small_free = 32768;
    unsigned long calls = mallinfo_calls;
    size_t available = wine_nx_native_heap_free_lower_bound();
    assert(calls == mallinfo_calls && available == initial - 2 * 1048576 - 65536);
    size_t lower;
    assert(wine_nx_native_heap_free_estimate(&lower) == available && lower == available);
    assert(wine_nx_native_heap_free_exact() == available + small_free);
    calls = mallinfo_calls;
    assert(wine_nx_native_heap_free_estimate(&lower) == available + small_free);
    wine_nx_native_heap_note_small_allocation(8192);
    assert(wine_nx_native_heap_free_estimate(&lower) == available + small_free - 8192 - 64);
    wine_nx_native_heap_note_small_allocation(small_free);
    assert(wine_nx_native_heap_free_estimate(&lower) == available && calls == mallinfo_calls);
    struct mallinfo info = __wrap__mallinfo_r(_REENT);
    assert(available + small_free == initial - info.arena + info.fordblks);
    check_available();
    small_free = 0;
    assert(__wrap__sbrk_r(_REENT, -65536) == fake_heap_start + 65536);
    __wrap__free_r(_REENT, p[0]);
    __wrap__free_r(_REENT, p[2]);
    assert(wine_nx_native_heap_free_lower_bound() == initial);
}

static void *worker(void *argument)
{
    unsigned int seed = (uintptr_t)argument + 1;
    unsigned char *live[32] = {0};
    size_t sizes[32] = {0};
    for (unsigned int iteration = 0; iteration < 40000; iteration++)
    {
        seed = seed * 1664525 + 1013904223;
        unsigned int slot = (seed >> 16) % 32;
        if (live[slot])
        {
            assert(live[slot][0] == (unsigned char)slot && live[slot][sizes[slot] - 1] == (unsigned char)slot);
            if (!(seed % 3))
            {
                size_t size = 1 + (seed >> 8) % (2 * 1048576);
                unsigned char *result = __wrap__realloc_r(_REENT, live[slot], size);
                if (result)
                {
                    assert(result[0] == (unsigned char)slot);
                    if (size >= sizes[slot]) assert(result[sizes[slot] - 1] == (unsigned char)slot);
                    live[slot] = result;
                    sizes[slot] = size;
                    result[size - 1] = slot;
                }
            }
            else { __wrap__free_r(_REENT, live[slot]); live[slot] = NULL; }
        }
        else
        {
            size_t size = 65536 + (seed >> 8) % (2 * 1048576);
            size_t alignment = (size_t)4096 << ((seed >> 6) % 10);
            live[slot] = __wrap__memalign_r(_REENT, alignment, size);
            if (live[slot])
            {
                assert(!((uintptr_t)live[slot] % alignment));
                assert(__wrap__malloc_usable_size_r(_REENT, live[slot]) >= size);
                sizes[slot] = size;
                live[slot][0] = live[slot][size - 1] = slot;
            }
        }
        if (!(iteration % 100)) check_available();
    }
    for (unsigned int i = 0; i < 32; i++) __wrap__free_r(_REENT, live[i]);
    return 0;
}
static void *small_heap_worker(void *argument)
{
    (void)argument;
    for (unsigned int iteration = 0; iteration < 40000; iteration++)
    {
        __malloc_lock(_REENT);
        void *p = __wrap__sbrk_r(_REENT, 65536);
        if (p != (void *)-1)
        {
            memset(p, 0xab, 65536);
            assert(__wrap__sbrk_r(_REENT, -65536) == (char *)p + 65536);
        }
        __malloc_unlock(_REENT);
    }
    return 0;
}
static void *allocation_worker(void *argument)
{
    (void)argument;
    for (unsigned int i = 0; i < 40000; i++)
    {
        uint64_t available;
        void *p = __wrap__calloc_r(_REENT, 2, 1 + i % 1024);
        assert(p);
        p = __wrap__realloc_r(_REENT, p, 8192);
        assert(p);
        assert(__wrap_os_get_available_system_memory(&available) && available <= sizeof(area));
        __wrap__free_r(_REENT, p);
    }
    return 0;
}
int main(void)
{
    pthread_t workers[9];
    pthread_mutexattr_t attributes;
    assert(!pthread_mutexattr_init(&attributes));
    assert(!pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE));
    assert(!pthread_mutex_init(&mutex, &attributes));
    assert(!pthread_mutexattr_destroy(&attributes));
    /* newlib's room for an aligned block is off in the tests written before
     * it, whose newlib here is the host's and never runs out; its own test
     * turns it on. */
    wine_nx_native_aligned_small = 0;
    for (unsigned int i = 0; i < 128; i++)
        __malloc_av_[2 * i + 2] = __malloc_av_[2 * i + 3] =
            (struct horizon_heap_chunk *)((char *)&__malloc_av_[2 * i + 2] - 2 * sizeof(size_t));
    available_bounds();
    for (uintptr_t i = 0; i < 4; i++) assert(!pthread_create(&workers[i], NULL, worker, (void *)i));
    assert(!pthread_create(&workers[4], NULL, small_heap_worker, NULL));
    for (unsigned int i = 5; i < 9; i++) assert(!pthread_create(&workers[i], NULL, allocation_worker, NULL));
    for (unsigned int i = 0; i < 9; i++) assert(!pthread_join(workers[i], NULL));
    assert(!heap.used && !heap.holes && heap.bottom == heap.count);
    assert(heap_break == (uintptr_t)fake_heap_start);
    void *p = __wrap__memalign_r(_REENT, 4096, 4096);
    assert(p && !owns_pointer(p));
    __wrap__free_r(_REENT, p);
    uint64_t available;
    unsigned long calls = mallinfo_calls;
    for (unsigned int i = 0; i < 10000; i++)
        assert(__wrap_os_get_available_system_memory(&available) && available == sizeof(area));
    assert(!small_used && calls == mallinfo_calls);
    p = __wrap__realloc_r(_REENT, NULL, 1024);
    assert(p && !owns_pointer(p));
    __wrap__free_r(_REENT, p);
    {
        /* The emergency reserve: taken with room to spare, given back when a
         * block does not fit, then the heap fills past it; taken again once
         * there is room. */
        unsigned int given, taken, n = 0;
        size_t largest;
        void *held[32];

        assert(wine_nx_native_ballast_tick(&given, &taken, &largest) && taken == 1 && !given);
        assert(!wine_nx_native_ballast_given());
        while (n < 32 && (held[n] = __wrap__memalign_r(_REENT, 2097152, 8 * 1048576))) n++;
        assert(ballast_given == 1 && !ballast && n * 8 > 128 - 32);
        /* A crash report sees it given back before the next tick, which the
         * [MEMUSE] copy (given) does not, and without the heap's lock. */
        assert(!given && !locks && wine_nx_native_ballast_given() == 1);
        assert(!wine_nx_native_ballast_tick(&given, &taken, &largest) && given == 1 && taken == 1);
        while (n) __wrap__free_r(_REENT, held[--n]);
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest) && taken == 2 && largest);
        assert(ballast_give(_REENT, 0) && !heap.used);
    }
    {
        /* Every way in gives the reserve back when the heap fails it, realloc
         * too, and counts the block once; a request that would not fit even
         * then leaves it held. */
        unsigned int given, taken;
        size_t largest;
        void *p, *q;

        assert(wine_nx_native_ballast_tick(&given, &taken, &largest));
        fail_allocations = 1;
        p = __wrap__malloc_r(_REENT, 64);
        assert(p && !ballast && !fail_allocations);
        __wrap__free_r(_REENT, p);
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest));
        fail_allocations = 1;
        p = __wrap__calloc_r(_REENT, 4, 16);
        assert(p && !ballast && !fail_allocations && !((unsigned char *)p)[63]);
        __wrap__free_r(_REENT, p);
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest));
        fail_allocations = 1;
        p = __wrap__memalign_r(_REENT, 64, 256);
        assert(p && !ballast && !fail_allocations && !((uintptr_t)p % 64));
        __wrap__free_r(_REENT, p);
        p = __wrap__malloc_r(_REENT, 16);
        assert(p && wine_nx_native_ballast_tick(&given, &taken, &largest));
        fail_allocations = 1;
        q = __wrap__realloc_r(_REENT, p, 4096);
        assert(q && !ballast && !fail_allocations);
        __wrap__free_r(_REENT, q);
        assert(!small_used);
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest));
        fail_allocations = 1;
        assert(!__wrap__malloc_r(_REENT, 256 * 1048576) && ballast && !fail_allocations);
        assert(!__wrap__memalign_r(_REENT, 2097152, 256 * 1048576) && ballast);
        assert(ballast_give(_REENT, 0) && !heap.used && !small_used);
    }
    {
        /* A request made under wine_nx_native_ballast_keep -- FEX's code
         * arenas -- fails without the reserve, which stays for the next
         * request outside it; keeps nest, and the size of the request the
         * reserve went to is noted. */
        unsigned int given, taken, kept;
        size_t largest, last;
        void *held[32], *p;
        unsigned int n = 0;

        assert(wine_nx_native_ballast_tick(&given, &taken, &largest));
        wine_nx_native_ballast_keep(1);
        wine_nx_native_ballast_keep(1);
        fail_allocations = 1;
        assert(!__wrap__malloc_r(_REENT, 64) && ballast && !fail_allocations);
        wine_nx_native_ballast_keep(0);
        fail_allocations = 1;
        assert(!__wrap__calloc_r(_REENT, 2, 32) && ballast && !fail_allocations);
        /* An arena's block, from the aligned heap, until the heap is full. */
        while (n < 32 && (held[n] = __wrap__memalign_r(_REENT, 2097152, 8 * 1048576))) n++;
        assert(ballast && n * 8 <= 128 - 32);
        wine_nx_native_ballast_keep(0);
        wine_nx_native_ballast_info(&last, &kept);
        assert(kept == 3);
        /* Outside it the reserve goes, to a block that fits then. */
        p = __wrap__memalign_r(_REENT, 2097152, 8 * 1048576);
        assert(p && !ballast);
        wine_nx_native_ballast_info(&last, &kept);
        assert(last == 8 * 1048576 && kept == 3);
        __wrap__free_r(_REENT, p);
        while (n) __wrap__free_r(_REENT, held[--n]);
        wine_nx_native_ballast_keep(0);  /* one too many does not wrap */
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest));
        fail_allocations = 1;
        p = __wrap__malloc_r(_REENT, 64);
        assert(p && !ballast);
        wine_nx_native_ballast_info(&last, &kept);
        assert(last == 64 && kept == 3);
        __wrap__free_r(_REENT, p);
        assert(!heap.used && !small_used);
    }
    {
        /* newlib out of room (Mewgenics, 53,765 refusals under 1 KB
         * with 88 MB free among the aligned blocks): a small request comes
         * from a slab of the aligned storage, sized and aligned to a power of
         * two, freed for the next one; calloc zeroes, realloc moves it back
         * to newlib, a large one is a block of its own; the reserve stays. */
        unsigned int given, taken, slabs;
        unsigned long long allocations;
        size_t largest;
        void *a, *b, *c, *d, *e;

        spill_off = 0;
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest) && ballast);
        fail_allocations = 1;
        a = __wrap__malloc_r(_REENT, 24);
        assert(a && owns_pointer(a) && ballast && !fail_allocations && !((uintptr_t)a % 32));
        assert(__wrap__malloc_usable_size_r(_REENT, a) == 32);
        memset(a, 0xab, 24);
        fail_allocations = 1;
        b = __wrap__malloc_r(_REENT, 24);
        assert(b && b != a && owns_pointer(b) && (uintptr_t)b / 65536 == (uintptr_t)a / 65536);
        wine_nx_native_spill_stats(&slabs, &allocations);
        assert(slabs == 1 && allocations == 2);
        __wrap__free_r(_REENT, b);
        fail_allocations = 1;
        c = __wrap__malloc_r(_REENT, 20);
        assert(c == b);
        fail_allocations = 1;
        d = __wrap__malloc_r(_REENT, 3000);
        assert(d && owns_pointer(d));
        memset(d, 0xff, 4096);
        __wrap__free_r(_REENT, d);
        fail_allocations = 1;
        e = __wrap__calloc_r(_REENT, 3, 1000);
        assert(e == d && !((unsigned char *)d)[2999] && __wrap__malloc_usable_size_r(_REENT, d) == 4096);
        fail_allocations = 1;
        e = __wrap__memalign_r(_REENT, 256, 100);
        assert(e && owns_pointer(e) && !((uintptr_t)e % 256));
        a = __wrap__realloc_r(_REENT, a, 4000);
        assert(a && !owns_pointer(a) && ((unsigned char *)a)[23] == (unsigned char)0xab);
        __wrap__free_r(_REENT, a);
        fail_allocations = 1;
        a = __wrap__malloc_r(_REENT, 40000);
        assert(a && owns_pointer(a) && __wrap__malloc_usable_size_r(_REENT, a) == 65536);
        __wrap__free_r(_REENT, a);
        __wrap__free_r(_REENT, c);
        __wrap__free_r(_REENT, d);
        __wrap__free_r(_REENT, e);
        wine_nx_native_spill_stats(&slabs, &allocations);
        assert(slabs == 3 && allocations == 7 && ballast && !locks);
        spill_off = 1;
    }
    {
        /* realloc of newlib's block with newlib out of room goes to a slab
         * too, before the reserve (Mesa's nv50_ir grew a list to 16 KB,
         * the reserve went for it, then NULL with 345 MB free). The old
         * block's contents come along, no more than it held nor than the new
         * one takes; it is freed and counted out; realloc(NULL) and a slab's
         * own block grown and shrunk stay right. */
        unsigned int given, taken;
        size_t largest;
        unsigned char *p, *q, *g[3];
        void *r;

        spill_off = 0;
        assert(wine_nx_native_ballast_tick(&given, &taken, &largest) && ballast);
        p = __wrap__malloc_r(_REENT, 8192);
        assert(p && !owns_pointer(p) && small_used);
        for (unsigned int i = 0; i < 8192; i++) p[i] = (unsigned char)(i * 7);
        fail_allocations = 1;
        q = __wrap__realloc_r(_REENT, p, 16384);
        assert(q && owns_pointer(q) && ballast && !fail_allocations && !((uintptr_t)q % 16));
        assert(__wrap__malloc_usable_size_r(_REENT, q) == 16384 && !small_used);
        for (unsigned int i = 0; i < 8192; i++) assert(q[i] == (unsigned char)(i * 7));
        memset(q + 8192, 0xee, 8192);
        __wrap__free_r(_REENT, q);
        /* Shrunk: no more than the new object takes. Three objects of 128
         * bytes in a row, the middle one freed for realloc, the last a guard. */
        for (unsigned int i = 0; i < 3; i++)
        {
            fail_allocations = 1;
            g[i] = __wrap__malloc_r(_REENT, 100);
            assert(g[i] && owns_pointer(g[i]) && __wrap__malloc_usable_size_r(_REENT, g[i]) == 128);
        }
        assert(g[1] == g[0] + 128 && g[2] == g[1] + 128);
        memset(g[2], 0x5a, 128);
        __wrap__free_r(_REENT, g[1]);
        p = __wrap__malloc_r(_REENT, 8192);
        memset(p, 0x33, 8192);
        fail_allocations = 1;
        q = __wrap__realloc_r(_REENT, p, 100);
        assert(q == g[1] && ballast && !small_used && q[99] == 0x33);
        for (unsigned int i = 0; i < 128; i++) assert(g[2][i] == 0x5a);
        /* realloc(NULL) as malloc: a slab, nothing copied nor freed. */
        fail_allocations = 1;
        r = __wrap__realloc_r(_REENT, NULL, 100);
        assert(r && owns_pointer(r) && ballast && !small_used);
        __wrap__free_r(_REENT, r);
        /* A slab's object grown in slabs, kept within its size, then a block
         * of its own past 32 KB, grown and shrunk in place or moved. */
        fail_allocations = 1;
        q = __wrap__realloc_r(_REENT, q, 3000);
        assert(q && owns_pointer(q) && __wrap__malloc_usable_size_r(_REENT, q) == 4096 && q[99] == 0x33);
        assert(__wrap__realloc_r(_REENT, q, 2500) == q);
        fail_allocations = 1;
        p = __wrap__realloc_r(_REENT, q, 40000);
        assert(p && owns_pointer(p) && p[99] == 0x33 && __wrap__malloc_usable_size_r(_REENT, p) == 65536);
        q = __wrap__realloc_r(_REENT, p, 200000);
        assert(q && q[99] == 0x33 && __wrap__malloc_usable_size_r(_REENT, q) == 4 * 65536);
        p = __wrap__realloc_r(_REENT, q, 70000);
        assert(p == q && p[99] == 0x33 && __wrap__malloc_usable_size_r(_REENT, p) == 2 * 65536);
        /* Size 0 frees, slab or newlib, without a slab or the reserve. */
        assert(!__wrap__realloc_r(_REENT, p, 0));
        p = __wrap__malloc_r(_REENT, 64);
        assert(p && small_used && !__wrap__realloc_r(_REENT, p, 0));
        assert(!small_used && ballast);
        __wrap__free_r(_REENT, g[0]);
        __wrap__free_r(_REENT, g[2]);
        assert(!small_used && ballast && !locks);
        /* A crash report says which heap refused last: newlib's (and its
         * slabs), or the aligned storage. */
        spill_off = 1;
        wine_nx_native_ballast_keep(1);
        fail_allocations = 1;
        assert(!__wrap__malloc_r(_REENT, 64) && !wine_nx_native_heap_refused_aligned());
        assert(!__wrap__memalign_r(_REENT, 2097152, 256 * 1048576) && wine_nx_native_heap_refused_aligned());
        p = __wrap__malloc_r(_REENT, 16);
        fail_allocations = 1;
        assert(p && !__wrap__realloc_r(_REENT, p, 4096) && !wine_nx_native_heap_refused_aligned());
        wine_nx_native_ballast_keep(0);
        __wrap__free_r(_REENT, p);
        assert(!small_used && ballast && !locks);
    }
    {
        /* An aligned block the aligned storage has no room for comes from
         * newlib's free room before the reserve goes (RE2 on VKD3D:
         * 5 MB refused with 133 MB of newlib's free); it is
         * newlib's to free and counted as its. With newlib out of room the
         * reserve goes as before; off, newlib is not asked. */
        unsigned int tried, taken;
        unsigned char *p;

        assert(ballast && !small_used);
        wine_nx_native_aligned_small = 1;
        p = __wrap__memalign_r(_REENT, 65536, 2 * sizeof(area));
        assert(p && !owns_pointer(p) && !((uintptr_t)p % 65536) && ballast && !locks);
        assert(small_used >= 2 * sizeof(area));
        p[0] = 1;
        p[2 * sizeof(area) - 1] = 2;
        wine_nx_native_aligned_small_stats(&tried, &taken);
        assert(tried == 1 && taken == 1);
        __wrap__free_r(_REENT, p);
        assert(!small_used);
        /* newlib refuses too: the reserve, kept here, then NULL. */
        wine_nx_native_ballast_keep(1);
        fail_allocations = 1;
        assert(!__wrap__memalign_r(_REENT, 65536, 2 * sizeof(area)) && !fail_allocations);
        wine_nx_native_aligned_small_stats(&tried, &taken);
        assert(tried == 2 && taken == 1 && wine_nx_native_heap_refused_aligned());
        /* A block the aligned storage has room for is its own, newlib not asked. */
        p = __wrap__memalign_r(_REENT, 65536, 65536);
        assert(p && owns_pointer(p));
        __wrap__free_r(_REENT, p);
        wine_nx_native_aligned_small_stats(&tried, &taken);
        assert(tried == 2);
        /* Off: newlib not asked. */
        wine_nx_native_aligned_small = 0;
        assert(!__wrap__memalign_r(_REENT, 65536, 2 * sizeof(area)));
        wine_nx_native_aligned_small_stats(&tried, &taken);
        assert(tried == 2 && taken == 1);
        wine_nx_native_ballast_keep(0);
        assert(ballast && !small_used && !locks);
        puts("native heap: an aligned block with no room among the aligned blocks comes from newlib's free room");
    }
#ifdef WINE_NX_SHADER_ALLOC_CACHE
    shader_alloc_cache_tests();
#endif
    reclaim_lock_order();
    pthread_mutex_destroy(&mutex);
    puts("native heap: concurrent allocation, resize, free, break and scan-free budget tests passed");
}
'''
cache_flags = []
if os.environ.get('SHADER_ALLOC_CACHE') == '1':
    cache_flags = ['-DWINE_NX_SHADER_ALLOC_CACHE']
    source += r'''
#include "shader_alloc_cache.c"
'''
    source += (root / 'tests/shader_alloc_cache.c').read_text()
spill_switch = '    result = spill_alloc_locked( size, alignment );'
assert source.count(spill_switch) == 1
source = source.replace(spill_switch, '    result = spill_off ? NULL : spill_alloc_locked( size, alignment );')
work = Path(tempfile.mkdtemp(prefix='autorun-native-heap-'))


def run(name, text):
    unit, binary = work / (name + '.c'), work / name
    unit.write_text(fixture.replace('/* IMPLEMENTATION */', text))
    subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-pthread',
                    '-fsanitize=' + os.environ.get('SANITIZE', 'address,undefined'), *cache_flags,
                    '-I', str(root / 'source'), str(unit), '-o', str(binary)], check=True)
    return subprocess.run([str(binary)], capture_output=True, text=True).returncode


assert run('heap', source) == 0, 'native heap'
print('native heap: allocation, reserve and its keep passed')
# The reserve kept from FEX's code arenas (fex_jit.c); each mutant must fail.
mutants = {
    'keep ignored': ('    if (ballast_keep_depth)\n    {\n', '    if (0)\n    {\n'),
    'keeps do not nest': ('    if (keep) ballast_keep_depth++;', '    if (keep) ballast_keep_depth = 1;'),
    'one keep(0) too many wraps': ('    else if (ballast_keep_depth) ballast_keep_depth--;', '    else ballast_keep_depth--;'),
    'request the reserve went to not noted': ('    ballast_last_request = size;\n', ''),
    'refusals not counted': ('        ballast_kept++;\n', ''),
    'malloc never spills': ('    if (!result && !allocation_depth && size && (result = spill_alloc( size, 16 ))) return result;\n', ''),
    'a spilled block freed as a block': ('    if ((slab = spill_slab_locked( pointer ))) spill_free_locked',
                                         '    if ((slab = spill_slab_locked( pointer )) && 0) spill_free_locked'),
    'slab not marked': ('        spill_class[((uintptr_t)slab - heap.base) / BACKING_UNIT] = (unsigned char)(c + 1);\n', ''),
    'calloc spill not zeroed': ('(result = spill_alloc( count * size, 16 )))\n    {\n        memset( result, 0, count * size );',
                                '(result = spill_alloc( count * size, 16 )))\n    {\n'),
    # realloc of newlib's block: slabs before the reserve, copy and free right.
    'realloc never spills': ('        if (!result && size && !allocation_depth && (result = spill_alloc( size, 16 )))\n',
                             '        if (0)\n'),
    'realloc gives the reserve before a slab': (
        '        if (!result && size && !allocation_depth && (result = spill_alloc( size, 16 )))\n',
        '        if (!result && size && !allocation_depth && ballast_give( reent, size ))\n'
        '            return wine_nx_native_realloc( reent, pointer, size );\n'
        '        if (!result && size && !allocation_depth && (result = spill_alloc( size, 16 )))\n'),
    'realloc copies all the old block': ('                memcpy( result, pointer, size < usable ? size : usable );\n',
                                         '                memcpy( result, pointer, usable );\n'),
    'realloc copies the chunk word too': ('                size_t usable = previous - sizeof(size_t);\n                memcpy',
                                          '                size_t usable = previous;\n                memcpy'),
    'realloc keeps the old block': (
        'size < usable ? size : usable );\n                __wrap__free_r( reent, pointer );\n            }\n            return result;',
        'size < usable ? size : usable );\n            }\n            return result;'),
    # newlib's free room for an aligned block, before the reserve.
    'newlib never asked for an aligned block': ('        result = __real__memalign_r( reent, alignment, size );\n        allocation_depth--;\n        if (result)\n        {\n            aligned_small_taken++;',
                                                '        result = NULL;\n        allocation_depth--;\n        if (result)\n        {\n            aligned_small_taken++;'),
    'an aligned block from newlib not counted': ('            __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );\n            __malloc_unlock( reent );\n            return result;',
                                                 '            __malloc_unlock( reent );\n            return result;'),
    'the switch not read': ('!allocation_depth && wine_nx_native_aligned_small)', '!allocation_depth)'),
    'the lock kept on success': ('            aligned_small_taken++;\n            __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );\n            __malloc_unlock( reent );\n',
                                 '            aligned_small_taken++;\n            __atomic_fetch_add( &small_used, small_allocation_size( reent, result ), __ATOMIC_RELAXED );\n'),
    'tries not counted': ('        aligned_small_tried++;\n', ''),
    'aligned storage refusal said as newlib\'s': ('        note_refusal( size, 1 );', '        note_refusal( size, 0 );'),
    # the aligned storage gave file pages up holding the heap
    'reclaim under the heap\'s lock': ('        __malloc_unlock( reent );\n        file_pages_give( size );\n'
                                       '        __malloc_lock( reent );\n',
                                       '        file_pages_give( size );\n'),
}


def give_under_lock(text):
    """The first call of file_pages_give made with the heap's lock held, by
    the order of lock and unlock in each function, or None."""
    depth = 0
    for number, line in enumerate(text.split('\n'), 1):
        if line.startswith('}'):
            depth = 0
        depth += line.count('__malloc_lock(') - line.count('__malloc_unlock(')
        if 'file_pages_give(' in line and not line.startswith('static int file_pages_give(') and depth:
            return number
    return None


assert give_under_lock(source) is None, f'file pages given up under the heap\'s lock, line {give_under_lock(source)}'
held = mutants['reclaim under the heap\'s lock']
assert give_under_lock(source.replace(*held)) is not None, 'static mutant survived: reclaim under the heap\'s lock'
print('native heap: file pages are never given up under the heap\'s lock (static)')
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    assert run('mutant', source.replace(old, new)) != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'native heap check passed; scratch in {work}')
