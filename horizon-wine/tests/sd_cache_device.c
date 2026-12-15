/* Host test for the sdmc device wrapper. */
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sched.h>
#include <unistd.h>

static int fail_calloc, fail_strdup;

static void *test_calloc( size_t count, size_t size )
{
    if (fail_calloc) { fail_calloc = 0; return NULL; }
    return calloc( count, size );
}

static char *test_strdup( const char *str )
{
    if (fail_strdup) { fail_strdup = 0; return NULL; }
    return strdup( str );
}

#define calloc test_calloc
#define strdup test_strdup
#include "../source/sd_read_cache.h"
#include "../source/sd_stat_cache.h"

/* The path comparisons sd_cache.c makes itself, to see a read not make any. */
static unsigned int path_compares;

static int test_same_path( const char *a, const char *b )
{
    path_compares++;
    return sd_cache_same_path( a, b );
}

#define sd_cache_same_path test_same_path
#include "../source/sd_cache.c"
#undef sd_cache_same_path
#undef calloc
#undef strdup

struct _reent test_reent;
static char heap;
char *fake_heap_start = &heap, *fake_heap_end = &heap;
const devoptab_t *devoptab_list[1];

static unsigned char data[15 * 1024 * 1024 + 17];
static size_t data_size;
static unsigned int card_reads;
static int fail_open;
static void (*during_write)(void);
static void (*during_open)(void);
struct test_file { off_t pos; int flags; };
static struct test_file reader, writer, other;

/* Reads at an offset (fsFileRead): refused, as for a buffer the service
 * cannot map; a hook run once, after the bytes are copied, while the cache's
 * lock should be free; a check of the pool's limit on every request; and how
 * many requests must be out together before any comes back. */
static int fail_read_at, check_pool;
static void (*during_read)(void);
static unsigned int inside, want_inside, waited_out;

/* Descriptors for pread: 3 to 6 are files on the card, 7 is on another device. */
static __handle handles[8];

int FindDevice( const char *name ) { return strcmp( name, "sdmc:" ) ? -1 : 0; }
/* The log's lines, the last 64; how many said a read at an offset was refused. */
static char traced[64][256];
static unsigned int traced_count, traced_refusals;
void wine_nx_runtime_trace( const char *msg )
{
    if (!strncmp( msg, "[FS] a read at an offset was refused", 36 ))
        __atomic_add_fetch( &traced_refusals, 1, __ATOMIC_RELAXED );
    snprintf( traced[__atomic_fetch_add( &traced_count, 1, __ATOMIC_RELAXED ) % 64], sizeof(traced[0]), "%s", msg );
}

static int card_open( struct _reent *r, void *fd, const char *path, int flags, int mode )
{
    struct test_file *file = fd;

    (void)path;
    (void)mode;
    if (fail_open) { r->_errno = EACCES; return -1; }
    if (during_open) during_open();
    file->pos = 0;
    file->flags = flags;
    if (flags & O_TRUNC) data_size = 0;
    return 0;
}

/* Reading ahead (sd_ahead_main): the test's own thread, a hook run in the
 * background thread's requests after the bytes are copied, the request it is
 * in, and what the program's thread asked the card for over that range. */
static pthread_t test_main;
static void (*ahead_hook)( long long offset, size_t size );
static int ahead_inside, ahead_go, ahead_closed_inside, ahead_after_close;
static long long ahead_at, ahead_to, watch_at = -1;
static unsigned int watch_hits;
static int reader_inside;
static unsigned int ahead_overlaps;
static void *ahead_closed;

static int card_close( struct _reent *r, void *fd )
{
    (void)r;
    (void)fd;
    if (__atomic_load_n( &ahead_inside, __ATOMIC_SEQ_CST )) ahead_closed_inside++;
    return 0;
}

/* A seek that gives another thread time to seek the same file. */
static int slow_seek;

static off_t card_seek( struct _reent *r, void *fd, off_t offset, int dir )
{
    struct test_file *file = fd;
    off_t pos = offset + (dir == SEEK_CUR ? file->pos : dir == SEEK_END ? (off_t)data_size : 0);

    if (pos < 0) { r->_errno = EINVAL; return -1; }
    file->pos = pos;
    if (slow_seek)
    {
        struct timespec wait = { 0, 200000 };
        nanosleep( &wait, NULL );
    }
    return file->pos;
}

static ssize_t card_read( struct _reent *r, void *fd, char *buf, size_t len )
{
    struct test_file *file = fd;

    __atomic_add_fetch( &card_reads, 1, __ATOMIC_RELAXED );
    if ((file->flags & O_ACCMODE) == O_WRONLY) { r->_errno = EBADF; return -1; }
    if ((size_t)file->pos >= data_size) return 0;
    if (len > data_size - file->pos) len = data_size - file->pos;
    memcpy( buf, data + file->pos, len );
    file->pos += len;
    return len;
}

/* The files the card's writes went to, the first 16 since reset. */
static void *write_order[16];
static unsigned int write_order_count;

static ssize_t card_write( struct _reent *r, void *fd, const char *buf, size_t len )
{
    struct test_file *file = fd;

    if ((file->flags & O_ACCMODE) == O_RDONLY) { r->_errno = EBADF; return -1; }
    if (write_order_count < 16) write_order[write_order_count++] = fd;
    if (during_write) during_write();
    if (file->flags & O_APPEND) file->pos = data_size;
    assert( file->pos >= 0 && file->pos + len <= sizeof(data) );
    memcpy( data + file->pos, buf, len );
    file->pos += len;
    if ((size_t)file->pos > data_size) data_size = file->pos;
    return len;
}

static int card_fstat( struct _reent *r, void *fd, struct stat *st )
{
    (void)r;
    (void)fd;
    memset( st, 0, sizeof(*st) );
    st->st_size = data_size;
    return 0;
}

/* The card's /mods directory, for the listing of names that are not there
 * (sd_stat_cache.h): its names, compared as FAT does, without ASCII case.
 * Other paths are the one file of the tests above. */
#define MODS_MAX 4200
static char mods[MODS_MAX][24];
static unsigned int mods_count, mods_stats, mods_lists, mods_reads, mods_fail_at;
static void (*during_list)(void);

