/* Host tests of the .nxpipe store and win32u's recorder of pipelines
 * (dlls/win32u/nx_pipeline_store.c, nx_pipeline_record.c), with codec_stub.c
 * for the codec. check_pipeline_store.py builds this and runs one scenario
 * per process: ./store_test SCENARIO ARGS... Exit 0 = the scenario holds. */

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "codec_stub.h"
#include "../../source/pipeline_tag.h"

#define TAG_A 0x1111222233334444ull
#define TAG_B 0x5555666677778888ull

#define CHECK( cond ) do { if (!(cond)) { fprintf( stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #cond ); exit( 1 ); } } while (0)

/* What the recorder reads (runtime.c defines them in the runtime). */
char wine_nx_pipeline_tag[NXP_TAG_MAX], wine_nx_pipeline_game[NXP_GAME_MAX];

static char logged[65536];
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

void wine_nx_runtime_trace( const char *line )
{
    pthread_mutex_lock( &log_lock );
    if (strlen( logged ) + strlen( line ) + 2 < sizeof(logged))
    {
        strcat( logged, line );
        strcat( logged, "\n" );
    }
    pthread_mutex_unlock( &log_lock );
    printf( "log: %s\n", line );
}

static int was_logged( const char *text )
{
    int found;

    pthread_mutex_lock( &log_lock );
    found = strstr( logged, text ) != NULL;
    pthread_mutex_unlock( &log_lock );
    return found;
}

static void sleep_ms( unsigned int ms )
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep( &ts, &ts ) && errno == EINTR) ;
}

static long file_size( const char *path )
{
    struct stat st;
    return stat( path, &st ) ? -1 : (long)st.st_size;
}

static const uint32_t record_types[] = { NXP_REC_GFX, NXP_REC_COMPUTE, NXP_REC_DSL, NXP_REC_PLAYOUT,
                                         NXP_REC_SAMPLER, NXP_REC_MODULE };

/* Record i: its type, payload and key, the same in every run. */
static size_t payload_of( unsigned int i, unsigned char *out, uint32_t *type, uint64_t *key )
{
    size_t size = 20 + (i * 37) % 180, j;

    for (j = 0; j < size; j++) out[j] = (unsigned char)(i * 131 + j * 7 + (j >> 3));
    memcpy( out, &i, sizeof(i) );
    *type = record_types[i % (sizeof(record_types) / sizeof(record_types[0]))];
    *key = nxp_key( *type, out, size );
    return size;
}

static int add_record( struct nxp_store *store, unsigned int i )
{
    unsigned char payload[256];
    uint32_t type;
    uint64_t key;
    size_t size = payload_of( i, payload, &type, &key );

    return nxp_store_add( store, type, key, payload, size );
}

static int has_record( struct nxp_store *store, unsigned int i )
{
    unsigned char payload[256];
    uint32_t type;
    uint64_t key;

    payload_of( i, payload, &type, &key );
    return nxp_store_has( store, type, key );
}

static struct nxp_store *open_store( const char *path, uint64_t tag, const struct nxp_store_options *options )
{
    struct nxp_store_options defaults = {0};
    struct nxp_store *store;

    defaults.log = wine_nx_runtime_trace;
    defaults.prefix = "[PIPEREC] test: ";
    CHECK( nxp_store_open_ex( &store, path, tag, options ? options : &defaults ) == NXP_OK );
    nxp_store_wait_ready( store );
    return store;
}

static void make_file( const char *path, unsigned int count )
{
    struct nxp_store *store = open_store( path, TAG_A, NULL );
    struct nxp_store_stats stats;
    unsigned int i;

    for (i = 0; i < count; i++) CHECK( add_record( store, i ) == NXP_OK );
    for (i = 0; i < count; i++) CHECK( has_record( store, i ) );
    CHECK( add_record( store, 0 ) == NXP_SKIP );
    CHECK( nxp_store_flush( store ) == NXP_OK );
    nxp_store_stats( store, &stats );
    CHECK( stats.added == count );
    nxp_store_close( store );
}

/* ---- Store scenarios ----------------------------------------------------- */

static int scenario_make( int argc, char **argv )
{
    CHECK( argc == 2 );
    unlink( argv[0] );
    make_file( argv[0], atoi( argv[1] ) );
    return 0;
}

static int scenario_basic( int argc, char **argv )
{
    struct nxp_store_stats stats;
    struct nxp_store *store;
    unsigned int i, by_type[NXP_REC_TYPE_COUNT] = {0};
    long size;

    CHECK( argc == 1 );
    unlink( argv[0] );
    make_file( argv[0], 50 );
    size = file_size( argv[0] );
    store = open_store( argv[0], TAG_A, NULL );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == 50 );
    CHECK( stats.sound_size == (uint64_t)size && stats.file_size == (uint64_t)size );
    for (i = 0; i < 50; i++) by_type[record_types[i % 6]]++;
    for (i = 0; i < NXP_REC_TYPE_COUNT; i++) CHECK( stats.by_type[i] == by_type[i] );
    for (i = 0; i < 50; i++) CHECK( has_record( store, i ) && add_record( store, i ) == NXP_SKIP );
    CHECK( !has_record( store, 50 ) );
    nxp_store_close( store );
    CHECK( file_size( argv[0] ) == size );
    CHECK( was_logged( "[PIPEREC] test: 50 records" ) );
    return 0;
}

