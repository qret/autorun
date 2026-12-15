/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The SD card read cache (sd_read_cache.h), installed over libnx's sdmc device
 * before the runtime opens a file on it. Everything that reads the card goes
 * through it: Wine's file system calls, image mapping, NLS files and fonts.
 *
 * Files are tracked by libnx's per-open data, so a file opened before the
 * cache was installed passes straight through. Data is copied to the caller
 * after the lock is released: a fault on the caller's buffer must not happen
 * while the cache is locked.
 *
 * Small writes are held back and sent together (sd_write_buffer.h). Reading,
 * opening, renaming or deleting a file sends what is held for it first; stat
 * and fstat add it to the size. The runtime sends everything out every 200 ms
 * and before it leaves.
 *
 * Reads from the card are made at an offset (fsFileRead), not at the file's
 * position, and with the lock let go: a thread waiting for the card no longer
 * holds up the others, and pread (runtime_platform.c) no longer goes through
 * the seek, read and seek back that one lock had to keep together.
 *
 * A file read in order at full runs is read ahead by a thread of the cache's
 * own (sd_ahead_main), so the card works while the program works on what it
 * read (sd_read_cache.h, sd_cache_ahead_plan). sd-readahead: false in
 * config/settings.json turns it off.
 */
#include <switch.h>

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/iosupport.h>
#include <unistd.h>

#include "config_json.h"
#include "sd_read_cache.h"
#include "sd_stat_cache.h"
#include "sd_write_buffer.h"

/* Reported by the runtime's [PROGRESS] line. */
unsigned int wine_nx_sd_reads;         /* read requests sent to the FS service */
unsigned int wine_nx_sd_hits;          /* reads the cache served without one */
unsigned long long wine_nx_sd_read_ns; /* time spent in those requests */
unsigned long long wine_nx_sd_bytes;   /* bytes those requests brought back */
unsigned int wine_nx_sd_writes;        /* write requests sent to the FS service */
unsigned int wine_nx_sd_writes_held;   /* the program's writes held back to go with others */
unsigned long long wine_nx_sd_write_ns; /* time spent in write requests */
unsigned int wine_nx_sd_stats;         /* stat and lstat the card was asked for */
unsigned int wine_nx_sd_stat_hits;     /* stat and lstat answered from sd_stat_cache.h */
/* For the runtime's [FILES] line: directories listed to answer "not there"
 * (sd_stat_cache.h), the time that took, and the stats a listing answered. */
unsigned int wine_nx_sd_dir_lists, wine_nx_sd_dir_list_hits;
unsigned long long wine_nx_sd_dir_list_ns;
/* Why held writes went out: a write elsewhere or too large for the buffer,
 * a read or open of the file, a seek from its end, closing it, the timer. */
unsigned int wine_nx_sd_flush_jump, wine_nx_sd_flush_path, wine_nx_sd_flush_end,
             wine_nx_sd_flush_close, wine_nx_sd_flush_timer;
/* For wine_nx_sd_cache_report: what the card was asked for by size (under 64,
 * 128 and 256 KB, and the rest), the most requests out at once, the time
 * threads spent waiting for the cache's lock to read, and reads at an offset
 * the FS service refused, which went the old way. */
unsigned int wine_nx_sd_sizes[4];
unsigned int wine_nx_sd_parallel;
unsigned int wine_nx_sd_lock_waits;
unsigned long long wine_nx_sd_lock_wait_ns;
unsigned long long wine_nx_sd_lock_held_ns;  /* how long the lock was held, in all */
unsigned int wine_nx_sd_read_at_failed;
static unsigned int sd_card_inflight;
/* The shader cache's files (wine_nx_sd_cache_shader_folder): the write calls
 * the program made to them, each a request to the card before and a
 * 1 KB piece of newlib's buffer for Mesa's; the requests that reached the
 * card, their bytes and time; and the seeks to a file's end answered without
 * sending what is held, each of which sent it before. */
unsigned int wine_nx_sd_shader_calls, wine_nx_sd_shader_writes, wine_nx_sd_shader_end_kept;
unsigned long long wine_nx_sd_shader_bytes, wine_nx_sd_shader_write_ns;

extern void wine_nx_runtime_trace( const char *msg );

/* The first reads at an offset the FS service refused, with what it said:
 * Fallout 4 had 416 of 4925 and the count alone says nothing of why (a buffer
 * the service cannot map, a read past the end, the card). A few lines a run;
 * the count goes on in [PROGRESS] (sd_at_failed). Nothing is held here: the
 * line may wait for the log's lock, which a write to the card may hold. */
#define SD_READ_AT_NOTES 4

static void sd_read_at_refused( const char *who, Result rc, long long offset, size_t size, const void *buf )
{
    unsigned int n = __atomic_add_fetch( &wine_nx_sd_read_at_failed, 1, __ATOMIC_RELAXED );
    char message[200];

    if (n > SD_READ_AT_NOTES) return;
    snprintf( message, sizeof(message), "[FS] a read at an offset was refused (%s): rc=0x%x size=%zu offset=%lld "
              "buf=%p%s", who, (unsigned int)rc, size, offset, buf,
              n == SD_READ_AT_NOTES ? "; no more of these this run, sd_at_failed counts them" : "" );
    wine_nx_runtime_trace( message );
}
/* native_heap.c: a failed allocation of the cache costs only time, and must not
 * take the heap's reserve. */
extern void wine_nx_native_ballast_keep( int keep ) __attribute__((weak));
/* File pages (dlls/ntdll/unix/horizon.c): a file about to change on the card
 * gives back what was read from it first, while it still holds that. Called
 * with none of the cache's locks held. */
extern void wine_nx_file_pages_path_changing( const char *path ) __attribute__((weak));

static void sd_cache_path_changing( const char *path )
{
    if (wine_nx_file_pages_path_changing && path) wine_nx_file_pages_path_changing( path );
}

static const devoptab_t *sd_cache_base;
static devoptab_t sd_cache_device;
static int sd_cache_index = -1;       /* the device's place in devoptab_list */
/* libnx's own sdmc device: a file's data starts with its FsFile (fs_dev.c,
 * fsdev_read reads with fsFileRead on it, at the offset kept beside it). */
static int sd_cache_positional;
static pthread_mutex_t sd_cache_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Every take of the cache's lock is counted, not only the read path's: a
 * thread waiting while a flush held it for the card's writes went unseen in
 * sd_lock_ms. From here on in this file
 * pthread_mutex_lock, pthread_mutex_trylock, pthread_mutex_unlock and
 * pthread_cond_wait count sd_cache_mutex and pass any other straight on, as
 * horizon.c counts the server's lock, so no caller changes. Counted: the
 * waits and their time, the time held, and the longest hold since the last
 * report with the function and line that took the lock. A sleep in a
 * condition variable is no hold; the wait to take the lock back after it is
 * not seen. */
static u64 sd_lock_since;              /* when the holder took it, 0 if not counted; under the lock */
static const char *sd_lock_func;       /* where it took it; under the lock */
static unsigned int sd_lock_line;
static unsigned long long sd_lock_held_max;  /* ticks, since the last report */
static const char *sd_lock_held_max_func;
static unsigned int sd_lock_held_max_line;

static inline void sd_cache_held_note(void);

static inline void sd_lock_taken( const char *func, unsigned int line )
{
    sd_cache_held_note();
    sd_lock_since = armGetSystemTick();
    sd_lock_func = func;
    sd_lock_line = line;
}

static inline void sd_lock_released(void)
{
    unsigned long long held;

    if (!sd_lock_since) return;
    held = armGetSystemTick() - sd_lock_since;
    sd_lock_since = 0;
    __atomic_add_fetch( &wine_nx_sd_lock_held_ns, armTicksToNs( held ), __ATOMIC_RELAXED );
    if (held <= __atomic_load_n( &sd_lock_held_max, __ATOMIC_RELAXED )) return;
    __atomic_store_n( &sd_lock_held_max_func, sd_lock_func, __ATOMIC_RELAXED );
    __atomic_store_n( &sd_lock_held_max_line, sd_lock_line, __ATOMIC_RELAXED );
    __atomic_store_n( &sd_lock_held_max, held, __ATOMIC_RELAXED );
}

static inline int sd_lock_counted( pthread_mutex_t *mutex, const char *func, unsigned int line )
{
    u64 start;
    int ret;

    if (mutex != &sd_cache_mutex) return (pthread_mutex_lock)( mutex );
    if ((pthread_mutex_trylock)( mutex ))
    {
        start = armGetSystemTick();
        if ((ret = (pthread_mutex_lock)( mutex ))) return ret;
        __atomic_add_fetch( &wine_nx_sd_lock_waits, 1, __ATOMIC_RELAXED );
        __atomic_add_fetch( &wine_nx_sd_lock_wait_ns, armTicksToNs( armGetSystemTick() - start ), __ATOMIC_RELAXED );
    }
    sd_lock_taken( func, line );
    return 0;
}

static inline int sd_trylock_counted( pthread_mutex_t *mutex, const char *func, unsigned int line )
{
    int ret = (pthread_mutex_trylock)( mutex );

    if (!ret && mutex == &sd_cache_mutex) sd_lock_taken( func, line );
    return ret;
}

static inline int sd_unlock_counted( pthread_mutex_t *mutex )
{
    if (mutex == &sd_cache_mutex) sd_lock_released();
    return (pthread_mutex_unlock)( mutex );
}