static int ascii_equal( const char *a, const char *b )
{
    for (;; a++, b++)
    {
        char ca = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, cb = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}

static const char *mods_name( const char *path )
{
    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    return !strncmp( path, "/mods/", 6 ) ? path + 6 : NULL;
}

static void mods_add( const char *name )
{
    assert( mods_count < MODS_MAX );
    snprintf( mods[mods_count++], sizeof(mods[0]), "%s", name );
}

/* /gone, a directory that is not there until made (and empty then); opening
 * it fails with gone_error, ENOENT unless a test says otherwise (0: the card
 * says nothing). */
static unsigned int gone_stats, gone_opens;
static int gone_made, gone_error = ENOENT;

static int gone_path( const char *path, int dir )
{
    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    return dir ? !strcmp( path, "/gone" ) : !strncmp( path, "/gone/", 6 );
}

static int card_stat( struct _reent *r, const char *path, struct stat *st )
{
    const char *name = mods_name( path );
    unsigned int i;

    if (gone_path( path, 0 ))
    {
        gone_stats++;
        r->_errno = ENOENT;
        return -1;
    }
    if (!name) return card_fstat( r, NULL, st );
    mods_stats++;
    for (i = 0; i < mods_count; i++)
        if (ascii_equal( mods[i], name )) return card_fstat( r, NULL, st );
    r->_errno = ENOENT;
    return -1;
}

static int card_mkdir( struct _reent *r, const char *path, int mode )
{
    const char *name = mods_name( path );

    (void)r;
    (void)mode;
    if (name) mods_add( name );
    if (gone_path( path, 1 )) gone_made = 1;
    return 0;
}

static int card_rename( struct _reent *r, const char *old_name, const char *new_name )
{
    const char *name = mods_name( new_name );

    (void)r;
    (void)old_name;
    if (name) mods_add( name );
    return 0;
}

/* A listing reads the names there when it opened the directory. */
struct mods_dir { unsigned int next, end; };

static DIR_ITER *card_diropen( struct _reent *r, DIR_ITER *iter, const char *path )
{
    struct mods_dir *dir = iter->dirStruct;

    if (gone_path( path, 1 ))
    {
        gone_opens++;
        if (gone_made)
        {
            dir->next = dir->end = 0;
            return iter;
        }
        if (gone_error) r->_errno = gone_error;
        return NULL;
    }
    if (strcmp( path, "sdmc:/mods" ) && strcmp( path, "/mods" ))
    {
        r->_errno = ENOENT;
        return NULL;
    }
    mods_lists++;
    dir->next = 0;
    dir->end = mods_count;
    return iter;
}

static int card_dirnext( struct _reent *r, DIR_ITER *iter, char *name, struct stat *st )
{
    struct mods_dir *dir = iter->dirStruct;
    void (*hook)(void) = during_list;

    if (hook)
    {
        during_list = NULL;
        hook();
    }
    if (dir->next == dir->end)
    {
        r->_errno = ENOENT;
        return -1;
    }
    if (mods_fail_at && dir->next == mods_fail_at)
    {
        r->_errno = EIO;
        return -1;
    }
    mods_reads++;
    memset( st, 0, sizeof(*st) );
    strcpy( name, mods[dir->next++] );
    return 0;
}

static int card_dirclose( struct _reent *r, DIR_ITER *iter ) { (void)r; (void)iter; return 0; }

Result fsFileRead( FsFile *f, s64 off, void *buf, u64 size, u32 option, u64 *out )
{
    struct test_file *file = (struct test_file *)f;
    void (*hook)(void) = during_read;
    size_t count = 0;

    (void)option;
    __atomic_add_fetch( &card_reads, 1, __ATOMIC_RELAXED );
    if (off == __atomic_load_n( &watch_at, __ATOMIC_SEQ_CST )) __atomic_add_fetch( &watch_hits, 1, __ATOMIC_SEQ_CST );
    if (check_pool)
    {
        pthread_mutex_lock( &sd_cache_mutex );
        assert( sd_cache_pool.used + sd_cache_pool.flying <= sd_cache_pool.max );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
    if (fail_read_at) return 0x2ee202;
    if ((file->flags & O_ACCMODE) == O_WRONLY) return 0x2ee402;
    if (want_inside)
    {
        struct timespec wait = { 0, 1000000 };
        unsigned int i;

        __atomic_add_fetch( &inside, 1, __ATOMIC_SEQ_CST );
        for (i = 0; i < 3000 && __atomic_load_n( &inside, __ATOMIC_SEQ_CST ) < want_inside; i++) nanosleep( &wait, NULL );
        if (i == 3000) __atomic_store_n( &waited_out, 1, __ATOMIC_SEQ_CST );
    }
    if ((size_t)off < data_size)
    {
        count = data_size - (size_t)off < size ? data_size - (size_t)off : size;
        memcpy( buf, data + off, count );
    }
    *out = count;
    if (hook)
    {
        during_read = NULL;
        hook();
    }
    if (pthread_equal( pthread_self(), test_main ))
    {
        long long at = __atomic_load_n( &ahead_at, __ATOMIC_SEQ_CST ), to = __atomic_load_n( &ahead_to, __ATOMIC_SEQ_CST );

        if (to && off < to && off + (long long)size > at) ahead_overlaps++;
    }
    else
    {
        void (*background)( long long, size_t ) = ahead_hook;

        /* Checked as the request comes in: one out at the close came in before. */
        if (ahead_closed && (void *)f == ahead_closed) __atomic_add_fetch( &ahead_after_close, 1, __ATOMIC_SEQ_CST );
        if (background)
        {
            ahead_hook = NULL;
            background( off, size );
        }
    }
    return 0;
}

__handle *__get_handle( int fd )
{
    return fd >= 0 && fd < 8 && handles[fd].fileStruct ? &handles[fd] : NULL;
}

static const devoptab_t card = {
    .name = "sdmc",
    .open_r = card_open, .close_r = card_close, .read_r = card_read, .write_r = card_write,
    .seek_r = card_seek, .fstat_r = card_fstat, .stat_r = card_stat,
    .mkdir_r = card_mkdir, .rename_r = card_rename, .dirStateSize = sizeof(struct mods_dir),
    .diropen_r = card_diropen, .dirnext_r = card_dirnext, .dirclose_r = card_dirclose,
};

/* Until the background thread has nothing queued and nothing out. */
static void ahead_idle(void)
{
    struct timespec wait = { 0, 1000000 };
    unsigned int i;

    for (i = 0; i < 5000; i++)
    {
        int idle;

        pthread_mutex_lock( &sd_cache_mutex );
        idle = !sd_ahead_count && !sd_ahead_key;
        pthread_mutex_unlock( &sd_cache_mutex );
        if (idle) return;
        nanosleep( &wait, NULL );
    }
    assert( !"the background thread never went idle" );
}

/* Until flag is set, 3 s at most; returns whether it was. */
static int wait_for( int *flag )
{
    struct timespec wait = { 0, 1000000 };
    unsigned int i;

    for (i = 0; i < 3000; i++)
    {
        if (__atomic_load_n( flag, __ATOMIC_SEQ_CST )) return 1;
        nanosleep( &wait, NULL );
    }
    return 0;
}

static void reset(void)
{
    size_t i;

    while (sd_cache_files) sd_cache_close( &test_reent, sd_cache_files->key );
    ahead_idle();
    sd_ahead_mode = 0;
    sd_ahead_reads = sd_ahead_dropped = sd_ahead_waits = 0;
    sd_ahead_bytes = sd_ahead_wait_ns = sd_cache_pool.bg_used_bytes = 0;
    ahead_hook = NULL;
    ahead_inside = ahead_go = ahead_closed_inside = ahead_after_close = 0;
    ahead_at = ahead_to = 0;
    watch_at = -1;
    watch_hits = reader_inside = 0;
    ahead_overlaps = 0;
    ahead_closed = NULL;
    sd_stat_forget_all( &sd_stat_cache );
    mods_count = mods_stats = mods_lists = mods_reads = mods_fail_at = 0;
    wine_nx_sd_dir_lists = wine_nx_sd_dir_list_hits = 0;
    gone_stats = gone_opens = gone_made = 0;
    gone_error = ENOENT;
    sd_stat_cache.absent_lists = sd_stat_cache.evicted = 0;
    sd_dir_absent_kept = 1;
    during_list = NULL;
    assert( !sd_cache_pool.used && !sd_cache_pool.held && !sd_write_buffers && !sd_cache_shared_files );
    assert( !sd_cache_pool.flying );
    sd_cache_pool.max = SD_CACHE_POOL_MIN;
    sd_cache_pool.ahead_fills = sd_cache_pool.ahead_hits = 0;
    sd_cache_off = fail_open = fail_read_at = check_pool = slow_seek = 0;
    card_reads = wine_nx_sd_reads = wine_nx_sd_hits = wine_nx_sd_parallel = 0;
    inside = want_inside = waited_out = 0;
    sd_cache_settled_at = 0;
    during_write = NULL;
    during_open = NULL;
    during_read = NULL;
    write_order_count = 0;
    memset( handles, 0, sizeof(handles) );
    handles[7].device = 1;
    handles[7].fileStruct = &other;
    data_size = sizeof(data);
    for (i = 0; i < data_size; i++) data[i] = (unsigned char)(i * 37 + (i >> 9));
}

static char read_byte( struct test_file *file )
{
    char value;

    assert( !sd_cache_seek( &test_reent, file, 0, SEEK_SET ) );
    assert( sd_cache_read_file( &test_reent, file, &value, 1 ) == 1 );
    return value;
}

static void test_open_writer(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/other.bin", O_RDONLY, 0 ) );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR, 0 ) );
    assert( !sd_cache_off );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
    assert( read_byte( &writer ) == data[0] && card_reads == 2 );
    assert( read_byte( &writer ) == data[0] && card_reads == 2 );
}

static void test_open_failure(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    read_byte( &reader );
    fail_open = 1;
    assert( sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR | O_TRUNC, 0 ) == -1 );
    assert( test_reent._errno == EACCES && !sd_cache_off );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
}

static void test_tracking_failure(void)
{
    const int flags[] = { O_RDONLY, O_RDWR, O_RDWR | O_CREAT, O_RDWR | O_TRUNC, O_WRONLY | O_APPEND };
    unsigned int i, allocation;

    for (allocation = 0; allocation < 2; allocation++)
    for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++)
    {
        reset();
        assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
        read_byte( &reader );
        if (allocation) fail_strdup = 1;
        else fail_calloc = 1;
        assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", flags[i], 0 ) );
        assert( !sd_cache_find( sd_cache_files, &writer ) );
        assert( sd_cache_off == ((flags[i] & O_ACCMODE) != O_RDONLY) );
        assert( sd_cache_pool.used == (sd_cache_off ? 0 : 1) );
    }
}

static void test_truncate(void)
{
    char byte;

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    read_byte( &reader );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR | O_TRUNC, 0 ) );
    assert( !sd_cache_off );
    assert( !sd_cache_seek( &test_reent, &reader, 0, SEEK_SET ) );
    assert( !sd_cache_read_file( &test_reent, &reader, &byte, 1 ) );
}

static void test_held_write(void)
{
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR | O_CREAT, 0 ) );
    read_byte( &writer );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    assert( data[0] != 'X' );
    assert( read_byte( &writer ) == 'X' && data[0] == 'X' );
    assert( read_byte( &writer ) == 'X' && card_reads == 2 );
}

static void read_while_writing(void)
{
    struct stat st;

    assert( read_byte( &reader ) == data[0] );
    assert( !sd_cache_stat( &test_reent, "sdmc:/cache.bin", &st ) );
    assert( st.st_size == (off_t)data_size );
}

static void test_shared_write(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/CACHE.BIN", O_RDWR | O_CREAT, 0 ) );
    read_byte( &reader );
    during_write = read_while_writing;
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    during_write = NULL;
    assert( data[0] == 'X' );
    assert( read_byte( &reader ) == 'X' );
    assert( sd_cache_shared_files == 2 );
}

/* A log written a few bytes at a time while another file is read a few bytes
 * at a time (Cryostasis loading): the reads leave the log's bytes held and do
 * not compare its path, and the log still reads back what was written. */
static void test_read_other_file(void)
{
    unsigned int i;

    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/render.log", O_RDWR | O_CREAT, 0 ) );
    assert( !sd_cache_open( &test_reent, &other, "sdmc:/data.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    path_compares = 0;
    for (i = 0; i < 1000; i++) assert( read_byte( &other ) == data[0] );
    assert( !path_compares && data[0] != 'X' && sd_write_find( sd_write_buffers, &writer )->len == 1 );
    assert( read_byte( &writer ) == 'X' && data[0] == 'X' );
}

/* A held byte written while a second open of its path is being made: that open
 * found nothing held when it sent the path's bytes out, yet must read it. */
static void write_held(void)
{
    during_open = NULL;
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    assert( data[0] != 'X' );
}

static void test_held_during_open(void)
{
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/save.bin", O_RDWR | O_CREAT, 0 ) );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    during_open = write_held;
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/SAVE.BIN", O_RDONLY, 0 ) );
    assert( !during_open && sd_cache_shared_files == 2 );
    assert( read_byte( &reader ) == 'X' && data[0] == 'X' );
}

static void test_append(void)
{
    struct stat st;
    char byte;

    data_size = 1024;
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_WRONLY | O_APPEND, 0 ) );
    read_byte( &reader );
    during_write = read_while_writing;
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    during_write = NULL;
    assert( sd_cache_seek( &test_reent, &reader, 1024, SEEK_SET ) == 1024 );
    assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 && byte == 'X' );
    assert( !sd_cache_stat( &test_reent, "sdmc:/cache.bin", &st ) && st.st_size == 1025 );
}

/* Appending to a file open once (a+, a log a line at a time): held, at the
 * file's end whatever the position, and on the card before a read of the same
 * open, a seek from the end, a second open of the path and the close. */