static unsigned char *read_file( const char *path, long *size )
{
    FILE *file = fopen( path, "rb" );
    unsigned char *data;

    CHECK( file );
    fseek( file, 0, SEEK_END );
    *size = ftell( file );
    fseek( file, 0, SEEK_SET );
    data = malloc( *size + 1 );
    CHECK( fread( data, 1, *size, file ) == (size_t)*size );
    fclose( file );
    return data;
}

static void write_file( const char *path, const unsigned char *data, long size )
{
    FILE *file = fopen( path, "wb" );

    CHECK( file );
    CHECK( fwrite( data, 1, size, file ) == (size_t)size );
    fclose( file );
}

static const char new_payload[] = "a record added after the cut";

/* Opens path, expects records and a sound part of sound bytes (0: started
 * anew), adds one record, and expects it after them on reopening, the file
 * ending there. */
static void reopen_check( const char *path, uint64_t tag, unsigned int records, uint64_t sound )
{
    uint64_t key = nxp_key( NXP_REC_GFX, new_payload, sizeof(new_payload) );
    struct nxp_store_stats stats;
    struct nxp_store *store = open_store( path, tag, NULL );

    nxp_store_stats( store, &stats );
    if (stats.records != records || stats.sound_size != sound)
    {
        fprintf( stderr, "expected %u records in %llu bytes, read %u in %llu\n", records,
                 (unsigned long long)sound, stats.records, (unsigned long long)stats.sound_size );
        exit( 1 );
    }
    CHECK( nxp_store_add( store, NXP_REC_GFX, key, new_payload, sizeof(new_payload) ) == NXP_OK );
    nxp_store_close( store );
    if (!sound) sound = NXP_FILE_HEADER_SIZE;
    CHECK( file_size( path ) == (long)(sound + NXP_RECORD_HEADER_SIZE + sizeof(new_payload)) );
    store = open_store( path, tag, NULL );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == records + 1 );
    CHECK( nxp_store_has( store, NXP_REC_GFX, key ) );
    nxp_store_close( store );
}

/* tear-all REF WORK END... : every cut from the start of the third record
 * from the end to the end of the file, the ends of the records given by the
 * test's own reader. */
static int scenario_tear_all( int argc, char **argv )
{
    long ref_size, cut;
    unsigned char *ref = read_file( argv[0], &ref_size );
    int ends = argc - 2, i;
    uint64_t *end = calloc( ends, sizeof(*end) );
    unsigned int cuts = 0;

    CHECK( ends >= 4 );
    for (i = 0; i < ends; i++) end[i] = strtoull( argv[2 + i], NULL, 10 );
    CHECK( end[ends - 1] == (uint64_t)ref_size );
    for (cut = end[ends - 4]; cut <= ref_size; cut++)
    {
        unsigned int whole = 0;
        long work_size;
        unsigned char *work;

        while (whole < (unsigned int)ends && end[whole] <= (uint64_t)cut) whole++;
        write_file( argv[1], ref, cut );
        reopen_check( argv[1], TAG_A, whole, whole ? end[whole - 1] : NXP_FILE_HEADER_SIZE );
        work = read_file( argv[1], &work_size );
        CHECK( !memcmp( work, ref, whole ? end[whole - 1] : NXP_FILE_HEADER_SIZE ) );
        free( work );
        if (cut % 7 == 0)
        {
            char keep[1024];
            snprintf( keep, sizeof(keep), "%s.%ld", argv[1], cut );
            work = read_file( argv[1], &work_size );
            write_file( keep, work, work_size );
            free( work );
        }
        cuts++;
    }
    printf( "torn at %u places\n", cuts );
    free( ref );
    free( end );
    return 0;
}

/* tear-header WORK: a file shorter than its header is started anew. */
static int scenario_tear_header( int argc, char **argv )
{
    long cut;

    CHECK( argc == 1 );
    for (cut = 0; cut < NXP_FILE_HEADER_SIZE + NXP_RECORD_HEADER_SIZE; cut++)
    {
        char path[1024];

        snprintf( path, sizeof(path), "%s.full", argv[0] );
        unlink( path );
        make_file( path, 3 );
        {
            long size;
            unsigned char *data = read_file( path, &size );
            write_file( argv[0], data, cut );
            free( data );
        }
        reopen_check( argv[0], TAG_A, 0, cut < NXP_FILE_HEADER_SIZE ? 0 : NXP_FILE_HEADER_SIZE );
    }
    return 0;
}

/* reopen PATH RECORDS SOUND: a file the test changed. */
static int scenario_reopen( int argc, char **argv )
{
    CHECK( argc == 3 );
    reopen_check( argv[0], TAG_A, atoi( argv[1] ), strtoull( argv[2], NULL, 10 ) );
    return 0;
}