static inline int sd_cond_wait_counted( pthread_cond_t *cond, pthread_mutex_t *mutex, const char *func,
                                        unsigned int line )
{
    int ret;

    if (mutex != &sd_cache_mutex) return (pthread_cond_wait)( cond, mutex );
    sd_lock_released();
    ret = (pthread_cond_wait)( cond, mutex );
    sd_lock_taken( func, line );
    return ret;
}

#define pthread_mutex_lock( mutex ) sd_lock_counted( mutex, __func__, __LINE__ )
#define pthread_mutex_trylock( mutex ) sd_trylock_counted( mutex, __func__, __LINE__ )
#define pthread_mutex_unlock( mutex ) sd_unlock_counted( mutex )
#define pthread_cond_wait( cond, mutex ) sd_cond_wait_counted( cond, mutex, __func__, __LINE__ )
static struct sd_cache_file *sd_cache_files;
static u64 sd_cache_settled_at;
/* Whole chunks on every miss (fill_min 0). Readahead from 16 KB halved the
 * bytes The Sims 2 took from the card but nearly tripled the requests, and on
 * the hardware a request costs 0.83 ms before its transfer at 42 MB/s: card
 * time went from 41.7 to 39.3 s, which is not worth a request every few
 * kilobytes. The game rereads close to what it just read more than the
 * replay in tests/sd_read_cache.c does. */
static struct sd_cache_pool sd_cache_pool = { .max = SD_CACHE_POOL_MIN, .cap = SD_CACHE_POOL_MAX, .run = SD_CACHE_RUN };
static int sd_cache_off;
static struct sd_write_buffer *sd_write_buffers;  /* under sd_cache_mutex */
static int sd_write_hold;  /* every way of seeing a file sends held writes first */
/* Appends are held too (sd-write-append in settings.json, on unless false).
 * A log a game writes a line at a time through fopen( "a" ) went to the card
 * a request a line, which is what Fallout 4's own logs did. */
static int sd_write_append = 1;
/* The shader cache's folder (Mesa's, MESA_SHADER_CACHE_DIR), under
 * sd_cache_mutex; shader-cache-writes-held in settings.json, on unless false.
 * Mesa adds a shader to its cache file (foz_write_entry) with a seek to the
 * end, a few writes newlib's 1 KB buffer cuts in pieces and a flush, then the
 * same for the index: the seek sent what was held, and DmC's first minutes of
 * compiling were 7212 such sends of a shader or two, with the cache's lock
 * held through each. A file in the folder
 * opened for appending and open once keeps what is held through a seek to its
 * end, which the window's end is, and the runtime's periodic send takes it in
 * chunks: SD_SHADER_CHUNK bytes or what waited SD_SHADER_TICKS sends. A read
 * of the file, a second open, its close and the exit send it all, as for any
 * file. An index goes to the card after the shader files beside it: Mesa
 * takes a shader its index names for one already there and never writes it
 * again (foz_write_entry), so an index entry whose shader a run ended from
 * HOME never wrote would keep that shader compiled at every start. Not done: making the file longer ahead of its data, so that FAT need
 * not add clusters at each chunk -- a run ended from HOME would leave the
 * extra bytes, Mesa's index reader stops at the first entry it cannot parse
 * (update_foz_index), and every shader added after them would be lost for
 * good. Chunks of 256 KB already grow the file by whole clusters. */
#define SD_SHADER_CHUNK (256 * 1024)
#define SD_SHADER_TICKS 10
static char sd_shader_folder[256];
static int sd_shader_hold = 1;
static unsigned int sd_cache_shared_files;        /* open files marked shared, under sd_cache_mutex */
static struct sd_stat_cache sd_stat_cache;        /* under sd_cache_mutex */
static unsigned int sd_stat_generation;           /* moves on every change, under sd_cache_mutex */

/* Reading ahead in the background, under sd_cache_mutex unless said. One
 * thread, one request out at a time: with the program's own reads that keeps
 * two of libnx's three sessions to the FS service busy at most. Its requests
 * count in [PROGRESS] as any; [FILES] says what it read (bg_reads, bg_mb),
 * what of that a read then used (bg_used_mb), what was thrown away (a write,
 * a close or another fill first: bg_dropped), and how often and how long a
 * reader waited for bytes the thread had out (bg_waits, bg_wait_ms). */
#define SD_AHEAD_QUEUE 8
#ifndef SD_CACHE_SETTINGS
#define SD_CACHE_SETTINGS "sdmc:/switch/wine/config/settings.json"  /* runtime.c, CONFIG_FILE */
#endif
static int sd_ahead_mode = 1;            /* sd-readahead, read by wine_nx_sd_cache_install */
static int sd_dir_absent_kept = 1;       /* sd-dir-absent, read by wine_nx_sd_cache_install */
static unsigned int sd_ahead_depth = 2;  /* runs kept fetched past the last read of a file */
static int sd_ahead_running;             /* atomic: 0 not started, 2 starting, 1 running, -1 failed */
static pthread_cond_t sd_ahead_work = PTHREAD_COND_INITIALIZER;   /* a file was queued */
static pthread_cond_t sd_ahead_done = PTHREAD_COND_INITIALIZER;   /* the request came back */
static struct sd_cache_file *sd_ahead_queue[SD_AHEAD_QUEUE];      /* each holds a busy count */
static unsigned int sd_ahead_count;
static void *sd_ahead_key;               /* the file the thread's request is out for */
static unsigned int sd_ahead_reads, sd_ahead_dropped, sd_ahead_waits;
static unsigned long long sd_ahead_bytes, sd_ahead_wait_ns;

/* A change to path on the card. Called with the lock held. */
static void sd_stat_changed( const char *path )
{
    sd_stat_generation++;
    if (path) sd_stat_forget( &sd_stat_cache, path );
    else sd_stat_forget_all( &sd_stat_cache );
}

/* Who has sd_cache_mutex and since when, for the watch file (runtime.c,
 * runtime_watch_look): the holder is the mutex's own word (libnx's Mutex
 * keeps the owner's handle there), so only when it took it is noted here,
 * right after taking it. Holders that do not note show as "at least since the
 * watch first saw them" (watch_rules.h, watch_held_since). A note is two
 * stores, no lock. */
static unsigned int sd_cache_noted_owner;
static u64 sd_cache_noted_tick;

static inline void sd_cache_held_note(void)
{
#ifdef __SWITCH__
    __atomic_store_n( &sd_cache_noted_tick, armGetSystemTick(), __ATOMIC_RELAXED );
    __atomic_store_n( &sd_cache_noted_owner, (unsigned int)threadGetCurHandle(), __ATOMIC_RELEASE );
#endif
}

void wine_nx_sd_cache_holder( unsigned int *word, unsigned int *noted, unsigned long long *noted_tick )
{
#ifdef __SWITCH__
    *word = __atomic_load_n( &sd_cache_mutex.normal, __ATOMIC_RELAXED );
#else
    *word = 0;
#endif
    *noted = __atomic_load_n( &sd_cache_noted_owner, __ATOMIC_ACQUIRE );
    *noted_tick = __atomic_load_n( &sd_cache_noted_tick, __ATOMIC_RELAXED );
}

/* The address of the cache lock's word, for the watch file's report to name
 * a thread waiting for it (thread_profile.c, wine_nx_lock_note). */
const void *wine_nx_sd_cache_lock_word( void )
{
#ifdef __SWITCH__
    return &sd_cache_mutex.normal;
#else
    return NULL;
#endif
}

/* The read path's lock, counted as every other take of it (sd_lock_counted),
 * which also notes the holder for the watch file (sd_lock_taken). */
static void sd_cache_lock(void)
{
    pthread_mutex_lock( &sd_cache_mutex );
}

static void sd_cache_lock_again( void *ctx )
{
    (void)ctx;
    sd_cache_lock();
}

static void sd_cache_let_go( void *ctx )
{
    (void)ctx;
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* A reader at bytes the background thread has out waits for them. */
static void sd_cache_wait_ahead( void *ctx )
{
    u64 start = armGetSystemTick();

    (void)ctx;
    __atomic_add_fetch( &sd_ahead_waits, 1, __ATOMIC_RELAXED );
    pthread_cond_wait( &sd_ahead_done, &sd_cache_mutex );
    sd_ahead_wait_ns += armTicksToNs( armGetSystemTick() - start );
}

/* Let go of the lock while a fill is out to the card. */
static const struct sd_cache_lock sd_cache_fill_unlocked = { sd_cache_let_go, sd_cache_lock_again, NULL,
                                                             sd_cache_wait_ahead };

struct sd_cache_fill_ctx
{
    struct _reent *r;
    void *fd;
};

static u64 sd_card_begin(void)
{
    unsigned int out = __atomic_add_fetch( &sd_card_inflight, 1, __ATOMIC_RELAXED );
    unsigned int most = __atomic_load_n( &wine_nx_sd_parallel, __ATOMIC_RELAXED );

    while (out > most && !__atomic_compare_exchange_n( &wine_nx_sd_parallel, &most, out, 0,
                                                       __ATOMIC_RELAXED, __ATOMIC_RELAXED )) {}
    return armGetSystemTick();
}

static void sd_card_end( u64 start, long long ret, size_t len )
{
    unsigned int size = len < 64 * 1024 ? 0 : len < 128 * 1024 ? 1 : len < 256 * 1024 ? 2 : 3;

    __atomic_sub_fetch( &sd_card_inflight, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_reads, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_sizes[size], 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_read_ns, armTicksToNs( armGetSystemTick() - start ), __ATOMIC_RELAXED );
    if (ret > 0) __atomic_add_fetch( &wine_nx_sd_bytes, (unsigned long long)ret, __ATOMIC_RELAXED );
}

static ssize_t sd_cache_base_read( struct _reent *r, void *fd, char *ptr, size_t len )
{
    u64 start = sd_card_begin();
    ssize_t ret = sd_cache_base->read_r( r, fd, ptr, len );

    if (ret < 0 && r->_errno == EIO && sd_cache_base->seek_r && sd_cache_base->fstat_r)
    {
        int error = r->_errno;
        off_t offset = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );
        struct stat st;

        if (offset >= 0 && !sd_cache_base->fstat_r( r, fd, &st ) && offset >= st.st_size)
            ret = 0;
        else
            r->_errno = error;
    }

    sd_card_end( start, ret, len );
    return ret;
}

