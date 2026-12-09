/* Host test for the sdmc device wrapper. */
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
void wine_nx_runtime_trace( const char *msg ) { (void)msg; }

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

static int card_close( struct _reent *r, void *fd ) { (void)r; (void)fd; return 0; }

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

static ssize_t card_write( struct _reent *r, void *fd, const char *buf, size_t len )
{
    struct test_file *file = fd;

    if ((file->flags & O_ACCMODE) == O_RDONLY) { r->_errno = EBADF; return -1; }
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

static int card_stat( struct _reent *r, const char *path, struct stat *st )
{
    const char *name = mods_name( path );
    unsigned int i;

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

static void reset(void)
{
    size_t i;

    while (sd_cache_files) sd_cache_close( &test_reent, sd_cache_files->key );
    sd_stat_forget_all( &sd_stat_cache );
    mods_count = mods_stats = mods_lists = mods_reads = mods_fail_at = 0;
    wine_nx_sd_dir_lists = wine_nx_sd_dir_list_hits = 0;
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
    unsigned int before;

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
    assert( wine_nx_sd_cache_pread( 3, buf, 100, 3 * SD_CACHE_CHUNK + 5 ) == 100 );
    assert( !memcmp( buf, data + 3 * SD_CACHE_CHUNK + 5, 100 ) && reader.pos == 77 );
    assert( wine_nx_sd_cache_pread( 3, big, sizeof(big), 9 * SD_CACHE_CHUNK ) == (ssize_t)sizeof(big) );
    assert( !memcmp( big, data + 9 * SD_CACHE_CHUNK, sizeof(big) ) && reader.pos == 77 );
    assert( wine_nx_sd_read_at_failed == before + 2 );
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

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*run)(void); } tests[] = {
        { "open-writer", test_open_writer }, { "open-failure", test_open_failure },
        { "tracking-failure", test_tracking_failure }, { "truncate", test_truncate },
        { "held-write", test_held_write }, { "shared-write", test_shared_write },
        { "append", test_append }, { "tiny-reads", test_tiny_reads },
        { "read-other-file", test_read_other_file }, { "held-during-open", test_held_during_open },
        { "large-in-order", test_large_in_order }, { "end-in-order", test_end_in_order },
        { "pread", test_pread }, { "refused-pread-parallel", test_refused_pread_parallel },
        { "fill-unlocked", test_fill_unlocked },
        { "write-during-fill", test_write_during_fill }, { "close-during-fill", test_close_during_fill },
        { "same-chunk-twice", test_same_chunk_twice }, { "pool-bound", test_pool_bound },
        { "flying-counted", test_flying_counted }, { "parallel", test_parallel }, { "stress", test_stress },
        { "dir-listing", test_dir_listing }, { "dir-names-made", test_dir_names_made },
        { "dir-made-during-listing", test_dir_made_during_listing }, { "dir-too-big", test_dir_too_big },
        { "dir-read-fails", test_dir_read_fails },
    };
    unsigned int i;

    devoptab_list[0] = &card;
    assert( wine_nx_sd_cache_install() == 2 );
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