/* anew-tag PATH: another graphics release's file is started anew. */
static int scenario_anew_tag( int argc, char **argv )
{
    CHECK( argc == 1 );
    unlink( argv[0] );
    make_file( argv[0], 10 );
    reopen_check( argv[0], TAG_B, 0, 0 );
    CHECK( was_logged( "another graphics release, started anew" ) );
    {
        struct nxp_store *store = open_store( argv[0], TAG_B, NULL );
        struct nxp_store_stats stats;

        nxp_store_stats( store, &stats );
        CHECK( stats.records == 1 && stats.sound_size == (uint64_t)file_size( argv[0] ) );
        nxp_store_close( store );
    }
    return 0;
}

struct adder { struct nxp_store *store; unsigned int first; };

static void *adder_thread( void *arg )
{
    struct adder *adder = arg;
    unsigned int j;

    for (j = 0; j < 600; j++)
    {
        int ret = add_record( adder->store, (adder->first + j) % 900 );
        CHECK( ret == NXP_OK || ret == NXP_SKIP );
    }
    return NULL;
}

/* threads PATH: four threads add 600 each of 900 records. */
static int scenario_threads( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store_stats stats;
    struct nxp_store *store;
    struct adder adders[4];
    pthread_t threads[4];
    int i;

    CHECK( argc == 1 );
    unlink( argv[0] );
    options.batch_bytes = 4096;   /* many batches while they add */
    store = open_store( argv[0], TAG_A, &options );
    for (i = 0; i < 4; i++)
    {
        adders[i].store = store;
        adders[i].first = i * 150;
        CHECK( !pthread_create( &threads[i], NULL, adder_thread, &adders[i] ) );
    }
    for (i = 0; i < 4; i++) pthread_join( threads[i], NULL );
    nxp_store_flush( store );
    nxp_store_stats( store, &stats );
    CHECK( stats.added == 900 );
    nxp_store_close( store );
    store = open_store( argv[0], TAG_A, NULL );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == 900 );
    for (i = 0; i < 900; i++) CHECK( has_record( store, i ) );
    nxp_store_close( store );
    return 0;
}

/* A write that waits for the gate, and one that fails as told. */
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static int gate_open, write_calls, fail_after_calls = -1, fail_half;

static ssize_t gated_write( int fd, const void *data, size_t size )
{
    pthread_mutex_lock( &gate_lock );
    while (!gate_open) pthread_cond_wait( &gate_cond, &gate_lock );
    pthread_mutex_unlock( &gate_lock );
    return write( fd, data, size );
}

static ssize_t counted_write( int fd, const void *data, size_t size )
{
    __atomic_add_fetch( &write_calls, 1, __ATOMIC_SEQ_CST );
    return write( fd, data, size );
}

static ssize_t failing_write( int fd, const void *data, size_t size )
{
    int call = __atomic_fetch_add( &write_calls, 1, __ATOMIC_SEQ_CST );

    if (fail_after_calls >= 0 && call >= fail_after_calls)
    {
        if (fail_half && call == fail_after_calls && size > 1) return write( fd, data, size / 2 );
        errno = EIO;
        return -1;
    }
    return write( fd, data, size );
}

/* queue-limit PATH: the card stalls; the queue stops at its limit and the
 * game is not made to wait; what was queued is written after. */
static int scenario_queue_limit( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store_stats stats;
    struct nxp_store *store;
    unsigned char payload[4000];
    unsigned int accepted = 0, i;
    int ret = NXP_OK;

    CHECK( argc == 1 );
    unlink( argv[0] );
    options.queue_max = 64 * 1024;
    options.batch_bytes = 8 * 1024;
    options.write = gated_write;
    options.log = wine_nx_runtime_trace;
    store = open_store( argv[0], TAG_A, &options );
    for (i = 0; i < 1000 && ret == NXP_OK; i++)
    {
        memset( payload, i, sizeof(payload) );
        memcpy( payload, &i, sizeof(i) );
        ret = nxp_store_add( store, NXP_REC_MODULE, nxp_key( NXP_REC_MODULE, payload, sizeof(payload) ),
                             payload, sizeof(payload) );
        if (ret == NXP_OK) accepted++;
    }
    CHECK( ret == NXP_TOO_BIG );
    CHECK( accepted >= 8 && accepted <= 17 );
    /* Stopped for the run, even with room again. */
    memset( payload, 0xee, sizeof(payload) );
    CHECK( nxp_store_add( store, NXP_REC_MODULE, nxp_key( NXP_REC_MODULE, payload, 16 ), payload, 16 ) ==
           NXP_TOO_BIG );
    nxp_store_stats( store, &stats );
    CHECK( stats.dropped == 2 && stats.added == accepted );
    CHECK( was_logged( "queued and not written: nothing more recorded this run" ) );
    pthread_mutex_lock( &gate_lock );
    gate_open = 1;
    pthread_cond_broadcast( &gate_cond );
    pthread_mutex_unlock( &gate_lock );
    nxp_store_close( store );
    store = open_store( argv[0], TAG_A, NULL );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == accepted );
    nxp_store_close( store );
    return 0;
}

