/* A model of the card for the SD read cache (source/sd_cache.c), run by hand
 * to compare two builds of the cache on the same reads; not part of the
 * checks, as it measures time.
 *
 * A request costs a fixed part and a transfer, fitted to the card busy time
 * in the logs: 64 KB requests went at 26 MB a busy
 * second and 128 KB ones at 37, which is 1.6 ms and then 71 MB/s. Transfers
 * share one card and go one at a time. Whether the fixed part -- the FS
 * service, ams_mitm and the card's own latency -- overlaps between requests
 * is not known: "serial" keeps it on the card too, "overlap" lets up to three
 * requests (libnx's sessions to the FS service) be in it together.
 *
 *   cc -std=gnu11 -O2 -pthread -Wno-deprecated-declarations -Itests/sd-cache-shims \
 *      tests/sd_cache_bench.c -o bench && ./bench
 * and, for the cache as it was, the same with -DSD_CACHE_C='"/old/sd_cache.c"'
 * -DOLD_PREAD (pread then went through one lock, a seek and a read).
 */
#include <assert.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef SD_CACHE_C
#define SD_CACHE_C "../source/sd_cache.c"
#endif
#include SD_CACHE_C

struct _reent test_reent;
static char heap;
char *fake_heap_start = &heap, *fake_heap_end = &heap;
const devoptab_t *devoptab_list[1];
int FindDevice( const char *name ) { return strcmp( name, "sdmc:" ) ? -1 : 0; }
void wine_nx_runtime_trace( const char *msg ) { (void)msg; }

#define FILE_SIZE (48 * 1024 * 1024)
static unsigned char card_data[FILE_SIZE];
struct bench_file { off_t pos; int flags; };

static const double fixed_ms = 1.6, card_mb_s = 71.0, scale = 0.25;
static int overlap;
static sem_t sessions;
static pthread_mutex_t card_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned int requests;

static void sleep_ms( double ms )
{
    long long ns = (long long)(ms * scale * 1e6);
    struct timespec t = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };

    nanosleep( &t, NULL );
}

static size_t card_request( long long offset, char *buf, size_t size )
{
    size_t count = offset >= FILE_SIZE ? 0 : (size_t)(FILE_SIZE - offset) < size ? (size_t)(FILE_SIZE - offset) : size;

    __atomic_add_fetch( &requests, 1, __ATOMIC_RELAXED );
    sem_wait( &sessions );
    if (!overlap) pthread_mutex_lock( &card_lock );
    sleep_ms( fixed_ms );
    if (overlap) pthread_mutex_lock( &card_lock );
    sleep_ms( (double)count / (card_mb_s * 1048576.0) * 1000.0 );
    pthread_mutex_unlock( &card_lock );
    sem_post( &sessions );
    memcpy( buf, card_data + offset, count );
    return count;
}

static int card_open( struct _reent *r, void *fd, const char *path, int flags, int mode )
{
    struct bench_file *file = fd;

    (void)r; (void)path; (void)mode;
    file->pos = 0;
    file->flags = flags;
    return 0;
}

static int card_close( struct _reent *r, void *fd ) { (void)r; (void)fd; return 0; }

static off_t card_seek( struct _reent *r, void *fd, off_t offset, int dir )
{
    struct bench_file *file = fd;

    (void)r;
    return file->pos = offset + (dir == SEEK_CUR ? file->pos : dir == SEEK_END ? FILE_SIZE : 0);
}

static ssize_t card_read( struct _reent *r, void *fd, char *buf, size_t len )
{
    struct bench_file *file = fd;
    size_t got = card_request( file->pos, buf, len );

    (void)r;
    file->pos += got;
    return (ssize_t)got;
}

static int card_fstat( struct _reent *r, void *fd, struct stat *st )
{
    (void)r; (void)fd;
    memset( st, 0, sizeof(*st) );
    st->st_size = FILE_SIZE;
    return 0;
}

Result fsFileRead( FsFile *f, s64 off, void *buf, u64 size, u32 option, u64 *out )
{
    (void)f; (void)option;
    *out = card_request( off, buf, size );
    return 0;
}

static __handle handles[16];
__handle *__get_handle( int fd ) { return fd >= 0 && fd < 16 && handles[fd].fileStruct ? &handles[fd] : NULL; }

static const devoptab_t card = {
    .name = "sdmc", .open_r = card_open, .close_r = card_close, .read_r = card_read,
    .seek_r = card_seek, .fstat_r = card_fstat,
};

