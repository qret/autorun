/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The shader prebuild (pipeline_prebuild.h).
 *
 * It runs on the launcher's thread between the game being picked and the
 * screen going (launcher.c), with NVK straight from the runtime, no Wine: one
 * instance and device made from the records, the records' layouts and
 * samplers made on this thread, the pipelines on a pool of workers. All of it
 * -- the workers, the device, the instance and Mesa's disk$ queue, which
 * vkDestroyInstance writes out (disk_cache_destroy) -- is gone before
 * pipeline_prebuild_run returns, which is before the runtime holds its
 * thread-local pages (runtime.c, hold_thread_local_pages).
 *
 * The workers are libnx threads of the launcher's own: not Wine's, so neither
 * the balancer nor the placement sees them.
 *
 * A pipeline that crashes the driver: before each, the
 * worker writes its key into its slot of a small journal on the card, past
 * every buffer of this process (the FS service has it when the write
 * returns). A fault in a worker reaches wine_nx_native_crash, which tells
 * pipeline_prebuild_native_crash; the worker ends in its parking loop
 * (pipeline_prebuild_crash_park); this thread sees it and has the runtime
 * restart straight into the game, the driver's locks being in doubt. The key
 * stays in the journal, and the next prebuild -- or the game's clean exit --
 * puts it in the black list. If the whole process died the same holds: what
 * the journal's slots hold is what was being built. */
#ifndef __SWITCH__
#define _GNU_SOURCE  /* pthread_tryjoin_np, pthread_getcpuclockid */
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __SWITCH__
#include <malloc.h>
#include <switch.h>
#endif
#include <vulkan/vulkan.h>

#include "pipeline_prebuild.h"

void wine_nx_runtime_trace( const char *msg );

/* The runtime's counters, where they are linked (weak: the host tests and a
 * build without them go on without the fields). Mesa's disk$ queue,
 * mesa_cache_queue.c; NAK: shader_compile.c; the card: sd_cache.c. */
extern unsigned int wine_nx_mesa_cache_queued( void ) __attribute__((weak));
extern unsigned long long wine_nx_mesa_cache_queued_bytes( void ) __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_puts __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_done __attribute__((weak));
extern unsigned int wine_nx_nak_shaders __attribute__((weak));
extern unsigned long long wine_nx_sd_write_ns __attribute__((weak));
extern unsigned long long wine_nx_sd_lock_wait_ns __attribute__((weak));

#define PB_STYPE_FLAGS2 1000470005  /* VkPipelineCreateFlags2CreateInfo(KHR): flags there win */
#define PB_FAIL_ON      0x100ull    /* FAIL_ON_PIPELINE_COMPILE_REQUIRED, the same bit in both */
#define PB_LIBS_MAX     64          /* GPL libraries a worker keeps for LTO links */
#define PB_SLOTS        (PREBUILD_THREADS_MAX + 1)  /* the workers', then the device's objects' */
#define PB_MAIN_SLOT    PREBUILD_THREADS_MAX
/* The journal: its format's name (PB_JOURNAL_MAGIC), attempts, the slots
 * (keys of records the black list takes), then the device being made or
 * closed (it is only kept back for a while). */
#define PB_JOURNAL_MAGIC "NXPBJRN2"
#define PB_ATTEMPTS_WORD 1
#define PB_SLOT_WORD    2
#define PB_DEVICE_WORD  (PB_SLOT_WORD + PB_SLOTS)
#define PB_DEVICE_SLOT  PB_SLOTS        /* pb_journal_set's slot of that word */
#define PB_JOURNAL_WORDS (PB_DEVICE_WORD + 1)
#define PB_JOURNAL_SIZE (PB_JOURNAL_WORDS * 8)
#define PB_DEVBLOCK_MAX 8
/* The device steps on the helper (pb_on_helper): longer than this is a hang. */
#define PB_HELPER_MIN_MS 10000
#define PB_BLACKLIST_MAX 256
#define PB_FILE_LIMIT   ((size_t)NXP_FILE_MAX + (4u << 20))
#define PB_TICK_MS      20
#define PB_UI_MS        100
#define PB_CORES_LINE_MS 10000
#define PB_SCREEN_AFTER_MS 1000
#define PB_ESTIMATE_AFTER 20
#define PB_STOP_WAIT_MS 3000
#define PB_STR_( x ) #x
#define PB_STR( x ) PB_STR_( x )

static void pb_log( const char *format, ... ) __attribute__((format(printf, 1, 2)));
static void pb_log( const char *format, ... )
{
    char line[1024];
    va_list args;

    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

/* ---- Options and the workers' layout -------------------------------------- */

static struct pipeline_prebuild_options pb_options = { .enabled = 1, .boost = 1, .core3 = 1 };

void pipeline_prebuild_configure( const struct pipeline_prebuild_options *options )
{
    pb_options = *options;
}

/* prebuild-threads, when set, decides alone: 1-3 workers on cores 0.., 4 the
 * three and core 3; unset, three and core 3 by prebuild-core3. */
unsigned pipeline_prebuild_layout( const struct pipeline_prebuild_options *options, struct prebuild_layout *layout )
{
    int threads = options->threads, base, extra, i;

    memset( layout, 0, sizeof(*layout) );
    if (threads && (threads < 1 || threads > PREBUILD_THREADS_MAX))
    {
        layout->clamped = 1;
        threads = 0;
    }
    if (!threads)
    {
        base = PREBUILD_THREADS_DEFAULT;
        extra = !!options->core3;
    }
    else if (threads == PREBUILD_THREADS_MAX)
    {
        base = PREBUILD_THREADS_DEFAULT;
        extra = 1;
    }
    else
    {
        base = threads;
        extra = 0;
    }
    for (i = 0; i < base; i++)
    {
        layout->core[i] = i;
        layout->priority[i] = PREBUILD_PRIORITY;
    }
    if (extra)
    {
        layout->core[base] = 3;
        layout->priority[base] = PREBUILD_PRIORITY_CORE3;
    }
    layout->count = base + extra;
    return layout->count;
}

/* ---- The platform ---------------------------------------------------------- */

#ifdef __SWITCH__

extern Result __real_svcSetThreadCoreMask( Handle handle, s32 core, u32 mask );

struct nx_thread
{
    Thread thread;
    void (*fn)( void * );
    void *arg;
};

static void nx_thread_entry( void *arg )
{
    struct nx_thread *t = arg;

    t->fn( t->arg );
}

static void *nx_thread_start( unsigned core, int priority, size_t stack, void (*fn)( void * ), void *arg )
{
    struct nx_thread *t = calloc( 1, sizeof(*t) );

    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    /* Cores 0-2 at creation; core 3 past the wrapper that keeps it from
     * everyone else (thread_profile.c, __wrap_svcSetThreadCoreMask). */
    if (R_FAILED( threadCreate( &t->thread, nx_thread_entry, t, NULL, stack, priority, core == 3 ? -2 : (int)core ) ))
    {
        free( t );
        return NULL;
    }
    if ((core == 3 && R_FAILED( __real_svcSetThreadCoreMask( t->thread.handle, 3, 1u << 3 ) )) ||
        R_FAILED( threadStart( &t->thread ) ))
    {
        threadClose( &t->thread );
        free( t );
        return NULL;
    }
    return t;
}

static int nx_thread_join( void *thread, unsigned timeout_ms )
{
    struct nx_thread *t = thread;

    if (R_FAILED( svcWaitSynchronizationSingle( t->thread.handle, (s64)timeout_ms * 1000000 ) )) return 0;
    threadWaitForExit( &t->thread );
    threadClose( &t->thread );
    free( t );
    return 1;
}

static unsigned long long nx_thread_cpu_us( void *thread )
{
    static u32 info = InfoType_ThreadTickCount;
    struct nx_thread *t = thread;
    u64 ticks = 0;

    if (R_FAILED( svcGetInfo( &ticks, info, t->thread.handle, UINT64_MAX ) ))
    {
        /* Before 13.0.0 the kernel numbers it differently (thread_profile.c). */
        if (info != InfoType_ThreadTickCount ||
            R_FAILED( svcGetInfo( &ticks, InfoType_ThreadTickCountDeprecated, t->thread.handle, UINT64_MAX ) ))
            return 0;
        info = InfoType_ThreadTickCountDeprecated;
    }
    return armTicksToNs( ticks ) / 1000;
}

/* The crashed worker, from the exception handler's parking loop: nothing of
 * newlib's on the way out, whatever it held. */
static void nx_thread_exit_self( void )
{
    svcExitThread();
    __builtin_unreachable();
}

static unsigned long long nx_now_us( void )
{
    return armTicksToNs( armGetSystemTick() ) / 1000;
}

static void nx_sleep_ms( unsigned ms )
{
    svcSleepThread( (s64)ms * 1000000 );
}

/* As runtime.c's runtime_read_clocks. */
static int nx_read_clocks( unsigned mhz[3] )
{
    static const PcvModuleId modules[3] = { PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC };
    Result rc = clkrstInitialize();
    unsigned i;

    if (R_FAILED( rc )) return -1;
    for (i = 0; i < 3; i++)
    {
        ClkrstSession session;
        u32 hz = 0;

        if (R_FAILED( rc = clkrstOpenSession( &session, modules[i], 3 ) )) break;
        rc = clkrstGetClockRate( &session, &hz );
        clkrstCloseSession( &session );
        if (R_FAILED( rc )) break;
        mhz[i] = hz / 1000000;
    }
    clkrstExit();
    return R_FAILED( rc ) ? -1 : 0;
}

static int nx_perf_config( unsigned *config )
{
    u32 value = 0;

    if (R_FAILED( appletGetCurrentPerformanceConfiguration( &value ) )) return -1;
    *config = value;
    return 0;
}

static int nx_set_boost( int fast_load )
{
    return R_FAILED( appletSetCpuBoostMode( fast_load ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal ) ) ? -1 : 0;
}

static int nx_in_focus( void )
{
    return appletGetFocusState() == AppletFocusState_InFocus;
}

/* Only for the line and the first estimate: Erista and Mariko have the same
 * four A57. */
static const char *nx_model( void )
{
    static const char *const sys[] = { "unknown", "Erista(Nx)", "Erista(Copper)", "Mariko(Iowa)", "Mariko(Hoag)",
                                       "Mariko(Calcio)", "Mariko(Aula)" };
    static const char *const spl[] = { "Erista(Icosa)", "Erista(Copper)", "Mariko(Hoag)", "Mariko(Iowa)",
                                       "Mariko(Calcio)", "Mariko(Aula)" };
    SetSysProductModel model = SetSysProductModel_Invalid;
    u64 hardware = 0;

    if (R_SUCCEEDED( setsysInitialize() ))
    {
        Result rc = setsysGetProductModel( &model );

        setsysExit();
        if (R_SUCCEEDED( rc ) && model > 0 && (unsigned)model < sizeof(sys) / sizeof(sys[0])) return sys[model];
    }
    if (R_SUCCEEDED( splInitialize() ))
    {
        Result rc = splGetConfig( SplConfigItem_HardwareType, &hardware );

        splExit();
        if (R_SUCCEEDED( rc ) && hardware < sizeof(spl) / sizeof(spl[0])) return spl[hardware];
    }
    return "unknown";
}

/* As [MEMUSE]'s free_mb and largest_free_mb (runtime.c, runtime_report_memory). */
static int nx_memory( long *free_mb, long *largest_mb )
{
    extern char *fake_heap_start, *fake_heap_end;
    extern size_t wine_nx_native_heap_largest( void ) __attribute__((weak));
    struct mallinfo heap = mallinfo();
    unsigned long long size = (unsigned long long)(fake_heap_end - fake_heap_start);
    unsigned long long free_bytes = heap.fordblks + (size > heap.arena ? size - heap.arena : 0);

    *free_mb = (long)(free_bytes >> 20);
    *largest_mb = wine_nx_native_heap_largest ? (long)(wine_nx_native_heap_largest() >> 20) : -1;
    return 0;
}

/* Past newlib and the runtime's card cache, which holds small writes back
 * for up to 200 ms (sd_cache.c): the FS service has a write when it returns,
 * and keeps it when this process dies. */
struct nx_journal
{
    FsFileSystem *fs;
    FsFile file;
    char path[FS_MAX_PATH];
};

/* Made empty: a size at creation, as SetSize's, gives the file the card's old
 * bytes (a log line's "[BUILD] " read as 2.3e18 attempts). */
static void *nx_journal_open( const char *path, int create )
{
    struct nx_journal *j = calloc( 1, sizeof(*j) );

    if (!j) return NULL;
    if (fsdevTranslatePath( path, &j->fs, j->path ))
    {
        free( j );
        return NULL;
    }
    if (create) fsFsCreateFile( j->fs, j->path, 0, 0 );
    if (R_FAILED( fsFsOpenFile( j->fs, j->path, FsOpenMode_Read | FsOpenMode_Write, &j->file ) ))
    {
        free( j );
        return NULL;
    }
    return j;
}

static int nx_journal_size( void *journal, uint64_t *size )
{
    struct nx_journal *j = journal;
    s64 now = 0;

    if (R_FAILED( fsFileGetSize( &j->file, &now ) ) || now < 0) return -1;
    *size = (uint64_t)now;
    return 0;
}

static int nx_journal_set_size( void *journal, uint64_t size )
{
    struct nx_journal *j = journal;

    return R_SUCCEEDED( fsFileSetSize( &j->file, (s64)size ) ) ? 0 : -1;
}

static int nx_journal_read( void *journal, uint64_t offset, void *data, size_t size )
{
    struct nx_journal *j = journal;
    u64 read = 0;

    return R_SUCCEEDED( fsFileRead( &j->file, offset, data, size, FsReadOption_None, &read ) ) && read == size ? 0 : -1;
}

static int nx_journal_write( void *journal, uint64_t offset, const void *data, size_t size )
{
    struct nx_journal *j = journal;

    return R_SUCCEEDED( fsFileWrite( &j->file, offset, data, size, FsWriteOption_None ) ) ? 0 : -1;
}

static int nx_journal_flush( void *journal )
{
    struct nx_journal *j = journal;

    return R_SUCCEEDED( fsFileFlush( &j->file ) ) ? 0 : -1;
}

static void nx_journal_close( void *journal, int remove_it )
{
    struct nx_journal *j = journal;

    fsFileClose( &j->file );
    if (remove_it) fsFsDeleteFile( j->fs, j->path );
    free( j );
}

static void nx_crash( void )
{
    /* A data abort, as the driver's would be. */
    *(volatile uint32_t *)(uintptr_t)0x10 = 0x0dead;
}

static const struct prebuild_platform pb_default_platform =
{
    .thread_start = nx_thread_start, .thread_join = nx_thread_join, .thread_cpu_us = nx_thread_cpu_us,
    .thread_exit_self = nx_thread_exit_self, .now_us = nx_now_us, .sleep_ms = nx_sleep_ms,
    .read_clocks = nx_read_clocks, .perf_config = nx_perf_config, .set_boost = nx_set_boost,
    .in_focus = nx_in_focus, .model = nx_model, .memory = nx_memory,
    .journal_open = nx_journal_open, .journal_size = nx_journal_size, .journal_set_size = nx_journal_set_size,
    .journal_read = nx_journal_read, .journal_write = nx_journal_write, .journal_flush = nx_journal_flush,
    .journal_close = nx_journal_close,
    .crash = nx_crash,
};

#else /* the host: what the tests do not replace */

struct host_thread
{
    pthread_t thread;
    void (*fn)( void * );
    void *arg;
    int done;
};

static void *host_thread_entry( void *arg )
{
    struct host_thread *t = arg;

    t->fn( t->arg );
    __atomic_store_n( &t->done, 1, __ATOMIC_RELEASE );
    return NULL;
}

static void *host_thread_start( unsigned core, int priority, size_t stack, void (*fn)( void * ), void *arg )
{
    struct host_thread *t = calloc( 1, sizeof(*t) );
    pthread_attr_t attr;

    (void)core;
    (void)priority;
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, stack );
    if (pthread_create( &t->thread, &attr, host_thread_entry, t ))
    {
        pthread_attr_destroy( &attr );
        free( t );
        return NULL;
    }
    pthread_attr_destroy( &attr );
    return t;
}

static unsigned long long host_now_us( void )
{
    struct timespec ts;

    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (unsigned long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void host_sleep_ms( unsigned ms )
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000 };

    nanosleep( &ts, NULL );
}