/* file-limit PATH: the file does not grow past its limit. */
static int scenario_file_limit( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store_stats stats;
    struct nxp_store *store;
    unsigned char payload[3000];
    unsigned int i, written;

    CHECK( argc == 1 );
    unlink( argv[0] );
    options.file_max = 16 * 1024;
    options.log = wine_nx_runtime_trace;
    store = open_store( argv[0], TAG_A, &options );
    for (i = 0; i < 10; i++)
    {
        memset( payload, i + 1, sizeof(payload) );
        nxp_store_add( store, NXP_REC_MODULE, nxp_key( NXP_REC_MODULE, payload, sizeof(payload) ), payload,
                       sizeof(payload) );
        nxp_store_flush( store );
    }
    nxp_store_stats( store, &stats );
    CHECK( stats.dropped >= 1 );
    written = stats.added;
    nxp_store_close( store );
    CHECK( file_size( argv[0] ) <= 16 * 1024 );
    CHECK( file_size( argv[0] ) == (long)(NXP_FILE_HEADER_SIZE + written * (NXP_RECORD_HEADER_SIZE + sizeof(payload))) );
    CHECK( written == 5 );
    CHECK( was_logged( "the file is at its limit" ) );
    store = open_store( argv[0], TAG_A, NULL );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == written );
    nxp_store_close( store );
    return 0;
}

/* write-fail PATH HALF: the card fails mid-batch; the file is cut back to its
 * whole records and nothing more is written. */
static int scenario_write_fail( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store_stats stats;
    struct nxp_store *store;
    long size;
    unsigned int i;

    CHECK( argc == 2 );
    unlink( argv[0] );
    make_file( argv[0], 10 );
    size = file_size( argv[0] );
    options.write = failing_write;
    options.log = wine_nx_runtime_trace;
    fail_after_calls = 0;
    fail_half = atoi( argv[1] );
    store = open_store( argv[0], TAG_A, &options );
    for (i = 10; i < 15; i++) CHECK( add_record( store, i ) == NXP_OK );
    CHECK( nxp_store_flush( store ) == NXP_TOO_BIG );
    CHECK( add_record( store, 20 ) == NXP_TOO_BIG );
    nxp_store_close( store );
    CHECK( was_logged( "failed" ) );
    CHECK( file_size( argv[0] ) == size );
    store = open_store( argv[0], TAG_A, NULL );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == 10 && stats.file_size == (uint64_t)size );
    nxp_store_close( store );
    return 0;
}

/* batch PATH: small records wait for the second, 64 KB goes at once. */
static int scenario_batch( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store *store;
    unsigned char payload[7000];
    unsigned int i;
    int calls;

    CHECK( argc == 1 );
    unlink( argv[0] );
    options.write = counted_write;
    store = open_store( argv[0], TAG_A, &options );
    for (i = 0; i < 100; i++) CHECK( add_record( store, i ) == NXP_OK );
    sleep_ms( 300 );
    CHECK( __atomic_load_n( &write_calls, __ATOMIC_SEQ_CST ) == 0 );
    sleep_ms( 1300 );
    calls = __atomic_load_n( &write_calls, __ATOMIC_SEQ_CST );
    CHECK( calls >= 1 && calls <= 3 );
    for (i = 0; i < 10; i++)
    {
        memset( payload, i + 7, sizeof(payload) );
        CHECK( nxp_store_add( store, NXP_REC_MODULE, nxp_key( NXP_REC_MODULE, payload, sizeof(payload) ), payload,
                              sizeof(payload) ) == NXP_OK );
    }
    sleep_ms( 300 );
    CHECK( __atomic_load_n( &write_calls, __ATOMIC_SEQ_CST ) > calls );
    nxp_store_close( store );
    return 0;
}

/* The realtime clock refused, as newlib's is until the time service has set
 * the boot time (linked with --wrap=clock_gettime); its calls counted. */
static int realtime_fails, realtime_calls;
int __real_clock_gettime( clockid_t id, struct timespec *ts );
int __wrap_clock_gettime( clockid_t id, struct timespec *ts )
{
    if (id != CLOCK_REALTIME || !__atomic_load_n( &realtime_fails, __ATOMIC_SEQ_CST ))
        return __real_clock_gettime( id, ts );
    __atomic_add_fetch( &realtime_calls, 1, __ATOMIC_SEQ_CST );
    errno = EINVAL;
    return -1;
}

/* no-realtime PATH: the batch is still written after its time, the thread
 * sleeping meanwhile, not spinning nor waiting for good. */
static int scenario_no_realtime( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store *store;
    unsigned int i;
    int calls;

    CHECK( argc == 1 );
    unlink( argv[0] );
    options.write = counted_write;
    __atomic_store_n( &realtime_fails, 1, __ATOMIC_SEQ_CST );
    store = open_store( argv[0], TAG_A, &options );
    for (i = 0; i < 100; i++) CHECK( add_record( store, i ) == NXP_OK );
    sleep_ms( 300 );
    CHECK( __atomic_load_n( &write_calls, __ATOMIC_SEQ_CST ) == 0 );
    sleep_ms( 1300 );
    calls = __atomic_load_n( &realtime_calls, __ATOMIC_SEQ_CST );
    CHECK( __atomic_load_n( &write_calls, __ATOMIC_SEQ_CST ) >= 1 );
    CHECK( calls >= 1 && calls < 200 );
    nxp_store_close( store );
    return 0;
}

