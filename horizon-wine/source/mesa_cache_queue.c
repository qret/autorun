/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * What Mesa's shader cache still has to write.
 *
 * Mesa does not write a compiled shader to its cache on the card at once:
 * disk_cache_put copies it into a job of the cache's queue, and the queue's
 * disk$ workers append it to foz_cache.foz and its index later
 * (disk_cache.c, cache_put; fossilize_db.c, foz_write_entry). The queue has
 * no limit and keeps what it holds in memory only. When the program ends the
 * runtime ends Mesa's workers (runtime.c, stop_mesa_workers ->
 * util_queue_kill_all_threads), and a worker past its queue's thread count
 * leaves without taking another job: what was queued then was lost, and the
 * next run compiled it again -- Queen's Domain built 2210 of its 2953 shaders
 * again after a run that ended badly.
 *
 * So the jobs are counted, wrapped where Mesa's objects call across files
 * (CMakeLists.txt: --wrap=disk_cache_put, --wrap=util_queue_add_job,
 * --wrap=foz_write_entry; Mesa is linked statically). Only a put that Mesa
 * queued counts: disk_cache_put leaves without a job when the cache has no
 * queue (its folder could not be opened: disk_cache_type_create, path_fail)
 * or no memory for the job (create_put_job), and before the first build
 * such puts were counted and never done, so every exit waited its 15 s and
 * the prebuild's back pressure waited for ever. The job's own
 * function is run through mesa_cache_job_done, which counts it done whatever
 * the cache's kind or the write's result: one file, many files, a header that
 * could not be made. Before the workers end the runtime waits for the
 * difference to be gone, a few seconds at most, and less when the workers
 * write nothing for MESA_CACHE_DRAIN_STALL_MS (wine_nx_mesa_cache_drain);
 * [PROGRESS] shows it while the game runs. shader-cache-written-at-exit=false
 * in settings.json leaves the queue as it was before.
 *
 * The bytes the queue holds -- the copy of the shader each job keeps
 * (disk_cache.c, create_put_job) -- are counted too, for the shader
 * prebuild's back pressure (pipeline_prebuild.c, pb_back_pressure). Mesa's
 * queue has four disk$ workers, so jobs end out of order: each job's size is
 * kept under the job's address and taken off when it is done, before Mesa
 * frees the job. Past MESA_CACHE_TRACKED_MAX jobs not done yet the rest go
 * uncounted in bytes (wine_nx_mesa_cache_untracked).
 *
 * Mesa's own declarations are not included: only the pointers pass through. */
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <unistd.h>
#endif

struct disk_cache;
struct cache_item_metadata;
struct foz_db;
struct util_queue;
struct util_queue_fence;
typedef void (*mesa_queue_execute)( void *job, void *gdata, int thread_index );

unsigned int wine_nx_mesa_cache_puts, wine_nx_mesa_cache_done, wine_nx_mesa_cache_failed;
/* shader-cache-written-at-exit (runtime.c). */
int wine_nx_mesa_cache_write_out = 1;
/* Jobs whose bytes were not counted: the table below was full. */
unsigned int wine_nx_mesa_cache_untracked;
/* The last wait ended because the workers wrote nothing for a while. */
int wine_nx_mesa_cache_stalled;

/* The jobs not done yet, by address: open addressing, linear probing, a
 * quarter of it always empty. */
#define MESA_CACHE_TABLE        4096  /* a power of two */
#define MESA_CACHE_TRACKED_MAX  (MESA_CACHE_TABLE / 4 * 3)
struct mesa_cache_entry
{
    uint64_t key;   /* 0: empty */
    size_t   size;
};
static struct mesa_cache_entry mesa_cache_table[MESA_CACHE_TABLE];
static unsigned int mesa_cache_tracked;
static unsigned long long mesa_cache_bytes;
static pthread_mutex_t mesa_cache_lock = PTHREAD_MUTEX_INITIALIZER;
/* Mesa's cache_put, the function every put's job runs; its jobs are given
 * mesa_cache_job_done instead. */
static mesa_queue_execute mesa_cache_put_job;
/* Set by disk_cache_put for the job it queues on this thread: the shader's
 * size, plus one. */
static __thread size_t mesa_cache_putting;

static uint64_t mesa_cache_key( const void *job )
{
    uint64_t hash = (uint64_t)(uintptr_t)job * 0x9e3779b97f4a7c15ull;

    hash ^= hash >> 29;
    return hash ? hash : 1;
}

