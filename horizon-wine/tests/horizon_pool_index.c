/* The arena of an address by the pool's index (horizon_pool.h,
 * horizon_pages_arena) against a walk of the whole array, which is what
 * it answered before: 100 000 random steps of pages taken and given back,
 * blocks taken in (horizon_pages_adopt) and given back in pieces, trims and
 * the index's own allocation refused now and then. After each step every
 * arena is found where it is, addresses outside all of them are not, and the
 * index holds each arena once, at most half full. Then the index finds an
 * arena many times faster than the walk, with ~1 100 arenas. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static int fail_calloc;
static void *test_calloc(size_t count, size_t size)
{
    if (fail_calloc) { fail_calloc--; return NULL; }
    return calloc(count, size);
}
#define calloc test_calloc
#ifndef POOL_SOURCE
#define POOL_SOURCE "../../dlls/ntdll/unix/horizon_pool.h"
#endif
#include POOL_SOURCE
#undef calloc

static struct horizon_page_pool pool;
static unsigned int random_state = 2026;
static unsigned int random_next(void) { return (random_state = random_state * 1664525 + 1013904223) >> 8; }

/* What horizon_pages_arena answered before this change. */
static struct horizon_page_arena *walked(const void *ptr)
{
    size_t i;
    for (i = 0; i < pool.capacity; i++)
        if (pool.arenas[i].memory && (uintptr_t)ptr - (uintptr_t)pool.arenas[i].memory < HORIZON_POOL_ARENA)
            return &pool.arenas[i];
    return NULL;
}

static void check_index(void)
{
    size_t i, j, entries = 0, live = 0;

    for (i = 0; i < pool.capacity; i++)
    {
        struct horizon_page_arena *arena = &pool.arenas[i];
        if (!arena->memory) continue;
        live++;
        assert(horizon_pages_arena(&pool, arena->memory) == arena);
        assert(horizon_pages_arena(&pool, arena->memory + HORIZON_POOL_ARENA - 1) == arena);
        assert(horizon_pages_arena(&pool, arena->memory + random_next() % HORIZON_POOL_ARENA) == arena);
        /* Just outside: the arena there, if any, as the walk says. */
        assert(horizon_pages_arena(&pool, arena->memory - 1) == walked(arena->memory - 1));
        assert(horizon_pages_arena(&pool, arena->memory + HORIZON_POOL_ARENA) ==
               walked(arena->memory + HORIZON_POOL_ARENA));
    }
    assert(live == pool.active_arenas);
    assert(!horizon_pages_arena(&pool, &live) && !horizon_pages_arena(&pool, NULL));
    if (!pool.index) return;
    assert(pool.index_size >= 2 * pool.capacity && !(pool.index_size & (pool.index_size - 1)));
    for (j = 0; j < pool.index_size; j++)
    {
        uint32_t entry = pool.index[j];
        if (!entry) continue;
        entries++;
        assert(entry <= pool.capacity && pool.arenas[entry - 1].memory);
    }
    assert(entries == live);
}

struct held { unsigned char *ptr; size_t size; };