static pthread_mutex_t read_gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t read_gate_cond = PTHREAD_COND_INITIALIZER;
static int read_gate_open;

static void read_gate( void )
{
    pthread_mutex_lock( &read_gate_lock );
    while (!read_gate_open) pthread_cond_wait( &read_gate_cond, &read_gate_lock );
    pthread_mutex_unlock( &read_gate_lock );
}

static int pack_calls;

static int test_pack( const void *raw, size_t size, struct nxp_buf *out )
{
    __atomic_add_fetch( &pack_calls, 1, __ATOMIC_SEQ_CST );
    return nxp_encode_module( raw, size, 3, out );
}

/* before-read PATH: records added while the file is still being read, which
 * it turns out to have, are not written again; deferred ones are packed in
 * the store's thread. */
static int scenario_before_read( int argc, char **argv )
{
    struct nxp_store_options options = {0};
    struct nxp_store_stats stats;
    struct nxp_store *store;
    unsigned int i;
    long size;
    uint32_t code[64];

    CHECK( argc == 1 );
    unlink( argv[0] );
    make_file( argv[0], 30 );
    size = file_size( argv[0] );
    options.before_read = read_gate;
    CHECK( nxp_store_open_ex( &store, argv[0], TAG_A, &options ) == NXP_OK );
    /* Not read yet: it knows none of them. */
    CHECK( !has_record( store, 5 ) );
    for (i = 0; i < 30; i++) CHECK( add_record( store, i ) == NXP_OK );
    for (i = 0; i < 64; i++) code[i] = 0x07230203 + i;
    {
        void *raw = malloc( sizeof(code) );
        memcpy( raw, code, sizeof(code) );
        CHECK( nxp_store_add_deferred( store, NXP_REC_MODULE, nxp_module_key( code, sizeof(code) ), raw,
                                       sizeof(code), test_pack ) == NXP_OK );
    }
    CHECK( nxp_store_identifier( store, (const uint8_t *)"id", 2, 0 ) == 0 );
    pthread_mutex_lock( &read_gate_lock );
    read_gate_open = 1;
    pthread_cond_broadcast( &read_gate_cond );
    pthread_mutex_unlock( &read_gate_lock );
    nxp_store_flush( store );
    nxp_store_stats( store, &stats );
    CHECK( stats.records == 30 && stats.added == 1 );
    CHECK( __atomic_load_n( &pack_calls, __ATOMIC_SEQ_CST ) == 1 );
    nxp_store_close( store );
    CHECK( file_size( argv[0] ) == (long)(size + NXP_RECORD_HEADER_SIZE + 2 + sizeof(code)) );
    return 0;
}

/* A pack as deep as zstd with a reclaim through compression under it: the
 * store's thread has the stack for it (64 KB was not). */
static int deep_pack( const void *raw, size_t size, struct nxp_buf *out )
{
    volatile unsigned char deep[160 * 1024];
    size_t i;

    for (i = 0; i < sizeof(deep); i += 512) deep[i] = (unsigned char)i;
    __atomic_add_fetch( &pack_calls, 1 + deep[sizeof(deep) - 512], __ATOMIC_SEQ_CST );
    return nxp_encode_module( raw, size, 3, out );
}

static int scenario_deep_pack( int argc, char **argv )
{
    struct nxp_store *store;
    uint32_t code[16];
    void *raw;
    unsigned int i;

    CHECK( argc == 1 );
    unlink( argv[0] );
    CHECK( nxp_store_open( &store, argv[0], TAG_A ) == NXP_OK );
    for (i = 0; i < 16; i++) code[i] = 0x07230203 + i;
    raw = malloc( sizeof(code) );
    memcpy( raw, code, sizeof(code) );
    CHECK( nxp_store_add_deferred( store, NXP_REC_MODULE, nxp_module_key( code, sizeof(code) ), raw, sizeof(code),
                                   deep_pack ) == NXP_OK );
    nxp_store_flush( store );
    nxp_store_close( store );
    CHECK( file_size( argv[0] ) == (long)(NXP_FILE_HEADER_SIZE + NXP_RECORD_HEADER_SIZE + 2 + sizeof(code)) );
    CHECK( __atomic_load_n( &pack_calls, __ATOMIC_SEQ_CST ) == 1 );
    return 0;
}

/* ---- Recorder scenarios -------------------------------------------------- */

static void set_game( const char *tag )
{
    snprintf( wine_nx_pipeline_tag, sizeof(wine_nx_pipeline_tag), "%s", tag );
    snprintf( wine_nx_pipeline_game, sizeof(wine_nx_pipeline_game), "%s", "Game-0123456789abcdef" );
}