/* A thread that ended by pthread_exit (the tests' crash) never sets done:
 * pthread_tryjoin_np sees it all the same. */
static int host_thread_join( void *thread, unsigned timeout_ms )
{
    struct host_thread *t = thread;
    unsigned long long until = host_now_us() + (unsigned long long)timeout_ms * 1000;

    for (;;)
    {
        if (!pthread_tryjoin_np( t->thread, NULL ))
        {
            free( t );
            return 1;
        }
        if (host_now_us() >= until) return 0;
        host_sleep_ms( 2 );
    }
}

static unsigned long long host_thread_cpu_us( void *thread )
{
    struct host_thread *t = thread;
    clockid_t clock;
    struct timespec ts;

    if (pthread_getcpuclockid( t->thread, &clock ) || clock_gettime( clock, &ts )) return 0;
    return (unsigned long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void host_thread_exit_self( void )
{
    pthread_exit( NULL );
}

static int host_read_clocks( unsigned mhz[3] ) { (void)mhz; return -1; }
static int host_perf_config( unsigned *config ) { (void)config; return -1; }
static int host_set_boost( int fast_load ) { (void)fast_load; return -1; }
static int host_in_focus( void ) { return 1; }
static const char *host_model( void ) { return "host"; }
static int host_memory( long *free_mb, long *largest_mb ) { (void)free_mb; (void)largest_mb; return -1; }

struct host_journal
{
    int fd;
    char path[1024];
};

static void *host_journal_open( const char *path, int create )
{
    struct host_journal *j = calloc( 1, sizeof(*j) );

    if (!j) return NULL;
    snprintf( j->path, sizeof(j->path), "%s", path );
    if ((j->fd = open( path, O_RDWR | (create ? O_CREAT : 0), 0644 )) < 0)
    {
        free( j );
        return NULL;
    }
    return j;
}

static int host_journal_size( void *journal, uint64_t *size )
{
    struct host_journal *j = journal;
    struct stat st;

    if (fstat( j->fd, &st )) return -1;
    *size = (uint64_t)st.st_size;
    return 0;
}

/* As the console's card: what the file grows by is old bytes, not zeros --
 * here the start of a log line, what the old journal held. */
static int host_journal_set_size( void *journal, uint64_t size )
{
    static const char old[] = "[BUILD] ";
    struct host_journal *j = journal;
    uint64_t now;

    if (host_journal_size( journal, &now )) return -1;
    for (; now < size; now++)
        if (pwrite( j->fd, &old[now % (sizeof(old) - 1)], 1, (off_t)now ) != 1) return -1;
    return ftruncate( j->fd, (off_t)size ) ? -1 : 0;
}

static int host_journal_read( void *journal, uint64_t offset, void *data, size_t size )
{
    struct host_journal *j = journal;

    return pread( j->fd, data, size, (off_t)offset ) == (ssize_t)size ? 0 : -1;
}

static int host_journal_write( void *journal, uint64_t offset, const void *data, size_t size )
{
    struct host_journal *j = journal;

    return pwrite( j->fd, data, size, (off_t)offset ) == (ssize_t)size ? 0 : -1;
}

static int host_journal_flush( void *journal )
{
    struct host_journal *j = journal;

    return fsync( j->fd ) ? -1 : 0;
}

static void host_journal_close( void *journal, int remove_it )
{
    struct host_journal *j = journal;

    close( j->fd );
    if (remove_it) unlink( j->path );
    free( j );
}

static void host_crash( void )
{
    abort();
}

static const struct prebuild_platform pb_default_platform =
{
    .thread_start = host_thread_start, .thread_join = host_thread_join, .thread_cpu_us = host_thread_cpu_us,
    .thread_exit_self = host_thread_exit_self, .now_us = host_now_us, .sleep_ms = host_sleep_ms,
    .read_clocks = host_read_clocks, .perf_config = host_perf_config, .set_boost = host_set_boost,
    .in_focus = host_in_focus, .model = host_model, .memory = host_memory,
    .journal_open = host_journal_open, .journal_size = host_journal_size, .journal_set_size = host_journal_set_size,
    .journal_read = host_journal_read, .journal_write = host_journal_write, .journal_flush = host_journal_flush,
    .journal_close = host_journal_close,
    .crash = host_crash,
};

#endif

static const struct prebuild_platform *pb_platform = &pb_default_platform;

void pipeline_prebuild_set_platform( const struct prebuild_platform *platform )
{
    pb_platform = platform ? platform : &pb_default_platform;
}

const struct prebuild_platform *pipeline_prebuild_default_platform( void )
{
    return &pb_default_platform;
}

/* ---- Files: the records, the mark, the journal ----------------------------- */

static const char *pb_mesa_dir( const struct pipeline_prebuild_options *options )
{
    const char *dir = options->mesa_dir ? options->mesa_dir : getenv( "MESA_SHADER_CACHE_DIR" );

    return dir && dir[0] ? dir : NULL;
}

int pipeline_prebuild_mark_path( char *out, size_t size, const char *mesa_dir, const char *game, const char *tag_file )
{
    int n = snprintf( out, size, "%s/prebuilt/%s@%s.txt", mesa_dir, game, tag_file );

    return n > 0 && (size_t)n < size;
}

int pipeline_prebuild_journal_path( char *out, size_t size, const char *mesa_dir, const char *game,
                                    const char *tag_file )
{
    int n = snprintf( out, size, "%s/prebuilt/%s@%s.journal", mesa_dir, game, tag_file );

    return n > 0 && (size_t)n < size;
}

/* Mesa's index files (foz_cache_idx.foz of the one-file cache, a few folders
 * down: mesa_shader_cache_sf/<driver>/<GPU>/) added up. The cache only grows;
 * smaller than the mark says, it was removed or started anew. */
static unsigned long long pb_index_size( const char *dir, int depth )
{
    unsigned long long total = 0;
    struct dirent *entry;
    DIR *d;

    if (depth > 4 || !(d = opendir( dir ))) return 0;
    while ((entry = readdir( d )))
    {
        char path[1024];
        size_t len = strlen( entry->d_name );
        struct stat st;

        if (entry->d_name[0] == '.' || !strcmp( entry->d_name, "prebuilt" )) continue;
        if ((size_t)snprintf( path, sizeof(path), "%s/%s", dir, entry->d_name ) >= sizeof(path)) continue;
        if (stat( path, &st )) continue;
        if (S_ISDIR( st.st_mode )) total += pb_index_size( path, depth + 1 );
        else if (len >= 8 && !strcmp( entry->d_name + len - 8, "_idx.foz" )) total += (unsigned long long)st.st_size;
    }
    closedir( d );
    return total;
}

/* The mark knows the record file it was made on by more than its length: the
 * store starts a file anew (another format or release, a broken header) and
 * cuts a torn tail before it appends, so the same length may be other
 * records. It keeps the file header's crc and the last record before length
 * -- where it starts, its number, crc and key; a file that has another one
 * there is another file. */
struct pb_mark
{
    int      found;
    uint64_t length;        /* of the record file, built up to there: a record's start or the sound end */
    uint64_t mesa_index;    /* pb_index_size then */
    uint64_t built;         /* time() of the prebuild */
    int      head_known;
    uint32_t head_crc;      /* the file header's crc32c */
    uint64_t tail_offset;   /* the record that ends at length; 0 = none (length is the header's end) */
    uint32_t tail_seq, tail_crc;
    uint64_t tail_key;
    unsigned blacklist_count;
    uint64_t blacklist[PB_BLACKLIST_MAX];
    /* Devices the driver crashed on while they were made or closed: not made
     * for so many more starts, then tried again (not for good, as a
     * pipeline: the trouble may be another's, and every pipeline needs one). */
    unsigned devblock_count;
    uint64_t devblock_key[PB_DEVBLOCK_MAX];
    unsigned devblock_left[PB_DEVBLOCK_MAX];
};

/* "nxpipe-prebuilt 2": a mark of 1 is not read -- its black list and
 * devices came from journals of the card's old bytes. */
static void pb_mark_read( const char *path, struct pb_mark *mark )
{
    char line[128];
    FILE *file;

    memset( mark, 0, sizeof(*mark) );
    if (!(file = fopen( path, "r" ))) return;
    if (!fgets( line, sizeof(line), file ) || strncmp( line, "nxpipe-prebuilt 2", 17 ))
    {
        fclose( file );
        return;
    }
    mark->found = 1;
    while (fgets( line, sizeof(line), file ))
    {
        unsigned long long value, key;
        unsigned seq, crc;

        if (sscanf( line, "length %llu", &value ) == 1) mark->length = value;
        else if (sscanf( line, "mesa-index %llu", &value ) == 1) mark->mesa_index = value;
        else if (sscanf( line, "built %llu", &value ) == 1) mark->built = value;
        else if (sscanf( line, "head %x", &crc ) == 1)
        {
            mark->head_known = 1;
            mark->head_crc = crc;
        }
        else if (sscanf( line, "tail %llu %u %x %llx", &value, &seq, &crc, &key ) == 4)
        {
            mark->tail_offset = value;
            mark->tail_seq = seq;
            mark->tail_crc = crc;
            mark->tail_key = key;
        }
        else if (sscanf( line, "blacklist %llx", &value ) == 1 && value && mark->blacklist_count < PB_BLACKLIST_MAX)
            mark->blacklist[mark->blacklist_count++] = value;
        else if (sscanf( line, "device-block %llx %u", &key, &seq ) == 2 && key && mark->devblock_count < PB_DEVBLOCK_MAX)
        {
            mark->devblock_key[mark->devblock_count] = key;
            mark->devblock_left[mark->devblock_count++] = seq;
        }
    }
    fclose( file );
}

static int pb_mark_write( const char *path, const struct pb_mark *mark )
{
    char dir[1024], *slash;
    unsigned i;
    FILE *file;
    int ok;

    snprintf( dir, sizeof(dir), "%s", path );
    if ((slash = strrchr( dir, '/' )))
    {
        *slash = 0;
        mkdir( dir, 0777 );
    }
    if (!(file = fopen( path, "w" ))) return 0;
    ok = fprintf( file, "nxpipe-prebuilt 2\nlength %llu\nmesa-index %llu\nbuilt %llu\n",
                  (unsigned long long)mark->length, (unsigned long long)mark->mesa_index,
                  (unsigned long long)mark->built ) > 0;
    if (mark->head_known)
        ok &= fprintf( file, "head %08x\ntail %llu %u %08x %016llx\n", mark->head_crc,
                       (unsigned long long)mark->tail_offset, mark->tail_seq, mark->tail_crc,
                       (unsigned long long)mark->tail_key ) > 0;
    for (i = 0; i < mark->blacklist_count; i++)
        ok &= fprintf( file, "blacklist %016llx\n", (unsigned long long)mark->blacklist[i] ) > 0;
    for (i = 0; i < mark->devblock_count; i++)
        ok &= fprintf( file, "device-block %016llx %u\n", (unsigned long long)mark->devblock_key[i],
                       mark->devblock_left[i] ) > 0;
    return !fclose( file ) && ok;
}

static int pb_blacklisted( const struct pb_mark *mark, uint64_t key )
{
    unsigned i;

    for (i = 0; i < mark->blacklist_count; i++) if (mark->blacklist[i] == key) return 1;
    return 0;
}

static int pb_blacklist_add( struct pb_mark *mark, uint64_t key )
{
    if (!key || pb_blacklisted( mark, key ) || mark->blacklist_count >= PB_BLACKLIST_MAX) return 0;
    mark->blacklist[mark->blacklist_count++] = key;
    return 1;
}

static int pb_device_blocked( const struct pb_mark *mark, uint64_t key )
{
    unsigned i;

    for (i = 0; i < mark->devblock_count; i++) if (mark->devblock_key[i] == key) return (int)i;
    return -1;
}

static void pb_device_unblock( struct pb_mark *mark, int at )
{
    if (at < 0) return;
    mark->devblock_count--;
    mark->devblock_key[at] = mark->devblock_key[mark->devblock_count];
    mark->devblock_left[at] = mark->devblock_left[mark->devblock_count];
}

/* A crash while the device was made or closed: kept back for
 * PREBUILD_DEVICE_SKIPS starts (again from the full count when it was). */
static int pb_device_block( struct pb_mark *mark, uint64_t key )
{
    int at;

    if (!key) return 0;
    if ((at = pb_device_blocked( mark, key )) < 0)
    {
        if (mark->devblock_count == PB_DEVBLOCK_MAX) pb_device_unblock( mark, 0 );
        at = (int)mark->devblock_count++;
        mark->devblock_key[at] = key;
    }
    mark->devblock_left[at] = PREBUILD_DEVICE_SKIPS;
    return 1;
}

static int pb_header_sound( const struct nxp_file_header *header )
{
    return !memcmp( header->magic, NXP_MAGIC, 8 ) && header->version == NXP_FORMAT_VERSION &&
           header->header_size == NXP_FILE_HEADER_SIZE &&
           header->crc32c == nxp_crc32c( 0, header, offsetof(struct nxp_file_header, crc32c) );
}

/* The mark at length, on the file in memory: tail is where the record that
 * ends at length starts, 0 = none. */
static void pb_mark_place( struct pb_mark *mark, const unsigned char *file, uint64_t length, uint64_t tail )
{
    struct nxp_file_header header;
    struct nxp_record_header rec;

    memcpy( &header, file, sizeof(header) );
    mark->length = length;
    mark->head_known = 1;
    mark->head_crc = header.crc32c;
    mark->tail_offset = tail;
    mark->tail_seq = mark->tail_crc = 0;
    mark->tail_key = 0;
    if (!tail) return;
    memcpy( &rec, file + tail, sizeof(rec) );
    mark->tail_seq = rec.seq;
    mark->tail_crc = rec.crc32c;
    mark->tail_key = rec.key;
}

/* Whether path is still the file the mark was made on (a small read: the
 * header and the record before length). */
static int pb_mark_matches( const struct pb_mark *mark, const char *path )
{
    struct nxp_file_header header;
    struct nxp_record_header rec;
    FILE *file;
    int ok = 0;

    if (!mark->found || !mark->head_known || mark->length < NXP_FILE_HEADER_SIZE) return 0;
    if (!(file = fopen( path, "rb" ))) return 0;
    if (fread( &header, 1, sizeof(header), file ) == sizeof(header) && pb_header_sound( &header ) &&
        header.crc32c == mark->head_crc)
    {
        if (!mark->tail_offset) ok = mark->length == NXP_FILE_HEADER_SIZE;
        else ok = mark->tail_offset >= NXP_FILE_HEADER_SIZE && !fseek( file, (long)mark->tail_offset, SEEK_SET ) &&
                  fread( &rec, 1, sizeof(rec), file ) == sizeof(rec) && rec.seq == mark->tail_seq &&
                  rec.crc32c == mark->tail_crc && rec.key == mark->tail_key &&
                  mark->tail_offset + NXP_RECORD_HEADER_SIZE + rec.size == mark->length;
    }
    fclose( file );
    return ok;
}

/* The game's clean exit: the mark moves over the records from offset from on
 * (seq the number of the first), each whole, with its crc and the next number
 * -- as nxp_scan takes them; from at the header's end checks the header too.
 * Only what was written after the game started is read. 0 = not read. */
static int pb_mark_walk( struct pb_mark *mark, const char *path, uint64_t from, uint32_t seq )
{
    struct nxp_file_header header;
    unsigned char *data = NULL;
    uint64_t at = 0, size;
    struct stat st;
    FILE *file;
    int ok;

    if (stat( path, &st ) || (uint64_t)st.st_size < from || from < NXP_FILE_HEADER_SIZE ||
        (size_t)st.st_size > PB_FILE_LIMIT || !(file = fopen( path, "rb" )))
        return 0;
    size = (uint64_t)st.st_size - from;
    ok = fread( &header, 1, sizeof(header), file ) == sizeof(header) && pb_header_sound( &header );
    if (ok && size && (!(data = malloc( size )) || fseek( file, (long)from, SEEK_SET ) ||
                       fread( data, 1, size, file ) != size))
        ok = 0;
    fclose( file );
    if (!ok)
    {
        free( data );
        return 0;
    }
    if (from == NXP_FILE_HEADER_SIZE)
    {
        mark->tail_offset = 0;
        mark->tail_seq = mark->tail_crc = 0;
        mark->tail_key = 0;
    }
    mark->head_known = 1;
    mark->head_crc = header.crc32c;
    mark->length = from;
    while (size - at >= NXP_RECORD_HEADER_SIZE)
    {
        struct nxp_record_header rec;

        memcpy( &rec, data + at, sizeof(rec) );
        if (rec.size > NXP_RECORD_MAX || rec.size > size - at - NXP_RECORD_HEADER_SIZE || rec.seq != seq ||
            rec.crc32c != nxp_record_crc( &rec, data + at + NXP_RECORD_HEADER_SIZE ))
            break;
        mark->tail_offset = from + at;
        mark->tail_seq = rec.seq;
        mark->tail_crc = rec.crc32c;
        mark->tail_key = rec.key;
        at += NXP_RECORD_HEADER_SIZE + rec.size;
        mark->length = from + at;
        seq++;
    }
    free( data );
    return 1;
}

/* The record files of the game as they were when it was started (the
 * launcher, pipeline_prebuild_note_start): the clean exit moves a mark only
 * when the mark covered the whole file then -- records of earlier runs that
 * no prebuild built are in Mesa's cache only if the game made them again. */
#define PB_START_FILES 16
static struct
{
    int known, overflow;
    char game[NXP_GAME_MAX];
    unsigned count;
    struct { char tag_file[NXP_TAG_MAX]; uint64_t size; } files[PB_START_FILES];
} pb_start;

void pipeline_prebuild_note_start( const char *game )
{
    const char *records_dir = pb_options.records_dir ? pb_options.records_dir : NXP_PIPELINES_DIR;
    const size_t suffix = sizeof(NXP_FILE_SUFFIX) - 1;
    struct dirent *entry;
    char dir[640];
    DIR *d;

    memset( &pb_start, 0, sizeof(pb_start) );
    if (!game || !game[0]) return;
    snprintf( pb_start.game, sizeof(pb_start.game), "%s", game );
    pb_start.known = 1;
    snprintf( dir, sizeof(dir), "%s/%s", records_dir, game );
    if (!(d = opendir( dir ))) return;   /* nothing recorded yet */
    while ((entry = readdir( d )))
    {
        size_t len = strlen( entry->d_name );
        char path[1024];
        struct stat st;

        if (len <= suffix || len - suffix >= NXP_TAG_MAX || strcmp( entry->d_name + len - suffix, NXP_FILE_SUFFIX ))
            continue;
        if ((size_t)snprintf( path, sizeof(path), "%s/%s", dir, entry->d_name ) >= sizeof(path) || stat( path, &st ))
            continue;
        if (pb_start.count == PB_START_FILES)
        {
            pb_start.overflow = 1;
            continue;
        }
        memcpy( pb_start.files[pb_start.count].tag_file, entry->d_name, len - suffix );
        pb_start.files[pb_start.count].tag_file[len - suffix] = 0;
        pb_start.files[pb_start.count++].size = (uint64_t)st.st_size;
    }
    closedir( d );
}

void pipeline_prebuild_note_start_once( const char *game )
{
    if (pb_start.known && game && !strcmp( pb_start.game, game )) return;
    pipeline_prebuild_note_start( game );
}

/* The size of game's tag_file when it started: 1 = known (0 = there was none). */
static int pb_start_size( const char *game, const char *tag_file, uint64_t *size )
{
    unsigned i;

    *size = 0;
    if (!pb_start.known || strcmp( pb_start.game, game )) return 0;
    for (i = 0; i < pb_start.count; i++)
        if (!strcmp( pb_start.files[i].tag_file, tag_file ))
        {
            *size = pb_start.files[i].size;
            return 1;
        }
    return !pb_start.overflow;
}

/* The prebuild read the file: what the store goes on from is its sound part. */
static void pb_start_sound( const char *game, const char *tag_file, uint64_t sound )
{
    unsigned i;

    if (!pb_start.known || strcmp( pb_start.game, game )) return;
    for (i = 0; i < pb_start.count; i++)
        if (!strcmp( pb_start.files[i].tag_file, tag_file )) pb_start.files[i].size = sound;
}

/* The journal, PB_JOURNAL_SIZE bytes. What a file grows by holds the card's
 * old bytes (journal_set_size), so that part is written with zeros here: a
 * journal of zeros is one no prebuild has written to. */
static void *pb_journal_open( const char *path, int create )
{
    static const unsigned char zeros[PB_JOURNAL_SIZE];
    uint64_t now = 0;
    void *journal;

    if (!(journal = pb_platform->journal_open( path, create ))) return NULL;
    if (pb_platform->journal_size( journal, &now ) ||
        (now < PB_JOURNAL_SIZE &&
         (pb_platform->journal_set_size( journal, PB_JOURNAL_SIZE ) ||
          pb_platform->journal_write( journal, now, zeros + now, PB_JOURNAL_SIZE - now ))))
    {
        pb_platform->journal_close( journal, 0 );
        return NULL;
    }
    return journal;
}

/* What an earlier prebuild left in the journal: the slots' keys were being
 * built when it stopped -- into the black list; attempts counts prebuilds
 * that never reached their end. A journal without the format's name, or
 * with attempts no prebuild writes, is not a prebuild's (the card's old
 * bytes, an older Autorun's): nothing of it is taken and *foreign is set.
 * Returns the keys taken in. */
static unsigned pb_journal_fold( void *journal, struct pb_mark *mark, uint64_t *attempts, unsigned *devices,
                                 uint64_t *foreign )
{
    uint64_t words[PB_JOURNAL_WORDS];
    unsigned i, added = 0, empty = 1;

    *attempts = 0;
    *devices = 0;
    *foreign = 0;
    if (pb_platform->journal_read( journal, 0, words, sizeof(words) )) return 0;
    for (i = 0; i < PB_JOURNAL_WORDS; i++) if (words[i]) empty = 0;
    if (empty) return 0;
    if (memcmp( &words[0], PB_JOURNAL_MAGIC, 8 ) || !words[PB_ATTEMPTS_WORD] ||
        words[PB_ATTEMPTS_WORD] > PREBUILD_ATTEMPTS_MAX)
    {
        *foreign = words[0] ? words[0] : ~0ull;
        return 0;
    }
    *attempts = words[PB_ATTEMPTS_WORD];
    for (i = 0; i < PB_SLOTS; i++) added += pb_blacklist_add( mark, words[PB_SLOT_WORD + i] );
    *devices = pb_device_block( mark, words[PB_DEVICE_WORD] );
    return added;
}

/* The newest .nxpipe in the game's folder: the graphics release its last run took. */
static int pb_newest_tag( const char *dir, char tag_file[NXP_TAG_MAX] )
{
    const size_t suffix = sizeof(NXP_FILE_SUFFIX) - 1;
    time_t newest = 0;
    struct dirent *entry;
    int found = 0;
    DIR *d;

    if (!(d = opendir( dir ))) return 0;
    while ((entry = readdir( d )))
    {
        size_t len = strlen( entry->d_name );
        char path[1024];
        struct stat st;

        if (len <= suffix || len - suffix >= NXP_TAG_MAX || strcmp( entry->d_name + len - suffix, NXP_FILE_SUFFIX ))
            continue;
        if ((size_t)snprintf( path, sizeof(path), "%s/%s", dir, entry->d_name ) >= sizeof(path) || stat( path, &st ))
            continue;
        if (found && st.st_mtime <= newest) continue;
        newest = st.st_mtime;
        memcpy( tag_file, entry->d_name, len - suffix );
        tag_file[len - suffix] = 0;
        found = 1;
    }
    closedir( d );
    return found;
}

/* ---- The records ------------------------------------------------------------ */

struct pb_rec
{
    uint32_t type, size;
    uint64_t key;
    uint64_t offset;             /* of its header in the file */
    const unsigned char *payload;
    int instance;                /* the INSTANCE record in force where it stands; -1 none */
};

enum pb_job_state
{
    JOB_PENDING = 0,
    JOB_WARM,         /* Mesa had it */
    JOB_COLD,         /* Mesa did not: to build */
    JOB_BUILT,
    JOB_FAILED,       /* the driver refused it: not tried again */
    JOB_RETRY,        /* out of memory: tried again next time */
    JOB_INCOMPLETE,   /* not decoded, or a record it needs is not there */
    JOB_BLACKLIST,
    JOB_DEVICE,       /* its device could not be made here */
    JOB_DEVICE_LATER, /* its device is kept back for a while (a crash): built once it is tried again */
    JOB_FAST,         /* fast-linked: nothing to compile */
    JOB_IDENT,        /* by module identifier and cold: its twin with code is built */
};

struct pb_job
{
    unsigned rec;
    uint8_t  kind;    /* enum nxp_pipeline_kind */
    uint8_t  pass;    /* 1 or 2 */
    uint8_t  state;
    uint8_t  ident;   /* a stage given by module identifier: probed, never built */
};

struct pb_obj
{
    uint32_t type;
    uint64_t key, handle;
};

struct pb_module
{
    uint64_t key;
    const uint32_t *code;
    size_t size;
};

struct pb_ctx;

struct pb_worker
{
    struct pb_ctx *ctx;
    unsigned index, core;
    int priority;
    void *thread;
    int ended;
    struct nxp_arena arena, lib_arena, mod_arena;
    struct pb_module *mods;
    unsigned mods_count, mods_capacity;
    uint64_t lib_key[PB_LIBS_MAX];
    VkPipeline lib[PB_LIBS_MAX];
    unsigned libs;
    unsigned libs_old;               /* lib[0..libs_old) were made for earlier pipelines: the ones evicted */
    unsigned long long started_us;   /* of the pipeline it makes now, 0 between */
    uint64_t current;                /* its key */
    unsigned long long hung_said;    /* started_us of the pipeline the watch has said is long */
    unsigned built, warm;
    unsigned long long build_us, disk_wait_us, cpu_us;
    unsigned seen_generation;
};

enum pb_phase { PHASE_PROBE = 1, PHASE_PASS1, PHASE_PASS2 };

struct pb_ctx
{
    struct pipeline_prebuild_options opt;
    const struct nxp_prebuild_ui *ui;
    const char *game;
    char tag_file[NXP_TAG_MAX];
    char records_path[1024], mark_path[1024], journal_path[1024];
    const char *mesa_dir;
    unsigned char *file;
    size_t file_size;
    uint64_t sound;
    struct pb_rec *recs;
    unsigned nrecs, recs_capacity;
    uint32_t *map;
    unsigned map_mask;
    int last_instance;
    struct pb_job *jobs;
    unsigned njobs;
    struct pb_mark mark;
    void *journal;
    pthread_mutex_t journal_lock;
    unsigned journal_frozen;     /* slots not written any more (pb_journal_acquit) */
    int cold_mesa;               /* no mark or Mesa's index shrank: a new Mesa */

    /* The device being built for. */
    PFN_vkGetInstanceProcAddr gipa;
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkDevice device;
    PFN_vkDestroyInstance destroy_instance;
    PFN_vkDestroyDevice destroy_device;
    PFN_vkCreateGraphicsPipelines create_graphics;
    PFN_vkCreateComputePipelines create_compute;
    PFN_vkDestroyPipeline destroy_pipeline;
    PFN_vkCreateSampler create_sampler;
    PFN_vkDestroySampler destroy_sampler;
    PFN_vkCreateDescriptorSetLayout create_dsl;
    PFN_vkDestroyDescriptorSetLayout destroy_dsl;
    PFN_vkCreatePipelineLayout create_playout;
    PFN_vkDestroyPipelineLayout destroy_playout;
    struct pb_obj *objs;
    unsigned nobjs, objs_capacity;
    struct nxp_arena main_arena;

    /* The device steps' thread (pb_on_helper). */
    struct pb_worker helper;
    struct pb_helper_call { void (*fn)( struct pb_ctx *ctx, void *arg ); void *arg; int done; } helper_call;
    const char *helper_step;
    int helper_alive;            /* started and not joined: a hang leaves it in the driver */
    int device_later;            /* a device was kept back (JOB_DEVICE_LATER) */
    int chosen;                  /* pb_choose_device's answer */

    /* The pool. */
    struct pb_worker workers[PREBUILD_THREADS_MAX];
    struct prebuild_layout layout;
    unsigned nworkers;
    pthread_mutex_t lock;
    pthread_cond_t start;
    unsigned generation, running;
    int quit;
    int phase;
    unsigned *items;
    unsigned count;
    unsigned next;
    int stop;                    /* B, a crash or a hang: no new pipeline */
    int crashed;
    int restart;                 /* the run restarts into the game: Vulkan is not touched */
    int queue_stalled;           /* Mesa's queue wrote nothing for PREBUILD_QUEUE_STALL_MS */
    unsigned crashed_worker;     /* the first that crashed, index + 1 */
    unsigned crash_count;        /* prebuild-crash-at */

    /* Counts. */
    unsigned done;               /* items of this phase taken and finished */
    unsigned build_done, cold_total, probed, ident_cold;
    unsigned long long probe_us, build_wall_us, build_started_us, drain_us;
    unsigned queued_max;
    int screen;
    int hung;                    /* a worker is past the watch now */
    unsigned long long started_us;
};

/* The one prebuild running, for the crash hooks; the worker a thread is. */
static struct pb_ctx *volatile pb_active;
static __thread struct pb_worker *pb_self;
static int pb_ended_all = 1;

static unsigned pb_hash_slot( uint32_t type, uint64_t key, unsigned mask )
{
    uint64_t h = (key ^ ((uint64_t)type << 56)) * 0x9e3779b97f4a7c15ull;

    return (unsigned)(h >> 32) & mask;
}

static int pb_find( const struct pb_ctx *ctx, uint32_t type, uint64_t key )
{
    unsigned i;

    if (!ctx->map) return -1;
    for (i = pb_hash_slot( type, key, ctx->map_mask ); ctx->map[i]; i = (i + 1) & ctx->map_mask)
    {
        const struct pb_rec *rec = &ctx->recs[ctx->map[i] - 1];

        if (rec->key == key && rec->type == type) return (int)(ctx->map[i] - 1);
    }
    return -1;
}

static int pb_scan_record( void *user, const struct nxp_record_header *header, const void *payload, uint64_t offset )
{
    struct pb_ctx *ctx = user;
    struct pb_rec *rec;

    if (ctx->nrecs == ctx->recs_capacity)
    {
        unsigned capacity = ctx->recs_capacity ? ctx->recs_capacity * 2 : 1024;
        struct pb_rec *recs = realloc( ctx->recs, capacity * sizeof(*recs) );

        if (!recs) return 1;
        ctx->recs = recs;
        ctx->recs_capacity = capacity;
    }
    rec = &ctx->recs[ctx->nrecs];
    rec->type = header->type;
    rec->size = header->size;
    rec->key = header->key;
    rec->offset = offset;
    rec->payload = payload;
    if (header->type == NXP_REC_INSTANCE) ctx->last_instance = (int)ctx->nrecs;
    rec->instance = ctx->last_instance;
    ctx->nrecs++;
    return 0;
}

static int pb_index( struct pb_ctx *ctx )
{
    unsigned capacity = 64, i;

    while (capacity < ctx->nrecs * 2) capacity *= 2;
    if (!(ctx->map = calloc( capacity, sizeof(*ctx->map) ))) return 0;
    ctx->map_mask = capacity - 1;
    for (i = 0; i < ctx->nrecs; i++)
    {
        unsigned slot = pb_hash_slot( ctx->recs[i].type, ctx->recs[i].key, ctx->map_mask );

        /* A key written twice (a store that lost its index): the first stands. */
        if (pb_find( ctx, ctx->recs[i].type, ctx->recs[i].key ) >= 0) continue;
        while (ctx->map[slot]) slot = (slot + 1) & ctx->map_mask;
        ctx->map[slot] = i + 1;
    }
    return 1;
}

/* ---- The journal ------------------------------------------------------------- */

static void pb_journal_flush( struct pb_ctx *ctx )
{
    if (ctx->journal && pb_platform->journal_flush) pb_platform->journal_flush( ctx->journal );
}

/* The device's slot is flushed onto the card: a console frozen while the
 * device was made comes back with it after a hold of the power button. The
 * pipelines' slots are not -- a flush for each pipeline costs the card a
 * write of its own, and the attempts the header counts (flushed) end the
 * prebuilds that freeze it all the same. */
static void pb_journal_set( struct pb_ctx *ctx, unsigned slot, uint64_t key )
{
    if (!ctx->journal) return;
    pthread_mutex_lock( &ctx->journal_lock );
    if (!(ctx->journal_frozen & (1u << slot)))
    {
        pb_platform->journal_write( ctx->journal, (PB_SLOT_WORD + slot) * 8, &key, 8 );
        if (slot == PB_DEVICE_SLOT && key) pb_journal_flush( ctx );
    }
    pthread_mutex_unlock( &ctx->journal_lock );
}

/* A worker still on a pipeline when another one crashed or hung, itself not
 * past the watch: its key is not the driver's trouble and does not go into
 * the black list. The slot is emptied and kept so, whatever the worker
 * still writes. */
static void pb_journal_acquit( struct pb_ctx *ctx, unsigned slot )
{
    uint64_t zero = 0;

    if (!ctx->journal) return;
    pthread_mutex_lock( &ctx->journal_lock );
    ctx->journal_frozen |= 1u << slot;
    pb_platform->journal_write( ctx->journal, (PB_SLOT_WORD + slot) * 8, &zero, 8 );
    pthread_mutex_unlock( &ctx->journal_lock );
}

/* ---- Objects of the device: samplers and layouts, made on this thread ------- */

static uint64_t pb_object( const struct pb_ctx *ctx, uint32_t type, uint64_t key )
{
    unsigned i;

    for (i = 0; i < ctx->nobjs; i++)
        if (ctx->objs[i].key == key && ctx->objs[i].type == type) return ctx->objs[i].handle;
    return 0;
}

struct pb_decode_user
{
    struct pb_ctx *ctx;
    struct pb_worker *worker;    /* NULL on this thread */
};

static uint64_t pb_key_handle( void *user, uint32_t type, uint64_t key )
{
    struct pb_decode_user *u = user;
    unsigned i;

    if (type == NXP_REC_GFX)
    {
        if (!u->worker) return 0;
        for (i = 0; i < u->worker->libs; i++)
            if (u->worker->lib_key[i] == key) return (uint64_t)(uintptr_t)u->worker->lib[i];
        return 0;
    }
    return pb_object( u->ctx, type, key );
}

static int pb_module_code( void *user, uint64_t key, const uint32_t **code, size_t *size )
{
    struct pb_decode_user *u = user;
    struct pb_worker *w = u->worker;
    struct pb_ctx *ctx = u->ctx;
    const struct pb_rec *rec;
    unsigned i;
    int at;

    if (!w) return 0;
    for (i = 0; i < w->mods_count; i++)
        if (w->mods[i].key == key)
        {
            *code = w->mods[i].code;
            *size = w->mods[i].size;
            return 1;
        }
    if ((at = pb_find( ctx, NXP_REC_MODULE, key )) < 0) return 0;
    rec = &ctx->recs[at];
    if (nxp_decode_module( rec->payload, rec->size, &w->mod_arena, code, size ) != NXP_OK) return 0;
    if (w->mods_count == w->mods_capacity)
    {
        unsigned capacity = w->mods_capacity ? w->mods_capacity * 2 : 16;
        struct pb_module *mods = realloc( w->mods, capacity * sizeof(*mods) );

        if (!mods) return 1;  /* used now, not kept */
        w->mods = mods;
        w->mods_capacity = capacity;
    }
    w->mods[w->mods_count].key = key;
    w->mods[w->mods_count].code = *code;
    w->mods[w->mods_count].size = *size;
    w->mods_count++;
    return 1;
}

/* What a record refers to, as many as it has: a set layout of VKD3D-Proton's
 * static samplers names dozens. Before, the 17th on were dropped, and the
 * layout and every pipeline on it were not made. */
struct pb_deps
{
    uint32_t *type;
    uint64_t *key;
    unsigned count, capacity;
    int failed;   /* no memory for them all: the record is not made */
};

static void pb_collect_dep( void *user, uint32_t type, uint64_t key )
{
    struct pb_deps *deps = user;

    if (deps->failed) return;
    if (deps->count == deps->capacity)
    {
        unsigned capacity = deps->capacity ? deps->capacity * 2 : 16;
        uint32_t *types = realloc( deps->type, capacity * sizeof(*types) );
        uint64_t *keys;

        if (types) deps->type = types;
        if (!types || !(keys = realloc( deps->key, capacity * sizeof(*keys) )))
        {
            deps->failed = 1;
            return;
        }
        deps->key = keys;
        deps->capacity = capacity;
    }
    deps->type[deps->count] = type;
    deps->key[deps->count++] = key;
}

static void pb_deps_free( struct pb_deps *deps )
{
    free( deps->type );
    free( deps->key );
    memset( deps, 0, sizeof(*deps) );
}

static int pb_make_object( struct pb_ctx *ctx, uint32_t type, uint64_t key, int depth )
{
    struct pb_decode_user user = { ctx, NULL };
    struct nxp_decode_ctx dctx = { &user, 0, pb_key_handle, pb_module_code };
    struct nxp_record_info info;
    struct pb_deps deps = {0};
    const struct pb_rec *rec;
    void *create_info = NULL;
    uint64_t handle = 0;
    VkResult vr = VK_ERROR_UNKNOWN;
    unsigned i;
    int at;

    if (pb_object( ctx, type, key )) return 1;
    if (depth > 4 || pb_blacklisted( &ctx->mark, key ) || (at = pb_find( ctx, type, key )) < 0) return 0;
    rec = &ctx->recs[at];
    if (nxp_inspect( type, rec->payload, rec->size, &info, pb_collect_dep, &deps ) == NXP_OK)
        for (i = 0; i < deps.count; i++)
            if (deps.type[i] == NXP_REC_SAMPLER || deps.type[i] == NXP_REC_DSL || deps.type[i] == NXP_REC_PLAYOUT)
                pb_make_object( ctx, deps.type[i], deps.key[i], depth + 1 );
    i = deps.failed;
    pb_deps_free( &deps );
    if (i) return 0;
    nxp_arena_reset( &ctx->main_arena );
    if (nxp_decode_object( type, rec->payload, rec->size, &ctx->main_arena, &dctx, &create_info ) != NXP_OK) return 0;
    /* A crash here is this object's, not the device's: its key to the black list. */
    pb_journal_set( ctx, PB_MAIN_SLOT, key );
    switch (type)
    {
    case NXP_REC_SAMPLER:
    {
        VkSampler sampler = VK_NULL_HANDLE;
        vr = ctx->create_sampler( ctx->device, create_info, NULL, &sampler );
        handle = (uint64_t)(uintptr_t)sampler;
        break;
    }
    case NXP_REC_DSL:
    {
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        vr = ctx->create_dsl( ctx->device, create_info, NULL, &layout );
        handle = (uint64_t)(uintptr_t)layout;
        break;
    }
    case NXP_REC_PLAYOUT:
    {
        VkPipelineLayout layout = VK_NULL_HANDLE;
        vr = ctx->create_playout( ctx->device, create_info, NULL, &layout );
        handle = (uint64_t)(uintptr_t)layout;
        break;
    }
    default:
        break;  /* render passes are not recorded yet */
    }
    pb_journal_set( ctx, PB_MAIN_SLOT, 0 );
    if (vr != VK_SUCCESS || !handle) return 0;
    if (ctx->nobjs == ctx->objs_capacity)
    {
        unsigned capacity = ctx->objs_capacity ? ctx->objs_capacity * 2 : 64;
        struct pb_obj *objs = realloc( ctx->objs, capacity * sizeof(*objs) );

        if (!objs) return 0;
        ctx->objs = objs;
        ctx->objs_capacity = capacity;
    }
    ctx->objs[ctx->nobjs].type = type;
    ctx->objs[ctx->nobjs].key = key;
    ctx->objs[ctx->nobjs].handle = handle;
    ctx->nobjs++;
    return 1;
}

static void pb_destroy_objects( struct pb_ctx *ctx )
{
    unsigned i;

    for (i = ctx->nobjs; i-- > 0;)
    {
        uint64_t handle = ctx->objs[i].handle;

        switch (ctx->objs[i].type)
        {
        case NXP_REC_SAMPLER: ctx->destroy_sampler( ctx->device, (VkSampler)(uintptr_t)handle, NULL ); break;
        case NXP_REC_DSL: ctx->destroy_dsl( ctx->device, (VkDescriptorSetLayout)(uintptr_t)handle, NULL ); break;
        case NXP_REC_PLAYOUT: ctx->destroy_playout( ctx->device, (VkPipelineLayout)(uintptr_t)handle, NULL ); break;
        }
    }
    ctx->nobjs = 0;
}

/* ---- Pipelines ---------------------------------------------------------------- */

/* FAIL_ON_PIPELINE_COMPILE_REQUIRED, where the driver reads it: in the
 * create-info's flags, and in VkPipelineCreateFlags2CreateInfo when the chain
 * has one -- then its flags are the only ones read. Not in Mesa's key. */
static void pb_fail_on( uint32_t type, void *create_info )
{
    VkBaseOutStructure *next;

    if (type == NXP_REC_GFX) ((VkGraphicsPipelineCreateInfo *)create_info)->flags |= (VkPipelineCreateFlags)PB_FAIL_ON;
    else ((VkComputePipelineCreateInfo *)create_info)->flags |= (VkPipelineCreateFlags)PB_FAIL_ON;
    for (next = ((VkBaseOutStructure *)create_info)->pNext; next; next = next->pNext)
        if ((int)next->sType == PB_STYPE_FLAGS2)
        {
            struct { VkStructureType sType; void *pNext; uint64_t flags; } *flags2 = (void *)next;
            flags2->flags |= PB_FAIL_ON;
        }
}

static void pb_libs_flush( struct pb_worker *w )
{
    unsigned i;

    for (i = 0; i < w->libs; i++) w->ctx->destroy_pipeline( w->ctx->device, w->lib[i], NULL );
    w->libs = w->libs_old = 0;
}

/* The libraries kept for earlier pipelines go; those of the one being made
 * (made for it, or asked for by it) stay, as its link needs all of them
 * alive. 0 when there was none to evict. */
static int pb_libs_evict( struct pb_worker *w )
{
    unsigned i, old = w->libs_old;

    for (i = 0; i < old; i++) w->ctx->destroy_pipeline( w->ctx->device, w->lib[i], NULL );
    memmove( w->lib_key, w->lib_key + old, (w->libs - old) * sizeof(*w->lib_key) );
    memmove( w->lib, w->lib + old, (w->libs - old) * sizeof(*w->lib) );
    w->libs -= old;
    w->libs_old = 0;
    return old != 0;
}

static VkResult pb_create( struct pb_ctx *ctx, uint32_t type, void *create_info, VkPipeline *pipeline )
{
    *pipeline = VK_NULL_HANDLE;
    if (type == NXP_REC_GFX) return ctx->create_graphics( ctx->device, VK_NULL_HANDLE, 1, create_info, NULL, pipeline );
    return ctx->create_compute( ctx->device, VK_NULL_HANDLE, 1, create_info, NULL, pipeline );
}

#define PB_INCOMPLETE ((VkResult)0x7fff0001)
#define PB_BLACKLISTED ((VkResult)0x7fff0002)
#define PB_LIBS_FULL ((VkResult)0x7fff0003)  /* more libraries than a worker keeps: tried again next time */

static VkResult pb_make_library( struct pb_worker *w, uint64_t key, int probe );

/* One pipeline record made: its libraries first, kept for the links that
 * follow; the pipeline itself kept when keep is given (a library). */
static VkResult pb_make_pipeline( struct pb_worker *w, const struct pb_rec *rec, struct nxp_arena *arena, int probe,
                                  VkPipeline *keep )
{
    struct pb_ctx *ctx = w->ctx;
    struct pb_decode_user user = { ctx, w };
    struct nxp_decode_ctx dctx = { &user, probe ? NXP_DECODE_IDENTIFIERS : 0, pb_key_handle, pb_module_code };
    struct nxp_record_info info;
    struct pb_deps deps = {0};
    void *create_info = NULL;
    VkPipeline pipeline;
    VkResult vr;
    unsigned i;

    if (nxp_inspect( rec->type, rec->payload, rec->size, &info, pb_collect_dep, &deps ) != NXP_OK || deps.failed)
    {
        pb_deps_free( &deps );
        return PB_INCOMPLETE;
    }
    for (i = 0; i < deps.count; i++)
    {
        if (deps.type[i] == NXP_REC_GFX)
            vr = pb_make_library( w, deps.key[i], probe );
        else if ((deps.type[i] == NXP_REC_SAMPLER || deps.type[i] == NXP_REC_DSL || deps.type[i] == NXP_REC_PLAYOUT ||
                  deps.type[i] == NXP_REC_RPASS) && !pb_object( ctx, deps.type[i], deps.key[i] ))
            vr = PB_INCOMPLETE;
        else continue;
        if (vr != VK_SUCCESS)
        {
            pb_deps_free( &deps );
            return vr;
        }
    }
    pb_deps_free( &deps );
    nxp_arena_reset( arena );
    if (nxp_decode_object( rec->type, rec->payload, rec->size, arena, &dctx, &create_info ) != NXP_OK || !create_info)
        return PB_INCOMPLETE;
    if (probe) pb_fail_on( rec->type, create_info );
    vr = pb_create( ctx, rec->type, create_info, &pipeline );
    if (vr == VK_SUCCESS)
    {
        if (keep) *keep = pipeline;
        else ctx->destroy_pipeline( ctx->device, pipeline, NULL );
    }
    return vr;
}

/* A GPL library an LTO link needs alive in the device (the link takes the
 * libraries' shaders): made again, which is a hit in Mesa's cache once the
 * first pass built it. A worker keeps up to PB_LIBS_MAX; when full, those of
 * earlier pipelines go, never one the pipeline being made needs (
 * a flush in the middle of a link left it without its first
 * libraries, and the link was given up for good). */
static VkResult pb_make_library( struct pb_worker *w, uint64_t key, int probe )
{
    struct pb_ctx *ctx = w->ctx;
    VkPipeline library = VK_NULL_HANDLE;
    VkResult vr;
    unsigned i;
    int at;

    for (i = 0; i < w->libs; i++)
        if (w->lib_key[i] == key)
        {
            if (i < w->libs_old)
            {
                /* this pipeline needs it: among its own, out of the eviction's reach */
                unsigned last = --w->libs_old;
                uint64_t k = w->lib_key[i];
                VkPipeline l = w->lib[i];

                w->lib_key[i] = w->lib_key[last];
                w->lib[i] = w->lib[last];
                w->lib_key[last] = k;
                w->lib[last] = l;
            }
            return VK_SUCCESS;
        }
    if (pb_blacklisted( &ctx->mark, key )) return PB_BLACKLISTED;
    if ((at = pb_find( ctx, NXP_REC_GFX, key )) < 0) return PB_INCOMPLETE;
    if (w->libs == PB_LIBS_MAX && !pb_libs_evict( w )) return PB_LIBS_FULL;
    pb_journal_set( ctx, w->index, key );
    vr = pb_make_pipeline( w, &ctx->recs[at], &w->lib_arena, probe, &library );
    pb_journal_set( ctx, w->index, w->current );
    if (vr != VK_SUCCESS) return vr;
    /* A library of libraries: its own went into the table, which they may
     * have filled since the look above (an earlier build wrote past it). */
    if (w->libs == PB_LIBS_MAX && !pb_libs_evict( w ))
    {
        ctx->destroy_pipeline( ctx->device, library, NULL );
        return PB_LIBS_FULL;
    }
    w->lib_key[w->libs] = key;
    w->lib[w->libs++] = library;
    return VK_SUCCESS;
}

/* Mesa's disk$ queue holds every built shader in memory until a worker of
 * its own writes it out, and has no limit. */
static void pb_back_pressure( struct pb_worker *w )
{
    struct pb_ctx *ctx = w->ctx;
    unsigned queued, max, written;
    unsigned long long bytes, from, moved;

    if (!wine_nx_mesa_cache_queued) return;
    queued = wine_nx_mesa_cache_queued();
    bytes = wine_nx_mesa_cache_queued_bytes ? wine_nx_mesa_cache_queued_bytes() : 0;
    while ((max = __atomic_load_n( &ctx->queued_max, __ATOMIC_RELAXED )) < queued &&
           !__atomic_compare_exchange_n( &ctx->queued_max, &max, queued, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED ))
        ;
    if (queued <= PREBUILD_QUEUE_JOBS && bytes <= PREBUILD_QUEUE_BYTES) return;
    from = moved = pb_platform->now_us();
    written = &wine_nx_mesa_cache_done ? __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_RELAXED ) : 0;
    while (!__atomic_load_n( &ctx->stop, __ATOMIC_ACQUIRE ))
    {
        unsigned long long now;
        unsigned done;

        queued = wine_nx_mesa_cache_queued();
        bytes = wine_nx_mesa_cache_queued_bytes ? wine_nx_mesa_cache_queued_bytes() : 0;
        if (queued <= PREBUILD_QUEUE_JOBS / 2 && bytes <= PREBUILD_QUEUE_BYTES / 2) break;
        /* Mesa's writers wrote nothing for that long: the card or they are
         * stuck, and the watch does not see a wait before a pipeline. The
         * prebuild stops, rather than the launcher waiting for good or the
         * queue growing in memory. */
        now = pb_platform->now_us();
        done = &wine_nx_mesa_cache_done ? __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_RELAXED ) : written;
        if (done != written)
        {
            written = done;
            moved = now;
        }
        else if (now - moved >= PREBUILD_QUEUE_STALL_MS * 1000ull)
        {
            if (!__atomic_exchange_n( &ctx->queue_stalled, 1, __ATOMIC_ACQ_REL ))
                pb_log( "[PREBUILD] %s tag %s: Mesa's shader queue wrote nothing for %u ms with %u shader(s) in it: "
                        "the prebuild stops, the game starts", ctx->game, ctx->tag_file, PREBUILD_QUEUE_STALL_MS,
                        queued );
            __atomic_store_n( &ctx->stop, 1, __ATOMIC_RELEASE );
            break;
        }
        pb_platform->sleep_ms( 5 );
    }
    w->disk_wait_us += pb_platform->now_us() - from;
}