static void mesa_cache_track( const void *job, size_t size )
{
    uint64_t k = mesa_cache_key( job );
    unsigned int i = (unsigned int)k & (MESA_CACHE_TABLE - 1);

    pthread_mutex_lock( &mesa_cache_lock );
    if (mesa_cache_tracked >= MESA_CACHE_TRACKED_MAX)
        __atomic_add_fetch( &wine_nx_mesa_cache_untracked, 1, __ATOMIC_RELAXED );
    else
    {
        while (mesa_cache_table[i].key) i = (i + 1) & (MESA_CACHE_TABLE - 1);
        mesa_cache_table[i].key = k;
        mesa_cache_table[i].size = size;
        mesa_cache_tracked++;
        __atomic_store_n( &mesa_cache_bytes, mesa_cache_bytes + size, __ATOMIC_RELAXED );
    }
    pthread_mutex_unlock( &mesa_cache_lock );
}

/* One job done: its bytes off, the entries after it moved back so that none
 * is past an empty slot from its own. */
static void mesa_cache_untrack( const void *job )
{
    uint64_t k = mesa_cache_key( job );
    unsigned int i = (unsigned int)k & (MESA_CACHE_TABLE - 1), j, home;

    pthread_mutex_lock( &mesa_cache_lock );
    while (mesa_cache_table[i].key && mesa_cache_table[i].key != k) i = (i + 1) & (MESA_CACHE_TABLE - 1);
    if (mesa_cache_table[i].key)
    {
        __atomic_store_n( &mesa_cache_bytes, mesa_cache_bytes - mesa_cache_table[i].size, __ATOMIC_RELAXED );
        mesa_cache_tracked--;
        for (j = i;;)
        {
            j = (j + 1) & (MESA_CACHE_TABLE - 1);
            if (!mesa_cache_table[j].key) break;
            home = (unsigned int)mesa_cache_table[j].key & (MESA_CACHE_TABLE - 1);
            /* Stays where it is when its home is in (i, j], cyclically. */
            if (i <= j ? (i < home && home <= j) : (i < home || home <= j)) continue;
            mesa_cache_table[i] = mesa_cache_table[j];
            i = j;
        }
        mesa_cache_table[i].key = 0;
    }
    pthread_mutex_unlock( &mesa_cache_lock );
}

/* On a disk$ worker: Mesa's job, then the job done -- before the queue's
 * cleanup frees it, so its address is not taken by another job yet. */
static void mesa_cache_job_done( void *job, void *gdata, int thread_index )
{
    mesa_cache_put_job( job, gdata, thread_index );
    mesa_cache_untrack( job );
    __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELEASE );
}

void __real_disk_cache_put( struct disk_cache *cache, const uint8_t *key, const void *data, size_t size,
                            struct cache_item_metadata *metadata );
void __wrap_disk_cache_put( struct disk_cache *cache, const uint8_t *key, const void *data, size_t size,
                            struct cache_item_metadata *metadata )
{
    /* Counted where Mesa queues the job, if it does (below). */
    mesa_cache_putting = size + 1;
    __real_disk_cache_put( cache, key, data, size, metadata );
    mesa_cache_putting = 0;
}

/* Every queue of Mesa's adds its jobs here; only the one disk_cache_put adds
 * on this thread is counted. Counted first: the job may be done before the
 * call returns. */
void __real_util_queue_add_job( struct util_queue *queue, void *job, struct util_queue_fence *fence,
                                mesa_queue_execute execute, mesa_queue_execute cleanup, size_t job_size );
void __wrap_util_queue_add_job( struct util_queue *queue, void *job, struct util_queue_fence *fence,
                                mesa_queue_execute execute, mesa_queue_execute cleanup, size_t job_size )
{
    size_t putting = mesa_cache_putting;
    mesa_queue_execute put_job;

    if (putting && job && execute)
    {
        mesa_cache_putting = 0;
        put_job = __atomic_load_n( &mesa_cache_put_job, __ATOMIC_ACQUIRE );
        /* Mesa gives every put's job the same function. */
        if (!put_job && __atomic_compare_exchange_n( &mesa_cache_put_job, &put_job, execute, 0,
                                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE ))
            put_job = execute;
        if (put_job == execute)
        {
            mesa_cache_track( job, putting - 1 );
            __atomic_add_fetch( &wine_nx_mesa_cache_puts, 1, __ATOMIC_RELAXED );
            execute = mesa_cache_job_done;
        }
    }
    __real_util_queue_add_job( queue, job, fence, execute, cleanup, job_size );
}