static uint64_t object_key( uint32_t type, const char *name, const uint64_t *refs, unsigned int count )
{
    unsigned char payload[256];
    size_t size = 0;
    unsigned int i;

    memcpy( payload, &type, 4 );
    size = 4;
    memcpy( payload + size, name, strlen( name ) + 1 );
    size += strlen( name ) + 1;
    for (i = 0; i < count; i++, size += 8) memcpy( payload + size, &refs[i], 8 );
    return nxp_key( type, payload, size );
}

static int scenario_rec_off( int argc, char **argv )
{
    struct stat st;

    CHECK( argc == 0 );
    (void)argv;
    CHECK( !nxp_rec_active() );
    wine_nx_pipeline_game[0] = 'G';
    CHECK( !nxp_rec_active() );   /* no tag: Wine's Direct3D, or pipeline-record off */
    CHECK( stat( NXP_PIPELINES_DIR, &st ) );
    nxp_rec_finish();
    return 0;
}

static int scenario_rec_handles( int argc, char **argv )
{
    struct stub_object a = { .name = "dslA" }, b = { .name = "dslB" }, c = { .name = "dslC" };
    struct stub_object layout = { .name = "pl", .refs = { 0x1000 }, .ref_types = { NXP_REC_DSL }, .ref_count = 1 };
    struct stub_object layout2 = { .name = "pl2", .refs = { 0x1000 }, .ref_types = { NXP_REC_DSL }, .ref_count = 1 };
    struct stub_object layout3 = { .name = "pl3", .refs = { 0x3000 }, .ref_types = { NXP_REC_DSL }, .ref_count = 1 };
    struct nxp_rec_stats stats;
    uint64_t key_b;

    CHECK( argc == 0 );
    (void)argv;
    set_game( "3.1.1-autorun" );
    CHECK( nxp_rec_active() );
    nxp_rec_object( 1, NXP_REC_DSL, 0x1000, &a );
    nxp_rec_destroy( NXP_REC_DSL, 0x1000 );
    /* The driver gives the same address to the next layout. */
    nxp_rec_object( 1, NXP_REC_DSL, 0x1000, &b );
    nxp_rec_object( 1, NXP_REC_PLAYOUT, 0x2000, &layout );
    key_b = object_key( NXP_REC_DSL, "dslB", NULL, 0 );
    CHECK( stub_last_key_count == 1 && stub_last_keys[0] == key_b );
    nxp_rec_destroy( NXP_REC_DSL, 0x1000 );
    nxp_rec_object( 1, NXP_REC_PLAYOUT, 0x2001, &layout2 );
    CHECK( stub_last_key_count == 1 && stub_last_keys[0] == 0 );
    /* A device's handles go with it. */
    nxp_rec_object( 7, NXP_REC_DSL, 0x3000, &c );
    nxp_rec_device_destroyed( 7 );
    nxp_rec_object( 1, NXP_REC_PLAYOUT, 0x2002, &layout3 );
    nxp_rec_stats( &stats );
    CHECK( stats.unknown_handle == 2 );
    /* Many handles made and destroyed: the table keeps working. */
    {
        unsigned int i;
        for (i = 0; i < 5000; i++)
        {
            struct stub_object s = { .name = "smp" };
            nxp_rec_object( 1, NXP_REC_SAMPLER, 0x100000 + i, &s );
            if (i % 3) nxp_rec_destroy( NXP_REC_SAMPLER, 0x100000 + i );
        }
        for (i = 0; i < 5000; i += 3)
        {
            struct stub_object user = { .name = "useit", .refs = { 0x100000 + i }, .ref_types = { NXP_REC_SAMPLER },
                                        .ref_count = 1 };
            nxp_rec_object( 1, NXP_REC_DSL, 0x200000 + i, &user );
            CHECK( stub_last_keys[0] == object_key( NXP_REC_SAMPLER, "smp", NULL, 0 ) );
        }
    }
    nxp_rec_finish();
    CHECK( was_logged( "[PIPEREC] game Game-0123456789abcdef tag 3.1.1-autorun: 0 records, a new file" ) );
    return 0;
}

static const uint32_t code_a[] = { 0x07230203, 0x10000, 1, 2, 3, 4, 5, 6 };
static const uint32_t code_b[] = { 0x07230203, 0x10000, 9, 9, 9, 9 };
static const uint32_t code_c[] = { 0x07230203, 0x10000, 0xc, 0xc, 0xc };
static const uint32_t code_d[] = { 0x07230203, 0x10000, 0xd, 0xd };