static void pb_run_job( struct pb_worker *w, struct pb_job *job )
{
    struct pb_ctx *ctx = w->ctx;
    const struct pb_rec *rec = &ctx->recs[job->rec];
    int probe = ctx->phase == PHASE_PROBE;
    unsigned long long from;
    VkResult vr;

    if (!probe)
    {
        pb_back_pressure( w );
        /* B, a crash or a hang came while it waited: no new pipeline -- after
         * a crash the driver's locks are in doubt. */
        if (__atomic_load_n( &ctx->stop, __ATOMIC_ACQUIRE )) return;
    }
    w->libs_old = w->libs;   /* what is kept now was made for earlier pipelines */
    w->current = rec->key;
    pb_journal_set( ctx, w->index, rec->key );
    from = pb_platform->now_us();
    __atomic_store_n( &w->started_us, from, __ATOMIC_RELEASE );
    if (!probe && ctx->opt.crash_at &&
        __atomic_add_fetch( &ctx->crash_count, 1, __ATOMIC_RELAXED ) == ctx->opt.crash_at)
    {
        pb_log( "[PREBUILD] prebuild-crash-at=%u: pipeline %016llx faults on purpose", ctx->opt.crash_at,
                (unsigned long long)rec->key );
        pb_platform->crash();
    }
    vr = pb_make_pipeline( w, rec, &w->arena, probe, NULL );
    __atomic_store_n( &w->started_us, 0, __ATOMIC_RELEASE );
    pb_journal_set( ctx, w->index, 0 );
    w->current = 0;
    if (vr == VK_SUCCESS)
    {
        if (probe)
        {
            job->state = JOB_WARM;
            w->warm++;
        }
        else
        {
            job->state = JOB_BUILT;
            w->built++;
            w->build_us += pb_platform->now_us() - from;
            __atomic_add_fetch( &ctx->build_done, 1, __ATOMIC_RELAXED );
        }
    }
    /* The recorder writes a pipeline the game made by module identifier as a
     * record of its own beside the one with code: that one is built, and
     * Mesa then has this one too. */
    else if (vr == VK_PIPELINE_COMPILE_REQUIRED && probe) job->state = job->ident ? JOB_IDENT : JOB_COLD;
    else if (vr == PB_INCOMPLETE) job->state = JOB_INCOMPLETE;
    else if (vr == PB_BLACKLISTED) job->state = JOB_BLACKLIST;
    else if (vr == VK_ERROR_OUT_OF_HOST_MEMORY || vr == VK_ERROR_OUT_OF_DEVICE_MEMORY) job->state = JOB_RETRY;
    else if (vr == PB_LIBS_FULL) job->state = JOB_RETRY;
    else job->state = JOB_FAILED;
}