/* Read size bytes at offset, leaving the file position where it was. One
 * request at an offset needs no lock: libnx sends it on whichever of its
 * sessions to the FS service is free. A refusal (a buffer the service cannot
 * map, a read past the end that libnx turns into 0) goes libnx's own way, at a
 * seek to offset, for its handling and its errno: under a lock of its own, as
 * pread's seeks were before, or two such reads of one file would each read
 * at the other's offset. */
static pthread_mutex_t sd_cache_seek_mutex = PTHREAD_MUTEX_INITIALIZER;

static long long sd_cache_card_read_at( struct _reent *r, void *fd, long long offset, char *buf, size_t size )
{
    long long ret;
    off_t saved;
    int error;

    if (sd_cache_positional)
    {
        u64 start = sd_card_begin(), out = 0;
        Result rc = fsFileRead( (FsFile *)fd, offset, buf, size, FsReadOption_None, &out );

        sd_card_end( start, R_SUCCEEDED( rc ) ? (long long)out : -1, size );
        if (R_SUCCEEDED( rc )) return (long long)out;
        sd_read_at_refused( "a reader's, retried by a seek", rc, offset, size, buf );
    }
    pthread_mutex_lock( &sd_cache_seek_mutex );
    if ((saved = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR )) == -1 ||
        sd_cache_base->seek_r( r, fd, offset, SEEK_SET ) == -1)
    {
        pthread_mutex_unlock( &sd_cache_seek_mutex );
        return -1;
    }
    ret = sd_cache_base_read( r, fd, buf, size );
    error = r->_errno;
    sd_cache_base->seek_r( r, fd, saved, SEEK_SET );
    pthread_mutex_unlock( &sd_cache_seek_mutex );
    r->_errno = error;
    return ret;
}

/* The game's own memory comes first: the cache grows into the heap left free
 * above this floor, and only into part of it, so that a game whose appetite
 * grows later still finds room. mallinfo walks the heap, so the size is
 * settled a few times a minute and outside the lock. */
#define SD_CACHE_FREE_FLOOR_MB 512
#define SD_CACHE_FREE_SHARE    3     /* of what is free above the floor */
#define SD_CACHE_STEP          128   /* chunks, 16 MB: what makes a move worth it */

static unsigned int sd_cache_room(void)
{
    extern char *fake_heap_start, *fake_heap_end;
    struct mallinfo heap = mallinfo();
    unsigned long long heap_size = (unsigned long long)(fake_heap_end - fake_heap_start);
    /* What malloc holds unused plus what it has not taken from the heap yet,
     * and the chunks the cache is already holding, which it can keep. */
    unsigned long long free_mb = (heap.fordblks + (heap_size > heap.arena ? heap_size - heap.arena : 0)) >> 20;
    unsigned long long room;
    unsigned long long chunks;
    unsigned int used;

    pthread_mutex_lock( &sd_cache_mutex );
    used = sd_cache_pool.used + sd_cache_pool.flying;
    pthread_mutex_unlock( &sd_cache_mutex );
    room = free_mb + (((unsigned long long)used * SD_CACHE_CHUNK) >> 20);

    if (room <= SD_CACHE_FREE_FLOOR_MB) return SD_CACHE_POOL_MIN;
    chunks = (room - SD_CACHE_FREE_FLOOR_MB) / SD_CACHE_FREE_SHARE * (1024 * 1024 / SD_CACHE_CHUNK);
    if (chunks < SD_CACHE_POOL_MIN) return SD_CACHE_POOL_MIN;
    if (chunks > SD_CACHE_POOL_MAX) return SD_CACHE_POOL_MAX;
    return (unsigned int)chunks;
}

/* Called before the lock is taken, from the read path. */
static void sd_cache_resize(void)
{
    u64 now = armGetSystemTick();
    u64 settled_at = __atomic_load_n( &sd_cache_settled_at, __ATOMIC_RELAXED );
    unsigned int target;

    if (settled_at && armTicksToNs( now - settled_at ) < 5000000000ull) return;
    target = sd_cache_room();
    pthread_mutex_lock( &sd_cache_mutex );
    if (__atomic_load_n( &sd_cache_settled_at, __ATOMIC_RELAXED ) != settled_at)
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return;
    }
    __atomic_store_n( &sd_cache_settled_at, now, __ATOMIC_RELAXED );
    if ((target > sd_cache_pool.max ? target - sd_cache_pool.max : sd_cache_pool.max - target) >= SD_CACHE_STEP)
    {
        sd_cache_pool.max = target;
        sd_cache_trim( &sd_cache_pool );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
}

size_t wine_nx_sd_cache_reclaim( size_t bytes )
{
    size_t released = 0;

    if (!bytes || pthread_mutex_trylock( &sd_cache_mutex )) return 0;
    released = sd_cache_reclaim( &sd_cache_pool, bytes );
    if (released) __atomic_store_n( &sd_cache_settled_at, armGetSystemTick(), __ATOMIC_RELAXED );
    pthread_mutex_unlock( &sd_cache_mutex );
    return released;
}

/* Megabytes the cache is holding, for the runtime's [PROGRESS] line. */
unsigned int wine_nx_sd_cache_mb(void)
{
    unsigned int used;

    pthread_mutex_lock( &sd_cache_mutex );
    used = sd_cache_pool.used + sd_cache_pool.flying;
    pthread_mutex_unlock( &sd_cache_mutex );
    return (unsigned int)(((unsigned long long)used * SD_CACHE_CHUNK) >> 20);
}

/* For the runtime's [PROGRESS] line: card requests by size, the most out at
 * once, waits for the lock to read, and reading ahead -- fills of more than a
 * chunk, what they brought, and reads they answered with no request. */
void wine_nx_sd_cache_report( char *buffer, size_t size )
{
    unsigned int fills, hits, failed = __atomic_load_n( &wine_nx_sd_read_at_failed, __ATOMIC_RELAXED );
    unsigned long long bytes;

    pthread_mutex_lock( &sd_cache_mutex );
    fills = sd_cache_pool.ahead_fills;
    bytes = sd_cache_pool.ahead_bytes;
    hits = sd_cache_pool.ahead_hits;
    pthread_mutex_unlock( &sd_cache_mutex );
    snprintf( buffer, size, " sd_sizes=%u/%u/%u/%u sd_parallel=%u sd_lock_waits=%u sd_lock_ms=%llu "
              "ahead_fills=%u ahead_mb=%llu ahead_hits=%u",
              __atomic_load_n( &wine_nx_sd_sizes[0], __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_sizes[1], __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_sizes[2], __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_sizes[3], __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_parallel, __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_lock_waits, __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_lock_wait_ns, __ATOMIC_RELAXED ) / 1000000, fills, bytes >> 20, hits );
    if (failed && strlen( buffer ) + 32 < size)
        snprintf( buffer + strlen( buffer ), size - strlen( buffer ), " sd_at_failed=%u", failed );
    /* The lock held, in all and at most since the last report, and where the
     * longest hold took it. */
    {
        unsigned long long held_max = __atomic_exchange_n( &sd_lock_held_max, 0, __ATOMIC_RELAXED );
        const char *func = __atomic_exchange_n( &sd_lock_held_max_func, NULL, __ATOMIC_RELAXED );
        unsigned int line = __atomic_exchange_n( &sd_lock_held_max_line, 0, __ATOMIC_RELAXED );
        size_t len = strlen( buffer );

        snprintf( buffer + len, size - len, " sd_held_ms=%llu sd_held_max_us=%llu",
                  __atomic_load_n( &wine_nx_sd_lock_held_ns, __ATOMIC_RELAXED ) / 1000000,
                  (unsigned long long)armTicksToNs( held_max ) / 1000 );
        len = strlen( buffer );
        if (func && held_max) snprintf( buffer + len, size - len, " sd_held_at=%s:%u", func, line );
    }
}

static long long sd_cache_fill( void *ctx, long long offset, char *buf, size_t size )
{
    struct sd_cache_fill_ctx *fill = ctx;

    return sd_cache_card_read_at( fill->r, fill->fd, offset, buf, size );
}