static int scenario_rec_pipelines( int argc, char **argv )
{
    struct stub_blob instance = { .bytes = "inst", .size = 4 }, device = { .bytes = "features", .size = 8 };
    struct stub_object gfx = { .name = "gfx", .refs = { 0x10 }, .ref_types = { NXP_REC_MODULE }, .ref_count = 1 };
    struct stub_object fast = { .name = "fast", .fast_linked = 1 };
    struct stub_object incomplete = { .name = "inc", .status = NXP_INCOMPLETE, .unknown_stype = 1000123 };
    struct stub_object compute = { .name = "cs", .code = code_b, .code_size = sizeof(code_b) };
    struct stub_object library = { .name = "lib" };
    struct stub_object linked = { .name = "lto", .refs = { 0x50 }, .ref_types = { NXP_REC_GFX }, .ref_count = 1 };
    struct stub_object linked2 = { .name = "lto2", .refs = { 0x50 }, .ref_types = { NXP_REC_GFX }, .ref_count = 1 };
    struct nxp_rec_stats stats;

    CHECK( argc == 0 );
    (void)argv;
    set_game( "Sarek-1.14.1" );
    nxp_rec_instance( &instance, "game.exe", 1, "UnrealEngine", 4 );
    nxp_rec_device( 1, &device );
    nxp_rec_module( 1, 0x10, code_a, sizeof(code_a) );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x40, &gfx );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x41, &fast );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x42, &incomplete );
    nxp_rec_pipeline( 1, NXP_REC_COMPUTE, 0x43, &compute );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x50, &library );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x51, &linked );
    CHECK( stub_last_keys[0] == object_key( NXP_REC_GFX, "lib", NULL, 0 ) );
    nxp_rec_destroy( NXP_REC_GFX, 0x50 );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x52, &linked2 );
    /* The same pipeline again: one record. */
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x53, &gfx );
    nxp_rec_stats( &stats );
    CHECK( stats.rec_ns > 0 );
    nxp_rec_finish();
    nxp_rec_stats( &stats );
    CHECK( stats.pipelines == 4 && stats.modules == 2 );
    CHECK( stats.fast_linked == 1 && stats.incomplete == 1 && stats.unknown_handle == 1 && stats.no_code == 0 );
    CHECK( stats.incomplete_stype_count == 1 && stats.incomplete_stypes[0] == 1000123 );
    CHECK( was_logged( "[PIPEREC] a graphics pipeline not recorded: sType 1000123 in the chain of sType 28" ) );
    CHECK( was_logged( "[PIPEREC] this run: +4 pipelines (0 by module identifier), +2 modules, incomplete 1 (sType 1000123), no_code 0, "
                       "rec_us " ) );
    /* Nothing after the exit. */
    CHECK( !nxp_rec_active() );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x60, &library );
    return 0;
}

static const uint8_t id1[16] = "identifier-one!", id2[16] = "identifier-two!", id3[16] = "identifier-3333";

static int scenario_rec_ident1( int argc, char **argv )
{
    CHECK( argc == 0 );
    (void)argv;
    set_game( "vkd3d-proton-3.0.1" );
    /* vkGetShaderModuleCreateInfoIdentifierEXT: code and identifier. */
    nxp_rec_identifier( 0, code_c, sizeof(code_c), id1, sizeof(id1) );
    nxp_rec_finish();
    return 0;
}

static int scenario_rec_ident2( int argc, char **argv )
{
    struct stub_object by_id1 = { .name = "p1", .identifier_size = 16 };
    struct stub_object by_id2 = { .name = "p2", .identifier_size = 16 };
    struct stub_object by_id3 = { .name = "p3", .identifier_size = 16 };
    struct nxp_rec_stats stats;

    CHECK( argc == 0 );
    (void)argv;
    memcpy( by_id1.identifier, id1, 16 );
    memcpy( by_id2.identifier, id2, 16 );
    memcpy( by_id3.identifier, id3, 16 );
    set_game( "vkd3d-proton-3.0.1" );
    /* An earlier run's identifier: the file's. */
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x70, &by_id1 );
    CHECK( stub_last_keys[0] == nxp_module_key( code_c, sizeof(code_c) ) );
    /* vkGetShaderModuleIdentifierEXT: a module made this run. */
    nxp_rec_module( 1, 0x77, code_d, sizeof(code_d) );
    nxp_rec_identifier( 0x77, NULL, 0, id2, sizeof(id2) );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x71, &by_id2 );
    CHECK( stub_last_keys[0] == nxp_module_key( code_d, sizeof(code_d) ) );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x72, &by_id3 );
    nxp_rec_finish();
    nxp_rec_stats( &stats );
    CHECK( stats.pipelines == 2 && stats.no_code == 1 && stats.by_identifier == 2 );
    CHECK( was_logged( "+2 pipelines (2 by module identifier)" ) );
    return 0;
}

/* The recorder's store reads its file after this; rec-ident-wait holds it. */
static pthread_mutex_t rec_gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rec_gate_cond = PTHREAD_COND_INITIALIZER;
static int rec_gate_closed;

void wine_nx_pipeline_record_before_read( void )
{
    pthread_mutex_lock( &rec_gate_lock );
    while (rec_gate_closed) pthread_cond_wait( &rec_gate_cond, &rec_gate_lock );
    pthread_mutex_unlock( &rec_gate_lock );
}

static int rec_wait_done;

static void *rec_wait_pipeline( void *arg )
{
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x70, arg );
    __atomic_store_n( &rec_wait_done, 1, __ATOMIC_RELEASE );
    return NULL;
}

/* rec-ident-wait, after rec-ident1 and rec-ident2: a pipeline by an earlier run's identifier
 * while the file is still being read waits for it -- but not under the
 * recorder's lock: a sampler of another thread is recorded meanwhile
 * Then the pipeline is recorded, by its identifier. */