/* ---- The pool ---------------------------------------------------------------------- */

static void pb_worker_main( void *arg )
{
    struct pb_worker *w = arg;
    struct pb_ctx *ctx = w->ctx;

    pb_self = w;
    for (;;)
    {
        unsigned i;

        pthread_mutex_lock( &ctx->lock );
        while (ctx->generation == w->seen_generation && !ctx->quit) pthread_cond_wait( &ctx->start, &ctx->lock );
        if (ctx->quit)
        {
            pthread_mutex_unlock( &ctx->lock );
            break;
        }
        w->seen_generation = ctx->generation;
        pthread_mutex_unlock( &ctx->lock );
        while (!__atomic_load_n( &ctx->stop, __ATOMIC_ACQUIRE ) &&
               (i = __atomic_fetch_add( &ctx->next, 1, __ATOMIC_RELAXED )) < ctx->count)
        {
            pb_run_job( w, &ctx->jobs[ctx->items[i]] );
            __atomic_add_fetch( &ctx->done, 1, __ATOMIC_RELEASE );
        }
        /* After a crash or on the way to a restart nothing of Vulkan is
         * touched (pipeline_prebuild_run): the libraries stay with the device,
         * which is never closed then. */
        if (!__atomic_load_n( &ctx->crashed, __ATOMIC_ACQUIRE ) && !__atomic_load_n( &ctx->restart, __ATOMIC_ACQUIRE ))
            pb_libs_flush( w );
        __atomic_sub_fetch( &ctx->running, 1, __ATOMIC_RELEASE );
    }
    pb_self = NULL;
}