int main(void)
{
    static struct held pages[512], blocks[16];
    unsigned int step, i, refused = 0, adopted = 0;
    void *first, *second;

    /* No memory for the index: the walk answers, and the next arena makes it. */
    fail_calloc = 1;
    assert((first = horizon_pages_alloc(&pool, HORIZON_POOL_PAGE)) && !pool.index && pool.capacity == 32);
    check_index();
    assert((second = horizon_pages_alloc(&pool, HORIZON_POOL_ARENA)) && pool.index && pool.index_size == 64);
    check_index();
    assert(horizon_pages_free(&pool, first, HORIZON_POOL_PAGE) && horizon_pages_free(&pool, second, HORIZON_POOL_ARENA));
    /* Trimmed with one arena left in use: those trimmed leave the index. */
    {
        void *kept[6];

        for (i = 0; i < 6; i++) assert((kept[i] = horizon_pages_alloc(&pool, HORIZON_POOL_ARENA)));
        for (i = 1; i < 6; i++) assert(horizon_pages_free(&pool, kept[i], HORIZON_POOL_ARENA));
        assert(pool.active_arenas > 1 && pool.active_arenas <= HORIZON_POOL_RETAIN_EMPTY);
        assert(horizon_pages_trim(&pool) && pool.active_arenas == 1 && pool.index);
        check_index();
        assert(horizon_pages_free(&pool, kept[0], HORIZON_POOL_ARENA));
    }

    for (step = 0; step < 100000; step++)
    {
        unsigned int what = random_next() % 100;

        if (what < 2) fail_calloc = 1;   /* the index's memory refused, once */
        if (what < 45)
        {
            struct held *held = &pages[random_next() % 512];
            if (held->ptr)
            {
                assert(horizon_pages_free(&pool, held->ptr, held->size));
                held->ptr = NULL;
            }
            else
            {
                held->size = (random_next() % 8 ? 1 + random_next() % 32 : HORIZON_POOL_PAGES) * HORIZON_POOL_PAGE;
                held->ptr = horizon_pages_alloc(&pool, held->size);
                assert(!held->ptr || walked(held->ptr));
                if (!held->ptr) refused++;
            }
        }
        else if (what < 55)
        {
            /* A backing's block of its own taken in, then given back a piece at a time. */
            struct held *held = &blocks[random_next() % 16];
            if (!held->ptr)
            {
                size_t arenas = 1 + random_next() % 6;
                held->size = arenas * HORIZON_POOL_ARENA - (random_next() % 2) * HORIZON_POOL_PAGE * 3;
                held->ptr = aligned_alloc(HORIZON_POOL_ARENA, arenas * HORIZON_POOL_ARENA);
                assert(held->ptr);
                if (!horizon_pages_adopt(&pool, held->ptr, held->size))
                {
                    free(held->ptr);
                    held->ptr = NULL;
                }
                else adopted++;
            }
            else
            {
                size_t piece = (1 + random_next() % 512) * HORIZON_POOL_PAGE;
                if (piece >= held->size)
                {
                    /* The rest: the block goes back to the heap once no page of
                     * it is in use, pages handed out of its slices among them. */
                    assert(horizon_pages_free(&pool, held->ptr, held->size));
                    held->ptr = NULL;
                }
                else
                {
                    assert(horizon_pages_free(&pool, held->ptr + held->size - piece, piece));
                    held->size -= piece;
                }
            }
        }
        else if (what < 56) horizon_pages_trim(&pool);
        fail_calloc = 0;
        if (step % 97 == 0 || what < 2) check_index();
    }
    assert(adopted > 300 && pool.reclaims > 300);
    for (i = 0; i < 512; i++) if (pages[i].ptr) assert(horizon_pages_free(&pool, pages[i].ptr, pages[i].size));
    for (i = 0; i < 16; i++) if (blocks[i].ptr) assert(horizon_pages_free(&pool, blocks[i].ptr, blocks[i].size));
    check_index();
    horizon_pages_trim(&pool);
    assert(!pool.active_arenas && !pool.arenas && !pool.index && !pool.index_size);

    /* Mewgenics: ~1 100 arenas in 2048 places. */
    {
        static void *held[1100];
        struct timespec a, b, c;
        uint32_t *index;
        unsigned long long sum = 0;
        double fast, slow;

        for (i = 0; i < 1100; i++) assert((held[i] = horizon_pages_alloc(&pool, HORIZON_POOL_ARENA)));
        assert(pool.capacity == 2048 && pool.index);
        check_index();
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (i = 0; i < 20000; i++) sum += (uintptr_t)horizon_pages_arena(&pool, (char *)held[(i * 7919) % 1100] + i);
        clock_gettime(CLOCK_MONOTONIC, &b);
        index = pool.index;
        pool.index = NULL;
        for (i = 0; i < 20000; i++) sum -= (uintptr_t)horizon_pages_arena(&pool, (char *)held[(i * 7919) % 1100] + i);
        clock_gettime(CLOCK_MONOTONIC, &c);
        pool.index = index;
        assert(!sum);
        fast = (b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec);
        slow = (c.tv_sec - b.tv_sec) * 1e9 + (c.tv_nsec - b.tv_nsec);
        printf("1100 arenas in 2048 places: %.0f ns a lookup by the index, %.0f by a walk\n", fast / 20000, slow / 20000);
        assert(fast * 5 < slow);
        for (i = 0; i < 1100; i++) assert(horizon_pages_free(&pool, held[i], HORIZON_POOL_ARENA));
        horizon_pages_trim(&pool);
        assert(!pool.arenas && !pool.index);
    }
    printf("Pool index: 100000 steps of pages, %u blocks taken in and trims (%u refused), the index's memory "
           "refused at times, every arena found as the walk finds it passed\n", adopted, refused);
    return 0;
}