static int scenario_rec_ident_wait( int argc, char **argv )
{
    struct stub_object by_id1 = { .name = "pw", .identifier_size = 16 };
    struct stub_object sampler = { .name = "smp" };
    struct nxp_rec_stats stats;
    pthread_t thread;

    CHECK( argc == 0 );
    (void)argv;
    memcpy( by_id1.identifier, id1, 16 );
    rec_gate_closed = 1;
    set_game( "vkd3d-proton-3.0.1" );
    CHECK( nxp_rec_active() );
    CHECK( !pthread_create( &thread, NULL, rec_wait_pipeline, &by_id1 ) );
    usleep( 200000 );
    CHECK( !__atomic_load_n( &rec_wait_done, __ATOMIC_ACQUIRE ) );
    alarm( 5 );   /* a sampler that waits for the file too: killed here */
    nxp_rec_object( 1, NXP_REC_SAMPLER, 0x90, &sampler );
    alarm( 0 );
    CHECK( !__atomic_load_n( &rec_wait_done, __ATOMIC_ACQUIRE ) );
    pthread_mutex_lock( &rec_gate_lock );
    rec_gate_closed = 0;
    pthread_cond_broadcast( &rec_gate_cond );
    pthread_mutex_unlock( &rec_gate_lock );
    CHECK( !pthread_join( thread, NULL ) );
    CHECK( stub_last_keys[0] == nxp_module_key( code_c, sizeof(code_c) ) );
    nxp_rec_finish();
    nxp_rec_stats( &stats );
    CHECK( stats.pipelines == 1 && stats.no_code == 0 && stats.by_identifier == 1 );
    return 0;
}

static int scenario_rec_prune( int argc, char **argv )
{
    CHECK( argc == 0 );
    (void)argv;
    set_game( "3.1.1-autorun" );
    CHECK( nxp_rec_active() );
    nxp_rec_finish();
    return 0;
}

static int scenario_tag_make( int argc, char **argv )
{
    char tag[NXP_TAG_MAX], file[NXP_TAG_MAX];

    (void)argc; (void)argv;
    CHECK( pipeline_tag_make( tag, sizeof(tag), 0, "DXVK", "3.1.1-autorun", "" ) && !strcmp( tag, "3.1.1-autorun" ) );
    CHECK( pipeline_tag_make( tag, sizeof(tag), 0, "DXVK", "", "" ) && !strcmp( tag, "dxvk-bundled" ) );
    CHECK( pipeline_tag_make( tag, sizeof(tag), 0, "Sarek", "1.14.1", "" ) && !strcmp( tag, "Sarek-1.14.1" ) );
    CHECK( pipeline_tag_make( tag, sizeof(tag), 0, "GPLAsync", "", "" ) && !strcmp( tag, "GPLAsync-bundled" ) );
    CHECK( pipeline_tag_make( tag, sizeof(tag), 1, "DXVK", "2.7.1", "3.0.1" ) &&
           !strcmp( tag, "vkd3d-proton-3.0.1" ) );
    {
        volatile size_t small = 8;   /* the compiler would see the truncation coming */
        CHECK( !pipeline_tag_make( tag, small, 0, "DXVK", "3.1.1-autorun", "" ) && !tag[0] );
    }
    nxp_tag_file( file, "3.1.1 sarek/autorun" );
    CHECK( !strcmp( file, "3.1.1_sarek_autorun" ) );
    return 0;
}

static const struct { const char *name; int (*run)( int, char ** ); } scenarios[] =
{
    { "make", scenario_make },
    { "basic", scenario_basic },
    { "tear-all", scenario_tear_all },
    { "tear-header", scenario_tear_header },
    { "reopen", scenario_reopen },
    { "anew-tag", scenario_anew_tag },
    { "threads", scenario_threads },
    { "queue-limit", scenario_queue_limit },
    { "file-limit", scenario_file_limit },
    { "write-fail", scenario_write_fail },
    { "batch", scenario_batch },
    { "before-read", scenario_before_read },
    { "deep-pack", scenario_deep_pack },
    { "no-realtime", scenario_no_realtime },
    { "rec-off", scenario_rec_off },
    { "rec-handles", scenario_rec_handles },
    { "rec-pipelines", scenario_rec_pipelines },
    { "rec-ident1", scenario_rec_ident1 },
    { "rec-ident2", scenario_rec_ident2 },
    { "rec-ident-wait", scenario_rec_ident_wait },
    { "rec-prune", scenario_rec_prune },
    { "tag-make", scenario_tag_make },
};

int main( int argc, char **argv )
{
    unsigned int i;

    setvbuf( stdout, NULL, _IONBF, 0 );
    CHECK( argc >= 2 );
    for (i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++)
        if (!strcmp( argv[1], scenarios[i].name ))
        {
            int ret = scenarios[i].run( argc - 2, argv + 2 );
            if (!ret) printf( "ok %s\n", argv[1] );
            return ret;
        }
    fprintf( stderr, "no scenario %s\n", argv[1] );
    return 2;
}