static unsigned pb_start_workers( struct pb_ctx *ctx )
{
    unsigned i;

    pipeline_prebuild_layout( &ctx->opt, &ctx->layout );
    if (ctx->layout.clamped)
        pb_log( "[PREBUILD] prebuild-threads=%d is not 1-4: %u workers", ctx->opt.threads, ctx->layout.count );
    for (i = 0; i < ctx->layout.count; i++)
    {
        struct pb_worker *w = &ctx->workers[ctx->nworkers];

        w->ctx = ctx;
        w->index = ctx->nworkers;
        w->core = ctx->layout.core[i];
        w->priority = ctx->layout.priority[i];
        nxp_arena_init( &w->arena, 0 );
        nxp_arena_init( &w->lib_arena, 0 );
        nxp_arena_init( &w->mod_arena, 0 );
        if (!(w->thread = pb_platform->thread_start( w->core, w->priority, PREBUILD_STACK, pb_worker_main, w )))
        {
            pb_log( "[PREBUILD] worker on core %u could not start", w->core );
            nxp_arena_free( &w->arena );
            nxp_arena_free( &w->lib_arena );
            nxp_arena_free( &w->mod_arena );
            continue;
        }
        ctx->nworkers++;
    }
    return ctx->nworkers;
}

/* The pool quits; 1 when every worker ended within timeout_ms. */
static int pb_stop_workers( struct pb_ctx *ctx, unsigned timeout_ms )
{
    unsigned i;
    int all = 1;

    pthread_mutex_lock( &ctx->lock );
    ctx->quit = 1;
    pthread_cond_broadcast( &ctx->start );
    pthread_mutex_unlock( &ctx->lock );
    for (i = 0; i < ctx->nworkers; i++)
    {
        struct pb_worker *w = &ctx->workers[i];

        if (w->ended) continue;
        if (!w->cpu_us) w->cpu_us = pb_platform->thread_cpu_us( w->thread );
        if (pb_platform->thread_join( w->thread, timeout_ms ))
        {
            w->ended = 1;
            nxp_arena_free( &w->arena );
            nxp_arena_free( &w->lib_arena );
            nxp_arena_free( &w->mod_arena );
            free( w->mods );
        }
        else all = 0;
    }
    return all;
}

/* ---- The screen, the boost, the watch ---------------------------------------------- */

enum pb_boost { BOOST_SWITCH_OFF, BOOST_WAIT, BOOST_ON, BOOST_NOT_NEEDED, BOOST_REFUSED, BOOST_UNDONE };
static const char *const pb_boost_names[] = { "off(switch)", "wait", "on", "off", "refused", "undone" };

struct pb_watch
{
    int boost;
    unsigned clk_before[3], clk_load[3], clk_boost[3];
    unsigned perf;
    int perf_known;
    unsigned long long boost_check_us;
    unsigned long long last_ui_us, last_line_us;
    unsigned nak_start, puts_start, done_start;
    unsigned long long sd_write_start, sd_lock_start;
    const char *model;
    long mem_before, mem_after, largest_before, largest_after;
    int memory_known;
    int boost_ended;     /* pb_boost_end has put it back */
};

static void pb_boost_off( struct pb_ctx *ctx, struct pb_watch *watch, int why )
{
    (void)ctx;
    if (watch->boost != BOOST_ON) return;
    pb_platform->set_boost( 0 );
    watch->boost = why;
}

/* Normal again, once: at the end, at B, before the close and a restart; the
 * line still says it was on. */
static void pb_boost_end( struct pb_watch *watch )
{
    if (watch->boost != BOOST_ON || watch->boost_ended) return;
    pb_platform->set_boost( 0 );
    watch->boost_ended = 1;
}

/* V9: the workers start without it; after 2 s of load the
 * clock is read, and only below FastLoad's 1785 MHz is it asked for; a clock
 * lower after it than before (another governor's doing) takes it back. */
static void pb_boost_tick( struct pb_ctx *ctx, struct pb_watch *watch, unsigned long long now )
{
    if (!ctx->build_started_us) return;
    if (watch->boost == BOOST_WAIT && now - ctx->build_started_us >= PREBUILD_BOOST_AFTER_MS * 1000ull)
    {
        if (pb_platform->read_clocks( watch->clk_load )) memset( watch->clk_load, 0, sizeof(watch->clk_load) );
        if (!pb_platform->perf_config( &watch->perf )) watch->perf_known = 1;
        if (watch->clk_load[0] >= PREBUILD_BOOST_MHZ) watch->boost = BOOST_NOT_NEEDED;
        else if (!pb_platform->in_focus()) watch->boost = BOOST_NOT_NEEDED;
        else if (pb_platform->set_boost( 1 )) watch->boost = BOOST_REFUSED;
        else
        {
            watch->boost = BOOST_ON;
            watch->boost_check_us = now + PREBUILD_BOOST_CHECK_MS * 1000ull;
        }
    }
    else if (watch->boost == BOOST_ON && watch->boost_check_us && now >= watch->boost_check_us)
    {
        watch->boost_check_us = 0;
        if (pb_platform->read_clocks( watch->clk_boost )) memset( watch->clk_boost, 0, sizeof(watch->clk_boost) );
        if (!pb_platform->perf_config( &watch->perf )) watch->perf_known = 1;
        if (watch->clk_boost[0] && watch->clk_load[0] && watch->clk_boost[0] < watch->clk_load[0])
            pb_boost_off( ctx, watch, BOOST_UNDONE );
    }
    if (watch->boost == BOOST_ON && !pb_platform->in_focus()) pb_boost_off( ctx, watch, BOOST_UNDONE );
}

/* One pipeline's cost before any is measured: 50 ms at
 * 1785 MHz, the CPU's part with the clock, ~15% memory latency without. */
static unsigned pb_estimate_ms( unsigned mhz )
{
    if (!mhz) mhz = 1020;
    return (unsigned)(50.0 * (0.85 * PREBUILD_BOOST_MHZ / mhz + 0.15));
}

static double pb_speedup( unsigned workers )
{
    static const double speedup[] = { 1.0, 1.0, 1.8, 2.5, 3.0 };
    return speedup[workers <= PREBUILD_THREADS_MAX ? workers : PREBUILD_THREADS_MAX];
}

static unsigned pb_eta_s( struct pb_ctx *ctx, struct pb_watch *watch, unsigned long long now )
{
    unsigned done = __atomic_load_n( &ctx->build_done, __ATOMIC_RELAXED );
    unsigned left = ctx->cold_total > done ? ctx->cold_total - done : 0;
    unsigned mhz = watch->clk_boost[0] ? watch->clk_boost[0] : watch->clk_load[0] ? watch->clk_load[0]
                                                                               : watch->clk_before[0];

    if (!left) return 0;
    if (done >= PB_ESTIMATE_AFTER && ctx->build_started_us)
        return (unsigned)((now - ctx->build_started_us) / done * left / 1000000) + 1;
    return (unsigned)(left * pb_estimate_ms( mhz ) / pb_speedup( ctx->nworkers ) / 1000) + 1;
}

static void pb_cores_line( struct pb_ctx *ctx, struct pb_watch *watch, int final )
{
    char cores[64], cpu[64], clk[64], perf[16];
    unsigned long long wall = ctx->build_wall_us + (ctx->build_started_us && !final ? pb_platform->now_us() -
                                                                                        ctx->build_started_us : 0);
    unsigned long long cpu_sum = 0, build_sum = 0, disk_wait = 0;
    unsigned built = 0, i, nak, puts, done, len = 0, clen = 0;

    for (i = 0; i < ctx->nworkers; i++)
    {
        const struct pb_worker *w = &ctx->workers[i];
        unsigned long long cpu_us = final ? w->cpu_us : (w->ended ? w->cpu_us : pb_platform->thread_cpu_us( w->thread ));

        /* 0,1,2@59+3@63: the cores at 59, then the one at 63. */
        if (w->priority == PREBUILD_PRIORITY)
            len += snprintf( cores + len, sizeof(cores) - len, "%s%u", i ? "," : "", w->core );
        else len += snprintf( cores + len, sizeof(cores) - len, "%s+%u@%d", i ? "@59" : "", w->core, w->priority );
        if (i + 1 == ctx->nworkers && w->priority == PREBUILD_PRIORITY)
            len += snprintf( cores + len, sizeof(cores) - len, "@59" );
        clen += snprintf( cpu + clen, sizeof(cpu) - clen, "%s%llu", i ? "/" : "", cpu_us / 1000 );
        cpu_sum += cpu_us;
        build_sum += w->build_us;
        disk_wait += w->disk_wait_us;
        built += w->built;
        if (len >= sizeof(cores)) len = sizeof(cores) - 1;
        if (clen >= sizeof(cpu)) clen = sizeof(cpu) - 1;
    }
    if (!ctx->nworkers) snprintf( cores, sizeof(cores), "none" );
    snprintf( clk, sizeof(clk), "%u->%u->%u/%u/%u", watch->clk_before[0], watch->clk_load[0], watch->clk_boost[0],
              watch->clk_boost[1] ? watch->clk_boost[1] : watch->clk_load[1] ? watch->clk_load[1] : watch->clk_before[1],
              watch->clk_boost[2] ? watch->clk_boost[2] : watch->clk_load[2] ? watch->clk_load[2] : watch->clk_before[2] );
    if (watch->perf_known) snprintf( perf, sizeof(perf), "0x%08x", watch->perf );
    else snprintf( perf, sizeof(perf), "n/a" );
    nak = &wine_nx_nak_shaders ? __atomic_load_n( &wine_nx_nak_shaders, __ATOMIC_RELAXED ) - watch->nak_start : 0;
    puts = &wine_nx_mesa_cache_puts ? __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED ) - watch->puts_start : 0;
    done = &wine_nx_mesa_cache_done ? __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_RELAXED ) - watch->done_start : 0;
    pb_log( "[PREBUILD] cores%s model=%s perf=%s boost=%s clk=%s threads=%u%s cores=%s built=%u nak=%s%u wall=%.1fs "
            "per_shader=%.1fms cpu_ms=%s eff=%.2f speedup=%.2f disk_puts=%s%u written=%u queued_max=%s%u "
            "disk_wait_ms=%llu drain_ms=%llu sd_write_ms=%llu sd_lock_ms=%llu mem_before/after=%ld/%ldMB",
            final ? "" : " (so far)", watch->model, perf, pb_boost_names[watch->boost], clk,
            ctx->nworkers - (ctx->nworkers && ctx->workers[ctx->nworkers - 1].core == 3),
            ctx->nworkers && ctx->workers[ctx->nworkers - 1].core == 3 ? "+1" : "", cores, built,
            &wine_nx_nak_shaders ? "" : "n/a", nak, wall / 1e6, built ? build_sum / 1000.0 / built : 0.0, cpu,
            wall && ctx->nworkers ? (double)cpu_sum / ((double)ctx->nworkers * wall) : 0.0,
            wall ? (double)build_sum / wall : 0.0, &wine_nx_mesa_cache_puts ? "" : "n/a", puts, done,
            wine_nx_mesa_cache_queued ? "" : "n/a", ctx->queued_max, disk_wait / 1000, ctx->drain_us / 1000,
            &wine_nx_sd_write_ns ? (__atomic_load_n( &wine_nx_sd_write_ns, __ATOMIC_RELAXED ) - watch->sd_write_start) / 1000000 : 0,
            &wine_nx_sd_lock_wait_ns ? (__atomic_load_n( &wine_nx_sd_lock_wait_ns, __ATOMIC_RELAXED ) - watch->sd_lock_start) / 1000000 : 0,
            watch->mem_before, final ? watch->mem_after : -1 );
}