static void test_append_held(void)
{
    unsigned int writes = wine_nx_sd_writes;
    struct stat st;
    char byte;

    data_size = 1024;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/game.log", O_RDWR | O_APPEND, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "AB", 2 ) == 2 );
    assert( sd_cache_write_file( &test_reent, &writer, "C", 1 ) == 1 );
    assert( wine_nx_sd_writes == writes && data_size == 1024 );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == 1027 );
    /* A read of the same open sees them. */
    assert( sd_cache_seek( &test_reent, &writer, 1024, SEEK_SET ) == 1024 );
    assert( sd_cache_read_file( &test_reent, &writer, &byte, 1 ) == 1 && byte == 'A' );
    assert( data_size == 1027 && !memcmp( data + 1024, "ABC", 3 ) );
    /* At the end, not at the position the read left. */
    writes = wine_nx_sd_writes;
    assert( sd_cache_write_file( &test_reent, &writer, "D", 1 ) == 1 && wine_nx_sd_writes == writes );
    assert( data[1025] == 'B' && data_size == 1027 );
    /* From the end: the card's size, with what was held on it. */
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_END ) == 1028 && data[1027] == 'D' );
    /* A seek back while bytes are held: the next append still goes at the end. */
    assert( sd_cache_write_file( &test_reent, &writer, "E", 1 ) == 1 );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "F", 1 ) == 1 );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 1030 );
    assert( data_size == 1028 && data[0] != 'E' && data[0] != 'F' );
    /* A second open of the path finds them on the card. */
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/GAME.LOG", O_RDONLY, 0 ) );
    assert( data_size == 1030 && !memcmp( data + 1028, "EF", 2 ) );
    assert( sd_cache_seek( &test_reent, &reader, 1029, SEEK_SET ) == 1029 );
    assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 && byte == 'F' );
    /* Open twice now, appends go straight to the card. */
    writes = wine_nx_sd_writes;
    assert( sd_cache_write_file( &test_reent, &writer, "G", 1 ) == 1 );
    assert( wine_nx_sd_writes == writes + 1 && data_size == 1031 && data[1030] == 'G' );
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( !sd_cache_close( &test_reent, &writer ) );
    /* Open once again: held, and on the card at the close. */
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/game.log", O_WRONLY | O_APPEND, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "HI", 2 ) == 2 && data_size == 1031 );
    assert( !sd_cache_close( &test_reent, &writer ) );
    assert( data_size == 1033 && !memcmp( data + 1031, "HI", 2 ) );
    /* sd-write-append false: straight to the card, as before. */
    sd_write_append = 0;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/game.log", O_WRONLY | O_APPEND, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "J", 1 ) == 1 && data_size == 1034 && data[1033] == 'J' );
    assert( !sd_cache_close( &test_reent, &writer ) );
    sd_write_append = 1;
}

static void test_tiny_reads(void)
{
    const size_t sizes[] = { 1, 4, 16 };
    unsigned int requests = 0;
    size_t offset = 0;
    char buf[2313];

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDWR, 0 ) );
    while (offset < data_size)
    {
        size_t size = requests % 32 == 31 ? sizeof(buf) : sizes[requests % 3];

        if (size > data_size - offset) size = data_size - offset;
        assert( sd_cache_read_file( &test_reent, &reader, buf, size ) == (ssize_t)size );
        assert( !memcmp( buf, data + offset, size ) );
        offset += size;
        requests++;
    }
    printf( "tiny reads: %u requests, %u card reads, %u KiB cached\n",
            requests, card_reads, sd_cache_pool.used * SD_CACHE_CHUNK / 1024 );
    /* A chunk, two, then runs: the file is read in order. */
    assert( card_reads == 2 + (data_size - 3 * SD_CACHE_CHUNK + SD_CACHE_RUN - 1) / SD_CACHE_RUN );
    assert( sd_cache_pool.used <= SD_CACHE_LINES * (SD_CACHE_RUN / SD_CACHE_CHUNK) );
}

/* A pool of max chunks that stays so: sd_cache_resize would set it from the
 * heap on the next read (the shim's clock never moves, so "settled now" holds). */
static void set_pool_max( unsigned int max )
{
    sd_cache_pool.max = max;
    sd_cache_settled_at = 1;
    sd_cache_trim( &sd_cache_pool );
}

/* Mewgenics reads its archive 64 KB at a time. The first read goes to the card
 * as it is; the next, where it ended, is read ahead, in fills that grow to a
 * run. A 64 KB read anywhere else still goes straight to the card. */
static void test_large_in_order(void)
{
    static char buf[64 * 1024];
    const size_t end = 8 * 1024 * 1024;
    unsigned int reads = 0, before, i;
    size_t offset;

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/resources.gpak", O_RDONLY, 0 ) );
    for (offset = 0; offset < end; offset += sizeof(buf), reads++)
    {
        assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
        assert( !memcmp( buf, data + offset, sizeof(buf) ) );
        assert( reader.pos == (off_t)(offset + sizeof(buf)) );
    }
    printf( "64 KB in order: %u reads, %u card reads, %u read ahead, %u answered from them\n",
            reads, card_reads, sd_cache_pool.ahead_fills, sd_cache_pool.ahead_hits );
    assert( card_reads == 2 + (end - 2 * SD_CACHE_CHUNK + SD_CACHE_RUN - 1) / SD_CACHE_RUN );
    assert( sd_cache_pool.ahead_hits >= reads / 2 );
    assert( sd_cache_pool.used <= SD_CACHE_LINES * (SD_CACHE_RUN / SD_CACHE_CHUNK) );

    before = card_reads;
    for (i = 0; i < 20; i++)
    {
        offset = (size_t)(i * 7 + 3) * 300 * 1024 % (data_size - sizeof(buf));
        assert( sd_cache_seek( &test_reent, &reader, (off_t)offset, SEEK_SET ) == (off_t)offset );
        assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
        assert( !memcmp( buf, data + offset, sizeof(buf) ) );
    }
    assert( card_reads == before + 20 );
}

/* The end of a file read ahead: a short last read, then nothing, and no
 * request past the end once it is known. */
static void test_end_in_order(void)
{
    static char buf[64 * 1024];
    size_t offset = 0;
    unsigned int before;

    data_size = 5 * SD_CACHE_CHUNK + 1234;
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/resources.gpak", O_RDONLY, 0 ) );
    while (offset + sizeof(buf) <= data_size)
    {
        assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
        assert( !memcmp( buf, data + offset, sizeof(buf) ) );
        offset += sizeof(buf);
    }
    assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == (ssize_t)(data_size - offset) );
    assert( !memcmp( buf, data + offset, data_size - offset ) && reader.pos == (off_t)data_size );
    before = card_reads;
    assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == 0 );
    assert( sd_cache_read_file( &test_reent, &reader, buf, 10 ) == 0 );
    assert( card_reads == before && reader.pos == (off_t)data_size );
    handles[3].fileStruct = &reader;
    assert( wine_nx_sd_cache_pread( 3, buf, 100, (long long)data_size - 10 ) == 10 );
    assert( !memcmp( buf, data + data_size - 10, 10 ) );
    assert( !wine_nx_sd_cache_pread( 3, buf, 100, (long long)data_size ) );
    assert( !wine_nx_sd_cache_pread( 3, buf, 100, (long long)data_size + 5000 ) );
    assert( !wine_nx_sd_cache_pread( 3, buf, sizeof(buf), (long long)data_size + 5000 ) );
}

/* pread on the card reads at the offset and leaves the position alone; a
 * descriptor elsewhere is left to pread. A read the service refuses goes
 * libnx's way, and the position still stays. */
static void test_pread(void)
{
    static char big[300 * 1024];
    char buf[3000];
    unsigned int before, lines, i;

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/log.txt", O_WRONLY | O_CREAT, 0 ) );
    handles[3].fileStruct = &reader;
    handles[4].fileStruct = &writer;
    assert( sd_cache_seek( &test_reent, &reader, 77, SEEK_SET ) == 77 );
    assert( wine_nx_sd_cache_pread( 3, buf, sizeof(buf), 5000 ) == (ssize_t)sizeof(buf) );
    assert( !memcmp( buf, data + 5000, sizeof(buf) ) && reader.pos == 77 );
    assert( wine_nx_sd_cache_pread( 3, big, sizeof(big), 1000 ) == (ssize_t)sizeof(big) );
    assert( !memcmp( big, data + 1000, sizeof(big) ) && reader.pos == 77 );
    assert( wine_nx_sd_cache_pread( 3, big, sizeof(big), (long long)data_size - 1000 ) == 1000 );
    assert( !memcmp( big, data + data_size - 1000, 1000 ) && reader.pos == 77 );
    assert( wine_nx_sd_cache_pread( 7, buf, 10, 0 ) == -2 && wine_nx_sd_cache_pread( 6, buf, 10, 0 ) == -2 );
    assert( wine_nx_sd_cache_pread( 3, buf, 10, -1 ) == -2 );

    fail_read_at = 1;
    before = wine_nx_sd_read_at_failed;
    lines = traced_refusals;
    assert( wine_nx_sd_cache_pread( 3, buf, 100, 3 * SD_CACHE_CHUNK + 5 ) == 100 );
    /* Said, with what the card answered, while there are lines left. */
    if (before < 4)
    {
        char want[160];

        snprintf( want, sizeof(want), "[FS] a read at an offset was refused (a reader's, retried by a seek): "
                  "rc=0x2ee202 size=%u offset=%u buf=", (unsigned int)SD_CACHE_CHUNK, 3 * SD_CACHE_CHUNK );
        assert( traced_refusals == lines + 1 );
        assert( !strncmp( traced[(traced_count - 1) % 64], want, strlen( want ) ) );
    }
    assert( !memcmp( buf, data + 3 * SD_CACHE_CHUNK + 5, 100 ) && reader.pos == 77 );
    assert( wine_nx_sd_cache_pread( 3, big, sizeof(big), 9 * SD_CACHE_CHUNK ) == (ssize_t)sizeof(big) );
    assert( !memcmp( big, data + 9 * SD_CACHE_CHUNK, sizeof(big) ) && reader.pos == 77 );
    assert( wine_nx_sd_read_at_failed == before + 2 );
    /* A few lines a run, however many refusals; counted all the same. */
    for (i = 0; i < 6; i++)
        assert( wine_nx_sd_cache_pread( 3, big, sizeof(big), (i + 12) * SD_CACHE_CHUNK ) == (ssize_t)sizeof(big) );
    assert( wine_nx_sd_read_at_failed == before + 8 );
    assert( traced_refusals - lines == (before >= 4 ? 0 : 4 - before) );
    if (before < 4) assert( strstr( traced[(traced_count - 1) % 64], "; no more of these this run" ) );
    fail_read_at = 0;

    /* Not open for reading: the card's refusal, and no cache for it. */
    test_reent._errno = 0;
    assert( wine_nx_sd_cache_pread( 4, buf, 10, 0 ) == -1 && test_reent._errno == EBADF );
    assert( sd_cache_read_file( &test_reent, &writer, buf, 10 ) == -1 && test_reent._errno == EBADF );
    assert( sd_cache_pool.used == 2 );  /* 5000 and 3 * SD_CACHE_CHUNK + 5; the large reads went straight */
}

/* Refused reads at an offset of one file, from several threads at once: each
 * goes libnx's way by a seek, and must read at its own offset, not at the one
 * another thread sought to between its seek and its read. */
static void *refused_pread_thread( void *arg )
{
    static char bufs[4][SD_CACHE_DIRECT];
    char *buf = bufs[(size_t)arg];
    unsigned int i;

    for (i = 0; i < 40; i++)
    {
        long long at = (long long)(((size_t)arg * 40 + i) * 7919 % (data_size - sizeof(bufs[0])));

        assert( wine_nx_sd_cache_pread( 3, buf, sizeof(bufs[0]), at ) == (ssize_t)sizeof(bufs[0]) );
        assert( !memcmp( buf, data + at, sizeof(bufs[0]) ) );
    }
    return NULL;
}

