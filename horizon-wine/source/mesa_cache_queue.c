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
 * So the two calls are counted, wrapped where Mesa's objects call them
 * (CMakeLists.txt: --wrap=disk_cache_put, --wrap=foz_write_entry; Mesa is
 * linked statically), every job ending in one foz_write_entry, a written one
 * or one the file had already. Before the workers end the runtime waits for
 * the difference to be gone, a few seconds at most
 * (wine_nx_mesa_cache_drain); [PROGRESS] shows it while the game runs.
 * shader-cache-written-at-exit=false in settings.json leaves the queue as it
 * was before.
 *
 * The bytes the queue holds -- the copy of the shader each job keeps
 * (disk_cache.c, create_put_job) -- are counted too, for the shader
 * prebuild's back pressure (pipeline_prebuild.c, pb_back_pressure). Mesa's
 * queue has four disk$ workers, so jobs end out of order: each put's size is
 * kept under its 160-bit cache key, which the job copies and foz_write_entry
 * gets again (disk_cache_os.c, disk_cache_write_item_to_disk_foz), and taken
 * off when that key is written. Past MESA_CACHE_TRACKED_MAX puts not written
 * yet the rest go uncounted in bytes (wine_nx_mesa_cache_untracked).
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

unsigned int wine_nx_mesa_cache_puts, wine_nx_mesa_cache_done, wine_nx_mesa_cache_failed;
/* shader-cache-written-at-exit (runtime.c). */
int wine_nx_mesa_cache_write_out = 1;
/* Puts whose bytes were not counted: the table below was full. */
unsigned int wine_nx_mesa_cache_untracked;

/* The puts not written yet, by key: open addressing, linear probing, a
 * quarter of it always empty. Mesa's keys are SHA-1s, folded to 64 bits. */
#define MESA_CACHE_KEY_SIZE     20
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

static uint64_t mesa_cache_key( const uint8_t *key )
{
    uint64_t hash = 0xcbf29ce484222325ull;
    int i;

    for (i = 0; i < MESA_CACHE_KEY_SIZE; i++) hash = (hash ^ key[i]) * 0x100000001b3ull;
    return hash ? hash : 1;
}

static void mesa_cache_track( const uint8_t *key, size_t size )
{
    uint64_t k = mesa_cache_key( key );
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

/* One put of the key written: its bytes off, the entries after it moved back
 * so that none is past an empty slot from its own. */
static void mesa_cache_untrack( const uint8_t *key )
{
    uint64_t k = mesa_cache_key( key );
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

void __real_disk_cache_put( struct disk_cache *cache, const uint8_t *key, const void *data, size_t size,
                            struct cache_item_metadata *metadata );
void __wrap_disk_cache_put( struct disk_cache *cache, const uint8_t *key, const void *data, size_t size,
                            struct cache_item_metadata *metadata )
{
    /* Counted first: the job may be done before the call returns. */
    mesa_cache_track( key, size );
    __atomic_add_fetch( &wine_nx_mesa_cache_puts, 1, __ATOMIC_RELAXED );
    __real_disk_cache_put( cache, key, data, size, metadata );
}

bool __real_foz_write_entry( struct foz_db *db, const uint8_t *key, const void *blob, size_t size );
bool __wrap_foz_write_entry( struct foz_db *db, const uint8_t *key, const void *blob, size_t size )
{
    bool written = __real_foz_write_entry( db, key, blob, size );

    mesa_cache_untrack( key );
    /* False also for an entry the file has already. */
    if (!written) __atomic_add_fetch( &wine_nx_mesa_cache_failed, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELEASE );
    return written;
}

/* Jobs queued and not done yet. */
unsigned int wine_nx_mesa_cache_queued( void )
{
    unsigned int done = __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_ACQUIRE );
    unsigned int puts = __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED );

    return puts > done ? puts - done : 0;
}

/* Bytes the queued jobs hold, of the puts counted in bytes. */
unsigned long long wine_nx_mesa_cache_queued_bytes( void )
{
    return __atomic_load_n( &mesa_cache_bytes, __ATOMIC_RELAXED );
}

#define MESA_CACHE_DRAIN_STEP_MS 20

/* Waits up to limit_ms for the queue to empty; *waited_ms the time it took.
 * Returns what is still queued. With the setting off it does not wait. */
unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms )
{
    unsigned int left, waited = 0;

    while ((left = wine_nx_mesa_cache_queued()) && wine_nx_mesa_cache_write_out && waited < limit_ms)
    {
#ifdef __SWITCH__
        svcSleepThread( MESA_CACHE_DRAIN_STEP_MS * 1000000LL );
#else
        usleep( MESA_CACHE_DRAIN_STEP_MS * 1000 );
#endif
        waited += MESA_CACHE_DRAIN_STEP_MS;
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