enum { WAIT_DONE, WAIT_CANCELLED, WAIT_RESTART };

static unsigned pb_watchdog_ms( const struct pb_ctx *ctx )
{
    return ctx->opt.watchdog_ms ? ctx->opt.watchdog_ms : PREBUILD_WATCHDOG_MS;
}

static int pb_past_watch( const struct pb_ctx *ctx, const struct pb_worker *w, unsigned long long now )
{
    unsigned long long started = __atomic_load_n( &w->started_us, __ATOMIC_ACQUIRE );

    return started && now > started && now - started >= pb_watchdog_ms( ctx ) * 1000ull;
}

/* The 20-s watch, every tick: hung while a worker is on one pipeline that
 * long, and no longer when that pipeline ends -- a slow one that finished
 * does not make the next B a restart. Each such pipeline is said once. */
static int pb_watch_tick( struct pb_ctx *ctx, unsigned long long now )
{
    int hung = 0;
    unsigned i;

    for (i = 0; i < ctx->nworkers; i++)
    {
        struct pb_worker *w = &ctx->workers[i];
        unsigned long long started = __atomic_load_n( &w->started_us, __ATOMIC_ACQUIRE );

        if (!pb_past_watch( ctx, w, now )) continue;
        hung = 1;
        if (w->hung_said == started) continue;
        w->hung_said = started;
        pb_log( "[PREBUILD] pipeline %016llx has taken %u s on core %u: the driver may hang; B starts the game (the "
                "pipeline goes to the black list)", (unsigned long long)w->current, pb_watchdog_ms( ctx ) / 1000,
                w->core );
    }
    ctx->hung = hung;
    return hung;
}

static int pb_ui( struct pb_ctx *ctx, struct pb_watch *watch, unsigned long long now )
{
    char what[256];
    unsigned done, total, eta = 0;

    if (!ctx->ui || !ctx->ui->progress) return 0;
    if (!ctx->screen)
    {
        if (ctx->hung || now - ctx->started_us >= PB_SCREEN_AFTER_MS * 1000ull ||
            (ctx->phase != PHASE_PROBE && ctx->cold_total >= PREBUILD_SCREEN_MIN))
            ctx->screen = 1;
        else return 0;
    }
    if (ctx->phase == PHASE_PROBE)
    {
        done = __atomic_load_n( &ctx->done, __ATOMIC_RELAXED );
        total = ctx->count;
        snprintf( what, sizeof(what), "%s: checking which shaders the graphics driver has. B: start now",
                  ctx->cold_mesa ? "Graphics driver updated" : "Checking shaders" );
    }
    else
    {
        done = __atomic_load_n( &ctx->build_done, __ATOMIC_RELAXED );
        total = ctx->cold_total;
        eta = pb_eta_s( ctx, watch, now );
        snprintf( what, sizeof(what), "%s %u shaders this game made before, about %u s left. B: start now, the rest "
                  "is built in the game", ctx->cold_mesa ? "Graphics driver updated: building" : "Building",
                  total, eta );
    }
    if (ctx->hung)
        snprintf( what, sizeof(what), "A shader is taking too long in the graphics driver. B: start the game now" );
    return ctx->ui->progress( ctx->ui->user, done, total, eta, what );
}

/* This thread while a phase runs: the screen 10 times a second, B, the boost,
 * the crash, the 20-s watch, a cores line every 10 s. */
static int pb_wait_phase( struct pb_ctx *ctx, struct pb_watch *watch )
{
    for (;;)
    {
        unsigned long long now = pb_platform->now_us();

        if (__atomic_load_n( &ctx->crashed, __ATOMIC_ACQUIRE )) return WAIT_RESTART;
        if (!__atomic_load_n( &ctx->running, __ATOMIC_ACQUIRE )) return WAIT_DONE;
        pb_watch_tick( ctx, now );
        pb_boost_tick( ctx, watch, now );
        if (now - watch->last_ui_us >= PB_UI_MS * 1000ull)
        {
            watch->last_ui_us = now;
            if (pb_ui( ctx, watch, now ))
            {
                if (ctx->hung) return WAIT_RESTART;
                return WAIT_CANCELLED;
            }
        }
        if (ctx->phase != PHASE_PROBE && now - watch->last_line_us >= PB_CORES_LINE_MS * 1000ull)
        {
            watch->last_line_us = now;
            pb_cores_line( ctx, watch, 0 );
        }
        pb_platform->sleep_ms( PB_TICK_MS );
    }
}

/* After B: the workers finish the pipeline they are on (a second at most).
 * The watch goes on -- a pipeline past it now is a hang: restart -- and so
 * does the screen. */
static int pb_wait_stop( struct pb_ctx *ctx, struct pb_watch *watch )
{
    __atomic_store_n( &ctx->stop, 1, __ATOMIC_RELEASE );
    for (;;)
    {
        unsigned long long now = pb_platform->now_us();

        if (__atomic_load_n( &ctx->crashed, __ATOMIC_ACQUIRE )) return WAIT_RESTART;
        if (!__atomic_load_n( &ctx->running, __ATOMIC_ACQUIRE )) return WAIT_CANCELLED;
        if (pb_watch_tick( ctx, now )) return WAIT_RESTART;
        if (ctx->screen && ctx->ui && ctx->ui->progress && now - watch->last_ui_us >= PB_UI_MS * 1000ull)
        {
            int probe = ctx->phase == PHASE_PROBE;

            watch->last_ui_us = now;
            ctx->ui->progress( ctx->ui->user, probe ? __atomic_load_n( &ctx->done, __ATOMIC_RELAXED )
                                                    : __atomic_load_n( &ctx->build_done, __ATOMIC_RELAXED ),
                               probe ? ctx->count : ctx->cold_total, 0,
                               "Starting the game: finishing the shader being made" );
        }
        pb_platform->sleep_ms( PB_TICK_MS );
    }
}

static int pb_run_phase( struct pb_ctx *ctx, struct pb_watch *watch, int phase, unsigned *items, unsigned count )
{
    unsigned long long from = pb_platform->now_us();
    int result;

    if (!count) return WAIT_DONE;
    pthread_mutex_lock( &ctx->lock );
    ctx->phase = phase;
    ctx->items = items;
    ctx->count = count;
    ctx->next = 0;
    ctx->done = 0;
    ctx->running = ctx->nworkers;
    ctx->generation++;
    if (phase != PHASE_PROBE && !ctx->build_started_us) ctx->build_started_us = from;
    if (phase != PHASE_PROBE) watch->last_ui_us = 0;   /* the screen at once, when there is one */
    pthread_cond_broadcast( &ctx->start );
    pthread_mutex_unlock( &ctx->lock );
    result = pb_wait_phase( ctx, watch );
    if (result == WAIT_CANCELLED) result = pb_wait_stop( ctx, watch );
    if (phase == PHASE_PROBE) ctx->probe_us += pb_platform->now_us() - from;
    return result;
}

/* ---- One device's records ------------------------------------------------------------ */

static int pb_open_device( struct pb_ctx *ctx, const struct pb_rec *device_rec, const char **why )
{
    PFN_vkCreateInstance create_instance;
    PFN_vkEnumeratePhysicalDevices enumerate;
    PFN_vkCreateDevice create_device;
    PFN_vkGetDeviceProcAddr gdpa;
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Autorun prebuild",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo minimal = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    void *instance_info = NULL, *device_info = NULL;
    VkPhysicalDevice gpus[4];
    uint32_t count = 4;
    VkResult vr;

    *why = NULL;
    if (!(create_instance = (PFN_vkCreateInstance)ctx->gipa( NULL, "vkCreateInstance" )))
    {
        *why = "no vkCreateInstance";
        return 0;
    }
    nxp_arena_reset( &ctx->main_arena );
    /* The instance's extensions do not reach Mesa's keys; refused, a bare
     * one does as well. */
    if (device_rec->instance >= 0)
    {
        const struct pb_rec *rec = &ctx->recs[device_rec->instance];
        if (nxp_decode_instance( rec->payload, rec->size, &ctx->main_arena, &instance_info ) != NXP_OK)
            instance_info = NULL;
    }
    vr = instance_info ? create_instance( instance_info, NULL, &ctx->instance ) : VK_ERROR_INITIALIZATION_FAILED;
    if (vr != VK_SUCCESS && (vr = create_instance( &minimal, NULL, &ctx->instance )) != VK_SUCCESS)
    {
        *why = "vkCreateInstance failed";
        ctx->instance = VK_NULL_HANDLE;
        return 0;
    }
    ctx->destroy_instance = (PFN_vkDestroyInstance)ctx->gipa( ctx->instance, "vkDestroyInstance" );
    enumerate = (PFN_vkEnumeratePhysicalDevices)ctx->gipa( ctx->instance, "vkEnumeratePhysicalDevices" );
    create_device = (PFN_vkCreateDevice)ctx->gipa( ctx->instance, "vkCreateDevice" );
    gdpa = (PFN_vkGetDeviceProcAddr)ctx->gipa( ctx->instance, "vkGetDeviceProcAddr" );
    if (!ctx->destroy_instance || !enumerate || !create_device || !gdpa)
    {
        *why = "an instance function is missing";
        return 0;
    }
    vr = enumerate( ctx->instance, &count, gpus );
    if (vr < 0 || !count)
    {
        *why = "no GPU";
        return 0;
    }
    ctx->gpu = gpus[0];
    nxp_arena_reset( &ctx->main_arena );
    if (nxp_decode_device( device_rec->payload, device_rec->size, &ctx->main_arena, &device_info ) != NXP_OK ||
        !device_info)
    {
        *why = "its record could not be read";
        return 0;
    }
    /* Mesa's keys take the device's enabled features: made as the game made
     * it, or not at all. */
    if ((vr = create_device( ctx->gpu, device_info, NULL, &ctx->device )) != VK_SUCCESS)
    {
        static char message[64];
        snprintf( message, sizeof(message), "vkCreateDevice %d: this NVK lacks what the game enabled", vr );
        *why = message;
        ctx->device = VK_NULL_HANDLE;
        return 0;
    }
#define LOAD(field, name) ctx->field = (void *)gdpa( ctx->device, name )
    LOAD( destroy_device, "vkDestroyDevice" );
    LOAD( create_graphics, "vkCreateGraphicsPipelines" );
    LOAD( create_compute, "vkCreateComputePipelines" );
    LOAD( destroy_pipeline, "vkDestroyPipeline" );
    LOAD( create_sampler, "vkCreateSampler" );
    LOAD( destroy_sampler, "vkDestroySampler" );
    LOAD( create_dsl, "vkCreateDescriptorSetLayout" );
    LOAD( destroy_dsl, "vkDestroyDescriptorSetLayout" );
    LOAD( create_playout, "vkCreatePipelineLayout" );
    LOAD( destroy_playout, "vkDestroyPipelineLayout" );
#undef LOAD
    if (!ctx->destroy_device || !ctx->create_graphics || !ctx->create_compute || !ctx->destroy_pipeline ||
        !ctx->create_sampler || !ctx->destroy_sampler || !ctx->create_dsl || !ctx->destroy_dsl ||
        !ctx->create_playout || !ctx->destroy_playout)
    {
        *why = "a device function is missing";
        return 0;
    }
    return 1;
}

/* The device and the instance go; the instance's end writes Mesa's disk$
 * queue out (disk_cache_destroy: util_queue_finish, then foz_destroy). A
 * crash here is the device's (PB_DEVICE_SLOT). */
static void pb_close_device( struct pb_ctx *ctx, uint64_t device_key )
{
    unsigned long long from = pb_platform->now_us();

    pb_journal_set( ctx, PB_DEVICE_SLOT, device_key );
    if (ctx->device)
    {
        pb_destroy_objects( ctx );
        ctx->destroy_device( ctx->device, NULL );
    }
    if (ctx->instance && ctx->destroy_instance) ctx->destroy_instance( ctx->instance, NULL );
    ctx->device = VK_NULL_HANDLE;
    ctx->instance = VK_NULL_HANDLE;
    pb_journal_set( ctx, PB_DEVICE_SLOT, 0 );
    ctx->drain_us += pb_platform->now_us() - from;
}

static int pb_last_device( const struct pb_ctx *ctx )
{
    int d;

    for (d = (int)ctx->nrecs; d-- > 0;) if (ctx->recs[d].type == NXP_REC_DEVICE) return d;
    return 0;
}

/* The device to build on. The file ties no pipeline to a device, and the
 * store writes each DEVICE record once: the last one is what the game made
 * last. An older one only when that one cannot be made here or
 * is in the black list -- Mesa's keys take the device's features, so the
 * one the game makes now is the one whose entries it will look for. One the
 * driver crashed on is kept back for PREBUILD_DEVICE_SKIPS starts, then
 * tried again. */
static int pb_choose_device( struct pb_ctx *ctx, unsigned *recorded )
{
    const char *why;
    unsigned tried = 0;
    int d, b;

    *recorded = 0;
    for (d = 0; d < (int)ctx->nrecs; d++) *recorded += ctx->recs[d].type == NXP_REC_DEVICE;
    for (d = (int)ctx->nrecs; d-- > 0;)
    {
        const struct pb_rec *rec = &ctx->recs[d];

        if (rec->type != NXP_REC_DEVICE) continue;
        tried++;
        if (pb_blacklisted( &ctx->mark, rec->key ))
        {
            pb_log( "[PREBUILD] device %016llx (%u of %u back from the last) is in the black list",
                    (unsigned long long)rec->key, tried, *recorded );
            continue;
        }
        if ((b = pb_device_blocked( &ctx->mark, rec->key )) >= 0)
        {
            if (ctx->mark.devblock_left[b] > 0)
            {
                ctx->mark.devblock_left[b]--;
                ctx->device_later = 1;
                pb_log( "[PREBUILD] device %016llx (%u of %u back from the last): the graphics driver crashed while "
                        "an earlier prebuild made or closed it; not made for %u more start(s)",
                        (unsigned long long)rec->key, tried, *recorded, ctx->mark.devblock_left[b] );
                continue;
            }
            pb_device_unblock( &ctx->mark, b );
            pb_log( "[PREBUILD] device %016llx (%u of %u back from the last): kept back after a crash, tried again",
                    (unsigned long long)rec->key, tried, *recorded );
        }
        pb_journal_set( ctx, PB_DEVICE_SLOT, rec->key );
        if (pb_open_device( ctx, rec, &why ))
        {
            /* its objects' crashes are theirs (pb_make_object) */
            pb_journal_set( ctx, PB_DEVICE_SLOT, 0 );
            return d;
        }
        pb_log( "[PREBUILD] device %016llx (%u of %u back from the last) could not be made: %s",
                (unsigned long long)rec->key, tried, *recorded, why );
        pb_close_device( ctx, rec->key );
    }
    return -1;
}

struct pb_open_args
{
    const unsigned *items;
    unsigned count, recorded;
};

/* On the helper: the device, then the samplers and layouts the pipelines
 * name (few, and quick). */
