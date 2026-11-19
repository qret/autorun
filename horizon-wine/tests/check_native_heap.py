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
#ifdef WINE_NX_SHADER_ALLOC_CACHE
    shader_alloc_cache_tests();
#endif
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
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    assert run('mutant', source.replace(old, new)) != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'native heap check passed; scratch in {work}')