static void test_refused_pread_parallel(void)
{
    pthread_t threads[4];
    size_t i;

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    handles[3].fileStruct = &reader;
    assert( sd_cache_seek( &test_reent, &reader, 77, SEEK_SET ) == 77 );
    fail_read_at = slow_seek = 1;
    for (i = 0; i < 4; i++) assert( !pthread_create( &threads[i], NULL, refused_pread_thread, (void *)i ) );
    for (i = 0; i < 4; i++) assert( !pthread_join( threads[i], NULL ) );
    assert( reader.pos == 77 );
}

/* The card is read with the cache's lock let go. */
static void lock_free(void)
{
    assert( !pthread_mutex_trylock( &sd_cache_mutex ) );
    pthread_mutex_unlock( &sd_cache_mutex );
}

static void test_fill_unlocked(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    during_read = lock_free;
    read_byte( &reader );
    assert( !during_read );
    handles[3].fileStruct = &reader;
    during_read = lock_free;
    {
        char buf[10];

        assert( wine_nx_sd_cache_pread( 3, buf, 10, 5 * SD_CACHE_CHUNK ) == 10 );
    }
    assert( !during_read );
}

/* A write to the path while a fill is out: the read may return what was there
 * before, but the fill is not kept, and the next read sees the write. */
static void write_during_fill(void)
{
    assert( sd_cache_seek( &test_reent, &writer, 10, SEEK_SET ) == 10 );
    assert( sd_cache_write_file( &test_reent, &writer, "Y", 1 ) == 1 );
    assert( data[10] == 'Y' );
}

static void test_write_during_fill(void)
{
    char buf[20];

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/save.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/SAVE.bin", O_RDWR, 0 ) );
    data[10] = 'X';
    during_read = write_during_fill;
    assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
    assert( buf[10] == 'X' && !during_read && !sd_cache_pool.used );
    assert( read_byte( &reader ) == data[0] );
    assert( sd_cache_seek( &test_reent, &reader, 10, SEEK_SET ) == 10 );
    assert( sd_cache_read_file( &test_reent, &reader, buf, 1 ) == 1 && buf[0] == 'Y' );
}

/* The file closed while its fill is out: the read still returns the bytes,
 * and the record and the buffer go when it comes back. */
static void close_during_fill(void)
{
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( !sd_cache_find( sd_cache_files, &reader ) );
}