static void pb_helper_open( struct pb_ctx *ctx, void *arg )
{
    struct pb_open_args *a = arg;
    unsigned i;

    ctx->chosen = -1;
    ctx->helper_step = "making the device";
    if ((ctx->chosen = pb_choose_device( ctx, &a->recorded )) < 0) return;
    ctx->helper_step = "making the samplers and layouts";
    for (i = 0; i < a->count; i++)
    {
        const struct pb_rec *rec = &ctx->recs[ctx->jobs[a->items[i]].rec];
        struct nxp_record_info info;
        struct pb_deps deps = {0};
        unsigned d;

        if (nxp_inspect( rec->type, rec->payload, rec->size, &info, pb_collect_dep, &deps ) == NXP_OK)
            for (d = 0; d < deps.count; d++)
                if (deps.type[d] == NXP_REC_SAMPLER || deps.type[d] == NXP_REC_DSL || deps.type[d] == NXP_REC_PLAYOUT)
                    pb_make_object( ctx, deps.type[d], deps.key[d], 0 );
        pb_deps_free( &deps );
    }
    pb_journal_set( ctx, PB_MAIN_SLOT, 0 );
}

static void pb_helper_close( struct pb_ctx *ctx, void *arg )
{
    (void)arg;
    ctx->helper_step = "closing the device";
    pb_close_device( ctx, ctx->recs[ctx->chosen].key );
}

static void pb_helper_main( void *arg )
{
    struct pb_ctx *ctx = arg;

    pb_self = &ctx->helper;
    ctx->helper_call.fn( ctx, ctx->helper_call.arg );
    pb_self = NULL;
    __atomic_store_n( &ctx->helper_call.done, 1, __ATOMIC_RELEASE );
}

/* The device's steps -- vkCreateInstance, vkCreateDevice, the samplers and
 * layouts, vkDestroyDevice and vkDestroyInstance -- on a thread of the
 * prebuild's own, as the pipelines: a crash in the
 * driver there ends that thread (pipeline_prebuild_native_crash) and this
 * one restarts into the game, where on the launcher's own thread it would
 * stop the launcher for good. Longer than three watches (10 s at least) is a
 * hang. Started it could not be, the step runs here, as before. */
static int pb_on_helper( struct pb_ctx *ctx, void (*fn)( struct pb_ctx *ctx, void *arg ), void *arg )
{
    struct pb_worker *h = &ctx->helper;
    unsigned long long from = pb_platform->now_us(), limit = 3ull * pb_watchdog_ms( ctx );
    unsigned long long last_ui = 0;
    unsigned written;
    void *thread;

    if (limit < PB_HELPER_MIN_MS) limit = PB_HELPER_MIN_MS;
    h->ctx = ctx;
    h->index = PB_MAIN_SLOT;
    h->core = ctx->layout.count ? ctx->layout.core[0] : 0;
    h->priority = PREBUILD_PRIORITY;
    ctx->helper_call.fn = fn;
    ctx->helper_call.arg = arg;
    ctx->helper_call.done = 0;
    if (!(thread = pb_platform->thread_start( h->core, h->priority, PREBUILD_STACK, pb_helper_main, ctx )))
    {
        fn( ctx, arg );
        return WAIT_DONE;
    }
    ctx->helper_alive = 1;
    written = &wine_nx_mesa_cache_done ? __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_RELAXED ) : 0;
    for (;;)
    {
        unsigned long long now = pb_platform->now_us();
        unsigned done = &wine_nx_mesa_cache_done ? __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_RELAXED )
                                                 : written;

        /* The close writes Mesa's queue out: on a slow card that is long, not
         * a hang -- the limit counts from the last shader written. Before this change
         * a long write took the device for a hung driver's and kept it back
         * for 3 starts, the screen still while it went on. */
        if (done != written)
        {
            written = done;
            from = now;
        }
        if (ctx->screen && ctx->ui && ctx->ui->progress && now - last_ui >= PB_UI_MS * 1000ull)
        {
            last_ui = now;
            ctx->ui->progress( ctx->ui->user, __atomic_load_n( &ctx->build_done, __ATOMIC_RELAXED ), ctx->cold_total,
                               0, fn == pb_helper_close ? "Starting the game: writing the shaders to the card"
                                                        : "Starting the game: opening the graphics device" );
        }
        if (__atomic_load_n( &ctx->helper_call.done, __ATOMIC_ACQUIRE ))
        {
            if (pb_platform->thread_join( thread, PB_STOP_WAIT_MS )) ctx->helper_alive = 0;
            return WAIT_DONE;
        }
        if (__atomic_load_n( &ctx->crashed, __ATOMIC_ACQUIRE ))
        {
            /* it ends in its parking loop */
            if (pb_platform->thread_join( thread, PB_STOP_WAIT_MS )) ctx->helper_alive = 0;
            return WAIT_RESTART;
        }
        if (now - from >= limit * 1000)
        {
            pb_log( "[PREBUILD] %s tag %s: %s has taken %llu s with no shader written: the driver may hang",
                    ctx->game, ctx->tag_file, ctx->helper_step, limit / 1000 );
            return WAIT_RESTART;
        }
        pb_platform->sleep_ms( PB_TICK_MS );
    }
}

static int pb_build_device( struct pb_ctx *ctx, struct pb_watch *watch, unsigned *items )
{
    struct pb_open_args open = { items, 0, 0 };
    unsigned i, count = 0, pass1 = 0, pass2 = 0;
    int result, device;

    for (i = 0; i < ctx->njobs; i++)
        if (ctx->jobs[i].state == JOB_PENDING) items[count++] = i;
    if (!count) return WAIT_DONE;
    open.count = count;
    ctx->chosen = -1;
    if ((result = pb_on_helper( ctx, pb_helper_open, &open )) != WAIT_DONE) return result;
    if ((device = ctx->chosen) < 0)
    {
        for (i = 0; i < count; i++) ctx->jobs[items[i]].state = ctx->device_later ? JOB_DEVICE_LATER : JOB_DEVICE;
        pb_log( "[PREBUILD] %s tag %s: %u pipelines skipped: %s", ctx->game, ctx->tag_file, count,
                ctx->device_later ? "the device is kept back after a crash; they are built when it is tried again" :
                open.recorded ? "no recorded device could be made here" : "no device recorded" );
        return WAIT_DONE;
    }
    pb_log( "[PREBUILD] %s tag %s: device %016llx, %s of %u recorded", ctx->game, ctx->tag_file,
            (unsigned long long)ctx->recs[device].key,
            device == pb_last_device( ctx ) ? "the last" : "an older one", open.recorded );

    /* What Mesa has comes back at once. */
    result = pb_run_phase( ctx, watch, PHASE_PROBE, items, count );
    for (i = 0; i < count; i++)
    {
        ctx->probed += ctx->jobs[items[i]].state != JOB_PENDING;
        ctx->ident_cold += ctx->jobs[items[i]].state == JOB_IDENT;
    }
    if (result == WAIT_DONE)
    {
        /* The cold ones, in the file's order: first what the game stutters
         * without, then the LTO links (DXVK makes them in the background). */
        unsigned *second = items + count;

        for (i = 0; i < count; i++)
        {
            struct pb_job *job = &ctx->jobs[items[i]];

            if (job->state != JOB_COLD) continue;
            if (job->pass == 2) second[pass2++] = items[i];
            else items[pass1++] = items[i];
        }
        memmove( items + pass1, second, pass2 * sizeof(*items) );
        ctx->cold_total += pass1 + pass2;
        result = pb_run_phase( ctx, watch, PHASE_PASS1, items, pass1 );
        if (result == WAIT_DONE) result = pb_run_phase( ctx, watch, PHASE_PASS2, items + pass1, pass2 );
        if (ctx->build_started_us)
        {
            ctx->build_wall_us += pb_platform->now_us() - ctx->build_started_us;
            ctx->build_started_us = 0;
        }
    }
    /* FastLoad back to Normal before the close, which writes Mesa's queue out
     * and may itself crash. */
    pb_boost_end( watch );
    if (result != WAIT_RESTART)
    {
        int closed = pb_on_helper( ctx, pb_helper_close, NULL );

        if (closed != WAIT_DONE) result = WAIT_RESTART;
        else pb_device_unblock( &ctx->mark, pb_device_blocked( &ctx->mark, ctx->recs[device].key ) );
    }
    return result;
}

/* ---- The run ---------------------------------------------------------------------- */

/* The platform's entry, called as its own type. */
static PFN_vkVoidFunction VKAPI_CALL pb_platform_gipa( VkInstance instance, const char *name )
{
    return (PFN_vkVoidFunction)pb_platform->get_instance_proc_addr( (void *)instance, name );
}

static int pb_load( struct pb_ctx *ctx )
{
    const struct nxp_file_header *header;
    struct stat st;
    FILE *file;
    uint64_t tag_hash;
    unsigned i;

    if (stat( ctx->records_path, &st ) || (size_t)st.st_size < NXP_FILE_HEADER_SIZE ||
        (size_t)st.st_size > PB_FILE_LIMIT)
        return 0;
    if (!(ctx->file = malloc( st.st_size )) || !(file = fopen( ctx->records_path, "rb" ))) return 0;
    ctx->file_size = fread( ctx->file, 1, st.st_size, file );
    fclose( file );
    if (ctx->file_size < NXP_FILE_HEADER_SIZE) return 0;
    /* The file's own tag: its name is the tag's, made for a file name. */
    header = (const struct nxp_file_header *)ctx->file;
    tag_hash = header->tag_hash;
    ctx->last_instance = -1;
    ctx->sound = nxp_scan( ctx->file, ctx->file_size, tag_hash, pb_scan_record, ctx, NULL );
    if (!ctx->sound || !pb_index( ctx )) return 0;
    if (!(ctx->jobs = calloc( ctx->nrecs ? ctx->nrecs : 1, sizeof(*ctx->jobs) ))) return 0;
    for (i = 0; i < ctx->nrecs; i++)
    {
        const struct pb_rec *rec = &ctx->recs[i];
        struct nxp_record_info info;
        struct pb_job *job;

        if (rec->type != NXP_REC_GFX && rec->type != NXP_REC_COMPUTE) continue;
        job = &ctx->jobs[ctx->njobs++];
        job->rec = i;
        if (nxp_inspect( rec->type, rec->payload, rec->size, &info, NULL, NULL ) != NXP_OK) info.kind = NXP_PIPE_NONE;
        job->kind = (uint8_t)info.kind;
        job->ident = info.identifier_stages != 0;
        job->pass = info.kind == NXP_PIPE_LINKED_LTO ? 2 : 1;
        if (info.kind == NXP_PIPE_NONE) job->state = JOB_INCOMPLETE;
        else if (info.kind == NXP_PIPE_LINKED_FAST) job->state = JOB_FAST;
    }
    return 1;
}

static int pb_job_done( const struct pb_job *job )
{
    return job->state != JOB_PENDING && job->state != JOB_COLD && job->state != JOB_RETRY &&
           job->state != JOB_DEVICE_LATER;
}

/* The mark moves only over a run of records each done: a B leaves the rest
 * past the first one not built to the next prebuild's probe. */
static void pb_built_up_to( struct pb_ctx *ctx, uint64_t from )
{
    unsigned i, stop = ctx->nrecs;

    for (i = 0; i < ctx->njobs; i++)
    {
        const struct pb_rec *rec = &ctx->recs[ctx->jobs[i].rec];

        if (rec->offset < from) continue;
        if (!pb_job_done( &ctx->jobs[i] ))
        {
            stop = ctx->jobs[i].rec;
            break;
        }
    }
    /* All of it: up to the sound end, not the file's -- the store cuts a torn
     * tail and writes new records from there. */
    pb_mark_place( &ctx->mark, ctx->file, stop < ctx->nrecs ? ctx->recs[stop].offset : ctx->sound,
                   stop ? ctx->recs[stop - 1].offset : 0 );
}

static void pb_free( struct pb_ctx *ctx )
{
    free( ctx->file );
    free( ctx->recs );
    free( ctx->map );
    free( ctx->jobs );
    free( ctx->objs );
    nxp_arena_free( &ctx->main_arena );
}

int pipeline_prebuild_run( const struct nxp_prebuild_ui *ui, const char *game, const char *tag,
                           struct nxp_prebuild_result *result )
{
    static struct pb_ctx context;  /* static: a restart leaves it to workers that may still run */
    struct pb_ctx *ctx = &context;
    struct pb_watch watch = { .boost = BOOST_WAIT, .mem_before = -1, .mem_after = -1 };
    const char *records_dir;
    char dir[512];
    unsigned long long index_size;
    uint64_t from = 0, attempts = 0;
    unsigned *items = NULL, i, folded = 0, pending = 0;
    int outcome = WAIT_DONE, ret = PREBUILD_START;
    long largest = -1;

    memset( result, 0, sizeof(*result) );
    result->cancelled_at = -1;
    result->mem_before_mb = result->mem_after_mb = -1;
    pb_ended_all = 1;
    if (pb_active) return PREBUILD_START;  /* an earlier run left workers behind */
    memset( ctx, 0, sizeof(*ctx) );
    ctx->opt = pb_options;
    ctx->ui = ui;
    ctx->game = game;
    pipeline_prebuild_note_start( game );
    if (!ctx->opt.enabled || !game || !game[0]) return PREBUILD_START;
    records_dir = ctx->opt.records_dir ? ctx->opt.records_dir : NXP_PIPELINES_DIR;
    if (!(ctx->mesa_dir = pb_mesa_dir( &ctx->opt ))) return PREBUILD_START;

    /* Which file: the tag the game starts with, else the newest. */
    snprintf( dir, sizeof(dir), "%s/%s", records_dir, game );
    ctx->tag_file[0] = 0;
    if (tag && tag[0])
    {
        struct stat st;

        nxp_tag_file( ctx->tag_file, tag );
        snprintf( ctx->records_path, sizeof(ctx->records_path), "%s/%s" NXP_FILE_SUFFIX, dir, ctx->tag_file );
        if (stat( ctx->records_path, &st ))
        {
            char newest[NXP_TAG_MAX];

            if (!pb_newest_tag( dir, newest )) return PREBUILD_START;
            pb_log( "[PREBUILD] %s: no records for %s; took %s, its newest", game, ctx->tag_file, newest );
            memcpy( ctx->tag_file, newest, sizeof(newest) );
        }
    }
    else if (!pb_newest_tag( dir, ctx->tag_file )) return PREBUILD_START;
    snprintf( ctx->records_path, sizeof(ctx->records_path), "%s/%s" NXP_FILE_SUFFIX, dir, ctx->tag_file );
    if (!pipeline_prebuild_mark_path( ctx->mark_path, sizeof(ctx->mark_path), ctx->mesa_dir, game, ctx->tag_file ) ||
        !pipeline_prebuild_journal_path( ctx->journal_path, sizeof(ctx->journal_path), ctx->mesa_dir, game,
                                         ctx->tag_file ))
        return PREBUILD_START;

    /* 1. Two stats: built up to the file's end, Mesa's index not smaller --
     * and the file the one the mark was made on (a read of its header and
     * the record before the mark). */
    pb_mark_read( ctx->mark_path, &ctx->mark );
    index_size = pb_index_size( ctx->mesa_dir, 0 );
    {
        struct stat st;

        if (stat( ctx->records_path, &st )) return PREBUILD_START;
        if (ctx->mark.found && !pb_mark_matches( &ctx->mark, ctx->records_path ))
        {
            pb_log( "[PREBUILD] %s tag %s: the record file is not the one the mark was made on (made anew or "
                    "replaced): all of it is probed", game, ctx->tag_file );
            ctx->mark.length = 0;
        }
        if (ctx->mark.found && ctx->mark.length == (uint64_t)st.st_size && index_size >= ctx->mark.mesa_index)
            return PREBUILD_START;
    }
    ctx->cold_mesa = !ctx->mark.found || index_size < ctx->mark.mesa_index || (ctx->mark.length > 0 && !index_size);
    from = ctx->cold_mesa ? 0 : ctx->mark.length;

    ctx->started_us = pb_platform->now_us();
    if (pb_platform->memory( &watch.mem_before, &largest )) watch.mem_before = -1;
    else watch.memory_known = 1;
    watch.largest_before = largest;
    result->mem_before_mb = watch.mem_before;
    if (!pb_load( ctx ))
    {
        pb_log( "[PREBUILD] %s tag %s: the record file could not be read", game, ctx->tag_file );
        pb_free( ctx );
        return PREBUILD_START;
    }
    pb_start_sound( game, ctx->tag_file, ctx->sound );