/* pread as runtime_platform.c does it. */
static pthread_mutex_t positioned_io_mutex = PTHREAD_MUTEX_INITIALIZER;
static ssize_t bench_pread( struct _reent *r, int fd, char *buf, size_t size, long long offset )
{
    struct bench_file *file = handles[fd].fileStruct;
    off_t saved;
    ssize_t got;

#ifndef OLD_PREAD
    got = wine_nx_sd_cache_pread( fd, buf, size, offset );
    if (got != -2) return got;
#endif
    pthread_mutex_lock( &positioned_io_mutex );
    saved = sd_cache_device.seek_r( r, file, 0, SEEK_CUR );
    sd_cache_device.seek_r( r, file, offset, SEEK_SET );
    got = sd_cache_device.read_r( r, file, buf, size );
    sd_cache_device.seek_r( r, file, saved, SEEK_SET );
    pthread_mutex_unlock( &positioned_io_mutex );
    return got;
}

enum pattern { IN_ORDER, SCATTERED, PREAD_IN_ORDER };
struct job { const char *name; enum pattern pattern; size_t size; size_t total; int fd; struct bench_file file; double ms; };

static double now_ms(void)
{
    struct timespec t;

    clock_gettime( CLOCK_MONOTONIC, &t );
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void *run_job( void *arg )
{
    struct job *job = arg;
    struct _reent r = { 0 };
    char *buf = malloc( 1024 * 1024 );
    unsigned int seed = (unsigned int)job->fd * 7919 + 1;
    double start = now_ms();
    size_t done;

    assert( buf );
    for (done = 0; done < job->total; done += job->size)
    {
        ssize_t got;

        if (job->pattern == IN_ORDER) got = sd_cache_device.read_r( &r, &job->file, buf, job->size );
        else if (job->pattern == PREAD_IN_ORDER) got = bench_pread( &r, job->fd, buf, job->size, (long long)done );
        else
        {
            seed = seed * 1103515245 + 12345;
            sd_cache_device.seek_r( &r, &job->file, (off_t)((seed >> 4) % (FILE_SIZE - job->size)) & ~4095, SEEK_SET );
            got = sd_cache_device.read_r( &r, &job->file, buf, job->size );
        }
        assert( got == (ssize_t)job->size );
    }
    job->ms = (now_ms() - start) / scale;
    free( buf );
    return NULL;
}

static void run( const char *title, struct job *jobs, unsigned int count )
{
    pthread_t threads[8];
    unsigned int i, before = requests;
    double start = now_ms();

    for (i = 0; i < count; i++)
    {
        char path[32];

        snprintf( path, sizeof(path), "sdmc:/bench%d.bin", jobs[i].fd );
        assert( !sd_cache_device.open_r( &test_reent, &jobs[i].file, path, O_RDONLY, 0 ) );
        handles[jobs[i].fd].fileStruct = &jobs[i].file;
    }
    for (i = 0; i < count; i++) assert( !pthread_create( &threads[i], NULL, run_job, &jobs[i] ) );
    for (i = 0; i < count; i++) pthread_join( threads[i], NULL );
    printf( "  %-34s %6.1f s, %5u requests:", title, (now_ms() - start) / scale / 1000, requests - before );
    for (i = 0; i < count; i++) printf( " %s %.1f s;", jobs[i].name, jobs[i].ms / 1000 );
    printf( "\n" );
    for (i = 0; i < count; i++)
    {
        sd_cache_device.close_r( &test_reent, &jobs[i].file );
        handles[jobs[i].fd].fileStruct = NULL;
    }
}

int main(void)
{
    unsigned int i;

    for (i = 0; i < FILE_SIZE; i++) card_data[i] = (unsigned char)(i * 37 + (i >> 9));
    sem_init( &sessions, 0, 3 );
    devoptab_list[0] = &card;
    assert( wine_nx_sd_cache_install() );
    /* The pool stays at its 32 MB, memory being short: the shim's clock never
     * moves, so the size counts as settled. */
    sd_cache_pool.max = SD_CACHE_POOL_MIN;
    sd_cache_settled_at = 1;
    for (overlap = 0; overlap < 2; overlap++)
    {
        struct job archive = { "64K", IN_ORDER, 64 * 1024, 32u << 20, 3, { 0, 0 }, 0 };
        struct job buffered = { "4K", IN_ORDER, 4096, 16u << 20, 4, { 0, 0 }, 0 };
        struct job scattered = { "rand4K", SCATTERED, 4096, 2u << 20, 5, { 0, 0 }, 0 };
        struct job loader1 = { "pread16K", PREAD_IN_ORDER, 16384, 16u << 20, 6, { 0, 0 }, 0 };
        struct job loader2 = { "pread16K", PREAD_IN_ORDER, 16384, 16u << 20, 7, { 0, 0 }, 0 };
        struct job all[5];

        printf( "%s: fixed part %s\n", overlap ? "overlap" : "serial",
                overlap ? "of up to three requests at once" : "one request at a time" );
        run( "64 KB in order, alone", &archive, 1 );
        run( "4 KB in order, alone", &buffered, 1 );
        all[0] = archive; all[1] = buffered; all[2] = scattered; all[3] = loader1; all[4] = loader2;
        run( "five threads together", all, 5 );
    }
    return 0;
}