static ssize_t sd_cache_base_write( struct _reent *r, void *fd, const char *ptr, size_t len, int shader )
{
    u64 start = armGetSystemTick();
    ssize_t ret = sd_cache_base->write_r( r, fd, ptr, len );
    u64 ns = armTicksToNs( armGetSystemTick() - start );

    __atomic_add_fetch( &wine_nx_sd_writes, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_write_ns, ns, __ATOMIC_RELAXED );
    if (shader)
    {
        __atomic_add_fetch( &wine_nx_sd_shader_writes, 1, __ATOMIC_RELAXED );
        __atomic_add_fetch( &wine_nx_sd_shader_write_ns, ns, __ATOMIC_RELAXED );
        if (ret > 0) __atomic_add_fetch( &wine_nx_sd_shader_bytes, (unsigned long long)ret, __ATOMIC_RELAXED );
    }
    return ret;
}

/* ctx is the _reent of the thread sending the bytes out. */
static long long sd_cache_write_out( void *ctx, void *key, long long offset, const char *buf, size_t size )
{
    const struct sd_cache_file *file = sd_cache_find( sd_cache_files, key );

    sd_stat_changed( file ? file->path : NULL );
    if (sd_cache_base->seek_r( ctx, key, offset, SEEK_SET ) == -1) return -1;
    return sd_cache_base_write( ctx, key, buf, size, file && file->shader_cache );
}

static void sd_cache_send_locked( struct _reent *r, struct sd_write_buffer *wb );

/* Before bytes of the file under key go to the card, if it is an index of
 * the shader cache: what is held of the shader files, whose entries it names
 * (sd_shader_folder). Called with the lock held. */
static void sd_cache_shaders_before_key_locked( struct _reent *r, void *key )
{
    const struct sd_cache_file *file = sd_cache_find( sd_cache_files, key ), *other;
    struct sd_write_buffer *data;

    if (!file || !file->shader_index) return;
    for (data = sd_write_buffers; data; data = data->next)
    {
        if (data->key == key || !sd_write_dirty( data )) continue;
        if ((other = sd_cache_find( sd_cache_files, data->key )) && other->shader_cache && !other->shader_index)
            sd_cache_send_locked( r, data );
    }
}

/* Before what is held for an index of the shader cache goes to the card. */
static void sd_cache_shaders_before_index_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    sd_cache_shaders_before_key_locked( r, wb->key );
}

/* Sends what is held for one file. Called with the lock held. The failure of
 * bytes a program was already told were written can only show here. */
static int sd_cache_flush_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    int err = r->_errno, failed;
    long long pos;

    if (!wb || !wb->len) return 0;
    if (sd_write_dirty( wb )) sd_cache_shaders_before_index_locked( r, wb );
    pos = wb->pos;
    r->_errno = 0;
    failed = sd_write_flush( wb, sd_cache_write_out, r );
    if (failed && !r->_errno) r->_errno = EIO;
    err = failed ? r->_errno : err;
    /* The window goes, and the card's position becomes the one the program saw. */
    sd_write_drop( wb );
    sd_cache_base->seek_r( r, wb->key, pos, SEEK_SET );
    r->_errno = err;
    if (!failed) return 0;
    wine_nx_runtime_trace( "[FS] held writes to a file on the card failed" );
    return -1;
}

/* Sends what was written since the last time and keeps the window: nothing
 * about the file changes for the program. Called with the lock held. */
static void sd_cache_send_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    int err = r->_errno;

    if (!sd_write_dirty( wb )) return;
    sd_cache_shaders_before_index_locked( r, wb );
    wine_nx_sd_flush_timer++;
    if (sd_write_flush( wb, sd_cache_write_out, r ))
        wine_nx_runtime_trace( "[FS] held writes to a file on the card failed" );
    r->_errno = err;
}