    /* What an earlier prebuild left: its slots into the black list. */
    {
        char prebuilt[1024];

        snprintf( prebuilt, sizeof(prebuilt), "%s/prebuilt", ctx->mesa_dir );
        mkdir( prebuilt, 0777 );
    }
    pthread_mutex_init( &ctx->journal_lock, NULL );
    if ((ctx->journal = pb_journal_open( ctx->journal_path, 1 )))
    {
        uint64_t foreign;
        unsigned devices;

        folded = pb_journal_fold( ctx->journal, &ctx->mark, &attempts, &devices, &foreign );
        if (foreign)
            pb_log( "[PREBUILD] %s tag %s: the journal on the card is not one a prebuild wrote (%016llx): nothing "
                    "of it taken, written afresh", game, ctx->tag_file, (unsigned long long)foreign );
        if (folded)
            pb_log( "[PREBUILD] %s tag %s: %u pipeline(s) an earlier prebuild stopped at go to the black list",
                    game, ctx->tag_file, folded );
        if (devices)
            pb_log( "[PREBUILD] %s tag %s: the graphics driver crashed while an earlier prebuild made or closed its "
                    "device: kept back for %u starts", game, ctx->tag_file, PREBUILD_DEVICE_SKIPS );
        if (folded || devices) pb_mark_write( ctx->mark_path, &ctx->mark );
        if (attempts >= PREBUILD_ATTEMPTS_MAX)
        {
            pb_log( "[PREBUILD] %s tag %s: %llu earlier prebuilds did not finish; none until the game ends cleanly",
                    game, ctx->tag_file, (unsigned long long)attempts );
            pb_platform->journal_close( ctx->journal, 0 );
            pb_free( ctx );
            return PREBUILD_START;
        }
        {
            uint64_t words[PB_JOURNAL_WORDS] = { 0 };

            memcpy( &words[0], PB_JOURNAL_MAGIC, 8 );
            words[PB_ATTEMPTS_WORD] = attempts + 1;
            pb_platform->journal_write( ctx->journal, 0, words, sizeof(words) );
            pb_journal_flush( ctx );
        }
    }

    for (i = 0; i < ctx->njobs; i++)
    {
        struct pb_job *job = &ctx->jobs[i];
        const struct pb_rec *rec = &ctx->recs[job->rec];

        if (rec->offset < from)
        {
            if (job->state == JOB_PENDING) job->state = JOB_WARM;  /* built before, by the mark */
            continue;
        }
        if (job->state != JOB_PENDING) continue;
        if (pb_blacklisted( &ctx->mark, rec->key )) job->state = JOB_BLACKLIST;
    }
    result->records = ctx->njobs;
    ctx->gipa = pb_platform->get_instance_proc_addr ? pb_platform_gipa : vkGetInstanceProcAddr;
    pthread_mutex_init( &ctx->lock, NULL );
    pthread_cond_init( &ctx->start, NULL );
    nxp_arena_init( &ctx->main_arena, 0 );
    if (pb_platform->read_clocks( watch.clk_before )) memset( watch.clk_before, 0, sizeof(watch.clk_before) );
    watch.model = pb_platform->model();
    if (!pb_platform->perf_config( &watch.perf )) watch.perf_known = 1;
    if (!ctx->opt.boost) watch.boost = BOOST_SWITCH_OFF;
    watch.nak_start = &wine_nx_nak_shaders ? __atomic_load_n( &wine_nx_nak_shaders, __ATOMIC_RELAXED ) : 0;
    watch.puts_start = &wine_nx_mesa_cache_puts ? __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED ) : 0;
    watch.done_start = &wine_nx_mesa_cache_done ? __atomic_load_n( &wine_nx_mesa_cache_done, __ATOMIC_RELAXED ) : 0;
    watch.sd_write_start = &wine_nx_sd_write_ns ? __atomic_load_n( &wine_nx_sd_write_ns, __ATOMIC_RELAXED ) : 0;
    watch.sd_lock_start = &wine_nx_sd_lock_wait_ns ? __atomic_load_n( &wine_nx_sd_lock_wait_ns, __ATOMIC_RELAXED ) : 0;

    pb_active = ctx;
    for (i = 0; i < ctx->njobs; i++) pending += ctx->jobs[i].state == JOB_PENDING;
    if (pending && (!(items = malloc( 2 * ctx->njobs * sizeof(*items) )) || !pb_start_workers( ctx )))
    {
        pb_log( "[PREBUILD] %s tag %s: no worker could start", game, ctx->tag_file );
        outcome = WAIT_CANCELLED;
    }
    if (outcome == WAIT_DONE && pending) outcome = pb_build_device( ctx, &watch, items );
    /* Back to Normal at the end, at B and before a restart. */
    pb_boost_end( &watch );

    if (outcome == WAIT_RESTART)
    {
        /* The driver's locks are in doubt: nothing of Vulkan is touched, the
         * journal keeps the key, the runtime restarts into the game. */
        unsigned crashed_worker;
        unsigned long long now;

        __atomic_store_n( &ctx->restart, 1, __ATOMIC_RELEASE );
        __atomic_store_n( &ctx->stop, 1, __ATOMIC_RELEASE );
        pb_ended_all = pb_stop_workers( ctx, PB_STOP_WAIT_MS ) && !ctx->helper_alive;
        crashed_worker = __atomic_load_n( &ctx->crashed_worker, __ATOMIC_ACQUIRE );
        now = pb_platform->now_us();
        /* Only the one that crashed and those past the watch are blamed; the
         * others were on their pipelines when it happened. */
        for (i = 0; i < ctx->nworkers; i++)
        {
            struct pb_worker *w = &ctx->workers[i];
            uint64_t current = __atomic_load_n( &w->current, __ATOMIC_ACQUIRE );

            if (!current) continue;
            if (crashed_worker == w->index + 1 || pb_past_watch( ctx, w, now ))
                pb_log( "[PREBUILD] %s tag %s: pipeline %016llx on core %u %s; it goes to the black list", game,
                        ctx->tag_file, (unsigned long long)current, w->core,
                        crashed_worker == w->index + 1 ? "stopped" : "hangs" );
            else
            {
                pb_journal_acquit( ctx, w->index );
                pb_log( "[PREBUILD] %s tag %s: pipeline %016llx on core %u was being made when another stopped; it "
                        "is not blamed", game, ctx->tag_file, (unsigned long long)current, w->core );
            }
        }
        if (crashed_worker == PB_MAIN_SLOT + 1 || (ctx->helper_alive && !crashed_worker))
            pb_log( "[PREBUILD] %s tag %s: the graphics driver %s while %s; %s; Autorun starts again straight into "
                    "the game (%s)", game, ctx->tag_file, crashed_worker ? "crashed" : "hangs", ctx->helper_step,
                    ctx->helper_step && strstr( ctx->helper_step, "samplers" )
                        ? "the one being made goes to the black list"
                        : "the device is kept back for " PB_STR( PREBUILD_DEVICE_SKIPS ) " starts",
                    pb_ended_all ? "every worker ended" : "a thread is still in the driver: the process is closed" );
        else
            pb_log( "[PREBUILD] %s tag %s: %s; Autorun starts again straight into the game (%s)", game, ctx->tag_file,
                    __atomic_load_n( &ctx->crashed, __ATOMIC_ACQUIRE ) ? "the graphics driver crashed in a worker"
                                                                        : "the graphics driver hangs in a worker",
                    pb_ended_all ? "every worker ended" : "a worker is still in the driver: the process is closed" );
        /* No worker left to write it: closed, with the keys it holds for the
         * start after this one, and flushed for a console held off before. */
        if (pb_ended_all && ctx->journal)
        {
            pthread_mutex_lock( &ctx->journal_lock );
            pb_journal_flush( ctx );
            pb_platform->journal_close( ctx->journal, 0 );
            ctx->journal = NULL;
            pthread_mutex_unlock( &ctx->journal_lock );
        }
        result->built = __atomic_load_n( &ctx->build_done, __ATOMIC_RELAXED );
        result->cancelled_at = (int)result->built;
        return PREBUILD_RESTART;  /* ctx stays: a worker may still use it */
    }
    for (i = 0; i < ctx->nworkers; i++) ctx->workers[i].cpu_us = pb_platform->thread_cpu_us( ctx->workers[i].thread );
    pb_ended_all = pb_stop_workers( ctx, 5000 );
    pb_active = NULL;

    /* The counts and the mark. */
    for (i = 0; i < ctx->njobs; i++)
    {
        const struct pb_job *job = &ctx->jobs[i];

        if (ctx->recs[job->rec].offset < from) continue;
        switch (job->state)
        {
        case JOB_WARM: result->warm++; break;
        case JOB_BUILT: result->built++; break;
        case JOB_FAILED: case JOB_RETRY: result->failed++; break;
        case JOB_INCOMPLETE: result->skipped_incomplete++; break;
        case JOB_BLACKLIST: result->skipped_blacklist++; break;
        case JOB_DEVICE: case JOB_DEVICE_LATER: result->skipped_device++; break;
        }
    }
    result->probe_ms = (unsigned)(ctx->probe_us / 1000);
    result->build_ms = (unsigned)(ctx->build_wall_us / 1000);
    result->boost = watch.boost == BOOST_ON || watch.boost == BOOST_UNDONE;
    if (outcome == WAIT_CANCELLED) result->cancelled_at = (int)__atomic_load_n( &ctx->build_done, __ATOMIC_RELAXED );
    pb_built_up_to( ctx, from );
    ctx->mark.mesa_index = pb_index_size( ctx->mesa_dir, 0 );
    ctx->mark.built = (uint64_t)time( NULL );
    if (!pb_mark_write( ctx->mark_path, &ctx->mark ))
        pb_log( "[PREBUILD] %s tag %s: the mark %s could not be written", game, ctx->tag_file, ctx->mark_path );
    if (ctx->journal) pb_platform->journal_close( ctx->journal, 1 );
    ctx->journal = NULL;

    if (pb_platform->memory( &watch.mem_after, &largest )) watch.mem_after = -1;
    watch.largest_after = largest;
    result->mem_after_mb = watch.mem_after;
    pb_log( "[PREBUILD] %s tag %s: %u records, warm %u (probe %u ms), built %u in %.1f s on %u threads (boost "
            "FastLoad %s), by identifier %u (built with their code), skipped %u (blacklist %u, incomplete %u, "
            "device %u), failed %u, cancelled at %s, memory before/after %ld/%ld MB", game, ctx->tag_file,
            result->records, result->warm, result->probe_ms, result->built, result->build_ms / 1000.0, ctx->nworkers,
            result->boost ? "on" : "off", ctx->ident_cold,
            result->skipped_blacklist + result->skipped_incomplete + result->skipped_device, result->skipped_blacklist,
            result->skipped_incomplete, result->skipped_device, result->failed,
            result->cancelled_at < 0 ? "-" : (snprintf( dir, sizeof(dir), "%d/%u", result->cancelled_at,
                                                       ctx->cold_total ), dir),
            watch.mem_before, watch.mem_after );
    if (ctx->cold_total) pb_cores_line( ctx, &watch, 1 );
    if (watch.memory_known && watch.mem_after >= 0 &&
        (watch.mem_before - watch.mem_after >= PREBUILD_MEMORY_DROP_MB ||
         (watch.largest_before >= 0 && watch.largest_after >= 0 &&
          watch.largest_before - watch.largest_after >= PREBUILD_MEMORY_DROP_MB)))
        pb_log( "[PREBUILD] memory after the prebuild: %ld MB free (%ld before), largest piece %ld MB (%ld before) -- "
                "the prebuild left it smaller", watch.mem_after, watch.mem_before, watch.largest_after,
                watch.largest_before );
    free( items );
    pb_free( ctx );
    pthread_mutex_destroy( &ctx->lock );
    pthread_cond_destroy( &ctx->start );
    pthread_mutex_destroy( &ctx->journal_lock );
    return ret;
}

int pipeline_prebuild_threads_ended( void )
{
    return pb_ended_all;
}

/* ---- The crash hooks ------------------------------------------------------------------ */

int pipeline_prebuild_native_crash( void )
{
    struct pb_worker *w = pb_self;
    struct pb_ctx *ctx = pb_active;
    unsigned none = 0;

    if (!w || !ctx || w->ctx != ctx) return 0;
    __atomic_compare_exchange_n( &ctx->crashed_worker, &none, w->index + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE );
    /* crashed before stop: a worker the stop lets go reads crashed next and
     * leaves Vulkan alone (pb_worker_main). */
    __atomic_store_n( &ctx->crashed, 1, __ATOMIC_RELEASE );
    __atomic_store_n( &ctx->stop, 1, __ATOMIC_RELEASE );
    return 1;
}

void pipeline_prebuild_crash_park( void )
{
    if (!pb_self) return;
    pb_platform->thread_exit_self();
}

/* ---- The game's clean exit ---------------------------------------------------------------- */

void pipeline_prebuild_mark_clean_exit( const char *game, const char *tag )
{
    char tag_file[NXP_TAG_MAX], records[1024], mark_path[1024], journal_path[1024];
    const char *records_dir = pb_options.records_dir ? pb_options.records_dir : NXP_PIPELINES_DIR;
    const char *mesa = pb_mesa_dir( &pb_options );
    const char *why = NULL;
    struct pb_mark mark;
    struct stat st;
    uint64_t attempts = 0, start_size = 0, index;
    unsigned folded = 0, devices = 0;
    int known;
    void *journal;

    if (!game || !game[0] || !tag || !tag[0] || !mesa) return;
    nxp_tag_file( tag_file, tag );
    snprintf( records, sizeof(records), "%s/%s/%s" NXP_FILE_SUFFIX, records_dir, game, tag_file );
    known = pb_start_size( game, tag_file, &start_size );
    pb_start.known = 0;   /* the next start notes its own */
    if (stat( records, &st ) ||
        !pipeline_prebuild_mark_path( mark_path, sizeof(mark_path), mesa, game, tag_file ) ||
        !pipeline_prebuild_journal_path( journal_path, sizeof(journal_path), mesa, game, tag_file ))
        return;
    pb_mark_read( mark_path, &mark );
    if ((journal = pb_journal_open( journal_path, 0 )))
    {
        uint64_t foreign;

        folded = pb_journal_fold( journal, &mark, &attempts, &devices, &foreign );
        folded += devices;
        pb_platform->journal_close( journal, 1 );
        if (foreign)
            pb_log( "[PREBUILD] %s tag %s: the journal on the card is not one a prebuild wrote (%016llx): nothing "
                    "of it taken, removed", game, tag_file, (unsigned long long)foreign );
    }
    /* Everything the game wrote this run is in Mesa's cache now; what was in
     * the file before only when the mark covered it all at the start -- a B,
     * a prebuild that stopped or none at all leaves the rest to the next
     * prebuild's probe. */
    index = pb_index_size( mesa, 0 );
    if (!known) why = "Autorun did not see the record file when the game started";
    else if (start_size > NXP_FILE_HEADER_SIZE)
    {
        if (!mark.found) why = "nothing of it was marked built when the game started";
        else if (mark.length < start_size) why = "the prebuild had not built all of it when the game started";
        else if (!pb_mark_matches( &mark, records )) why = "the record file is not the one the mark was made on";
        else if (index < mark.mesa_index) why = "Mesa's cache was made anew";
    }
    if (!why && !(start_size > NXP_FILE_HEADER_SIZE ? pb_mark_walk( &mark, records, mark.length,
                                                                    mark.tail_offset ? mark.tail_seq + 1 : 0 )
                                                      : pb_mark_walk( &mark, records, NXP_FILE_HEADER_SIZE, 0 )))
        why = "the record file could not be read";
    if (why)
    {
        if (folded) pb_mark_write( mark_path, &mark );
        pb_log( "[PREBUILD] %s tag %s: the game ended cleanly, the mark stays at %llu of %llu bytes: %s%s", game,
                tag_file, (unsigned long long)(mark.found ? mark.length : 0), (unsigned long long)st.st_size, why,
                folded ? "; what a prebuild stopped at went to the black list" : "" );
        return;
    }
    mark.found = 1;
    mark.mesa_index = index;
    mark.built = (uint64_t)time( NULL );
    if (pb_mark_write( mark_path, &mark ))
        pb_log( "[PREBUILD] %s tag %s: the game ended cleanly and Mesa wrote its queue out, so its %llu KB of records "
                "are built%s", game, tag_file, (unsigned long long)mark.length >> 10,
                folded ? "; what a prebuild stopped at went to the black list" : "" );
}