static void test_close_during_fill(void)
{
    char buf[20];

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    during_read = close_during_fill;
    assert( sd_cache_read_file( &test_reent, &reader, buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
    assert( !memcmp( buf, data, sizeof(buf) ) && !sd_cache_pool.used && !sd_cache_pool.flying );
    /* libnx hands the same key to the next open. */
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/other.bin", O_RDONLY, 0 ) );
    assert( read_byte( &reader ) == data[0] && sd_cache_pool.used == 1 );
}

/* Two fills of the same bytes, the second made while the first is out: one
 * line is kept. */
static void read_same_chunk(void)
{
    char buf[10];

    assert( wine_nx_sd_cache_pread( 3, buf, sizeof(buf), 200 ) == 10 && !memcmp( buf, data + 200, 10 ) );
}

static void test_same_chunk_twice(void)
{
    char buf[10];

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    handles[3].fileStruct = &reader;
    during_read = read_same_chunk;
    assert( wine_nx_sd_cache_pread( 3, buf, sizeof(buf), 100 ) == 10 && !memcmp( buf, data + 100, 10 ) );
    assert( card_reads == 2 && sd_cache_pool.used == 1 && !sd_cache_pool.flying );
    assert( wine_nx_sd_cache_pread( 3, buf, sizeof(buf), 300 ) == 10 && card_reads == 2 );
}

/* Files read in order with little room: what is held and what is out never
 * passes the pool's limit, and a run that finds no room reads a chunk. */
static void test_pool_bound(void)
{
    static struct test_file files[6];
    static char buf[64 * 1024];
    size_t offset;
    unsigned int i;

    set_pool_max( 33 );
    for (i = 0; i < 6; i++)
    {
        char path[32];

        snprintf( path, sizeof(path), "sdmc:/pack%u.bin", i );
        assert( !sd_cache_open( &test_reent, &files[i], path, O_RDONLY, 0 ) );
    }
    check_pool = 1;
    for (offset = 0; offset < 4 * 1024 * 1024; offset += sizeof(buf))
        for (i = 0; i < 6; i++)
        {
            size_t size = i % 2 ? sizeof(buf) : 4096;

            assert( sd_cache_seek( &test_reent, &files[i], 0, SEEK_CUR ) == (off_t)(i % 2 ? offset : offset / 16) );
            assert( sd_cache_read_file( &test_reent, &files[i], buf, size ) == (ssize_t)size );
            assert( !memcmp( buf, data + (i % 2 ? offset : offset / 16), size ) );
        }
    assert( sd_cache_pool.used <= sd_cache_pool.max && sd_cache_pool.ahead_fills );
    /* No room left for runs at all: chunks. */
    set_pool_max( 8 );
    for (i = 0; i < 6; i++)
    {
        assert( sd_cache_read_file( &test_reent, &files[i], buf, 4096 ) == 4096 );
        assert( sd_cache_pool.used <= 8 );
    }
}

/* A fill out to the card counts against the pool: a second fill made
 * meanwhile, with the pool full, makes room for both, not just its own. */
static struct test_file flying_files[6];

static void read_other_while_flying(void)
{
    char buf[10];

    assert( sd_cache_pool.flying == 2 );
    unsigned int before;

    assert( sd_cache_read_file( &test_reent, &flying_files[5], buf, sizeof(buf) ) == 10 );
    assert( !memcmp( buf, data, 10 ) );
    /* Kept, not read around the cache. */
    before = card_reads;
    assert( sd_cache_seek( &test_reent, &flying_files[5], 0, SEEK_SET ) == 0 );
    assert( sd_cache_read_file( &test_reent, &flying_files[5], buf, sizeof(buf) ) == 10 && card_reads == before );
}

static void test_flying_counted(void)
{
    static char buf[64 * 1024];
    unsigned int i, k;

    set_pool_max( 33 );
    for (i = 0; i < 6; i++)
    {
        char path[32];

        snprintf( path, sizeof(path), "sdmc:/fly%u.bin", i );
        assert( !sd_cache_open( &test_reent, &flying_files[i], path, O_RDONLY, 0 ) );
    }
    /* Fill the pool: scattered chunks of four files. */
    for (i = 0; i < 4; i++)
        for (k = 0; k < 8; k++)
        {
            assert( sd_cache_seek( &test_reent, &flying_files[i], (off_t)(k * 2 + 1) * SD_CACHE_CHUNK, SEEK_SET ) >= 0 );
            assert( sd_cache_read_file( &test_reent, &flying_files[i], buf, 10 ) == 10 );
        }
    assert( sd_cache_pool.used == 32 );
    check_pool = 1;
    /* A file read in order: its second 64 KB read fills two chunks ahead. */
    assert( sd_cache_read_file( &test_reent, &flying_files[4], buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
    during_read = read_other_while_flying;
    assert( sd_cache_read_file( &test_reent, &flying_files[4], buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
    assert( !during_read && !memcmp( buf, data + sizeof(buf), sizeof(buf) ) );
    assert( sd_cache_pool.used <= sd_cache_pool.max && !sd_cache_pool.flying );
}

/* Threads reading different files have their requests out together: each
 * waits, up to three seconds, for the others to be inside. */
static struct test_file thread_files[3];

static void *read_thread( void *arg )
{
    struct test_file *file = arg;
    struct _reent r = { 0 };
    char buf[100];

    assert( sd_cache_read_file( &r, file, buf, sizeof(buf) ) == (ssize_t)sizeof(buf) );
    assert( !memcmp( buf, data, sizeof(buf) ) );
    return NULL;
}

static void test_parallel(void)
{
    pthread_t threads[3];
    unsigned int i;

    for (i = 0; i < 3; i++) assert( !sd_cache_open( &test_reent, &thread_files[i], "sdmc:/cache.bin", O_RDONLY, 0 ) );
    want_inside = 3;
    for (i = 0; i < 3; i++) assert( !pthread_create( &threads[i], NULL, read_thread, &thread_files[i] ) );
    for (i = 0; i < 3; i++) pthread_join( threads[i], NULL );
    printf( "parallel: %u requests out at once\n", wine_nx_sd_parallel );
    assert( !waited_out && wine_nx_sd_parallel == 3 && card_reads == 3 );
}

/* Readers in four threads, reads and preads of all sizes on three opens of a
 * path, while a fifth thread writes the same bytes back over it: every read
 * returns the card's bytes, whatever was dropped or closed meanwhile. */
static struct test_file stress_files[4];
static int stress_done;

static void *stress_reader( void *arg )
{
    unsigned int which = (unsigned int)(size_t)arg, seed = which * 7919 + 1, i;
    static char bufs[4][200 * 1024];
    char *buf = bufs[which];
    struct _reent r = { 0 };

    for (i = 0; i < 4000; i++)
    {
        size_t size, offset;

        seed = seed * 1103515245 + 12345;
        size = (seed >> 8) % 4 == 0 ? 64 * 1024 : 1 + (seed >> 12) % 6000;
        if ((seed >> 20) % 16 == 0) size = sizeof(bufs[0]);
        offset = (seed >> 3) % (data_size - size);
        if ((seed >> 16) % 3 && which < 3)
        {
            assert( wine_nx_sd_cache_pread( 3 + which, buf, size, (long long)offset ) == (ssize_t)size );
        }
        else
        {
            struct test_file *file = which < 3 ? &stress_files[which] : &stress_files[3];

            if (which == 3 && !(i % 500))
            {
                assert( !sd_cache_close( &r, file ) );
                assert( !sd_cache_open( &r, file, "sdmc:/STRESS.bin", O_RDONLY, 0 ) );
            }
            if ((seed >> 24) % 4) offset = (size_t)sd_cache_seek( &r, file, 0, SEEK_CUR );
            if (offset + size > data_size) offset = 0;
            assert( sd_cache_seek( &r, file, (off_t)offset, SEEK_SET ) == (off_t)offset );
            assert( sd_cache_read_file( &r, file, buf, size ) == (ssize_t)size );
        }
        assert( !memcmp( buf, data + offset, size ) );
    }
    return NULL;
}

static void *stress_writer( void *arg )
{
    static struct test_file file;
    struct _reent r = { 0 };
    unsigned int seed = 5;

    (void)arg;
    assert( !sd_cache_open( &r, &file, "sdmc:/stress.bin", O_RDWR, 0 ) );
    while (!__atomic_load_n( &stress_done, __ATOMIC_SEQ_CST ))
    {
        size_t offset;
        unsigned char copy[512];

        seed = seed * 1103515245 + 12345;
        offset = (seed >> 4) % (data_size - sizeof(copy));
        memcpy( copy, data + offset, sizeof(copy) );
        assert( sd_cache_seek( &r, &file, (off_t)offset, SEEK_SET ) == (off_t)offset );
        assert( sd_cache_write_file( &r, &file, (const char *)copy, sizeof(copy) ) == (ssize_t)sizeof(copy) );
    }
    assert( !sd_cache_close( &r, &file ) );
    return NULL;
}

static void test_stress(void)
{
    pthread_t readers[4], writer_thread;
    unsigned int i;

    set_pool_max( 40 );
    check_pool = 1;
    for (i = 0; i < 4; i++)
    {
        assert( !sd_cache_open( &test_reent, &stress_files[i], "sdmc:/stress.bin", O_RDONLY, 0 ) );
        if (i < 3) handles[3 + i].fileStruct = &stress_files[i];
    }
    stress_done = 0;
    assert( !pthread_create( &writer_thread, NULL, stress_writer, NULL ) );
    for (i = 0; i < 4; i++) assert( !pthread_create( &readers[i], NULL, stress_reader, (void *)(size_t)i ) );
    for (i = 0; i < 4; i++) pthread_join( readers[i], NULL );
    __atomic_store_n( &stress_done, 1, __ATOMIC_SEQ_CST );
    pthread_join( writer_thread, NULL );
    printf( "stress: %u card reads, at most %u out at once, %u waits for the lock\n",
            card_reads, wine_nx_sd_parallel, wine_nx_sd_lock_waits );
    assert( sd_cache_pool.used + sd_cache_pool.flying <= sd_cache_pool.max && !sd_cache_pool.flying );
}

/* Reading ahead in the background. Mewgenics reads its archive 0.6 MB at a
 * time and works on each piece: from the third read on, every read finds its
 * bytes fetched by the thread meanwhile and asks the card for nothing. */
#define AHEAD_PIECE (630 * 1024)

static void ahead_open( struct test_file *file, int handle, const char *path )
{
    set_pool_max( 256 );
    sd_ahead_mode = 1;
    assert( !sd_cache_open( &test_reent, file, path, O_RDONLY, 0 ) );
    handles[handle].fileStruct = file;
}

static void ahead_read( int handle, long long offset )
{
    static char buf[AHEAD_PIECE];

    assert( wine_nx_sd_cache_pread( handle, buf, AHEAD_PIECE, offset ) == AHEAD_PIECE );
    assert( !memcmp( buf, data + offset, AHEAD_PIECE ) );
}

static void test_ahead_in_order(void)
{
    unsigned int reads = 0, before;
    long long offset;
    char report[320];

    ahead_open( &reader, 3, "sdmc:/resources.gpak" );
    for (offset = 0; offset + AHEAD_PIECE <= 12 * 1024 * 1024; offset += AHEAD_PIECE, reads++)
    {
        before = wine_nx_sd_hits;
        ahead_read( 3, offset );
        if (reads >= 2) assert( wine_nx_sd_hits == before + 1 );
        ahead_idle();
        /* Two reads' worth past the last, once the thread is under way. */
        if (reads >= 1)
            assert( sd_cache_holds( sd_cache_find( sd_cache_files, &reader ), offset + 3 * AHEAD_PIECE - 1 ) );
        assert( sd_cache_pool.used + sd_cache_pool.flying <= sd_cache_pool.max );
    }
    wine_nx_sd_dir_report( report, sizeof(report) );
    printf( "0.6 MB in order: %u reads, %u card reads, %u of them ahead, %llu of %llu KB used;%s\n", reads,
            card_reads, sd_ahead_reads, sd_cache_pool.bg_used_bytes >> 10, sd_ahead_bytes >> 10, report );
    assert( sd_ahead_reads >= (reads - 2) * AHEAD_PIECE / SD_CACHE_RUN );
    assert( sd_cache_pool.bg_used_bytes + 4 * SD_CACHE_RUN >= sd_ahead_bytes && !sd_ahead_waits );
    assert( strstr( report, " bg_reads=" ) );
}

/* A read at bytes the thread has out waits for them instead of asking the
 * card for them too. */
static void wait_for_reader( long long offset, size_t size )
{
    __atomic_store_n( &ahead_at, offset, __ATOMIC_SEQ_CST );
    __atomic_store_n( &ahead_to, offset + (long long)size, __ATOMIC_SEQ_CST );
    __atomic_store_n( &ahead_inside, 1, __ATOMIC_SEQ_CST );
    if (!wait_for( (int *)&sd_ahead_waits )) __atomic_store_n( &waited_out, 1, __ATOMIC_SEQ_CST );
    __atomic_store_n( &ahead_inside, 0, __ATOMIC_SEQ_CST );
}

static void test_ahead_wait(void)
{
    ahead_open( &reader, 3, "sdmc:/resources.gpak" );
    ahead_read( 3, 0 );
    ahead_hook = wait_for_reader;
    ahead_read( 3, AHEAD_PIECE );
    assert( wait_for( &ahead_inside ) );
    ahead_read( 3, 2 * AHEAD_PIECE );
    ahead_idle();
    printf( "waited %u times, %u requests of the reader over the thread's\n", sd_ahead_waits, ahead_overlaps );
    assert( !waited_out && sd_ahead_waits >= 1 && !ahead_overlaps );
}

/* The file closed while the thread's request is out: the close waits for it
 * before libnx ends the FsFile, the thread makes no request for it after,
 * and what it brought is thrown away. libnx hands the key to the next open. */
static void wait_for_close( long long offset, size_t size )
{
    struct timespec wait = { 0, 5000000 };

    (void)offset;
    (void)size;
    __atomic_store_n( &ahead_inside, 1, __ATOMIC_SEQ_CST );
    wait_for( &ahead_go );
    nanosleep( &wait, NULL );
    __atomic_store_n( &ahead_inside, 0, __ATOMIC_SEQ_CST );
}

static void test_ahead_close(void)
{
    ahead_open( &reader, 3, "sdmc:/resources.gpak" );
    ahead_read( 3, 0 );
    ahead_hook = wait_for_close;
    ahead_read( 3, AHEAD_PIECE );
    assert( wait_for( &ahead_inside ) );
    __atomic_store_n( &ahead_go, 1, __ATOMIC_SEQ_CST );
    ahead_closed = &reader;
    assert( !sd_cache_close( &test_reent, &reader ) );
    ahead_idle();
    printf( "closed with a request out: %d requests at the close, %d after it\n", ahead_closed_inside, ahead_after_close );
    assert( !ahead_closed_inside && !ahead_after_close && !sd_cache_pool.used && !sd_cache_pool.flying );
    ahead_closed = NULL;
    ahead_open( &reader, 3, "sdmc:/other.bin" );
    ahead_read( 3, 0 );
    ahead_read( 3, AHEAD_PIECE );
    ahead_idle();
    ahead_read( 3, 2 * AHEAD_PIECE );
    /* The thread may still be keeping what it brought; the pool is read after it. */
    ahead_idle();
    assert( sd_cache_pool.used <= SD_CACHE_LINES * (SD_CACHE_RUN / SD_CACHE_CHUNK) );
}

/* A write to the path while the thread's request is out: what it brought is
 * not kept, and the next read sees the write. */
static void write_in_thread_range( long long offset, size_t size )
{
    (void)size;
    __atomic_store_n( &ahead_at, offset, __ATOMIC_SEQ_CST );
    __atomic_store_n( &ahead_inside, 1, __ATOMIC_SEQ_CST );
    wait_for( &ahead_go );
    __atomic_store_n( &ahead_inside, 0, __ATOMIC_SEQ_CST );
}

static void test_ahead_write(void)
{
    long long at;
    char byte, value;

    ahead_open( &reader, 3, "sdmc:/save.bin" );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/SAVE.bin", O_RDWR, 0 ) );
    ahead_read( 3, 0 );
    ahead_hook = write_in_thread_range;
    ahead_read( 3, AHEAD_PIECE );
    assert( wait_for( &ahead_inside ) );
    at = __atomic_load_n( &ahead_at, __ATOMIC_SEQ_CST ) + 1000;
    value = (char)(data[at] ^ 0x5a);
    assert( sd_cache_seek( &test_reent, &writer, (off_t)at, SEEK_SET ) == (off_t)at );
    assert( sd_cache_write_file( &test_reent, &writer, &value, 1 ) == 1 && data[at] == (unsigned char)value );
    __atomic_store_n( &ahead_go, 1, __ATOMIC_SEQ_CST );
    ahead_idle();
    printf( "written with a request out: %u thrown away\n", sd_ahead_dropped );
    assert( sd_ahead_dropped == 1 );
    assert( wine_nx_sd_cache_pread( 3, &byte, 1, at ) == 1 && byte == value );
}

/* A read of the file out to the card in one thread, while another's read
 * sends the thread ahead: the thread reads on past the first one's bytes
 * instead of asking for them again. */

static void reader_waits_for_thread(void)
{
    __atomic_store_n( &reader_inside, 1, __ATOMIC_SEQ_CST );
    wait_for( &ahead_inside );
}

static void mark_inside( long long offset, size_t size )
{
    (void)offset;
    (void)size;
    __atomic_store_n( &ahead_inside, 1, __ATOMIC_SEQ_CST );
}

static void *read_at_watch( void *arg )
{
    char buf[4096];

    (void)arg;
    assert( wine_nx_sd_cache_pread( 3, buf, sizeof(buf), watch_at ) == (ssize_t)sizeof(buf) );
    assert( !memcmp( buf, data + watch_at, sizeof(buf) ) );
    return NULL;
}

static void test_ahead_reader_out(void)
{
    const struct sd_cache_file *file;
    pthread_t thread;
    char buf[4096];
    long long held;

    ahead_open( &reader, 3, "sdmc:/resources.gpak" );
    ahead_read( 3, 0 );
    ahead_read( 3, AHEAD_PIECE );
    ahead_idle();
    file = sd_cache_find( sd_cache_files, &reader );
    for (held = 2 * AHEAD_PIECE; sd_cache_holds( file, held ); held++) {}
    assert( held % SD_CACHE_CHUNK == 0 );
    watch_at = held;
    during_read = reader_waits_for_thread;
    assert( !pthread_create( &thread, NULL, read_at_watch, NULL ) );
    assert( wait_for( &reader_inside ) );
    ahead_hook = mark_inside;
    assert( wine_nx_sd_cache_pread( 3, buf, sizeof(buf), held - (long long)sizeof(buf) ) == (ssize_t)sizeof(buf) );
    assert( wait_for( &ahead_inside ) );
    pthread_join( thread, NULL );
    ahead_idle();
    printf( "a reader's request out: %u requests at its offset\n", watch_hits );
    assert( watch_hits == 1 && !ahead_hook );
}

/* Reads here and there are not read ahead, and large ones go to the card as
 * they are. */
static void test_ahead_random(void)
{
    static char buf[AHEAD_PIECE];
    unsigned int i, seed = 11, large = 0, before;

    ahead_open( &reader, 3, "sdmc:/random.bin" );
    for (i = 0; i < 60; i++)
    {
        size_t size, offset;

        seed = seed * 1103515245 + 12345;
        size = i % 2 ? AHEAD_PIECE : 4096 + (seed >> 8) % 60000;
        offset = (seed >> 4) % (data_size - size);
        before = card_reads;
        assert( wine_nx_sd_cache_pread( 3, buf, size, (long long)offset ) == (ssize_t)size );
        assert( !memcmp( buf, data + offset, size ) );
        if (i % 2)
        {
            assert( card_reads == before + 1 );
            large++;
        }
        ahead_idle();
    }
    printf( "here and there: %u large reads, %u read ahead\n", large, sd_ahead_reads );
    assert( !sd_ahead_reads );
}

/* sd-readahead false: reads in order of 0.6 MB go to the card as they are. */
static void test_ahead_off(void)
{
    unsigned int reads = 0;
    long long offset;
    char report[320];

    ahead_open( &reader, 3, "sdmc:/resources.gpak" );
    sd_ahead_mode = 0;
    for (offset = 0; offset + AHEAD_PIECE <= 6 * 1024 * 1024; offset += AHEAD_PIECE, reads++) ahead_read( 3, offset );
    ahead_idle();
    wine_nx_sd_dir_report( report, sizeof(report) );
    assert( card_reads == reads && !sd_ahead_reads && strstr( report, " bg=off" ) );
}

/* Two readers of a path in order, a third closing and opening its own again,
 * and a writer putting the same bytes back all over it: every read returns
 * the card's bytes, and the pool keeps its limit. */
static struct test_file ahead_files[3];
static int ahead_done;

static void *ahead_reader( void *arg )
{
    unsigned int which = (unsigned int)(size_t)arg, seed = which * 31 + 7, i;
    static char bufs[3][700 * 1024];
    char *buf = bufs[which];
    struct _reent r = { 0 };
    size_t offset = 0;

    for (i = 0; i < 300; i++)
    {
        size_t size;

        seed = seed * 1103515245 + 12345;
        size = (seed >> 8) % 4 ? 600 * 1024 + (seed >> 12) % (100 * 1024) : 64 * 1024 + (seed >> 12) % 4096;
        if (!((seed >> 20) % 40)) offset = (seed >> 3) % (data_size / 2);
        if (offset + size > data_size) offset = 0;
        if (which < 2)
            assert( wine_nx_sd_cache_pread( 3 + which, buf, size, (long long)offset ) == (ssize_t)size );
        else
        {
            if (!(i % 25))
            {
                assert( !sd_cache_close( &r, &ahead_files[2] ) );
                assert( !sd_cache_open( &r, &ahead_files[2], "sdmc:/AHEAD.bin", O_RDONLY, 0 ) );
            }
            assert( sd_cache_seek( &r, &ahead_files[2], (off_t)offset, SEEK_SET ) == (off_t)offset );
            assert( sd_cache_read_file( &r, &ahead_files[2], buf, size ) == (ssize_t)size );
        }
        assert( !memcmp( buf, data + offset, size ) );
        offset += size;
    }
    return NULL;
}

static void *ahead_writer( void *arg )
{
    static struct test_file file;
    struct _reent r = { 0 };
    unsigned int seed = 3;

    (void)arg;
    assert( !sd_cache_open( &r, &file, "sdmc:/ahead.bin", O_RDWR, 0 ) );
    while (!__atomic_load_n( &ahead_done, __ATOMIC_SEQ_CST ))
    {
        struct timespec wait = { 0, 3000000 };  /* a write drops what was read ahead: room for some */
        unsigned char copy[256];
        size_t offset;

        seed = seed * 1103515245 + 12345;
        offset = (seed >> 4) % (data_size - sizeof(copy));
        memcpy( copy, data + offset, sizeof(copy) );
        assert( sd_cache_seek( &r, &file, (off_t)offset, SEEK_SET ) == (off_t)offset );
        assert( sd_cache_write_file( &r, &file, (const char *)copy, sizeof(copy) ) == (ssize_t)sizeof(copy) );
        nanosleep( &wait, NULL );
    }
    assert( !sd_cache_close( &r, &file ) );
    return NULL;
}

static void test_ahead_stress(void)
{
    pthread_t readers[3], writer_thread;
    unsigned int i;

    set_pool_max( 64 );
    sd_ahead_mode = 1;
    check_pool = 1;
    for (i = 0; i < 3; i++)
    {
        assert( !sd_cache_open( &test_reent, &ahead_files[i], "sdmc:/ahead.bin", O_RDONLY, 0 ) );
        if (i < 2) handles[3 + i].fileStruct = &ahead_files[i];
    }
    ahead_done = 0;
    assert( !pthread_create( &writer_thread, NULL, ahead_writer, NULL ) );
    for (i = 0; i < 3; i++) assert( !pthread_create( &readers[i], NULL, ahead_reader, (void *)(size_t)i ) );
    for (i = 0; i < 3; i++) pthread_join( readers[i], NULL );
    __atomic_store_n( &ahead_done, 1, __ATOMIC_SEQ_CST );
    pthread_join( writer_thread, NULL );
    ahead_idle();
    printf( "ahead stress: %u card reads, %u ahead (%u thrown away), %u waits\n",
            card_reads, sd_ahead_reads, sd_ahead_dropped, sd_ahead_waits );
    fflush( stdout );
    assert( sd_ahead_reads > 20 );
    assert( sd_cache_pool.used + sd_cache_pool.flying <= sd_cache_pool.max && !sd_cache_pool.flying );
}

static int mods_missing( const char *name )
{
    char path[64];
    struct stat st;

    snprintf( path, sizeof(path), "sdmc:/mods/%s", name );
    if (!sd_cache_stat( &test_reent, path, &st )) return 0;
    assert( test_reent._errno == ENOENT );
    return 1;
}

/* Mewgenics' mod patches: the card is asked for the first few, then the
 * directory is listed once and the rest are answered from the listing. A name
 * there in another case, with other letters or a dot at its end is asked. */
static void test_dir_listing(void)
{
    char name[32];
    unsigned int i;

    mods_add( "body.gon" );
    mods_add( "Mod.txt" );
    assert( mods_missing( "a.gon.patch" ) && mods_missing( "b.gon.patch" ) );
    assert( mods_stats == 2 && mods_lists == 0 );
    assert( mods_missing( "c.gon.patch" ) );
    assert( mods_stats == 3 && mods_lists == 1 && wine_nx_sd_dir_lists == 1 );
    for (i = 0; i < 100; i++)
    {
        snprintf( name, sizeof(name), "item%u.gon.patch", i );
        assert( mods_missing( name ) );
    }
    assert( mods_stats == 3 && mods_lists == 1 && wine_nx_sd_dir_list_hits == 100 );
    printf( "103 missing names: %u stats, %u listing\n", mods_stats, mods_lists );
    assert( !mods_missing( "MOD.TXT" ) && !mods_missing( "BODY.GON" ) && mods_stats == 5 );
    assert( mods_missing( "\xc3\xa4.patch" ) && mods_stats == 6 );
    assert( mods_missing( "body.gon." ) && mods_stats == 7 );
    assert( mods_lists == 1 );
}

/* A name made in the directory is found: creating a file, making a directory
 * or renaming something into it forgets the listing. */
static void test_dir_names_made(void)
{
    struct test_file file;
    struct stat st;

    mods_add( "body.gon" );
    assert( mods_missing( "a" ) && mods_missing( "b" ) && mods_missing( "c" ) && mods_lists == 1 );
    assert( !sd_cache_open( &test_reent, &file, "sdmc:/mods/new.gon.patch", O_WRONLY | O_CREAT, 0666 ) );
    mods_add( "new.gon.patch" );
    assert( !sd_cache_close( &test_reent, &file ) );
    assert( !sd_cache_stat( &test_reent, "sdmc:/mods/new.gon.patch", &st ) );
    assert( mods_missing( "d" ) && mods_missing( "e" ) && mods_missing( "f" ) && mods_lists == 2 );
    assert( !sd_cache_mkdir( &test_reent, "/mods/extra", 0777 ) );
    assert( !sd_cache_stat( &test_reent, "sdmc:/mods/extra", &st ) );
    assert( mods_missing( "g" ) && mods_missing( "h" ) && mods_missing( "i" ) && mods_lists == 3 );
    assert( !sd_cache_rename( &test_reent, "sdmc:/other/x.gon.patch", "sdmc:/mods/x.gon.patch" ) );
    assert( !sd_cache_stat( &test_reent, "sdmc:/mods/x.gon.patch", &st ) );
}

/* A file made while the directory is listed, and then, before that listing
 * ends, three more names missed and the directory listed again: the first
 * listing, which does not have the file, is not kept. */
static void make_during_list(void)
{
    struct test_file file;

    assert( !sd_cache_open( &test_reent, &file, "sdmc:/mods/late.gon.patch", O_WRONLY | O_CREAT, 0666 ) );
    mods_add( "late.gon.patch" );
    assert( !sd_cache_close( &test_reent, &file ) );
    assert( mods_missing( "x" ) && mods_missing( "y" ) && mods_missing( "z" ) && mods_lists == 2 );
}

static void test_dir_made_during_listing(void)
{
    struct stat st;

    during_list = make_during_list;
    assert( mods_missing( "a" ) && mods_missing( "b" ) && mods_missing( "c" ) && mods_lists == 2 );
    assert( mods_stats == 6 );
    assert( !sd_cache_stat( &test_reent, "sdmc:/mods/late.gon.patch", &st ) );
    assert( mods_missing( "d" ) && mods_stats == 7 && mods_lists == 2 );
}

/* A directory of more names than are kept is listed once, then asked for each. */
static void test_dir_too_big(void)
{
    char name[32];
    unsigned int i;

    for (i = 0; i < SD_DIR_NAMES_MAX + 1; i++)
    {
        snprintf( name, sizeof(name), "f%u", i );
        mods_add( name );
    }
    for (i = 0; i < 20; i++)
    {
        snprintf( name, sizeof(name), "missing%u", i );
        assert( mods_missing( name ) );
    }
    assert( mods_lists == 1 && mods_stats == 20 && !wine_nx_sd_dir_list_hits );
}

/* A listing the card broke off is not kept: the names after it would be missed. */
static void test_dir_read_fails(void)
{
    mods_add( "a.gon" );
    mods_add( "b.gon" );
    mods_fail_at = 1;
    assert( mods_missing( "x" ) && mods_missing( "y" ) && mods_missing( "z" ) && mods_lists == 1 );
    assert( mods_missing( "w" ) && mods_stats == 4 && !wine_nx_sd_dir_list_hits );
}

static int gone_missing( const char *name )
{
    char path[64];
    struct stat st;

    snprintf( path, sizeof(path), "sdmc:/gone/%s", name );
    if (!sd_cache_stat( &test_reent, path, &st )) return 0;
    assert( test_reent._errno == ENOENT );
    return 1;
}

static void gone_missing_many( const char *prefix, unsigned int count )
{
    char name[32];
    unsigned int i;

    for (i = 0; i < count; i++)
    {
        snprintf( name, sizeof(name), "%s%u", prefix, i );
        assert( gone_missing( name ) );
    }
}

/* A directory that is not there: three names missed, one listing that finds
 * no directory, and from then every name in it is "not there" without a
 * request. Making it asks the card again. Only ENOENT says it is not there: a
 * listing refused otherwise, or by a card that said nothing, is tried again.
 * sd-dir-absent false: as before, listed again every three names. */
static void test_dir_absent(void)
{
    char report[512];

    assert( gone_missing( "a" ) && gone_missing( "b" ) && gone_missing( "c" ) );
    assert( gone_stats == 3 && gone_opens == 1 && sd_stat_cache.absent_lists == 1 );
    gone_missing_many( "item", 50 );
    assert( gone_stats == 3 && gone_opens == 1 && wine_nx_sd_dir_list_hits == 50 );
    wine_nx_sd_dir_report( report, sizeof(report) );
    assert( strstr( report, " list_absent=1 list_evicted=0" ) );
    printf( "53 names in a directory not there: %u stats, %u listing\n", gone_stats, gone_opens );
    /* Made: the card is asked, and three misses list it, empty now (an empty
     * listing is not kept, as before). */
    assert( !sd_cache_mkdir( &test_reent, "sdmc:/gone", 0777 ) );
    assert( gone_missing( "d" ) && gone_stats == 4 );
    assert( gone_missing( "e" ) && gone_missing( "f" ) && gone_opens == 2 && gone_stats == 6 );
    assert( gone_missing( "g" ) && gone_stats == 7 && sd_stat_cache.absent_lists == 1 );

    /* Refused by another error, or without one: not kept. */
    gone_made = 0;
    sd_stat_forget_all( &sd_stat_cache );
    gone_error = EIO;
    gone_missing_many( "eio", 6 );
    assert( gone_opens == 4 && gone_stats == 13 && sd_stat_cache.absent_lists == 1 );
    sd_stat_forget_all( &sd_stat_cache );
    gone_error = 0;
    gone_missing_many( "quiet", 6 );
    assert( gone_opens == 6 && gone_stats == 19 && sd_stat_cache.absent_lists == 1 );

    /* Off. */
    sd_stat_forget_all( &sd_stat_cache );
    gone_error = ENOENT;
    sd_dir_absent_kept = 0;
    gone_missing_many( "off", 6 );
    assert( gone_opens == 8 && gone_stats == 25 && sd_stat_cache.absent_lists == 1 );
}

/* Every take of the cache's lock is counted (sd_lock_counted): a stat that
 * waits while another thread holds it is a wait; with the real clock
 * (SD_TEST_REAL_CLOCK, check_sd_cache_lock.py) the hold is timed and named,
 * from a lock and from a trylock, and a sleep in a condition variable is no
 * hold. */
static int lock_holding;
#ifdef SD_TEST_REAL_CLOCK
static pthread_cond_t lock_cond = PTHREAD_COND_INITIALIZER;
#endif

static void lock_hold_long(void)
{
    pthread_mutex_lock( &sd_cache_mutex );
    __atomic_store_n( &lock_holding, 1, __ATOMIC_SEQ_CST );
    usleep( 30000 );
    pthread_mutex_unlock( &sd_cache_mutex );
}

static void *lock_holder( void *arg )
{
    (void)arg;
    lock_hold_long();
    return NULL;
}

#ifdef SD_TEST_REAL_CLOCK
static void lock_try_hold(void)
{
    assert( !pthread_mutex_trylock( &sd_cache_mutex ) );
    usleep( 20000 );
    pthread_mutex_unlock( &sd_cache_mutex );
}

static void *lock_sleeper( void *arg )
{
    (void)arg;
    pthread_mutex_lock( &sd_cache_mutex );
    __atomic_store_n( &lock_holding, 1, __ATOMIC_SEQ_CST );
    while (__atomic_load_n( &lock_holding, __ATOMIC_SEQ_CST ) == 1) pthread_cond_wait( &lock_cond, &sd_cache_mutex );
    pthread_mutex_unlock( &sd_cache_mutex );
    __atomic_store_n( &lock_holding, 3, __ATOMIC_SEQ_CST );
    return NULL;
}
#endif

static void test_lock_counted(void)
{
    char report[512];
    unsigned int waits = wine_nx_sd_lock_waits;
    unsigned long long held = wine_nx_sd_lock_held_ns;
    pthread_t thread;
    struct stat st;

    __atomic_store_n( &lock_holding, 0, __ATOMIC_SEQ_CST );
    assert( !pthread_create( &thread, NULL, lock_holder, NULL ) );
    while (!__atomic_load_n( &lock_holding, __ATOMIC_SEQ_CST )) sched_yield();
    sd_cache_stat( &test_reent, "sdmc:/mods/held.gon", &st );
    assert( !pthread_join( thread, NULL ) );
    assert( wine_nx_sd_lock_waits == waits + 1 );
    wine_nx_sd_cache_report( report, sizeof(report) );
    assert( strstr( report, " sd_held_ms=" ) && strstr( report, " sd_held_max_us=" ) );
#ifdef SD_TEST_REAL_CLOCK
    assert( wine_nx_sd_lock_wait_ns >= 10000000 && wine_nx_sd_lock_held_ns - held >= 25000000 );
    assert( strstr( report, " sd_held_at=lock_hold_long:" ) );
    /* The report starts the longest over: a trylock's shorter hold is the longest next. */
    lock_try_hold();
    wine_nx_sd_cache_report( report, sizeof(report) );
    assert( strstr( report, " sd_held_at=lock_try_hold:" ) );
    /* 50 ms asleep in a condition variable: no hold of that length. */
    held = wine_nx_sd_lock_held_ns;
    __atomic_store_n( &lock_holding, 0, __ATOMIC_SEQ_CST );
    assert( !pthread_create( &thread, NULL, lock_sleeper, NULL ) );
    while (!__atomic_load_n( &lock_holding, __ATOMIC_SEQ_CST )) sched_yield();
    /* Nobody takes the lock meanwhile: woken without it. */
    usleep( 50000 );
    __atomic_store_n( &lock_holding, 2, __ATOMIC_SEQ_CST );
    while (__atomic_load_n( &lock_holding, __ATOMIC_SEQ_CST ) != 3)
    {
        pthread_cond_signal( &lock_cond );
        usleep( 1000 );
    }
    assert( !pthread_join( thread, NULL ) );
    assert( wine_nx_sd_lock_held_ns - held < 25000000 );
    printf( "the lock: a wait of %llu ms seen, its holder named\n", wine_nx_sd_lock_wait_ns / 1000000 );
#else
    (void)held;
#endif
}

/* Mesa's way of adding shaders to its cache file (fossilize_db.c,
 * foz_write_entry, through newlib's 1 KB buffer): a seek to the end, the
 * position asked for, the entry in pieces of up to 1 KB. The runtime's send
 * comes every ticks_every entries (DmC compiled about 65 shaders a second,
 * 13 between sends 200 ms apart), and every 500th entry a shader is read
 * back, as a cache hit does. Returns the requests the card got. */
#define SHADER_ENTRIES 3000
static unsigned char shader_byte( unsigned int entry, size_t i )
{
    return (unsigned char)(entry * 131u + i * 7u + (i >> 8));
}

static size_t shader_size( unsigned int entry )
{
    return 1500 + (entry * 2654435761u) % 4500;
}

static unsigned int shader_cache_run( const char *path, unsigned int ticks_every )
{
    static unsigned char piece[1024], back[6000];
    unsigned int writes = wine_nx_sd_writes, entry;
    long long end = 0, starts[SHADER_ENTRIES];

    data_size = 0;
    assert( !sd_cache_open( &test_reent, &writer, path, O_RDWR | O_APPEND | O_CREAT, 0 ) );
    for (entry = 0; entry < SHADER_ENTRIES; entry++)
    {
        size_t size = shader_size( entry ), done, i;

        assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_END ) == end );
        assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == end );
        starts[entry] = end;
        for (done = 0; done < size; done += i)
        {
            size_t n = size - done < sizeof(piece) ? size - done : sizeof(piece);

            for (i = 0; i < n; i++) piece[i] = shader_byte( entry, done + i );
            assert( sd_cache_write_file( &test_reent, &writer, (const char *)piece, n ) == (ssize_t)n );
        }
        end += (long long)size;
        if (entry % ticks_every == ticks_every - 1) wine_nx_sd_cache_tick();
        if (entry % 500 == 499)
        {
            unsigned int old = entry - 250;

            assert( sd_cache_seek( &test_reent, &writer, starts[old], SEEK_SET ) == starts[old] );
            assert( sd_cache_read_file( &test_reent, &writer, (char *)back, shader_size( old ) ) ==
                    (ssize_t)shader_size( old ) );
            for (i = 0; i < shader_size( old ); i++) assert( back[i] == shader_byte( old, i ) );
        }
    }
    assert( !sd_cache_close( &test_reent, &writer ) );
    /* Every byte on the card, where Mesa's positions said. */
    assert( (long long)data_size == end );
    for (entry = 0; entry < SHADER_ENTRIES; entry++)
    {
        size_t i;

        for (i = 0; i < shader_size( entry ); i++) assert( data[starts[entry] + i] == shader_byte( entry, i ) );
    }
    return wine_nx_sd_writes - writes;
}

/* The shader cache's files: held through Mesa's seeks to the end, sent
 * by the runtime's periodic send in chunks of 256 KB or after 10 sends, all
 * of it at a read, a second open, the close; as before with
 * shader-cache-writes-held false and for files elsewhere. */
static void test_shader_chunks(void)
{
    unsigned int before, after, calls, writes, kept, flushes;
    unsigned long long bytes;
    char byte;

    assert( wine_nx_sd_cache_shader_folder( "sdmc:/switch/autorun-cache/mesa-1234//" ) );
    /* As before: the setting off, or a file outside the folder. */
    sd_shader_hold = 0;
    before = shader_cache_run( "sdmc:/switch/autorun-cache/mesa-1234/sf/nvk/foz_cache.foz", 13 );
    sd_shader_hold = 1;
    assert( shader_cache_run( "sdmc:/switch/autorun-cache/mesa-12345/foz_cache.foz", 13 ) == before );
    assert( !wine_nx_sd_shader_calls && !wine_nx_sd_shader_writes && !wine_nx_sd_shader_end_kept );
    /* Held in chunks: requests by the chunk, not by the shader. */
    flushes = wine_nx_sd_flush_end;
    after = shader_cache_run( "sdmc:/SWITCH/autorun-cache/mesa-1234/sf/nvk/foz_cache.foz", 13 );
    calls = wine_nx_sd_shader_calls;
    writes = wine_nx_sd_shader_writes;
    kept = wine_nx_sd_shader_end_kept;
    bytes = wine_nx_sd_shader_bytes;
    printf( "Mesa's cache, %u shaders: %u requests to the card instead of %u, for %u write calls; "
            "%u seeks to the end kept what was held\n", SHADER_ENTRIES, after, before, calls, kept );
    assert( before >= SHADER_ENTRIES && after * 20 < before );
    /* Every seek to the end but where nothing was held: the first, and after
     * each read back but the last, which sent the window. */
    assert( writes == after && kept == SHADER_ENTRIES - SHADER_ENTRIES / 500 && wine_nx_sd_flush_end == flushes );
    assert( bytes == data_size && calls > 2 * SHADER_ENTRIES );
    /* Fewer than a chunk: nothing for 9 sends, all of it at the 10th. */
    data_size = 0;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/switch/autorun-cache/mesa-1234/x/foz_cache_idx.foz",
                            O_RDWR | O_APPEND | O_CREAT, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    writes = wine_nx_sd_writes;
    for (before = 0; before < 9; before++) wine_nx_sd_cache_tick();
    assert( wine_nx_sd_writes == writes && data_size == 0 );
    wine_nx_sd_cache_tick();
    assert( wine_nx_sd_writes == writes + 1 && data_size == 3 && !memcmp( data, "abc", 3 ) );
    /* Sent, it waits its 10 sends again. */
    assert( sd_cache_write_file( &test_reent, &writer, "d", 1 ) == 1 );
    for (before = 0; before < 9; before++) wine_nx_sd_cache_tick();
    assert( wine_nx_sd_writes == writes + 1 && data_size == 3 );
    /* The exit's send takes what waits at once; the window stays. */
    wine_nx_sd_cache_flush();
    assert( data_size == 4 && data[3] == 'd' );
    assert( sd_cache_seek( &test_reent, &writer, -1, SEEK_END ) == 3 );
    assert( sd_cache_seek( &test_reent, &writer, -5, SEEK_END ) == -1 && test_reent._errno == EINVAL );
    /* A second open sends it, and from then on nothing is held. */
    assert( sd_cache_write_file( &test_reent, &writer, "e", 1 ) == 1 && data_size == 4 );
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/switch/autorun-cache/mesa-1234/x/foz_cache_idx.foz",
                            O_RDONLY, 0 ) );
    assert( data_size == 5 && data[4] == 'e' );
    writes = wine_nx_sd_writes;
    assert( sd_cache_write_file( &test_reent, &writer, "f", 1 ) == 1 && data_size == 6 );
    assert( wine_nx_sd_writes == writes + 1 );
    assert( sd_cache_seek( &test_reent, &reader, 5, SEEK_SET ) == 5 );
    assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 && byte == 'f' );
    assert( !sd_cache_close( &test_reent, &reader ) && !sd_cache_close( &test_reent, &writer ) );
    /* A chunk's worth goes at the next send, without waiting. */
    {
        static char kb[1024];
        unsigned int i;

        data_size = 0;
        assert( !sd_cache_open( &test_reent, &writer, "sdmc:/switch/autorun-cache/mesa-1234/x/foz_cache.foz",
                                O_RDWR | O_APPEND, 0 ) );
        memset( kb, 'k', sizeof(kb) );
        for (i = 0; i < 256; i++) assert( sd_cache_write_file( &test_reent, &writer, kb, sizeof(kb) ) == sizeof(kb) );
        writes = wine_nx_sd_writes;
        assert( !data_size );
        wine_nx_sd_cache_tick();
        assert( wine_nx_sd_writes == writes + 1 && data_size == 256 * 1024 );
        assert( !sd_cache_close( &test_reent, &writer ) );
    }
    /* Not appending: what is held need not end where the file does, so a
     * seek to the end sends it and asks the card. */
    data_size = 100;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/switch/autorun-cache/mesa-1234/x/other", O_RDWR, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "xy", 2 ) == 2 && data[0] != 'x' );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_END ) == 100 && data[0] == 'x' && data[1] == 'y' );
    assert( !sd_cache_close( &test_reent, &writer ) );
    /* An index after the shader file it names, whichever was due: at the
     * periodic send, at the exit's, at its close, when its window of 1 MB is
     * full, and before a large write of its own that goes out at once,
     * with something of it held or not. (One card in memory for both: only the order is looked
     * at.) */
    {
        static const char *const ways[] = { "tick", "flush", "close", "full window", "large write",
                                            "large write alone" };
        static char big[SD_WRITE_DIRECT];
        unsigned int way, i;

        memset( big, 'i', sizeof(big) );
        for (way = 0; way < 6; way++)
        {
            assert( !sd_cache_open( &test_reent, &writer, "sdmc:/switch/autorun-cache/mesa-1234/sf/foz_cache.foz",
                                    O_RDWR | O_APPEND, 0 ) );
            assert( !sd_cache_open( &test_reent, &reader, "sdmc:/switch/autorun-cache/mesa-1234/sf/FOZ_CACHE_IDX.foz",
                                    O_RDWR | O_APPEND, 0 ) );
            assert( sd_cache_find( sd_cache_files, &reader )->shader_index &&
                    !sd_cache_find( sd_cache_files, &writer )->shader_index );
            assert( sd_cache_write_file( &test_reent, &writer, "S", 1 ) == 1 );
            if (way != 5) assert( sd_cache_write_file( &test_reent, &reader, "I", 1 ) == 1 );
            write_order_count = 0;
            if (way == 0) for (i = 0; i < 10; i++) wine_nx_sd_cache_tick();
            else if (way == 1) wine_nx_sd_cache_flush();
            else if (way == 2) assert( !sd_cache_close( &test_reent, &reader ) );
            else if (way == 3)
                for (i = 0; i < SD_WRITE_BUFFER_SIZE / 1024; i++)
                    assert( sd_cache_write_file( &test_reent, &reader, big, 1024 ) == 1024 );
            else assert( sd_cache_write_file( &test_reent, &reader, big, sizeof(big) ) == sizeof(big) );
            if (write_order_count != (way == 4 ? 3u : 2u) || write_order[0] != &writer || write_order[1] != &reader ||
                write_order[write_order_count - 1] != &reader)
            {
                printf( "the index went before its shaders at the %s\n", ways[way] );
                assert( 0 );
            }
            if (way != 2) assert( !sd_cache_close( &test_reent, &reader ) );
            assert( !sd_cache_close( &test_reent, &writer ) );
        }
    }
    /* Read-only opens of the folder are not the cache's writer. */
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/switch/autorun-cache/mesa-1234/x/foz_cache_idx.foz",
                            O_RDONLY, 0 ) );
    assert( !sd_cache_find( sd_cache_files, &reader )->shader_cache );
    assert( !sd_cache_close( &test_reent, &reader ) );
    /* The folder compared as FAT compares names. */
    assert( sd_cache_path_under( "/Switch/Autorun-Cache/MESA-1234", "sdmc:/switch/autorun-cache/mesa-1234/" ) );
    assert( !sd_cache_path_under( "sdmc:/switch/autorun-cache/mesa-123", "sdmc:/switch/autorun-cache/mesa-1234" ) );
    assert( !sd_cache_path_under( "sdmc:/switch/autorun-cache", "" ) );
    wine_nx_sd_cache_shader_folder( "" );
}

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*run)(void); } tests[] = {
        { "open-writer", test_open_writer }, { "open-failure", test_open_failure },
        { "tracking-failure", test_tracking_failure }, { "truncate", test_truncate },
        { "held-write", test_held_write }, { "shared-write", test_shared_write },
        { "append", test_append }, { "append-held", test_append_held }, { "tiny-reads", test_tiny_reads },
        { "read-other-file", test_read_other_file }, { "held-during-open", test_held_during_open },
        { "large-in-order", test_large_in_order }, { "end-in-order", test_end_in_order },
        { "pread", test_pread }, { "refused-pread-parallel", test_refused_pread_parallel },
        { "fill-unlocked", test_fill_unlocked },
        { "write-during-fill", test_write_during_fill }, { "close-during-fill", test_close_during_fill },
        { "same-chunk-twice", test_same_chunk_twice }, { "pool-bound", test_pool_bound },
        { "flying-counted", test_flying_counted }, { "parallel", test_parallel }, { "stress", test_stress },
        { "dir-listing", test_dir_listing }, { "dir-names-made", test_dir_names_made },
        { "dir-made-during-listing", test_dir_made_during_listing }, { "dir-too-big", test_dir_too_big },
        { "dir-read-fails", test_dir_read_fails }, { "dir-absent", test_dir_absent },
        { "lock-counted", test_lock_counted }, { "shader-chunks", test_shader_chunks },
        { "ahead-in-order", test_ahead_in_order }, { "ahead-wait", test_ahead_wait },
        { "ahead-close", test_ahead_close }, { "ahead-write", test_ahead_write },
        { "ahead-random", test_ahead_random }, { "ahead-off", test_ahead_off },
        { "ahead-stress", test_ahead_stress }, { "ahead-reader-out", test_ahead_reader_out },
    };
    unsigned int i;

    devoptab_list[0] = &card;
    test_main = pthread_self();
    assert( wine_nx_sd_cache_install() == 2 && sd_ahead_mode == 1 && sd_dir_absent_kept == 1 );
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        if (argc > 1 && strcmp( argv[1], tests[i].name )) continue;
        reset();
        tests[i].run();
        printf( "%s: passed\n", tests[i].name );
    }
    reset();
    return 0;
}