bool __real_foz_write_entry( struct foz_db *db, const uint8_t *key, const void *blob, size_t size );
bool __wrap_foz_write_entry( struct foz_db *db, const uint8_t *key, const void *blob, size_t size )
{
    bool written = __real_foz_write_entry( db, key, blob, size );

    /* False also for an entry the file has already. */
    if (!written) __atomic_add_fetch( &wine_nx_mesa_cache_failed, 1, __ATOMIC_RELAXED );
    return written;
}

/* Jobs queued and not done yet. */
unsigned int wine_nx_mesa_cache_queued( void )
{
    unsigned int done = __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_ACQUIRE );
    unsigned int puts = __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED );

    return puts > done ? puts - done : 0;
}

/* Bytes the queued jobs hold, of the jobs counted in bytes. */
unsigned long long wine_nx_mesa_cache_queued_bytes( void )
{
    return __atomic_load_n( &mesa_cache_bytes, __ATOMIC_RELAXED );
}

#define MESA_CACHE_DRAIN_STEP_MS 20
/* A disk$ worker writes a shader in milliseconds; none written for this long
 * means they are not writing (gone, or stuck on the card). */
#ifndef MESA_CACHE_DRAIN_STALL_MS
#define MESA_CACHE_DRAIN_STALL_MS 3000
#endif

/* Waits up to limit_ms for the queue to empty, less when no job is done for
 * MESA_CACHE_DRAIN_STALL_MS (wine_nx_mesa_cache_stalled); *waited_ms the time
 * it took. Returns what is still queued. With the setting off it does not
 * wait. */
unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms )
{
    unsigned int left, waited = 0, still = 0, done = __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_ACQUIRE );
    unsigned int now;

    wine_nx_mesa_cache_stalled = 0;
    while ((left = wine_nx_mesa_cache_queued()) && wine_nx_mesa_cache_write_out && waited < limit_ms)
    {
        if (still >= MESA_CACHE_DRAIN_STALL_MS)
        {
            wine_nx_mesa_cache_stalled = 1;
            break;
        }
#ifdef __SWITCH__
        svcSleepThread( MESA_CACHE_DRAIN_STEP_MS * 1000000LL );
#else
        usleep( MESA_CACHE_DRAIN_STEP_MS * 1000 );
#endif
        waited += MESA_CACHE_DRAIN_STEP_MS;
        now = __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_ACQUIRE );
        still = now == done ? still + MESA_CACHE_DRAIN_STEP_MS : 0;
        done = now;
    }
    *waited_ms = waited;
    return left;
}

/* For [PROGRESS]: the shaders Mesa was given to keep since the last line and
 * what it still has to write, only when there is either. */
/* sd_cache.c: the shader cache's write calls, the requests that reached the
 * card and their time. Weak: tests build this file alone. */
extern unsigned int wine_nx_sd_shader_calls __attribute__((weak));
extern unsigned int wine_nx_sd_shader_writes __attribute__((weak));
extern unsigned long long wine_nx_sd_shader_write_ns __attribute__((weak));

int wine_nx_mesa_cache_progress( char *buffer, size_t size )
{
    static unsigned int last_puts, last_calls, last_writes;
    static unsigned long long last_ns;
    unsigned int puts = __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED );
    unsigned int queued = wine_nx_mesa_cache_queued(), given = puts - last_puts;
    unsigned int calls = &wine_nx_sd_shader_calls ? __atomic_load_n( &wine_nx_sd_shader_calls, __ATOMIC_RELAXED ) : 0;
    unsigned int writes = &wine_nx_sd_shader_writes ? __atomic_load_n( &wine_nx_sd_shader_writes, __ATOMIC_RELAXED ) : 0;
    unsigned long long ns = &wine_nx_sd_shader_write_ns ?
                            __atomic_load_n( &wine_nx_sd_shader_write_ns, __ATOMIC_RELAXED ) : 0;
    int len = 0;

    if (size) buffer[0] = 0;
    last_puts = puts;
    if ((given || queued) && size)
        len = snprintf( buffer, size, " mesa_puts=%u mesa_queued=%u", given, queued );
    /* What the cache's files cost the card: the calls made to them, the
     * requests that reached it, their time. */
    if ((calls != last_calls || writes != last_writes) && size && len >= 0 && (size_t)len < size)
        len += snprintf( buffer + len, size - len, " mesa_sd_calls=%u mesa_sd_writes=%u mesa_sd_ms=%llu",
                         calls - last_calls, writes - last_writes, (ns - last_ns) / 1000000ull );
    last_calls = calls;
    last_writes = writes;
    last_ns = ns;
    if (len < 0 || (size_t)len >= size)
    {
        if (size) buffer[0] = 0;
        len = 0;
    }
    return len;
}
