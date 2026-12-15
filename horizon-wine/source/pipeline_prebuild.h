/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The shader prebuild: the launcher's part of the recorded pipelines
 * (dlls/win32u/nx_pipeline.h).
 *
 * After a game is picked and before it starts, the pipelines the game made in
 * earlier runs (the .nxpipe file the recorder in win32u wrote) are made again
 * with the same NVK, on a device with the same extensions and features, so
 * Mesa's disk cache has them before the game asks: after a Mesa update, a
 * fresh switch/wine, a crash or HOME, the game starts warm. Three steps:
 *   1. two stats: the mark in Mesa's folder says up to where the file was
 *      built and how big Mesa's index was then; neither moved -> nothing to do;
 *   2. the records past the mark (or all, when Mesa's index shrank or the mark
 *      is gone) are tried with FAIL_ON_PIPELINE_COMPILE_REQUIRED: what Mesa
 *      has comes back at once, the rest is cold;
 *   3. the cold ones are built on 3 workers pinned to cores 0-2 at priority 59
 *      (and a 4th on core 3 at 63), first what the game stutters without --
 *      whole pipelines, GPL libraries and compute -- then the LTO-linked ones.
 *
 * pipeline_prebuild_run (nx_pipeline.h) is the entry; what is here besides is
 * for the runtime (switches, the crash trap, the clean exit's mark) and for the
 * host tests (the platform's calls can be replaced). */
#ifndef WINE_NX_PIPELINE_PREBUILD_H
#define WINE_NX_PIPELINE_PREBUILD_H

#include <stddef.h>
#include <stdint.h>

#include "../../dlls/win32u/nx_pipeline.h"

/* The switches beside nx_pipeline.h's, in config/settings.json. */
#define PREBUILD_SWITCH_CORE3     "prebuild-core3"      /* a 4th worker on core 3 at 63 */
#define PREBUILD_SWITCH_THREADS   "prebuild-threads"    /* 1-4 workers, for A/B runs */
#define PREBUILD_SWITCH_CRASH_AT  "prebuild-crash-at"   /* test builds: the Nth build faults */

#define PREBUILD_THREADS_DEFAULT  3
#define PREBUILD_THREADS_MAX      4
#define PREBUILD_PRIORITY         59   /* Mesosphere rotates 59 on cores 0-2 every 10 ms */
#define PREBUILD_PRIORITY_CORE3   63   /* and 63 on core 3: below every system thread there */
#define PREBUILD_STACK            (8u << 20)  /* as Mesa's own threads: the compiler recurses deep */
/* A pipeline this long is taken for a hung driver. */
#define PREBUILD_WATCHDOG_MS      20000
/* Back pressure on Mesa's disk$ queue: past either, the
 * workers wait until it is half as long. */
#define PREBUILD_QUEUE_JOBS       256
#define PREBUILD_QUEUE_BYTES      (16u << 20)
/* Mesa's writers wrote nothing for that long while the queue was past the
 * limit: the card or they are stuck; the prebuild stops. */
#define PREBUILD_QUEUE_STALL_MS   3000
/* FastLoad's clock (switchbrew); the boost is asked for only below it. */
#define PREBUILD_BOOST_MHZ        1785
#define PREBUILD_BOOST_AFTER_MS   2000
#define PREBUILD_BOOST_CHECK_MS   1000
/* Fewer cold ones than this are built without the screen. */
#define PREBUILD_SCREEN_MIN       8
/* Earlier prebuilds of a file that did not finish: past this many it is left
 * alone until the game has run to its end once (the journal goes then). */
#define PREBUILD_ATTEMPTS_MAX     3
/* A device the driver crashed on while it was made or closed is not made for
 * this many starts, then tried again (a pipeline goes to the black list for
 * good; a device is every pipeline's). */
#define PREBUILD_DEVICE_SKIPS     3
/* Memory the prebuild may leave behind before a line says so. */
#define PREBUILD_MEMORY_DROP_MB   16

/* What pipeline_prebuild_run returns. */
enum
{
    PREBUILD_START = 0,      /* start the game: built, warm, nothing recorded, off, or B */
    PREBUILD_RESTART = 1,    /* a worker crashed or hung in the driver: restart straight into the game */
};

struct pipeline_prebuild_options
{
    int      enabled;         /* pipeline-prebuild */
    int      boost;           /* prebuild-cpu-boost */
    int      core3;           /* prebuild-core3 */
    int      threads;         /* prebuild-threads, 0 = not set */
    unsigned crash_at;        /* prebuild-crash-at, 0 = off */
    unsigned watchdog_ms;     /* 0 = PREBUILD_WATCHDOG_MS */
    const char *records_dir;  /* NULL = NXP_PIPELINES_DIR */
    const char *mesa_dir;     /* NULL = getenv( "MESA_SHADER_CACHE_DIR" ) */
};

/* Taken by the next pipeline_prebuild_run; the runtime calls it once at start. */
void pipeline_prebuild_configure( const struct pipeline_prebuild_options *options );

/* How the workers are laid out for options (no platform call): count, and for
 * each its core and priority. Returns the count; a threads value outside 1-4
 * gives the default and sets *clamped. */
struct prebuild_layout
{
    unsigned count;
    unsigned core[PREBUILD_THREADS_MAX];
    int      priority[PREBUILD_THREADS_MAX];
    int      clamped;
};
unsigned pipeline_prebuild_layout( const struct pipeline_prebuild_options *options, struct prebuild_layout *layout );

/* After PREBUILD_RESTART: whether every worker ended (the crashed one ends in
 * its parking loop). Only then may the process go back to the loader, which
 * maps the next program over this one's code; a worker stuck in the driver
 * leaves the process to be closed. */
int pipeline_prebuild_threads_ended( void );

/* wine_nx_native_crash, on the faulting thread: 1 when it is a prebuild
 * worker, which is then noted -- atomics only, no lock, no heap. */
int pipeline_prebuild_native_crash( void );
/* wine_nx_crash_park, from the faulting thread's parking loop: a prebuild
 * worker ends there (the launcher's thread restarts the process). */
void pipeline_prebuild_crash_park( void );

/* The launcher picked game: the sizes of its record files now, for the clean
 * exit (pipeline_prebuild_run notes them too; the runtime calls this when the
 * game has no records yet and so no prebuild). */
void pipeline_prebuild_note_start( const char *game );
/* The same unless this start of game was noted already (by the launcher's
 * prebuild, which knows a torn tail): the runtime calls it as it sets the
 * recorder's tag, so a game started without the launcher -- from HOME's
 * restart, run-next.txt, a restart into the game, the prebuild off -- has
 * its records marked at the clean exit too. */
void pipeline_prebuild_note_start_once( const char *game );

/* The game ended by itself and Mesa wrote out its queue: what the game wrote
 * to the record file this run is in Mesa's cache. When the mark covered the
 * whole file at the start (pipeline_prebuild_note_start) and the file is the
 * one it was made on, the mark moves over the records written since, to the
 * sound end; else it stays and the next prebuild probes the rest. What a
 * crashed prebuild left in the journal goes into the black list. */
void pipeline_prebuild_mark_clean_exit( const char *game, const char *tag );

/* Whether the code the program ended with (NtTerminateProcess) is an
 * exception's: Wine ends a process on an unhandled exception with its code,
 * an NTSTATUS of severity error or warning -- 0xc0000005, 0xc0000409,
 * MSVC's C++ 0xe06d7363, 0x80000003. Such an end is no clean exit: the
 * journal and the guard of unfinished prebuilds stay. A small negative
 * return of main (-1 down to -65536) is the game's own code. */
static inline int pipeline_prebuild_exit_by_exception( unsigned int code )
{
    return code >= 0x80000000u && code < 0xffff0000u;
}

/* ---- The platform (replaced by the host tests) ---------------------------- */

struct prebuild_platform
{
    /* Starts fn( arg ) on core at priority with a stack of stack bytes; NULL
     * when it could not. The core-3 one goes past the runtime's wrapper,
     * which takes core 3 away from everyone (thread_profile.c). */
    void *(*thread_start)( unsigned core, int priority, size_t stack, void (*fn)( void * ), void *arg );
    /* Waits up to timeout_ms for it to end; 1 = ended (and closed). */
    int  (*thread_join)( void *thread, unsigned timeout_ms );
    unsigned long long (*thread_cpu_us)( void *thread );
    /* Ends the calling thread (the crashed worker); does not return. */
    void (*thread_exit_self)( void );
    unsigned long long (*now_us)( void );
    void (*sleep_ms)( unsigned ms );
    /* CPU, GPU, memory clocks in MHz; 0 = read. */
    int  (*read_clocks)( unsigned mhz[3] );
    int  (*perf_config)( unsigned *config );       /* 0 = read */
    int  (*set_boost)( int fast_load );           /* 0 = done */
    int  (*in_focus)( void );                     /* 0 while HOME has the screen */
    const char *(*model)( void );                 /* "Mariko(Iowa)", "Erista(Nx)", "unknown" */
    /* Free memory and the largest piece, MB; 0 = known. */
    int  (*memory)( long *free_mb, long *largest_mb );
    /* The journal: a small file written past every buffer of this process,
     * so a write is on its way to the card when the call returns. open makes
     * it empty when create is set, else NULL when missing; close removes it
     * when remove_it is set. set_size grows it, and what it grows by holds
     * whatever the card had there: Horizon's FAT does not clear a file's new
     * clusters, the prebuild writes them (pb_journal_open). The host's does
     * the same with a log line's bytes. size/set_size/read/write: 0 = done. */
    void *(*journal_open)( const char *path, int create );
    int  (*journal_size)( void *journal, uint64_t *size );
    int  (*journal_set_size)( void *journal, uint64_t size );
    int  (*journal_read)( void *journal, uint64_t offset, void *data, size_t size );
    int  (*journal_write)( void *journal, uint64_t offset, const void *data, size_t size );
    /* What was written, out of the file system's cache onto the card: what
     * a console that froze and was held off keeps. 0 = done; NULL = none. */
    int  (*journal_flush)( void *journal );
    void (*journal_close)( void *journal, int remove_it );
    /* prebuild-crash-at: fault here, as a driver bug would. */
    void (*crash)( void );
    /* Vulkan's entry; NULL = the linked vkGetInstanceProcAddr. */
    void *(*get_instance_proc_addr)( void *instance, const char *name );
};

/* NULL puts the built-in one back. */
void pipeline_prebuild_set_platform( const struct prebuild_platform *platform );
const struct prebuild_platform *pipeline_prebuild_default_platform( void );

/* The files, for the runtime and the tests (out of PATH_MAX-sized buffers).
 * mark: <mesa>/prebuilt/<game>@<tag>.txt; journal: the same with .journal. */
int pipeline_prebuild_mark_path( char *out, size_t size, const char *mesa_dir, const char *game,
                                 const char *tag_file );
int pipeline_prebuild_journal_path( char *out, size_t size, const char *mesa_dir, const char *game,
                                    const char *tag_file );

#endif /* WINE_NX_PIPELINE_PREBUILD_H */