static int sd_cache_flush_fd( struct _reent *r, void *fd )
{
    int ret;

    pthread_mutex_lock( &sd_cache_mutex );
    ret = sd_cache_flush_locked( r, sd_write_find( sd_write_buffers, fd ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static void sd_cache_flush_all_locked( struct _reent *r )
{
    struct sd_write_buffer *wb;

    for (wb = sd_write_buffers; wb; wb = wb->next) sd_cache_send_locked( r, wb );
}

static void sd_cache_flush_all( struct _reent *r )
{
    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_all_locked( r );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* The runtime's periodic send: every file's held bytes, the shader cache's
 * once they make a chunk or have waited (sd_shader_folder). */
void wine_nx_sd_cache_tick(void)
{
    struct sd_write_buffer *wb;
    const struct sd_cache_file *file;
    struct _reent *r = _REENT;

    if (!sd_cache_base || !__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    for (wb = sd_write_buffers; wb; wb = wb->next)
    {
        if (!sd_write_dirty( wb )) continue;
        if ((file = sd_cache_find( sd_cache_files, wb->key )) && file->shader_cache &&
            !sd_write_chunk_due( wb, SD_SHADER_CHUNK, SD_SHADER_TICKS ))
            continue;
        sd_cache_send_locked( r, wb );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* The shader cache's folder, before anything opens a file in it: returns
 * whether its writes are held to chunks (shader-cache-writes-held). */
int wine_nx_sd_cache_shader_folder( const char *folder )
{
    pthread_mutex_lock( &sd_cache_mutex );
    snprintf( sd_shader_folder, sizeof(sd_shader_folder), "%s", folder ? folder : "" );
    pthread_mutex_unlock( &sd_cache_mutex );
    return sd_shader_hold && sd_cache_base && sd_write_hold;
}

/* Sends what is held for a path, from every open of it. Called with the lock
 * held. Only the file concerned: a thread that keeps asking about some other
 * file must not send the bytes of a save being written a few at a time. */
static void sd_cache_flush_path_locked( struct _reent *r, const char *path )
{
    struct sd_write_buffer *wb;
    const struct sd_cache_file *file;

    for (wb = sd_write_buffers; wb; wb = wb->next)
    {
        if (!wb->len) continue;
        file = sd_cache_find( sd_cache_files, wb->key );
        if (!file || sd_cache_same_path( file->path, path ))
        {
            wine_nx_sd_flush_path++;
            sd_cache_flush_locked( r, wb );
        }
    }
}

static void sd_cache_flush_path( struct _reent *r, const char *path )
{
    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_path_locked( r, path );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* Called with the lock held. */
static void sd_cache_mark_shared( struct sd_cache_file *file )
{
    if (file->shared) return;
    file->shared = 1;
    sd_cache_shared_files++;
}

/* Sends what a read of fd has to see first. Called with the lock held. Only
 * this open can hold bytes of a path open once: a second open sends the path's
 * held bytes out before it is made (sd_cache_open), and a shared path's writes
 * are never held. So the paths of other files are compared only when this one
 * is shared. Cryostasis reads a few bytes at a time while it writes a log a few
 * bytes at a time, and matching the log's path on every read took a fifth of
 * its main thread. */
static void sd_cache_flush_for_read_locked( struct _reent *r, void *fd )
{
    struct sd_write_buffer *wb;
    const struct sd_cache_file *file;

    if (sd_cache_shared_files && (file = sd_cache_find( sd_cache_files, fd )) && file->shared)
    {
        sd_cache_flush_path_locked( r, file->path );
        return;
    }
    if (!(wb = sd_write_find( sd_write_buffers, fd )) || !wb->len) return;
    wine_nx_sd_flush_path++;
    sd_cache_flush_locked( r, wb );
}

/* The size a file will have once what is held reaches the card. stat and
 * fstat say so instead of sending the bytes out: a game can ask for a file's
 * size after every few bytes it writes. */
static void sd_cache_held_size( struct stat *st, const struct sd_write_buffer *wb )
{
    long long end;

    if (!wb || !wb->len) return;
    end = wb->start + (long long)wb->len;
    if (end > (long long)st->st_size) st->st_size = (off_t)end;
}

/* Sends every held write out. The runtime calls it every 200 ms, so a file a
 * program leaves open is on the card soon after it stops writing, and before
 * it leaves. The windows stay: a save being written carries on in them. */
void wine_nx_sd_cache_flush(void)
{
    if (sd_cache_base) sd_cache_flush_all( _REENT );
}

/* Whether the lock comes free within ms. A thread stopped by a crash while it
 * held it holds it for good, and the process is then closed without another
 * write to the card (runtime.c, runtime_close_now). */
int wine_nx_sd_cache_idle( unsigned int ms )
{
    unsigned int i;

    for (i = 0; i <= ms; i++)
    {
        if (!pthread_mutex_trylock( &sd_cache_mutex ))
        {
            pthread_mutex_unlock( &sd_cache_mutex );
            return 1;
        }
        svcSleepThread( 1000000LL );
    }
    return 0;
}

static int sd_cache_open( struct _reent *r, void *fd, const char *path, int flags, int mode )
{
    int writable = (flags & O_ACCMODE) != O_RDONLY;
    struct sd_cache_file *file;

    if (writable || (flags & O_TRUNC)) sd_cache_path_changing( path );
    /* The open may be of a file with bytes held, or may truncate one. */
    sd_cache_flush_path( r, path );
    if (sd_cache_base->open_r( r, fd, path, flags, mode ) == -1) return -1;
    pthread_mutex_lock( &sd_cache_mutex );
    if ((file = sd_cache_opened( &sd_cache_files, &sd_cache_pool, fd, path, writable )))
    {
        struct sd_cache_file *other;

        file->append = !!(flags & O_APPEND);
        file->write_only = (flags & O_ACCMODE) == O_WRONLY;
        file->shader_cache = sd_shader_hold && writable && sd_cache_path_under( path, sd_shader_folder );
        file->shader_index = file->shader_cache && sd_cache_foz_index( path );
        /* Held writes stay one file's own business only while nothing else has
         * the path open: another open reads and writes at positions of its own.
         * Settled here, as a check on every write cost the main thread of
         * F.E.A.R. half its time while it saved. */
        for (other = file->next; other; other = other->next)
        {
            if (!sd_cache_same_path( other->path, path )) continue;
            sd_cache_mark_shared( other );
            sd_cache_mark_shared( file );
        }
    }
    else if (writable)
    {
        /* Without a record of this writer, its readers cannot be told apart. */
        sd_cache_off = 1;
        for (file = sd_cache_files; file; file = file->next) sd_cache_drop( file, &sd_cache_pool );
    }
    if (flags & O_TRUNC) sd_cache_written( sd_cache_files, &sd_cache_pool, path );
    if (flags & (O_CREAT | O_TRUNC)) sd_stat_changed( path );
    if (flags & O_CREAT) sd_dir_forget( &sd_stat_cache, path );
    pthread_mutex_unlock( &sd_cache_mutex );
    return 0;
}

static int sd_cache_close( struct _reent *r, void *fd )
{
    struct sd_write_buffer *wb;
    const struct sd_cache_file *file;
    int flushed, ret;

    pthread_mutex_lock( &sd_cache_mutex );
    if ((wb = sd_write_find( sd_write_buffers, fd )) && wb->len) wine_nx_sd_flush_close++;
    flushed = sd_cache_flush_locked( r, wb );
    sd_write_forget( &sd_write_buffers, fd );
    if ((file = sd_cache_find( sd_cache_files, fd )) && file->shared) sd_cache_shared_files--;
    sd_cache_closed( &sd_cache_files, &sd_cache_pool, fd );
    /* The background thread reads with the FsFile behind fd, which the close
     * is about to end, and libnx may hand to the next open. */
    while (sd_ahead_key == fd) pthread_cond_wait( &sd_ahead_done, &sd_cache_mutex );
    pthread_mutex_unlock( &sd_cache_mutex );
    ret = sd_cache_base->close_r( r, fd );
    return flushed ? -1 : ret;
}

/* A read that stops short of what was asked for, before the end of the file,
 * hands a program half of what it wanted with nothing to say so. Halo reports
 * that one of its files is missing or corrupted and never says which, so a card
 * that answers a request with less than it holds has to be visible. */
static void sd_cache_report_short_read( struct _reent *r, void *fd, long long got, size_t len, long long offset )
{
    static unsigned int reported;
    const struct sd_cache_file *file;
    int failure = r->_errno;
    long long at, end;
    struct stat st;
    char message[384];

    if (reported >= 16) return;
    /* A file the program never opened for reading is the runtime's own stdout
     * or stderr, and refusing to read it is not the card holding data back. */
    if (got < 0 && (failure == EBADF || failure == EACCES || failure == EPERM)) return;
    /* Where the read ended: past offset for a read at one, else the position. */
    if (offset >= 0) at = offset + (got > 0 ? got : 0);
    else if ((at = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR )) == -1) return;
    if (sd_cache_base->fstat_r( r, fd, &st ) == -1) return;
    end = (long long)st.st_size;
    r->_errno = failure;
    /* The file really ending there is a short read of its own. */
    if (got >= 0 && (long long)at >= (long long)end) return;
    reported++;
    pthread_mutex_lock( &sd_cache_mutex );
    file = sd_cache_find( sd_cache_files, fd );
    snprintf( message, sizeof(message), "[FS] %s gave %lld of %u bytes, at %lld of %lld",
              file && file->path ? file->path : "a file on the card", got, (unsigned int)len,
              at - (got > 0 ? got : 0), end );
    pthread_mutex_unlock( &sd_cache_mutex );
    wine_nx_runtime_trace( message );
}

/* The cached file for fd that a read may use, or NULL. Called with the lock held. */
static struct sd_cache_file *sd_cache_readable( void *fd )
{
    struct sd_cache_file *file;

    if (sd_cache_off || !(file = sd_cache_find( sd_cache_files, fd ))) return NULL;
    return file->cacheable && !file->write_only ? file : NULL;
}

/* A read of more than a run, carrying on where the last read of its file
 * ended, goes through the cache when the thread can read ahead of it:
 * Mewgenics reads its archive 0.6 MB at a time, which went straight to the
 * card and left it idle while the game worked on each piece. */
static int sd_ahead_large( size_t len )
{
    return sd_ahead_mode > 0 && sd_cache_positional && len <= SD_CACHE_AHEAD_MOST &&
           __atomic_load_n( &sd_ahead_running, __ATOMIC_RELAXED ) >= 0 && sd_cache_most( &sd_cache_pool ) > SD_CACHE_CHUNK;
}

/* The background thread's request: at an offset, never through libnx's file
 * position, which the program's own reads move. A refusal is not retried. */
static long long sd_ahead_read( void *key, long long offset, char *buf, size_t size )
{
    u64 start = sd_card_begin(), out = 0;
    Result rc = fsFileRead( (FsFile *)key, offset, buf, size, FsReadOption_None, &out );

    sd_card_end( start, R_SUCCEEDED( rc ) ? (long long)out : -1, size );
    if (R_SUCCEEDED( rc )) return (long long)out;
    sd_read_at_refused( "reading ahead, not retried", rc, offset, size, buf );
    return -1;
}

/* One request ahead of the readers of file, if it wants one. Called with the
 * lock held, which is let go for the request. Returns whether to go on. */
static int sd_ahead_one_locked( struct sd_cache_file *file )
{
    unsigned int window = sd_cache_most( &sd_cache_pool ), slot, generation;
    struct sd_cache_line *line;
    void *key = file->key;
    size_t want, bytes;
    long long start, got;
    char *data;

    if (sd_cache_off || !sd_cache_ahead_plan( file, &sd_cache_pool, sd_ahead_depth, &start, &want )) return 0;
    if (wine_nx_native_ballast_keep) wine_nx_native_ballast_keep( 1 );
    data = sd_cache_take( file, &sd_cache_pool, &want, &window, &bytes, &slot );
    if (wine_nx_native_ballast_keep) wine_nx_native_ballast_keep( 0 );
    if (!data) return 0;
    generation = file->generation;
    file->ahead_at = start;
    file->ahead_to = start + (long long)want;
    sd_ahead_key = key;
    pthread_mutex_unlock( &sd_cache_mutex );
    got = sd_ahead_read( key, start, data, want );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_ahead_key = NULL;
    file->ahead_at = file->ahead_to = 0;
    sd_ahead_reads++;
    if (got > 0) sd_ahead_bytes += (unsigned long long)got;
    if (got >= 0 && (size_t)got < want && generation == file->generation && !file->gone)
    {
        file->size = start + got;
        file->size_known = 1;
    }
    line = sd_cache_settle( file, &sd_cache_pool, data, bytes, slot, generation, start, got );
    if (line && got > 0) line->ahead = 1;
    else if (got > 0) sd_ahead_dropped++;
    pthread_cond_broadcast( &sd_ahead_done );
    return line && got > 0;
}

extern void wine_nx_thread_name_self( const char *name ) __attribute__((weak));

static void *sd_ahead_main( void *arg )
{
    (void)arg;
    if (wine_nx_thread_name_self) wine_nx_thread_name_self( "sd-ahead" );
    pthread_mutex_lock( &sd_cache_mutex );
    for (;;)
    {
        struct sd_cache_file *file;

        while (!sd_ahead_count) pthread_cond_wait( &sd_ahead_work, &sd_cache_mutex );
        file = sd_ahead_queue[0];
        /* Written atomically, as the read path looks at it without the lock. */
        __atomic_store_n( &sd_ahead_count, sd_ahead_count - 1, __ATOMIC_RELAXED );
        memmove( sd_ahead_queue, sd_ahead_queue + 1, sd_ahead_count * sizeof(*sd_ahead_queue) );
        file->ahead_queued = 0;
        while (sd_ahead_one_locked( file )) {}
        sd_cache_unbusy( file );
    }
    return NULL;
}

/* After a read of file: queue it for the thread when it is read in order and
 * not yet far enough ahead. Called with the lock held. */
static void sd_ahead_kick_locked( struct sd_cache_file *file )
{
    long long start;
    size_t size;

    if (sd_ahead_mode <= 0 || !sd_cache_positional || sd_cache_off || file->ahead_queued ||
        sd_ahead_count >= SD_AHEAD_QUEUE || __atomic_load_n( &sd_ahead_running, __ATOMIC_RELAXED ) < 0 ||
        !sd_cache_ahead_plan( file, &sd_cache_pool, sd_ahead_depth, &start, &size ))
        return;
    file->busy++;
    file->ahead_queued = 1;
    sd_ahead_queue[sd_ahead_count] = file;
    __atomic_store_n( &sd_ahead_count, sd_ahead_count + 1, __ATOMIC_RELAXED );
    pthread_cond_signal( &sd_ahead_work );
}

/* The thread starts at the first file worth reading ahead, outside the lock.
 * A pthread, as the log flusher is: libnx gives it cores 0-2 (thread_profile.c
 * keeps core 3 for graphics) and its default priority, and it is no Wine
 * thread, so the placement of core_place.h neither counts nor moves it. It
 * waits for the card nearly all the time. Without the thread nothing is read
 * ahead. */
static void sd_ahead_start(void)
{
    pthread_attr_t attr;
    pthread_t thread;
    int expected = 0, ok;

    if (!__atomic_compare_exchange_n( &sd_ahead_running, &expected, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED ))
        return;
    pthread_attr_init( &attr );
    /* Its malloc may, refused, reclaim through compression (zstd): a stack as
     * the runtime's other threads have, not a small one. */
    pthread_attr_setstacksize( &attr, 256 * 1024 );
    pthread_attr_setdetachstate( &attr, PTHREAD_CREATE_DETACHED );
    ok = !pthread_create( &thread, &attr, sd_ahead_main, NULL );
    pthread_attr_destroy( &attr );
    __atomic_store_n( &sd_ahead_running, ok ? 1 : -1, __ATOMIC_RELEASE );
    if (ok)
    {
        wine_nx_runtime_trace( "[FILES] reading ahead in the background (sd-readahead in settings.json): on" );
        return;
    }
    wine_nx_runtime_trace( "[FILES] no thread to read ahead in the background: reads fill as before" );
    pthread_mutex_lock( &sd_cache_mutex );
    while (sd_ahead_count)
    {
        struct sd_cache_file *file = sd_ahead_queue[sd_ahead_count - 1];

        __atomic_store_n( &sd_ahead_count, sd_ahead_count - 1, __ATOMIC_RELAXED );

        file->ahead_queued = 0;
        sd_cache_unbusy( file );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* Read len bytes into ptr at offset, or at the file position with offset -1,
 * which then moves past them as it does for a plain read.
 *
 * Reads smaller than SD_CACHE_DIRECT go through the cache, and so do larger
 * ones, up to a run, that carry on where the last read of the file ended:
 * Mewgenics reads its archive 64 KB at a time, one request each, and those
 * now come from fills of up to 512 KB. With reading ahead on, such reads go
 * through it up to SD_CACHE_AHEAD_MOST (sd_ahead_large). Other large reads go
 * straight to the card. */
static ssize_t sd_cache_read_at( struct _reent *r, void *fd, char *ptr, size_t len, long long offset )
{
    struct sd_cache_fill_ctx ctx = { r, fd };
    struct sd_cache_file *file;
    unsigned int fills = 0;
    long long got = SD_CACHE_BYPASS, pos = offset;
    int positioned = offset >= 0, cached = 0;
    char *copy = NULL;

    /* The bytes asked for may be held, in this file or another open of it. */
    if (__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED ))
    {
        sd_cache_lock();
        sd_cache_flush_for_read_locked( r, fd );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
    if (!len) return positioned ? 0 : sd_cache_base_read( r, fd, ptr, len );

    /* The cache's memory, the copy included, costs only time if it is not there. */
    if (wine_nx_native_ballast_keep) wine_nx_native_ballast_keep( 1 );
    if (!sd_cache_off && (len >= SD_CACHE_DIRECT || (copy = malloc( len ))))
    {
        if (copy) sd_cache_resize();
        sd_cache_lock();
        if ((file = sd_cache_readable( fd )) &&
            (positioned || (pos = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR )) != -1))
        {
            if (copy) cached = 1;
            else if (pos && pos == file->read_end &&
                     (len < sd_cache_most( &sd_cache_pool ) || sd_ahead_large( len ))) cached = 1;
            else file->read_end = pos + (long long)len;
        }
        if (cached && !copy)
        {
            /* Not under the lock: the heap may have to give memory back first. */
            pthread_mutex_unlock( &sd_cache_mutex );
            copy = malloc( len );
            sd_cache_lock();
            if (!copy || !(file = sd_cache_readable( fd ))) cached = 0;
        }
        if (cached)
        {
            got = sd_cache_read_locked( file, &sd_cache_pool, pos, copy, len, sd_cache_fill, &ctx, &fills,
                                        sd_cache_positional ? &sd_cache_fill_unlocked : NULL );
            /* The file position ends after the bytes returned, as for a plain read. */
            if (!positioned) sd_cache_base->seek_r( r, fd, got >= 0 ? pos + got : pos, SEEK_SET );
            /* The record of the file may have gone with a close meanwhile. */
            if (got > 0 && (file = sd_cache_readable( fd ))) sd_ahead_kick_locked( file );
        }
        pthread_mutex_unlock( &sd_cache_mutex );
        if (__atomic_load_n( &sd_ahead_count, __ATOMIC_RELAXED ) && !__atomic_load_n( &sd_ahead_running, __ATOMIC_RELAXED ))
            sd_ahead_start();
    }
    if (wine_nx_native_ballast_keep) wine_nx_native_ballast_keep( 0 );

    if (got >= 0)
    {
        memcpy( ptr, copy, (size_t)got );
        if (!fills) __atomic_add_fetch( &wine_nx_sd_hits, 1, __ATOMIC_RELAXED );
    }
    free( copy );
    if (got == SD_CACHE_BYPASS)
    {
        long long direct = positioned ? sd_cache_card_read_at( r, fd, offset, ptr, len )
                                      : sd_cache_base_read( r, fd, ptr, len );

        if (direct != (long long)len) sd_cache_report_short_read( r, fd, direct, len, offset );
        return (ssize_t)direct;
    }
    if ((size_t)got != len) sd_cache_report_short_read( r, fd, got, len, offset );
    return (ssize_t)got;  /* -1 keeps the errno of the failed request */
}

static ssize_t sd_cache_read_file( struct _reent *r, void *fd, char *ptr, size_t len )
{
    return sd_cache_read_at( r, fd, ptr, len, -1 );
}

/* pread on the card (runtime_platform.c): a read at an offset, which leaves
 * the file position alone and needs neither the seeks around it nor the lock
 * every positioned read in the process used to take. Returns -2 for a
 * descriptor that is not a file on the card, for pread to read as before. */
ssize_t wine_nx_sd_cache_pread( int fd, void *buffer, size_t size, long long offset )
{
    __handle *handle;
    size_t total = 0;

    if (!sd_cache_base || !sd_cache_positional || offset < 0) return -2;
    if (!(handle = __get_handle( fd )) || (int)handle->device != sd_cache_index || !handle->fileStruct) return -2;
    while (total < size)
    {
        ssize_t ret = sd_cache_read_at( _REENT, handle->fileStruct, (char *)buffer + total, size - total,
                                        offset + (long long)total );

        if (ret > 0)
        {
            total += (size_t)ret;
            continue;
        }
        if (!ret) break;
        return total ? (ssize_t)total : -1;
    }
    return (ssize_t)total;
}

/* The file's size on the card, or -1. */
static off_t sd_cache_card_size( struct _reent *r, void *fd )
{
    struct stat st;

    if (sd_cache_base->fstat_r( r, fd, &st ) == -1) return -1;
    return st.st_size;
}

/* A write makes what the cache holds for that path out of date. Every write on
 * the card comes through here, so caching a file a program opened for writing
 * is safe: it reads its own bytes back from the card. */
static ssize_t sd_cache_write_file( struct _reent *r, void *fd, const char *ptr, size_t len )
{
    struct sd_write_buffer *wb;
    struct sd_cache_file *file;
    ssize_t ret;
    long long at = -1;
    int held = 0, shader = 0;

    /* Nothing to write is nothing to ask the card: F.E.A.R. does it often. */
    if (!len) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    wb = sd_write_find( sd_write_buffers, fd );
    if ((file = sd_cache_find( sd_cache_files, fd )))
    {
        if ((shader = file->shader_cache)) __atomic_add_fetch( &wine_nx_sd_shader_calls, 1, __ATOMIC_RELAXED );
        /* Open once, only this open can hold chunks of the path. */
        if (file->shared) sd_cache_written( sd_cache_files, &sd_cache_pool, file->path );
        else sd_cache_drop( file, &sd_cache_pool );
        if (sd_write_hold && !file->shared && (!file->append || sd_write_append))
        {
            /* Appending, libnx writes at the file's end whatever the position:
             * the end of what is held, which only ever grows the file, or the
             * size on the card. The position the program then sees is there. */
            off_t card = wb && wb->len ? 0 : file->append ? sd_cache_card_size( r, fd ) : sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );

            if (card != -1)
            {
                int jump;

                at = file->append && wb && wb->len ? wb->start + (long long)wb->len : sd_write_position( wb, card );
                jump = wb && wb->len && (len >= SD_WRITE_DIRECT || at < wb->start || at > wb->start + (long long)wb->len ||
                                         at - wb->start + (long long)len > SD_WRITE_BUFFER_SIZE);
                if (jump) wine_nx_sd_flush_jump++;
                /* sd_write_take sends the window itself when the write
                 * leaves it (1 MB of an index is ~16 000 shaders): an index
                 * after the shaders it names, as at every other send
                 * */
                if (jump && file->shader_index) sd_cache_shaders_before_key_locked( r, fd );
                held = sd_write_take( &sd_write_buffers, fd, at, ptr, len, sd_cache_write_out, r );
                if (held == -1)
                {
                    pthread_mutex_unlock( &sd_cache_mutex );
                    if (!r->_errno) r->_errno = EIO;
                    return -1;
                }
            }
        }
    }
    /* What is held has to reach the card before these bytes do, which then go
     * where the program's position is; for an index, the shaders' first. */
    if (!held && file && file->shader_index) sd_cache_shaders_before_key_locked( r, fd );
    if (!held && sd_cache_flush_locked( r, wb ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return -1;
    }
    if (!held && wb && at != -1) sd_cache_base->seek_r( r, fd, at, SEEK_SET );
    if (!held) sd_stat_changed( file ? file->path : NULL );
    /* A file written a lot without the buffer says why, twice. */
    if (!held && file && (++file->direct_writes == 1000 || file->direct_writes == 20000))
    {
        char message[384];

        snprintf( message, sizeof(message), "[FS] %u writes straight to %s: last %u bytes%s%s%s",
                  file->direct_writes, file->path, (unsigned int)len, file->shared ? ", open more than once" : "",
                  file->append ? ", appending" : "", sd_write_hold ? "" : ", no buffer" );
        pthread_mutex_unlock( &sd_cache_mutex );
        wine_nx_runtime_trace( message );
    }
    else pthread_mutex_unlock( &sd_cache_mutex );
    if (held)
    {
        __atomic_add_fetch( &wine_nx_sd_writes_held, 1, __ATOMIC_RELAXED );
        return (ssize_t)len;
    }
    ret = sd_cache_base_write( r, fd, ptr, len, shader );
    pthread_mutex_lock( &sd_cache_mutex );
    /* A reader may have refilled the cache while the write was in flight. */
    if ((file = sd_cache_find( sd_cache_files, fd )))
    {
        if (file->shared) sd_cache_written( sd_cache_files, &sd_cache_pool, file->path );
        else sd_cache_drop( file, &sd_cache_pool );
    }
    sd_stat_changed( file ? file->path : NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

/* While bytes are held the file position is kept with them, and a seek from
 * the start or from where the file is only moves it: a save that goes back to
 * fill in a length stays in the buffer. From the end the size is the card's,
 * so what is held goes out first. */
static off_t sd_cache_seek( struct _reent *r, void *fd, off_t pos, int dir )
{
    struct sd_write_buffer *wb;

    pthread_mutex_lock( &sd_cache_mutex );
    wb = sd_write_find( sd_write_buffers, fd );
    if (wb && wb->len)
    {
        long long to = dir == SEEK_SET ? (long long)pos : dir == SEEK_CUR ? wb->pos + (long long)pos : -1;

        if (dir == SEEK_SET || dir == SEEK_CUR)
        {
            if (to >= 0) sd_write_seek( wb, to );
            pthread_mutex_unlock( &sd_cache_mutex );
            if (to < 0)
            {
                r->_errno = EINVAL;
                return -1;
            }
            return (off_t)to;
        }
        /* The shader cache's files only append: what is held ends where the
         * file does, so the seek need not send it (sd_shader_folder). */
        if (dir == SEEK_END)
        {
            const struct sd_cache_file *file = sd_cache_find( sd_cache_files, fd );

            if (file && file->shader_cache && file->append && !file->shared)
            {
                to = wb->start + (long long)wb->len + (long long)pos;
                if (to >= 0)
                {
                    sd_write_seek( wb, to );
                    __atomic_add_fetch( &wine_nx_sd_shader_end_kept, 1, __ATOMIC_RELAXED );
                }
                pthread_mutex_unlock( &sd_cache_mutex );
                if (to < 0)
                {
                    r->_errno = EINVAL;
                    return -1;
                }
                return (off_t)to;
            }
        }
        wine_nx_sd_flush_end++;
        if (sd_cache_flush_locked( r, wb ))
        {
            pthread_mutex_unlock( &sd_cache_mutex );
            return -1;
        }
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    return sd_cache_base->seek_r( r, fd, pos, dir );
}

static int sd_cache_fstat( struct _reent *r, void *fd, struct stat *st )
{
    if (sd_cache_base->fstat_r( r, fd, st ) == -1) return -1;
    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED )) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_held_size( st, sd_write_find( sd_write_buffers, fd ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    return 0;
}

static int sd_cache_fsync( struct _reent *r, void *fd )
{
    if (sd_cache_flush_fd( r, fd )) return -1;
    return sd_cache_base->fsync_r( r, fd );
}

static void sd_cache_held_size_path( const char *path, struct stat *st )
{
    const struct sd_write_buffer *wb;
    const struct sd_cache_file *file;

    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    for (wb = sd_write_buffers; wb; wb = wb->next)
        if (wb->len && (file = sd_cache_find( sd_cache_files, wb->key )) && sd_cache_same_path( file->path, path ))
            sd_cache_held_size( st, wb );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* Every 500th path stat-ed is named: the card answers each with up to five
 * requests, and a program that asks about the same files again and again is
 * worth a cache of its own. */
static void sd_cache_count_stat( const char *path )
{
    unsigned int n = __atomic_add_fetch( &wine_nx_sd_stats, 1, __ATOMIC_RELAXED );
    char message[384];

    if (n % 500) return;
    snprintf( message, sizeof(message), "[FS] stat %u: %s", n, path );
    wine_nx_runtime_trace( message );
}

/* List a directory on the card for sd_stat_cache.h: the hashes of its names.
 * Straight from the card's device, with the cache's lock free; libnx reads 32
 * names a request and copies up to NAME_MAX bytes and a terminator past them. */
static void sd_cache_list_dir( struct _reent *r, const char *dir, unsigned int token )
{
    unsigned int *names = NULL, *grown, count = 0, size = 0;
    int saved = r->_errno, done = 0, too_many = 0, absent = 0;
    u64 start = armGetSystemTick();
    char name[1024];
    struct stat st;
    DIR_ITER iter;

    memset( &iter, 0, sizeof(iter) );
    iter.device = sd_cache_index;
    /* Like the cache's, this memory costs only requests if it is not there. */
    if (wine_nx_native_ballast_keep) wine_nx_native_ballast_keep( 1 );
    if ((iter.dirStruct = malloc( sd_cache_base->dirStateSize )))
    {
        r->_errno = 0;  /* the stat's ENOENT is not the directory's */
        if (sd_cache_base->diropen_r( r, &iter, dir ))
        {
            for (;;)
            {
                r->_errno = 0;
                if (sd_cache_base->dirnext_r( r, &iter, name, &st ))
                {
                    /* The end of the directory is ENOENT. */
                    done = r->_errno == ENOENT || !r->_errno;
                    break;
                }
                if (count == SD_DIR_NAMES_MAX)
                {
                    too_many = 1;
                    break;
                }
                if (count == size)
                {
                    size = size ? size * 2 : 64;
                    if (!(grown = realloc( names, size * sizeof(*names) ))) break;
                    names = grown;
                }
                name[sizeof(name) - 1] = 0;
                names[count++] = sd_dir_name_hash( name );
            }
            sd_cache_base->dirclose_r( r, &iter );
        }
        /* No such directory: every name in it is not there (sd_stat_cache.h). */
        else absent = sd_dir_absent_kept && r->_errno == ENOENT;
        free( iter.dirStruct );
    }
    if (wine_nx_native_ballast_keep) wine_nx_native_ballast_keep( 0 );
    if (!done)
    {
        free( names );
        names = NULL;
    }
    __atomic_add_fetch( &wine_nx_sd_dir_lists, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_dir_list_ns, armTicksToNs( armGetSystemTick() - start ), __ATOMIC_RELAXED );
    pthread_mutex_lock( &sd_cache_mutex );
    if (absent) sd_dir_listed_absent( &sd_stat_cache, dir, token );
    else sd_dir_listed( &sd_stat_cache, dir, token, names, count, too_many );
    pthread_mutex_unlock( &sd_cache_mutex );
    r->_errno = saved;
}

/* A stat from the cache, or from the card and then kept. What held writes
 * will add is added either way. There are no links on the card, so stat and
 * lstat say the same. */
static int sd_cache_stat_path( struct _reent *r, const char *path, struct stat *st,
                               int (*base)( struct _reent *, const char *, struct stat * ) )
{
    char dir[SD_DIR_PATH_MAX];
    unsigned int generation, token = 0;
    int error, ret;

    pthread_mutex_lock( &sd_cache_mutex );
    if (sd_stat_lookup( &sd_stat_cache, path, st, &error ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        __atomic_add_fetch( &wine_nx_sd_stat_hits, 1, __ATOMIC_RELAXED );
        if (error)
        {
            r->_errno = error;
            return -1;
        }
        sd_cache_held_size_path( path, st );
        return 0;
    }
    if (sd_dir_absent( &sd_stat_cache, path ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        __atomic_add_fetch( &wine_nx_sd_stat_hits, 1, __ATOMIC_RELAXED );
        __atomic_add_fetch( &wine_nx_sd_dir_list_hits, 1, __ATOMIC_RELAXED );
        r->_errno = ENOENT;
        return -1;
    }
    generation = sd_stat_generation;
    pthread_mutex_unlock( &sd_cache_mutex );

    sd_cache_count_stat( path );
    ret = base( r, path, st );
    error = ret ? r->_errno : 0;
    pthread_mutex_lock( &sd_cache_mutex );
    /* Not if the card changed while it was asked. */
    if (generation == sd_stat_generation) sd_stat_store( &sd_stat_cache, path, st, error );
    if (error == ENOENT) token = sd_dir_missed( &sd_stat_cache, path, dir );
    pthread_mutex_unlock( &sd_cache_mutex );
    if (token && sd_cache_base->diropen_r && sd_cache_base->dirnext_r && sd_cache_base->dirclose_r)
        sd_cache_list_dir( r, dir, token );
    else if (token)
    {
        pthread_mutex_lock( &sd_cache_mutex );
        sd_dir_listed( &sd_stat_cache, dir, token, NULL, 0, 1 );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
    if (ret)
    {
        r->_errno = error;
        return -1;
    }
    sd_cache_held_size_path( path, st );
    return 0;
}

/* The [FILES] line's part from here. */
void wine_nx_sd_dir_report( char *buffer, size_t size )
{
    unsigned int reads, dropped, waits;
    unsigned long long bytes, used, wait_ns;
    size_t len;

    /* list_absent: listings that found no directory, kept as such;
     * list_evicted: listings dropped to list another directory. */
    snprintf( buffer, size, " lists=%u list_ms=%llu list_hits=%u list_absent=%u list_evicted=%u",
              __atomic_load_n( &wine_nx_sd_dir_lists, __ATOMIC_RELAXED ),
              __atomic_load_n( &wine_nx_sd_dir_list_ns, __ATOMIC_RELAXED ) / 1000000,
              __atomic_load_n( &wine_nx_sd_dir_list_hits, __ATOMIC_RELAXED ),
              __atomic_load_n( &sd_stat_cache.absent_lists, __ATOMIC_RELAXED ),
              __atomic_load_n( &sd_stat_cache.evicted, __ATOMIC_RELAXED ) );
    len = strlen( buffer );
    if (sd_ahead_mode <= 0 || !sd_cache_positional || __atomic_load_n( &sd_ahead_running, __ATOMIC_RELAXED ) < 0)
    {
        snprintf( buffer + len, size - len, " bg=off" );
        return;
    }
    pthread_mutex_lock( &sd_cache_mutex );
    reads = sd_ahead_reads;
    dropped = sd_ahead_dropped;
    waits = sd_ahead_waits;
    bytes = sd_ahead_bytes;
    used = sd_cache_pool.bg_used_bytes;
    wait_ns = sd_ahead_wait_ns;
    pthread_mutex_unlock( &sd_cache_mutex );
    snprintf( buffer + len, size - len, " bg_reads=%u bg_mb=%llu bg_used_mb=%llu bg_dropped=%u bg_waits=%u bg_wait_ms=%llu",
              reads, bytes >> 20, used >> 20, dropped, waits, wait_ns / 1000000 );
}

static int sd_cache_stat( struct _reent *r, const char *path, struct stat *st )
{
    return sd_cache_stat_path( r, path, st, sd_cache_base->stat_r );
}

static int sd_cache_lstat( struct _reent *r, const char *path, struct stat *st )
{
    return sd_cache_stat_path( r, path, st, sd_cache_base->lstat_r );
}

static int sd_cache_mkdir( struct _reent *r, const char *path, int mode )
{
    int ret = sd_cache_base->mkdir_r( r, path, mode );

    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( path );
    sd_dir_forget( &sd_stat_cache, path );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static int sd_cache_rmdir( struct _reent *r, const char *path )
{
    int ret = sd_cache_base->rmdir_r( r, path );

    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static DIR_ITER *sd_cache_diropen( struct _reent *r, DIR_ITER *dir, const char *path )
{
    sd_cache_flush_all( r );
    return sd_cache_base->diropen_r( r, dir, path );
}

static int sd_cache_rename( struct _reent *r, const char *old_name, const char *new_name )
{
    int ret;

    sd_cache_path_changing( old_name );
    sd_cache_path_changing( new_name );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_path_locked( r, old_name );
    sd_cache_flush_path_locked( r, new_name );
    sd_cache_forget_path( sd_cache_files, &sd_cache_pool, old_name );
    sd_cache_forget_path( sd_cache_files, &sd_cache_pool, new_name );
    pthread_mutex_unlock( &sd_cache_mutex );
    ret = sd_cache_base->rename_r( r, old_name, new_name );
    /* Everything under a directory renamed moves with it. */
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static int sd_cache_unlink( struct _reent *r, const char *name )
{
    int ret;

    sd_cache_path_changing( name );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_path_locked( r, name );
    sd_cache_forget_path( sd_cache_files, &sd_cache_pool, name );
    pthread_mutex_unlock( &sd_cache_mutex );
    ret = sd_cache_base->unlink_r( r, name );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( name );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static int sd_cache_ftruncate( struct _reent *r, void *fd, off_t len )
{
    struct sd_cache_file *file;

    pthread_mutex_lock( &sd_cache_mutex );
    if (sd_cache_flush_locked( r, sd_write_find( sd_write_buffers, fd ) ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return -1;
    }
    if ((file = sd_cache_find( sd_cache_files, fd ))) sd_cache_forget_path( sd_cache_files, &sd_cache_pool, file->path );
    sd_stat_changed( file ? file->path : NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return sd_cache_base->ftruncate_r( r, fd, len );
}

/* The path a file on the card was opened by, and whether for writing, by
 * libnx's per-open data: file pages (horizon.c) record what is read from it
 * and read it back on a session of their own. -1 for a file the cache does
 * not know (opened before it was installed, or not on the card). */
int wine_nx_sd_cache_key_path( void *key, char *path, size_t size, int *writable )
{
    const struct sd_cache_file *file;
    int ret = -1;

    if (!sd_cache_base || !key || !size) return -1;
    pthread_mutex_lock( &sd_cache_mutex );
    if ((file = sd_cache_find( sd_cache_files, key )) && file->path && strlen( file->path ) < size)
    {
        strcpy( path, file->path );
        *writable = file->writable;
        ret = 0;
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

/* sd-readahead in config/settings.json, read through libnx's own device before
 * the cache is installed: on unless false; sd-write-append beside it. */
static int sd_ahead_setting(void)
{
    struct wine_nx_config *config = malloc( sizeof(*config) );
    int on = 1;

    if (config && wine_nx_config_load( config, SD_CACHE_SETTINGS ))
    {
        on = wine_nx_config_bool( config, "sd-readahead", 1 );
        sd_write_append = wine_nx_config_bool( config, "sd-write-append", 1 );
        sd_shader_hold = wine_nx_config_bool( config, "shader-cache-writes-held", 1 );
    }
    free( config );
    return on;
}

/* sd-dir-absent in config/settings.json: a directory not there is kept as such,
 * unless false (sd_stat_cache.h, sd_dir_listed_absent). */
static int sd_dir_absent_setting(void)
{
    struct wine_nx_config *config = malloc( sizeof(*config) );
    int on = 1;

    if (config && wine_nx_config_load( config, SD_CACHE_SETTINGS )) on = wine_nx_config_bool( config, "sd-dir-absent", 1 );
    free( config );
    return on;
}

/* Replace the sdmc device in place: its index is the default device, which
 * paths without a device name rely on. Returns 0 when there is no sdmc. */
int wine_nx_sd_cache_install(void)
{
    int device = FindDevice( "sdmc:" );

    if (device < 0 || !devoptab_list[device] || sd_cache_base) return 0;
    sd_ahead_mode = sd_ahead_setting();
    sd_dir_absent_kept = sd_dir_absent_setting();
    sd_cache_base = devoptab_list[device];
    sd_cache_index = device;
    sd_cache_positional = sd_cache_base->name && !strcmp( sd_cache_base->name, "sdmc" ) && sd_cache_base->seek_r;
    sd_cache_device = *sd_cache_base;
    sd_cache_device.open_r = sd_cache_open;
    sd_cache_device.close_r = sd_cache_close;
    sd_cache_device.read_r = sd_cache_read_file;
    if (sd_cache_base->write_r) sd_cache_device.write_r = sd_cache_write_file;
    /* Holding writes back needs every way of seeing a file to send them first. */
    if (sd_cache_base->write_r && sd_cache_base->seek_r && sd_cache_base->fstat_r && sd_cache_base->stat_r)
    {
        sd_write_hold = 1;
        sd_cache_device.seek_r = sd_cache_seek;
        sd_cache_device.fstat_r = sd_cache_fstat;
        sd_cache_device.stat_r = sd_cache_stat;
        if (sd_cache_base->lstat_r) sd_cache_device.lstat_r = sd_cache_lstat;
        if (sd_cache_base->fsync_r) sd_cache_device.fsync_r = sd_cache_fsync;
        if (sd_cache_base->diropen_r) sd_cache_device.diropen_r = sd_cache_diropen;
        /* A stat kept is only right while every change on the card is seen. */
        if (sd_cache_base->mkdir_r) sd_cache_device.mkdir_r = sd_cache_mkdir;
        if (sd_cache_base->rmdir_r) sd_cache_device.rmdir_r = sd_cache_rmdir;
    }
    if (sd_cache_base->rename_r) sd_cache_device.rename_r = sd_cache_rename;
    if (sd_cache_base->unlink_r) sd_cache_device.unlink_r = sd_cache_unlink;
    if (sd_cache_base->ftruncate_r) sd_cache_device.ftruncate_r = sd_cache_ftruncate;
    devoptab_list[device] = &sd_cache_device;
    return sd_cache_positional ? 2 : 1;
}
