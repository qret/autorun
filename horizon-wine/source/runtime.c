#include <switch.h>

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include "native_heap.h"
/* [WAIT] lines in a stall (dlls/ntdll/unix/horizon.c). */
extern void horizon_server_log_waiters( void (*out)( const char *line ) ) __attribute__((weak));
void wine_nx_runtime_trace( const char *msg );
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#include "wine/server.h"
#include "unix_private.h"
#include "horizon_private.h"
#include "horizon_runtime_paths.h"
#include "horizon_cdrom.h"
#include "horizon_fork_dlls.h"
#include "bink_setup.h"
#include "launcher.h"
#include "low_window.h"
#include "autorun_install.h"
#include "forwarder.h"
#include "forwarder_launch.h"
#include "launcher_catalog.h"
#include "launcher_list.h"
#include "launcher_settings.h"
#include "windows_locale.h"
#include "gears_startup.h"
#include "fallout_startup.h"
#include "game_settings.h"
#include "ground_zeroes_startup.h"
#include "gtaiv_startup.h"
#include "games/kingdom_hearts.h"
#include "games/tomb_raider.h"
#include "games/left4dead.h"
#include "games/generals.h"
#include "games/deus_ex_hr.h"
#include "games/mewgenics.h"
#include "games/gog_script.h"
#include "games/unreal.h"
#include "first_run.h"
#include "low_memory.h"
#include "dxvk_shader_defaults.h"
#include "d3d12_mark.h"
#include "launcher_pe.h"
#include "horizon_registry_fill.h"
#include "horizon_exit_notes.h"
#include "games/ff7remake.h"
#include "games/re2_config.h"
#include "fex_options.h"
#include "../fex/unixlib.h"
#include "games/profiles.h"
#include "dxvk_options.h"
#include "input_profile.h"
#include "sdl_hints.h"
#include "early_log.h"
#include "config_json.h"
#include "pipeline_prebuild.h"
#include "pointer_cursor.h"
#include "compositor.h"
#include "osk.h"
#include "std_stream_lines.h"
#include "wine_mono.h"
#include "thread_profile.h"
#include "stall_rules.h"
#include "watch_rules.h"
#include "dxvk_releases.h"
#include "pipeline_tag.h"
#include "../../dlls/win32u/nx_pipeline.h"
#include "horizon_dlls.h"
#include "horizon_dll_features.h"
#include "autorun_version.h"
/* After autorun_version.h: Mesa's folder is named after its revision. */
#include "shader_cache.h"
#ifdef WINE_NX_SWAP_POC
#include "swap_file.h"
#include "horizon_swap.h"
static struct swap_file game_swap;
static int game_swap_open;
#endif
#ifdef WINE_NX_FEX
#include "fex_jit.h"
int wine_nx_fex_active;
extern int wine_nx_fex_exception_attach(void);
extern void wine_nx_fex_exception_detach(void);
#endif
#ifdef WINE_NX_MESA_SWITCH
#include "graphics_config.h"
#endif
#ifdef WINE_NX_LSFG
#include "lsfg_config.h"
#endif
#include "home_flush.h"

/* The sampler finds an x86 context through these without Wine's headers. */
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_CPURESERVED] ) == NX_PROF_TEB_CPU_AREA );
C_ASSERT( sizeof(WOW64_CPURESERVED) == NX_PROF_CPU_CONTEXT && TYPE_ALIGNMENT( I386_CONTEXT ) <= NX_PROF_CPU_CONTEXT );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Ebp ) == NX_PROF_I386_EBP );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Esp ) == NX_PROF_I386_ESP );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Eip ) == NX_PROF_I386_EIP );
C_ASSERT( FIELD_OFFSET( WOW64_CPURESERVED, Machine ) == NX_PROF_CPU_MACHINE );
C_ASSERT( IMAGE_FILE_MACHINE_I386 == NX_PROF_MACHINE_I386 );
/* FEX's slots, counted down from the last (thread_profile.h). */
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_MAX_NUMBER - 3] ) == NX_PROF_TEB_FEX_THREAD );
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_MAX_NUMBER - 2] ) == NX_PROF_TEB_FEX_CONTROL );
/* FEX-2611's CHPEv2 area, InSimulation its first byte. */
C_ASSERT( FIELD_OFFSET( TEB, ChpeV2CpuAreaInfo ) == NX_PROF_TEB_CHPE );
C_ASSERT( FIELD_OFFSET( CHPE_V2_CPU_AREA_INFO, InSimulation ) == 0 );

u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 256 * 1024 * 1024;
unsigned char __attribute__((aligned(16))) __nx_exception_stack[0x10000];
uint64_t __nx_exception_stack_size = sizeof(__nx_exception_stack);
/* Run __libnx_exception_handler even when hbloader/Atmosphere has attached
 * as the debugger (which is always the case for NRO launches). Without this,
 * libnx's exception.s short-circuits to abort before calling our handler. */
u32 __nx_exception_ignoredebug = 1;

#define WINE_ROOT "sdmc:/switch/wine"
#define WINE_DRIVE_C WINE_ROOT "/drive_c"
#define WINE_SYSTEM_DIR WINE_NX_RUNTIME_SYSTEM32
/* The profile shell32 resolves: it ignores %USERPROFILE% and builds every
 * CSIDL_Type_User folder as ProfilesDirectory + GetUserNameW(), which this
 * Wine answers "steamuser" (dlls/advapi32/advapi.c). A profile under any
 * other name leaves SHGetFolderPath failing the folder-exists check, and a
 * game that does not test the result builds its path from an empty string. */
#define WINE_USER_DIR WINE_DRIVE_C "/users/steamuser"
#define RUNTIME_DIR WINE_ROOT
/* Every log the runtime writes, and the program's standard handles. */
#define RUNTIME_LOGS RUNTIME_DIR "/logs"
/* Everything a person sets, in one place. */
#define CONFIG_DIR  RUNTIME_DIR "/config"
#define CONFIG_FILE CONFIG_DIR "/settings.json"
#define DEFAULT_TARGET WINE_DRIVE_C "/curl/curl.exe"
#ifdef WINE_NX_SWAP_POC
#define WINE_NX_RUNTIME_BUILD "nx-amd64-fex-2640"
#elif defined(WINE_NX_FEX)
#define WINE_NX_RUNTIME_BUILD "nx-amd64-fex-2640"
#elif defined(WINE_NX_AMD64)
#define WINE_NX_RUNTIME_BUILD "nx-amd64-box64-3"
#elif defined(WINE_NX_BOX64_DYNAREC)
#define WINE_NX_RUNTIME_BUILD "nx-wow64-dynarec-258"
#else
#define WINE_NX_RUNTIME_BUILD "nx-wow64-console-11"
#endif
#define MAX_RUNTIME_MODULES 64
#define MAX_IMPORT_DEPTH 16

extern void wine_nx_runtime_platform_init(void);
extern void wine_nx_runtime_network_init(void);
extern void wine_nx_runtime_network_fast( int fast );
extern void wine_nx_runtime_environment_init(void);
extern NTSTATUS wine_nx_loader_bootstrap( const UNICODE_STRING *main_nt_name );
extern NTSTATUS wine_nx_loader_fixup_main_imports(void);
extern NTSTATUS wine_nx_loader_attach_main(void);
extern const char *wine_nx_loader_last_import_dll(void);
extern NTSTATUS wine_nx_loader_last_import_status(void);
extern const char *wine_nx_loader_last_open_path(void);
extern NTSTATUS wine_nx_loader_last_open_status(void);
extern const char *wine_nx_loader_last_export_diag(void);
extern int wine_nx_sd_cache_install(void);
extern int wine_nx_lazy_file_views;  /* dlls/ntdll/unix/horizon.c */
/* File pages (dlls/ntdll/unix/horizon.c, horizon_file_pages.h): memory a game
 * read from its files and left unchanged, given up under memory pressure and
 * read again from the card when touched. On for every game unless file-pages=0
 * in its settings or no-file-pages.txt in its folder. */
extern int wine_nx_file_pages_verify;
extern int horizon_file_pages_configure( int on );
extern int horizon_file_pages_report( char *line, size_t size );
extern int horizon_file_pages_crash_line( char *line, size_t size );
static int runtime_file_pages = 1;
/* Compressed memory (dlls/ntdll/unix/horizon.c, horizon_cmem.h): memory a game
 * has not touched for a while, compressed when memory is about to run short
 * and unpacked when touched; nothing above the mark. On for every game unless
 * compress-memory=0 in its settings or no-compress-memory.txt in its folder. */
extern int horizon_cmem_configure( int on, char *line, size_t size );
extern int wine_nx_cmem_no_shift;
extern int wine_nx_cmem_no_windows;
extern int wine_nx_page_out_no_retry;
extern int horizon_cmem_report( char *line, size_t size );
extern int horizon_cmem_crash_line( char *line, size_t size );
static int runtime_compress_memory = 1;
/* Wine's heap debug flags (dlls/ntdll/heap.c, heap_set_debug_flags), as a
 * debugger would have them (unix/env.c, init_peb). What they do there
 * a tail added to every block and a used block
 * filled with 0xbaadf00d, 32-48 bytes more a block; a freed block filled with
 * 0xfeeefeee and held back for the next 1024 frees (pending_free), every free
 * under the heap's lock. Nothing is checked at a free: that wants 0x80 or
 * HeapValidate. A read after free shows as 0xfeeefeee, a block used after
 * its free is not handed out again meanwhile -- with them Mewgenics stopped
 * failing. Off unless heap-check.txt is in the game's folder;
 * slower. 64-bit games: WoW64's PEB is filled elsewhere. */
static int runtime_heap_check;   /* the NtGlobalFlag heap bits to set, 0 for none */
#define RUNTIME_HEAP_CHECK_DEFAULT \
    (FLG_HEAP_ENABLE_TAIL_CHECK | FLG_HEAP_ENABLE_FREE_CHECK | FLG_HEAP_VALIDATE_PARAMETERS)
/* What compression needed in the game's last run, kept for the next
 * (horizon_cmem_learn): beside its settings, <exe>.wine-nx-memory.txt (or in
 * program-settings for a game on a USB drive), Autorun's file and not the
 * game's. A file of its own and not a key of the settings: it is written as
 * the game runs, every time the need grows, and a run that ends badly then
 * spoils nothing the player chose, nor races the launcher saving them. */
extern void horizon_cmem_learn( unsigned long long need_mb, unsigned int saved_pct );
extern int horizon_cmem_memory( unsigned long long *need_mb, unsigned int *saved_pct );
static char runtime_cmem_memory_path[540];
static unsigned long long runtime_cmem_need_kept;

extern void wine_nx_sd_cache_flush(void);
extern void wine_nx_sd_cache_tick(void);
extern int wine_nx_sd_cache_shader_folder( const char *folder );
extern unsigned int wine_nx_sd_shader_calls, wine_nx_sd_shader_writes, wine_nx_sd_shader_end_kept;
extern unsigned long long wine_nx_sd_shader_bytes, wine_nx_sd_shader_write_ns;
extern int wine_nx_sd_cache_idle( unsigned int ms );
#ifdef WINE_NX_USB_STORAGE
extern int wine_nx_usb_list( struct wine_nx_launcher_usb_volume *volumes, int max );
#endif

static FILE *log_file;
/* The log on the card: settings.json log, a game's own log= first, off unless
 * set. Off, the lines still go through log_line -- the watches read them, and
 * the early log a game's file would begin with keeps them -- into a stream
 * that keeps nothing, and nothing of the log reaches the card. A crash leaves
 * the launcher its note either way (LAUNCH_NOTE). */
static int runtime_log_on;
static FILE *log_nowhere_file;

static int log_nowhere_write( void *cookie, const char *buffer, _READ_WRITE_BUFSIZE_TYPE size )
{
    return (int)size;
}

static FILE *log_nowhere( void )
{
    if (!log_nowhere_file) log_nowhere_file = funopen( NULL, NULL, log_nowhere_write, NULL, NULL );
    return log_nowhere_file;
}
/* A second copy, kept from the moment a program starts. The next run of the
 * launcher opens autorun_runtime.log afresh and what the program did is gone
 * with it, so a program's own log is a file of its own, which only the next
 * run of that same program writes over. */
static FILE *game_log_file;
/* What is said before it opens, written into it then (early_log.h). */
static struct early_log runtime_early_log;

struct runtime_module
{
    char path[512];
    char dir[512];
    char name[128];
    void *base;
    SIZE_T size;
    IMAGE_NT_HEADERS64 *nt;
    int is_main;
    int resolving_imports;
    int imports_scanned;
};

struct import_stats
{
    unsigned int dlls;
    unsigned int loaded_dlls;
    unsigned int missing_dlls;
    unsigned int imports;
    unsigned int bound;
    unsigned int unresolved;
    unsigned int forwarded;
};

static struct runtime_module modules[MAX_RUNTIME_MODULES];
static unsigned int module_count;

static pthread_t log_main_thread;
static int log_main_thread_set;

/* The text console and the Wine framebuffer both own the default nwindow, so
 * once a GUI app brings up the display driver we hand the screen over to the
 * framebuffer and stop driving the console (logs still go to the file). */
static int wine_nx_console_active = 1;
/* The console is left standing but is not written to. The start-up has a few
 * dozen lines to say and they all went to the screen, so every run began with a
 * terminal filling up -- in front of the launcher, or in front of the game when
 * no launcher was shown. They go to the log alone now. The console speaks for
 * the one line that says which game is starting, and again if the game cannot
 * be started, since then the screen is all there is to say so on. */
static int wine_nx_console_quiet = 1;
static Framebuffer wine_nx_fb;
static int wine_nx_fb_ready;
static pthread_mutex_t wine_nx_fb_mutex = PTHREAD_MUTEX_INITIALIZER;
static void *wine_nx_fb_pending_bits;
static int wine_nx_fb_pending_stride;
static int wine_nx_fb_pending_dirty;
static int wine_nx_fb_lock_depth;
static u64 wine_nx_fb_last_present;
static unsigned int wine_nx_fb_frames; /* frames queued to the display, for [PROGRESS] */

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static char log_file_buffer[64 * 1024];
static int log_flusher_running;

/* When log_mutex's holder took it, for the watch file (watch_rules.h,
 * watch_held_since); who holds it is the mutex's own word. Noted by a line
 * and by the flusher, the two that hold it to write to the card. */
static unsigned int log_mutex_noted_owner;
static u64 log_mutex_noted_tick;

static void log_mutex_note( void )
{
    __atomic_store_n( &log_mutex_noted_tick, armGetSystemTick(), __ATOMIC_RELAXED );
    __atomic_store_n( &log_mutex_noted_owner, (unsigned int)threadGetCurHandle(), __ATOMIC_RELEASE );
}

/* Lines that must reach the SD card even if the process dies right after. */
/* [STALL] and [WAIT] (stall_watch, on a core of its own) and [HMAP] say where
 * threads stand and what the mappings refused: a hang can stop log_flusher
 * too, and an early Mewgenics build left none of them on the card
 * */
static int log_line_is_urgent( const char *line )
{
    return !strncmp( line, "[EXC]", 5 ) || !strncmp( line, "[EXIT]", 6 ) ||
           !strncmp( line, "[FAIL]", 6 ) || !strncmp( line, "[PE32 TEST]", 11 ) ||
           !strncmp( line, "[DIALOG]", 8 ) || !strncmp( line, "[STALL]", 7 ) || !strncmp( line, "[WAIT]", 6 ) ||
           !strncmp( line, "[HMAP]", 6 ) ||
           !strncmp( line, "[LIFECYCLE] final", 17 ) || !strncmp( line, "[LIFECYCLE] verdict", 19 );
}

/* Frame pacing: the longest gap between two frames since the last
 * [PROGRESS] line, and how many gaps were over 33 ms (under 30 frames a
 * second) and over 100 ms (a hitch one sees). Frames a second over 10 s hide
 * a stutter: a player reported Mewgenics' late battles by feel. Marked
 * where a game gives its frame -- OpenGL's swap (winnx_opengl.c) and Vulkan's
 * present (vulkan.c) -- so for every game; races between two presenters only
 * blur a diagnostic. */
static u64 frame_last_tick, frame_gap_max;
static unsigned int frame_slow, frame_hitch;

void wine_nx_frame_mark( void )
{
    u64 now = armGetSystemTick(), last = __atomic_exchange_n( &frame_last_tick, now, __ATOMIC_RELAXED ), gap;

    if (!last || now <= last) return;
    gap = now - last;
    if (gap > __atomic_load_n( &frame_gap_max, __ATOMIC_RELAXED ))
        __atomic_store_n( &frame_gap_max, gap, __ATOMIC_RELAXED );
    if (gap > armNsToTicks( 33333333 )) __atomic_add_fetch( &frame_slow, 1, __ATOMIC_RELAXED );
    if (gap > armNsToTicks( 100000000 )) __atomic_add_fetch( &frame_hitch, 1, __ATOMIC_RELAXED );
}

static void runtime_tick_std_streams(void);
static void runtime_report_interpreter(void);
static void runtime_low_memory_check( void );
static void runtime_low_memory_sample( void );
static void runtime_report_memory( struct mallinfo *heap_out, unsigned long long *free_out );

/* Memory refused -- a commit, a backing, NtAllocateVirtualMemory -- says so in
 * a line of its own (horizon.c, virtual.c), from any thread, under any lock.
 * Seen here with no lock taken, it has the memory lines written at the
 * flusher's next tick, not at the next 10 s report: an early Mewgenics run ran out
 * between two, with 1259 MB free at the last, and left none. */
static int runtime_memory_refused;
static unsigned int runtime_memory_refusals;

static int runtime_line_is_refusal( const char *line )
{
    return !strncmp( line, "[VAFAIL]", 8 ) || !strncmp( line, "[VA] out of address space", 25 ) ||
           !strncmp( line, "[FEXHEAP]", 9 ) ||
           !strncmp( line, "[FEXCODE] refused", 17 ) ||
           (!strncmp( line, "[HMAP]", 6 ) && strstr( line, " failed" ) && strstr( line, "errno=12" ));
}

static void runtime_note_refusal( const char *line )
{
    if (!runtime_line_is_refusal( line )) return;
    __atomic_add_fetch( &runtime_memory_refusals, 1, __ATOMIC_RELAXED );
    __atomic_store_n( &runtime_memory_refused, 1, __ATOMIC_RELEASE );
}

/* log_flusher, every tick: whether memory was refused since the memory lines
 * were last written by it, at most once a second -- a run out of memory
 * refuses many times a second, and each one says so. */
static int runtime_memory_report_due( u64 now )
{
    static u64 last;

    if (last && armTicksToNs( now - last ) < 1000000000ull) return 0;
    if (!__atomic_exchange_n( &runtime_memory_refused, 0, __ATOMIC_ACQUIRE )) return 0;
    last = now;
    return 1;
}

/* Set at startup unless gl-noclean.txt or gl-clean.txt chose: the cache clean
 * of pinned GPU buffers before each submission goes off and on. */
static int clean_alternates;
extern int wine_nx_nouveau_skip_clean __attribute__((weak));

/* A test of the clean libdrm_nouveau does before every GPU submission, ~12% of
 * Direct3D's drawing thread in NFSU2: from a minute in, 30 seconds off, 30
 * seconds on. [PROGRESS] cleans= stops growing while it is off, so one race
 * shows its cost, and whether anything flickers shows whether the GPU needs it. */
static void runtime_alternate_clean(void)
{
    static u64 start;
    static int last = -1;
    u64 now = armGetSystemTick(), seconds;
    int skip;

    if (!clean_alternates) return;
    if (!start) start = now;
    seconds = armTicksToNs( now - start ) / 1000000000ull;
    skip = seconds >= 60 && (seconds / 30) % 2 == 0;
    if (skip == last) return;
    last = skip;
    wine_nx_nouveau_skip_clean = skip;
    if (log_file)
    {
        pthread_mutex_lock( &log_mutex );
        fprintf( log_file, "[CLEAN] %s at %llus\n", skip ? "off" : "on", (unsigned long long)seconds );
        pthread_mutex_unlock( &log_mutex );
    }
}

/* Watches for the program stopping without stopping. It runs on a thread of its
 * own, and touches nothing but the kernel: the flusher below shares its lot with
 * whatever the program is stuck in -- the card, a lock of Wine's -- and a watch
 * kept there would be stuck in the same place and say nothing, which is what a
 * hang looked like until now. */
static void log_line( const char *fmt, ... ) __attribute__((format(printf,1,2)));

/* The program whose settings apply: the one chosen, which is not the one run
 * when an Unreal game's bootstrapper is replaced by the game (games/unreal.h). */
static char runtime_settings_target[512];

static void runtime_cmem_memory_path_for( const char *target )
{
    static const char suffix[] = ".wine-nx.txt";
    char path[sizeof(runtime_cmem_memory_path)];
    size_t length;

    runtime_cmem_memory_path[0] = 0;
    if (runtime_settings_target[0]) target = runtime_settings_target;
    if (target[1] == ':' || !launcher_program_settings_path( RUNTIME_DIR, target, path, sizeof(path) - 8 )) return;
    length = strlen( path );
    if (length < sizeof(suffix) - 1 || strcmp( path + length - (sizeof(suffix) - 1), suffix )) return;
    snprintf( runtime_cmem_memory_path, sizeof(runtime_cmem_memory_path), "%.*s.wine-nx-memory.txt",
              (int)(length - (sizeof(suffix) - 1)), path );
}

/* need_mb=<MB> saved_pct=<%>: read before compression is configured. */
static void runtime_cmem_memory_load( void )
{
    unsigned long long need = 0;
    unsigned int saved = 0;
    FILE *file;

    if (!runtime_cmem_memory_path[0] || !(file = fopen( runtime_cmem_memory_path, "r" ))) return;
    if (fscanf( file, "need_mb=%llu saved_pct=%u", &need, &saved ) == 2 && need && saved <= 100)
    {
        horizon_cmem_learn( need, saved );
        runtime_cmem_need_kept = need;
    }
    fclose( file );
}

/* Every 10 s beside [CMEM]: what this run needed, once it grew by 32 MB. */
static void runtime_cmem_memory_keep( void )
{
    unsigned long long need;
    unsigned int saved;
    FILE *file;

    if (!runtime_cmem_memory_path[0] || !horizon_cmem_memory( &need, &saved ) ||
        need < runtime_cmem_need_kept + 32) return;
    if (!(file = fopen( runtime_cmem_memory_path, "w" ))) return;
    fprintf( file, "need_mb=%llu saved_pct=%u\n", need, saved );
    fclose( file );
    runtime_cmem_need_kept = need;
    wine_nx_sd_cache_flush();
    log_line( "[CMEM] kept for the next run: compression needed %llu MB, saving %u %% of what it compressed (%s)",
              need, saved, runtime_cmem_memory_path );
}

#ifdef WINE_NX_SWAP_POC
static void runtime_report_swap_io(void)
{
    const struct swap_file *file = &game_swap;
    if (!__atomic_load_n( &game_swap_open, __ATOMIC_ACQUIRE )) return;
    log_line( "[SWAP-IO] used_mb=%llu scan_k=%llu scan_ms=%llu no_run=%llu "
              "writes=%llu write_mb=%llu write_ms=%llu max_write_ms=%llu "
              "reads=%llu read_mb=%llu read_ms=%llu max_read_ms=%llu errors=%llu/%llu fs=0x%x",
              (unsigned long long)(__atomic_load_n( &file->used_units, __ATOMIC_RELAXED ) * SWAP_FILE_UNIT) >> 20,
              (unsigned long long)__atomic_load_n( &file->scan_units, __ATOMIC_RELAXED ) >> 10,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->scan_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->no_run, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->writes, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->write_bytes, __ATOMIC_RELAXED ) >> 20,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->write_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->max_write_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->reads, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->read_bytes, __ATOMIC_RELAXED ) >> 20,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->read_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->max_read_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->write_errors, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->read_errors, __ATOMIC_RELAXED ),
              (unsigned int)__atomic_load_n( &file->store.fs_error, __ATOMIC_RELAXED ) );
}
#endif

static volatile int stall_watch_quit;
static int stall_watch_running;
static Thread stall_watch_thread;

/* Flushing each line to the SD card serialized every thread behind the file
 * lock. Buffer instead and flush often enough that a hang loses under 200 ms.
 * The same thread emits idle partial output lines and reports interpreter speed. */
static int log_flusher_quit;
static pthread_t log_flusher_thread;
static int runtime_profile;
/* The heap's 192 MB reserve (native_heap.c), taken again every ten seconds
 * when there is room, verbose log or not; [MEMUSE] says what the last look
 * found. Only the log flusher touches it. */
static struct
{
    size_t held, largest;
    unsigned int given, taken;
} runtime_reserve;
/* The last [MEMUSE]'s free_mb= and largest_free_mb=, for a crash report
 * (wine_nx_native_crash), which must not take the heap's lock to ask again. */
static unsigned int runtime_memuse_free_mb, runtime_memuse_largest_mb;
static int runtime_memuse_seen;

/* Auto sync (launcher_sync_auto_next): the program's settings file, the mark
 * this run started with, and whether this run has written its own. The log
 * flusher looks every five seconds and once more when it ends, so a run that
 * reaches the limit and then hangs or is closed still leaves the mark. */
static char runtime_settings_path[520];
static int runtime_sync_auto, runtime_sync_auto_mark, runtime_sync_auto_written, runtime_sync_auto_unity;
static int runtime_sync_auto_unreal;
/* An Unreal Engine 3 game started so (games/unreal.h, unreal3_engine_game):
 * the folder its packages are cooked into, for the log; empty for none. */
static char runtime_sync_auto_unreal3[160];

static void runtime_sync_auto_check( void )
{
    unsigned int limit_reached, pool_refused;
    struct launcher_kv kv;
    char folder[sizeof(runtime_settings_path)], *slash;
    int next;

    if (!runtime_sync_auto || runtime_sync_auto_written || !runtime_settings_path[0]) return;
    horizon_thread_limit_counts( &limit_reached, &pool_refused );
    next = launcher_sync_auto_next( horizon_fast_sync_enabled, limit_reached, pool_refused );
    if (next == runtime_sync_auto_mark) return;
    runtime_sync_auto_written = 1;
    /* A game on a USB drive keeps its settings in the runtime's folder, made
     * by the launcher only when it saves one. */
    memcpy( folder, runtime_settings_path, sizeof(folder) );
    if ((slash = strrchr( folder, '/' )) && slash > folder)
    {
        *slash = 0;
        mkdir( folder, 0777 );
    }
    if (!launcher_kv_load( &kv, runtime_settings_path ) || !launcher_sync_auto_store( &kv, next ) ||
        !launcher_kv_save( &kv, runtime_settings_path ))
    {
        log_line( "[SYNC] Auto: could not keep %s for the next run in %s", next ? "Horizon" : "Standard",
                  runtime_settings_path );
        return;
    }
    wine_nx_sd_cache_flush();
    if (next)
        log_line( "[SYNC] Auto: Standard reached the thread limit (%u creations refused or waiting); "
                  "the next run uses Horizon", limit_reached );
    else
        log_line( "[SYNC] Auto: the server pool could not start a worker (%u times); "
                  "the next run uses Standard", pool_refused );
}

/* Where log_flusher is and when it last went round, for the watch file
 * (runtime_watch_look): a flusher that stops says in which step. */
static unsigned int log_flusher_handle;
static int log_flusher_phase;
static u64 log_flusher_beat;
static u64 log_flusher_phase_tick;   /* when it went into the step it is in */
static struct watch_flush log_flusher_wait;

static void log_flusher_at( int phase )
{
    u64 now = armGetSystemTick();

    if (!log_flusher_handle) __atomic_store_n( &log_flusher_handle, threadGetCurHandle(), __ATOMIC_RELAXED );
    /* Asleep: the pass before is done. */
    if (phase == WATCH_PHASE_ASLEEP) __atomic_store_n( &log_flusher_beat, now, __ATOMIC_RELAXED );
    __atomic_store_n( &log_flusher_phase_tick, now, __ATOMIC_RELAXED );
    __atomic_store_n( &log_flusher_phase, phase, __ATOMIC_RELAXED );
}

/* The flusher's hold on log_mutex, within 50 ms as a line's
 * (log_lock_bounded): it writes to the card under it, and when a holder does
 * not come back -- another thread's urgent line in a write that does not
 * return -- waiting for good would stop the flusher's other work too, the SD
 * cache's held writes among them. A pass without it flushes nothing and is
 * counted (watch_flush_result), not taken for a dropped line; the watch file
 * says when it has gone on for over 5 s. */
static int log_flusher_lock( void )
{
    int i, taken = 0;

    for (i = 0; i < 50 && !taken; i++)
    {
        if (!pthread_mutex_trylock( &log_mutex )) taken = 1;
        else svcSleepThread( 1000000LL );
    }
    watch_flush_result( &log_flusher_wait, taken, armGetSystemTick() );
    if (taken) log_mutex_note();
    return taken;
}

static void *log_flusher( void *arg )
{
    unsigned int ticks = 0;

    (void)arg;
    wine_nx_thread_name_self( "flusher" );
    while (!__atomic_load_n( &log_flusher_quit, __ATOMIC_RELAXED ))
    {
        log_flusher_at( WATCH_PHASE_ASLEEP );
        svcSleepThread( 200000000LL );
        log_flusher_at( WATCH_PHASE_STREAMS );
        runtime_tick_std_streams();
#ifdef WINE_NX_FEX
        {
            extern void wine_nx_fex_window_drain( void );
            wine_nx_fex_window_drain();
        }
#endif
        if (runtime_memory_report_due( armGetSystemTick() ))
        {
            log_flusher_at( WATCH_PHASE_MEMORY );
            log_line( "[MEMSHORT] memory refused (%u lines so far): what holds it now",
                      __atomic_load_n( &runtime_memory_refusals, __ATOMIC_RELAXED ) );
            runtime_report_memory( NULL, NULL );
        }
        /* After the memory lines, so the mark's [LOWMEM] line follows them. */
        runtime_low_memory_check();
        if (++ticks % 25 == 0)
        {
            log_flusher_at( WATCH_PHASE_TEN_S );
            /* Just before [MEMUSE], which comes every other time. */
            if (ticks % 50 == 0)
            {
                runtime_reserve.held = wine_nx_native_ballast_tick( &runtime_reserve.given, &runtime_reserve.taken,
                                                                    &runtime_reserve.largest );
                runtime_low_memory_sample();
            }
            runtime_sync_auto_check();
#ifdef WINE_NX_SWAP_POC
            if (__atomic_load_n( &game_swap_open, __ATOMIC_ACQUIRE ))
            {
                horizon_swap_report();
                runtime_report_swap_io();
            }
            if (runtime_profile) horizon_swap_native_profile();
#endif
            runtime_report_interpreter();
        }
        if (ticks % 5 == 0)
        {
            extern int horizon_registry_flush(void);
            log_flusher_at( WATCH_PHASE_REGISTRY );
            horizon_registry_flush();
        }
        if (ticks % 10 == 0)
        {
            log_flusher_at( WATCH_PHASE_BALANCE );
            wine_nx_thread_balance();
            wine_nx_threads_report_ending();
        }
        runtime_alternate_clean();
        /* The game's own log too: a run that hangs or ends the console loses
         * what is still in its buffer, the last lines before it stopped. */
        log_flusher_at( WATCH_PHASE_LOG_LOCK );
        if (log_flusher_lock())
        {
            log_flusher_at( WATCH_PHASE_LOG_FLUSH );
            fflush( log_file );
            if (game_log_file) fflush( game_log_file );
            pthread_mutex_unlock( &log_mutex );
        }
        /* Writes held back from the card, the log's own among them: they
         * reach it as soon as they did when every write went straight out. */
        log_flusher_at( WATCH_PHASE_SD_FLUSH );
        wine_nx_sd_cache_tick();
    }
    return NULL;
}

/* A running thread keeps its stack, which libnx maps out of the heap, lent to
 * the mapping: the loader then cannot reset the heap and gives up with
 * InvalidMemoryState. Every thread this runtime owns has to end before it does. */
/* Its stack is heap lent to it, like every thread's, so it has to end and be
 * waited for before the loader can take the process back. */
static void stop_stall_watch( void )
{
    if (!stall_watch_running) return;
    stall_watch_running = 0;
    __atomic_store_n( (int *)&stall_watch_quit, 1, __ATOMIC_RELAXED );
    if (R_SUCCEEDED( waitSingle( waiterForThread( &stall_watch_thread ), 3000000000ULL ) ))
        threadClose( &stall_watch_thread );
    else log_line( "[EXIT] the stall watch did not end; its stack stays lent out" );
}

static void stop_crash_watch( void );

static void stop_log_flusher( void )
{
    stop_crash_watch();
    stop_stall_watch();
    if (!log_flusher_running) return;
    __atomic_store_n( &log_flusher_quit, 1, __ATOMIC_RELAXED );
    pthread_join( log_flusher_thread, NULL );
    log_flusher_running = 0;
    runtime_sync_auto_check();
    runtime_low_memory_check();
}

/* Logging must not be able to stop the program. The flusher holds this lock
 * while it writes to the card, and a write that does not come back would
 * otherwise take every thread that logs a line down with it -- which looks
 * exactly like the game hanging. A line that cannot be written is dropped and
 * counted instead. */
static unsigned int log_lines_dropped;

static int log_lock_bounded( void )
{
    int i;

    for (i = 0; i < 50; i++)
    {
        if (!pthread_mutex_trylock( &log_mutex )) return 1;
        svcSleepThread( 1000000LL );
    }
    __atomic_add_fetch( &log_lines_dropped, 1, __ATOMIC_RELAXED );
    return 0;
}

static void log_line( const char *fmt, ... )
{
    /* The software console aborts the process (framebufferBegin →
     * diagAbortWithResult) when driven from any thread but the one that
     * called consoleInit, including exception handlers running on Wine
     * secondary threads.  Off the main thread, log to the file only. */
    int on_main = wine_nx_console_active && !wine_nx_console_quiet &&
                  (!log_main_thread_set || pthread_equal( pthread_self(), log_main_thread ));
    char line[1024];
    va_list args;
    int len;

    va_start( args, fmt );
    len = vsnprintf( line, sizeof(line) - 1, fmt, args );
    va_end( args );
    if (len < 0) return;
    if (len > (int)sizeof(line) - 2) len = sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;

    /* Syscall traces stay in the file: each console update presents a frame. */
    if (on_main && strncmp( line, "[SYSCALL]", 9 )) fputs( line, stdout );

    if (log_file && log_lock_bounded())
    {
        /* One write per line, so concurrent threads never interleave. */
        unsigned int dropped = __atomic_exchange_n( &log_lines_dropped, 0, __ATOMIC_RELAXED );

        log_mutex_note();
        if (dropped) fprintf( log_file, "[LOG] %u lines dropped while the card was busy\n", dropped );
        fwrite( line, 1, len, log_file );
        if (!log_flusher_running || log_line_is_urgent( line )) fflush( log_file );
        if (game_log_file)
        {
            fwrite( line, 1, len, game_log_file );
            if (!log_flusher_running || log_line_is_urgent( line )) fflush( game_log_file );
        }
        else early_log_keep( &runtime_early_log, line, len );
        pthread_mutex_unlock( &log_mutex );
    }
    if (on_main && strncmp( line, "[SYSCALL]", 9 )) consoleUpdate( NULL );
}

/* A program's own log, kept from the moment it is about to start: everything
 * the runtime has said so far, and everything it says from here. The launcher's
 * next run opens autorun_runtime.log afresh, and without this the run that
 * mattered is gone before it can be read off the card. */
extern int wine_nx_runtime_verbose;
static void runtime_watch_open( const char *log_path );

/* The log to the card or nowhere, as the launcher or the game's settings left
 * it. The file it leaves is flushed and kept open: another thread may still
 * flush it, and closing it under that thread would free what it uses. */
static void runtime_log_to_card( int on )
{
    FILE *next;

    if (!log_file || on == (log_file != log_nowhere_file)) return;
    if (on) mkdir( RUNTIME_LOGS, 0777 );
    if (!(next = on ? fopen( RUNTIME_LOGS "/autorun_runtime.log", "w" ) : log_nowhere())) return;
    pthread_mutex_lock( &log_mutex );
    fflush( log_file );
    log_file = next;
    pthread_mutex_unlock( &log_mutex );
}

static void open_game_log( const char *target )
{
    char path[512], name[128];
    const char *base = strrchr( target, '/' );
    size_t i, len;

    runtime_log_to_card( runtime_log_on );
    if (!log_file || !runtime_log_on) return;
    base = base ? base + 1 : target;
    if (!base[0]) return;
    for (i = 0; base[i] && i < sizeof(name) - 1; i++)
    {
        char c = base[i];

        /* A name a card can hold, and one word: "Halo - Combat Evolved" is a
         * folder, but HALO.EXE is what the file is called. */
        name[i] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == '_' ? c : '-';
    }
    name[i] = 0;
    if ((len = strlen( name )) > 4 && !strcasecmp( name + len - 4, ".exe" )) name[len - 4] = 0;
    /* Beside the runtime's own log, named after the program and the diagnostics
     * the run had on, so a verbose or profiled run does not replace the plain
     * one it is being compared with: Sims2EP9.log, Sims2EP9_verbose_profiler.log. */
    snprintf( path, sizeof(path), "%s/%s%s%s.log", RUNTIME_LOGS, name,
              wine_nx_runtime_verbose ? "_verbose" : "", runtime_profile ? "_profiler" : "" );

    pthread_mutex_lock( &log_mutex );
    fflush( log_file );
    game_log_file = fopen( path, "w" );
    /* What was said before this point, so the file stands on its own. */
    early_log_write( &runtime_early_log, game_log_file );
    if (game_log_file) fflush( game_log_file );
    pthread_mutex_unlock( &log_mutex );
    log_line( "[LOG] this run is kept in %s", path );
    runtime_watch_open( path );
}

/* The threads' report, after its first line: where each one stands and,
 * for those waiting on an object, what for and who woke that object last
 * (dlls/ntdll/unix/horizon.c). */
static void stall_dump( void )
{
    wine_nx_threads_report_stalled();
    if (horizon_server_log_waiters) horizon_server_log_waiters( wine_nx_runtime_trace );
}

/* What the program has read, opened and looked up so far: [PROGRESS] reads=,
 * sd_reads=, cache_hits=, sd_stats=, stat_hits= and the USB drive's. Not
 * sd_writes=, which the log alone keeps growing. */
static unsigned int runtime_io_count( void )
{
    extern unsigned int wine_nx_file_reads __attribute__((weak));
    extern unsigned int wine_nx_sd_reads, wine_nx_sd_hits, wine_nx_sd_stats, wine_nx_sd_stat_hits;
    extern unsigned int wine_nx_usb_reads __attribute__((weak));
    extern unsigned int wine_nx_usb_cache_hits __attribute__((weak));

    return (&wine_nx_file_reads ? __atomic_load_n( &wine_nx_file_reads, __ATOMIC_RELAXED ) : 0) +
           __atomic_load_n( &wine_nx_sd_reads, __ATOMIC_RELAXED ) +
           __atomic_load_n( &wine_nx_sd_hits, __ATOMIC_RELAXED ) +
           __atomic_load_n( &wine_nx_sd_stats, __ATOMIC_RELAXED ) +
           __atomic_load_n( &wine_nx_sd_stat_hits, __ATOMIC_RELAXED ) +
           (&wine_nx_usb_reads ? __atomic_load_n( &wine_nx_usb_reads, __ATOMIC_RELAXED ) : 0) +
           (&wine_nx_usb_cache_hits ? __atomic_load_n( &wine_nx_usb_cache_hits, __ATOMIC_RELAXED ) : 0);
}

/* Set by wine_nx_native_crash; the crash watch takes it from there. */
static volatile int runtime_crash_pending;
extern volatile int wine_nx_quit_requested;

/***********************************************************************
 * The watch file
 *
 * <game>.watch.txt beside the game's log (open_game_log), written by the stall
 * watch every five seconds on an FS session of its own (watch_file.c) and
 * never through log_line, newlib's FILE, the SD cache or log_mutex: records
 * that go on past the end of the log mean the console was alive while the
 * log stood still, and say which lock stood (watch_rules.h). Everything here
 * reads words and counters without taking a lock; the report of where the
 * threads stand pauses them only with profile_mutex had within 50 ms
 * (thread_profile.c). On unless no-watch-file.txt is in the game's folder.
 */
extern int wine_nx_watch_file_open( const char *path );
extern int wine_nx_watch_file_write( unsigned int offset, const void *data, unsigned int size );
extern void wine_nx_watch_file_close( void );
extern void wine_nx_sd_cache_holder( unsigned int *word, unsigned int *noted, unsigned long long *noted_tick );
extern const void *wine_nx_sd_cache_lock_word( void );
extern unsigned int horizon_mapping_mutex_word( void );
extern unsigned int horizon_server_objects_mutex_word( void );
extern void horizon_locks_note( void );
extern void __real_virtmemLock( void );

/* The word of the lock a library's lock function takes, from its first two
 * instructions (watch_adrp_add_x0): newlib's heap lock and libnx's
 * virtmemLock are static to their libraries. NULL if the code is not as
 * read from the binary. */
static const unsigned int *runtime_lock_word_of( const void *function )
{
    const unsigned int *code = function;
    unsigned long long word = watch_adrp_add_x0( (uintptr_t)code, code[0], code[1] );

    return word & 3 ? NULL : (const unsigned int *)(uintptr_t)word;
}

/* newlib's heap lock and libnx's virtmemLock, by their words: NULL when the
 * code that takes them could not be read (runtime_lock_word_of). An earlier build hung
 * RE2 on the two, and its watch file could not say so. */
static const unsigned int *runtime_watch_heap_word, *runtime_watch_vm_word;

/* The locks a waiting thread is named by in the watch file's report, as the
 * file opens. */
static void runtime_watch_locks_note( void )
{
    runtime_watch_heap_word = runtime_lock_word_of( (const void *)(uintptr_t)&__malloc_lock );
    runtime_watch_vm_word = runtime_lock_word_of( (const void *)(uintptr_t)&__real_virtmemLock );
    wine_nx_lock_note( &log_mutex.normal, "log" );
    wine_nx_lock_note( wine_nx_sd_cache_lock_word(), "sd" );
    wine_nx_lock_note( runtime_watch_heap_word, "heap" );
    wine_nx_lock_note( runtime_watch_vm_word, "vm" );
    horizon_locks_note();
}

static int runtime_watch_on = 1;
static int runtime_watch_ready;           /* the file is open: the stall watch may write */
static unsigned int runtime_watch_self;   /* the stall watch's handle */
static u64 runtime_watch_start;
static struct watch_state runtime_watch_state;
static struct watch_held runtime_watch_held[WATCH_LOCKS];
static struct watch_sample runtime_watch_sample;
static char runtime_watch_record[WATCH_RECORD_SIZE];
static char runtime_watch_report_text[WATCH_DUMP_SIZE];
static unsigned int runtime_watch_waited[WATCH_LOCKS];   /* each lock's holder when others wait, at this look */
static unsigned int runtime_watch_phase_s;               /* log_flusher in the step it is in, at this look */
static int runtime_watch_standing;                       /* watch_standing at this look */
static int runtime_watch_reported;                       /* the report written at this look */

static void runtime_watch_who( unsigned int handle, char *buf, size_t size )
{
    buf[0] = 0;
    if (!handle) return;
    if (handle == __atomic_load_n( &log_flusher_handle, __ATOMIC_RELAXED )) snprintf( buf, size, "flusher" );
    else if (handle == runtime_watch_self) snprintf( buf, size, "watch" );
    else if (!wine_nx_thread_describe( handle, buf, size )) snprintf( buf, size, "h%#x", handle );
}

static void runtime_watch_lock( unsigned int i, const char *name, unsigned int word, unsigned int noted,
                                unsigned long long noted_tick, u64 now )
{
    struct watch_lock_view *view = &runtime_watch_sample.locks[i];
    int exact;
    u64 since = watch_held_since( &runtime_watch_held[i], word, noted, noted_tick, now, &exact );

    view->name = name;
    runtime_watch_who( watch_mutex_owner( word ), view->who, sizeof(view->who) );
    view->held_s = (unsigned int)(armTicksToNs( now - since ) / 1000000000ull);
    view->exact = exact;
    view->waiters = (word & WATCH_MUTEX_WAITERS) != 0;
    runtime_watch_waited[i] = view->waiters ? watch_mutex_owner( word ) : 0;
}

/* The record's numbers as they stand, at a look of the stall watch. */
static void runtime_watch_take( unsigned int frames, unsigned int noframe_s )
{
    struct watch_sample *s = &runtime_watch_sample;
    unsigned long long noted_tick, waiting;
    unsigned int word, noted;
    u64 now = armGetSystemTick();

    s->t_s = (unsigned int)(armTicksToNs( now - runtime_watch_start ) / 1000000000ull);
    s->frames = frames;
    s->noframe_s = noframe_s;
    s->flusher = log_flusher_running;
    s->flusher_ms = s->flusher ? (unsigned int)(armTicksToNs( now - __atomic_load_n( &log_flusher_beat,
                                                                                    __ATOMIC_RELAXED ) ) / 1000000ull)
                               : 0;
    s->phase = __atomic_load_n( &log_flusher_phase, __ATOMIC_RELAXED );
    runtime_watch_phase_s = s->flusher ? (unsigned int)(armTicksToNs( now - __atomic_load_n( &log_flusher_phase_tick,
                                                                                           __ATOMIC_RELAXED ) ) /
                                                        1000000000ull)
                                       : 0;
    memset( runtime_watch_waited, 0, sizeof(runtime_watch_waited) );
    waiting = __atomic_load_n( &log_flusher_wait.waiting_since, __ATOMIC_RELAXED );
    s->flush_wait_s = waiting && now > waiting ? (unsigned int)(armTicksToNs( now - waiting ) / 1000000000ull) : 0;
    s->flush_skipped = __atomic_load_n( &log_flusher_wait.skipped, __ATOMIC_RELAXED );
    s->dropped = __atomic_load_n( &log_lines_dropped, __ATOMIC_RELAXED );
    runtime_watch_lock( 0, "log", __atomic_load_n( &log_mutex.normal, __ATOMIC_RELAXED ),
                        __atomic_load_n( &log_mutex_noted_owner, __ATOMIC_ACQUIRE ),
                        __atomic_load_n( &log_mutex_noted_tick, __ATOMIC_RELAXED ), now );
    wine_nx_sd_cache_holder( &word, &noted, &noted_tick );
    runtime_watch_lock( 1, "sd", word, noted, noted_tick, now );
    runtime_watch_lock( 2, "map", horizon_mapping_mutex_word(), 0, 0, now );
    if (runtime_watch_heap_word)
        runtime_watch_lock( 3, "heap", __atomic_load_n( runtime_watch_heap_word, __ATOMIC_RELAXED ), 0, 0, now );
    if (runtime_watch_vm_word)
        runtime_watch_lock( 4, "vm", __atomic_load_n( runtime_watch_vm_word, __ATOMIC_RELAXED ), 0, 0, now );
    runtime_watch_lock( 5, "obj", horizon_server_objects_mutex_word(), 0, 0, now );
}

/* One record, the next in the ring, from the last look's numbers. */
static void runtime_watch_put( char kind, const char *note )
{
    static unsigned long long seq;
    struct watch_sample *s = &runtime_watch_sample;

    s->seq = seq++;
    s->kind = kind;
    s->note = note;
    watch_format( runtime_watch_record, sizeof(runtime_watch_record), s );
    watch_pad( runtime_watch_record, sizeof(runtime_watch_record), runtime_watch_record );
    wine_nx_watch_file_write( watch_record_offset( s->seq ), runtime_watch_record, sizeof(runtime_watch_record) );
}

/* Where every thread stands -- whoever holds the record's locks and the
 * flusher first, then the runtime's own threads and the program's -- in the
 * area after the records: the last report only. A thread waiting for a lock
 * says which and who has it (wine_nx_thread_where_brief). */
static void runtime_watch_report( void )
{
    static unsigned int handles[200];
    char *out = runtime_watch_report_text, where[192], who[24];
    size_t size = sizeof(runtime_watch_report_text) - 1, len;
    unsigned int n = 0, i, j;

    runtime_watch_sample.kind = 'R';
    runtime_watch_sample.note = "where the threads stand:";
    len = (size_t)watch_format( out, size, &runtime_watch_sample );
    for (i = 0; i < WATCH_LOCKS; i++)
    {
        unsigned int word = i == 0 ? __atomic_load_n( &log_mutex.normal, __ATOMIC_RELAXED )
                          : i == 2 ? horizon_mapping_mutex_word()
                          : i == 3 ? (runtime_watch_heap_word ? *runtime_watch_heap_word : 0)
                          : i == 4 ? (runtime_watch_vm_word ? *runtime_watch_vm_word : 0)
                          : i == 5 ? horizon_server_objects_mutex_word() : 0;

        if (i == 1)
        {
            unsigned long long tick;
            unsigned int noted;

            wine_nx_sd_cache_holder( &word, &noted, &tick );
        }
        handles[n++] = watch_mutex_owner( word );
    }
    handles[n++] = __atomic_load_n( &log_flusher_handle, __ATOMIC_RELAXED );
    n += wine_nx_threads_named_list( handles + n, sizeof(handles) / sizeof(handles[0]) / 4 );
    n += wine_nx_threads_list( handles + n, sizeof(handles) / sizeof(handles[0]) - n );
    if (!wine_nx_threads_pause_begin())
        len += snprintf( out + len, size - len, "\nthreads not read: pausing not allowed or the sampler busy" );
    else
    {
        for (i = 0; i < n && len < size; i++)
        {
            for (j = 0; j < i && handles[j] != handles[i]; j++) {}
            if (!handles[i] || j < i) continue;
            runtime_watch_who( handles[i], who, sizeof(who) );
            if (!wine_nx_thread_where_brief( handles[i], where, sizeof(where) )) snprintf( where, sizeof(where), "-" );
            len += snprintf( out + len, size - len, "\n%s %s", who, where );
        }
        wine_nx_threads_pause_end();
    }
    if (len > size) len = size;
    out[len] = 0;
    watch_pad( out, sizeof(runtime_watch_report_text), out );
    wine_nx_watch_file_write( WATCH_RING_SIZE, out, sizeof(runtime_watch_report_text) );
}

/* The stall watch, every five seconds: the record, and what watch_step says
 * besides. No report once a thread has crashed or the program is closing,
 * as with [STALL]: a stopped thread must not be paused and read under it. */
static void runtime_watch_look( unsigned int frames, unsigned int noframe_s )
{
    unsigned int say;

    if (!__atomic_load_n( &runtime_watch_ready, __ATOMIC_ACQUIRE )) return;
    runtime_watch_take( frames, noframe_s );
    runtime_watch_put( 'W', NULL );
    runtime_watch_standing = watch_standing( &runtime_watch_state, runtime_watch_waited,
                                             runtime_watch_sample.flusher, runtime_watch_phase_s );
    runtime_watch_reported = 0;
    say = watch_step( &runtime_watch_state, runtime_watch_sample.t_s,
                      runtime_watch_sample.flusher ? runtime_watch_sample.flusher_ms / 1000 : 0,
                      runtime_watch_sample.locks[0].who[0] ? runtime_watch_sample.locks[0].held_s : 0,
                      runtime_watch_sample.flush_wait_s );
    if (say & WATCH_SAY_FLUSH_LATE)
        runtime_watch_put( 'L', "the flusher has not had log_mutex for over 5 s: the log is not written" );
    if ((say & WATCH_SAY_REPORT) && !__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) &&
        !wine_nx_quit_requested)
    {
        runtime_watch_report();
        runtime_watch_put( 'R', "the log stands still: where the threads stand is at the end of this file" );
        runtime_watch_reported = 1;
    }
}

/* Before the [STALL] report of the log (stall_watch), which waits for locks
 * of its own: the report of where the threads stand first, when the last
 * look found a lock or the flusher standing (watch_standing) and wrote none.
 * The stall watch skips both after a crash and while the program closes. */
static void runtime_watch_before_stall( void )
{
    if (!__atomic_load_n( &runtime_watch_ready, __ATOMIC_ACQUIRE ) || !runtime_watch_standing ||
        runtime_watch_reported)
        return;
    runtime_watch_report();
    runtime_watch_put( 'R', "a lock or the flusher stands: the threads are at the end of this file, before [STALL]" );
    runtime_watch_reported = 1;
}

/* Before the [STALL] report of the log, which waits for locks of its own: a
 * file that ends here had the watch stuck in that report, not the console. */
static void runtime_watch_event( char kind, const char *note )
{
    if (__atomic_load_n( &runtime_watch_ready, __ATOMIC_ACQUIRE )) runtime_watch_put( kind, note );
}

static void runtime_watch_begin( void )
{
    runtime_watch_self = threadGetCurHandle();
    wine_nx_thread_name_self( "watch" );
}

/* From open_game_log: the file beside the game's log, log_path ending in .log. */
static void runtime_watch_open( const char *log_path )
{
    static char note[WATCH_RECORD_SIZE];
    char path[512];
    size_t len = strlen( log_path );

    if (!runtime_watch_on)
    {
        log_line( "[WATCH] watch file off (no-watch-file.txt in the game's folder)" );
        return;
    }
    if (len < 4 || len - 4 + sizeof(".watch.txt") > sizeof(path)) return;
    snprintf( path, sizeof(path), "%.*s.watch.txt", (int)(len - 4), log_path );
    if (wine_nx_watch_file_open( path ))
    {
        log_line( "[WATCH] could not open %s on an FS session of its own: no watch file this run", path );
        return;
    }
    snprintf( note, sizeof(note), "watch file of %s, build %s", log_path, WINE_NX_RUNTIME_BUILD );
    runtime_watch_locks_note();
    runtime_watch_start = armGetSystemTick();
    runtime_watch_take( 0, 0 );
    runtime_watch_put( 'S', note );
    __atomic_store_n( &runtime_watch_ready, 1, __ATOMIC_RELEASE );
    log_line( "[WATCH] %s: a record every 5 s past the log, its locks and the SD cache; records that go on "
              "past the end of this log mean the console was alive (no-watch-file.txt in the game's folder "
              "turns it off)", path );
}

/* The stall watch's last: the end, said, and the file closed. */
static void runtime_watch_end( void )
{
    if (!__atomic_exchange_n( &runtime_watch_ready, 0, __ATOMIC_ACQ_REL )) return;
    runtime_watch_put( 'E', "the watch ends" );
    wine_nx_watch_file_close();
}

static void stall_watch( void *arg )
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));
    unsigned int quiet = 0, last_frames = ~0u, reported = 0, running = 0;
    struct stall_reads reads;

    (void)arg;
    memset( &reads, 0, sizeof(reads) );
    runtime_watch_begin();
    while (!__atomic_load_n( (int *)&stall_watch_quit, __ATOMIC_RELAXED ))
    {
        unsigned int frames, still;
        int i;

        /* Five seconds, in slices, so quitting does not wait for them. */
        for (i = 0; i < 50 && !__atomic_load_n( (int *)&stall_watch_quit, __ATOMIC_RELAXED ); i++)
            svcSleepThread( 100000000LL );
        frames = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) +
                 (&wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +
                 wine_nx_compositor_frames_fast() +
                 (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
        if (frames != last_frames) { quiet = 0; reported = 0; }
        else quiet++;
        last_frames = frames;
        /* First, before anything here that can wait: the watch file's record. */
        runtime_watch_look( frames, quiet * 5 );
        /* No report once a thread has crashed or the program is closing: the
         * crashed thread is stopped where it was, perhaps holding what the
         * report takes (virtual_mutex, to name an address), and this thread
         * would wait for it for good, its stack lent out (Mewgenics). */
        if (__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) || wine_nx_quit_requested) continue;
        /* Ten seconds without a frame. A game loading a level does that too, so
         * this says its piece three times and then leaves the log alone. */
        if (quiet >= 2 && reported < 3)
        {
            runtime_watch_before_stall();
            log_line( "[STALL] no frame drawn for %u s; where the threads are standing", quiet * 5 );
            runtime_watch_event( 'T', "into the [STALL] report of the log (no frame)" );
            stall_dump();
            reported++;
        }
        /* Frames drawn while nothing is read, once a program runs (stall_rules.h). */
        if (!main_module) continue;
        still = stall_reads_step( &reads, running, 5, frames, runtime_io_count() );
        running += 5;
        if (still)
        {
            runtime_watch_before_stall();
            log_line( "[STALL] frames are drawn but nothing has been read for %u s; where the threads are standing",
                      still );
            runtime_watch_event( 'T', "into the [STALL] report of the log (nothing read)" );
            stall_dump();
        }
    }
    runtime_watch_end();
}


/* The program being run, for what its run leaves to the launcher's next one. */
static char runtime_program[512];

/* mscoree did not find Wine Mono: the program stops on it, and the log is all
 * there is to say why. The launcher offers Mono when it is started again. */
static void runtime_wine_mono_missing(void)
{
    static int noted;

    if (__atomic_exchange_n( &noted, 1, __ATOMIC_RELAXED )) return;
    log_line( "[MONO] the program asked for .NET and Wine Mono " WINE_MONO_VERSION " is not in C:\\windows\\mono: "
              "Autorun offers it when the program is started again, or Settings > System > .NET (Wine Mono)" );
    wine_mono_note_wanted( RUNTIME_DIR, runtime_program );
}

void wine_nx_runtime_trace( const char *msg )
{
    log_line( "%s", msg );
    runtime_note_refusal( msg );
    if (wine_mono_missing_line( msg )) runtime_wine_mono_missing();
}

/* Per-operation traces (system calls, server requests, fonts, window painting)
 * are formatted and written to the SD card as they happen, which slows the
 * whole program down. Their call sites check this first; it is set from
 * sdmc:/switch/wine/verbose.txt containing 1. */
int wine_nx_runtime_verbose;
static enum launcher_d3d_renderer runtime_d3d;
static enum dxvk_source runtime_dxvk_source;
static int runtime_fex;
/* FEX's errors in this log as [FEXLOG] lines (fex/errors-to-the-runtime-log.patch,
 * unless no-fex-errors.txt is in the game's folder: then
 * WINE_NX_FEX_ERRORS=0 in its environment (runtime_fex_environment). */
static int runtime_fex_errors = 1;
/* FEX's ThreadCreationMutex taken again by its holder goes on
 * (fex/thread-mutex-taken-again.patch) unless no-fex-recursive-lock.txt
 * is in the game's folder: then WINE_NX_FEX_RECURSIVE_LOCK=0. */
static int runtime_fex_recursive_lock = 1;
/* A code page FEX keeps trapping for writes that faults 16 times stops being
 * trapped and its blocks check themselves (fex/hot-code-pages-check-themselves.patch,
 * unless no-fex-hot-smc.txt is in the game's folder: then WINE_NX_FEX_HOT_SMC=0. */
static int runtime_fex_hot_smc = 1;
/* Whether the game's settings choose its translator (cpu=), and its defaults
 * where they choose nothing (games/profiles.h). */
static int runtime_cpu_chosen;
static const struct game_profile *runtime_game_profile;
/* A fixed-low game in the alias window under FEX: our build of the WoW64 FEX
 * (fex/alias-window.patch) under its own name, told log2 of the window's base. */
static int runtime_fex_window;
/* Added to the program's environment (runtime_create_process_params): the
 * game's folder for its setup (run_game_setup_first). */
static char runtime_extra_environment[720];
static size_t runtime_extra_environment_size;
static unsigned int runtime_window_shift, runtime_window_bits;
#define RUNTIME_FEX_WINDOW_DLL "libwow64fex-window.dll"
/* The fork's own Windows modules and FEX (horizon_fork_dlls.h): on for every
 * game unless fork-dlls is false in config/settings.json (an older card's
 * no-fork-dlls.txt is moved into it), and for one game unless fork-dlls=0 in
 * its settings or no-fork-dlls.txt in its folder. */
static int runtime_fork_dlls = 1;
/* pipeline-record in settings.json, or no-pipeline-record.txt from before:
 * win32u records the Vulkan pipelines a game makes, for the launcher to make
 * them again before the game starts. */
static int runtime_pipeline_record = 1;
static int runtime_fork_game;
/* The fork's 64-bit kernelbase.dll (QueryPerformanceCounter without
 * the system call) left out for one game alone, the rest of fork-dlls kept:
 * fork-kernelbase64=0 in its settings or no-fork-kernelbase64.txt in its folder. */
static int runtime_fork_kernelbase64 = 1;
/* The fork's own ntdll.dll (fork-dlls/system32/ntdll.dll, with the heap
 * traps of dlls/ntdll/heap.c, HEAPTRAP) for one 64-bit game: fork-ntdll.txt in
 * its folder. Every other game keeps the DLL repository's, as before: a game
 * fails on Wine's heap (Mewgenics) without anyone else's changing
 * with it. */
static int runtime_fork_ntdll;
/* Whether fork-dlls.txt lists that ntdll.dll: 1 yes, -1 no (the
 * package leaves it out: no game ran it later), 0 the list not read. */
static int runtime_fork_ntdll_listed;
/* The registry server fills in a copied game's own keys and values as it asks
 * for them (horizon_registry_fill.h) unless registry-fill=0 in its settings. */
static int runtime_registry_fill_game = 1;
/* A game's own settings file set for the Switch (games/mewgenics.h) unless
 * game-config=0 in its settings or no-game-config.txt in its folder. */
static int runtime_game_config = 1;
/* A dialog box hidden behind the game's OpenGL or Vulkan surface that has one
 * button is answered with it (dialog_answer.h, winnx_drv.c) unless dialog-ok=0
 * in the game's settings. */
int wine_nx_dialog_answer = 1;
/* A 32-bit game under FEX outside the alias window, through our build of the
 * WoW64 FEX (tools/build-fex-window.sh --fork) under its own name: Carafe's
 * barrier after locked instructions and thread state the runtime can protect. */
static int runtime_fex_fork;
#define RUNTIME_FEX_FORK_DLL "libwow64fex-fork.dll"
/* A 64-bit game under FEX, through our build of the ARM64EC FEX
 * (tools/build-fex-window.sh --arm64ec) under its own name: the fork's FEX
 * patches, Carafe's barrier after locked instructions above all, which the
 * DLL repository's libarm64ecfex.dll lacks. */
static int runtime_fex_arm64ec_fork;
#define RUNTIME_FEX_ARM64EC_FORK_DLL "libarm64ecfex-fork.dll"
extern struct horizon_fork_dlls horizon_fork_dlls;  /* dlls/ntdll/unix/file.c */
extern unsigned int horizon_fork_dlls_opened;
extern int horizon_wow64_suspend_enabled;          /* dlls/ntdll/unix/horizon.c */
static int runtime_four_cores;
/* thread-spread=0 in the game's settings: the balancer alone (core_spread.h). */
static int runtime_thread_spread;
/* Shared cores (core_place.h): on unless shared-cores is false in
 * config/settings.json, for every game, or shared-cores=0 in a game's
 * settings, for that one. */
static int runtime_shared_cores_all = 1, runtime_shared_cores;
/* lock-boost=0 in the game's settings: lock waits at the threads' own priority
 * (horizon_sync_lock.h, thread_profile.c). */
static int runtime_lock_boost;
/* targeted-wakes=0 in the game's settings, or no-targeted-wakes.txt in its
 * folder: with Standard sync every change of an object wakes every waiting
 * server thread again (horizon.c, horizon_sync_targeted_wakes). */
static int runtime_targeted_wakes;
/* no-va-pack.txt in the game's folder: Wine's views keep going where libnx's
 * random search puts them, however much the program reserves
 * (horizon_virtmem.c, horizon_virtmem_place). */
static int runtime_va_pack = 1;
/* no-large-views-2mb.txt in the game's folder: a 64-bit program's views of
 * 2 MB and more start where Wine's 64 KB put them, not on a 2 MB boundary
 * (virtual.c, horizon_large_view_aligned; after Carafe's 0078). */
static int runtime_large_views_2mb = 1;
/* xmm-guard in the game's settings -- on unless 0 (off) or log (said, never
 * put back) -- or no-xmm-guard.txt / xmm-guard-log.txt in its folder: whether
 * [XMMGUARD] compares the vector registers of contexts continued after a
 * fault, and puts back those FEX's own continue lost (horizon.c,
 * horizon_xmmguard_mode: 0 off, 1 log, 2 put back). */
static int runtime_xmm_guard;
/* screen-fit=1 in the game's settings, or screen-fit.txt in its folder: a
 * window of another size than the screen is drawn over it with its
 * proportions kept and the touch follows (screen_map.h). Off by default, as
 * It was drawn so: what Mewgenics shows now is not settled. */
static int runtime_screen_fit;
static const char *runtime_screen_fit_from = "default";
/* async-key-poll=0 in the game's settings: GetAsyncKeyState asks the server
 * for events on every call, as Wine does, instead of at most every 8 ms on a
 * thread (win32u input.c, horizon-wine/source/async_key_poll.h). */
static int runtime_async_key_poll;
/* audio-signal-thread=0 in the game's settings: the audio pump sets the
 * clients' events itself, waiting for the server's object lock while it does,
 * as before (audio_unix.c, nx_signal; WINE_NX_AUDIO_SIGNAL_THREAD). On by default:
 * DmC's sound broke up twice while the socket poller held that lock 54 and
 * 71 ms. */
static int runtime_audio_signal_thread = 1;
/* audio-linear-resample=0 in settings.json or the game's settings: sound at
 * another rate than 48 kHz (44.1 kHz: most older games) picked to the
 * nearest earlier frame, as before, not resampled linearly
 * (audio_unix.c, nx_release_render_buffer; WINE_NX_AUDIO_LINEAR_RESAMPLE;
 * On by default. */
static int runtime_audio_linear_resample = 1, runtime_audio_linear_resample_all = 1;
static const char *runtime_audio_linear_resample_from = "settings.json";
/* sock-poll-unlocked=0 in the game's settings: the socket poller asks the
 * bsd service about every socket under the server's object lock, as before
 * (dlls/ntdll/unix/horizon.c, horizon_sock_poller_thread;
 * WINE_NX_SOCK_POLL_UNLOCKED). On by default. */
static int runtime_sock_poll_unlocked = 1;
/* fast-waits=0 in the game's settings: with Horizon sync every event,
 * semaphore and mutex request takes the server's object lock again, as before
 * (dlls/ntdll/unix/horizon_sync_fast.h, horizon_sync_fast_enabled). On by
 * default. */
static int runtime_fast_waits = 1;
/* cs-wait-slices=0 in the game's settings: a critical section's wait sleeps
 * its 5 s whole again, as before, when its flag was given and no wake
 * came (dlls/ntdll/unix/horizon_cs_wait.h, horizon_cs_wait_slices; DmC's
 * 5 s pauses). On by default. */
static int runtime_cs_wait_slices = 1;
/* own-core-open=0 in the game's settings: an own core under 70% busy is not
 * opened to the other threads while the shared cores are full
 * (core_place.h, nx_place_open_round). On by default. */
static int runtime_own_core_open = 1;
/* audio-core3=0 in the game's settings: the game's sound thread is not sent
 * to core 3 ahead of the others (core_spread.h, NX_SPREAD_AUDIO_*). On by
 * default. */
static int runtime_audio_core3 = 1;
/* allow-1080p=1 in the game's settings, or allow-1080p.txt in its folder:
 * display modes wider than 1280 or larger than 1280x720 are listed to the game
 * (win32u sysparams.c, horizon-wine/source/display_modes.h). Off by default:
 * a game choosing the largest mode on its first run rendered 1920x1080 to be
 * scaled into the 1280x720 screen. */
static int runtime_allow_1080p;
static const char *runtime_allow_1080p_from = "default";
/* first-run-low=0 in the game's settings, or no-first-run-low.txt in its
 * folder: a Unity or Unreal game's first run keeps the resolution and
 * graphics settings its build chose (first_run.h, runtime_first_run). On by
 * default, by decision: 720p and the lowest
 * settings on a game's first run, what the player or the game set kept. */
static int runtime_first_run_low = 1;
static const char *runtime_first_run_low_from = "default";
/* game-fix=0 in the game's settings, or game-fix-off.txt in its folder: a
 * known game's image is left as its file has it (dlls/ntdll/unix/
 * horizon_game_fix.h, virtual.c: Mewgenics' growth factor counted in
 * integers, not read from an xmm register FEX loses now and then). game-fix=0
 * also leaves out a game profile's DXVK and its dxvk.conf lines
 * (runtime_profile_dxvk). */
static int runtime_game_fix;
/* Whether a profile's DXVK was taken for this run (runtime_profile_dxvk). */
static int runtime_profile_dxvk_taken;
/* Whether this run wrote dxvk.conf with the program's settings; if not, the
 * run on DXVK writes it from the game's own (runtime_dxvk_conf_fallback). */
static int runtime_dxvk_conf_written;
/* low-memory=0 in the game's settings, or no-low-memory.txt in its folder:
 * a run that runs out of memory leaves no mark, and a mark an earlier run
 * left does not put the next on our DXVK with smaller textures
 * (low_memory.h, runtime_low_memory_dxvk). On by default. The mark's path,
 * empty when the program has no settings file to put it beside; whether
 * this run is on that DXVK, by the mark or a profile; and the writer's
 * state: 0 not written, 1 being written or written, 2 given up. */
static int runtime_low_memory = 1;
static const char *runtime_low_memory_from = "default";
static char runtime_low_memory_mark[1100];
static int runtime_low_memory_dxvk_on;
static int runtime_low_memory_written;
static unsigned int runtime_low_memory_tries;
/* d3d12-mark=0 in the game's settings, or no-d3d12-mark.txt in its folder: a
 * run that closes because Direct3D 12 does not start under Direct3D DXVK
 * leaves no mark, and a mark an earlier one left does not take the next to
 * DXVK + VKD3D (d3d12_mark.h). On by default. The mark's path, empty when
 * the program has no settings file to put it beside. */
static int runtime_d3d12_mark_on = 1;
static const char *runtime_d3d12_mark_from = "default";
static char runtime_d3d12_mark[1100];
/* The game's own settings' Direct3D, 11 or 12 (game_settings_d3d_api), 0 when
 * they choose none: a choice of theirs takes Direct3D over Wine's settings
 * (runtime_create_process_params), so the mark neither takes such a game to
 * DXVK + VKD3D nor is left by it. */
static int runtime_d3d12_game_api;
/* Set by wine_nx_native_crash when its [CRASH] line says memory had
 * probably run out; the mark is written elsewhere. */
static int runtime_low_memory_crash;
/* The mark only when the graphics are a notable part of what ran out
 * (low_memory.h, low_memory_graphics): Vulkan's memory every 10 s for the
 * last minute, from the log flusher; low-memory=always in the game's
 * settings marks any run that ran out; whether a run that ran out with
 * Vulkan small was said already. */
static unsigned int runtime_low_memory_vulkan[LOW_MEMORY_VULKAN_SAMPLES];
static unsigned int runtime_low_memory_vulkan_count;
static int runtime_low_memory_always;
static int runtime_low_memory_small_said;
/* bink-player=0 in the game's settings, or no-bink-player.txt in its folder:
 * the game's own binkw32.dll or binkw64.dll decodes its movies on the thread
 * that shows them, as before, in place of the fork's player (bink_setup.h,
 * runtime_bink_prepare). On by default. */
static int runtime_bink_player = 1;
static const char *runtime_bink_player_from = "default";
/* NVK's command buffers and upload streams CPU-cached (nvk-cached-commands in
 * the program's settings, on unless turned off): mesa-switch reads
 * NVK_SWITCH_CPU_WRITE_MEM_UNCACHED each time a Vulkan device is made
 * (nvk_device_init_cpu_write_mem_policy), uncached unless it is 0, and with 0
 * cleans the cache once when the commands are sent. DXVK's command thread
 * writes them four bytes at a time, each store to uncached memory waiting on
 * the bus: carafe-nx measured 14 % less main-thread time a frame in Need for
 * Speed Carbon. */
static int runtime_nvk_cached;
/* The Windows system locale for programs without Unicode (windows_locale.h):
 * the game's locale= setting, else the console's language. */
static char runtime_locale_setting[24], runtime_locale[24];
/* setMakeLanguage's language, -1 when the console did not say, and its code. */
static int runtime_console_language = -1;
static char runtime_console_language_code[9];

/* Read by Wine's init_locale (dlls/ntdll/unix/env.c). */
const char *wine_nx_windows_locale( void )
{
    return runtime_locale[0] ? runtime_locale : NULL;
}

static int runtime_dxvk_hud;
static char runtime_vkd3d_version[32];
static char runtime_dxvk_version[32];

/* libdrm_nouveau's switch for CPU-cacheable pinned GPU memory, cleared by
 * sdmc:/switch/wine/gl-uncached.txt containing 1. */
extern int wine_nx_nouveau_pin_cached __attribute__((weak));
/* Set by sdmc:/switch/wine/gl-noclean.txt containing 1: submissions skip the CPU
 * cache clean of pinned GPU buffers, to see whether the GPU needs it. */
extern int wine_nx_nouveau_skip_clean __attribute__((weak));
/* ntdll's NtDelayExecution (dlls/ntdll/unix/sync.c): a timed sleep without the
 * yield before it, as from Wine 11.23; settings.json sleep-without-yield. */
extern int wine_nx_sleep_without_yield __attribute__((weak));
/* dlls/ntdll/unix/horizon.c: a thread given every core is the core placement's. */
extern int wine_nx_affinity_all_cores_free __attribute__((weak));
/* dlls/ntdll/unix/virtual.c, usd_init_qpc: QueryPerformanceCounter without a
 * system call (fast-qpc); a 32-bit game's only with FEX's RDTSC; what it did. */
extern int wine_nx_fast_qpc __attribute__((weak));
extern int wine_nx_fast_qpc_x86 __attribute__((weak));
extern char wine_nx_fast_qpc_note[] __attribute__((weak));
/* dlls/ntdll/unix/file.c: a file's NT name from its unix name (file-object-names). */
extern int wine_nx_file_object_names __attribute__((weak));
extern int wine_nx_file_unix_name __attribute__((weak));
/* dlls/ntdll/unix/file.c: a file without an inode gets an object id from its path (object-id-from-path). */
extern int wine_nx_object_id_from_path __attribute__((weak));
/* dlls/ntdll/unix/file.c: card names in a listing as UTF-8, matched by Wine's rules (dir-names-wine). */
extern int wine_nx_dir_names_wine __attribute__((weak));
/* dlls/ntdll/unix/horizon.c: WindowFromPoint under the desktop, the mouse to a child window's thread (mouse-windows-wine). */
extern int wine_nx_mouse_windows_wine __attribute__((weak));
/* dlls/ntdll/unix/horizon.c: a parent paints before its child controls, new paint work wakes the thread (paint-children). */
extern int wine_nx_paint_children __attribute__((weak));
/* dlls/ntdll/unix/signal_arm64.c: a fault in a unix call returns its status (unix-call-faults-return). */
extern int wine_nx_unix_call_faults_return __attribute__((weak));
/* dlls/ntdll/unix/horizon.c: AFD_POLL's timeout rounded up to 1 ms, absolute kept (afd-poll-timeout-exact). */
extern int wine_nx_afd_poll_timeout_exact __attribute__((weak));
/* dlls/ntdll/unix/socket.c: a refused keepalive timing is not the program's failure (tcp-keepalive-tolerant). */
extern int wine_nx_tcp_keepalive_tolerant __attribute__((weak));
/* xinput_unix.c: XInput's motors on the controller's HD Rumble (controller-vibration). */
extern int wine_nx_xinput_vibration;
void wine_nx_xinput_vibration_stop( void );

/* Whether the display driver registers its GPU, source and monitor with
 * win32u's device manager, which programs enumerate and wined3d insists on.
 * sdmc:/switch/wine/no-display-devices.txt containing 1 goes back to the
 * forced virtual screen, in case that walk of the registry misbehaves. */
int wine_nx_display_devices = 1;

/* Whether the win32u Switch driver opens the on-screen keyboard by itself
 * when an edit-like control gets keyboard focus (dlls/win32u/winnx_drv.c).
 * keyboard-on-text-focus: false in config/settings.json turns that off (an
 * older card's no-swkbd-auto.txt is moved into it), leaving
 * programs to open it themselves through NtUserShowSoftwareKeyboard. */
int wine_nx_swkbd_auto_enabled = 1;

/* dlls/win32u/window.c, nx_show_sends_message: the main window maximized for
 * the screen gets the WM_SHOWWINDOW of the show it asked (Carafe 0208);
 * show-message-on-maximize: false in config/settings.json sends none, as before. */
int wine_nx_maximized_show_message = 1;
struct input_profile wine_nx_input_profile;
uint64_t wine_nx_input_swallowed;

/***********************************************************************
 * Framebuffer platform hooks used by the win32u Switch display driver
 * (dlls/win32u/winnx_drv.c).  The driver renders into ordinary DIB memory;
 * these present the dirty pixels to the libnx framebuffer.
 */
#define WINE_NX_FB_W 1280
#define WINE_NX_FB_H 720

/* The drawn cursor, guarded by wine_nx_fb_mutex. */
static struct pointer_cursor wine_nx_cursor =
    { .x = WINE_NX_FB_W / 2, .y = WINE_NX_FB_H / 2, .width = WINE_NX_FB_W, .height = WINE_NX_FB_H };
static int wine_nx_cursor_moved;
static int wine_nx_cursor_visible = 1;  /* 0 while the program hides the mouse cursor */
static int wine_nx_gl_window;  /* an OpenGL window surface owns the screen's NWindow */
/* Controller and touchscreen state, guarded by wine_nx_pointer_mutex. */
static pthread_mutex_t wine_nx_pointer_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct pointer_cursor wine_nx_pointer =
    { .x = WINE_NX_FB_W / 2, .y = WINE_NX_FB_H / 2, .width = WINE_NX_FB_W, .height = WINE_NX_FB_H };
static PadState wine_nx_pad;
static u64 wine_nx_pointer_tick;
static int wine_nx_pointer_ready;
/* What the polls saw since the last wine_nx_input_take(). */
static struct pointer_buttons wine_nx_pointer_buttons;
static int wine_nx_pointer_moved;
/* A touch points at a place, and the place is what Wine is given. */
static int wine_nx_pointer_placed;
/* A finger sending keys: where it went down, and how far it has gone since.
 * Half a centimetre of a 1280-pixel screen, so that a tap is not a direction. */
/* The position Wine last had, from a take or the program's SetCursorPos. */
static int wine_nx_pointer_sent_x = WINE_NX_FB_W / 2, wine_nx_pointer_sent_y = WINE_NX_FB_H / 2;

/* Take the screen from the text console and bring up a linear framebuffer. */
int wine_nx_fb_init(void)
{
    Result rc;
    if (wine_nx_fb_ready) return 0;
    if (wine_nx_gl_window) return -1;  /* an OpenGL surface has the screen */
    log_line( "[NXFB] fb_init: taking screen from console" );
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    rc = framebufferCreate( &wine_nx_fb, nwindowGetDefault(),
                            WINE_NX_FB_W, WINE_NX_FB_H, PIXEL_FORMAT_RGBA_8888, 3 );
    if (R_FAILED( rc ))
    {
        log_line( "[NXFB] framebufferCreate FAILED rc=0x%x", rc );
        return -1;
    }
    framebufferMakeLinear( &wine_nx_fb );
    wine_nx_fb_ready = 1;
    log_line( "[NXFB] framebuffer ready %dx%d", WINE_NX_FB_W, WINE_NX_FB_H );
    return 0;
}

/* Acquire the back buffer for writing; returns linear RGBA8888 pixels. */
void *wine_nx_fb_lock( int *width, int *height, int *stride_px )
{
    u32 stride = 0;
    void *bits = NULL;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_fb_ready && wine_nx_fb_init())
    {
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        return NULL;
    }
    if (!wine_nx_fb_pending_bits)
    {
        wine_nx_fb_pending_bits = framebufferBegin( &wine_nx_fb, &stride );
        wine_nx_fb_pending_stride = (int)(stride / 4);
    }
    bits = wine_nx_fb_pending_bits;
    if (!bits)
    {
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        return NULL;
    }
    wine_nx_fb_lock_depth++;
    if (width)     *width     = WINE_NX_FB_W;
    if (height)    *height    = WINE_NX_FB_H;
    if (stride_px) *stride_px = wine_nx_fb_pending_stride;
    return bits;
}

void wine_nx_fb_unlock(void)
{
    wine_nx_fb_pending_dirty = 1;
    if (wine_nx_fb_lock_depth > 0) wine_nx_fb_lock_depth--;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* The OpenGL compositor (compositor.c) presents the screen, unless
 * sdmc:/switch/wine/framebuffer.txt containing 1 keeps the framebuffer. */
static int wine_nx_compositor_mode = 1;
extern const struct compositor_backend wine_nx_compositor_egl_backend;

/* Stop driving the text console, which shares the NWindow; for the compositor. */
void wine_nx_screen_leave_console(void)
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* Whether the compositor presents the screen, starting it on the first call.
 * The display driver asks before giving a window surface a layer, and an
 * OpenGL surface asks before it takes the screen, so the compositor never
 * starts, and never draws, while a program's OpenGL has the screen. */
int wine_nx_compositor_enabled(void)
{
    static int cursor_synced;
    int x, y, visible;

    if (!wine_nx_compositor_mode) return 0;
    /* The console shares the NWindow. Leave it from this Wine thread, as the
     * framebuffer does, not from the presenter. */
    if (!wine_nx_compositor_running()) wine_nx_screen_leave_console();
    if (wine_nx_compositor_start( &wine_nx_compositor_egl_backend, WINE_NX_FB_W, WINE_NX_FB_H )) return 0;
    if (!__atomic_exchange_n( &cursor_synced, 1, __ATOMIC_ACQ_REL ))
    {
        pthread_mutex_lock( &wine_nx_fb_mutex );
        x = (int)wine_nx_cursor.x;
        y = (int)wine_nx_cursor.y;
        visible = wine_nx_cursor_visible;
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        wine_nx_compositor_cursor( x, y, visible );
    }
    return 1;
}

/* An OpenGL window surface takes the screen. libnx's framebuffer and EGL cannot
 * both queue buffers to the default NWindow, so the framebuffer is closed, or
 * the compositor gives the screen up, while the surface exists; GDI keeps
 * drawing into window surfaces, shown again once the surface is gone. Returns
 * NULL while another surface has the screen or the framebuffer is being drawn. */
void *wine_nx_gl_acquire_window(void)
{
    int compositor = wine_nx_compositor_enabled();
    NWindow *window = NULL;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_gl_window && !wine_nx_fb_lock_depth)
    {
        if (compositor)
            ;  /* suspended below, without this lock, as it waits for the presenter */
        else if (wine_nx_fb_ready)
        {
            framebufferClose( &wine_nx_fb );
            wine_nx_fb_ready = 0;
            wine_nx_fb_pending_bits = NULL;
            wine_nx_fb_pending_stride = 0;
            wine_nx_fb_pending_dirty = 0;
        }
        else if (wine_nx_console_active)
        {
            consoleExit( NULL );
            wine_nx_console_active = 0;
        }
        window = nwindowGetDefault();
        wine_nx_gl_window = 1;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (window && compositor) wine_nx_compositor_suspend();
    if (window) nwindowSetDimensions( window, WINE_NX_FB_W, WINE_NX_FB_H );
    log_line( "[NXGL] %s", window ? "screen handed to an OpenGL surface" : "screen busy; OpenGL surface refused" );
    return window;
}

/* Whether an OpenGL or Vulkan surface has the screen, so that windows drawn
 * with GDI are not shown ([DIALOG] in dlls/win32u/winnx_drv.c says so). */
int wine_nx_screen_has_surface(void)
{
    return __atomic_load_n( &wine_nx_gl_window, __ATOMIC_RELAXED );
}

/* The OpenGL surface is destroyed; the framebuffer or the compositor may take
 * the screen back. */
void wine_nx_gl_release_window(void)
{
    int compositor = wine_nx_compositor_running();

    pthread_mutex_lock( &wine_nx_fb_mutex );
    wine_nx_gl_window = 0;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    log_line( "[NXGL] screen returned to the %s", compositor ? "compositor" : "framebuffer" );
    if (compositor) wine_nx_compositor_resume();
}

/* Each present converts the whole screen, so frames that only move the
 * cursor are held to the display rate. */
#define WINE_NX_CURSOR_FRAME_NS 16666667ull

void wine_nx_fb_present(void)
{
    u64 now = armGetSystemTick();

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_fb_ready && !wine_nx_fb_lock_depth &&
        ((wine_nx_fb_pending_bits && wine_nx_fb_pending_dirty) ||
         (wine_nx_cursor_moved && armTicksToNs( now - wine_nx_fb_last_present ) >= WINE_NX_CURSOR_FRAME_NS)))
    {
        if (!wine_nx_fb_pending_bits)
        {
            u32 stride = 0;

            wine_nx_fb_pending_bits = framebufferBegin( &wine_nx_fb, &stride );
            wine_nx_fb_pending_stride = (int)(stride / 4);
        }
        if (wine_nx_fb_pending_bits)
        {
            if (wine_nx_cursor_visible)
                pointer_cursor_paint( &wine_nx_cursor, wine_nx_fb_pending_bits, wine_nx_fb_pending_stride, 1 );
            framebufferEnd( &wine_nx_fb );
            if (wine_nx_cursor_visible)
                pointer_cursor_paint( &wine_nx_cursor, wine_nx_fb_pending_bits, wine_nx_fb_pending_stride, 0 );
            wine_nx_fb_pending_bits = NULL;
            wine_nx_fb_pending_stride = 0;
            wine_nx_fb_pending_dirty = 0;
            wine_nx_cursor_moved = 0;
            wine_nx_fb_last_present = now;
            __atomic_add_fetch( &wine_nx_fb_frames, 1, __ATOMIC_RELAXED );
        }
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

static void wine_nx_cursor_move( int x, int y )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (x != (int)wine_nx_cursor.x || y != (int)wine_nx_cursor.y)
    {
        pointer_cursor_place( &wine_nx_cursor, x, y );
        if (wine_nx_cursor_visible) wine_nx_cursor_moved = 1;
    }
    x = (int)wine_nx_cursor.x;
    y = (int)wine_nx_cursor.y;
    int visible = wine_nx_cursor_visible;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    wine_nx_compositor_cursor( x, y, visible );
}

/* The program showed or hid the mouse cursor. Programs that draw their own,
 * like OpenTTD, hide it; the arrow must not be drawn over theirs. */
void wine_nx_cursor_show( int visible )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_cursor_visible != !!visible)
    {
        wine_nx_cursor_visible = !!visible;
        wine_nx_cursor_moved = 1;  /* present the change */
    }
    int x = (int)wine_nx_cursor.x, y = (int)wine_nx_cursor.y;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    wine_nx_compositor_cursor( x, y, visible );
}

/* Where the arrow is on the screen, and whether to draw it, for a frame that
 * reaches the screen through Vulkan rather than the framebuffer or the window
 * compositor (dlls/win32u/vulkan.c). */
int wine_nx_cursor_state( int *x, int *y, int *width, int *height )
{
    int visible;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    *x = (int)wine_nx_cursor.x;
    *y = (int)wine_nx_cursor.y;
    *width = wine_nx_cursor.width;
    *height = wine_nx_cursor.height;
    visible = wine_nx_cursor_visible;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    return visible;
}

/* The floating keyboard (osk.c) draws its labels with the console's own font,
 * which stays mapped for as long as the service is open. */
int wine_nx_osk_font( const void **data, size_t *size )
{
    static int opened;
    PlFontData font;

    if (!opened && R_FAILED( plInitialize( PlServiceType_User ) )) return 0;
    opened = 1;
    if (R_FAILED( plGetSharedFontByType( &font, PlSharedFontType_Standard ) ) || !font.address) return 0;
    *data = font.address;
    *size = font.size;
    return 1;
}

/* The controller's buttons as the floating keyboard reads them. */
static unsigned int osk_buttons( u64 held )
{
    static const struct { u64 button; unsigned int osk; } map[] =
    {
        { HidNpadButton_Up, OSK_UP }, { HidNpadButton_Down, OSK_DOWN },
        { HidNpadButton_Left, OSK_LEFT }, { HidNpadButton_Right, OSK_RIGHT },
        { HidNpadButton_A, OSK_A }, { HidNpadButton_B, OSK_B }, { HidNpadButton_X, OSK_X },
        { HidNpadButton_Y, OSK_Y }, { HidNpadButton_L, OSK_L }, { HidNpadButton_R, OSK_R },
        { HidNpadButton_ZL, OSK_ZL }, { HidNpadButton_ZR, OSK_ZR }, { HidNpadButton_Plus, OSK_PLUS },
        { HidNpadButton_Minus, OSK_MINUS }, { HidNpadButton_StickL, OSK_STICKL },
        { HidNpadButton_StickR, OSK_STICKR },
    };
    unsigned int bits = 0, i;

    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (held & map[i].button) bits |= map[i].osk;
    return bits;
}

/* What the controller held at the last poll, so a keyboard opened by a
 * program (NtUserShowSoftwareKeyboard, or a text field taking focus) does not
 * take the A that clicked the field for a key. */
static unsigned int osk_last_held;

uint64_t wine_nx_osk_clock( void )
{
    return armTicksToNs( armGetSystemTick() );
}

void wine_nx_keyboard_open( void )
{
    if (!wine_nx_osk_visible()) log_line( "[OSK] opened by the program" );
    wine_nx_osk_show( 1, __atomic_load_n( &osk_last_held, __ATOMIC_RELAXED ) );
}

#define WINE_NX_POINTER_LEFT  0x1

static struct input_key_edges runtime_key_edges;
static uint64_t runtime_keys_delivered[INPUT_KEY_WORDS];
static uint64_t runtime_key_repeat[INPUT_KEY_WORDS], runtime_key_repeat_due[INPUT_KEY_WORDS * 64];
static int runtime_wheel[2];

void wine_nx_leave_process( const char *why );
void wine_nx_native_crash( unsigned int status, unsigned long long pc, unsigned long long address, const void *teb );
void wine_nx_crash_park( const void *teb );
void wine_nx_request_quit( const char *why );
extern void wine_nx_hid_poll( void ) __attribute__((weak));
extern void wine_nx_pad_stats_tick( unsigned long long now_ms ) __attribute__((weak));


int wine_nx_pointer_poll( int *x, int *y, unsigned int *buttons )
{
    HidTouchScreenState touch = {0};
    struct input_pad raw = {0};
    struct input_output output = {0};
    const struct input_profile *profile = &wine_nx_input_profile;
    u64 now, held, all_held, elapsed;
    int moved = 0, keyboard = 0, on_keyboard = 0, leave = 0, emulate;
    static int osk_combo;
    static u64 swallowed, quit_since, wheel_next;
    static unsigned int last_wheels;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    if (!wine_nx_pointer_ready)
    {
        hidInitializeTouchScreen();
        padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
        padInitializeDefault( &wine_nx_pad );
        wine_nx_pointer_tick = armGetSystemTick();
        wine_nx_pointer_ready = 1;
    }
    padUpdate( &wine_nx_pad );
    now = armGetSystemTick();
    elapsed = armTicksToNs( now - wine_nx_pointer_tick );
    wine_nx_pointer_tick = now;
    all_held = padIsConnected( &wine_nx_pad ) ? padGetButtons( &wine_nx_pad ) : 0;
    held = all_held;
    if (padIsConnected( &wine_nx_pad ))
    {
        HidAnalogStickState left = padGetStickPos( &wine_nx_pad, 0 ), right = padGetStickPos( &wine_nx_pad, 1 );
        raw = (struct input_pad){ held, { left.x, left.y, right.x, right.y } };
    }
    {
        const u64 osk = HidNpadButton_Minus | HidNpadButton_StickR;
        unsigned int bits = osk_buttons( held );
        if ((held & osk) == osk && !osk_combo && !wine_nx_osk_visible())
            wine_nx_osk_show( 1, bits );
        osk_combo = (held & osk) == osk;
        __atomic_store_n( &osk_last_held, bits, __ATOMIC_RELAXED );
        if (wine_nx_osk_visible())
        {
            int touching = hidGetTouchScreenStates( &touch, 1 ) && touch.count > 0;
            on_keyboard = wine_nx_osk_input( bits, raw.axis[0], raw.axis[1], touching,
                                             touching ? (int)touch.touches[0].x : 0,
                                             touching ? (int)touch.touches[0].y : 0, armTicksToNs( now ) );
            keyboard = 1;
            swallowed = held;
        }
        else swallowed &= held;
        __atomic_store_n( &wine_nx_input_swallowed, swallowed, __ATOMIC_RELAXED );
        raw.buttons = held & ~swallowed;
        static unsigned int drawn_generation;
        unsigned int generation = wine_nx_osk_generation();
        if (generation != drawn_generation)
        {
            drawn_generation = generation;
            wine_nx_compositor_redraw();
        }
    }
    emulate = !keyboard && profile->mode == INPUT_KEYBOARD_MOUSE;

    if (!on_keyboard && hidGetTouchScreenStates( &touch, 1 ) && touch.count > 0)
    {
        int old_x = wine_nx_pointer.x, old_y = wine_nx_pointer.y;
        pointer_cursor_place( &wine_nx_pointer, touch.touches[0].x, touch.touches[0].y );
        moved = (int)wine_nx_pointer.x != old_x || (int)wine_nx_pointer.y != old_y;
        wine_nx_pointer_placed |= moved;
        output.buttons |= WINE_NX_POINTER_LEFT;
    }
    if (emulate)
    {
        struct input_output mapped;
        input_map_keys( profile, &raw, &mapped );
        memcpy( output.keys, mapped.keys, sizeof(output.keys) );
        memcpy( output.repeat, mapped.repeat, sizeof(output.repeat) );
        output.buttons |= mapped.buttons;
        output.wheels = mapped.wheels;
        output.mouse_x = mapped.mouse_x;
        output.mouse_y = mapped.mouse_y;
        /* The profile's mouse-speed scales the built-in cursor speed. */
        wine_nx_pointer.speed = POINTER_CURSOR_SPEED * profile->mouse_speed / 100.0;
        moved |= pointer_cursor_step( &wine_nx_pointer, output.mouse_x, output.mouse_y, elapsed );
    }
    input_key_edges_update( &runtime_key_edges, output.keys );
    memcpy( runtime_key_repeat, output.repeat, sizeof(runtime_key_repeat) );
    if (output.wheels && (output.wheels != last_wheels || now >= wheel_next))
    {
        int vertical = ((output.wheels & 1) != 0) - ((output.wheels & 2) != 0);
        int horizontal = ((output.wheels & 8) != 0) - ((output.wheels & 4) != 0);
        runtime_wheel[0] = max( -7680, min( 7680, runtime_wheel[0] + vertical * 120 ) );
        runtime_wheel[1] = max( -7680, min( 7680, runtime_wheel[1] + horizontal * 120 ) );
        wheel_next = now + armNsToTicks( 100000000 );
    }
    last_wheels = output.wheels;
    *x = wine_nx_pointer.x;
    *y = wine_nx_pointer.y;
    *buttons = output.buttons;
    pointer_buttons_update( &wine_nx_pointer_buttons, output.buttons );
    wine_nx_pointer_moved |= moved;
    {
        const u64 chord = HidNpadButton_Plus | HidNpadButton_Minus;
        if ((all_held & chord) != chord) quit_since = 0;
        else if (!quit_since) quit_since = now;
        else if (armTicksToNs( now - quit_since ) >= 1000000000ull) leave = 1;
    }
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    /* The HID gamepad sends a report when the pad changed (hid_gamepad.c);
     * from carafe-nx/carafe runtime/patches/autorun/0131 (Deskri). */
    if (wine_nx_hid_poll) wine_nx_hid_poll();
    /* Every 10 s, what reached the program through XInput and HID. */
    if (wine_nx_pad_stats_tick) wine_nx_pad_stats_tick( armTicksToNs( now ) / 1000000ull );
    if (leave) wine_nx_request_quit( "+ and - held" );
    wine_nx_cursor_move( *x, *y );
    return moved;
}

void wine_nx_input_take( struct input_snapshot *out )
{
    struct input_key_edges edges;
    struct pointer_buttons buttons;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    out->x = wine_nx_pointer_sent_x = (int)wine_nx_pointer.x;
    out->y = wine_nx_pointer_sent_y = (int)wine_nx_pointer.y;
    buttons = pointer_buttons_take( &wine_nx_pointer_buttons );
    out->buttons = buttons.held;
    out->pressed = buttons.pressed;
    out->released = buttons.released;
    out->moved = wine_nx_pointer_moved;
    out->placed = wine_nx_pointer_placed;
    wine_nx_pointer_moved = wine_nx_pointer_placed = 0;
    pointer_cursor_take_motion( &wine_nx_pointer, &out->dx, &out->dy );
    input_key_edges_take( &runtime_key_edges, &edges );
    out->key_count = input_key_events( &edges, runtime_keys_delivered, out->keys );
    out->key_count = input_key_repeats( &edges, runtime_key_repeat, armTicksToNs( armGetSystemTick() ),
                                        runtime_key_repeat_due, out->keys, out->key_count );
    out->wheel = runtime_wheel[0];
    out->hwheel = runtime_wheel[1];
    runtime_wheel[0] = runtime_wheel[1] = 0;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
}

/* Follow a position set by the application (SetCursorPos), keeping the stick
 * motion Wine has not been handed yet (pointer_cursor_warp). */
void wine_nx_pointer_set_pos( int x, int y )
{
    pthread_mutex_lock( &wine_nx_pointer_mutex );
    wine_nx_pointer_moved = pointer_cursor_warp( &wine_nx_pointer, wine_nx_pointer_sent_x,
                                                 wine_nx_pointer_sent_y, x, y );
    wine_nx_pointer_sent_x = x;
    wine_nx_pointer_sent_y = y;
    x = (int)wine_nx_pointer.x;
    y = (int)wine_nx_pointer.y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    wine_nx_cursor_move( x, y );
}

/* The cursor is where the server put it rather than where the stick pushed:
 * clipped to the screen, or held still for a program that took the mouse for
 * itself. The arrow goes there, and nothing is lost by it -- the movement has
 * been sent already, and what is left of it waits in the pointer's own count,
 * not in where the arrow happens to be. */
void wine_nx_pointer_follow( int x, int y )
{
    pthread_mutex_lock( &wine_nx_pointer_mutex );
    pointer_cursor_place( &wine_nx_pointer, x, y );
    wine_nx_pointer_sent_x = x;
    wine_nx_pointer_sent_y = y;
    x = (int)wine_nx_pointer.x;
    y = (int)wine_nx_pointer.y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    wine_nx_cursor_move( x, y );
}

static int call_pe_entry_point( void *entry )
{
    extern void wine_nx_set_active_pe_teb( TEB *teb );
    uintptr_t ret;
    uintptr_t teb = (uintptr_t)NtCurrentTeb();

    wine_nx_set_active_pe_teb( (TEB *)teb );
    __asm__ volatile(
        "mov x16, %[entry]\n\t"
        "mov x17, %[teb]\n\t"
        "mov x20, x18\n\t"
        "mov x18, x17\n\t"
        "blr x16\n\t"
        "mov x18, x20\n\t"
        "mov %[ret], x0\n\t"
        : [ret] "=r"(ret)
        : [entry] "r"(entry), [teb] "r"(teb)
        : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9",
          "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x20",
          "x30", "memory", "cc" );

    return (int)ret;
}

static void park_forever(void)
{
    log_line( "[EXIT] parked after runtime handoff; close from HOME" );
    for (;;) svcSleepThread( 1000000000LL );
}

static void trim_line( char *line )
{
    size_t len = strlen( line );

    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                   line[len - 1] == ' ' || line[len - 1] == '\t'))
        line[--len] = 0;
}

/* The program's standard output and error are files (see
 * runtime_open_std_file). NtWriteFile hands every write to them to
 * wine_nx_runtime_std_write, which copies it into this log line by line. */
struct std_stream
{
    const char *path;
    const char *tag;
    struct std_stream_lines lines;
};

static struct std_stream std_streams[] =
{
    { .path = RUNTIME_LOGS "/stdout.txt", .tag = "STDOUT" },
    { .path = RUNTIME_LOGS "/stderr.txt", .tag = "STDERR" },
};
static pthread_mutex_t std_stream_mutex = PTHREAD_MUTEX_INITIALIZER;

#define STD_STREAM_LOG_LINES 2000
#define STD_STREAM_IDLE_TICKS 5  /* flusher ticks (1 s) before a partial line is shown */

static void std_stream_log( void *ctx, const char *line )
{
    struct std_stream *stream = ctx;

    if (stream->lines.lines < STD_STREAM_LOG_LINES) log_line( "[%s] %s", stream->tag, line );
    else if (stream->lines.lines == STD_STREAM_LOG_LINES)
        log_line( "[%s] (further output only in %s)", stream->tag, stream->path );
}

/* stream: 1 standard output, 2 standard error (horizon_mark_std_stream). */
void wine_nx_runtime_std_write( int stream, const char *data, size_t size )
{
    struct std_stream *target;

    if (stream < 1 || stream > 2) return;
    target = &std_streams[stream - 1];
    pthread_mutex_lock( &std_stream_mutex );
    std_stream_lines_feed( &target->lines, data, size, std_stream_log, target );
    pthread_mutex_unlock( &std_stream_mutex );
}

static void runtime_tick_std_streams(void)
{
    unsigned int i;

    pthread_mutex_lock( &std_stream_mutex );
    for (i = 0; i < sizeof(std_streams) / sizeof(std_streams[0]); i++)
        std_stream_lines_tick( &std_streams[i].lines, STD_STREAM_IDLE_TICKS, std_stream_log, &std_streams[i] );
    pthread_mutex_unlock( &std_stream_mutex );
}

/* Called from NtTerminateProcess before the final lifecycle report. */
void wine_nx_runtime_dump_std_streams(void)
{
    unsigned int i;

    pthread_mutex_lock( &std_stream_mutex );
    for (i = 0; i < sizeof(std_streams) / sizeof(std_streams[0]); i++)
    {
        struct std_stream *stream = &std_streams[i];
        struct stat st;
        int rc;

        std_stream_lines_emit( &stream->lines, std_stream_log, stream );
        /* Plain stat() of a file still open for writing fails (EIO in console-3);
         * record the file system's result code and the fallback Wine now uses. */
        errno = 0;
        rc = stat( stream->path, &st );
        log_line( "[STDIO] %s bytes=%llu lines=%u; stat while open: rc=%d errno=%d fs=0x%x; open-file stat=%d",
                  stream->tag, stream->lines.bytes, stream->lines.lines, rc, errno,
                  rc ? (unsigned int)fsdevGetLastResult() : 0, horizon_stat_open_file( stream->path, &st ) );
    }
    pthread_mutex_unlock( &std_stream_mutex );
}

/* Present only in runtimes linked with the Box64 interpreter. */
extern ULONGLONG wine_nx_box64_executed_total __attribute__((weak));
extern ULONGLONG wine_nx_box64_runs_total __attribute__((weak));

/* The clock rates the console runs at, in MHz: CPU, GPU and memory (EMC),
 * read through clkrst (system 8.0.0 and later) and never set. A log
 * then says whether the run was docked, handheld or overclocked (sys-clk).
 * Reading is a few requests to pcv, made from the log flusher. */
static int runtime_clocks_off;

static Result runtime_read_clocks( unsigned int mhz[3] )
{
    static const PcvModuleId modules[3] = { PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC };
    Result rc = clkrstInitialize();
    unsigned int i;

    if (R_FAILED( rc )) return rc;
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
    return rc;
}

/* [CLOCKS] once, as a program starts, with how long the reading took; a
 * refusal is said once and the clocks are left alone from then on. */
static void runtime_log_clocks(void)
{
    unsigned int mhz[3] = {0};
    u64 start = armGetSystemTick();
    Result rc = runtime_read_clocks( mhz );
    unsigned long long us = armTicksToNs( armGetSystemTick() - start ) / 1000;

    if (R_FAILED( rc ))
    {
        runtime_clocks_off = 1;
        log_line( "[CLOCKS] not read: clkrst rc=%#x; this log has no clock rates", rc );
        return;
    }
    log_line( "[CLOCKS] cpu=%u MHz gpu=%u MHz mem=%u MHz (read in %llu us)", mhz[0], mhz[1], mhz[2], us );
}

/* " clk_mhz=cpu/gpu/mem" for a [PROGRESS] line, or nothing. */
static void runtime_format_clocks( char *buffer, size_t size )
{
    unsigned int mhz[3] = {0};
    Result rc;

    buffer[0] = 0;
    if (runtime_clocks_off) return;
    if (R_FAILED( rc = runtime_read_clocks( mhz ) ))
    {
        runtime_clocks_off = 1;
        log_line( "[CLOCKS] not read: clkrst rc=%#x; no more clock rates in [PROGRESS]", rc );
        return;
    }
    snprintf( buffer, size, " clk_mhz=%u/%u/%u", mhz[0], mhz[1], mhz[2] );
}

/* Which parts this build is made of, all from CMake (autorun_version.h): a log
 * from a log then says what it was run with without asking. */
static void runtime_log_versions(void)
{
    char release[96];

    /* A release's own tag, or V<n>+ for a build made after release n. */
    if (AUTORUN_BUILD_TAG[0]) snprintf( release, sizeof(release), "%s", AUTORUN_BUILD_TAG );
    else snprintf( release, sizeof(release), "V%u+", AUTORUN_RELEASE_NUMBER );
    log_line( "[VERSIONS] autorun=%s commit=%s runtime=%s wine=%s fex=%s box64=%s mesa=%s libnx=%s switch-dev=%s",
              release, AUTORUN_COMMIT[0] ? AUTORUN_COMMIT : "unknown", WINE_NX_RUNTIME_BUILD, AUTORUN_WINE_VERSION,
#ifdef WINE_NX_FEX
              AUTORUN_FEX_VERSION,
#else
              "none",
#endif
              AUTORUN_BOX64_VERSION,
#ifdef WINE_NX_MESA_SWITCH
              AUTORUN_MESA_REVISION,
#else
              "devkitPro",
#endif
              AUTORUN_LIBNX_REVISION, AUTORUN_SWITCH_DEV );
}

/* Every frame drawn so far, the sum [PROGRESS] frames= gives, for the frames a
 * second in [CORES] (thread_profile.c, spread_measure): without the presenter's
 * lock, as the stall watch reads it. The presenter stops while an OpenGL or
 * Vulkan surface has the screen (wine_nx_gl_acquire_window). */
unsigned int wine_nx_frames_now(void)
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));

    return __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) +
           (&wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +
           wine_nx_compositor_frames_fast() +
           (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
}

/* Vulkan since the previous [PROGRESS] line (dlls/win32u/vulkan.c): frames
 * presented and the time in the driver's present and acquire, only when there
 * were frames, so a game on a loading screen made with GDI says nothing. Then,
 * only when there were any, pipelines and shader modules made and their time,
 * and the shaders NVK's compiler turned into GPU code (source/shader_compile.c):
 * a stutter on a new effect shows as vk_pipeline_ms in the line it falls in,
 * and a second run with DXVK's caches warm should show less of it. */
struct runtime_vk_counts
{
    unsigned int presents, pipelines, modules, shaders;
    unsigned long long present_ns, acquire_ns, pipeline_ns, module_ns, shader_ns, record_ns;
};

static int runtime_format_vk( char *buffer, size_t size, const struct runtime_vk_counts *now,
                              struct runtime_vk_counts *last )
{
    unsigned int presents = now->presents - last->presents, pipelines = now->pipelines - last->pipelines;
    unsigned int modules = now->modules - last->modules, shaders = now->shaders - last->shaders;
    int len = 0;

    buffer[0] = 0;
    if (presents)
        len = snprintf( buffer, size, " vk_presents=%u vk_present_ms=%llu vk_acquire_ms=%llu", presents,
                        (now->present_ns - last->present_ns) / 1000000,
                        (now->acquire_ns - last->acquire_ns) / 1000000 );
    if ((pipelines || modules || shaders) && len >= 0 && (size_t)len < size)
        len += snprintf( buffer + len, size - len,
                         " vk_pipelines=%u vk_pipeline_ms=%llu vk_modules=%u vk_module_ms=%llu"
                         " nak_shaders=%u nak_ms=%llu", pipelines,
                         (now->pipeline_ns - last->pipeline_ns) / 1000000, modules,
                         (now->module_ns - last->module_ns) / 1000000, shaders,
                         (now->shader_ns - last->shader_ns) / 1000000 );
    /* The recorder of pipelines on the game's threads (nx_pipeline_record.c):
     * what pipeline-record costs the game, against vk_pipeline_ms. */
    if (now->record_ns != last->record_ns && len >= 0 && (size_t)len < size)
        len += snprintf( buffer + len, size - len, " rec_us=%llu", (now->record_ns - last->record_ns) / 1000 );
    *last = *now;
    return len;
}

/* [FEXSTAT], after [PROGRESS]: what FEX did since the last line, summed over
 * its threads (fex_unix.c, wine_nx_fex_stats_total; FEX_PROFILESTATS). jit=
 * blocks compiled and jit_ms= the time in it; l1_miss= lookups translated
 * code could not end in its thread's L1 and took to FEX's C code -- L2 is
 * off by default, so each searched the block map (L3); rlock_ms= the time
 * taking the lookup cache's lock for them, timed in one of 64 and scaled
 * back here (WINE_NX_FEX_STAT_READ_LOCK_SAMPLE), wlock_ms= for new blocks; smc=
 * code found written over; f80= x87 operations in 80-bit soft-float helpers
 * (full precision, or what the reduced path cannot take); sigbus= unaligned
 * atomics fixed up; exc_ms= time in FEX's exception entry. over= the seconds
 * the line covers; threads= counted now, refused= threads that found no room.
 * FEX's times are counter ticks, 19.2 a microsecond: tenths of a millisecond
 * are ticks / 1920. Nothing while FEX has never counted. */
static int runtime_format_fexstat( char *buffer, size_t size, const uint64_t *now, uint64_t *last, int threads,
                                   unsigned int refused, unsigned long long over )
{
    uint64_t d[WINE_NX_FEX_STAT_COUNT];
    unsigned int i;
    int len;

    buffer[0] = 0;
    if (threads < 0) return 0;
    for (i = 0; i < WINE_NX_FEX_STAT_COUNT; i++) d[i] = now[i] - last[i];
#define TENTHS_MS(ticks) (unsigned long long)((ticks) / 19200), (unsigned long long)((ticks) / 1920 % 10)
    len = snprintf( buffer, size, "[FEXSTAT] over=%llus threads=%d jit=%llu jit_ms=%llu.%llu l1_miss=%llu "
                    "rlock_ms=%llu.%llu wlock_ms=%llu.%llu smc=%llu f80=%llu sigbus=%llu exc_ms=%llu.%llu",
                    over, threads, (unsigned long long)d[WINE_NX_FEX_STAT_JIT_COUNT],
                    TENTHS_MS( d[WINE_NX_FEX_STAT_JIT_TIME] ), (unsigned long long)d[WINE_NX_FEX_STAT_CACHE_MISS],
                    TENTHS_MS( d[WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME] * WINE_NX_FEX_STAT_READ_LOCK_SAMPLE ),
                    TENTHS_MS( d[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME] ),
                    (unsigned long long)d[WINE_NX_FEX_STAT_SMC], (unsigned long long)d[WINE_NX_FEX_STAT_FLOAT_FALLBACK],
                    (unsigned long long)d[WINE_NX_FEX_STAT_SIGBUS], TENTHS_MS( d[WINE_NX_FEX_STAT_SIGNAL_TIME] ) );
#undef TENTHS_MS
    if (refused && len > 0 && (size_t)len < size)
        len += snprintf( buffer + len, size - len, " refused=%u", refused );
    memcpy( last, now, sizeof(*last) * WINE_NX_FEX_STAT_COUNT );
    return len;
}

/* Guest instruction throughput since the previous report. */
static void runtime_report_interpreter(void)
{
    static ULONGLONG last_executed, last_runs;
    static u64 last_tick;
    ULONGLONG executed, runs;
    u64 now = armGetSystemTick();
    double seconds;

    if (!wine_nx_runtime_verbose)
    {
        /* Report progress every 10 seconds, or a heartbeat every 30 when idle. */
        extern unsigned int wine_nx_file_reads __attribute__((weak));
        extern unsigned long long wine_nx_file_read_100ns __attribute__((weak));
        extern unsigned int wine_nx_syscalls __attribute__((weak));
        extern unsigned int wine_nx_audio_underruns __attribute__((weak));
        extern void wine_nx_audio_report( char *buffer, size_t size ) __attribute__((weak));
        extern unsigned int wine_nx_sd_reads, wine_nx_sd_hits;
        extern unsigned long long wine_nx_sd_read_ns, wine_nx_sd_bytes;
        extern unsigned int wine_nx_sd_writes, wine_nx_sd_writes_held;
        extern unsigned long long wine_nx_sd_write_ns;
        extern unsigned int wine_nx_sd_stats, wine_nx_sd_stat_hits, wine_nx_sd_flush_jump, wine_nx_sd_flush_path,
                            wine_nx_sd_flush_end, wine_nx_sd_flush_close, wine_nx_sd_flush_timer;
        extern unsigned long long wine_nx_file_read_bytes __attribute__((weak));
        extern unsigned int wine_nx_sd_cache_mb( void );
        extern void wine_nx_sd_cache_report( char *buffer, size_t size );
        extern unsigned int wine_nx_usb_reads __attribute__((weak));
        extern unsigned int wine_nx_usb_sectors __attribute__((weak));
        extern unsigned int wine_nx_usb_cache_hits __attribute__((weak));
        extern unsigned int wine_nx_usb_failures __attribute__((weak));
        extern unsigned long long wine_nx_usb_read_ns __attribute__((weak));
        extern unsigned int wine_nx_gl_swaps __attribute__((weak)), wine_nx_gl_calls __attribute__((weak));
        extern unsigned int wine_nx_vk_presents __attribute__((weak));
        extern unsigned long long wine_nx_vk_present_ns __attribute__((weak));
        extern unsigned long long wine_nx_vk_acquire_ns __attribute__((weak));
        extern unsigned int wine_nx_vk_pipelines __attribute__((weak));
        extern unsigned int wine_nx_vk_shader_modules __attribute__((weak));
        extern unsigned long long wine_nx_vk_pipeline_ns __attribute__((weak));
        extern unsigned long long wine_nx_vk_shader_module_ns __attribute__((weak));
        extern unsigned long long wine_nx_vk_record_ns __attribute__((weak));
        extern unsigned int wine_nx_nak_shaders __attribute__((weak));
        extern unsigned long long wine_nx_nak_shader_ns __attribute__((weak));
        extern int wine_nx_mesa_cache_progress( char *buffer, size_t size ) __attribute__((weak));
        static struct runtime_vk_counts last_vk;
        struct runtime_vk_counts vk_now = {0};
        extern unsigned int wine_nx_gl_persistent_failures __attribute__((weak));
        extern unsigned long long wine_nx_gl_swap_time __attribute__((weak)), wine_nx_gl_call_time __attribute__((weak));
        extern unsigned long long wine_nx_gl_copy_bytes __attribute__((weak));
        extern void wine_nx_gl_profile( char *buffer, size_t size ) __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_fence_wait_ns __attribute__((weak));
        extern unsigned int wine_nx_nouveau_tex_direct __attribute__((weak)), wine_nx_nouveau_tex_staging __attribute__((weak));
        extern unsigned int wine_nx_nouveau_buf_readback __attribute__((weak)), wine_nx_nouveau_fence_waits __attribute__((weak));
        extern unsigned int wine_nx_nouveau_pinned_buffers __attribute__((weak));
        extern unsigned int wine_nx_nouveau_wrap_result __attribute__((weak));
        extern unsigned int wine_nx_nouveau_bo_new __attribute__((weak)), wine_nx_nouveau_bo_reused __attribute__((weak));
        extern unsigned int wine_nx_nouveau_bo_evicted __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_bo_new_ns __attribute__((weak));
        extern unsigned int wine_nx_nouveau_cache_cleans __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_cache_clean_ns __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_cache_clean_bytes __attribute__((weak));
        extern unsigned int wine_nx_gl_explicit_flushes __attribute__((weak));
        extern int wine_nx_gl_pinned_memory __attribute__((weak));
        extern unsigned int wine_nx_syscall_counts[] __attribute__((weak));
        extern unsigned long long wine_nx_syscall_ticks[] __attribute__((weak));
        extern unsigned long long wine_nx_syscall_work_calls __attribute__((weak));
        extern unsigned long long wine_nx_syscall_work_ticks __attribute__((weak));
        extern int wine_nx_fex_stats_total( uint64_t *total, unsigned int *refused ) __attribute__((weak));
        static unsigned int calls, last_reads = ~0u, last_frames = ~0u;
        static unsigned int last_usb_reads = ~0u, last_usb_hits = ~0u;
        static u64 start;
        unsigned int reads = &wine_nx_file_reads ? __atomic_load_n( &wine_nx_file_reads, __ATOMIC_RELAXED ) : 0;
        unsigned int usb_reads = &wine_nx_usb_reads ?
                                 __atomic_load_n( &wine_nx_usb_reads, __ATOMIC_RELAXED ) : 0;
        unsigned int usb_hits = &wine_nx_usb_cache_hits ?
                                __atomic_load_n( &wine_nx_usb_cache_hits, __ATOMIC_RELAXED ) : 0;
        unsigned int gl_frames = &wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0;
        unsigned int frames = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) + gl_frames +
                              wine_nx_compositor_frames() +
                              (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
        unsigned long long read_ms = &wine_nx_file_read_100ns
                                     ? __atomic_load_n( &wine_nx_file_read_100ns, __ATOMIC_RELAXED ) / 10000 : 0;
        unsigned int syscalls = &wine_nx_syscalls ? __atomic_load_n( &wine_nx_syscalls, __ATOMIC_RELAXED ) : 0;
        char native[384] = "", gl[512] = "", vk[320] = "", clk[48] = "", audio[32] = "", systop[160] = "", usb[128] = "";
        char sd[288] = "", pace[80] = "";

        if (!start) start = now;
        if (++calls % 2) return;
        if (reads == last_reads && frames == last_frames && usb_reads == last_usb_reads &&
            usb_hits == last_usb_hits && calls % 6) return;
        last_reads = reads;
        last_frames = frames;
        last_usb_reads = usb_reads;
        last_usb_hits = usb_hits;
        /* The three system calls made most since the last line, as id:calls: a
         * program's busy loop shows here without verbose traces. With the
         * time in their handlers, "@us" a call: what each costs. */
        if (wine_nx_syscall_counts)
        {
            static unsigned int last_counts[0x2000];
            static unsigned long long last_ticks[0x2000];
            unsigned int best_id[3] = {0}, best_n[3] = {0}, id, k, j;
            unsigned long long best_ticks[3] = {0};
            int len;

            for (id = 0; id < 0x2000; id++)
            {
                unsigned int count = __atomic_load_n( &wine_nx_syscall_counts[id], __ATOMIC_RELAXED );
                unsigned int n = count - last_counts[id];
                unsigned long long ticks = 0;

                last_counts[id] = count;
                if (wine_nx_syscall_ticks)
                {
                    unsigned long long all = __atomic_load_n( &wine_nx_syscall_ticks[id], __ATOMIC_RELAXED );

                    ticks = all - last_ticks[id];
                    last_ticks[id] = all;
                }
                for (k = 0; k < 3; k++)
                {
                    if (n <= best_n[k]) continue;
                    for (j = 2; j > k; j--)
                    {
                        best_n[j] = best_n[j - 1];
                        best_id[j] = best_id[j - 1];
                        best_ticks[j] = best_ticks[j - 1];
                    }
                    best_n[k] = n;
                    best_id[k] = id;
                    best_ticks[k] = ticks;
                    break;
                }
            }
            len = snprintf( systop, sizeof(systop), " sys_top=" );
            for (k = 0; k < 3 && best_n[k] && len > 0 && len < (int)sizeof(systop); k++)
            {
                /* 19.2 ticks a microsecond: tenths of a microsecond a call. */
                unsigned long long tenths = best_ticks[k] * 100 / 192 / best_n[k];

                len += snprintf( systop + len, sizeof(systop) - len, "%s%x:%u", k ? "," : "", best_id[k], best_n[k] );
                if (wine_nx_syscall_ticks && len > 0 && len < (int)sizeof(systop))
                    len += snprintf( systop + len, sizeof(systop) - len, "@%llu.%lluus", tenths / 10, tenths % 10 );
            }
            if (!best_n[0]) systop[0] = 0;
        }
        /* Before it, what a call that does not wait costs by itself, in
         * tenths of a microsecond (signal_arm64.c, wine_nx_syscall_work_calls):
         * the waits last as long as what they wait for. */
        if (&wine_nx_syscall_work_calls && &wine_nx_syscall_work_ticks)
        {
            static unsigned long long last_work_calls, last_work_ticks;
            unsigned long long work_calls = __atomic_load_n( &wine_nx_syscall_work_calls, __ATOMIC_RELAXED );
            unsigned long long work_ticks = __atomic_load_n( &wine_nx_syscall_work_ticks, __ATOMIC_RELAXED );
            unsigned long long n = work_calls - last_work_calls, ticks = work_ticks - last_work_ticks;

            last_work_calls = work_calls;
            last_work_ticks = work_ticks;
            if (n)
            {
                unsigned long long tenths = ticks * 100 / 192 / n;
                char head[40];
                size_t used = strlen( systop ), size;

                size = snprintf( head, sizeof(head), " sys_us=%llu.%llu", tenths / 10, tenths % 10 );
                if (size < sizeof(head) && used + size < sizeof(systop))
                {
                    memmove( systop + size, systop, used + 1 );
                    memcpy( systop, head, size );
                }
            }
        }
#ifdef WINE_NX_BOX64_DYNAREC
        {
            extern unsigned long long wine_nx_box64_native_entries;
            extern unsigned int wine_nx_box64_block_tests;
            extern unsigned int wine_nx_box64_invalidations, wine_nx_box64_marked_lookups;
            extern unsigned int wine_nx_box64_callret_clean, wine_nx_box64_callret_dirty;
            extern unsigned int wine_nx_box64_translator_locks, wine_nx_box64_inline_unix_calls;
            extern uint64_t wine_nx_box64_dynarec_bytes, wine_nx_box64_arena_bytes;
            extern uint64_t wine_nx_box64_code_translated;
            extern unsigned int wine_nx_box64_purges, wine_nx_box64_purged_blocks;
            extern unsigned long long wine_nx_box64_purged_bytes, wine_nx_box64_purge_ns;
            /* code_mb is the translated code held now over the code memory the
             * kernel gave, and code_all_mb every byte ever translated: apart
             * they say how much of an arena is blocks the run still uses and
             * how much passed through it. */
            snprintf( native, sizeof(native), " native_entries=%llu block_tests=%u invalidations=%u marked_lookups=%u"
                      " callret_clean=%u callret_dirty=%u translator_locks=%u inline_unix=%u code_mb=%llu/%llu"
                      " code_all_mb=%llu purged=%u/%u/%lluMB/%llums",
                      __atomic_load_n( &wine_nx_box64_native_entries, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_block_tests, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_invalidations, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_marked_lookups, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_callret_clean, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_callret_dirty, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_translator_locks, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_inline_unix_calls, __ATOMIC_RELAXED ),
                      (unsigned long long)(__atomic_load_n( &wine_nx_box64_dynarec_bytes, __ATOMIC_RELAXED ) >> 20),
                      (unsigned long long)(wine_nx_box64_arena_bytes >> 20),
                      (unsigned long long)(__atomic_load_n( &wine_nx_box64_code_translated, __ATOMIC_RELAXED ) >> 20),
                      /* purges, the blocks they gave back, those blocks' size and the time spent */
                      __atomic_load_n( &wine_nx_box64_purges, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_purged_blocks, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_purged_bytes, __ATOMIC_RELAXED ) >> 20,
                      __atomic_load_n( &wine_nx_box64_purge_ns, __ATOMIC_RELAXED ) / 1000000 );
        }
#endif
        /* OpenGL: frames swapped and the time in eglSwapBuffers, calls into opengl32's unix
         * side and their time, megabytes copied to 32-bit buffer mappings, persistent
         * mappings refused, whether pinned memory works (1), was refused (-1) or is not
         * needed because a 32-bit address space keeps every mapping below 4 GB (2),
         * and the slowest opengl32 functions of the last 10 seconds. */
        if (gl_frames || (&wine_nx_gl_calls && wine_nx_gl_calls))
        {
            int len = snprintf( gl, sizeof(gl), " gl_frames=%u swap_ms=%llu gl_calls=%u gl_ms=%llu copy_mb=%llu persistent_fail=%u pinned=%d",
                                gl_frames, __atomic_load_n( &wine_nx_gl_swap_time, __ATOMIC_RELAXED ) / 10000,
                                __atomic_load_n( &wine_nx_gl_calls, __ATOMIC_RELAXED ),
                                __atomic_load_n( &wine_nx_gl_call_time, __ATOMIC_RELAXED ) / 10000,
                                (&wine_nx_gl_copy_bytes ? __atomic_load_n( &wine_nx_gl_copy_bytes, __ATOMIC_RELAXED ) : 0) >> 20,
                                &wine_nx_gl_persistent_failures ? wine_nx_gl_persistent_failures : 0,
                                &wine_nx_gl_pinned_memory ? wine_nx_gl_pinned_memory : 0 );
            /* Mesa's nouveau: texture transfers mapped in place or through staging
             * buffers, buffer reads through a GPU copy, waits for the GPU with their
             * time, pinned buffers created and nvservices' last refusal to pin. */
            if (&wine_nx_nouveau_tex_direct && len > 0 && len < (int)sizeof(gl))
                len += snprintf( gl + len, sizeof(gl) - len,
                                 " tex_direct=%u tex_staging=%u buf_readback=%u fence_waits=%u fence_ms=%llu pinned_bufs=%u pin_rc=%#x",
                                 wine_nx_nouveau_tex_direct, wine_nx_nouveau_tex_staging,
                                 wine_nx_nouveau_buf_readback, wine_nx_nouveau_fence_waits,
                                 wine_nx_nouveau_fence_wait_ns / 1000000,
                                 &wine_nx_nouveau_pinned_buffers ? wine_nx_nouveau_pinned_buffers : 0,
                                 &wine_nx_nouveau_wrap_result ? wine_nx_nouveau_wrap_result : 0 );
            /* Buffer objects created for the GPU, taken from the reuse cache instead,
             * destroyed to make room in it, and the time creating them (each costs a
             * heap block and nvservices calls). */
            if (&wine_nx_nouveau_bo_new && len > 0 && len < (int)sizeof(gl))
                len += snprintf( gl + len, sizeof(gl) - len,
                                 " bo_new=%u bo_reuse=%u bo_evict=%u bo_ms=%llu pin_cached=%d cleans=%u clean_ms=%llu clean_mb=%llu range_flushes=%u",
                                 wine_nx_nouveau_bo_new, wine_nx_nouveau_bo_reused,
                                 &wine_nx_nouveau_bo_evicted ? wine_nx_nouveau_bo_evicted : 0,
                                 wine_nx_nouveau_bo_new_ns / 1000000,
                                 &wine_nx_nouveau_pin_cached ? wine_nx_nouveau_pin_cached : 0,
                                 &wine_nx_nouveau_cache_cleans ? wine_nx_nouveau_cache_cleans : 0,
                                 &wine_nx_nouveau_cache_clean_ns ? wine_nx_nouveau_cache_clean_ns / 1000000 : 0,
                                 &wine_nx_nouveau_cache_clean_bytes ? wine_nx_nouveau_cache_clean_bytes / (1024 * 1024) : 0,
                                 &wine_nx_gl_explicit_flushes ? wine_nx_gl_explicit_flushes : 0 );
            if (&wine_nx_gl_profile && len > 0 && len < (int)sizeof(gl)) wine_nx_gl_profile( gl + len, sizeof(gl) - len );
        }
        if (&wine_nx_vk_presents) vk_now.presents = __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED );
        if (&wine_nx_vk_present_ns)
            vk_now.present_ns = __atomic_load_n( &wine_nx_vk_present_ns, __ATOMIC_RELAXED );
        if (&wine_nx_vk_acquire_ns)
            vk_now.acquire_ns = __atomic_load_n( &wine_nx_vk_acquire_ns, __ATOMIC_RELAXED );
        if (&wine_nx_vk_pipelines)
        {
            vk_now.pipelines = __atomic_load_n( &wine_nx_vk_pipelines, __ATOMIC_RELAXED );
            vk_now.pipeline_ns = __atomic_load_n( &wine_nx_vk_pipeline_ns, __ATOMIC_RELAXED );
            vk_now.modules = __atomic_load_n( &wine_nx_vk_shader_modules, __ATOMIC_RELAXED );
            vk_now.module_ns = __atomic_load_n( &wine_nx_vk_shader_module_ns, __ATOMIC_RELAXED );
        }
        if (&wine_nx_vk_record_ns) vk_now.record_ns = __atomic_load_n( &wine_nx_vk_record_ns, __ATOMIC_RELAXED );
        if (&wine_nx_nak_shaders)
        {
            vk_now.shaders = __atomic_load_n( &wine_nx_nak_shaders, __ATOMIC_RELAXED );
            vk_now.shader_ns = __atomic_load_n( &wine_nx_nak_shader_ns, __ATOMIC_RELAXED );
        }
        runtime_format_vk( vk, sizeof(vk), &vk_now, &last_vk );
        /* Mesa's shader cache: given to keep and not written yet. */
        if (&wine_nx_mesa_cache_progress) wine_nx_mesa_cache_progress( vk + strlen( vk ), sizeof(vk) - strlen( vk ) );
        runtime_format_clocks( clk, sizeof(clk) );
        /* The card's requests by size, how many went out together, waits for
         * the cache's lock and reading ahead (sd_cache.c). */
        wine_nx_sd_cache_report( sd, sizeof(sd) );
        /* Gaps in playback: audout ran out of queued frames. */
        if (&wine_nx_audio_underruns && wine_nx_audio_underruns)
            snprintf( audio, sizeof(audio), " audio_under=%u",
                      __atomic_load_n( &wine_nx_audio_underruns, __ATOMIC_RELAXED ) );
        if (usb_reads || usb_hits)
            snprintf( usb, sizeof(usb), " usb_reads=%u usb_sectors=%u usb_ms=%llu usb_hits=%u usb_fail=%u",
                      usb_reads,
                      &wine_nx_usb_sectors ? __atomic_load_n( &wine_nx_usb_sectors, __ATOMIC_RELAXED ) : 0,
                      &wine_nx_usb_read_ns ?
                          __atomic_load_n( &wine_nx_usb_read_ns, __ATOMIC_RELAXED ) / 1000000 : 0,
                      usb_hits,
                      &wine_nx_usb_failures ?
                          __atomic_load_n( &wine_nx_usb_failures, __ATOMIC_RELAXED ) : 0 );
        struct mallinfo heap;
        unsigned long long heap_free;

        runtime_report_memory( &heap, &heap_free );

        /* read_mb is what the program asked for and sd_mb what the card gave:
         * apart they say whether a run is reading a lot or reading the same
         * bytes again, which the request counts alone cannot. cache_mb is what
         * the cache holds, which follows the heap the game leaves free. */
        {
            u64 gap = __atomic_exchange_n( &frame_gap_max, 0, __ATOMIC_RELAXED );
            unsigned int slow = __atomic_exchange_n( &frame_slow, 0, __ATOMIC_RELAXED );
            unsigned int hitch = __atomic_exchange_n( &frame_hitch, 0, __ATOMIC_RELAXED );

            if (gap) snprintf( pace, sizeof(pace), " frame_max_ms=%llu slow=%u hitch=%u",
                               (unsigned long long)(armTicksToNs( gap ) / 1000000), slow, hitch );
        }
        log_line( "[PROGRESS] %llus reads=%u read_ms=%llu read_mb=%llu sd_reads=%u sd_ms=%llu sd_mb=%llu "
                  "sd_writes=%u sd_write_ms=%llu writes_held=%u sd_stats=%u stat_hits=%u flushes=%u/%u/%u/%u/%u "
                  "cache_hits=%u cache_mb=%u syscalls=%u "
                  "frames=%u%s heap_used_mb=%llu heap_free_mb=%llu%s%s%s%s%s%s%s%s",
                  (unsigned long long)(armTicksToNs( now - start ) / 1000000000ull), reads, read_ms,
                  &wine_nx_file_read_bytes
                      ? __atomic_load_n( &wine_nx_file_read_bytes, __ATOMIC_RELAXED ) >> 20 : 0,
                  __atomic_load_n( &wine_nx_sd_reads, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_read_ns, __ATOMIC_RELAXED ) / 1000000,
                  __atomic_load_n( &wine_nx_sd_bytes, __ATOMIC_RELAXED ) >> 20,
                  __atomic_load_n( &wine_nx_sd_writes, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_write_ns, __ATOMIC_RELAXED ) / 1000000,
                  __atomic_load_n( &wine_nx_sd_writes_held, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stats, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stat_hits, __ATOMIC_RELAXED ),
                  wine_nx_sd_flush_jump, wine_nx_sd_flush_path, wine_nx_sd_flush_end,
                  wine_nx_sd_flush_close, wine_nx_sd_flush_timer,
                  __atomic_load_n( &wine_nx_sd_hits, __ATOMIC_RELAXED ), wine_nx_sd_cache_mb(), syscalls, frames, pace,
                  (unsigned long long)heap.uordblks >> 20, heap_free >> 20, clk, systop, native, gl, vk, audio, usb, sd );
        if (wine_nx_fex_stats_total)
        {
            static uint64_t last_fex[WINE_NX_FEX_STAT_COUNT];
            static u64 last_fex_tick;
            uint64_t fex_now[WINE_NX_FEX_STAT_COUNT];
            unsigned int refused;
            char fex_line[288];
            int threads = wine_nx_fex_stats_total( fex_now, &refused );

            if (!last_fex_tick) last_fex_tick = start;
            if (runtime_format_fexstat( fex_line, sizeof(fex_line), fex_now, last_fex, threads, refused,
                                        armTicksToNs( now - last_fex_tick ) / 1000000000ull ) > 0)
            {
                log_line( "%s", fex_line );
                last_fex_tick = now;
            }
        }
        {
            /* Looking up names that are not there (file.c, find_file_in_dir):
             * whether the card ignores case, how many lookups it answered
             * alone, and what reading directories for a name still costs; then
             * the directories sd_cache.c listed to answer "not there" itself.
             * Totals since the start, printed when they move. */
            extern void wine_nx_files_report( char *buffer, size_t size ) __attribute__((weak));
            extern void wine_nx_sd_dir_report( char *buffer, size_t size );
            static char last_files[320];
            char files[320];

            if (wine_nx_files_report)
            {
                wine_nx_files_report( files, sizeof(files) );
                wine_nx_sd_dir_report( files + strlen( files ), sizeof(files) - strlen( files ) );
                if (strcmp( files, last_files ))
                {
                    log_line( "[FILES] %s", files );
                    strcpy( last_files, files );
                }
            }
        }
        {
            extern void wine_nx_thread_report( void );
            extern void horizon_memory_pool_stats( char *buffer, size_t size );
            char pool_stats[512];  /* ~380 characters with large counts */
            horizon_memory_pool_stats( pool_stats, sizeof(pool_stats) );
            log_line( "%s", pool_stats );
            if (wine_nx_audio_report)
            {
                char audio_line[512];
                wine_nx_audio_report( audio_line, sizeof(audio_line) );
                if (audio_line[0]) log_line( "%s", audio_line );
            }
            wine_nx_thread_report();
        }
        return;
    }

#ifdef WINE_NX_BOX64_DYNAREC
    {
        extern unsigned long long wine_nx_box64_native_entries;
        extern uint64_t wine_nx_box64_dynarec_bytes;
        static unsigned long long last_entries = ~0ull;
        unsigned long long entries = __atomic_load_n( &wine_nx_box64_native_entries, __ATOMIC_RELAXED );

        /* Nothing to report in the launcher or once the program has parked. */
        if (entries != last_entries)
            log_line( "[DYNAREC] native_entries=%llu emitted_bytes=%llu", entries,
                      (unsigned long long)__atomic_load_n( &wine_nx_box64_dynarec_bytes, __ATOMIC_RELAXED ) );
        last_entries = entries;
    }
#endif
    if (!&wine_nx_box64_executed_total || !&wine_nx_box64_runs_total) return;
    executed = __atomic_load_n( &wine_nx_box64_executed_total, __ATOMIC_RELAXED );
    runs = __atomic_load_n( &wine_nx_box64_runs_total, __ATOMIC_RELAXED );
    if (last_tick && executed != last_executed)
    {
        seconds = armTicksToNs( now - last_tick ) / 1e9;
        log_line( "[BOX64] instructions=%llu (%.2fM/s) runs=%llu (%.0f/s)",
                  executed, (executed - last_executed) / seconds / 1e6,
                  runs, (runs - last_runs) / seconds );
    }
    last_executed = executed;
    last_runs = runs;
    last_tick = now;
}

/* [KMAP], every 30 s beside [MEMUSE]: the process's memory as the kernel has
 * it, by memory type (svcQueryMemory, MemoryInfo.type & 0xff: 5 Heap, 4/3
 * code, 9 ModuleCodeMutable, 11 MappedMemory, 12 ThreadLocal, 14 TransferMem,
 * 6 SharedMem, 1 Io, 10/17/18 IPC buffers, 21 CodeWritable ...), and what of
 * it a device has mapped (MemAttr_IsDeviceMapped: the GPU) or IPC has.
 * Mewgenics ran out with ~400 MB outside the program's pages and nothing
 * saying whose -- the GPU driver's, Wine's, the modules'; the
 * Vulkan counter of win32u never moved there. Read only, no lock of ours;
 * tens of thousands of regions take some milliseconds. */
static int runtime_kernel_map( char *line, size_t size )
{
    static u64 last;
    unsigned long long by_type[32] = { 0 }, device = 0, ipc = 0, borrowed = 0, uncached = 0;
    u64 start = armGetSystemTick(), addr = 0;
    unsigned int regions = 0, i;
    size_t len;

    if (last && armTicksToNs( start - last ) < 29000000000ull) return 0;
    last = start;
    while (regions < 400000)
    {
        MemoryInfo info;
        u32 page_info;
        u64 end;

        if (R_FAILED( svcQueryMemory( &info, &page_info, addr ) ) || !info.size) break;
        regions++;
        if ((info.type & 0xff) != MemType_Unmapped && (info.type & 0xff) != MemType_Reserved)
        {
            by_type[(info.type & 0xff) & 31] += info.size;
            if (info.attr & MemAttr_IsDeviceMapped) device += info.size;
            if (info.attr & MemAttr_IsIpcMapped) ipc += info.size;
            if (info.attr & MemAttr_IsBorrowed) borrowed += info.size;
            if (info.attr & MemAttr_IsUncached) uncached += info.size;
        }
        end = info.addr + info.size;
        if (end <= addr) break;   /* the top of the address space */
        addr = end;
    }
    len = snprintf( line, size, "[KMAP] mb by type:" );
    for (i = 0; i < 32 && len < size; i++)
        if (by_type[i] >> 20) len += snprintf( line + len, size - len, " t%u=%llu", i, by_type[i] >> 20 );
    if (len < size)
        snprintf( line + len, size - len, "; device_mb=%llu ipc_mb=%llu borrowed_mb=%llu uncached_mb=%llu "
                  "regions=%u walk_ms=%llu", device >> 20, ipc >> 20, borrowed >> 20, uncached >> 20, regions,
                  armTicksToNs( armGetSystemTick() - start ) / 1000000 );
    return 1;
}

/* [MEMUSE], with [FILEPAGE] and [CMEM] beside it: who holds the memory. Every
 * 10 s with [PROGRESS], and at once when memory is refused
 * (runtime_memory_report_due). heap_out and free_out, if given, get what the
 * heap said, for [PROGRESS]. */
static void runtime_report_memory( struct mallinfo *heap_out, unsigned long long *free_out )
{
    /* The libnx heap backs everything: Wine's guest memory, the GPU's
     * buffers and translated code. Under a 32-bit address space it is only
     * the heap region (1 GiB, or 2 GiB without the alias region). Free is
     * what malloc holds unused plus what it has not taken from the heap. */
    extern char *fake_heap_start, *fake_heap_end;
    struct mallinfo heap = mallinfo();
    unsigned long long heap_size = (unsigned long long)(fake_heap_end - fake_heap_start);
    unsigned long long heap_free = heap.fordblks + (heap_size > heap.arena ? heap_size - heap.arena : 0);

    {
        /* Who holds the heap: the program's pages (Wine's page pools), its
         * Vulkan memory (DXVK's, through win32u), our card cache, and the
         * rest -- the GPU driver's own buffers and shader compiles, FEX's
         * translated code, Wine itself, modules and thread stacks. */
        extern unsigned long long horizon_memory_program_bytes(void) __attribute__((weak));
        extern unsigned long long wine_nx_vulkan_live_bytes(void) __attribute__((weak));
        extern unsigned long long horizon_memory_pool_free_bytes(void) __attribute__((weak));
        extern unsigned int wine_nx_sd_cache_mb( void );
        unsigned long long used = heap_size > heap_free ? heap_size - heap_free : 0;
        unsigned long long program = horizon_memory_program_bytes ? horizon_memory_program_bytes() : 0;
        unsigned long long vulkan = wine_nx_vulkan_live_bytes ? wine_nx_vulkan_live_bytes() : 0;
        unsigned long long cache = (unsigned long long)wine_nx_sd_cache_mb() << 20;
        /* FEX's code reserve, 16 MB of the 192 that only FEX's code takes
         * (native_heap.c): off, held or not, and how often it was given back;
         * last in the line, with how often FEX was refused code memory. */
        size_t code_held = 0;
        unsigned int code_reserve_given = 0, fex_code_refusals = 0;
        int code_reserve = wine_nx_native_code_reserve_state( &code_held, &code_reserve_given );
        /* The reserve is in used too, as a block of the heap: not the rest;
         * FEX's code reserve as well. */
        unsigned long long known = program + vulkan + cache + runtime_reserve.held + code_held;
        unsigned long long rest = used > known ? used - known : 0;
        /* The rest taken apart where it can be counted, every field after
         * those the log parsers read: the code memory of
         * FEX's arenas (and what of it FEX was handed) and of Box64's,
         * the native stacks of the threads the profiler lists, and what
         * is left -- the GPU driver, Wine, modules, other threads. Then
         * the size of the request the reserve last went to and how often
         * FEX's arenas were refused it (native_heap.c). Last, newlib's own
         * room: what it holds free and how far it may still grow. free_mb=
         * counts holes among the aligned blocks too, out of newlib's reach;
         * Mesa was refused 16 KB with 345 MB of them. */
        size_t fex_mapped = 0, reserve_request = 0, small_free = 0, small_gap = 0, refused_last = 0;
        unsigned int fex_arenas = 0, stack_threads = 0, reserve_kept = 0, spill_slabs = 0, heap_refusals;
        unsigned int aligned_small_tried, aligned_small_taken;
        unsigned long long fex_code = 0, box64_code = 0, stacks, counted, spill_allocs = 0, pool_free;

        __atomic_store_n( &runtime_memuse_free_mb, (unsigned int)(heap_free >> 20), __ATOMIC_RELAXED );
        __atomic_store_n( &runtime_memuse_largest_mb, (unsigned int)(runtime_reserve.largest >> 20),
                          __ATOMIC_RELAXED );
        __atomic_store_n( &runtime_memuse_seen, 1, __ATOMIC_RELEASE );

#ifdef WINE_NX_FEX
        fex_code = wine_nx_fex_code_bytes( &fex_mapped, &fex_arenas );
        fex_code_refusals = wine_nx_fex_code_refusals();
#endif
#ifdef WINE_NX_BOX64_DYNAREC
        {
            extern uint64_t wine_nx_box64_arena_bytes;
            box64_code = __atomic_load_n( &wine_nx_box64_arena_bytes, __ATOMIC_RELAXED );
        }
#endif
        stacks = wine_nx_thread_stack_bytes( &stack_threads );
        counted = fex_code + box64_code + stacks;
        wine_nx_native_ballast_info( &reserve_request, &reserve_kept );
        wine_nx_native_spill_stats( &spill_slabs, &spill_allocs );
        wine_nx_native_small_room( &small_free, &small_gap );
        /* Last, beside free_mb=: what of the program's page pool is free --
         * room for its 2 MB arenas only, which compression's pace counts as
         * free -- and how often the heap refused an allocation. */
        pool_free = horizon_memory_pool_free_bytes ? horizon_memory_pool_free_bytes() : 0;
        heap_refusals = wine_nx_native_heap_refusals( &refused_last );
        wine_nx_native_aligned_small_stats( &aligned_small_tried, &aligned_small_taken );
        log_line( "[MEMUSE] used_mb=%llu program_mb=%llu vulkan_mb=%llu sdcache_mb=%llu rest_mb=%llu free_mb=%llu "
                  "largest_free_mb=%zu reserve=%s reserve_given=%u reserve_taken=%u "
                  "fex_code_mb=%llu fex_mapped_mb=%llu fex_arenas=%u box64_code_mb=%llu stacks_mb=%llu "
                  "stack_threads=%u other_mb=%llu reserve_last_kb=%llu reserve_kept=%u spill_slabs=%u spill_allocs=%llu "
                  "small_free_kb=%llu small_gap_kb=%llu pool_free_mb=%llu heap_refusals=%u "
                  "code_reserve=%s code_reserve_given=%u fex_code_refusals=%u aligned_in_small=%u/%u "
                  "(rest: FEX and Box64 code, stacks, other: GPU driver, Wine, modules; reserve: 192 MB given "
                  "back when an allocation fails, 16 MB of it only to FEX's code while code_reserve is not off)",
                  used >> 20, program >> 20, vulkan >> 20,
                  cache >> 20, rest >> 20, heap_free >> 20,
                  runtime_reserve.largest >> 20, runtime_reserve.held ? "held" : "free", runtime_reserve.given,
                  runtime_reserve.taken, fex_code >> 20, (unsigned long long)fex_mapped >> 20, fex_arenas,
                  box64_code >> 20, stacks >> 20, stack_threads, rest > counted ? (rest - counted) >> 20 : 0,
                  (unsigned long long)reserve_request >> 10, reserve_kept, spill_slabs, spill_allocs,
                  (unsigned long long)small_free >> 10, (unsigned long long)small_gap >> 10, pool_free >> 20,
                  heap_refusals, code_reserve == 1 ? "held" : code_reserve ? "free" : "off", code_reserve_given,
                  fex_code_refusals, aligned_small_taken, aligned_small_tried );
        /* Then the program's memory by what holds it (horizon.c), with all of
         * its Vulkan memory and how much of that is in program_mb already. */
        {
            extern int horizon_memory_map_report( char *line, size_t size ) __attribute__((weak));
            extern unsigned long long wine_nx_vulkan_total_bytes( unsigned long long *in_program )
                __attribute__((weak));
            char map[768];   /* [MEMMAP] is ~520 bytes with the counts */
            unsigned long long vk_in_program = 0, vk_total;

            if (horizon_memory_map_report && horizon_memory_map_report( map, sizeof(map) ))
            {
                extern int horizon_memory_detail_report( char *line, size_t size ) __attribute__((weak));

                vk_total = wine_nx_vulkan_total_bytes ? wine_nx_vulkan_total_bytes( &vk_in_program ) : 0;
                log_line( "%s vk_live_mb=%llu vk_in_program_mb=%llu", map, vk_total >> 20, vk_in_program >> 20 );
                if (horizon_memory_detail_report && horizon_memory_detail_report( map, sizeof(map) ))
                    log_line( "%s", map );
            }
            if (runtime_kernel_map( map, sizeof(map) ))
            {
                extern int horizon_virtmem_space_report( char *line, size_t size );

                log_line( "%s", map );
                /* Beside it, as often: what is reserved above 4 GB and the room left there. */
                if (horizon_virtmem_space_report( map, sizeof(map) )) log_line( "%s", map );
            }
        }
        /* Beside it, what file pages hold and have given up. */
        {
            char pages[1400];

            if (horizon_file_pages_report( pages, sizeof(pages) )) log_line( "%s", pages );
            if (horizon_cmem_report( pages, sizeof(pages) )) log_line( "%s", pages );
            runtime_cmem_memory_keep();
        }
        /* And what the fork's ntdll.dll's heap traps did, from their counts
         * (dlls/ntdll/unix/horizon_heap_traps.h): its own lines of them
         * never reached the log. */
        {
            extern int horizon_heap_traps_report( char *line, size_t size ) __attribute__((weak));
            char traps[900];

            if (horizon_heap_traps_report && horizon_heap_traps_report( traps, sizeof(traps) ))
                log_line( "%s", traps );
        }
        /* And whether contexts handed out with exceptions came back with the
         * vector registers they went with (horizon.c, [XMMGUARD]). */
        {
            extern int horizon_xmmguard_report( char *line, size_t size ) __attribute__((weak));
            char guard[256];

            if (horizon_xmmguard_report && horizon_xmmguard_report( guard, sizeof(guard) ))
                log_line( "%s", guard );
        }
    }
    if (heap_out) *heap_out = heap;
    if (free_out) *free_out = heap_free;
}

/* A file of one line, replacing what was there. */
static int write_line( const char *path, const char *text )
{
    FILE *file = fopen( path, "w" );
    int ok;

    if (!file) return 0;
    ok = fprintf( file, "%s\n", text ) > 0;
    return !fclose( file ) && ok;
}

static int read_first_line( const char *path, char *line, size_t size )
{
    FILE *file = fopen( path, "r" );

    if (!file) return 0;
    if (!fgets( line, size, file ))
    {
        fclose( file );
        return 0;
    }
    fclose( file );
    trim_line( line );
    return line[0] != 0;
}

static int read_bool_file( const char *path )
{
    char line[32];

    if (!read_first_line( path, line, sizeof(line) )) return 0;
    return !strcmp( line, "1" ) || !strcasecmp( line, "true" ) ||
           !strcasecmp( line, "yes" ) || !strcasecmp( line, "run" );
}

static struct wine_nx_config runtime_config;
static int runtime_config_moved;  /* a setting was found in the file it used to be */
/* Read at the start, wanted on the way out, when the card may be busy. */
static int runtime_loader_anyway, runtime_reopen_launcher, runtime_dxvk_on_add;

/* A setting, with the file it used to be for a card written by an earlier
 * build. The file is read only when the settings file has nothing to say, and
 * what it said is written into the settings file and the file itself taken
 * away: a card is moved over once and is tidy afterwards. A name here says
 * what it turns on, where half the files said what they turned off, so `flip`
 * marks the ones whose answer is the other way round. Such a file left empty
 * -- touch no-pipeline-prebuild.txt -- turns its thing off, as its presence
 * was the answer; it took an empty one for "0" and so turned it on.
 * A file that turns something on still has to say so. */
static int config_bool( const char *key, int fallback, const char *was, int flip )
{
    char path[512], line[32];

    if (wine_nx_config_find( &runtime_config, key ) >= 0)
        return wine_nx_config_bool( &runtime_config, key, fallback );
    snprintf( path, sizeof(path), "%s/%s", RUNTIME_DIR, was );
    if (!access( path, F_OK ))
    {
        int value = read_bool_file( path );

        if (flip) value = read_first_line( path, line, sizeof(line) ) ? !value : 0;
        wine_nx_config_set_bool( &runtime_config, key, value );
        runtime_config_moved = 1;
        remove( path );
        log_line( "[CONFIG] %s moved into settings.json as %s: %s", was, key, value ? "true" : "false" );
        return value;
    }
    wine_nx_config_set_bool( &runtime_config, key, fallback );
    return fallback;
}

/* A number from settings.json, written as 4 or "4"; fallback when not there. */
static int config_int( const char *key, int fallback )
{
    int i = wine_nx_config_find( &runtime_config, key );
    const char *value;

    if (i < 0) return fallback;
    value = runtime_config.entries[i].value;
    if (value[0] == '"') value++;
    return (int)strtol( value, NULL, 10 );
}


static unsigned int close_handle_object( HANDLE handle )
{
    unsigned int status;

    SERVER_START_REQ( close_handle )
    {
        req->handle = wine_server_obj_handle( handle );
        status = wine_server_call( req );
    }
    SERVER_END_REQ;

    return status;
}

static unsigned int runtime_init_process_done( BOOL *suspend )
{
    unsigned int status;
    struct teb_data *teb_data = get_teb_data( get_thread_data() );

    teb_data->syscall_table = KeServiceDescriptorTable;
    teb_data->syscall_trace = FALSE;
    horizon_pin_current_thread( 0 );

    SERVER_START_REQ( init_process_done )
    {
        req->teb = wine_server_client_ptr( NtCurrentTeb() );
        req->peb = wine_server_client_ptr( NtCurrentTeb()->Peb );
        status = wine_server_call( req );
        if (suspend) *suspend = !status && reply->suspend;
    }
    SERVER_END_REQ;

    return status;
}

static unsigned int runtime_open_exe( const char *path, HANDLE *handle )
{
    OBJECT_ATTRIBUTES attr;

    memset( &attr, 0, sizeof(attr) );
    attr.Length = sizeof(attr);
    return open_unix_file( handle, path, FILE_READ_DATA | SYNCHRONIZE, &attr,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0 );
}

static int file_exists( const char *path )
{
    struct stat st;

    return !stat( path, &st ) && S_ISREG( st.st_mode );
}

static const char *path_basename( const char *path )
{
    const char *slash = strrchr( path, '/' );
    const char *backslash = strrchr( path, '\\' );

    if (!slash || backslash > slash) slash = backslash;
    return slash ? slash + 1 : path;
}

static void path_dirname( const char *path, char *dir, size_t size )
{
    const char *base = path_basename( path );
    size_t len = base > path ? (size_t)(base - path - 1) : 0;

    if (!len)
    {
        snprintf( dir, size, "%s", WINE_DRIVE_C );
        return;
    }
    if (len >= size) len = size - 1;
    memcpy( dir, path, len );
    dir[len] = 0;
}

static int join_path( char *out, size_t size, const char *dir, const char *name )
{
    int ret = snprintf( out, size, "%s/%s", dir, name );

    return ret > 0 && (size_t)ret < size;
}

static void slash_to_backslash( char *path )
{
    for (; *path; path++) if (*path == '/') *path = '\\';
}

/* Horizon gives the game one process, so a Windows program cannot be given a
 * child. What a game's launcher wants, though, is to be replaced: it asks for
 * the game and ends (Kane & Lynch's KANEANDLYNCH.EXE starts launcher.exe and
 * exits 0). The request is remembered here, and a program that ends by itself
 * with exit code 0 without having drawn a frame of its own (OpenGL or Vulkan; a
 * dialog of the desktop is not one) is followed by the one it asked for. Any
 * other code is the program saying it failed -- often because the handles it
 * got are events, not a process (GetExitCodeProcess fails on them) -- and
 * starting its helper then would replace the way back to the menu. Only the
 * first request is taken; a later one is refused, so a launcher that starts
 * its game again and again stops at the failure instead of going round, and
 * the game the program asked for first is not pushed out by its helper.
 * The one asked for runs with the asker's
 * settings and the arguments it was given: run-next.txt, and launch-chain.txt
 * for who asked, which the runtime started again picks up. While nothing is
 * drawn the request is answered as taken (dlls/ntdll/unix/process.c: two
 * events already signalled, so waiting for it returns); a program that draws
 * is refused as before, and helpers, crash reporters and installers always
 * are (horizon_launch_chain.h). Three steps at most, never the program itself.
 * launch-chain=false in settings.json refuses every one, as before. From
 * CorkDeck (plv890/CorkDeck, LGPL-2.1), runtime.c. */
#define CHAIN_FILE WINE_NX_RUNTIME_ROOT "/launch-chain.txt"
#define CHAIN_DEPTH_MAX 3
static int runtime_launch_chain = 1;
/* home-flush in settings.json: closing a program from the HOME menu writes out
 * what is held for the card first (home_flush.c). */
static int runtime_home_flush = 1;
static pthread_mutex_t chain_mutex = PTHREAD_MUTEX_INITIALIZER;
static char chain_child[512];       /* the program asked for, as the runtime names files */
static char chain_child_args[768];  /* the arguments it was asked with */
static char chain_running[512];     /* the program running now */
static char chain_for[512];         /* the program launch-chain.txt is for */
static char chain_owner[512];       /* whose settings it runs with, when a step of a chain */
static char chain_args[768];        /* the arguments it was started with then */
static unsigned int chain_depth;

/* Frames of the program's own: OpenGL swaps and Vulkan presents. */
static unsigned int runtime_chain_own_frames( void )
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));

    unsigned int gl = &wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0;
    unsigned int vk = &wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0;

    return gl + vk;
}

int wine_nx_note_child_program( const char *unix_name, const char *args, int args_kept )
{
    const char *why = NULL;
    int taken;

    pthread_mutex_lock( &chain_mutex );
    if (!runtime_launch_chain) why = "launch-chain is off";
    else if (!chain_running[0]) why = "no program is running";
    else if (strlen( unix_name ) >= sizeof(chain_child) || strlen( args ) >= sizeof(chain_child_args))
        why = "its name or arguments are too long";
    else if (!strcasecmp( unix_name, chain_running )) why = "it is this program";
    else if (chain_depth >= CHAIN_DEPTH_MAX) why = "this program is already the last step of a chain";
    else if (runtime_chain_own_frames()) why = "this program already draws";
    else if (chain_child[0]) why = "this program asked for another one before, which is kept";
    if ((taken = !why))
    {
        snprintf( chain_child, sizeof(chain_child), "%s", unix_name );
        snprintf( chain_child_args, sizeof(chain_child_args), "%s", args );
    }
    pthread_mutex_unlock( &chain_mutex );
    if (taken)
        log_line( "[CHAIN] %s asks to start %s%s%s%s: taken; it starts next if this program ends by itself "
                  "without drawing (launch-chain)", path_basename( chain_running ), unix_name, args[0] ? " " : "",
                  args, args_kept ? "" : " (its arguments are not carried over)" );
    else
        log_line( "[CHAIN] %s asks to start %s: refused, %s", chain_running[0] ? path_basename( chain_running ) : "?",
                  unix_name, why );
    return taken;
}

/* The program from run-next.txt as a step of a chain: who asked for it, and
 * with which arguments. A launch-chain.txt left for another program is not
 * this one's. */
static void runtime_chain_resume( const char *target )
{
    char line[sizeof(chain_owner) + sizeof(chain_child) + sizeof(chain_args) + 16], *owner, *child, *args;

    if (!read_first_line( CHAIN_FILE, line, sizeof(line) )) return;
    if (!(owner = strchr( line, '\t' )) || !(child = strchr( owner + 1, '\t' )))
    {
        remove( CHAIN_FILE );
        return;
    }
    *owner++ = 0;
    *child++ = 0;
    if ((args = strchr( child, '\t' ))) *args++ = 0;
    if (strcmp( child, target ) || strlen( owner ) >= sizeof(chain_owner) ||
        (args && strlen( args ) >= sizeof(chain_args)))
    {
        remove( CHAIN_FILE );
        return;
    }
    chain_depth = (unsigned int)strtoul( line, NULL, 10 );
    snprintf( chain_for, sizeof(chain_for), "%s", child );
    snprintf( chain_owner, sizeof(chain_owner), "%s", owner );
    snprintf( chain_args, sizeof(chain_args), "%s", args ? args : "" );
    log_line( "[CHAIN] step %u: %s, started by %s, with its settings%s%s", chain_depth, path_basename( target ),
              path_basename( owner ), chain_args[0] ? " and the arguments " : "", chain_args );
}

/* As the program starts: a chain read for another one (the components setup
 * went first) waits for it in launch-chain.txt. One for this program stays
 * there too until the program has run (runtime_chain_next): a new process for
 * a better layout and the hand-over to Autorun 32-bit start it again. */
static void runtime_chain_start( const char *target )
{
    if (chain_owner[0] && strcmp( chain_for, target ))
    {
        chain_owner[0] = chain_args[0] = 0;
        chain_depth = 0;
    }
}

/* The program that runs: an Unreal game's bootstrapper is the game beside it.
 * A request is the running program's, so a program started has made none. */
static void runtime_chain_running( const char *target )
{
    pthread_mutex_lock( &chain_mutex );
    snprintf( chain_running, sizeof(chain_running), "%s", target );
    chain_child[0] = chain_child_args[0] = 0;
    pthread_mutex_unlock( &chain_mutex );
}

/* The program whose settings apply: the first of the chain, or target itself. */
static const char *runtime_chain_owner_or( const char *target )
{
    return chain_owner[0] ? chain_owner : target;
}

static int target_to_dos_path( const char *target, char *dos_path, size_t size )
{
    int ret;

    if (strlen( target ) > 2 && target[1] == ':')
    {
        ret = snprintf( dos_path, size, "%s", target );
        if (ret <= 0 || (size_t)ret >= size) return 0;
        slash_to_backslash( dos_path );
        return 1;
    }

    /* A file on the card or a USB drive, as file.c maps them. */
    if (!strncmp( target, "sdmc:", 5 ) || !strncmp( target, "ums", 3 ))
        return launcher_dos_path( target, dos_path, size );
    ret = snprintf( dos_path, size, "C:\\%s", path_basename( target ) );

    if (ret <= 0 || (size_t)ret >= size) return 0;
    slash_to_backslash( dos_path );
    return 1;
}

static void dos_dirname( const char *path, char *dir, size_t size )
{
    const char *slash = strrchr( path, '\\' );
    size_t len;

    if (!slash)
    {
        snprintf( dir, size, "C:\\" );
        return;
    }
    len = slash - path;
    if (len < 3) len = 3;
    if (len >= size) len = size - 1;
    memcpy( dir, path, len );
    dir[len] = 0;
}

static void put_process_string( WCHAR **cursor, UNICODE_STRING *string, const char *value )
{
    DWORD bytes, len = value ? strlen( value ) : 0;

    string->Buffer = *cursor;
    /* The allocation reserves one WCHAR per UTF-8 byte, plus the terminator. */
    RtlUTF8ToUnicodeN( *cursor, len * sizeof(WCHAR), &bytes, value ? value : "", len );
    string->Length = bytes;
    string->MaximumLength = bytes + sizeof(WCHAR);
    *cursor += bytes / sizeof(WCHAR);
    *(*cursor)++ = 0;
}

/* Minimal environment (sorted, NUL-separated; the literal's own terminator
 * ends the block). Console programs and Wine's DLLs look these up. The user
 * profile is where programs keep saves and settings; its directories are made
 * at start-up. DXVK's and VKD3D-Proton's shader caches are where
 * shader-cache-outside-wine puts them (shader_cache.h): the entries naming
 * them have their values put in by runtime_put_environment.
 * This and what runtime_put_environment adds to it is all of the program's
 * environment: nothing of the runtime's own unix one reaches it, so SDL's
 * hints are here too (sdl_hints.h). */
static const char runtime_environment[] =
    "ALLUSERSPROFILE=C:\\ProgramData\0"
    "APPDATA=C:\\users\\steamuser\\AppData\\Roaming\0"
    "DXVK_ASYNC=1\0"
    "DXVK_CONFIG_FILE=C:\\users\\steamuser\\AppData\\Local\\Autorun\\dxvk.conf\0"
    "DXVK_HUD=0\0"
    "DXVK_SHADER_CACHE_PATH=\0"
    "DXVK_STATE_CACHE_PATH=\0"
    "HOMEDRIVE=C:\0"
    "HOMEPATH=\\users\\steamuser\0"
    "LOCALAPPDATA=C:\\users\\steamuser\\AppData\\Local\0"
    "PATH=C:\\windows\\system32;C:\\windows\0"
    "ProgramData=C:\\ProgramData\0"
    "PUBLIC=C:\\users\\Public\0"
    RUNTIME_SDL_ENVIRONMENT
    "SystemDrive=C:\0"
    "SystemRoot=C:\\windows\0"
    "TEMP=C:\\windows\\temp\0"
    "TMP=C:\\windows\\temp\0"
    "USERNAME=steamuser\0"
    "WINEUSERNAME=steamuser\0"
    "USERPROFILE=C:\\users\\steamuser\0"
    "VKD3D_SHADER_CACHE_PATH=\0"
    "windir=C:\\windows\0"
    "WINE_D3D_CONFIG=cs_spin_count=64,explicit_buffer_flush=1\0"
    "WINE_NX_GRAPHICS_PATH=\0";

/* The program's environment block at cursor: runtime_environment, less
 * DXVK's entries under Wine's Direct3D and DXVK_ASYNC unless the GPL-async
 * DXVK is there, with the HUD, the graphics DLLs' folder and the shader
 * cache folders filled in (a cache's left out where it has none); then
 * FEX's options, the game's setup folder and Left 4 Dead's Steam ids; then
 * the empty entry that ends it. runtime_create_process_params counts room
 * for all of it. Returns where the block ends. */
static WCHAR *runtime_put_environment( WCHAR *cursor, int wine_d3d, int dxvk_async, const char *dxvk_hud,
                                       const char *graphics_path, const char *fex, size_t fex_size,
                                       const char *extra, size_t extra_size, int left4dead )
{
    size_t i;

    for (const char *entry = runtime_environment; *entry; entry += strlen( entry ) + 1)
    {
        const char *value = entry, *cache;

        if (wine_d3d && !strncmp( entry, "DXVK_", 5 )) continue;
        if (shader_cache_environment( entry, &cache ))
        {
            if (!cache) continue;
            do *cursor++ = (unsigned char)*value; while (*value++ != '=');
            value = cache;
        }
        if (!strncmp( entry, "DXVK_ASYNC=", 11 ) && !dxvk_async) continue;
        if (!strncmp( entry, "DXVK_HUD=", 9 ))
        {
            for (i = 0; i < 9; i++) *cursor++ = (unsigned char)*value++;
            value = dxvk_hud;
        }
        if (!strncmp( entry, "PATH=", 5 ))
        {
            for (i = 0; i < 5; i++) *cursor++ = (unsigned char)*value++;
            for (i = 0; graphics_path[i]; i++) *cursor++ = (unsigned char)graphics_path[i];
        }
        if (!strncmp( entry, "WINE_NX_GRAPHICS_PATH=", 22 ))
        {
            for (i = 0; i < 22; i++) *cursor++ = (unsigned char)*value++;
            value = graphics_path;
        }
        do *cursor++ = (unsigned char)*value; while (*value++);
    }
    for (i = 0; i < fex_size; i++) *cursor++ = (unsigned char)fex[i];
    for (i = 0; i < extra_size; i++) *cursor++ = (unsigned char)extra[i];
    if (left4dead)
        for (i = 0; i < sizeof(LEFT4DEAD_ENVIRONMENT) - 1; i++)
            *cursor++ = (unsigned char)LEFT4DEAD_ENVIRONMENT[i];
    *cursor++ = 0;
    return cursor;
}

static size_t runtime_fex_environment( const char *target, char *buffer, size_t size )
{
    struct launcher_kv kv = {{0}, 0};
    char path[768], configured[64];
    size_t used = 0;
    const char *tso = "0", *multiblock = "1", *maxinst = "1000", *smc = "?", *x87_from = "?";
    int x87 = 1;
    /* The options the game's settings set, apart from the defaults and the
     * profile's: DmC's user did not know of the FEX_MAXINST=2500 his run
     * had. */
    char set[512] = "";
    size_t set_used = 0;
    int i;

    if (!runtime_fex) return 0;
    {
        void *start, *limit;
        static const char wide_host[] = "WINE_NX_FEX_WIDE_HOST=1";

        horizon_get_address_space_limits( &start, &limit );
        if ((uintptr_t)limit > 0x100000000ULL)
        {
            if (sizeof(wide_host) > size) return 0;
            memcpy( buffer, wide_host, sizeof(wide_host) );
            used = sizeof(wide_host);
        }
    }
    if (!runtime_fex_errors)
    {
        static const char no_errors[] = "WINE_NX_FEX_ERRORS=0";

        if (sizeof(no_errors) > size - used) return 0;
        memcpy( buffer + used, no_errors, sizeof(no_errors) );
        used += sizeof(no_errors);
    }
    if (!runtime_fex_recursive_lock)
    {
        static const char plain_lock[] = "WINE_NX_FEX_RECURSIVE_LOCK=0";

        if (sizeof(plain_lock) > size - used) return 0;
        memcpy( buffer + used, plain_lock, sizeof(plain_lock) );
        used += sizeof(plain_lock);
    }
    if (!runtime_fex_hot_smc)
    {
        static const char no_hot[] = "WINE_NX_FEX_HOT_SMC=0";

        if (sizeof(no_hot) > size - used) return 0;
        memcpy( buffer + used, no_hot, sizeof(no_hot) );
        used += sizeof(no_hot);
    }
    if (runtime_fex_window && runtime_window_shift)
    {
        /* log2 of the window's base, and of its size (alias_window.h). */
        int length = snprintf( buffer + used, size - used, "WINE_NX_FEX_WINDOW_SHIFT=%u", runtime_window_shift );

        if (length < 0 || (size_t)length + 1 > size - used) return 0;
        used += length + 1;
        length = snprintf( buffer + used, size - used, "WINE_NX_FEX_WINDOW_BITS=%u", runtime_window_bits );
        if (length < 0 || (size_t)length + 1 > size - used) return 0;
        used += length + 1;
    }
    if (runtime_settings_target[0]) target = runtime_settings_target;
    if (target[1] != ':' &&
        launcher_program_settings_path( RUNTIME_DIR, target, path, sizeof(path) ) &&
        !launcher_kv_load( &kv, path ))
    {
        log_line( "[FEX] program settings are too large; using defaults" );
        kv.size = 0;
        kv.text[0] = 0;
    }
    for (i = 0; i < NX_FEX_OPTION_COUNT; i++)
    {
        const struct nx_fex_option *option = nx_fex_options + i;
        int standard = game_profile_fex_choice( runtime_game_profile, option );
        const char *value = option->values[standard];
        int length;

        if (launcher_kv_get( &kv, option->name, configured, sizeof(configured) ) &&
            nx_fex_option_choice( option, configured ) >= 0) value = configured;
        else if (standard != option->default_choice)
            log_line( "[PROFILE] %s: %s=%s by default (%s)", runtime_game_profile->name, option->name, value,
                      runtime_game_profile->why );
        if (value == configured)
        {
            length = snprintf( set + set_used, sizeof(set) - set_used, " %s=%s", option->name, value );
            if (length > 0 && (size_t)length < sizeof(set) - set_used) set_used += length;
        }
        length = snprintf( buffer + used, size - used, "%s=%s", option->name, value );
        if (length < 0 || (size_t)length + 1 > size - used) return 0;
        used += length + 1;
        if (option->id == NX_FEX_TSO) tso = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_MULTIBLOCK) multiblock = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_MAXINST) maxinst = option->values[nx_fex_option_choice( option, value )];
        /* Split Second's run left unsaid whether its SMC checks setting took. */
        else if (option->id == NX_FEX_SMC) smc = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_X87_REDUCED)
        {
            x87 = nx_fex_option_choice( option, value );
            x87_from = value == configured ? "the game's FEX options" :
                       standard != option->default_choice ? runtime_game_profile->name : "every game's default";
        }
    }
    log_line( "[FEX] TSO=%s multiblock=%s maxinst=%s smc=%s", tso, multiblock, maxinst, smc );
    /* x87 in doubles: FMOD Ex mixes Mafia II's sound in x87 (18% of its
     * code), the dearest arithmetic FEX translates; its 80-bit
     * helpers are soft-float. FEX's own Steam setup has it on too. */
    log_line( "[INIT] x87 under FEX: %s (FEX_X87REDUCEDPRECISION=%d, %s); FEX_X87REDUCEDPRECISION=%d in the game's "
              "FEX options for %s", x87 ? "reduced, 64-bit doubles" : "full 80-bit precision", x87, x87_from, !x87,
              x87 ? "a game that needs full precision" : "speed" );
    if (set_used) log_line( "[FEX] set in the game's settings (FEX options):%s", set );
    return used;
}

/* Horizon has no console device: the standard handles are files next to the
 * runtime, copied into this log when the process exits. */
static HANDLE runtime_open_std_file( const char *path, ACCESS_MASK access, ULONG disposition )
{
    OBJECT_ATTRIBUTES attr;
    HANDLE handle = 0;

    memset( &attr, 0, sizeof(attr) );
    attr.Length = sizeof(attr);
    attr.Attributes = OBJ_INHERIT;
    if (open_unix_file( &handle, path, access | SYNCHRONIZE, &attr, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, disposition,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0 ))
        return 0;
    return handle;
}

static int runtime_gears_startup;

static NTSTATUS runtime_patch_image( void *module, size_t rva, const void *data, SIZE_T size )
{
    void *address = (char *)module + rva, *protect_base = address;
    SIZE_T protect_size = size;
    ULONG old_protect, unused;
    NTSTATUS status;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     PAGE_READWRITE, &old_protect );
    if (status) return status;
    memcpy( address, data, size );
    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size, old_protect, &unused );
    if (status) return status;
    return NtFlushInstructionCache( NtCurrentProcess(), address, size );
}

static NTSTATUS runtime_apply_startup_compat( const char *target, void *module, SIZE_T size )
{
    const IMAGE_NT_HEADERS32 *nt = (const void *)((const char *)module + ((IMAGE_DOS_HEADER *)module)->e_lfanew);
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION( nt );
    size_t call_rva = 0;
    const unsigned char *replacement = gears_startup_replacement;
    SIZE_T replacement_size = sizeof(gears_startup_replacement);
    NTSTATUS status;
    int gears = gears_startup_target( target, nt->FileHeader.Machine );
    int ground_zeroes = ground_zeroes_startup_target( target, nt->FileHeader.Machine );
    const char *fallout_launcher = fallout_startup_launcher( target, nt->FileHeader.Machine );

    if (ff7remake_target( target, nt->FileHeader.Machine ))
    {
        const unsigned char jump = 0xeb;
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            if (!ff7remake_config_scan( module, size, section[i].VirtualAddress,
                                       section[i].Misc.VirtualSize, &call_rva )) return STATUS_SUCCESS;
        }
        if (!call_rva)
        {
            log_line( "[COMPAT] FF7 Remake: configuration gate not recognized; graphics overrides need FFVIIHook" );
            return STATUS_SUCCESS;
        }
        status = runtime_patch_image( module, call_rva, &jump, sizeof(jump) );
        if (status) return status;
        log_line( "[COMPAT] FF7 Remake: loose INI configuration enabled" );
        return STATUS_SUCCESS;
    }
    if (fallout_launcher)
    {
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            if (!fallout_startup_scan( module, size, nt->OptionalHeader.ImageBase, fallout_launcher,
                                      section[i].VirtualAddress, section[i].Misc.VirtualSize, &call_rva ))
                return STATUS_SUCCESS;
        }
        if (!call_rva) return STATUS_SUCCESS;
        status = runtime_patch_image( module, call_rva, fallout_startup_replacement,
                                      sizeof(fallout_startup_replacement) );
        if (status) return status;
        log_line( "[COMPAT] %s: direct startup enabled", path_basename( target ) );
        return STATUS_SUCCESS;
    }
    if (gtaiv_startup_target( target, nt->FileHeader.Machine ))
    {
        if (gtaiv_startup_scan( module, size, nt->OptionalHeader.ImageBase,
                               nt->OptionalHeader.AddressOfEntryPoint, &call_rva ))
        {
            status = runtime_patch_image( module, call_rva, gtaiv_startup_replacement,
                                          sizeof(gtaiv_startup_replacement) );
            if (status) return status;
            log_line( "[COMPAT] GTA IV: startup intro skipped" );
        }
        call_rva = 0;
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            if (!gtaiv_nvapi_scan( module, size, section[i].VirtualAddress,
                                  section[i].Misc.VirtualSize, &call_rva )) return STATUS_SUCCESS;
        }
        if (!call_rva) return STATUS_SUCCESS;
        status = runtime_patch_image( module, call_rva, gtaiv_nvapi_replacement,
                                      sizeof(gtaiv_nvapi_replacement) );
        if (status) return status;
        log_line( "[COMPAT] GTA IV: NVAPI enumeration error handling enabled" );
        return STATUS_SUCCESS;
    }
    if (!gears && !ground_zeroes) return STATUS_SUCCESS;
    /* The guest loader applies image relocations later. */
    for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        if (gears && !gears_startup_scan( module, size, nt->OptionalHeader.ImageBase,
                                         section[i].VirtualAddress, section[i].Misc.VirtualSize, &call_rva ))
            return STATUS_SUCCESS;
        if (ground_zeroes && !ground_zeroes_startup_scan( module, size, section[i].VirtualAddress,
                                                         section[i].Misc.VirtualSize, &call_rva ))
            return STATUS_SUCCESS;
    }
    if (!call_rva) return STATUS_SUCCESS;

    if (ground_zeroes)
    {
        replacement = ground_zeroes_startup_replacement;
        replacement_size = sizeof(ground_zeroes_startup_replacement);
    }
    status = runtime_patch_image( module, call_rva, replacement, replacement_size );
    if (status) return status;
    runtime_gears_startup = gears;
    log_line( "[COMPAT] %s: direct startup enabled", gears ? "Gears of War" : "Ground Zeroes" );
    return STATUS_SUCCESS;
}

static NTSTATUS runtime_prepare_left4dead( const char *target, const char *dos_path, int *enabled );

/* Entries in a folder other than . and .., counted up to two; -1 when it is not there. */
static int runtime_folder_entries( const char *path )
{
    DIR *dir = opendir( path );
    struct dirent *entry;
    int count = 0;

    if (!dir) return -1;
    while (count < 2 && (entry = readdir( dir )))
        if (strcmp( entry->d_name, "." ) && strcmp( entry->d_name, ".." )) count++;
    closedir( dir );
    return count;
}

static const char *runtime_dxvk_source_name( enum dxvk_source source )
{
    return source == DXVK_SOURCE_SAREK ? "Sarek" : source == DXVK_SOURCE_GPLASYNC ? "GPLAsync" : "DXVK";
}

/* A game's settings name one of our builds the card does not have: Sarek's
 * 1.13.0-autorun and 1.14.1-autorun left the package, and games that
 * chose one keep its name. The release it was built from (the same DLLs),
 * else our own DXVK the package brings, before Wine's Direct3D
 * (dxvk_own_build_stand_in); said once. After the game's profile, which only
 * names a DXVK on the card. */
static void runtime_dxvk_stand_in( USHORT machine )
{
    static int done;
    enum dxvk_source source = runtime_dxvk_source;
    const char *name = runtime_dxvk_source_name( source );
    char version[32], release[32];

    if (done) return;
    done = 1;
    memcpy( version, runtime_dxvk_version, sizeof(version) );
    switch (dxvk_own_build_stand_in( &source, RUNTIME_DIR, machine, version ))
    {
    case DXVK_STAND_IN_NONE:
        return;
    case DXVK_STAND_IN_RELEASE:
        log_line( "[DXVK] %s %s is not on the card (Autorun no longer brings it); the release it was built from, "
                  "%s %s, has the same files and runs the game", name, runtime_dxvk_version, name, version );
        break;
    case DXVK_STAND_IN_AUTORUN:
        launcher_dxvk_own_release( runtime_dxvk_version, release, sizeof(release) );
        log_line( "[DXVK] %s %s is not on the card (Autorun no longer brings it), nor the release %s %s; "
                  "Autorun's DXVK %s runs the game instead. To go back, choose %s %s in the game's DXVK version: "
                  "the launcher downloads it", name, runtime_dxvk_version, name, release, version, name, release );
        break;
    case DXVK_STAND_IN_MISSING:
        launcher_dxvk_own_release( runtime_dxvk_version, release, sizeof(release) );
        log_line( "[DXVK] %s %s is not on the card (Autorun no longer brings it), nor the release %s %s, "
                  "nor Autorun's own DXVK", name, runtime_dxvk_version, name, release );
        return;
    }
    runtime_dxvk_source = source;
    memcpy( runtime_dxvk_version, version, sizeof(runtime_dxvk_version) );
}

#ifdef WINE_NX_MESA_SWITCH
/* A game's profile names a DXVK of ours and lines for dxvk.conf
 * (games/profiles.h): the version goes over the one the game's settings
 * choose, said in the log, but only when it is on the card for the program's
 * machine, else the game keeps its own; the lines go with it, after the
 * launcher's and before the game's own dxvk.conf, which can still turn them
 * off, as later lines win. game-fix=0 in the game's settings leaves both
 * out, as it does the fixes in memory. Returns 0 when the lines do not fit. */
static int runtime_profile_dxvk( const struct game_profile *profile, USHORT machine, char *conf, size_t size )
{
    char lines[256];
    size_t i;

    if (!profile || !profile->dxvk_version) return 1;
    /* Direct3D DXVK + VKD3D: the game draws through Direct3D 12 (VKD3D),
     * and DXVK gives it no more than dxgi, so a profile's DXVK and its
     * d3d11 lines change nothing there but the DXVK the launcher paired
     * with VKD3D (launcher_dxvk_vkd3d_compatible). Resident Evil 2's newest
     * build is such a game, and its profile, made for the Direct3D 11 build,
     * put DXVK 3.1.1-autorun under VKD3D 3.0.1 there. */
    if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)
    {
        log_line( "[PROFILE] %s: Direct3D DXVK + VKD3D chosen -- the game draws through Direct3D 12 and DXVK gives it "
                  "only dxgi: DXVK %s and its dxvk.conf lines left out, the DXVK paired with VKD3D stays",
                  profile->name, profile->dxvk_version );
        return 1;
    }
    if (!runtime_game_fix)
    {
        log_line( "[PROFILE] %s: game-fix=0 in the game's settings; DXVK %s and its dxvk.conf lines left out, "
                  "the game's DXVK and settings stay as they are", profile->name, profile->dxvk_version );
        return 1;
    }
    if (!dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine, profile->dxvk_version ))
    {
        log_line( "[PROFILE] %s: DXVK %s is not on the card; the game's DXVK and settings stay as they are",
                  profile->name, profile->dxvk_version );
        return 1;
    }
    if (runtime_dxvk_source != DXVK_SOURCE_OFFICIAL || strcmp( runtime_dxvk_version, profile->dxvk_version ))
        log_line( "[PROFILE] %s: DXVK %s over the game's choice, %s %s (%s)", profile->name, profile->dxvk_version,
                  runtime_dxvk_source == DXVK_SOURCE_SAREK ? "Sarek" :
                  runtime_dxvk_source == DXVK_SOURCE_GPLASYNC ? "GPLAsync" : "DXVK",
                  runtime_dxvk_version[0] ? runtime_dxvk_version : "newest", profile->why );
    else
        log_line( "[PROFILE] %s: DXVK %s, as the game's settings choose", profile->name, profile->dxvk_version );
    runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;
    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", profile->dxvk_version );
    runtime_profile_dxvk_taken = 1;
    if (!profile->dxvk_conf || !profile->dxvk_conf[0]) return 1;
    if (!launcher_dxvk_config_add( conf, size, profile->dxvk_conf, strlen( profile->dxvk_conf ) )) return 0;
    /* The lines on one line of the log. */
    snprintf( lines, sizeof(lines), "%s", profile->dxvk_conf );
    for (i = strlen( lines ); i && lines[i - 1] == '\n'; i--) lines[i - 1] = 0;
    for (i = 0; lines[i]; i++) if (lines[i] == '\n') lines[i] = ';';
    log_line( "[PROFILE] %s: dxvk.conf gets %s", profile->name, lines );
    return 1;
}

/* The mark an earlier run left when its memory ran out (low_memory.h): this
 * run takes our DXVK with the lines the profiles of Replaced and Resident
 * Evil 2 have, over the game's choice, said in the log with what the mark
 * says. A profile that took it already, the switches and a card without it
 * leave the game as it is, said too. After runtime_profile_dxvk and before
 * the version is resolved; the game's own dxvk.conf still comes after the
 * lines and can turn them off. Returns 0 when the lines do not fit. */
static int runtime_low_memory_dxvk( USHORT machine, char *conf, size_t size )
{
    char reason[300] = "", lines[256];
    const char *mark = path_basename( runtime_low_memory_mark );
    int marked = runtime_low_memory_mark[0] &&
                 low_memory_mark_read( runtime_low_memory_mark, reason, sizeof(reason) );
    int installed = marked && dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine,
                                                      LOW_MEMORY_DXVK_VERSION );
    size_t i;

    runtime_low_memory_dxvk_on = runtime_profile_dxvk_taken;
    if (!reason[0]) snprintf( reason, sizeof(reason), "no reason written" );
    /* As a profile's (runtime_profile_dxvk): smaller d3d11 textures are
     * nothing to a game drawing through Direct3D 12. */
    if (marked && runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)
    {
        log_line( "[LOWMEM] %s from an earlier run (%s): Direct3D DXVK + VKD3D chosen -- the game draws through "
                  "Direct3D 12 and DXVK gives it only dxgi: DXVK " LOW_MEMORY_DXVK_VERSION " and smaller textures "
                  "left out, the DXVK paired with VKD3D stays", mark, reason );
        return 1;
    }
    if (marked && runtime_low_memory && runtime_game_fix && !runtime_profile_dxvk_taken &&
        !low_memory_machine_taken( machine ))
    {
        log_line( "[LOWMEM] %s from an earlier run (%s): a 32-bit game; DXVK " LOW_MEMORY_DXVK_VERSION " is not "
                  "tested on 32-bit games yet, the game's DXVK and settings stay as they are", mark, reason );
        return 1;
    }
    switch (low_memory_step( marked, runtime_low_memory, runtime_game_fix, runtime_profile_dxvk_taken, installed ))
    {
    case LOW_MEMORY_NONE:
        return 1;
    case LOW_MEMORY_OFF:
        log_line( "[LOWMEM] off (%s): %s from an earlier run (%s) kept, the game's DXVK and settings stay as they are",
                  runtime_low_memory_from, mark, reason );
        return 1;
    case LOW_MEMORY_GAME_FIX:
        log_line( "[LOWMEM] game-fix=0 in the game's settings: %s from an earlier run (%s) kept, DXVK "
                  LOW_MEMORY_DXVK_VERSION " and smaller textures left out", mark, reason );
        return 1;
    case LOW_MEMORY_PROFILE:
        log_line( "[LOWMEM] %s from an earlier run (%s): the game's profile has taken DXVK %s already",
                  mark, reason, runtime_dxvk_version );
        return 1;
    case LOW_MEMORY_NOT_ON_CARD:
        log_line( "[LOWMEM] %s from an earlier run (%s), but DXVK " LOW_MEMORY_DXVK_VERSION " is not on the card for "
                  "this program: the game's DXVK and settings stay as they are", mark, reason );
        return 1;
    }
    if (runtime_dxvk_source != DXVK_SOURCE_OFFICIAL || strcmp( runtime_dxvk_version, LOW_MEMORY_DXVK_VERSION ))
        log_line( "[LOWMEM] an earlier run ran out of memory (%s: %s): DXVK " LOW_MEMORY_DXVK_VERSION " over the "
                  "game's choice, %s %s, with smaller textures; low-memory=0 in the game's settings or "
                  LOW_MEMORY_OFF_FILE " turns it off, deleting %s forgets it", mark, reason,
                  runtime_dxvk_source == DXVK_SOURCE_SAREK ? "Sarek" :
                  runtime_dxvk_source == DXVK_SOURCE_GPLASYNC ? "GPLAsync" : "DXVK",
                  runtime_dxvk_version[0] ? runtime_dxvk_version : "newest", mark );
    else
        log_line( "[LOWMEM] an earlier run ran out of memory (%s: %s): DXVK " LOW_MEMORY_DXVK_VERSION ", as the "
                  "game's settings choose, with smaller textures; low-memory=0 in the game's settings or "
                  LOW_MEMORY_OFF_FILE " turns it off, deleting %s forgets it", mark, reason, mark );
    runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;
    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", LOW_MEMORY_DXVK_VERSION );
    runtime_low_memory_dxvk_on = 1;
    if (!launcher_dxvk_config_add( conf, size, LOW_MEMORY_DXVK_CONF, sizeof(LOW_MEMORY_DXVK_CONF) - 1 )) return 0;
    snprintf( lines, sizeof(lines), "%s", LOW_MEMORY_DXVK_CONF );
    for (i = strlen( lines ); i && lines[i - 1] == '\n'; i--) lines[i - 1] = 0;
    for (i = 0; lines[i]; i++) if (lines[i] == '\n') lines[i] = ';';
    log_line( "[LOWMEM] dxvk.conf gets %s", lines );
    return 1;
}

/* Chunks of 32 MB for every game on our DXVK (low_memory.h): the line goes
 * after the launcher's and a profile's or the mark's, unless one of them
 * chose a size, and before the game's own dxvk.conf, which can choose
 * another. Returns 0 when it does not fit. */
static int runtime_dxvk_chunk_default( const char *version, char *conf, size_t size )
{
    if (!low_memory_chunk_wanted( runtime_dxvk_source == DXVK_SOURCE_OFFICIAL, version, conf )) return 1;
    if (!launcher_dxvk_config_add( conf, size, LOW_MEMORY_CHUNK_LINE, sizeof(LOW_MEMORY_CHUNK_LINE) - 1 )) return 0;
    log_line( "[DXVK] %s: dxvk.maxChunkSize = 32 for every game on our build -- Vulkan memory asked for in chunks "
              "of 32 MB at most, not up to 256; a dxvk.conf beside the game can choose another", version );
    return 1;
}

/* dxvk-pipeline-libraries-only and dxvk-shader-cache-keep-entries in
 * settings.json (main): our DXVK 3.x build's shader options
 * (dxvk_shader_defaults.h). */
static int runtime_dxvk_pipeline_libraries_only = 1, runtime_dxvk_cache_keep = 1;

/* After the chunk line and before the launcher's options and the game's
 * dxvk.conf, either of which can choose another. Returns 0 when a line
 * does not fit. */
static int runtime_dxvk_shader_defaults( const char *version, char *conf, size_t size )
{
    int official = runtime_dxvk_source == DXVK_SOURCE_OFFICIAL;

    switch (dxvk_shader_default( runtime_dxvk_pipeline_libraries_only, official, version, conf, DXVK_GPL_OPTION ))
    {
    case DXVK_SHADER_NOT_OURS:
        return 1;
    case DXVK_SHADER_OFF:
        log_line( "[DXVK] %s: dxvk.enableGraphicsPipelineLibrary left to DXVK, optimized pipelines compiled again in "
                  "the background (dxvk-pipeline-libraries-only off)", version );
        break;
    case DXVK_SHADER_CHOSEN:
        log_line( "[DXVK] %s: dxvk.enableGraphicsPipelineLibrary as the game's profile chose", version );
        break;
    case DXVK_SHADER_ADD:
        if (!launcher_dxvk_config_add( conf, size, DXVK_GPL_LINE, sizeof(DXVK_GPL_LINE) - 1 )) return 0;
        log_line( "[DXVK] %s: dxvk.enableGraphicsPipelineLibrary = True -- pipelines linked from shader libraries, "
                  "none compiled again optimized in the background (dxvk-pipeline-libraries-only; a dxvk.conf beside "
                  "the game or the launcher's DXVK option can choose another)", version );
        break;
    }
    /* The cache's line only turns it off: our patch keeps entries unless told. */
    switch (dxvk_shader_default( !runtime_dxvk_cache_keep, official, version, conf, DXVK_CACHE_KEEP_OPTION ))
    {
    case DXVK_SHADER_ADD:
        if (!launcher_dxvk_config_add( conf, size, DXVK_CACHE_KEEP_OFF_LINE, sizeof(DXVK_CACHE_KEEP_OFF_LINE) - 1 ))
            return 0;
        log_line( "[DXVK] %s: shader cache written in batches of 32 and dropped at a broken entry, as upstream "
                  "(dxvk-shader-cache-keep-entries off)", version );
        break;
    case DXVK_SHADER_CHOSEN:
        log_line( "[DXVK] %s: dxvk.shaderCacheKeepEntries as the game's profile chose", version );
        break;
    default:
        log_line( "[DXVK] %s: shader cache entries kept -- written whenever its queue is empty, a broken last entry "
                  "cut off (dxvk-shader-cache-keep-entries)", version );
        break;
    }
    return 1;
}
#endif

/* low-memory=0 is read with the game's settings; here the file that turns it
 * off, beside the program or beside the bootstrapper an Unreal game was
 * started in place of, and the mark's path beside the settings file of the
 * program chosen, as the first run's (runtime_first_run). */
static void runtime_low_memory_prepare( const char *target, const char *settings_target )
{
    const char *folders[2] = { target, settings_target };
    char path[1024], settings[1024];
    int i;

    for (i = 0; i < 2 && runtime_low_memory; i++)
    {
        const char *slash = strrchr( folders[i], '/' );
        int length = slash ? snprintf( path, sizeof(path), "%.*s" LOW_MEMORY_OFF_FILE,
                                       (int)(slash + 1 - folders[i]), folders[i] ) : -1;

        if (length > 0 && (size_t)length < sizeof(path) && !access( path, F_OK ))
        {
            runtime_low_memory = 0;
            runtime_low_memory_from = LOW_MEMORY_OFF_FILE;
        }
    }
    runtime_low_memory_mark[0] = 0;
    if (settings_target[1] != ':' &&
        launcher_program_settings_path( RUNTIME_DIR, settings_target, settings, sizeof(settings) ))
        low_memory_mark_path( settings, runtime_low_memory_mark, sizeof(runtime_low_memory_mark) );
}

/* The shader caches' folders (shader_cache.h), set before Mesa
 * starts (the Vulkan probe, the launcher) and before a program's environment
 * is made: on the card outside switch/wine unless shader-cache-outside-wine
 * is false, each moved there from where the other setting kept it, and
 * Mesa's caches of another Mesa removed. MESA_SHADER_CACHE_MAX_SIZE is no
 * cap here: Mesa's one-file cache (MESA_DISK_CACHE_SINGLE_FILE, set by
 * mesa-switch's EGL, and mesa-switch's kind on Switch when none of the three
 * kinds is set: disk_cache.c, disk_cache_switch_single_file_default) evicts
 * nothing; it stays for the multi-file kind a player may
 * choose. */
static void runtime_shader_cache_setup( int on_card )
{
    struct shader_cache_moved moved;
    struct stat st;
    unsigned int older, files, kept;
    char none[64] = "";
    int which;

    if (on_card)
    {
        mkdir( SHADER_CACHE_CARD, 0777 );
        if (stat( SHADER_CACHE_CARD, &st ) || !S_ISDIR( st.st_mode ))
        {
            log_line( "[INIT] shader caches: could not make " SHADER_CACHE_CARD "; they stay in switch/wine" );
            on_card = 0;
        }
    }
    shader_cache_on_card = on_card;
    for (which = 0; which < SHADER_CACHE_COUNT; which++)
    {
        const char *name = shader_cache_places[which].name, *to = shader_cache_dir( which );

        shader_cache_move( which, &moved );
        if (moved.whole) log_line( "[INIT] shader caches: %s's folder moved to %s", name, to );
        else if (moved.moved || moved.dropped || moved.left > 0)
            log_line( "[INIT] shader caches: %s's -- %u moved to %s, %u older removed, %d left where they were",
                      name, moved.moved, to, moved.dropped, moved.left > 0 ? moved.left : 0 );
        else snprintf( none + strlen( none ), sizeof(none) - strlen( none ), "%s%s's", none[0] ? ", " : "", name );
        /* DXVK makes its folder when it first writes, as before. */
        if (on_card || which != SHADER_CACHE_DXVK) mkdir( to, 0777 );
    }
    /* Said on every start, so a log whose game compiled every shader shows
     * the move looked and found none where the other setting keeps them
     * */
    if (none[0])
        log_line( "[INIT] shader caches: nothing of %s to move from %s", none,
                  on_card ? "switch/wine's AppData/Local" : SHADER_CACHE_CARD );
    if (on_card && ((older = shader_cache_remove_older_mesa( &files, &kept )) || kept))
        log_line( "[INIT] shader caches: %u folder(s) of another Mesa removed from " SHADER_CACHE_CARD " (%u file(s))"
                  "%s -- NVK names its shaders by Mesa's version only, this Mesa's are in " SHADER_CACHE_MESA_NAME,
                  older, files, kept ? ", some left for the next start" : "" );
    setenv( "MESA_SHADER_CACHE_DIR", shader_cache_dir( SHADER_CACHE_MESA ), 1 );
    setenv( "MESA_SHADER_CACHE_MAX_SIZE", "256M", 1 );
    /* sd_cache.c: Mesa's cache files go to the card in chunks, not a shader
     * or two at a time (shader-cache-writes-held). */
    log_line( "[INIT] Mesa's shader cache written to the card %s (shader-cache-writes-held)",
              wine_nx_sd_cache_shader_folder( shader_cache_dir( SHADER_CACHE_MESA ) )
                  ? "in chunks of 256 KB or what waited 2 s, held through Mesa's seeks to the end"
                  : "as before, held writes sent at each seek to the end" );
    log_line( "[INIT] shader caches of Mesa, DXVK and VKD3D %s (shader-cache-outside-wine)",
              on_card ? "in " SHADER_CACHE_CARD ", kept when switch/wine is installed afresh; Mesa's in "
                        SHADER_CACHE_MESA_NAME
                      : "in switch/wine's AppData/Local, as before: a fresh switch/wine takes them" );
}

/* Whether DXVK finds this game's cache from earlier runs, and if not, why: a
 * game that compiles its pipelines again stutters for its first minutes, and
 * DXVK's own "No state cache file found" leaves a first run and a cache
 * removed by hand looking the same. In the DXVK folder of shader_cache.h,
 * the version not in either name: DXVK before 2.7, Sarek and GPL-async keep
 * <exe name>.dxvk-cache (DxvkStateCache::getCacheFileName); 3.x keeps
 * <hash>.dxvk.lut and .dxvk.bin, the hash FNV-1a 64 of the exe's name with
 * the backslash before it (DxvkShaderCache::getDefaultFilePaths: its second
 * find_last_of starts at the backslash the first one found, so the folder
 * is not hashed, whatever its comment says). */
static void runtime_report_dxvk_state_cache( const char *target )
{
    char path[512], name[160], bin[40];
    const char *dir = shader_cache_dir( SHADER_CACHE_DXVK ), *base = target, *dot, *p;
    unsigned long long hash = (0xcbf29ce484222325ull ^ '\\') * 0x100000001b3ull;
    struct stat st;
    int entries, mesa, found = 0;

    for (p = target; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
    for (p = base; *p; p++) hash = (hash ^ (unsigned char)*p) * 0x100000001b3ull;
    snprintf( bin, sizeof(bin), "%016llx.dxvk.bin", hash );
    dot = strrchr( base, '.' );
    snprintf( name, sizeof(name), "%.*s", dot ? (int)(dot - base) : (int)strlen( base ), base );
    snprintf( path, sizeof(path), "%s/%s.dxvk-cache", dir, name );
    if (!stat( path, &st ))
    {
        if (st.st_size) log_line( "[DXVK] state cache %s.dxvk-cache: %lld KB from earlier runs", name,
                                  (long long)st.st_size >> 10 );
        else log_line( "[DXVK] state cache %s.dxvk-cache: an empty file, the last run wrote nothing to it", name );
        found = 1;
    }
    snprintf( path, sizeof(path), "%s/%s", dir, bin );
    if (!stat( path, &st ))
    {
        log_line( "[DXVK] shader cache %s (DXVK 3, %s): %lld KB from earlier runs", bin, base,
                  (long long)st.st_size >> 10 );
        found = 1;
    }
    if (found) return;
    entries = runtime_folder_entries( dir );
    mesa = runtime_folder_entries( shader_cache_dir( SHADER_CACHE_MESA ) );
    if (entries <= 0 && mesa <= 0)
        log_line( "[DXVK] state cache %s.dxvk-cache, shader cache %s: none -- no game's DXVK cache and Mesa's "
                  "shader cache empty too: %s; shaders compile again for the first minutes and the cache builds up "
                  "over the next runs", name, bin,
                  shader_cache_on_card ? "the first runs with the caches in " SHADER_CACHE_CARD ", or that folder "
                                         "was removed"
                                       : "switch/wine installed afresh or its AppData/Local removed" );
    else if (entries < 0)
        log_line( "[DXVK] state cache %s.dxvk-cache, shader cache %s: none -- no DXVK cache folder yet: no game "
                  "has run with DXVK here, or the folder was removed", name, bin );
    else if (!entries)
        log_line( "[DXVK] state cache %s.dxvk-cache, shader cache %s: none -- the cache folder %s is empty: no "
                  "game has kept a DXVK cache there yet, or its files were removed", name, bin, dir );
    else
        log_line( "[DXVK] state cache %s.dxvk-cache, shader cache %s: none -- other games have theirs: this one "
                  "has not run with DXVK here before, or its file was removed", name, bin );
}

/* Mesa's shader cache (MESA_SHADER_CACHE_DIR, runtime_shader_cache_setup),
 * for every game: whether its shaders come from earlier runs or compile on
 * this one, Vulkan's (NVK) and OpenGL's (nvc0) apart -- a game draws with one
 * of them, and the other's files say only that other games ran
 * (shader_cache_mesa_count). A few stats on the card before the game starts. */
static void runtime_report_mesa_shader_cache(void)
{
    struct shader_cache_mesa_files count;
    char parts[SHADER_CACHE_MESA_KINDS][64];
    int kind;

    shader_cache_mesa_count( shader_cache_dir( SHADER_CACHE_MESA ), &count );
    if (!count.files[SHADER_CACHE_NVK] && !count.files[SHADER_CACHE_OPENGL] && !count.files[SHADER_CACHE_OTHER])
    {
        log_line( "[MESA] shader cache: none -- this run compiles every shader and keeps them for the next (%s)",
                  shader_cache_dir( SHADER_CACHE_MESA ) );
        return;
    }
    for (kind = 0; kind < SHADER_CACHE_MESA_KINDS; kind++)
    {
        if (count.files[kind])
            snprintf( parts[kind], sizeof(parts[kind]), "%u file(s), %llu KB", count.files[kind],
                      count.bytes[kind] >> 10 );
        else snprintf( parts[kind], sizeof(parts[kind]), "none" );
    }
    log_line( "[MESA] shader cache: Vulkan (NVK) %s, OpenGL (nvc0) %s%s%s from earlier runs%s (%s)",
              parts[SHADER_CACHE_NVK], parts[SHADER_CACHE_OPENGL],
              count.files[SHADER_CACHE_OTHER] ? ", other " : "",
              count.files[SHADER_CACHE_OTHER] ? parts[SHADER_CACHE_OTHER] : "",
              count.seen >= SHADER_CACHE_MESA_MAX ? " (counted up to the first 1024 entries)" : "",
              shader_cache_dir( SHADER_CACHE_MESA ) );
}

/* A game known to draw with OpenGL (games/mewgenics.h, Tyler Glaiel's engine):
 * Mesa's own text of a shader that did not compile or link, which the game's
 * dialog leaves out -- the white screen of Mewgenics after "Error while
 * compiling water_flow.shader". MESA_GLSL=errors has Mesa write the
 * source and the compiler's log of such a shader; a release Mesa writes
 * nothing of it unless MESA_DEBUG is set (mesa_log_if_debug), and then to its
 * stderr, which this log does not get: MESA_LOG_FILE puts it in logs/mesa.txt,
 * made only when Mesa has something to say. The player's own values win. */
static void runtime_opengl_diagnostics( const char *target )
{
    if (!glaiel_target( target )) return;
    setenv( "MESA_GLSL", "errors", 0 );
    setenv( "MESA_DEBUG", "1", 0 );
    setenv( "MESA_LOG_FILE", RUNTIME_LOGS "/mesa.txt", 0 );
    log_line( "[MESA] OpenGL game: shaders that fail to compile or link written by Mesa to "
              RUNTIME_LOGS "/mesa.txt (MESA_GLSL=%s MESA_DEBUG=%s)", getenv( "MESA_GLSL" ), getenv( "MESA_DEBUG" ) );
}

/* dxvk.conf is the one file DXVK reads (DXVK_CONFIG_FILE in
 * runtime_environment), and an earlier game's lines stay in it until it is
 * written again. It is written with the program's settings when they are
 * read with Direct3D on DXVK; a run on DXVK that did not write it -- its
 * settings not read (a Windows path, a file too large), or its game's own
 * settings choosing Direct3D 11 or 12 over Wine's (game_settings_d3d_api)
 * -- writes it here with the game's own dxvk.conf beside it, or removes it
 * when there is none. Before, such a run read the last game's. */
static void runtime_dxvk_conf_fallback( const char *target, const char *why )
{
    static struct launcher_kv graphics, game;
    char game_conf[520], *slash;
    const char *from = "no lines (the file removed)";

    graphics.text[0] = 0;
    snprintf( game_conf, sizeof(game_conf), "%s", target );
    if ((slash = strrchr( game_conf, '/' )) &&
        (size_t)(slash + 1 - game_conf) + sizeof("dxvk.conf") <= sizeof(game_conf))
    {
        strcpy( slash + 1, "dxvk.conf" );
        if (launcher_kv_load( &game, game_conf ) && game.size &&
            launcher_dxvk_config_add( graphics.text, sizeof(graphics.text), game.text, game.size ))
            from = game_conf;
    }
    graphics.size = strlen( graphics.text );
    if (!launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" ))
    {
        log_line( "[DXVK] %s: dxvk.conf could not be written, and DXVK may read an earlier game's lines", why );
        return;
    }
    runtime_dxvk_conf_written = 1;
    log_line( "[DXVK] %s: dxvk.conf written with %s, so DXVK does not read an earlier game's lines", why, from );
}

/* The Direct3D 12 mark's path beside the settings file, and the file that
 * turns it off beside the program (d3d12_mark.h). */
static void runtime_d3d12_mark_prepare( const char *target, const char *settings_path )
{
    char path[1024];
    const char *slash = strrchr( target, '/' );
    int length = slash ? snprintf( path, sizeof(path), "%.*s" D3D12_MARK_OFF_FILE, (int)(slash + 1 - target), target )
                       : -1;

    if (runtime_d3d12_mark_on && length > 0 && (size_t)length < sizeof(path) && !access( path, F_OK ))
    {
        runtime_d3d12_mark_on = 0;
        runtime_d3d12_mark_from = D3D12_MARK_OFF_FILE;
    }
    d3d12_mark_path( settings_path, runtime_d3d12_mark, sizeof(runtime_d3d12_mark) );
}

/* Read by win32u's recorder of pipelines (dlls/win32u/nx_pipeline_record.c)
 * when the game makes its first Vulkan instance or device: the game's folder
 * (nxp_game_dir of the program whose settings apply) and the graphics release
 * the runtime put in place (pipeline_tag.h), the same the launcher's prebuild
 * works out. Empty: nothing recorded -- Wine's Direct3D, no DXVK on the card,
 * or pipeline-record off. */
char wine_nx_pipeline_tag[NXP_TAG_MAX], wine_nx_pipeline_game[NXP_GAME_MAX];

/* The release a game's last start took, for the launcher's prebuild: what the
 * settings alone do not tell -- a profile's DXVK, a stand-in for one not on
 * the card. <Mesa's folder>/prebuilt/<game>.tag, written when it
 * changes. */
static int runtime_prebuild_tag_path( char *out, size_t size, const char *game )
{
    const char *mesa = getenv( "MESA_SHADER_CACHE_DIR" );
    int n;

    if (!mesa || !mesa[0]) return 0;
    n = snprintf( out, size, "%s/prebuilt/%s.tag", mesa, game );
    return n > 0 && (size_t)n < size;
}

static void runtime_prebuild_note_tag( const char *game, const char *tag )
{
    char path[640], dir[640], *slash, last[NXP_TAG_MAX];

    if (!runtime_prebuild_tag_path( path, sizeof(path), game )) return;
    if (read_first_line( path, last, sizeof(last) ) && !strcmp( last, tag )) return;
    snprintf( dir, sizeof(dir), "%s", path );
    if ((slash = strrchr( dir, '/' ))) *slash = 0;
    mkdir( dir, 0777 );
    write_line( path, tag );
}

extern void pipeline_prebuild_note_start_once( const char *game ) __attribute__((weak));

static void runtime_pipeline_tag( const char *target, int graphics, int vkd3d, const char *dxvk_version,
                                  const char *vkd3d_version )
{
    char tag[NXP_TAG_MAX], game[NXP_GAME_MAX];

    wine_nx_pipeline_tag[0] = wine_nx_pipeline_game[0] = 0;
    if (!runtime_pipeline_record || !graphics) return;
    if (!pipeline_tag_make( tag, sizeof(tag), vkd3d, runtime_dxvk_source_name( runtime_dxvk_source ),
                            dxvk_version, vkd3d_version ))
    {
        log_line( "[PIPEREC] the graphics release's name is too long for a tag: nothing recorded" );
        return;
    }
    nxp_game_dir( game, runtime_chain_owner_or( target ) );
    memcpy( wine_nx_pipeline_game, game, sizeof(game) );
    memcpy( wine_nx_pipeline_tag, tag, sizeof(tag) );
    /* The record files' sizes as the game starts, for the clean exit's mark,
     * when the launcher's prebuild did not note them: started from HOME's
     * restart, run-next.txt, a restart into the game, the prebuild off. */
    if (&pipeline_prebuild_note_start_once) pipeline_prebuild_note_start_once( game );
    runtime_prebuild_note_tag( game, tag );
    log_line( "[PIPEREC] tag %s, game %s: the Vulkan pipelines the game makes are recorded to %s/%s "
              "(pipeline-record)", tag, game, NXP_PIPELINES_DIR, game );
}

/* A game an earlier run marked for Direct3D 12 (d3d12_mark.h) and set to
 * Direct3D DXVK, the default, takes DXVK + VKD3D: the VKD3D its settings
 * name, or the newest on the card (vkd3d_resolve_version), which the
 * launcher fetched before the start as it does for that renderer; and a
 * DXVK that pairs with VKD3D, as the settings reader makes it when DXVK +
 * VKD3D is chosen (launcher_settings_read). After the settings are read and
 * before the DXVK block, whose profile and memory mark then leave the
 * paired DXVK alone. A game whose own settings choose Direct3D 11 or 12
 * (game_settings_d3d_api) keeps that: the launcher neither fetches VKD3D
 * for it (program_d3d12_marked) nor says it will take it. */
static NTSTATUS runtime_target_machine( const char *path, USHORT *machine );

static void runtime_d3d12_mark_take( const char *target, const char *settings_path )
{
    char reason[300] = "";
    const char *mark;
    USHORT machine;
    int marked;

    runtime_d3d12_mark_prepare( target, settings_path );
    marked = runtime_d3d12_mark[0] && d3d12_mark_read( runtime_d3d12_mark, reason, sizeof(reason) );
    mark = path_basename( runtime_d3d12_mark );
    if (!reason[0]) snprintf( reason, sizeof(reason), "no reason written" );
    runtime_d3d12_game_api = runtime_target_machine( target, &machine ) ? 0 :
                             game_settings_d3d_api( WINE_ROOT, target, machine );
    if (marked && runtime_d3d12_mark_on && runtime_d3d12_game_api)
    {
        log_line( "[D3D12] %s from an earlier run (%s): the game's own settings choose Direct3D %s, which stays",
                  mark, reason, runtime_d3d12_game_api == 11 ? "11" : runtime_d3d12_game_api == 12 ? "12" :
                  "(unreadable)" );
        return;
    }
    switch (d3d12_mark_step( marked, runtime_d3d12_mark_on, runtime_d3d == LAUNCHER_D3D_DXVK ))
    {
    case D3D12_MARK_NONE:
        return;
    case D3D12_MARK_OFF:
        log_line( "[D3D12] off (%s): %s from an earlier run (%s) kept, Direct3D stays as the game's settings choose",
                  runtime_d3d12_mark_from, mark, reason );
        return;
    case D3D12_MARK_CHOSEN:
        log_line( "[D3D12] %s from an earlier run (%s): the game's settings choose Direct3D %s, which stays",
                  mark, reason, runtime_d3d == LAUNCHER_D3D_WINE ? "Wine" : "DXVK + VKD3D" );
        return;
    }
    runtime_d3d = LAUNCHER_D3D_DXVK_VKD3D;
    if (runtime_dxvk_source == DXVK_SOURCE_SAREK ||
        (runtime_dxvk_version[0] && !launcher_dxvk_vkd3d_compatible( runtime_dxvk_source, runtime_dxvk_version )))
    {
        runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;
        runtime_dxvk_version[0] = 0;
    }
    log_line( "[D3D12] %s from an earlier run (%s): Direct3D DXVK + VKD3D over the game's choice, DXVK, with VKD3D "
              "%s and DXVK %s; choosing the Direct3D renderer in Game Settings forgets it, d3d12-mark=0 in the "
              "game's settings or " D3D12_MARK_OFF_FILE " turns it off", mark, reason,
              runtime_vkd3d_version[0] ? runtime_vkd3d_version : "newest on the card",
              runtime_dxvk_version[0] ? runtime_dxvk_version : "newest" );
}

static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params( const char *target,
                                                                   UNICODE_STRING *main_nt_name,
                                                                   char *dos_path, size_t dos_path_size )
{
    RTL_USER_PROCESS_PARAMETERS *params;
    int api = game_settings_d3d_api( WINE_ROOT, target, main_image_info.Machine );
    char nt_path[640], dll_path[1024], current_dir[512];
    char cmdline[1024], args_buf[896], args_path[512];
    char fex_environment[NX_FEX_OPTION_COUNT * 80 + 64];
    size_t chars, size, fex_environment_size;
    WCHAR *cursor;
    const char *cmdline_str, *dxvk_hud = launcher_hud_values[runtime_dxvk_hud];
    char dxvk_dir[96], vkd3d_dir[96], vkd3d_path[104] = "", graphics_path[208] = "";
    struct dxvk_version dxvk = {0}, vkd3d = {0};
    int left4dead = 0;
    NTSTATUS status;

    if (api < 0) return NULL;
    runtime_d3d12_game_api = api;
    if (api) runtime_d3d = api == 11 ? LAUNCHER_D3D_DXVK : LAUNCHER_D3D_DXVK_VKD3D;
    if (runtime_d3d != LAUNCHER_D3D_WINE)
    {
        if (!runtime_dxvk_conf_written)
            runtime_dxvk_conf_fallback( target, api ? "the game's own settings chose Direct3D on DXVK"
                                                    : "the program's settings were not read" );
        runtime_dxvk_stand_in( main_image_info.Machine );
        dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, main_image_info.Machine, runtime_dxvk_version, &dxvk );
        if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)
            vkd3d_resolve_version( RUNTIME_DIR, main_image_info.Machine, runtime_vkd3d_version, &vkd3d );
    }

    if (!target_to_dos_path( target, dos_path, dos_path_size )) return NULL;
    if ((status = runtime_prepare_left4dead( target, dos_path, &left4dead )))
    {
        log_line( "[FAIL] Left 4 Dead startup setup status=%08x", status );
        return NULL;
    }
    fex_environment_size = runtime_fex_environment( target, fex_environment, sizeof(fex_environment) );
    dos_dirname( dos_path, current_dir, sizeof(current_dir) );
    snprintf( nt_path, sizeof(nt_path), "\\??\\%s", dos_path );
    if (vkd3d.installed &&
        launcher_vkd3d_version_directory( main_image_info.Machine, vkd3d.bundled ? "" : vkd3d.version,
                                          vkd3d_dir, sizeof(vkd3d_dir) ))
    {
        snprintf( vkd3d_path, sizeof(vkd3d_path), "C:\\%s;", vkd3d_dir );
        log_line( "[VKD3D] payload C:\\%s; application-local DLLs take priority", vkd3d_dir );
    }
    /* Keep native DXVK DLLs separate for each guest architecture. */
    if (dxvk.installed &&
        launcher_dxvk_version_directory( main_image_info.Machine, runtime_dxvk_source,
                                         dxvk.bundled ? "" : dxvk.version,
                                         dxvk_dir, sizeof(dxvk_dir) ))
    {
        snprintf( graphics_path, sizeof(graphics_path), "%sC:\\%s;", vkd3d_path, dxvk_dir );
        if (dxvk.version[0])
            log_line( "[DXVK] %s payload C:\\%s (version %s); application-local DLLs take priority",
                      main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 ? "AMD64" : "x86", dxvk_dir, dxvk.version );
        else
            log_line( "[DXVK] %s bundled payload C:\\%s; application-local DLLs take priority",
                      main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 ? "AMD64" : "x86", dxvk_dir );
        runtime_report_dxvk_state_cache( target );
    }
    else if (runtime_d3d != LAUNCHER_D3D_WINE)
        log_line( "[DXVK] selected payload is not installed (%s %s); using Wine Direct3D",
                  runtime_dxvk_source_name( runtime_dxvk_source ), runtime_dxvk_version[0] ? runtime_dxvk_version : "newest" );
    runtime_pipeline_tag( target, graphics_path[0] != 0, vkd3d_path[0] != 0, dxvk.version, vkd3d.version );
    snprintf( dll_path, sizeof(dll_path), "%s;%sC:\\windows\\system32;C:\\windows;C:\\",
              current_dir, graphics_path );
    /* The current directory ends in a backslash, as RtlSetCurrentDirectory_U
     * stores it; relative paths are appended to it directly. */
    if ((chars = strlen( current_dir )) && current_dir[chars - 1] != '\\' && chars + 1 < sizeof(current_dir))
        memcpy( current_dir + chars, "\\", 2 );

    /* Read args.txt next to the target NRO (sdmc:/switch/wine/args.txt).
     * Format expected: "<argv[0]> <args...>" — a full Win32 command line.
     * If present, use it verbatim as CommandLine so curl etc. see args via
     * GetCommandLineA/W. Otherwise use the quoted executable path. */
    {
        char input_path[768];
        struct launcher_kv kv;
        int loaded = target[1] == ':' ?
            input_profile_global( RUNTIME_DIR, wine_nx_swkbd_auto_enabled, &wine_nx_input_profile,
                                  &kv, input_path, sizeof(input_path) ) :
            input_profile_program( RUNTIME_DIR, runtime_chain_owner_or( target ), wine_nx_swkbd_auto_enabled,
                                   &wine_nx_input_profile, &kv, input_path, sizeof(input_path) );
        if (!loaded) log_line( "[INPUT] could not read controller settings" );
        wine_nx_swkbd_auto_enabled = wine_nx_input_profile.keyboard_auto;
    }
    /* Its own Box64 options, read when its first x86 code runs: SPEED2.box64.txt. */
    {
        extern char wine_nx_box64_options_path[] __attribute__((weak));

        if (&wine_nx_box64_options_path && target[1] != ':')
            launcher_sibling_path( target, ".box64.txt", wine_nx_box64_options_path, 512 );
    }

    if (!launcher_command_line( dos_path, runtime_gears_startup ? GEARS_STARTUP_ARGS : "",
                                cmdline, sizeof(cmdline) )) return NULL;
    cmdline_str = cmdline;
    if (target[1] != ':' && launcher_args_path( target, args_path, sizeof(args_path) ) &&
        read_first_line( args_path, args_buf, sizeof(args_buf) ) &&
        launcher_command_line( dos_path, args_buf, cmdline, sizeof(cmdline) ))
    {
        cmdline_str = cmdline;
        log_line( "[ARGS] from %s; CommandLine='%s'", args_path, cmdline_str );
    }
    else if (chain_args[0] && launcher_command_line( dos_path, chain_args, cmdline, sizeof(cmdline) ))
    {
        cmdline_str = cmdline;
        log_line( "[ARGS] from the program that asked for it (launch-chain); CommandLine='%s'", cmdline_str );
    }
    else if (!read_first_line( RUNTIME_DIR "/args.txt", args_buf, sizeof(args_buf) ) || !args_buf[0])
        log_line( "[ARGS] no args.txt; CommandLine='%s'", cmdline_str );
    else if (!launcher_args_match( args_buf, dos_path ))
        log_line( "[ARGS] args.txt is for another program; CommandLine='%s'", cmdline_str );
    else
    {
        snprintf( cmdline, sizeof(cmdline), "%s", args_buf );
        cmdline_str = cmdline;
        log_line( "[ARGS] CommandLine='%s'", cmdline_str );
    }

    if (!game_settings_append_arguments( WINE_ROOT, target, main_image_info.Machine, cmdline, sizeof(cmdline) )) return NULL;
    if (!kingdom_hearts_append_arguments( target, main_image_info.Machine, cmdline, sizeof(cmdline) )) return NULL;
    if (!tomb_raider_append_arguments( target, main_image_info.Machine, cmdline, sizeof(cmdline) )) return NULL;
    if (left4dead && !left4dead_append_arguments( cmdline, sizeof(cmdline) )) return NULL;
    if (api) log_line( "[ARGS] final CommandLine='%s'", cmdline );

    chars = strlen( current_dir ) + 1;
    chars += strlen( dll_path ) + 1;
    chars += strlen( dos_path ) + 1;
    chars += strlen( cmdline_str ) + 1;
    chars += strlen( dos_path ) + 1;
    chars += strlen( nt_path ) + 1;
    chars += sizeof(runtime_environment) + 2 * strlen( graphics_path ) + strlen( dxvk_hud ) - 1;
    chars += shader_cache_environment_chars();
    chars += fex_environment_size + runtime_extra_environment_size;
    if (left4dead) chars += sizeof(LEFT4DEAD_ENVIRONMENT) - 1;
    size = sizeof(*params) + chars * sizeof(WCHAR);

    if (!(params = calloc( 1, size ))) return NULL;
    params->AllocationSize = size;
    params->Size = size;
    params->Flags = PROCESS_PARAMS_FLAG_NORMALIZED;
    /* The Switch runtime presents one foreground desktop application.  Use
     * the standard Win32 startup hint so applications maximize their own
     * top-level window while dialogs and child windows keep normal sizing. */
    params->dwFlags = STARTF_USESHOWWINDOW;
    params->wShowWindow = SW_SHOWMAXIMIZED;
    params->ProcessGroupId = GetCurrentProcessId();

    cursor = (WCHAR *)(params + 1);
    put_process_string( &cursor, &params->CurrentDirectory.DosPath, current_dir );
    put_process_string( &cursor, &params->DllPath, dll_path );
    put_process_string( &cursor, &params->ImagePathName, dos_path );
    put_process_string( &cursor, &params->CommandLine, cmdline_str );
    put_process_string( &cursor, &params->WindowTitle, dos_path );
    put_process_string( &cursor, main_nt_name, nt_path );
    params->Environment = cursor;
    cursor = runtime_put_environment( cursor, runtime_d3d == LAUNCHER_D3D_WINE,
                                      runtime_dxvk_source == DXVK_SOURCE_GPLASYNC && dxvk.installed,
                                      dxvk_hud, graphics_path, fex_environment, fex_environment_size,
                                      runtime_extra_environment, runtime_extra_environment_size, left4dead );
    params->EnvironmentSize = (cursor - (WCHAR *)params->Environment) * sizeof(WCHAR);
    /* Read back from the block the program gets, not from what was meant
     * for it: the hint was set where the program never looked. */
    {
        char hints[160];

        if (runtime_sdl_environment_line( params->Environment, hints, sizeof(hints) ))
            log_line( "[SDL] the program's environment has %s: an SDL game takes the pad through XInput", hints );
        else
            log_line( "[SDL] the program's environment has no SDL hints: an SDL game looks for the pad "
                      "through raw input, which does not list it" );
    }

    params->hStdInput = runtime_open_std_file( RUNTIME_LOGS "/stdin.txt", GENERIC_READ, FILE_OPEN_IF );
    params->hStdOutput = runtime_open_std_file( RUNTIME_LOGS "/stdout.txt", GENERIC_WRITE, FILE_OVERWRITE_IF );
    params->hStdError = runtime_open_std_file( RUNTIME_LOGS "/stderr.txt", GENERIC_WRITE, FILE_OVERWRITE_IF );
    log_line( "[STDIO] stdin=%p stdout=%p stderr=%p (" RUNTIME_LOGS "/std*.txt)",
              params->hStdInput, params->hStdOutput, params->hStdError );
    horizon_mark_std_stream( params->hStdOutput, 1 );
    horizon_mark_std_stream( params->hStdError, 2 );
    return params;
}

static void runtime_init_peb_process( TEB *teb, void *module,
                                      RTL_USER_PROCESS_PARAMETERS *params )
{
    PEB *peb = teb->Peb;

    peb->ImageBaseAddress           = module;
    peb->ProcessParameters          = params;
    peb->NumberOfProcessors         = cpu_count;
    peb->OSMajorVersion             = 10;
    peb->OSMinorVersion             = 0;
    peb->OSBuildNumber              = 19045;
    peb->OSPlatformId               = VER_PLATFORM_WIN32_NT;
    peb->ImageSubSystem             = main_image_info.SubSystemType;
    peb->ImageSubSystemMajorVersion = main_image_info.MajorSubsystemVersion;
    peb->ImageSubSystemMinorVersion = main_image_info.MinorSubsystemVersion;
    /* Before the process heap is made (loader.c): every heap reads it there. */
    if (runtime_heap_check)
    {
        peb->NtGlobalFlag |= (ULONG)runtime_heap_check;
        /* What each does in heap_flags_from_global_flag: 0x40 sets the other
         * two as well; 0x20 alone is the fill and the delayed free. */
        log_line( "[HEAP] debug flags on (heap-check.txt): NtGlobalFlag=0x%x --%s%s%s; nothing is checked at a free",
                  (unsigned int)peb->NtGlobalFlag,
                  runtime_heap_check & (FLG_HEAP_ENABLE_TAIL_CHECK | FLG_HEAP_VALIDATE_PARAMETERS) ?
                      " block tails" : "",
                  runtime_heap_check & (FLG_HEAP_ENABLE_FREE_CHECK | FLG_HEAP_VALIDATE_PARAMETERS) ?
                      ", freed blocks filled with 0xfeeefeee and held back for 1024 frees" : "",
                  runtime_heap_check & FLG_HEAP_VALIDATE_PARAMETERS ? ", parameters validated" : "" );
    }
}

static int dll_name_matches( const char *loaded, const char *wanted )
{
    return !strcasecmp( loaded, wanted );
}

static struct runtime_module *find_module_by_name( const char *name )
{
    unsigned int i;

    for (i = 0; i < module_count; i++)
        if (dll_name_matches( modules[i].name, name )) return &modules[i];
    return NULL;
}

static void *rva_ptr( const struct runtime_module *module, DWORD rva, SIZE_T bytes )
{
    if (!rva || rva >= module->size) return NULL;
    if (bytes > module->size - rva) return NULL;
    return (char *)module->base + rva;
}

static IMAGE_NT_HEADERS64 *runtime_nt_headers( void *module )
{
    IMAGE_DOS_HEADER *dos = module;

    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    return (IMAGE_NT_HEADERS64 *)((char *)module + dos->e_lfanew);
}

/* Whether the image at module is the file at path: the same section table and
 * size of image. Wine maps its builtin of the same name in place of a Wine
 * builtin it is given (dlls/ntdll/unix/loader.c, load_builtin), and an early build ran
 * the DLL repository's ntdll.dll while the log named the fork's
 * The section table is the build's layout, and the
 * ARM64X fixups of the headers leave it as it is. */
static int runtime_image_is_file( void *module, const char *path, unsigned int *mapped_size,
                                  unsigned int *file_size )
{
    const IMAGE_NT_HEADERS64 *nt = runtime_nt_headers( module ), *file_nt;
    unsigned char header[4096];
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)header;
    size_t got, table;
    FILE *file;

    *mapped_size = nt ? nt->OptionalHeader.SizeOfImage : 0;
    *file_size = 0;
    if (!nt || !(file = fopen( path, "rb" ))) return 0;
    got = fread( header, 1, sizeof(header), file );
    fclose( file );
    if (got < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
        (size_t)dos->e_lfanew + sizeof(*file_nt) > got)
        return 0;
    file_nt = (const IMAGE_NT_HEADERS64 *)(header + dos->e_lfanew);
    *file_size = file_nt->OptionalHeader.SizeOfImage;
    table = file_nt->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    if (file_nt->FileHeader.NumberOfSections != nt->FileHeader.NumberOfSections ||
        file_nt->FileHeader.SizeOfOptionalHeader != nt->FileHeader.SizeOfOptionalHeader ||
        (const unsigned char *)IMAGE_FIRST_SECTION( file_nt ) + table > header + got)
        return 0;
    return *file_size == *mapped_size && !memcmp( IMAGE_FIRST_SECTION( file_nt ), IMAGE_FIRST_SECTION( nt ), table );
}

static unsigned int map_pe_image( const char *path, void **module, SIZE_T *view_size )
{
    HANDLE file = 0, section = 0;
    unsigned int status;

    *module = NULL;
    *view_size = 0;

    status = runtime_open_exe( path, &file );
    if (status)
    {
        log_line( "[IMAGE] %s: the file could not be opened, status=%08x", path, status );
        return status;
    }

    /* Which of the two refused the image; the [IMAGE] line before this one,
     * from the server or from the view, says which check. */
    status = NtCreateSection( &section, SECTION_MAP_READ | SECTION_MAP_EXECUTE | SECTION_QUERY,
                              NULL, NULL, PAGE_EXECUTE_READ, SEC_IMAGE, file );
    if (!status)
    {
        status = NtMapViewOfSection( section, NtCurrentProcess(), module, 0, 0, NULL,
                                     view_size, ViewShare, 0, PAGE_EXECUTE_READ );
        if (status == STATUS_IMAGE_NOT_AT_BASE) status = STATUS_SUCCESS;
        if (status) log_line( "[IMAGE] %s: no view of its image, status=%08x", path, status );
        close_handle_object( section );
    }
    else log_line( "[IMAGE] %s: no image section of it, status=%08x", path, status );
    close_handle_object( file );
    return status;
}

static struct runtime_module *register_module( const char *path, void *base, SIZE_T size, int is_main )
{
    struct runtime_module *module;
    IMAGE_NT_HEADERS64 *nt;

    if (module_count >= MAX_RUNTIME_MODULES)
    {
        log_line( "[FAIL] module table full" );
        return NULL;
    }

    nt = runtime_nt_headers( base );
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        log_line( "[FAIL] %s mapped image does not look like PE32+", path );
        return NULL;
    }

    module = &modules[module_count++];
    memset( module, 0, sizeof(*module) );
    snprintf( module->path, sizeof(module->path), "%s", path );
    snprintf( module->name, sizeof(module->name), "%s", path_basename( path ) );
    path_dirname( path, module->dir, sizeof(module->dir) );
    module->base = base;
    module->size = size;
    module->nt = nt;
    module->is_main = is_main;

    log_line( "[LOAD] %s base=%p size=0x%lx entry=0x%x",
              module->name, module->base, (unsigned long)module->size,
              module->nt->OptionalHeader.AddressOfEntryPoint );
    return module;
}

static int find_dll_path( const struct runtime_module *parent, const char *dll, char *path, size_t size )
{
    if (parent && join_path( path, size, parent->dir, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, WINE_SYSTEM_DIR, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, WINE_DRIVE_C, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, RUNTIME_DIR, dll ) && file_exists( path )) return 1;
    return 0;
}

static struct runtime_module *load_dll_module( const struct runtime_module *parent, const char *dll,
                                               struct import_stats *stats )
{
    char path[512];
    void *base;
    SIZE_T size;
    unsigned int status;
    struct runtime_module *module;

    if ((module = find_module_by_name( dll ))) return module;
    if (!find_dll_path( parent, dll, path, sizeof(path) ))
    {
        log_line( "[MISS] DLL %s not found in local runtime paths", dll );
        stats->missing_dlls++;
        return NULL;
    }

    status = map_pe_image( path, &base, &size );
    if (status)
    {
        log_line( "[FAIL] load DLL %s status=%08x", path, status );
        stats->missing_dlls++;
        return NULL;
    }

    module = register_module( path, base, size, 0 );
    if (module) stats->loaded_dlls++;
    return module;
}

static void *resolve_forwarder( const struct runtime_module *parent, const char *forwarder,
                                struct import_stats *stats, int depth );

static void *resolve_export( const struct runtime_module *module, const char *name, WORD ordinal,
                             const struct runtime_module *parent, struct import_stats *stats, int depth )
{
    const IMAGE_DATA_DIRECTORY *dir = &module->nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY *exports;
    DWORD *functions, *names;
    WORD *ordinals;
    DWORD function_rva = 0;
    DWORD index;
    unsigned int i;

    if (!dir->VirtualAddress || !dir->Size) return NULL;
    exports = rva_ptr( module, dir->VirtualAddress, sizeof(*exports) );
    if (!exports) return NULL;

    functions = rva_ptr( module, exports->AddressOfFunctions, exports->NumberOfFunctions * sizeof(*functions) );
    names = rva_ptr( module, exports->AddressOfNames, exports->NumberOfNames * sizeof(*names) );
    ordinals = rva_ptr( module, exports->AddressOfNameOrdinals, exports->NumberOfNames * sizeof(*ordinals) );
    if (!functions || (!names && exports->NumberOfNames) || (!ordinals && exports->NumberOfNames)) return NULL;

    if (name)
    {
        for (i = 0; i < exports->NumberOfNames; i++)
        {
            const char *export_name = rva_ptr( module, names[i], 1 );

            if (!export_name || strcmp( export_name, name )) continue;
            index = ordinals[i];
            if (index >= exports->NumberOfFunctions) return NULL;
            function_rva = functions[index];
            break;
        }
        if (!function_rva) return NULL;
    }
    else
    {
        if (ordinal < exports->Base) return NULL;
        index = ordinal - exports->Base;
        if (index >= exports->NumberOfFunctions) return NULL;
        function_rva = functions[index];
    }

    if (function_rva >= dir->VirtualAddress && function_rva < dir->VirtualAddress + dir->Size)
    {
        const char *forwarder = rva_ptr( module, function_rva, 1 );

        if (!forwarder) return NULL;
        stats->forwarded++;
        return resolve_forwarder( parent, forwarder, stats, depth + 1 );
    }

    return rva_ptr( module, function_rva, 1 );
}

static void *resolve_forwarder( const struct runtime_module *parent, const char *forwarder,
                                struct import_stats *stats, int depth )
{
    char dll[128], name[128];
    const char *dot = strrchr( forwarder, '.' );
    struct runtime_module *module;

    if (!dot || dot == forwarder || depth > MAX_IMPORT_DEPTH) return NULL;
    if ((size_t)(dot - forwarder) >= sizeof(dll)) return NULL;
    memcpy( dll, forwarder, dot - forwarder );
    dll[dot - forwarder] = 0;
    if (!strchr( dll, '.' )) strncat( dll, ".dll", sizeof(dll) - strlen(dll) - 1 );
    snprintf( name, sizeof(name), "%s", dot + 1 );

    module = load_dll_module( parent, dll, stats );
    if (!module) return NULL;
    if (name[0] == '#') return resolve_export( module, NULL, (WORD)strtoul( name + 1, NULL, 10 ),
                                               parent, stats, depth + 1 );
    return resolve_export( module, name, 0, parent, stats, depth + 1 );
}

static int write_iat_entry( ULONGLONG *slot, void *value )
{
    void *protect_base = (void *)((uintptr_t)slot & ~(uintptr_t)0xfff);
    SIZE_T protect_size = ((uintptr_t)slot - (uintptr_t)protect_base) + sizeof(*slot);
    ULONG old_protect = 0;
    unsigned int status;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     PAGE_READWRITE, &old_protect );
    if (status)
    {
        log_line( "[FAIL] NtProtectVirtualMemory(IAT) status=%08x", status );
        return 0;
    }

    *slot = (ULONGLONG)(uintptr_t)value;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     old_protect, &old_protect );
    if (status) log_line( "[WARN] restore IAT protection status=%08x", status );
    return 1;
}

static void __attribute__((unused)) resolve_module_imports( struct runtime_module *module,
                                                            struct import_stats *stats, int depth )
{
    const IMAGE_DATA_DIRECTORY *dir = &module->nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *desc;
    unsigned int desc_count = 0;

    if (module->imports_scanned || module->resolving_imports) return;
    if (depth > MAX_IMPORT_DEPTH)
    {
        log_line( "[MISS] import recursion limit at %s", module->name );
        stats->unresolved++;
        return;
    }

    module->resolving_imports = 1;
    if (!dir->VirtualAddress || !dir->Size)
    {
        module->imports_scanned = 1;
        module->resolving_imports = 0;
        return;
    }

    desc = rva_ptr( module, dir->VirtualAddress, sizeof(*desc) );
    if (!desc)
    {
        log_line( "[FAIL] invalid import directory in %s", module->name );
        stats->unresolved++;
        module->resolving_imports = 0;
        return;
    }

    for (; desc->Name || desc->FirstThunk || desc->OriginalFirstThunk; desc++, desc_count++)
    {
        const char *dll_name;
        IMAGE_THUNK_DATA64 *lookup, *iat;
        DWORD lookup_rva;
        struct runtime_module *dll_module;
        unsigned int thunk_count = 0;

        if (desc_count > 512)
        {
            log_line( "[FAIL] too many import descriptors in %s", module->name );
            stats->unresolved++;
            break;
        }

        dll_name = rva_ptr( module, desc->Name, 1 );
        if (!dll_name)
        {
            log_line( "[FAIL] invalid import DLL name in %s", module->name );
            stats->unresolved++;
            continue;
        }

        stats->dlls++;
        log_line( "[IMPORT] %s -> %s", module->name, dll_name );
        dll_module = load_dll_module( module, dll_name, stats );
        if (!dll_module)
        {
            stats->unresolved++;
            continue;
        }

        resolve_module_imports( dll_module, stats, depth + 1 );

        lookup_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        lookup = rva_ptr( module, lookup_rva, sizeof(*lookup) );
        iat = rva_ptr( module, desc->FirstThunk, sizeof(*iat) );
        if (!lookup || !iat)
        {
            log_line( "[FAIL] invalid thunk table for %s in %s", dll_name, module->name );
            stats->unresolved++;
            continue;
        }

        for (; lookup->u1.AddressOfData; lookup++, iat++, thunk_count++)
        {
            const char *import_name = NULL;
            WORD ordinal = 0;
            void *target;

            if (thunk_count > 8192)
            {
                log_line( "[FAIL] too many thunks for %s in %s", dll_name, module->name );
                stats->unresolved++;
                break;
            }

            stats->imports++;
            if (IMAGE_SNAP_BY_ORDINAL64( lookup->u1.Ordinal ))
            {
                ordinal = IMAGE_ORDINAL64( lookup->u1.Ordinal );
                target = resolve_export( dll_module, NULL, ordinal, module, stats, depth + 1 );
            }
            else
            {
                IMAGE_IMPORT_BY_NAME *by_name = rva_ptr( module, (DWORD)lookup->u1.AddressOfData,
                                                          sizeof(*by_name) );

                if (!by_name)
                {
                    log_line( "[MISS] invalid import name rva=0x%llx in %s",
                              (unsigned long long)lookup->u1.AddressOfData, module->name );
                    stats->unresolved++;
                    continue;
                }
                import_name = by_name->Name;
                target = resolve_export( dll_module, import_name, 0, module, stats, depth + 1 );
            }

            if (!target)
            {
                if (import_name) log_line( "[MISS] %s!%s", dll_name, import_name );
                else log_line( "[MISS] %s ordinal %u", dll_name, ordinal );
                stats->unresolved++;
                continue;
            }

            if (write_iat_entry( &iat->u1.Function, target ))
            {
                stats->bound++;
                if (import_name) log_line( "[BIND] %s!%s -> %p", dll_name, import_name, target );
                else log_line( "[BIND] %s ordinal %u -> %p", dll_name, ordinal, target );
            }
            else stats->unresolved++;
        }
    }

    module->imports_scanned = 1;
    module->resolving_imports = 0;
}

/* Establish the process machine before server initialization and SEC_IMAGE. */
static NTSTATUS runtime_target_machine( const char *path, USHORT *machine )
{
    IMAGE_DOS_HEADER dos;
    struct { DWORD signature; IMAGE_FILE_HEADER file; WORD magic; } nt;
    FILE *file = fopen( path, "rb" );
    NTSTATUS status = STATUS_INVALID_IMAGE_FORMAT;
    if (!file) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (fread( &dos, sizeof(dos), 1, file ) == 1 && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && !fseek( file, dos.e_lfanew, SEEK_SET ) &&
        fread( &nt, sizeof(nt), 1, file ) == 1 && nt.signature == IMAGE_NT_SIGNATURE)
    {
        if ((nt.file.Machine == IMAGE_FILE_MACHINE_ARM64 && nt.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
#ifdef WINE_NX_BOX64_INTERPRETER
            || (nt.file.Machine == IMAGE_FILE_MACHINE_I386 && nt.magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
#endif
#ifdef WINE_NX_AMD64
            || (nt.file.Machine == IMAGE_FILE_MACHINE_AMD64 && nt.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
#endif
           ) { *machine = nt.file.Machine; status = STATUS_SUCCESS; }
    }
    fclose( file );
    return status;
}

static int launcher_machine( const char *path, unsigned short *machine )
{
    return runtime_target_machine( path, machine ) != STATUS_SUCCESS;
}

#ifdef WINE_NX_BOX64_INTERPRETER
extern NTSTATUS wine_nx_init_wow64_peb( RTL_USER_PROCESS_PARAMETERS *, void * );
extern NTSTATUS wine_nx_prepare_wow64_ntdll( HMODULE, HMODULE );
extern NTSTATUS wine_nx_loader_prepare_wow64( HMODULE *, void **, BOOL );

static void *runtime_wow64_initialize;
extern void (*wine_nx_wow64_thread_start)( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );

static NTSTATUS runtime_init_x86_context( TEB *teb, void *entry, void *arg )
{
    extern uintptr_t wine_nx_box64_window_base __attribute__((weak));
    extern uintptr_t wine_nx_box64_window_limit __attribute__((weak));
    I386_CONTEXT *ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
    XMM_SAVE_AREA32 fx = {0};
    uintptr_t window = &wine_nx_box64_window_base ? wine_nx_box64_window_base : 0;
    uintptr_t window_limit = &wine_nx_box64_window_limit ? wine_nx_box64_window_limit : 0x8000000;

    /* An entry point in the alias window is the guest's address plus its base. */
    if (window && (uintptr_t)entry - window < window_limit) entry = (void *)((uintptr_t)entry - window);
    if (!ctx || !get_wow_teb(teb) || !pLdrSystemDllInitBlock ||
        !pLdrSystemDllInitBlock->pRtlUserThreadStart || (ULONG_PTR)entry > 0xffffffff ||
        (ULONG_PTR)arg > 0xffffffff) return STATUS_INVALID_PARAMETER;
    memset( ctx, 0, sizeof(*ctx) );
    ctx->ContextFlags = CONTEXT_I386_ALL;
    ctx->Eax = PtrToUlong(entry); ctx->Ebx = PtrToUlong(arg);
    ctx->Esp = get_wow_teb(teb)->Tib.StackBase - 16;
    ctx->Eip = pLdrSystemDllInitBlock->pRtlUserThreadStart;
    ctx->SegCs = 0x23; ctx->SegDs = ctx->SegEs = ctx->SegGs = ctx->SegSs = 0x2b;
    ctx->SegFs = 0x53; ctx->EFlags = 0x202;
    ctx->FloatSave.ControlWord = 0x27f; ctx->FloatSave.TagWord = 0xffff;
    fx.ControlWord = 0x27f; fx.MxCsr = 0x1f80;
    memcpy( ctx->ExtendedRegisters, &fx, sizeof(fx) );
    return STATUS_SUCCESS;
}

static void runtime_start_x86_thread( PRTL_THREAD_START_ROUTINE entry, void *arg, BOOL suspend, TEB *teb )
{
    NTSTATUS status;
    if (suspend || !runtime_wow64_initialize) status = STATUS_NOT_SUPPORTED;
    else status = runtime_init_x86_context( teb, (void *)entry, arg );
    log_line( "[WOW64 THREAD] entry=%p TEB32=%p status=%08x", entry, get_wow_teb(teb), status );
    if (!status) call_pe_entry_point( runtime_wow64_initialize );
}

extern void wine_nx_load_apiset_dll(void);

/* The list of the fork's own modules this game uses (horizon_fork_dlls.h),
 * before its first module is loaded. Without fork-dlls/fork-dlls.txt nothing
 * is said and nothing changes. fork_fex: the game runs with the fork's FEX
 * (alias window or fork build), which a module marked "fex" needs; machine:
 * the game's, since system32's ntdll.dll is the fork's for a 64-bit game with
 * fork-ntdll.txt only (runtime_fork_ntdll). */
static void runtime_fork_dlls_prepare( int enabled, int fork_fex, USHORT machine )
{
    static const char list_path[] = WINE_NX_SHARED_ROOT "/" HORIZON_FORK_DLLS_FOLDER "/" HORIZON_FORK_DLLS_LIST;
    static struct horizon_fork_dlls listed;
    char data[2048];
    unsigned int i;
    size_t size;
    FILE *file;

    memset( &horizon_fork_dlls, 0, sizeof(horizon_fork_dlls) );
    if (!(file = fopen( list_path, "rb" ))) return;
    size = fread( data, 1, sizeof(data), file );
    fclose( file );
    if (!enabled)
    {
        log_line( "[FORKDLL] off for this game (%s); the DLL repository's modules run it",
                  runtime_fork_dlls ? "fork-dlls=0 in its settings or no-fork-dlls.txt in its folder"
                                    : "fork-dlls: false in settings.json" );
        return;
    }
    if (size == sizeof(data) || horizon_fork_dlls_parse( data, size, &listed ))
    {
        log_line( "[FORKDLL] %s cannot be read; none of the fork's modules is used", list_path );
        return;
    }
    runtime_fork_ntdll_listed = -1;
    for (i = 0; i < listed.count; i++)
        if (!strcmp( listed.dlls[i].path, "system32/ntdll.dll" )) runtime_fork_ntdll_listed = 1;
    if (strcmp( listed.commit, AUTORUN_COMMIT ))
    {
        log_line( "[FORKDLL] the modules in fork-dlls are of build %s and this runtime is %s; none is used",
                  listed.commit, AUTORUN_COMMIT[0] ? AUTORUN_COMMIT : "unknown" );
        return;
    }
    memcpy( horizon_fork_dlls.commit, listed.commit, sizeof(horizon_fork_dlls.commit) );
    for (i = 0; i < listed.count; i++)
    {
        const struct horizon_fork_dll *dll = &listed.dlls[i];
        const char *leaf = strrchr( dll->path, '/' ) + 1;
        char path[160];
        struct stat st;

        snprintf( path, sizeof(path), "%s/%s/%s", WINE_NX_SHARED_ROOT, HORIZON_FORK_DLLS_FOLDER, dll->path );
        /* The runtime maps ntdll.dll by its path (map_pe_image), past this
         * list: the 32-bit one always, and system32's for a 64-bit game in
         * runtime_prepare_arm64ec, which takes the fork's when it is ready
         * here. A 32-bit game's native loader opens system32's by name and
         * keeps the DLL repository's: the fork builds it for its ARM64EC code
         * only. And only for the game with fork-ntdll.txt, before its size is
         * looked at, so that no other game's start changes. */
        if (!strcmp( leaf, "ntdll.dll" ) && strcmp( dll->path, "system32/ntdll.dll" ))
            log_line( "[FORKDLL] %s: the runtime does not take ntdll.dll from fork-dlls; the DLL repository's is used",
                      dll->path );
        else if (!strcmp( dll->path, "system32/ntdll.dll" ) && machine != IMAGE_FILE_MACHINE_AMD64)
            log_line( "[FORKDLL] %s is for 64-bit games; the DLL repository's runs this one", dll->path );
        else if (!strcmp( dll->path, "system32/ntdll.dll" ) && !runtime_fork_ntdll)
            log_line( "[FORKDLL] %s: only for a game with fork-ntdll.txt in its folder; the DLL repository's is used",
                      dll->path );
        else if (!strcmp( dll->path, "system32/kernelbase.dll" ) && !runtime_fork_kernelbase64)
            log_line( "[FORKDLL] %s skipped by fork-kernelbase64=0 in its settings or no-fork-kernelbase64.txt "
                      "in its folder; the DLL repository's is used", dll->path );
        else if (stat( path, &st ) || (unsigned long long)st.st_size != dll->size)
            log_line( "[FORKDLL] %s: %s %llu bytes; the DLL repository's is used", dll->path,
                      access( path, F_OK ) ? "missing, the list has" : "not the size the list has,",
                      dll->size );
        else if ((dll->needs & HORIZON_FORK_DLL_NEEDS_FEX) && !fork_fex)
            log_line( "[FORKDLL] %s needs the fork's FEX, which this game does not run with; "
                      "the DLL repository's is used", dll->path );
        else
        {
            horizon_fork_dlls.dlls[horizon_fork_dlls.count++] = *dll;
            log_line( "[FORKDLL] %s ready (%llu bytes, build %s)", dll->path, dll->size, listed.commit );
        }
    }
}

/* Whether a game runs with the fork's WoW64 FEX (libwow64fex-fork.dll): a
 * 32-bit one under FEX outside the alias window (which has a build of its
 * own), with the fork's modules on, and the file on the card. */
static int runtime_choose_fex_fork( USHORT machine )
{
    if (!runtime_fex || runtime_fex_window || machine != IMAGE_FILE_MACHINE_I386 || !runtime_fork_dlls ||
        !runtime_fork_game)
        return 0;
    if (!access( WINE_SYSTEM_DIR "/" RUNTIME_FEX_FORK_DLL, R_OK )) return 1;
    log_line( "[CPU] no " RUNTIME_FEX_FORK_DLL " on the card; the DLL repository's FEX runs this game" );
    return 0;
}

/* Whether a game runs with the fork's ARM64EC FEX (libarm64ecfex-fork.dll):
 * a 64-bit one under FEX, with the fork's modules on (fork-dlls=0 gives it
 * the DLL repository's FEX back), and the file on the card. */
static int runtime_choose_fex_arm64ec_fork( USHORT machine )
{
    if (!runtime_fex || machine != IMAGE_FILE_MACHINE_AMD64 || !runtime_fork_dlls || !runtime_fork_game)
        return 0;
    if (!access( WINE_SYSTEM_DIR "/" RUNTIME_FEX_ARM64EC_FORK_DLL, R_OK )) return 1;
    log_line( "[CPU] no " RUNTIME_FEX_ARM64EC_FORK_DLL " on the card; the DLL repository's FEX runs this game" );
    return 0;
}

/* The fork's module path in the list this game uses, or -1. */
static int runtime_fork_dll_index( const char *path )
{
    unsigned int i;

    for (i = 0; i < horizon_fork_dlls.count; i++)
        if (!strcmp( horizon_fork_dlls.dlls[i].path, path )) return i;
    return -1;
}

/* The fork's Bink player for a game with RAD's binkw32.dll (32-bit) or
 * binkw64.dll (64-bit) beside it, of a version the player was checked
 * against (bink_setup.h), after the fork's modules are listed and before Wine
 * reads WINEDLLOVERRIDES (loadorder.c, init_load_order, at its first module).
 * RAD's DLL goes on doing the file, the sound and the clock from a copy
 * beside the launcher's settings, written when it differs, and the fork's
 * DLL takes the game's file's place and the pictures off its render thread
 * (dlls/binkw32/main.c, source/bink_unix.c). */
extern int horizon_bink2_probe;

static void runtime_bink_prepare( const char *target, USHORT machine )
{
    static const char folder[] = WINE_USER_DIR "/AppData/Local/Autorun";
    const struct bink_setup_arch *arch;
    const char *slash = strrchr( target, '/' );
    char rad[520], marker[520], copy_path[sizeof(folder) + 32], overrides[1024];
    unsigned char *data = NULL, *old = NULL;
    size_t size = 0, old_size = 0;
    struct bink_setup_pe pe;
    enum bink_setup setup;
    int length, parsed = 0;
    struct stat st;
    FILE *file;

    if (!slash) return;
    length = snprintf( marker, sizeof(marker), "%.*sno-bink-player.txt", (int)(slash + 1 - target), target );
    if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ))
    {
        runtime_bink_player = 0;
        runtime_bink_player_from = "no-bink-player.txt";
    }
    /* the [BINK2] lines of each .bk2 the game opens (file.c, horizon_note_bink2) */
    horizon_bink2_probe = runtime_bink_player;
    if (machine == IMAGE_FILE_MACHINE_I386) arch = &bink_setup_archs[0];
    else if (machine == IMAGE_FILE_MACHINE_AMD64) arch = &bink_setup_archs[1];
    else return;
    length = snprintf( rad, sizeof(rad), "%.*s%s", (int)(slash + 1 - target), target, arch->dll );
    if (length <= 0 || (size_t)length >= sizeof(rad) || stat( rad, &st ) || !S_ISREG( st.st_mode )) return;
    snprintf( copy_path, sizeof(copy_path), "%s/%s", folder, arch->rad );
    memset( &pe, 0, sizeof(pe) );
    if (runtime_bink_player && st.st_size > 0 && st.st_size <= BINK_SETUP_MAX_SIZE &&
        (data = malloc( st.st_size )) && (file = fopen( rad, "rb" )))
    {
        size = fread( data, 1, st.st_size, file );
        fclose( file );
        if (size == (size_t)st.st_size) parsed = bink_setup_parse( data, size, arch->bits, &pe );
    }
    setup = bink_setup_decide( arch, 1, runtime_bink_player, runtime_fork_dll_index( arch->module ) >= 0,
                               parsed, &pe );
    switch (setup)
    {
    case BINK_SETUP_NONE:
        break;
    case BINK_SETUP_OFF:
        log_line( "[BINK] player=off (%s): the game's %s decodes its movies", runtime_bink_player_from, arch->dll );
        break;
    case BINK_SETUP_NO_MODULE:
        log_line( "[BINK] player=off: the fork's %s is not ready ([FORKDLL] says why); the game's %s decodes "
                  "its movies", arch->module, arch->dll );
        break;
    case BINK_SETUP_FILE:
        log_line( "[BINK] fallback reason=file: the game's %s (%lld bytes, machine %#x) is not a %u-bit DLL "
                  "this reads; it decodes its movies", arch->dll, (long long)st.st_size, pe.machine, arch->bits );
        break;
    case BINK_SETUP_EXPORTS:
        log_line( "[BINK] fallback reason=exports: the game's %s (%u.%u.%u.%u) has %u exports, %u not ours "
                  "(first %s); it decodes its movies", arch->dll, pe.file_ms >> 16, pe.file_ms & 0xffff,
                  pe.file_ls >> 16, pe.file_ls & 0xffff, pe.exports, pe.unknown,
                  pe.first_unknown[0] ? pe.first_unknown : "-" );
        break;
    case BINK_SETUP_VERSION:
        log_line( "[BINK] fallback reason=version %u.%u.%u.%u: the game's %s (%lld bytes, %u-bit) is not a "
                  "version the player was checked against (bink_versions.h); it decodes its movies",
                  pe.file_ms >> 16, pe.file_ms & 0xffff, pe.file_ls >> 16, pe.file_ls & 0xffff, arch->dll,
                  (long long)st.st_size, arch->bits );
        break;
    case BINK_SETUP_ON:
        /* RAD's copy, unless the one there is the same file. */
        if (!stat( copy_path, &st ) && (size_t)st.st_size == size && (old = malloc( size )) &&
            (file = fopen( copy_path, "rb" )))
        {
            old_size = fread( old, 1, size, file );
            fclose( file );
        }
        if (old_size != size || memcmp( old, data, size ))
        {
            char temp[sizeof(copy_path) + 8];
            int written = 0;

            mkdir( WINE_USER_DIR "/AppData", 0777 );
            mkdir( WINE_USER_DIR "/AppData/Local", 0777 );
            mkdir( folder, 0777 );
            snprintf( temp, sizeof(temp), "%s.part", copy_path );
            if ((file = fopen( temp, "wb" )))
            {
                written = fwrite( data, 1, size, file ) == size;
                if (fclose( file )) written = 0;
                if (written)
                {
                    remove( copy_path );
                    written = !rename( temp, copy_path );
                }
                if (!written) remove( temp );
            }
            if (!written)
            {
                log_line( "[BINK] player=off: RAD's DLL could not be copied to %s; the game's %s decodes "
                          "its movies", copy_path, arch->dll );
                break;
            }
            log_line( "[BINK] RAD's DLL copied to %s (%zu bytes)", copy_path, size );
        }
        if (!bink_setup_overrides( overrides, sizeof(overrides), getenv( "WINEDLLOVERRIDES" ), arch->base ))
        {
            log_line( "[BINK] player=off: WINEDLLOVERRIDES names %s already (%s)", arch->base,
                      getenv( "WINEDLLOVERRIDES" ) );
            break;
        }
        setenv( "WINEDLLOVERRIDES", overrides, 1 );
        log_line( "[BINK] player=on (%s): %s %u.%u.%u.%u is the fork's (%s), RAD's keeps the file, the sound "
                  "and the clock; bink-player=0 or no-bink-player.txt turns it off", runtime_bink_player_from,
                  arch->dll, pe.file_ms >> 16, pe.file_ms & 0xffff, pe.file_ls >> 16, pe.file_ls & 0xffff,
                  arch->module );
        break;
    }
    free( old );
    free( data );
}

/* Whether the fork's module path opened from fork-dlls (file.c). */
static int runtime_fork_dll_opened( const char *path )
{
    unsigned int opened = __atomic_load_n( &horizon_fork_dlls_opened, __ATOMIC_RELAXED );
    int i = runtime_fork_dll_index( path );

    return i >= 0 && (opened & (1u << i));
}

/* SuspendThread of a 32-bit thread stops it, and GetThreadContext reads its
 * x86 registers, only with both halves of the fork: its wow64.dll, which
 * suspends a thread of the program through the CPU module
 * (BTCpuSuspendLocalThread: the thread leaves translated code and its
 * registers go to its CPU area), and its FEX, whose thread state lies in
 * pages the runtime can write-protect to interrupt it. Otherwise 32-bit
 * threads stop only in a server wait, as before (horizon.c,
 * horizon_server_wow64_locked). */
static void runtime_wow64_suspend_choose(void)
{
    horizon_wow64_suspend_enabled = (runtime_fex_window || runtime_fex_fork) &&
                                    runtime_fork_dll_opened( "system32/wow64.dll" );
    log_line( horizon_wow64_suspend_enabled
              ? "[SUSPEND] 32-bit threads: suspended through the fork's wow64.dll and FEX (BTCpuSuspendLocalThread)"
              : "[SUSPEND] 32-bit threads: they stop only in a server wait (no fork wow64.dll with the fork's FEX)" );
}

static NTSTATUS runtime_start_wow64( void *module, void *entry,
                                     RTL_USER_PROCESS_PARAMETERS *params,
                                     const UNICODE_STRING *main_nt_name, BOOL autorun )
{
    HMODULE native, guest = NULL;
    void *initialize = NULL;
    SIZE_T size;
    NTSTATUS status;
    I386_CONTEXT *ctx;
    TEB *teb = NtCurrentTeb();
    status = wine_nx_init_wow64_peb( params, module );
    log_line( "[WOW64] PEB32 status=%08x", status );
    if (status) return status;
    /* Both PEBs point at the one schema, so it goes after the 32-bit PEB. */
    wine_nx_load_apiset_dll();
    log_line( "[WOW64] api set schema=%p", teb->Peb->ApiSetMap );
    status = wine_nx_loader_bootstrap( main_nt_name );
    log_line( "[WOW64] native loader bootstrap status=%08x", status );
    if (status) return status;
    status = wine_nx_loader_prepare_wow64( &native, &initialize,
                                           runtime_fex_window ? 2 : runtime_fex_fork ? 3 : runtime_fex );
    log_line( "[WOW64] native DLLs status=%08x", status );
    if (status) return status;
    runtime_wow64_suspend_choose();
    status = map_pe_image( WINE_NX_RUNTIME_SYSWOW64 "/ntdll.dll", (void **)&guest, &size );
    if (status) return status;
    /* ntdll cannot relocate itself (cf. load_wow64_ntdll); the main image is
     * relocated by the x86 loader because it is the PEB's ImageBaseAddress. */
    if ((status = virtual_relocate_module( guest ))) return status;
    if ((ULONG_PTR)guest > 0xffffffff || size > 0x100000000ULL - (ULONG_PTR)guest)
        return STATUS_INVALID_ADDRESS;
    status = wine_nx_prepare_wow64_ntdll( native, guest );
    log_line( "[WOW64] guest ntdll=%p init block status=%08x", guest, status );
    if (status) return status;
    status = init_thread_stack( teb, 0x7fffffff, main_image_info.MaximumStackSize,
                                 main_image_info.CommittedStackSize );
    if (status) return status;
    status = runtime_init_x86_context( teb, entry, wow_peb );
    if (status) return status;
    ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
    runtime_wow64_initialize = initialize;
    wine_nx_wow64_thread_start = runtime_start_x86_thread;
    log_line( "[WOW64] loader ready: TEB32=%p stack=%08x entry=%08x", get_wow_teb(teb), ctx->Esp, ctx->Eax );
    if (autorun)
    {
        s32 priority = -1;
        Result rc;

        /* Horizon round-robins only priority 59 on cores 0-2 (every 10 ms);
         * libnx creates every worker at 59. Left at hbloader's higher priority,
         * a main thread spinning on a lock (e.g. an RtlWaitOnAddress bucket)
         * never lets a worker holding it on the same core run. */
        svcGetThreadPriority( &priority, CUR_THREAD_HANDLE );
        rc = svcSetThreadPriority( CUR_THREAD_HANDLE, 0x3b );
        log_line( "[WOW64] main thread priority %d -> 59 rc=%x", (int)priority, rc );

        /* Wow64LdrpInitialize currently ignores its native context argument.
         * It changes the saved x86 PC to LdrInitializeThunk and never returns. */
        log_line( "[WOW64] entering Wine's x86 LdrInitializeThunk via ARM64 wow64.dll" );
        wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );
        call_pe_entry_point( initialize );
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS runtime_create_registry_path( const char *path, HANDLE *key )
{
    WCHAR key_name[256];
    UNICODE_STRING name = {0};
    OBJECT_ATTRIBUTES attr;
    HANDLE next;
    NTSTATUS status;
    size_t i, length = strlen( path );
    int count;

    *key = NULL;
    if (!length || path[0] != '\\') return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (length >= ARRAY_SIZE(key_name)) return STATUS_NAME_TOO_LONG;
    /* UTF-8, as a GOG script's keys may be (runtime_gog_registry). */
    if ((count = generals_utf8_to_utf16( path, (uint16_t *)key_name, ARRAY_SIZE(key_name) )) < 0)
        return STATUS_OBJECT_NAME_INVALID;
    length = count;
    name.Buffer = key_name;
    name.MaximumLength = sizeof(key_name);

    for (i = 1; i <= length; i++)
    {
        WCHAR end = key_name[i];

        if (end && end != '\\') continue;
        key_name[i] = 0;
        name.Length = i * sizeof(WCHAR);
        InitializeObjectAttributes( &attr, &name, OBJ_CASE_INSENSITIVE, NULL, NULL );
        /* Persistent, like the key on Windows: a volatile parent created here
         * would refuse every non-volatile key later made below Software\Microsoft. */
        status = NtCreateKey( &next, KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_QUERY_VALUE, &attr, 0, NULL,
                              REG_OPTION_NON_VOLATILE, NULL );
        key_name[i] = end;
        if (status) return status;
        if (!end)
        {
            *key = next;
            return STATUS_SUCCESS;
        }
        NtClose( next );
    }
    return STATUS_OBJECT_PATH_SYNTAX_BAD;
}

/* The Witcher (Enhanced Edition) looks up where it is installed in the
 * registry and quits at once, before any window, when the key is not there;
 * a copy put on the card never ran its installer. System\witcher.exe beside
 * a Data folder is taken for it, and the folder it is in now is written as
 * its InstallFolder, in both views of the registry, before it starts. */
static void runtime_witcher_install_folder( const char *target )
{
    static const char *const keys[] =
    {
        "\\Registry\\Machine\\Software\\CD Projekt RED\\The Witcher",
        "\\Registry\\Machine\\Software\\Wow6432Node\\CD Projekt RED\\The Witcher",
    };
    static const WCHAR install_folder[] = {'I','n','s','t','a','l','l','F','o','l','d','e','r',0};
    char root[768], data[800], dos[768];
    WCHAR folder[768];
    UNICODE_STRING name;
    struct stat st;
    const char *slash;
    size_t len, i, k;
    HANDLE key;
    NTSTATUS status = STATUS_SUCCESS;

    if (strcasecmp( path_basename( target ), "witcher.exe" )) return;
    /* .../<game>/System/witcher.exe -> .../<game> */
    len = path_basename( target ) - target;
    if (len < 8 || len >= sizeof(root)) return;
    memcpy( root, target, len - 1 );
    root[len - 1] = 0;
    if (!(slash = strrchr( root, '/' )) || strcasecmp( slash + 1, "System" )) return;
    root[slash - root] = 0;
    snprintf( data, sizeof(data), "%s/Data", root );
    if (stat( data, &st ) || !S_ISDIR( st.st_mode )) return;
    if (!target_to_dos_path( root, dos, sizeof(dos) )) return;
    for (i = 0; dos[i] && i < ARRAY_SIZE(folder) - 1; i++) folder[i] = (unsigned char)dos[i];
    folder[i] = 0;
    name.Buffer = (WCHAR *)install_folder;
    name.Length = sizeof(install_folder) - sizeof(WCHAR);
    name.MaximumLength = sizeof(install_folder);
    for (k = 0; k < ARRAY_SIZE(keys) && !status; k++)
    {
        if ((status = runtime_create_registry_path( keys[k], &key ))) break;
        status = NtSetValueKey( key, &name, 0, REG_SZ, folder, (i + 1) * sizeof(WCHAR) );
        NtClose( key );
    }
    log_line( "[GAME] The Witcher: InstallFolder=%s status=%08x", dos, (unsigned)status );
}

/* A string value as UTF-8, or 0 when the key or the value is not there. */
static int runtime_registry_string( const char *path, const WCHAR *value, char *out, size_t size )
{
    union
    {
        KEY_VALUE_PARTIAL_INFORMATION info;
        char bytes[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + 1024];
    } buffer;
    WCHAR key_name[256];
    UNICODE_STRING name, value_name;
    OBJECT_ATTRIBUTES attr;
    HANDLE key;
    NTSTATUS status;
    ULONG got = 0;
    size_t i, length = strlen( path );

    if (length >= ARRAY_SIZE(key_name)) return 0;
    for (i = 0; i <= length; i++) key_name[i] = (unsigned char)path[i];
    name.Buffer = key_name;
    name.Length = length * sizeof(WCHAR);
    name.MaximumLength = sizeof(key_name);
    for (i = 0; value[i]; i++) {}
    value_name.Buffer = (WCHAR *)value;
    value_name.Length = i * sizeof(WCHAR);
    value_name.MaximumLength = (i + 1) * sizeof(WCHAR);
    InitializeObjectAttributes( &attr, &name, OBJ_CASE_INSENSITIVE, NULL, NULL );
    if (NtOpenKey( &key, KEY_QUERY_VALUE, &attr )) return 0;
    status = NtQueryValueKey( key, &value_name, KeyValuePartialInformation, &buffer, sizeof(buffer), &got );
    NtClose( key );
    if (status || (buffer.info.Type != REG_SZ && buffer.info.Type != REG_EXPAND_SZ)) return 0;
    return generals_utf16_to_utf8( (const uint16_t *)buffer.info.Data, buffer.info.DataLength / sizeof(WCHAR),
                                   out, size ) >= 0;
}

/* Command & Conquer: Generals Zero Hour loads the base game's archives from
 * the folder its installer wrote as InstallPath (Win32BIGFileSystem::init in
 * EA's released source); a copy put on the card has no such key, Music.big of
 * the base game is not found and the game asks for its CD and quits
 * (AudioManager::isMusicAlreadyLoaded, GameEngine::init). For a program
 * beside an archive only Zero Hour has, the base game is looked for one
 * folder up and beside it, by generals.exe and its archives, and written as
 * the installer writes it, in both registry views. The game reads HKLM and
 * then HKCU: a path already in either is kept while its folder is there. */
static void runtime_generals_install_path( const char *target )
{
    static const char *const keys[] =
    {
        "\\Registry\\Machine\\Software\\Electronic Arts\\EA Games\\Generals",
        "\\Registry\\Machine\\Software\\Wow6432Node\\Electronic Arts\\EA Games\\Generals",
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Electronic Arts\\EA Games\\Generals",
    };
    static const WCHAR install_path[] = {'I','n','s','t','a','l','l','P','a','t','h',0};
    char zero_hour[768], parent[768], base[768], dos[768], value[770], card[800], stale[770] = "";
    WCHAR wide[770];
    UNICODE_STRING name;
    struct stat st;
    unsigned int kind, checked = 0;
    size_t k;
    HANDLE key;
    NTSTATUS status = STATUS_SUCCESS;
    int count;

    if (!generals_target( target )) return;
    path_dirname( target, zero_hour, sizeof(zero_hour) );
    kind = generals_folder_kind( zero_hour );
    if (!(kind & GENERALS_FOLDER_ZH)) return;
    /* A copy with every archive in one folder needs nothing; one with some of
     * the base game's but not Music.big still asks for the CD (a user's copy),
     * so the base game is looked for as for a Zero Hour on its own. */
    if (kind & GENERALS_FOLDER_MUSIC)
    {
        log_line( "[GENERALS] Zero Hour with the base game's archives, Music.big among them, in its own folder; "
                  "registry left as it is" );
        return;
    }
    if (kind & GENERALS_FOLDER_BASE)
        log_line( "[GENERALS] Zero Hour with some of the base game's archives in its own folder but not Music.big, "
                  "which it asks its CD for: looking for the base game" );
    for (k = 0; k < ARRAY_SIZE(keys); k += 2)
    {
        if (!runtime_registry_string( keys[k], install_path, value, sizeof(value) ) || !value[0]) continue;
        if (!generals_card_path( value, card, sizeof(card) ) || (!stat( card, &st ) && S_ISDIR( st.st_mode )))
        {
            log_line( "[GENERALS] base game at %s, as the registry has it already", value );
            return;
        }
        snprintf( stale, sizeof(stale), "%s", value );
    }
    if (!generals_find_base( zero_hour, parent, sizeof(parent), base, sizeof(base), &checked ))
    {
        if (!target_to_dos_path( parent, dos, sizeof(dos) )) snprintf( dos, sizeof(dos), "%s", parent );
        log_line( "[GENERALS] Zero Hour without the base game beside it: looked in %s and %u folders in it "
                  "for generals.exe with INI.big, Music.big or W3D.big%s%s%s; without the base game's Music.big "
                  "Zero Hour asks for its CD", dos, checked,
                  stale[0] ? "; the registry's " : "", stale, stale[0] ? " is not there" : "" );
        return;
    }
    if (!target_to_dos_path( base, dos, sizeof(dos) ) || !generals_install_path( dos, value, sizeof(value) ) ||
        (count = generals_utf8_to_utf16( value, (uint16_t *)wide, ARRAY_SIZE(wide) )) < 0)
    {
        log_line( "[GENERALS] base game at %s, a path too long for the registry", base );
        return;
    }
    name.Buffer = (WCHAR *)install_path;
    name.Length = sizeof(install_path) - sizeof(WCHAR);
    name.MaximumLength = sizeof(install_path);
    for (k = 0; k < 2 && !status; k++)
    {
        if ((status = runtime_create_registry_path( keys[k], &key ))) break;
        status = NtSetValueKey( key, &name, 0, REG_SZ, wide, (count + 1) * sizeof(WCHAR) );
        NtClose( key );
    }
    if (status) log_line( "[GENERALS] base game at %s not written to the registry: status %08x", value, (unsigned)status );
    else log_line( "[GENERALS] base game at %s written to the registry%s%s", value,
                   stale[0] ? " in place of " : "", stale[0] ? stale : "" );
    /* The game reads it into 256 bytes (getStringFromRegistry). */
    if (strlen( value ) > 255)
        log_line( "[GENERALS] the path is %u bytes; the game reads at most 255", (unsigned)strlen( value ) );
}

/* Whether a value is in an open key, with its type and, for a REG_DWORD of
 * four bytes, its number; any other type is given as 0. */
static int runtime_dxhr_query( HANDLE key, const char *ascii, uint32_t *type, uint32_t *dword )
{
    union
    {
        KEY_VALUE_PARTIAL_INFORMATION info;
        char bytes[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + 256];
    } buffer;
    WCHAR name[96];
    UNICODE_STRING value_name;
    NTSTATUS status;
    ULONG got = 0;
    size_t n;

    *type = *dword = 0;
    for (n = 0; ascii[n] && n < ARRAY_SIZE(name) - 1; n++) name[n] = (unsigned char)ascii[n];
    name[n] = 0;
    value_name.Buffer = name;
    value_name.Length = n * sizeof(WCHAR);
    value_name.MaximumLength = (n + 1) * sizeof(WCHAR);
    status = NtQueryValueKey( key, &value_name, KeyValuePartialInformation, &buffer, sizeof(buffer), &got );
    if (status && status != STATUS_BUFFER_OVERFLOW) return 0;
    if (!status && buffer.info.Type == REG_DWORD && buffer.info.DataLength == sizeof(*dword))
    {
        *type = DXHR_REG_DWORD;
        memcpy( dword, buffer.info.Data, sizeof(*dword) );
    }
    return 1;
}

/* Deus Ex: Human Revolution's display settings (games/deus_ex_hr.h), before
 * the game reads them: the user's values the registry does not have yet
 * are written, which on a first start is all of them, and an AspectRatio no
 * screen has (what the game's Auto left) becomes the Switch's 16:9. The
 * player's own choices stay, and the game may change them in its menu. */
static void runtime_dxhr_settings( const char *target )
{
    static const char root[] = "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Eidos\\Deus Ex: HR";
    static const struct
    {
        const char *subkey;
        const struct dxhr_value *values;
        size_t count;
    } keys[] =
    {
        { "\\Graphics", dxhr_graphics_values, ARRAY_SIZE(dxhr_graphics_values) },
        { "", dxhr_general_values, ARRAY_SIZE(dxhr_general_values) },
    };
    uint32_t type, dword, now[5] = { 0 };
    unsigned int written = 0, kept = 0, failed = 0;
    char dir[768], path[256];
    WCHAR name[96], string[64];
    UNICODE_STRING value_name;
    NTSTATUS status;
    HANDLE key;
    size_t k, i, n;

    if (!dxhr_target( target )) return;
    path_dirname( target, dir, sizeof(dir) );
    if (!dxhr_folder( dir ))
    {
        log_line( "[DXHR] %s without BIGFILE.000 beside it: not Deus Ex: Human Revolution, settings left alone",
                  path_basename( target ) );
        return;
    }
    for (k = 0; k < ARRAY_SIZE(keys); k++)
    {
        snprintf( path, sizeof(path), "%s%s", root, keys[k].subkey );
        if ((status = runtime_create_registry_path( path, &key )))
        {
            log_line( "[DXHR] HKCU\\Software\\Eidos\\Deus Ex: HR%s not opened: status %08x", keys[k].subkey,
                      (unsigned)status );
            continue;
        }
        for (i = 0; i < keys[k].count; i++)
        {
            const struct dxhr_value *value = &keys[k].values[i];
            int present = runtime_dxhr_query( key, value->name, &type, &dword );
            int action = dxhr_value_action( value, present, type, dword );

            if (action == DXHR_KEEP)
            {
                kept++;
                continue;
            }
            for (n = 0; value->name[n] && n < ARRAY_SIZE(name) - 1; n++) name[n] = (unsigned char)value->name[n];
            name[n] = 0;
            value_name.Buffer = name;
            value_name.Length = n * sizeof(WCHAR);
            value_name.MaximumLength = (n + 1) * sizeof(WCHAR);
            if (value->string)
            {
                for (n = 0; value->string[n] && n < ARRAY_SIZE(string) - 1; n++)
                    string[n] = (unsigned char)value->string[n];
                string[n] = 0;
                status = NtSetValueKey( key, &value_name, 0, REG_SZ, string, (n + 1) * sizeof(WCHAR) );
            }
            else status = NtSetValueKey( key, &value_name, 0, REG_DWORD, &value->dword, sizeof(value->dword) );
            if (status)
            {
                failed++;
                log_line( "[DXHR] %s not written: status %08x", value->name, (unsigned)status );
            }
            else if (action == DXHR_WRITE) written++;
            else if (type == DXHR_REG_DWORD)
                log_line( "[DXHR] AspectRatio %u is no screen's proportion (the game's Auto): 16:9 (%u) in its place",
                          dword, DXHR_ASPECT_16_9 );
            else log_line( "[DXHR] AspectRatio was not a number: 16:9 (%u) in its place", DXHR_ASPECT_16_9 );
        }
        if (!k)
        {
            static const char *const shown[] =
                { "AspectRatio", "Fullscreen", "FullscreenWidth", "FullscreenHeight", "EnableDirectX11" };

            for (i = 0; i < ARRAY_SIZE(shown); i++) runtime_dxhr_query( key, shown[i], &type, &now[i] );
        }
        NtClose( key );
    }
    log_line( "[DXHR] Deus Ex: Human Revolution: %u values written, %u kept%s%s; AspectRatio=%u Fullscreen=%u "
              "%ux%u DirectX11=%u", written, kept, failed ? ", some not written" : "",
              written && !kept ? " (first start)" : "", now[0], now[1], now[2], now[3], now[4] );
}

/* Settings of a game of Tyler Glaiel's engine (games/mewgenics.h), before
 * the game reads them: smaller textures and caches, since with its defaults
 * Mewgenics does not fit in the Switch's memory. Each key once; the player's
 * later choices stay. game-config=0 in its settings or no-game-config.txt in
 * its folder leaves the file alone. */
static void runtime_mewgenics_settings( const char *target )
{
    const struct glaiel_game *game = glaiel_target( target );
    struct glaiel_result result;
    char dir[768];

    if (!game) return;
    path_dirname( target, dir, sizeof(dir) );
    if (!glaiel_folder( dir, game ))
    {
        log_line( "[GAME] %s without %s beside it: settings left alone", path_basename( target ), game->data );
        return;
    }
    if (!runtime_game_config)
    {
        log_line( "[GAME] %s: settings.txt left alone (game-config=0 in its settings or "
                  "no-game-config.txt in its folder)", game->folder );
        return;
    }
    glaiel_settings( WINE_USER_DIR "/AppData/Roaming", game, dir, &result );
    log_line( "[GAME] %s: settings.txt in %u player folder(s), last %s: %u key(s) set now%s, %u line(s) changed, "
              "%u key(s) set before and left to the player%s; texture_scale_big/small 0.5, texture_atlas_size 2048, "
              "curve_resolution 2, antialias 0, soundeffect_cache_size_mb 64, supress_errors true (a warning "
              "does not make the window again) (" GLAIEL_DEFAULTS "); "
              "game-config=0 turns it off", game->folder, result.files, result.last[0] ? result.last : "none",
              result.set, result.made ? " (file made)" : "", result.changed, result.kept,
              result.failed ? ", some not read or written" : "" );
}

/* Resident Evil 2 on Direct3D DXVK + VKD3D: its re2_config.ini at its lowest
 * graphics settings before it starts (games/re2_config.h), since on Direct3D
 * 12 it ran out of memory in its first scene. Each run,
 * so a menu's choice above them lasts until the game is closed; game-config=0
 * in its settings or no-game-config.txt in its folder leaves the file to the
 * game and the player. Direct3D 11 is left to the game: the profile's DXVK
 * there has smaller textures already (games/profiles.h). */
static void runtime_re2_settings( const char *target )
{
    static char text[RE2_CONFIG_MAX], lowered[RE2_CONFIG_MAX + 2048];
    char dir[768], path[800], temporary[820], backup[820], changes[1024];
    size_t size = 0;
    FILE *file;
    int result, made = 1, failed;

    if (strcasecmp( path_basename( target ), "re2.exe" )) return;
#ifdef WINE_NX_MESA_SWITCH
    if (runtime_d3d != LAUNCHER_D3D_DXVK_VKD3D)
#endif
    {
        log_line( "[PROFILE] Resident Evil 2: not on Direct3D DXVK + VKD3D, " RE2_CONFIG_FILE " left to the game" );
        return;
    }
    if (!runtime_game_config)
    {
        log_line( "[PROFILE] Resident Evil 2: " RE2_CONFIG_FILE " left to the game (game-config=0 in its settings "
                  "or no-game-config.txt in its folder)" );
        return;
    }
    path_dirname( target, dir, sizeof(dir) );
    if (snprintf( path, sizeof(path), "%s/" RE2_CONFIG_FILE, dir ) >= (int)sizeof(path) ||
        snprintf( temporary, sizeof(temporary), "%s.autorun-new", path ) >= (int)sizeof(temporary) ||
        snprintf( backup, sizeof(backup), "%s.autorun-old", path ) >= (int)sizeof(backup))
        return;
    if ((file = fopen( path, "rb" )))
    {
        made = 0;
        size = fread( text, 1, sizeof(text), file );
        fclose( file );
        if (size == sizeof(text))
        {
            log_line( "[PROFILE] Resident Evil 2: %s larger than %u bytes, left to the game", path,
                      (unsigned int)sizeof(text) - 1 );
            return;
        }
    }
    result = re2_config_lower( text, size, lowered, sizeof(lowered), changes, sizeof(changes) );
    if (result < 0)
    {
        log_line( "[PROFILE] Resident Evil 2: %s not lowered, too large", path );
        return;
    }
    if (!result)
    {
        log_line( "[PROFILE] Resident Evil 2: %s at the lowest graphics settings already; game-config=0 "
                  "turns it off", path );
        return;
    }
    /* A new file beside it, then in its place: a file cut short leaves the
     * game its own defaults, not half a section. FAT does not rename over a
     * file, so the old one steps aside first and comes back on a failure
     * (game_settings_save). */
    size = strlen( lowered );
    failed = 1;
    if ((file = fopen( temporary, "wb" )))
    {
        int error, moved = 0;

        failed = fwrite( lowered, 1, size, file ) != size;
        failed |= fclose( file ) != 0;
        if (!failed && !made)
        {
            failed = (remove( backup ) && errno != ENOENT) || rename( path, backup );
            moved = !failed;
        }
        if (!failed) failed = rename( temporary, path ) != 0;
        error = errno;
        if (failed && moved) rename( backup, path );
        if (failed) remove( temporary );
        else if (moved) remove( backup );
        errno = error;
    }
    if (failed)
    {
        log_line( "[PROFILE] Resident Evil 2: %s not written (%s): left as it was", path, strerror( errno ) );
        return;
    }
    log_line( "[PROFILE] Resident Evil 2: %s%s set to the lowest graphics settings for Direct3D 12's memory, %d "
              "line(s): %s; the game's menu changes them until it closes, game-config=0 turns it off", path,
              made ? " (made)" : "", result, changes );
}

/* What runtime_gog_registry keeps while it reads one script. */
struct runtime_gog
{
    const char *script, *app, *product, *locale;
    unsigned int written, kept, keys, skipped, failed;
    char others[160];
};

/* Whether an open key has a value of this name, in any ASCII case, without
 * asking for it by name: a value asked for and missing is logged as one the
 * game lacks ([REGMISS], horizon_registry_server.h). 1, 0, or -1 when the
 * key's values cannot be read. */
static int runtime_gog_value_present( HANDLE key, const WCHAR *name, size_t len )
{
    union
    {
        KEY_VALUE_BASIC_INFORMATION info;
        char bytes[offsetof(KEY_VALUE_BASIC_INFORMATION, Name) + 300 * sizeof(WCHAR)];
    } buffer;
    NTSTATUS status;
    ULONG index, got;
    size_t i;

    for (index = 0; index < 65536; index++)
    {
        status = NtEnumerateValueKey( key, index, KeyValueBasicInformation, &buffer, sizeof(buffer), &got );
        if (status == STATUS_NO_MORE_ENTRIES) return 0;
        if (status == STATUS_BUFFER_OVERFLOW) continue;  /* a name longer than any of a script's */
        if (status) return -1;
        if (buffer.info.NameLength != len * sizeof(WCHAR)) continue;
        for (i = 0; i < len; i++)
        {
            WCHAR a = name[i], b = buffer.info.Name[i];

            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b) break;
        }
        if (i == len) return 1;
    }
    return -1;
}

static void runtime_gog_step( const struct gog_step *step, void *context )
{
    /* Before the game's threads: the start-up thread's alone. */
    static struct gog_entry entry;
    static WCHAR name[ARRAY_SIZE(entry.name)], text[ARRAY_SIZE(entry.text)];
    struct runtime_gog *gog = context;
    char why[160], shown[48];
    const char *value = "(default)";
    UNICODE_STRING value_name;
    OBJECT_ATTRIBUTES attr;
    const void *data;
    ULONG size;
    NTSTATUS status;
    HANDLE key;
    int kind, count, present;
    size_t len;

    kind = gog_step_entry( step, gog->locale, gog->app, gog->product, "C:\\users\\steamuser", &entry, why,
                           sizeof(why) );
    if (kind == GOG_STEP_OTHER)
    {
        const char *action = step->action[0] ? step->action : "(none)";
        const char *at = gog->others;

        for (len = strlen( action ); (at = strstr( at, action )); at += len)
            if ((at == gog->others || at[-1] == ' ') && (!at[len] || at[len] == ',')) return;
        len = strlen( gog->others );
        snprintf( gog->others + len, sizeof(gog->others) - len, "%s%s", len ? ", " : "", action );
        return;
    }
    if (kind == GOG_STEP_SKIP)
    {
        gog->skipped++;
        log_line( "[GOGREG] step %s left out: %s (from %s)", step->name[0] ? step->name : "(no name)", why,
                  gog->script );
        return;
    }
    if (kind == GOG_STEP_KEY)
    {
        WCHAR path[256];
        UNICODE_STRING path_name;

        if ((count = generals_utf8_to_utf16( entry.path, (uint16_t *)path, ARRAY_SIZE(path) )) >= 0)
        {
            path_name.Buffer = path;
            path_name.Length = count * sizeof(WCHAR);
            path_name.MaximumLength = sizeof(path);
            InitializeObjectAttributes( &attr, &path_name, OBJ_CASE_INSENSITIVE, NULL, NULL );
            if (!NtOpenKey( &key, KEY_QUERY_VALUE, &attr ))
            {
                NtClose( key );
                gog->kept++;
                return;
            }
        }
        if ((status = runtime_create_registry_path( entry.path, &key )))
        {
            gog->failed++;
            log_line( "[GOGREG] %s not made: status %08x (from %s)", entry.shown, (unsigned)status, gog->script );
            return;
        }
        NtClose( key );
        gog->keys++;
        log_line( "[GOGREG] %s made, a key alone (from %s)", entry.shown, gog->script );
        return;
    }
    if (entry.name[0]) value = entry.name;
    if ((count = generals_utf8_to_utf16( entry.name, (uint16_t *)name, ARRAY_SIZE(name) )) < 0)
    {
        gog->skipped++;
        log_line( "[GOGREG] %s: a value's name that is not UTF-8 left out (from %s)", entry.shown, gog->script );
        return;
    }
    value_name.Buffer = name;
    value_name.Length = count * sizeof(WCHAR);
    value_name.MaximumLength = sizeof(name);
    if (entry.type == GOG_REG_DWORD || entry.type == GOG_REG_QWORD)
    {
        snprintf( shown, sizeof(shown), "%llu (%s)", (unsigned long long)entry.number,
                  entry.type == GOG_REG_DWORD ? "dword" : "qword" );
        data = &entry.number;  /* little-endian: a dword is its first four bytes */
        size = entry.type == GOG_REG_DWORD ? sizeof(DWORD) : sizeof(ULONGLONG);
    }
    else
    {
        if ((count = generals_utf8_to_utf16( entry.text, (uint16_t *)text, ARRAY_SIZE(text) )) < 0)
        {
            gog->skipped++;
            log_line( "[GOGREG] %s\\%s: data that is not UTF-8 left out (from %s)", entry.shown, value, gog->script );
            return;
        }
        snprintf( shown, sizeof(shown), "%s", entry.type == GOG_REG_EXPAND_SZ ? " (expand)" : "" );
        data = text;
        size = (count + 1) * sizeof(WCHAR);
    }
    if ((status = runtime_create_registry_path( entry.path, &key )))
    {
        gog->failed++;
        log_line( "[GOGREG] %s not opened: status %08x (from %s)", entry.shown, (unsigned)status, gog->script );
        return;
    }
    if ((present = runtime_gog_value_present( key, name, value_name.Length / sizeof(WCHAR) )))
    {
        NtClose( key );
        if (present < 0)
        {
            gog->failed++;
            log_line( "[GOGREG] %s\\%s: the key's values not read, left alone (from %s)", entry.shown, value,
                      gog->script );
            return;
        }
        gog->kept++;
        log_line( "[GOGREG] %s\\%s kept: the registry has it already (from %s)", entry.shown, value, gog->script );
        return;
    }
    status = NtSetValueKey( key, &value_name, 0, entry.type, data, size );
    NtClose( key );
    if (status)
    {
        gog->failed++;
        log_line( "[GOGREG] %s\\%s not written: status %08x (from %s)", entry.shown, value, (unsigned)status,
                  gog->script );
        return;
    }
    gog->written++;
    if (entry.type == GOG_REG_DWORD || entry.type == GOG_REG_QWORD)
        log_line( "[GOGREG] %s\\%s = %s (from %s)", entry.shown, value, shown, gog->script );
    else log_line( "[GOGREG] %s\\%s = \"%s\"%s (from %s)", entry.shown, value, entry.text, shown, gog->script );
}

/* A game from GOG copied to the card never ran its install script,
 * goggame-<id>.script in its folder (games/gog_script.h), and lacks the
 * registry values its setRegistry steps write: Spore's data folder, Tomb
 * Raider: Anniversary's InstallPath. Before the game starts, the scripts in
 * its program's folder, or the one above System or bin as for
 * runtime_registry_fill_prepare, are read, and what they write is written
 * where the registry lacks it; a value there already, whatever its data, is
 * kept. This comes before runtime_registry_fill_prepare, which names the
 * game's keys to the registry server: a value from the script is the one
 * GOG's installer writes, not one guessed from its name. registry-fill=0 in
 * the game's settings turns both off. */
static void runtime_gog_registry( const char *target )
{
    static char names[GOG_SCRIPT_MAX_FILES][GOG_SCRIPT_NAME];
    char folder[768], app[768], file[1024], product[64];
    struct runtime_gog gog;
    const char *leaf;
    char *text;
    long size;
    FILE *f;
    int count, up, i, steps;
    size_t len;

    path_dirname( target, folder, sizeof(folder) );
    for (up = 0; !(count = gog_script_find( folder, names, GOG_SCRIPT_MAX_FILES )); up++)
    {
        leaf = path_basename( folder );
        if (up == 2 || !horizon_fill_program_folder( leaf, strlen( leaf ) ) || leaf == folder || leaf - folder < 2)
            return;
        folder[leaf - folder - 1] = 0;
    }
    if (!runtime_registry_fill_game)
    {
        log_line( "[GOGREG] off for this game (registry-fill=0 in its settings): %s%s not read", names[0],
                  count > 1 ? " and the others" : "" );
        return;
    }
    if (!target_to_dos_path( folder, app, sizeof(app) ))
    {
        log_line( "[GOGREG] %s left alone: its folder %s has no Windows path", names[0], folder );
        return;
    }
    /* {app} is the folder without a trailing backslash: scripts write {app}\Data. */
    len = strlen( app );
    if (len > 3 && app[len - 1] == '\\') app[len - 1] = 0;
    for (i = 0; i < count; i++)
    {
        snprintf( file, sizeof(file), "%s/%s", folder, names[i] );
        if (!(f = fopen( file, "rb" )))
        {
            log_line( "[GOGREG] %s not opened", names[i] );
            continue;
        }
        size = fseek( f, 0, SEEK_END ) ? -1 : ftell( f );
        if (size < 0 || size > (long)GOG_SCRIPT_MAX_BYTES || fseek( f, 0, SEEK_SET ) ||
            !(text = malloc( size + 1 )))
        {
            fclose( f );
            log_line( "[GOGREG] %s left alone: %ld bytes, a script has at most %u", names[i], size,
                      GOG_SCRIPT_MAX_BYTES );
            continue;
        }
        len = fread( text, 1, size, f );
        fclose( f );
        text[len] = 0;
        if (gog_script_parse( text, len, product, sizeof(product), NULL, NULL ) < 0)
        {
            free( text );
            log_line( "[GOGREG] %s left alone: not JSON with a list of actions", names[i] );
            continue;
        }
        memset( &gog, 0, sizeof(gog) );
        gog.script = names[i];
        gog.app = app;
        gog.product = product;
        gog.locale = runtime_locale;
        steps = gog_script_parse( text, len, product, sizeof(product), runtime_gog_step, &gog );
        free( text );
        log_line( "[GOGREG] %s: product %s, %d steps, {app} = %s; %u values written, %u kept, %u keys made, "
                  "%u left out, %u failed%s%s", names[i], product[0] ? product : "unknown", steps, app,
                  gog.written, gog.kept, gog.keys, gog.skipped, gog.failed,
                  gog.others[0] ? "; other steps, not run: " : "", gog.others );
    }
}

extern struct horizon_registry_fill horizon_registry_fill;  /* horizon_registry_server.h */

/* A Unity player's key, from <game>_Data/app.info, for the registry server to
 * give a missing quality level the first one (horizon_fill_value). */
static void runtime_unity_quality( const char *target, struct horizon_registry_fill *fill )
{
    char data[1024], path[1100], text[2 * HORIZON_FILL_NAME * 4 + 8];
    size_t len;
    FILE *f;

    if (!game_profile_unity_player( target, data, sizeof(data) )) return;
    snprintf( path, sizeof(path), "%s/app.info", data );
    if (!(f = fopen( path, "rb" )))
    {
        log_line( "[UNITY] no app.info in %s: its quality level is left to it", data );
        return;
    }
    len = fread( text, 1, sizeof(text) - 1, f );
    fclose( f );
    text[len] = 0;
    if (!horizon_fill_unity( fill, text, len ))
    {
        log_line( "[UNITY] %s names no company and product: its quality level is left to it", path );
        return;
    }
    log_line( "[UNITY] HKCU\\Software\\%s (app.info): a quality level it asks for and has not saved is set to 0, "
              "the first, as a rule the lowest; one chosen in the game is kept; registry-fill=0 turns it off",
              fill->unity_shown );
}

/* Unreal's bootstrapper (games/unreal.h) chosen to start: the game beside it
 * starts in its place, as the bootstrapper's own launch of it would be
 * refused. Its settings stay the bootstrapper's, which the player set. With
 * unreal-shipping=0 in them the bootstrapper runs as chosen. */
static int runtime_unreal_bootstrapper( char *target, size_t size, int enabled )
{
    char shipping[512], product[96] = "", original[96] = "";
    struct launcher_pe pe;
    unsigned char *data = NULL;
    uint32_t data_size = 0;

    if (!unreal_shipping_beside( target, shipping, sizeof(shipping) ) || access( shipping, F_OK )) return 0;
    if (launcher_pe_open( &pe, target ))
    {
        if (launcher_pe_load_resource( &pe, LAUNCHER_RT_VERSION, -1, &data, &data_size ))
        {
            const char *product_key[] = { "ProductName", NULL }, *original_key[] = { "OriginalFilename", NULL };

            launcher_version_string( data, data_size, product_key, product, sizeof(product) );
            launcher_version_string( data, data_size, original_key, original, sizeof(original) );
            free( data );
        }
        launcher_pe_close( &pe );
    }
    if (!unreal_bootstrapper_named( product, original )) return 0;
    if (!enabled)
    {
        log_line( "[UNREAL] %s is Unreal's bootstrapper; it runs as chosen (unreal-shipping=0 in the game's "
                  "settings), and the game it starts as a second process will be refused", path_basename( target ) );
        return 0;
    }
    log_line( "[UNREAL] %s is Unreal's bootstrapper, which checks the Windows components and starts the game as a "
              "second process, which Horizon cannot have: %s starts in its place (unreal-shipping=0 in the game's "
              "settings keeps the bootstrapper)", path_basename( target ), path_basename( shipping ) );
    snprintf( target, size, "%s", shipping );
    return 1;
}

/* Whether target is an Unreal Engine 4 or 5 game (games/unreal.h). */
static int runtime_unreal_game( const char *target )
{
    char version[96] = "";
    struct launcher_pe pe;
    unsigned char *data = NULL;
    uint32_t data_size = 0;

    if (unreal_engine_game( target, NULL )) return 1;
    if (launcher_pe_open( &pe, target ))
    {
        if (launcher_pe_load_resource( &pe, LAUNCHER_RT_VERSION, -1, &data, &data_size ))
        {
            const char *keys[] = { "ProductVersion", NULL };

            launcher_version_string( data, data_size, keys, version, sizeof(version) );
            free( data );
        }
        launcher_pe_close( &pe );
    }
    return unreal_engine_game( target, version );
}

/* Which Unreal Engine target is (games/unreal.h, first_run.h): 4 or 5 by its
 * ProductVersion, 0 for one known by its -Win64-Shipping.exe only, -1 for
 * no Unreal game. */
static int runtime_unreal_major( const char *target )
{
    char version[96] = "";
    struct launcher_pe pe;
    unsigned char *data = NULL;
    uint32_t data_size = 0;

    if (launcher_pe_open( &pe, target ))
    {
        if (launcher_pe_load_resource( &pe, LAUNCHER_RT_VERSION, -1, &data, &data_size ))
        {
            const char *version_key[] = { "ProductVersion", NULL };

            launcher_version_string( data, data_size, version_key, version, sizeof(version) );
            free( data );
        }
        launcher_pe_close( &pe );
    }
    if (!unreal_engine_game( target, version )) return -1;
    return first_run_unreal_major( version );
}

/* A Unity or Unreal game's first run: 720p and its engine's lowest graphics
 * settings where the game has none saved (first_run.h), once, marked beside
 * its settings file. Called after runtime_registry_fill_prepare, which names
 * the Unity player's key, and before the program runs, so the registry
 * server has the flag before the game can ask. */
static void runtime_first_run( const char *target )
{
    struct horizon_registry_fill *fill = &horizon_registry_fill;
    const char *settings_target = runtime_settings_target[0] ? runtime_settings_target : target;
    const char *folders[2] = { target, settings_target }, *engine_name;
    char data[1024], settings[1024], mark[1100], project[256], what[1200], text[1400];
    int engine, major = -1, marked, i, result;

    /* no-first-run-low.txt beside the program, or beside the bootstrapper an
     * Unreal game was started in place of, where the player would put it. */
    for (i = 0; i < 2 && runtime_first_run_low; i++)
    {
        const char *slash = strrchr( folders[i], '/' );
        int length = slash ? snprintf( data, sizeof(data), "%.*sno-first-run-low.txt",
                                       (int)(slash + 1 - folders[i]), folders[i] ) : -1;

        if (length > 0 && (size_t)length < sizeof(data) && !access( data, F_OK ))
        {
            runtime_first_run_low = 0;
            runtime_first_run_low_from = "no-first-run-low.txt";
        }
    }
    if (game_profile_unity_player( target, data, sizeof(data) )) engine = FIRST_RUN_UNITY;
    else engine = (major = runtime_unreal_major( target )) >= 0 ? FIRST_RUN_UNREAL : FIRST_RUN_OTHER;
    engine_name = engine == FIRST_RUN_UNITY ? "Unity" : "Unreal";
    mark[0] = 0;
    if (settings_target[1] != ':' &&
        launcher_program_settings_path( RUNTIME_DIR, settings_target, settings, sizeof(settings) ))
        first_run_mark_path( settings, mark, sizeof(mark) );
    marked = mark[0] && !access( mark, F_OK );
    switch (first_run_step( runtime_first_run_low, marked, engine ))
    {
    case FIRST_RUN_SKIP_OFF:
        log_line( "[FIRSTRUN] off (%s): the game's resolution and graphics settings are left to it",
                  runtime_first_run_low_from );
        return;
    case FIRST_RUN_SKIP_ENGINE:
        log_line( "[FIRSTRUN] engine not known (neither Unity nor Unreal Engine 4/5): its resolution and graphics "
                  "settings are left to it" );
        return;
    case FIRST_RUN_SKIP_MARKED:
        log_line( "[FIRSTRUN] %s: done or found set on an earlier run (%s): the game's settings are left to it "
                  "and the player", engine_name, path_basename( mark ) );
        return;
    }
    if (engine == FIRST_RUN_UNITY)
    {
        if (!fill->enabled || !fill->unity[0])
        {
            log_line( "[FIRSTRUN] Unity: not applied, %s", !runtime_registry_fill_game ?
                      "registry-fill=0 in its settings" :
                      "its key is not known (no app.info naming its company and product)" );
            return;
        }
        /* Read by the registry server under its lock; the game has not
         * started, so nothing asks yet. */
        fill->unity_screen = 1;
        log_line( "[FIRSTRUN] Unity: first run, HKCU\\Software\\%s: a screen size and mode it asks for and has not "
                  "saved are 1280x720 in a full-screen window, a quality level the first ([UNITY]); what it saved is "
                  "kept; first-run-low=0 or no-first-run-low.txt turns it off", fill->unity_shown );
        snprintf( text, sizeof(text), "Unity: HKCU\\Software\\%s, 1280x720 in a full-screen window where not saved",
                  fill->unity_shown );
    }
    else
    {
        if (!first_run_unreal_project( target, project, sizeof(project) ))
        {
            log_line( "[FIRSTRUN] Unreal: not applied, %s is not in <Project>\\Binaries\\Win64: the folder of its "
                      "settings is not known", path_basename( target ) );
            return;
        }
        result = first_run_unreal_seed( WINE_USER_DIR "/AppData/Local", project, major, what, sizeof(what) );
        if (result == FIRST_RUN_UNREAL_FAILED)
        {
            log_line( "[FIRSTRUN] Unreal: not applied, %%LOCALAPPDATA%%\\%s; tried again next run", what );
            return;
        }
        if (result == FIRST_RUN_UNREAL_KEPT)
        {
            log_line( "[FIRSTRUN] Unreal: %%LOCALAPPDATA%%\\%s is there, the game's own settings: left to it", what );
            snprintf( text, sizeof(text), "Unreal: %s found, left", what );
        }
        else
        {
            log_line( "[FIRSTRUN] Unreal%s: first run, %%LOCALAPPDATA%%\\%s written: 1280x720 in a full-screen "
                      "window, every scalability group 0 (Low), VSync off; the game's menu still changes it; "
                      "first-run-low=0 or no-first-run-low.txt turns it off",
                      major == 5 ? " 5" : major == 4 ? " 4" : " (4 or 5, known by its program's name)", what );
            snprintf( text, sizeof(text), "Unreal: %s written, 1280x720 and every scalability group Low", what );
        }
    }
    if (!mark[0])
        log_line( "[FIRSTRUN] %s: no settings file to mark beside (%s): the next run looks again, what the game "
                  "saved kept", engine_name, path_basename( settings_target ) );
    else if (!first_run_mark_write( mark, text ))
        log_line( "[FIRSTRUN] %s: mark %s not written: the next run looks again, what the game saved kept",
                  engine_name, mark );
}

/* What the registry server needs to fill in the keys of a game copied without
 * its installer (horizon_registry_fill.h), before the game asks: its names,
 * from the version resource of its program, the program's own and its
 * folder's; the folder, which is the one above an engine's System or Binaries;
 * its program, version and language. Zero Hour is left to
 * runtime_generals_install_path: its base game's key would name its own
 * folder, which the fix keeps once it is there. */
static void runtime_registry_fill_prepare( const char *target )
{
    static const char *const product_keys[][2] =
    {
        { "ProductName", "ProductName" }, { "InternalName", "InternalName" },
        { "OriginalFilename", "OriginalFilename" }, { "FileDescription", "FileDescription" },
    };
    struct horizon_registry_fill *fill = &horizon_registry_fill;
    char dir[768], root[768], dos[768], text[256], names[512];
    const char *name, *dot;
    struct launcher_pe pe;
    unsigned char *data = NULL;
    uint32_t size = 0;
    size_t len, at = 0, i;
    int up;

    memset( fill, 0, sizeof(*fill) );
    if (!runtime_registry_fill_game)
    {
        log_line( "[REGFILL] off for this game (registry-fill=0 in its settings): its missing keys are only named "
                  "([REGMISS])" );
        return;
    }
    path_dirname( target, dir, sizeof(dir) );
    if (generals_target( target ) && (generals_folder_kind( dir ) & GENERALS_FOLDER_ZH))
    {
        log_line( "[REGFILL] off for Zero Hour: its base game's key is left to the fix for Generals" );
        return;
    }
    if (launcher_pe_open( &pe, target ))
    {
        if (launcher_pe_load_resource( &pe, LAUNCHER_RT_VERSION, -1, &data, &size ))
        {
            const char *company[] = { "CompanyName", NULL }, *version[] = { "ProductVersion", "FileVersion", NULL };

            if (launcher_version_string( data, size, company, text, sizeof(text) ))
                horizon_fill_add( fill, text, strlen( text ), "CompanyName", 0 );
            for (i = 0; i < ARRAY_SIZE(product_keys); i++)
            {
                const char *one[] = { product_keys[i][0], NULL };

                if (!launcher_version_string( data, size, one, text, sizeof(text) )) continue;
                len = strlen( text );
                /* Game.exe, mafia2.exe: the name without its extension. */
                if ((dot = strrchr( text, '.' )) && !strcasecmp( dot, ".exe" )) len = dot - text;
                horizon_fill_add( fill, text, len, product_keys[i][1], 1 );
            }
            if (launcher_version_string( data, size, version, text, sizeof(text) ))
                snprintf( fill->version, sizeof(fill->version), "%s", text );
            free( data );
        }
        launcher_pe_close( &pe );
    }
    name = path_basename( target );
    len = (dot = strrchr( name, '.' )) ? (size_t)(dot - name) : strlen( name );
    horizon_fill_add( fill, name, len, "the program", 1 );
    /* The game's folder: the program's, or the one above System of The
     * Witcher, pc of Mafia II, Binaries\Win32 of Unreal's. */
    snprintf( root, sizeof(root), "%s", dir );
    for (up = 0; up < 2; up++)
    {
        name = path_basename( root );
        if (!horizon_fill_program_folder( name, strlen( name ) ) || name == root || name - root < 2) break;
        root[name - root - 1] = 0;
    }
    name = path_basename( root );
    horizon_fill_add( fill, name, strlen( name ), "its folder", 1 );
    if (target_to_dos_path( root, dos, sizeof(dos) ))
    {
        len = strlen( dos );
        snprintf( fill->folder, sizeof(fill->folder), "%s%s", dos, len && dos[len - 1] == '\\' ? "" : "\\" );
    }
    if (target_to_dos_path( target, dos, sizeof(dos) )) snprintf( fill->exe, sizeof(fill->exe), "%s", dos );
    horizon_fill_language( runtime_locale, fill->language, sizeof(fill->language) );
    runtime_unity_quality( target, fill );
    names[0] = 0;
    for (i = 0; i < fill->count; i++)
        at += snprintf( names + at, at < sizeof(names) ? sizeof(names) - at : 0, "%s%s%s", i ? ", " : "",
                        fill->names[i].name, fill->names[i].product ? "" : " (company)" );
    if (!fill->count && !fill->unity[0])
    {
        log_line( "[REGFILL] no name of this game to know its keys by: its missing keys are only named ([REGMISS])" );
        return;
    }
    log_line( "[REGFILL] keys the game lacks are made as it asks when they are its own: %s; folder %s, version %s, "
              "language %s; registry-fill=0 in its settings turns it off", names, fill->folder,
              fill->version[0] ? fill->version : "unknown", fill->language[0] ? fill->language : "unknown" );
    /* Last, with the rest in place: the server reads it under its lock. */
    fill->enabled = 1;
}

static NTSTATUS runtime_prepare_left4dead( const char *target, const char *dos_path, int *enabled )
{
    static const char registry_path[] = "Software\\Valve\\Steam\\ActiveProcess";
    const char *names[] = { "ActiveUser", "pid", "SteamClientDll", "SteamClientDll64", "Universe" };
    const ULONG dwords[] = { 0x771f810d, GetCurrentProcessId() };
    struct launcher_kv config;
    char directory[512], path[768], exe[256], appid[32], client[512], client64[512], dos_directory[512];
    WCHAR wide_path[768], wide_name[32];
    UNICODE_STRING name;
    HANDLE key;
    NTSTATUS status;

    *enabled = 0;
    if (!left4dead_target( target, main_image_info.Machine )) return STATUS_SUCCESS;
    path_dirname( target, directory, sizeof(directory) );
    if (!join_path( path, sizeof(path), directory, "ColdClientLoader.ini" ) ||
        !launcher_kv_load( &config, path ) ||
        !launcher_kv_get( &config, "Exe", exe, sizeof(exe) ) || strcasecmp( exe, "left4dead.exe" ) ||
        !launcher_kv_get( &config, "AppId", appid, sizeof(appid) ) || strcmp( appid, "500" ) ||
        !launcher_kv_get( &config, "SteamClientDll", client, sizeof(client) ) ||
        !launcher_kv_get( &config, "SteamClient64Dll", client64, sizeof(client64) )) return STATUS_SUCCESS;
    for (unsigned int i = 0; i < 2; i++)
    {
        const char *file = i ? client64 : client;
        if (!file[0] || strpbrk( file, ":/\\" ) ||
            !join_path( path, sizeof(path), directory, file ) || !file_exists( path )) return STATUS_SUCCESS;
    }
    if ((status = horizon_registry_make_session_key( registry_path ))) return status;
    status = runtime_create_registry_path(
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Valve\\Steam\\ActiveProcess", &key );
    if (status) return status;
    dos_dirname( dos_path, dos_directory, sizeof(dos_directory) );
    for (unsigned int i = 0; i < ARRAY_SIZE(names); i++)
    {
        size_t length = strlen( names[i] );
        for (size_t j = 0; j <= length; j++) wide_name[j] = (unsigned char)names[i][j];
        name.Buffer = wide_name;
        name.Length = length * sizeof(WCHAR);
        name.MaximumLength = sizeof(wide_name);
        if (i < 2) status = NtSetValueKey( key, &name, 0, REG_DWORD, &dwords[i], sizeof(dwords[i]) );
        else
        {
            int count = i == 4 ? snprintf( path, sizeof(path), "Public" ) :
                                snprintf( path, sizeof(path), "%s\\%s", dos_directory, i == 2 ? client : client64 );
            if (count < 0 || (size_t)count >= sizeof(path)) { status = STATUS_NAME_TOO_LONG; break; }
            for (int j = 0; j <= count; j++) wide_path[j] = (unsigned char)path[j];
            status = NtSetValueKey( key, &name, 0, REG_SZ, wide_path, (count + 1) * sizeof(WCHAR) );
        }
        if (status) break;
    }
    NtClose( key );
    if (!status)
    {
        *enabled = 1;
        log_line( "[COMPAT] Left 4 Dead: direct startup enabled" );
    }
    return status;
}

static NTSTATUS runtime_prepare_prince_of_persia( const char *target )
{
    static const struct { const char *name; ULONG value; } settings[] = {
        { "ScreenResolutionWidth", WINE_NX_FB_W },
        { "ScreenResolutionHeight", WINE_NX_FB_H }
    };
    const char *name = path_basename( target );
    WCHAR buffer[32];
    UNICODE_STRING value = { .MaximumLength = sizeof(buffer), .Buffer = buffer };
    HANDLE key;
    NTSTATUS status;

    if (strcasecmp( name, "PrinceOfPersia_Launcher.exe" ) &&
        strcasecmp( name, "Prince of Persia.exe" )) return STATUS_SUCCESS;
    status = runtime_create_registry_path(
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Ubisoft\\Prince of Persia\\1.0\\Engine", &key );
    if (status) return status;
    for (unsigned int i = 0; i < ARRAY_SIZE(settings); i++)
    {
        size_t length = strlen( settings[i].name );
        for (size_t j = 0; j <= length; j++) buffer[j] = settings[i].name[j];
        value.Length = length * sizeof(WCHAR);
        status = NtSetValueKey( key, &value, 0, REG_DWORD, &settings[i].value, sizeof(settings[i].value) );
        if (status) break;
    }
    NtClose( key );
    if (!status) log_line( "[COMPAT] Prince of Persia: resolution %ux%u", settings[0].value, settings[1].value );
    return status;
}

#ifdef WINE_NX_AMD64
static NTSTATUS runtime_prepare_arm64ec(void)
{
    static const char key_path[] = "\\Registry\\Machine\\Software\\Microsoft\\Wow64\\amd64";
    WCHAR cpu_name[32];
    /* ntdll's load_arm64ec_module loads the module this value names from
     * system32 (at most 43 characters). */
    const char *cpu_module = !runtime_fex ? "winebox64ec.dll" :
                             runtime_fex_arm64ec_fork ? RUNTIME_FEX_ARM64EC_FORK_DLL : "libarm64ecfex.dll";
    unsigned int i;
    int fork, took_fork = 0;
    UNICODE_STRING value = {0};
    HMODULE ntdll = NULL;
    HANDLE key;
    SIZE_T size;
    NTSTATUS status;
    TEB *teb = NtCurrentTeb();
    extern NTSTATUS wine_nx_prepare_arm64ec_ntdll( HMODULE );

    status = runtime_create_registry_path( key_path, &key );
    log_line( "[AMD64] CPU registry status=%08x", status );
    if (status) return status;
    for (i = 0; cpu_module[i]; i++) cpu_name[i] = cpu_module[i];
    cpu_name[i] = 0;
    status = NtSetValueKey( key, &value, 0, REG_SZ, cpu_name, (i + 1) * sizeof(WCHAR) );
    NtClose( key );
    if (status) return status;

    wine_nx_load_apiset_dll();
    /* The fork's build of ntdll.dll when the list has it for this game
     * (runtime_fork_dlls_prepare: fork-ntdll.txt, a 64-bit game, this
     * runtime's commit and its size), the DLL repository's when it is not
     * there or does not load. The DLL repository's file in system32 stays as
     * it is, so its updater's size check (horizon_dlls_ready) still holds.
     * As an earlier build took it, for one game now. */
    if ((fork = runtime_fork_dll_index( "system32/ntdll.dll" )) >= 0)
    {
        status = map_pe_image( WINE_NX_SHARED_ROOT "/" HORIZON_FORK_DLLS_FOLDER "/system32/ntdll.dll",
                               (void **)&ntdll, &size );
        if (!status) status = virtual_relocate_module( ntdll );
        if (!status) status = wine_nx_prepare_arm64ec_ntdll( ntdll );
        if (!status)
        {
            __atomic_fetch_or( &horizon_fork_dlls_opened, 1u << fork, __ATOMIC_RELAXED );
            took_fork = 1;
            log_line( "[FORKDLL] ntdll.dll from fork-dlls (fork-ntdll.txt; system32/ntdll.dll, %llu bytes, build %s)",
                      horizon_fork_dlls.dlls[fork].size, horizon_fork_dlls.commit );
        }
        else
        {
            log_line( "[FORKDLL] system32/ntdll.dll from fork-dlls did not load, status=%08x; "
                      "the DLL repository's is used", status );
            if (ntdll) NtUnmapViewOfSection( NtCurrentProcess(), ntdll );
            ntdll = NULL;
        }
    }
    if (!ntdll)
    {
        status = map_pe_image( WINE_SYSTEM_DIR "/ntdll.dll", (void **)&ntdll, &size );
        if (!status) status = virtual_relocate_module( ntdll );
        if (!status) status = wine_nx_prepare_arm64ec_ntdll( ntdll );
    }
    log_line( "[AMD64] ARM64EC ntdll=%p status=%08x", ntdll, status );
    if (status) return status;
    /* That the image is the fork's file, not one Wine put in its place. */
    if (took_fork)
    {
        unsigned int mapped_size, file_size;

        if (runtime_image_is_file( ntdll, WINE_NX_SHARED_ROOT "/" HORIZON_FORK_DLLS_FOLDER "/system32/ntdll.dll",
                                   &mapped_size, &file_size ))
            log_line( "[FORKDLL] ntdll.dll at %p is the file from fork-dlls: its size of image (%#x) and sections "
                      "are the file's", ntdll, mapped_size );
        else
            log_line( "[FORKDLL] the ntdll.dll at %p is not the file from fork-dlls (size of image %#x, the file's "
                      "%#x, or other sections): another was mapped in its place, and that one runs this game",
                      ntdll, mapped_size, file_size );
    }
    /* fork-ntdll.txt: whether this ntdll.dll keeps HEAPTRAP's counts, which
     * [HEAPTRAP] lines say every ten seconds from here and when the program
     * ends (runtime_report_memory, NtTerminateProcess). */
    if (runtime_fork_ntdll && runtime_fork_ntdll_listed > 0)
    {
        extern int horizon_heap_traps_version(void);
        extern int horizon_heap_traps_report( char *line, size_t size );
        char traps[900];

        if (horizon_heap_traps_version() && horizon_heap_traps_report( traps, sizeof(traps) ))
            log_line( "[HEAPTRAP] this ntdll.dll keeps the heap traps' counts (version %d); before the program: %s",
                      horizon_heap_traps_version(), traps + sizeof("[HEAPTRAP]") );
        else
            log_line( "[HEAPTRAP] this ntdll.dll keeps no heap traps' counts (%s); no [HEAPTRAP] lines follow",
                      took_fork ? "not the fork's build" : "the DLL repository's" );
    }
    status = init_thread_stack( teb, 0, main_image_info.MaximumStackSize, main_image_info.CommittedStackSize );
    if (status) return status;
    log_line( "[AMD64] loader ready: TEB=%p stack=%p CPU area=%p", teb, teb->Tib.StackBase,
              teb->ChpeV2CpuAreaInfo );
    return STATUS_SUCCESS;
}
#endif

static int runtime_describe_image( void *module, SIZE_T size, void **entry )
{
    IMAGE_NT_HEADERS64 *nt = runtime_nt_headers( module );
    IMAGE_NT_HEADERS32 *nt32 = (IMAGE_NT_HEADERS32 *)nt;
    IMAGE_DATA_DIRECTORY *imports;
    BOOL guest32;

    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
        (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC))
    {
        log_line( "[FAIL] mapped image has no recognized PE optional header" );
        return 0;
    }

    guest32 = nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
#define IMAGE_FIELD(name) (guest32 ? nt32->OptionalHeader.name : nt->OptionalHeader.name)
    imports = guest32 ? &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] :
                        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    *entry = (char *)module + IMAGE_FIELD(AddressOfEntryPoint);

    main_image_info.TransferAddress = *entry;
    main_image_info.MaximumStackSize = IMAGE_FIELD(SizeOfStackReserve);
    main_image_info.CommittedStackSize = IMAGE_FIELD(SizeOfStackCommit);
    main_image_info.SubSystemType = IMAGE_FIELD(Subsystem);
    main_image_info.MajorSubsystemVersion = IMAGE_FIELD(MajorSubsystemVersion);
    main_image_info.MinorSubsystemVersion = IMAGE_FIELD(MinorSubsystemVersion);
    main_image_info.MajorOperatingSystemVersion = IMAGE_FIELD(MajorOperatingSystemVersion);
    main_image_info.MinorOperatingSystemVersion = IMAGE_FIELD(MinorOperatingSystemVersion);
    main_image_info.ImageCharacteristics = nt->FileHeader.Characteristics;
    main_image_info.DllCharacteristics = IMAGE_FIELD(DllCharacteristics);
    main_image_info.Machine = nt->FileHeader.Machine;
    main_image_info.ImageContainsCode = TRUE;
    main_image_info.ImageFlags = 0;
    if (IMAGE_FIELD(DllCharacteristics) & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE)
        main_image_info.ImageDynamicallyRelocated = 1;
    main_image_info.LoaderFlags = IMAGE_FIELD(LoaderFlags);
    main_image_info.ImageFileSize = IMAGE_FIELD(SizeOfImage);
    main_image_info.CheckSum = IMAGE_FIELD(CheckSum);

    /* The dynarec sizes its first code arena from this: the heap has a large
     * block to give now, and will not have one later (wow64_box64_dynarec.c). */
    {
        extern size_t wine_nx_box64_image_size __attribute__((weak));

        if (&wine_nx_box64_image_size) wine_nx_box64_image_size = size;
    }
    log_line( "[IMAGE] base=%p size=0x%lx preferred=0x%llx entry_rva=0x%x machine=0x%x",
              module, (unsigned long)size,
              (unsigned long long)IMAGE_FIELD(ImageBase),
              IMAGE_FIELD(AddressOfEntryPoint), nt->FileHeader.Machine );
    /* A program with no relocations only works at the address it was linked for. */
    {
        const IMAGE_DATA_DIRECTORY *relocs = guest32 ?
            &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] :
            &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

        if ((ULONG_PTR)module != (ULONG_PTR)IMAGE_FIELD(ImageBase) && !relocs->Size &&
            !(IMAGE_FIELD(DllCharacteristics) & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE))
            log_line( "[IMAGE] this program cannot be moved: no relocations, linked for 0x%llx, mapped at %p.",
                      (unsigned long long)IMAGE_FIELD(ImageBase), module );
    }
    /* Fixed-address images still need their preferred guest address. */
    {
        const IMAGE_DATA_DIRECTORY *relocs = guest32 ?
            &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] :
            &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

        log_line( "[IMAGE] subsystem=%u dll_char=0x%x imports=0x%x/0x%x sections=%u relocs=0x%x/0x%x (%s)",
                  IMAGE_FIELD(Subsystem), IMAGE_FIELD(DllCharacteristics),
                  imports->VirtualAddress, imports->Size, nt->FileHeader.NumberOfSections,
                  relocs->VirtualAddress, relocs->Size,
                  relocs->Size ? "relocatable" : "fixed-address image" );
    }
    return 1;
#undef IMAGE_FIELD
}

/***********************************************************************
 * Leaving the process
 *
 * The homebrew loader takes the process back when main returns, unmaps this
 * program and resets the heap. Pages the graphics driver lent to nvservices are
 * pages the kernel will not let it reset: it gives up with InvalidMemoryState
 * (0xd401) and writes a crash report naming hbl. Ending the process instead is
 * no better, because the loader runs inside the album applet and killing that
 * leaves the system to notice on its own.
 *
 * So the lent pages go back first, by closing the driver session, and the
 * program then leaves the ordinary way.
 */
static void log_step( const char *step )
{
    log_line( "[EXIT] %s", step );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
}

/* What the loader had already lent out when this program started: it maps its
 * own NRO out of the heap, so those pages read as borrowed and are its business.
 * Anything lent that is not one of these was lent by this program, and is what
 * the loader will refuse to reset. */
#define LOADER_LENT_MAX 32
static struct { u64 addr, size; } loader_lent[LOADER_LENT_MAX];
static int loader_lent_count;

static int lent_by_loader( u64 addr, u64 size )
{
    int i;

    for (i = 0; i < loader_lent_count; i++)
        if (loader_lent[i].addr == addr && loader_lent[i].size == size) return 1;
    return 0;
}

/* Regions the loader cannot cope with: pages lent to another process, and heap
 * pages carrying an attribute of any kind. The loader reads the next program
 * into the whole heap in one file read, and the kernel maps that buffer into the
 * filesystem process for the length of the call, which it refuses over a page
 * that is not plain memory. Logs them when report is set, saying which were
 * already there when this program started, and returns how many there are; ours
 * come back through mine when it is given. */
static int memory_left_behind_ex( int report, int *mine )
{
    static const char *types[] = { "unmapped", "io", "normal", "code", "code-rw", "heap", "shared", "weird",
                                   "module", "module-rw", "ipc0", "stack", "thread-local", "transfer-iso",
                                   "transfer", "process", "reserved", "ipc1", "ipc3", "kernel-stack", "code-ro",
                                   "code-w" };
    u64 address = 0;
    int lines = 0, regions = 0, ours = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        /* The loader's own module pages carry MemAttr_IsPermissionLocked and are
         * its business; the heap is the part it has to be able to use. */
        if ((info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) ||
            (info.type == MemType_Heap && info.attr))
        {
            const char *type = info.type < sizeof(types) / sizeof(types[0]) ? types[info.type] : "?";
            int loaders = lent_by_loader( info.addr, info.size );

            /* Every one of ours is named: whatever is left is what the next run
             * has to give back, and there is no telling beforehand how many. */
            if (report && (!loaders || lines < 8) && lines < 96)
            {
                log_line( "[EXIT] still held: %010llx-%010llx %lluKB %s perm=%x attr=%x%s%s%s%s",
                          (unsigned long long)info.addr, (unsigned long long)(info.addr + info.size),
                          (unsigned long long)(info.size / 1024), type,
                          (unsigned)info.perm, (unsigned)info.attr,
                          info.attr & MemAttr_IsDeviceMapped ? " device" : "",
                          info.attr & MemAttr_IsBorrowed ? " borrowed" : "",
                          info.attr & MemAttr_IsUncached ? " uncached" : "",
                          loaders ? " (the loader's)" : "" );
                lines++;
            }
            if (!loaders) ours++;
            regions++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    if (mine) *mine = ours;
    return regions;
}

static int memory_left_behind( int report )
{
    return memory_left_behind_ex( report, NULL );
}

/* Remembers what the loader had lent when this program started, so the end can
 * tell the loader's own pages from the ones this program failed to give back. */
static void note_loader_lent_memory( void )
{
    u64 address = 0;

    loader_lent_count = 0;
    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if ((info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) &&
            loader_lent_count < LOADER_LENT_MAX)
        {
            loader_lent[loader_lent_count].addr = info.addr;
            loader_lent[loader_lent_count].size = info.size;
            loader_lent_count++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
}

/* The whole address space, to compare what this program leaves behind with what
 * it was given: the loader undoes its own mappings when the program returns,
 * and refuses when a region is not in the state it expects. */
static void log_memory_map( const char *when )
{
    static const char *types[] = { "unmapped", "io", "normal", "code", "code-rw", "heap", "shared", "weird",
                                   "module", "module-rw", "ipc0", "stack", "thread-local", "transfer-iso",
                                   "transfer", "process", "reserved", "ipc1", "ipc3", "kernel-stack", "code-ro",
                                   "code-w" };
    u64 address = 0, heap_base = 0, heap_size = 0;
    int lines = 0;

    svcGetInfo( &heap_base, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0 );
    svcGetInfo( &heap_size, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0 );
    log_line( "[MAP] %s: heap region %010llx+%lluKB", when, (unsigned long long)heap_base,
              (unsigned long long)(heap_size / 1024) );
    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.type != MemType_Unmapped && lines < 40)
        {
            const char *type = info.type < sizeof(types) / sizeof(types[0]) ? types[info.type] : "?";

            log_line( "[MAP] %s: %010llx-%010llx %s perm=%x attr=%x", when, (unsigned long long)info.addr,
                      (unsigned long long)(info.addr + info.size), type, (unsigned)info.perm, (unsigned)info.attr );
            lines++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
}

/* Says how much is lent away at a point in the start-up, so the step that lends
 * it can be told apart from the ones that do not. */
static void log_lent_memory( const char *after )
{
    u64 address = 0, total = 0;
    int regions = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped))
        {
            regions++;
            total += info.size;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    log_line( "[MEM] after %s: %d regions lent away, %llu KB", after, regions, (unsigned long long)(total / 1024) );
}

/* A line the card has before the next step runs: the flusher thread is gone by
 * the time these are written, so a step that never returns would otherwise take
 * its own account of itself with it. */
static void log_flushed( const char *fmt, ... )
{
    char line[320];
    va_list args;

    va_start( args, fmt );
    vsnprintf( line, sizeof(line), fmt, args );
    va_end( args );
    log_line( "%s", line );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
}

static int device_regions( void );

/* Mesa says which driver session it is closing; on the card before the next one
 * starts, so a log that stops names the one that did not come back. The count
 * is what the stage before it left, which is how much each one gave back. */
static void log_graphics_step( const char *what )
{
    char line[96];

    snprintf( line, sizeof(line), "closing the %s session, %d pages still with the GPU",
              what, device_regions() );
    log_step( line );
}

/* Heap pages the GPU still has: Mesa registers its buffers with nvservices, and
 * the game that owned them is gone without giving them back. */
static int device_regions( void )
{
    u64 address = 0;
    int regions = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.attr & MemAttr_IsDeviceMapped) regions++;
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    return regions;
}

/* The screen's own buffers: libnx registers the text console's and Wine's
 * framebuffer with the graphics driver, so each is heap the GPU holds and each
 * counts as one open of the driver session. Nothing may draw afterwards. */
static void release_screen_buffers( void )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_fb_ready)
    {
        framebufferClose( &wine_nx_fb );
        wine_nx_fb_ready = 0;
        wine_nx_fb_pending_bits = NULL;
        wine_nx_fb_pending_stride = 0;
        wine_nx_fb_pending_dirty = 0;
        log_line( "[EXIT] framebuffer closed" );
    }
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    /* A program's OpenGL or Vulkan surface that was never destroyed left its
     * images with the display, which holds them -- and through them the driver's
     * buffers -- until the window they were configured on lets them go. */
    nwindowReleaseBuffers( nwindowGetDefault() );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* A step of the closing that waits on something outside this program, run on a
 * thread of its own so that it cannot take the way out with it: libnx waits
 * inside the driver close for nvservices to unmap the transfer memory, and that
 * wait has no end -- build 161 stopped there and the console never came back.
 * A step that does not finish now costs its few seconds and a line in the log,
 * and the thread it was left on shows in what is still lent out. */
struct closing_step
{
    void (*run)( void );
    volatile int done;
};

static void *closing_step_thread( void *arg )
{
    struct closing_step *step = arg;

    step->run();
    __atomic_store_n( &step->done, 1, __ATOMIC_RELEASE );
    return NULL;
}

/* Returns whether the step ran to the end within seconds. */
static int run_closing_step( void (*run)( void ), int seconds, const char *what )
{
    struct closing_step *step = calloc( 1, sizeof(*step) );  /* left behind if it hangs */
    pthread_t thread;
    int i;

    if (!step) return 0;
    step->run = run;
    log_flushed( "[EXIT] %s", what );
    if (pthread_create( &thread, NULL, closing_step_thread, step ))
    {
        log_flushed( "[EXIT] no thread to %s on", what );
        free( step );
        return 0;
    }
    for (i = 0; i < seconds * 20 && !__atomic_load_n( &step->done, __ATOMIC_ACQUIRE ); i++)
        svcSleepThread( 50000000LL );
    if (!__atomic_load_n( &step->done, __ATOMIC_ACQUIRE ))
    {
        log_flushed( "[EXIT] %s did not finish in %d s", what, seconds );
        return 0;
    }
    pthread_join( thread, NULL );
    free( step );
    return 1;
}

/* Closing the last nvdrv session is what makes nvservices give a process's
 * buffers back, and it is also what returns the driver's own 8 MB transfer
 * memory, which comes out of this heap. libnx counts the opens -- the text
 * console, Wine's framebuffer and Mesa each took one -- and ignores a close once
 * the count is at zero, so this closes it more often than it was opened. */
static void close_graphics_driver( void )
{
    int i;

    for (i = 0; i < 16; i++) nvExit();
}

/* mesa_cache_queue.c: what Mesa's shader cache still has to write. */
extern int wine_nx_mesa_cache_write_out __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_puts __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_failed __attribute__((weak));
extern int wine_nx_mesa_cache_stalled __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms ) __attribute__((weak));
#define RUNTIME_MESA_CACHE_DRAIN_MS 15000

/* The shaders Mesa's cache queue still holds, written to the card before its
 * workers are ended below and the queue with them: they are the next run's
 * (mesa_cache_queue.c). The program's threads are gone, so the disk$
 * workers have the cores; a few seconds at most. */
/* What Mesa's cache files cost the card this run (sd_cache.c), once
 * what is held for them is on it: the write calls the cache made, each a
 * request before; the requests that reached the card; and the seeks to
 * the end that each sent what was held before. */
static void report_mesa_cache_writes( void )
{
    unsigned int calls, writes, kept;

    wine_nx_sd_cache_flush();
    calls = __atomic_load_n( &wine_nx_sd_shader_calls, __ATOMIC_RELAXED );
    writes = __atomic_load_n( &wine_nx_sd_shader_writes, __ATOMIC_RELAXED );
    kept = __atomic_load_n( &wine_nx_sd_shader_end_kept, __ATOMIC_RELAXED );
    if (!calls && !writes) return;
    log_flushed( "[MESA] shader cache on the card this run: %u write call(s) made %u request(s) to the card, %llu KB "
                 "in %llu ms; %u seek(s) to the end kept what was held (shader-cache-writes-held)", calls, writes,
                 __atomic_load_n( &wine_nx_sd_shader_bytes, __ATOMIC_RELAXED ) / 1024,
                 __atomic_load_n( &wine_nx_sd_shader_write_ns, __ATOMIC_RELAXED ) / 1000000ull, kept );
}

static void write_out_mesa_cache( void )
{
    unsigned int waited, left, given;

    if (!&wine_nx_mesa_cache_drain) return;
    given = __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED );
    left = wine_nx_mesa_cache_drain( RUNTIME_MESA_CACHE_DRAIN_MS, &waited );
    report_mesa_cache_writes();
    if (!wine_nx_mesa_cache_write_out)
    {
        if (left)
            log_flushed( "[MESA] shader cache: %u of the %u shader(s) given to it still queued, left to Mesa's "
                         "workers being ended (shader-cache-written-at-exit off, as before)", left, given );
        return;
    }
    if (!waited)
        log_flushed( "[MESA] shader cache: all %u shader(s) given to it written before the exit (%u of them there "
                     "already or refused)", given, __atomic_load_n( &wine_nx_mesa_cache_failed, __ATOMIC_RELAXED ) );
    else if (!left)
        log_flushed( "[MESA] shader cache: the last of the %u shader(s) given to it written in %u ms before Mesa's "
                     "workers end (shader-cache-written-at-exit)", given, waited );
    else
        log_flushed( "[MESA] shader cache: %u of the %u shader(s) given to it still queued after %u ms%s; Mesa's "
                     "workers end without them (shader-cache-written-at-exit)", left, given, waited,
                     &wine_nx_mesa_cache_stalled && wine_nx_mesa_cache_stalled ?
                     ", none written in the last 3 s -- Mesa's workers are not writing" : "" );
}

/* mesa-switch (u_queue.c): Mesa's worker threads, which take 8 MB stacks of
 * heap on this platform (u_thread.c), and are ended and joined the way its own
 * atexit handler ends them. */
static void stop_mesa_workers( void )
{
    extern void util_queue_kill_all_threads( void ) __attribute__((weak));

    if (&util_queue_kill_all_threads) util_queue_kill_all_threads();
}

/* Gives the graphics driver's pages back: the buffers of the screen, then the
 * driver taken apart object by object, then the session itself. */
static void release_lent_memory( void )
{
    /* mesa-switch (nouveau_horizon_runtime.c): closes the driver sessions
     * whatever still holds them, which is the only way left once the program
     * that owned the buffers has gone without freeing them. */
    extern void nouveau_horizon_runtime_shutdown( void (*step)( const char *what ) ) __attribute__((weak));
    int before = device_regions(), i;

    /* The screen first: the text console and Wine's framebuffer are buffers of
     * libnx's own, registered with the driver, and each holds one open. */
    release_screen_buffers();
    log_flushed( "[QUIT] the screen gave its buffers back: %d pages with the GPU, was %d",
                 device_regions(), before );
    if (&nouveau_horizon_runtime_shutdown) nouveau_horizon_runtime_shutdown( log_graphics_step );
    log_flushed( "[QUIT] the driver was taken apart: %d pages with the GPU, was %d",
                 device_regions(), before );
    run_closing_step( close_graphics_driver, 5, "closing the driver session" );
    /* nvservices unmaps on its own, a moment after the session closes. */
    for (i = 0; i < 40 && device_regions(); i++) svcSleepThread( 50000000LL );
    log_flushed( "[QUIT] graphics driver closed: %d pages held by the GPU, was %d",
                 device_regions(), before );
}

/* The graphics driver's buffers are marked uncached while it has them, by
 * libnx's nvMapCreate, and the mark is taken off again by nvMapClose. The
 * program that owned them never got that far, and closing the driver's session
 * gives the pages back without touching the mark. It has to go: the loader reads
 * the next program into the whole heap in one file read, and the kernel refuses
 * to lend the filesystem process a buffer with a marked page anywhere in it --
 * InvalidCurrentMemory, which the loader then stops the console with. Returns
 * how many it could not clear. */
static int clear_heap_attributes( void )
{
    u64 address = 0, bytes = 0;
    int cleared = 0, refused = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.type == MemType_Heap && (info.attr & MemAttr_IsUncached))
        {
            if (R_SUCCEEDED( svcSetMemoryAttribute( (void *)(uintptr_t)info.addr, info.size,
                                                    MemAttr_IsUncached, 0 ) ))
            {
                bytes += info.size;
                cleared++;
            }
            else refused++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    if (cleared || refused)
        log_flushed( "[QUIT] %d uncached heap regions made plain again, %lluKB, %d refused",
                     cleared, (unsigned long long)(bytes / 1024), refused );
    return refused;
}

/* Gives the pages back and says what is left; nonzero when the loader will
 * still refuse to clean up. */
static int leave_cleanly( void )
{
    int left, after;

    /* Its threads hold heap pages, and the next program must not find the
     * exit held. */
    wine_nx_home_flush_stop( "leaving" );
    left = memory_left_behind( 0 );
    wine_nx_sd_cache_flush();
    /* Services opened for the whole run hold heap pages of their own: the
     * sockets take a transfer memory at start-up and nothing ever gave it back.
     * Close them and say what each one returns, so the one that matters shows. */
    socketExit();
    after = memory_left_behind( 0 );
    log_line( "[EXIT] sockets closed: %d regions lent, was %d", after, left );
    left = after;
    stop_log_flusher();
    after = memory_left_behind( 0 );
    log_line( "[EXIT] flusher thread ended: %d regions lent, was %d", after, left );
    left = after;
    log_memory_map( "exit" );
    log_step( "leaving through the loader" );
    return left;
}

/***********************************************************************
 * Closing from the HOME menu (home_flush.c)
 */
static void home_flush_log( const char *line )
{
    log_line( "%s", line );
}

/* Bounded, as everything on that way: a thread stopped with the log's lock
 * holds it for good. */
static void home_flush_log_flush( void )
{
    if (!log_lock_bounded()) return;
    if (log_file) fflush( log_file );
    if (game_log_file) fflush( game_log_file );
    pthread_mutex_unlock( &log_mutex );
}

/* Once nothing starts the process again before the program: an application's
 * only, the album's HOME button being another matter. */
static void runtime_home_flush_start( void )
{
    static const struct home_flush_hooks hooks = { home_flush_log, home_flush_log_flush };

    if (!runtime_home_flush || appletGetAppletType() != AppletType_Application) return;
    if (wine_nx_home_flush_start( &hooks, HOME_FLUSH_BUDGET_MS ))
        log_line( "[HOME] watching for a close from the HOME menu: what is held goes to the card first (home-flush)" );
}

/***********************************************************************
 * Returning to the launcher
 *
 * Horizon cannot end one thread from another, so each ends itself at its next
 * system call, and the main thread jumps back to where it started the program.
 * With every thread gone and every service closed, the loader can take the
 * process back and start this program again, which opens the launcher.
 */
volatile int wine_nx_quit_requested;
/* libnx's weak default is 0: when this program ends, leave through the loader.
 * 1 closes the application itself, the way the HOME menu closes it. Set at the
 * end of return_to_launcher, so only the way out chooses it. */
u32 __nx_applet_exit_mode = 0;
static jmp_buf quit_jump;
static int quit_jump_ready;
static char own_nro[512];
/* What the launcher says when it next opens, for a game that went back to it
 * before it could start: the launcher that started it is gone by then. Taken
 * when the runtime starts again, dropped when a program starts. */
#define LAUNCH_NOTE WINE_NX_RUNTIME_ROOT "/launch-note.txt"
static char launch_note[400];

/* The shader prebuild (pipeline_prebuild.c), linked
 * with Mesa (CMakeLists.txt): weak, so a runtime without it builds and runs as
 * before. */
extern int pipeline_prebuild_run( const struct nxp_prebuild_ui *ui, const char *game, const char *tag,
                                  struct nxp_prebuild_result *result ) __attribute__((weak));
extern void pipeline_prebuild_configure( const struct pipeline_prebuild_options *options ) __attribute__((weak));
extern unsigned pipeline_prebuild_layout( const struct pipeline_prebuild_options *options,
                                          struct prebuild_layout *layout ) __attribute__((weak));
extern int pipeline_prebuild_threads_ended( void ) __attribute__((weak));
extern void pipeline_prebuild_mark_clean_exit( const char *game, const char *tag ) __attribute__((weak));
extern void pipeline_prebuild_note_start( const char *game ) __attribute__((weak));
/* pipeline-prebuild and what the prebuild asked for: 1 restart straight into
 * the game, 2 the same but a worker is still in the driver, so the process is
 * closed instead of handed back to the loader. */
static int runtime_prebuild_on, runtime_prebuild_restart;

static int launcher_schedule_restart(void)
{
    return envHasNextLoad() && R_SUCCEEDED( envSetNextLoad( RUNTIME_DIR "/wine-nx-runtime.nro",
                                                           RUNTIME_DIR "/wine-nx-runtime.nro" ) );
}

/* Called wherever a thread can leave off what it is doing. Never returns while
 * a quit is under way: the thread it is called on ends, or, for the one that
 * started the program, unwinds to main. */
static volatile int quit_go;        /* the parked threads may end */
static volatile int quit_parked;    /* how many of them are waiting to hear */
/* libnx has no pthread_detach, so a thread's stack is given back only when it is
 * joined. Each one that ends leaves itself here to be joined. */
#define QUIT_JOIN_MAX 256
static pthread_t quit_joinable[QUIT_JOIN_MAX];
static volatile int quit_joinable_count;

/* A thread that has stopped where it can be ended waits here. It ends only once
 * every one of the program's threads has arrived: a thread ended while another
 * is still running takes a lock or a buffer with it, and the program is left
 * unable to go on. If they do not all arrive, they all carry on instead. */
void wine_nx_quit_point( void )
{
    unsigned int left = 0;
    int i;

    if (!wine_nx_quit_requested) return;
    if (!quit_jump_ready || !log_main_thread_set || !pthread_equal( pthread_self(), log_main_thread ))
    {
        int waited;

        wine_nx_thread_parked( 1 );
        __atomic_add_fetch( &quit_parked, 1, __ATOMIC_SEQ_CST );
        /* Bounded: if the thread that started the program never gets to decide,
         * this one goes back to what it was doing rather than wait for ever. */
        for (waited = 0; wine_nx_quit_requested && !quit_go && waited < 1600; waited++)
            svcSleepThread( 5000000LL );
        if (quit_go)
        {
            int slot = __atomic_fetch_add( &quit_joinable_count, 1, __ATOMIC_SEQ_CST );

            if (slot < QUIT_JOIN_MAX) quit_joinable[slot] = pthread_self();
            if (wine_nx_thread_unregister) wine_nx_thread_unregister();
            pthread_exit( NULL );
        }
        __atomic_sub_fetch( &quit_parked, 1, __ATOMIC_SEQ_CST );
        wine_nx_thread_parked( 0 );
        return;
    }
    /* The thread that started the program waits here, inside the system call it
     * was making, for the others to park. */
    for (i = 0; i < 500; i++)
    {
        left = wine_nx_threads_program();
        if ((int)left <= __atomic_load_n( &quit_parked, __ATOMIC_SEQ_CST )) break;
        wine_nx_threads_wake();
        /* The server may pause one for a SuspendThread still on its way. */
        wine_nx_threads_unpause();
        svcSleepThread( 10000000LL );
    }
    log_line( "[QUIT] %d of the program's %u threads parked after %d ms",
              __atomic_load_n( &quit_parked, __ATOMIC_SEQ_CST ), left, i * 10 );
    if ((int)left > __atomic_load_n( &quit_parked, __ATOMIC_SEQ_CST ))
    {
        /* Not all of them: nothing has ended, so the program carries on. */
        wine_nx_threads_report_unparked();
        __atomic_store_n( (int *)&wine_nx_quit_requested, 0, __ATOMIC_SEQ_CST );
        log_line( "[QUIT] not all of them stopped; the program keeps running" );
        return;
    }
    __atomic_store_n( (int *)&quit_go, 1, __ATOMIC_SEQ_CST );
    for (i = 0; i < 200 && wine_nx_threads_program(); i++) svcSleepThread( 10000000LL );
    log_line( "[QUIT] %u of the program's threads left after letting them end", wine_nx_threads_program() );
    quit_jump_ready = 0;
    longjmp( quit_jump, 1 );
}

/* + and - held together. The threads take it from here. */
void wine_nx_request_quit( const char *why )
{
    if (__atomic_exchange_n( (int *)&wine_nx_quit_requested, 1, __ATOMIC_SEQ_CST )) return;
    log_line( "[QUIT] %s; ending %u threads to return to the launcher", why, wine_nx_threads_other() );
    wine_nx_threads_wake();
    /* Threads suspended by the program -- a garbage collector stopping the
     * world -- park too: held ones at their quit point (wait_while_held),
     * paused ones once they go on to their next system call. */
    {
        unsigned int paused = wine_nx_threads_unpause();

        if (paused) log_line( "[QUIT] %u threads paused for SuspendThread let go", paused );
    }
}

/* Wine calls this where it used to park after the program it ran terminated.
 * It cannot return to main from there, so the kernel ends the process. */
extern unsigned int wine_nx_program_exit_code;
extern int wine_nx_dll_missing( char *dll, size_t dll_size, char *by, size_t by_size );
extern int wine_nx_d3d12_wine_adapter_refused( void );

/* A program that ended by itself for a reason the player can mend leaves the
 * launcher a note that says so (horizon_exit_notes.h): DmC without its
 * steam_api.dll went back to the launcher with nothing said, and the log
 * named the DLLs looked for last, not the one missing; RE2 under Direct3D
 * DXVK said only "D3D12CreateDeviceFailed. Please restart your computer". */
static void runtime_exit_note( void )
{
    char note[sizeof(launch_note)], dll[64], by[96];
    unsigned int code = wine_nx_program_exit_code;
    int refused = wine_nx_d3d12_wine_adapter_refused();

    if (code == ~0u) return;
    if (!wine_nx_dll_missing( dll, sizeof(dll), by, sizeof(by) )) dll[0] = by[0] = 0;
    if (!horizon_exit_note( note, sizeof(note), runtime_program[0] ? path_basename( runtime_program ) : "The game",
                            code, dll, by, refused, runtime_d3d == LAUNCHER_D3D_DXVK ))
        return;
    /* Direct3D 12 under DXVK, before any frame (wine_nx_frame_mark): the
     * next start takes DXVK + VKD3D by itself (d3d12_mark.h), and the note
     * says so. Not when the game's own settings chose Direct3D 11, which
     * the next start takes as this one did. */
    if (d3d12_mark_wanted( code, refused, runtime_d3d == LAUNCHER_D3D_DXVK && !runtime_d3d12_game_api,
                           runtime_d3d12_mark_on, __atomic_load_n( &frame_last_tick, __ATOMIC_RELAXED ) != 0 ) &&
        runtime_d3d12_mark[0] && code != HORIZON_EXIT_DLL_NOT_FOUND)
    {
        char text[300];
        const char *program = runtime_program[0] ? path_basename( runtime_program ) : NULL;

        if (d3d12_mark_text( text, sizeof(text), program ? program : "the game", code ) &&
            write_line( runtime_d3d12_mark, text ))
        {
            log_line( "[D3D12] %s: %s; the next run takes Direct3D DXVK + VKD3D (choosing the Direct3D renderer in "
                      "Game Settings forgets it, d3d12-mark=0 or " D3D12_MARK_OFF_FILE " turns it off)",
                      runtime_d3d12_mark, text );
            d3d12_mark_note( note, sizeof(note), program ? program : "The game" );
        }
        else log_line( "[D3D12] %s could not be written: the next run starts as this one did", runtime_d3d12_mark );
    }
    log_line( "[EXIT] the launcher will say: %s", note );
    if (!write_line( LAUNCH_NOTE, note )) log_line( "[FAIL] could not leave a note for the launcher" );
}

void wine_nx_leave_process( const char *why )
{
    log_line( "[EXIT] %s; returning to the launcher", why );
    runtime_exit_note();
    /* The same road as the chord: the threads stop, this one parks with them if
     * it is not the one that started the program, and that one takes over. */
    wine_nx_request_quit( why );
    wine_nx_quit_point();
    /* Only here when the threads would not all stop, or there is no way back to
     * main: close as before, which the loader survives but does not like. */
    log_line( "[EXIT] the launcher cannot be reached from here; closing" );
    leave_cleanly();
    svcExitProcess();
    __builtin_unreachable();
}

/***********************************************************************
 * A crash in native code
 *
 * __libnx_exception_handler (dlls/ntdll/unix/horizon.c) parks a thread whose
 * fault nothing handles: returning would only take the fault again, and libnx
 * would then end the process before the log is written. Before it parks, it
 * calls wine_nx_native_crash, which says why in the log and, while a program
 * runs, has the crash watch leave the launcher a note and end the run
 * (stall_rules.h): the program goes back to the launcher, which shows the note,
 * or, if its threads will not all stop, the process is closed with the log
 * written out and the note shown at the next start.
 *
 * The crashed thread stops where it was, with whatever it held: Mewgenics's
 * faulted in NtWriteVirtualMemory's copy, under virtual_mutex. Whatever
 * waits for that waits for good, so nothing on the way out may: the watch has
 * a thread of its own, which does nothing else -- it was the stall watch's,
 * whose report waited for virtual_mutex, and the process stayed on a still
 * screen -- the note goes to the card through the FS service, without newlib's
 * heap or the SD cache, and the close leaves the card as it is when the SD
 * cache's lock does not come free.
 */
static volatile int runtime_crash_pending;
static char runtime_crash_note[400];
/* A crash or a park of a shader prebuild worker (pipeline_prebuild.c). */
extern int pipeline_prebuild_native_crash( void ) __attribute__((weak));
extern void pipeline_prebuild_crash_park( void ) __attribute__((weak));
static struct stall_crash runtime_crash;

void wine_nx_native_crash( unsigned int status, unsigned long long pc, unsigned long long address, const void *teb )
{
    static int crashed;
    unsigned int refused, given, free_mb, largest_mb, tid = 0;
    size_t refused_size = 0;
    char where[64], thread[64], x86[1000];
    int measured;
    enum stall_crash_memory low;
    MemoryInfo info;
    u32 page;

    /* Both counted as they happen; free and largest are the last [MEMUSE]'s. */
    refused = wine_nx_native_heap_refusals( &refused_size );
    given = wine_nx_native_ballast_given();
    measured = __atomic_load_n( &runtime_memuse_seen, __ATOMIC_ACQUIRE );
    free_mb = __atomic_load_n( &runtime_memuse_free_mb, __ATOMIC_RELAXED );
    largest_mb = __atomic_load_n( &runtime_memuse_largest_mb, __ATOMIC_RELAXED );
    low = stall_crash_memory_low( refused, given, free_mb, largest_mb, measured );
    /* Offsets into wine-nx-runtime.elf, as [PROF] gives them. */
    if (R_SUCCEEDED( svcQueryMemory( &info, &page, (u64)(uintptr_t)&wine_nx_native_crash ) ) &&
        pc - info.addr < info.size)
        snprintf( where, sizeof(where), "wine-nx-runtime.elf+%#llx", pc - info.addr );
    else snprintf( where, sizeof(where), "%#llx", pc );
    if (teb)
    {
        tid = HandleToULong( ((const TEB *)teb)->ClientId.UniqueThread );
        snprintf( thread, sizeof(thread), "Windows thread %04x", tid );
    }
    else snprintf( thread, sizeof(thread), "a thread of the runtime or the graphics driver" );
    log_line( "[CRASH] native code failed at %s (status %08x, address %#llx) on %s; that thread is stopped",
              where, status, address, thread );
    /* Where the last refusal was: newlib's small heap and the slabs after it
     * (a request under 64 KB, or a realloc of newlib's block), or the aligned
     * storage. */
    /* Only the flag: the mark is written by the flusher or the crash watch
     * (runtime_low_memory_check). */
    if (low == STALL_CRASH_MEMORY_OUT) __atomic_store_n( &runtime_low_memory_crash, 1, __ATOMIC_RELEASE );
    if (low == STALL_CRASH_MEMORY_OUT)
        log_line( "[CRASH] memory had probably run out: %u allocations refused (the last of %zu bytes, by %s), the "
                  "192 MB reserve given back %u times; at the last [MEMUSE] %u MB free, %u MB of it in one piece",
                  refused, refused_size, wine_nx_native_heap_refused_aligned() ? "the aligned storage" :
                  "the small heap and its slabs", given, free_mb, largest_mb );
    else if (low == STALL_CRASH_MEMORY_LOW)
        log_line( "[CRASH] memory was low but not out: no allocation refused, the reserve not given back; at the "
                  "last [MEMUSE] %u MB free, %u MB of it in one piece (a library's own limit, as DXVK's "
                  "dxvk.maxMemoryBudget, is not counted here)", free_mb, largest_mb );
    else if (measured)
        log_line( "[CRASH] memory looked sufficient: no allocation refused; at the last [MEMUSE] %u MB free, %u MB "
                  "of it in one piece", free_mb, largest_mb );
    {
        char pages[400];

        if (horizon_file_pages_crash_line( pages, sizeof(pages) )) log_line( "%s", pages );
        if (horizon_cmem_crash_line( pages, sizeof(pages) )) log_line( "%s", pages );
    }
    if (teb && wine_nx_guest_x86_here( teb, x86, sizeof(x86) ))
        log_line( "[CRASH] thread %04x's %s", tid, x86 );
    /* A worker of the shader prebuild, in the launcher: it ends in its parking
     * loop (wine_nx_crash_park) and the launcher restarts into the game. */
    if (&pipeline_prebuild_native_crash && pipeline_prebuild_native_crash())
    {
        log_line( "[CRASH] it was a worker of the shader prebuild: that pipeline goes to the black list and Autorun "
                  "starts again straight into the game" );
        return;
    }
    if (!main_module || wine_nx_quit_requested)
    {
        log_line( "[CRASH] no program is running; the thread stays stopped" );
        return;
    }
    /* The first crash ends the run; the others only say where they were. */
    if (__atomic_exchange_n( &crashed, 1, __ATOMIC_SEQ_CST )) return;
    stall_crash_note( runtime_crash_note, sizeof(runtime_crash_note),
                      runtime_program[0] ? path_basename( runtime_program ) : "The game", status, low, free_mb,
                      largest_mb );
    log_line( "[CRASH] the game is being closed: Autorun goes back to the launcher, which says why" );
    __atomic_store_n( &runtime_crash_pending, 1, __ATOMIC_RELEASE );
}

/* The crashed thread, from its parking loop in the exception handler, about
 * once a second. One of the program's own is counted among the threads a quit
 * waits for, and one that never arrives makes the quit give up: it stops with
 * them (wine_nx_quit_point) and ends when they do. Not the thread that started
 * the program, whose quit point would jump out of the handler to main, nor a
 * thread of the runtime's own, which the quit does not wait for. */
void wine_nx_crash_park( const void *teb )
{
    /* A prebuild worker ends here; nothing else of the runtime's is one. */
    if (!teb && &pipeline_prebuild_crash_park) pipeline_prebuild_crash_park();
    if (!teb || !wine_nx_quit_requested) return;
    if (log_main_thread_set && pthread_equal( pthread_self(), log_main_thread )) return;
    wine_nx_quit_point();
}

/* Writes out what the log and the card still hold, and ends the process. A
 * write to the card waits for the SD cache's lock, which a stopped thread may
 * hold for good: then nothing more is written. */
static void runtime_close_now( void )
{
    if (wine_nx_sd_cache_idle( 50 ) && log_lock_bounded())
    {
        if (log_file) fflush( log_file );
        if (game_log_file) fflush( game_log_file );
        pthread_mutex_unlock( &log_mutex );
        wine_nx_sd_cache_flush();
    }
    svcExitProcess();
}

/* The note, straight to the card: fopen allocates under newlib's heap lock and
 * goes through the SD cache. At Mewgenics's crash the heap refused even small
 * allocations and the note was not left. */
static int card_write_direct( const char *path, const char *text, char *translated, char *line, size_t size )
{
    FsFileSystem *device;
    FsFile file;
    size_t len;
    Result rc;

    len = (size_t)snprintf( line, size, "%s\n", text );
    if (len >= size) len = size - 1;
    if (fsdevTranslatePath( path, &device, translated )) return 0;
    fsFsDeleteFile( device, translated );
    if (R_FAILED( fsFsCreateFile( device, translated, len, 0 ) )) return 0;
    if (R_FAILED( fsFsOpenFile( device, translated, FsOpenMode_Write, &file ) )) return 0;
    rc = fsFileWrite( &file, 0, line, len, FsWriteOption_Flush );
    fsFileClose( &file );
    return R_SUCCEEDED( rc );
}

static int crash_note_write( const char *path, const char *text )
{
    static char translated[FS_MAX_PATH], line[sizeof(runtime_crash_note) + 1];

    return card_write_direct( path, text, translated, line, sizeof(line) );
}

/* The mark of a run whose memory ran out (low_memory.h), once, from the log
 * flusher every tick, from its end, and from the crash watch before the
 * note: never from the fault handler that sees the crash, which only sets
 * runtime_low_memory_crash, nor under a lock. Straight to the card as the
 * note is: by then the heap refuses even small allocations, and the SD
 * cache's lock may be held by a thread that stopped. Three tries, then a
 * line and no more. */
/* All of the program's Vulkan memory now, in MB (win32u vulkan.c). */
static unsigned int runtime_vulkan_mb( void )
{
    extern unsigned long long wine_nx_vulkan_total_bytes( unsigned long long *in_program ) __attribute__((weak));

    return wine_nx_vulkan_total_bytes ? (unsigned int)(wine_nx_vulkan_total_bytes( NULL ) >> 20) : 0;
}

/* One sample of it, from the log flusher every 10 s, for the last minute's
 * lowest (runtime_low_memory_check). */
static void runtime_low_memory_sample( void )
{
    unsigned int at = __atomic_fetch_add( &runtime_low_memory_vulkan_count, 1, __ATOMIC_RELAXED );

    __atomic_store_n( &runtime_low_memory_vulkan[at % LOW_MEMORY_VULKAN_SAMPLES], runtime_vulkan_mb(),
                      __ATOMIC_RELAXED );
}

static void runtime_low_memory_check( void )
{
    static char translated[FS_MAX_PATH], line[400];
    static const char *const graphics_why[] = {
        "small and steady", "a quarter of the memory or more",
        "grown fast in the last minute", "low-memory=always in the game's settings" };
    unsigned int lines, heap, given, samples[LOW_MEMORY_VULKAN_SAMPLES], count, vulkan, lowest, i;
    size_t last;
    int crash, graphics, expected = 0;
    char text[380];

    if (!runtime_low_memory || !runtime_low_memory_mark[0] ||
        __atomic_load_n( &runtime_low_memory_written, __ATOMIC_ACQUIRE )) return;
    lines = __atomic_load_n( &runtime_memory_refusals, __ATOMIC_RELAXED );
    heap = wine_nx_native_heap_refusals( &last );
    given = wine_nx_native_ballast_given();
    crash = __atomic_load_n( &runtime_low_memory_crash, __ATOMIC_ACQUIRE );
    if (!low_memory_ran_out( lines, heap, given, crash )) return;
    /* Whether the graphics are a notable part of it: if not, no mark yet,
     * said once, and looked at again while the run lasts. */
    count = __atomic_load_n( &runtime_low_memory_vulkan_count, __ATOMIC_RELAXED );
    if (count > LOW_MEMORY_VULKAN_SAMPLES) count = LOW_MEMORY_VULKAN_SAMPLES;
    for (i = 0; i < count; i++) samples[i] = __atomic_load_n( &runtime_low_memory_vulkan[i], __ATOMIC_RELAXED );
    vulkan = runtime_vulkan_mb();
    lowest = low_memory_vulkan_lowest( samples, count, vulkan );
    graphics = low_memory_graphics( vulkan, lowest, runtime_low_memory_always );
    if (graphics == LOW_MEMORY_GRAPHICS_SMALL)
    {
        if (!__atomic_exchange_n( &runtime_low_memory_small_said, 1, __ATOMIC_ACQ_REL ))
            log_line( "[LOWMEM] memory ran out (%u refusal line(s), %u heap allocation(s) refused, the reserve given "
                      "back %u time(s)), but Vulkan holds %u MB, %u more than its lowest of the last minute: the "
                      "program's own memory filled it, which DXVK " LOW_MEMORY_DXVK_VERSION " with smaller textures "
                      "does not make smaller -- no mark (it needs %u MB or %u more in a minute; looked at again "
                      "while the run lasts; low-memory=always in the game's settings marks it anyway)", lines, heap,
                      given, vulkan, vulkan - lowest, LOW_MEMORY_VULKAN_MB, LOW_MEMORY_VULKAN_GROWTH_MB );
        return;
    }
    /* The flusher and the crash watch may both get here. */
    if (!__atomic_compare_exchange_n( &runtime_low_memory_written, &expected, 1, 0, __ATOMIC_ACQ_REL,
                                      __ATOMIC_ACQUIRE )) return;
    low_memory_mark_text( text, sizeof(text), lines, heap, given, crash, runtime_low_memory_dxvk_on );
    if (card_write_direct( runtime_low_memory_mark, text, translated, line, sizeof(line) ))
    {
        log_line( "[LOWMEM] %s: %s; the next run on DXVK (Direct3D 8 to 11) takes DXVK " LOW_MEMORY_DXVK_VERSION
                  " with smaller textures%s; Vulkan holds %u MB, %u more than its lowest of the last minute (%s); "
                  "low-memory=0 in the game's settings or " LOW_MEMORY_OFF_FILE " turns it off",
                  runtime_low_memory_mark, text, runtime_low_memory_dxvk_on ? " again, and this run had it already" : "",
                  vulkan, vulkan - lowest, graphics_why[graphics] );
        return;
    }
    if (++runtime_low_memory_tries < 3)
    {
        __atomic_store_n( &runtime_low_memory_written, 0, __ATOMIC_RELEASE );
        return;
    }
    __atomic_store_n( &runtime_low_memory_written, 2, __ATOMIC_RELEASE );
    log_line( "[LOWMEM] memory ran out (%s), but %s could not be written: the next run starts as this one did",
              text, runtime_low_memory_mark );
}

/* From the crash watch, every `step` seconds. */
static void runtime_crash_watch( unsigned int step )
{
    switch (stall_crash_step( &runtime_crash, step, __atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ),
                              __atomic_load_n( (int *)&wine_nx_quit_requested, __ATOMIC_SEQ_CST ),
                              __atomic_load_n( (int *)&quit_go, __ATOMIC_SEQ_CST ) ))
    {
    case STALL_CRASH_WAIT:
        return;
    case STALL_CRASH_ASK_QUIT:
        runtime_low_memory_check();
        if (!crash_note_write( LAUNCH_NOTE, runtime_crash_note ))
            log_line( "[FAIL] could not leave a note for the launcher" );
        wine_nx_request_quit( "a crash in native code" );
        return;
    case STALL_CRASH_CLOSE:
        log_line( "[EXIT] the program did not get back to the launcher after the crash; closing the process "
                  "(the launcher shows why at the next start)" );
        runtime_close_now();
        return;
    }
}

/* The crash watch: a look every second, from the start of the runtime to its
 * end, and nothing else. */
static volatile int crash_watch_quit;
static int crash_watch_running;
static Thread crash_watch_thread;

static void crash_watch( void *arg )
{
    extern __thread unsigned int wine_nx_file_pages_io;
    unsigned int slices = 0;

    (void)arg;
    wine_nx_thread_name_self( "crash-watch" );
    /* Its requests carry nothing of the program's: the IPC wrappers
     * (file_pages_native.c) need not look at them under mapping_mutex. */
    wine_nx_file_pages_io = 1;
    while (!__atomic_load_n( &crash_watch_quit, __ATOMIC_RELAXED ))
    {
        svcSleepThread( 100000000LL );
        if (++slices % 10 == 0) runtime_crash_watch( 1 );
    }
}

static void start_crash_watch( void )
{
    /* With the stall watch: above the program's threads. */
    if (R_FAILED( threadCreate( &crash_watch_thread, crash_watch, NULL, NULL, 0x8000, 0x38, -2 ) ))
        log_line( "[FAIL] no crash watch: a crash would leave the program on a still screen" );
    else if (R_FAILED( threadStart( &crash_watch_thread ) )) threadClose( &crash_watch_thread );
    else crash_watch_running = 1;
}

/* Its stack is heap lent to it, as the stall watch's. */
static void stop_crash_watch( void )
{
    if (!crash_watch_running) return;
    crash_watch_running = 0;
    __atomic_store_n( &crash_watch_quit, 1, __ATOMIC_RELAXED );
    if (R_SUCCEEDED( waitSingle( waiterForThread( &crash_watch_thread ), 3000000000ULL ) ))
        threadClose( &crash_watch_thread );
    else log_line( "[EXIT] the crash watch did not end; its stack stays lent out" );
}

/* Every thread the program left has to end before the loader takes over. Waits
 * for them, closes what the runtime opened, and asks the loader for this
 * program again, with no arguments, which is what opens the launcher. */
/***********************************************************************
 * Thread-local pages
 *
 * The kernel keeps each thread's local storage in a page it maps itself, eight
 * threads to a page, and places a new page at random in the code region when a
 * new thread finds no free slot. The program's memory is reserved in this
 * process's bookkeeping only, so to the kernel it is free, and on a 32-bit
 * address space the random search often lands in it: The Sims 2 had a page put
 * in the middle of 4 MB it had reserved, could not commit the 4 MB, and wrote
 * through them anyway. An empty page is given back and a new thread takes a
 * slot in an existing page first, so once the program's image is mapped
 * placeholder threads fill every slot the process can have, one per page stays
 * behind to keep its page, and those pages are taken out of the program's
 * reservations. Threads made later take slots in pages already out of its way.
 * When no page landed below 4 GB and the program is 64-bit, those kept threads
 * hold nothing it needs, only a dozen of its 96 thread slots, so they go: new
 * pages are put at random and a reservation hit is redone (svcCreateThread's
 * wrapper in horizon.c). A 32-bit program keeps them -- every free gap below
 * 4 GB is its address space, and a page put there later would take it.
 */
#define TLS_PLACEHOLDERS_MAX 96   /* Horizon's thread limit for an application */

static Thread tls_threads[TLS_PLACEHOLDERS_MAX];
static unsigned long long tls_page[TLS_PLACEHOLDERS_MAX];
static unsigned char tls_keep[TLS_PLACEHOLDERS_MAX];
static unsigned int tls_count;
/* What the placeholders wait on: a word, 0 until they may go on. They waited
 * on libnx UEvents, which keep a node in a list on each waiter's stack, all 96
 * on one: now and then one that left as soon as it was told took a write
 * fault in libnx's _waiterNodeRemove at the stack of one that had ended, and
 * the main thread, waiting for it to end, waited for good -- a game with no
 * first frame. svcWaitForAddress keeps nothing of the waiter in memory. */
static s32 tls_trimmed, tls_released;

static void tls_wait_word( s32 *word )
{
    while (!__atomic_load_n( word, __ATOMIC_ACQUIRE ))
        svcWaitForAddress( word, ArbitrationType_WaitIfEqual, 0, -1 );
}

/* Lets every waiter go: a count of -1 wakes them all. */
static void tls_wake_word( s32 *word )
{
    __atomic_store_n( word, 1, __ATOMIC_RELEASE );
    svcSignalToAddress( word, SignalType_Signal, 0, -1 );
}

static void tls_placeholder( void *arg )
{
    unsigned int index = (unsigned int)(uintptr_t)arg;

    __atomic_store_n( &tls_page[index], (unsigned long long)(uintptr_t)armGetTls() & ~0xfffull,
                      __ATOMIC_RELEASE );
    tls_wait_word( &tls_trimmed );
    if (!__atomic_load_n( &tls_keep[index], __ATOMIC_ACQUIRE )) return;
    tls_wait_word( &tls_released );
}

static void release_thread_local_pages( void );

static void hold_thread_local_pages( int program_64bit )
{
    extern unsigned int horizon_drop_thread_local_pages( unsigned int *found );
    unsigned int i, j, kept = 0, found = 0, dropped;
    Result rc = 0;

    __atomic_store_n( &tls_trimmed, 0, __ATOMIC_RELAXED );
    __atomic_store_n( &tls_released, 0, __ATOMIC_RELAXED );
    for (i = 0; i < TLS_PLACEHOLDERS_MAX; i++)
    {
        /* 0x3b, the lowest priority an application may give a thread on cores
         * 0 to 2 -- 0x3f is core 3's, and build 238 was refused all 96. All
         * they do is wait. Their stacks are libnx's, mapped where it keeps
         * stacks, clear of the program's memory. */
        if (R_FAILED( rc = threadCreate( &tls_threads[i], tls_placeholder, (void *)(uintptr_t)i, NULL, 0x2000, 0x3b, -2 ) ))
            break;
        if (R_FAILED( threadStart( &tls_threads[i] ) ))
        {
            threadClose( &tls_threads[i] );
            break;
        }
        while (!__atomic_load_n( &tls_page[i], __ATOMIC_ACQUIRE )) svcSleepThread( 100000 );
    }
    tls_count = i;
    for (i = 0; i < tls_count; i++)
    {
        for (j = 0; j < i; j++)
            if (tls_keep[j] && tls_page[j] == tls_page[i]) break;
        if (j == i)
        {
            tls_keep[i] = 1;
            kept++;
        }
    }
    tls_wake_word( &tls_trimmed );
    for (i = 0; i < tls_count; i++)
    {
        if (tls_keep[i]) continue;
        threadWaitForExit( &tls_threads[i] );
        threadClose( &tls_threads[i] );
    }
    dropped = horizon_drop_thread_local_pages( &found );
    log_line( "[TLS] %u placeholder threads (the next refused: rc=%#x), %u kept to hold a thread-local page "
              "each; of %u such pages below 4 GB, %u were inside the program's reserved memory and were taken "
              "out of it", tls_count, rc, kept, found, dropped );
    if (!found && program_64bit && kept)
    {
        release_thread_local_pages();
        log_line( "[TLS] 64-bit program, no page below 4 GB: the %u kept placeholder threads released", kept );
    }
}

/* Before the loader takes the process back: the placeholders' stacks are on
 * the heap it resets. */
static void release_thread_local_pages( void )
{
    unsigned int i;

    if (!tls_count) return;
    tls_wake_word( &tls_released );
    for (i = 0; i < tls_count; i++)
    {
        if (!tls_keep[i]) continue;
        threadWaitForExit( &tls_threads[i] );
        threadClose( &tls_threads[i] );
    }
    tls_count = 0;
}

/* Autorun's components setup (tools/autorun_setup.c): what wineboot registers
 * on a computer -- DirectShow, DirectX Media Objects, the MP3 decoder -- run
 * once before the first program on a card, and again when a build raises the
 * version. The mark is kept with the registry it wrote to, so a card whose
 * registry was reset runs it again. */
#define COMPONENTS_VERSION 1
#define COMPONENTS_SETUP   WINE_NX_RUNTIME_WINDOWS "/autorun-setup.exe"
#define COMPONENTS_DONE    WINE_NX_RUNTIME_ROOT "/registry/components-1.done"
static int runtime_components_run;

/* Games whose own setup (tools/*_setup.c, shipped under drive_c) writes what
 * their installer would have: run once before the game, for the folder the
 * game is in now -- a game moved elsewhere has it run again, since the paths it
 * wrote changed with it. As with the components setup, the setup takes the
 * game's place and the game waits in run-next.txt; the setup is told the
 * game's folder in WINE_NX_GAME_FOLDER. A new game is a new row here (and its
 * setup in tools/ and package-autorun.py); docs/ARCHITECTURE.md has the rest. */
static const struct runtime_game_setup
{
    const char *id;
    const char *exe;      /* the program started, any case */
    const char *beside;   /* a file or folder beside it ("../" is the folder above) that makes it the game */
    const char *setup;    /* under drive_c */
    unsigned int version; /* raised when the setup writes something new */
} runtime_game_setups[] =
{
    { "war3",  "war3.exe",          "Game.dll",  "WarCraft III Setup/war3-setup.exe", 1 },
    { "war3",  "Frozen Throne.exe", "Game.dll",  "WarCraft III Setup/war3-setup.exe", 1 },
    { "gh3",   "GH3.exe",           "AWL.dll",   "Guitar Hero III/gh3-setup.exe",     1 },
    { "sims2", "Sims2EP9.exe",      "../TSData", "The Sims 2 Setup/sims2-setup.exe",  1 },
};
static int runtime_game_setup_run;
static char runtime_game_setup_done[192];

/* The exit code the program gave NtTerminateProcess (dlls/ntdll/unix/process.c);
 * ~0 while it has not ended by itself. */
unsigned int wine_nx_program_exit_code = ~0u;

/* The release the game will start with, worked out before the start as
 * runtime_create_process_params will (and the recorder names its file after,
 * pipeline_tag.h): the program's settings, its own Direct3D choice, the D3D12
 * mark, the DXVK a profile or the low-memory mark puts over the game's
 * choice (low_memory_dxvk_over, with what the DXVK block reads then: the
 * Direct3D of before the game's own choice, game-fix, low-memory and
 * no-low-memory.txt), a build of ours that is gone and what stands in for it
 * (dxvk_own_build_stand_in), and the DXVK and VKD3D those resolve to on the
 * card. Empty: Wine's Direct3D, or no DXVK on the card -- nothing is
 * recorded then. */
static void runtime_prebuild_predict_tag( const char *target, char *tag, size_t size )
{
    const struct game_profile *profile = game_profile_find( target );
    struct launcher_settings settings;
    struct launcher_kv kv;
    struct dxvk_version dxvk = {0}, vkd3d = {0};
    char settings_path[520], mark_path[1024], reason[8], value[8];
    enum dxvk_source source = DXVK_SOURCE_OFFICIAL;
    char dxvk_version[sizeof(runtime_dxvk_version)] = "", vkd3d_version[sizeof(runtime_vkd3d_version)] = "";
    int d3d = LAUNCHER_D3D_DXVK, d3d_block, api, mark_on = 1, game_fix = 1, low = 1, low_marked = 0;
    const char *slash = strrchr( target, '/' );
    USHORT machine;

    tag[0] = 0;
    if (runtime_target_machine( target, &machine )) return;
    settings_path[0] = 0;
    if (target[1] != ':' &&
        launcher_program_settings_path( RUNTIME_DIR, target, settings_path, sizeof(settings_path) ) &&
        launcher_kv_load( &kv, settings_path ))
    {
        launcher_settings_read( &kv, &settings );
        d3d = settings.d3d;
        source = settings.dxvk_source;
        memcpy( dxvk_version, settings.dxvk_version, sizeof(dxvk_version) );
        memcpy( vkd3d_version, settings.vkd3d_version, sizeof(vkd3d_version) );
        if (launcher_kv_get( &kv, D3D12_MARK_SETTING, value, sizeof(value) ) && !d3d12_mark_setting( value ))
            mark_on = 0;
        /* runtime_low_memory_prepare and the settings' reader */
        if (launcher_kv_get( &kv, "game-fix", value, sizeof(value) ))
            game_fix = strcmp( value, "0" ) && strcasecmp( value, "off" );
        if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, value, sizeof(value) ) && !low_memory_setting( value )) low = 0;
        low_marked = low_memory_mark_path( settings_path, mark_path, sizeof(mark_path) ) &&
                     low_memory_mark_read( mark_path, reason, sizeof(reason) );
    }
    else settings_path[0] = 0;
    if (slash)
    {
        char off[1024];
        int length = snprintf( off, sizeof(off), "%.*s" LOW_MEMORY_OFF_FILE, (int)(slash + 1 - target), target );

        if (length > 0 && (size_t)length < sizeof(off) && !access( off, F_OK )) low = 0;
    }
    api = game_settings_d3d_api( WINE_ROOT, target, machine );
    if (api < 0) return;
    d3d_block = d3d;   /* the DXVK block's runtime_d3d: the settings', then the D3D12 mark's */
    if (api) d3d = api == 11 ? LAUNCHER_D3D_DXVK : LAUNCHER_D3D_DXVK_VKD3D;
    else if (settings_path[0])
    {
        /* runtime_d3d12_mark_take */
        char off[1024];
        int length = slash ? snprintf( off, sizeof(off), "%.*s" D3D12_MARK_OFF_FILE, (int)(slash + 1 - target), target )
                           : -1;

        if (length > 0 && (size_t)length < sizeof(off) && !access( off, F_OK )) mark_on = 0;
        d3d12_mark_path( settings_path, mark_path, sizeof(mark_path) );
        if (d3d12_mark_step( mark_path[0] && d3d12_mark_read( mark_path, reason, sizeof(reason) ), mark_on,
                             d3d == LAUNCHER_D3D_DXVK ) == D3D12_MARK_GO)
        {
            d3d = d3d_block = LAUNCHER_D3D_DXVK_VKD3D;
            if (source == DXVK_SOURCE_SAREK ||
                (dxvk_version[0] && !launcher_dxvk_vkd3d_compatible( source, dxvk_version )))
            {
                source = DXVK_SOURCE_OFFICIAL;
                dxvk_version[0] = 0;
            }
        }
    }
    if (d3d == LAUNCHER_D3D_WINE) return;
    /* runtime_profile_dxvk, runtime_low_memory_dxvk, runtime_dxvk_stand_in */
    switch (low_memory_dxvk_over( d3d_block != LAUNCHER_D3D_DXVK, game_fix,
                                  profile && profile->dxvk_version &&
                                  dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine,
                                                          profile->dxvk_version ),
                                  low_marked, low, machine,
                                  low_marked && dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine,
                                                                        LOW_MEMORY_DXVK_VERSION ) ))
    {
    case LOW_MEMORY_OVER_PROFILE:
        source = DXVK_SOURCE_OFFICIAL;
        snprintf( dxvk_version, sizeof(dxvk_version), "%s", profile->dxvk_version );
        break;
    case LOW_MEMORY_OVER_MARK:
        source = DXVK_SOURCE_OFFICIAL;
        snprintf( dxvk_version, sizeof(dxvk_version), "%s", LOW_MEMORY_DXVK_VERSION );
        break;
    }
    dxvk_own_build_stand_in( &source, RUNTIME_DIR, machine, dxvk_version );
    dxvk_resolve_version( source, RUNTIME_DIR, machine, dxvk_version, &dxvk );
    if (!dxvk.installed) return;
    if (d3d == LAUNCHER_D3D_DXVK_VKD3D) vkd3d_resolve_version( RUNTIME_DIR, machine, vkd3d_version, &vkd3d );
    if (!pipeline_tag_make( tag, size, d3d == LAUNCHER_D3D_DXVK_VKD3D && vkd3d.installed,
                            runtime_dxvk_source_name( source ), dxvk.version, vkd3d.version ))
        tag[0] = 0;
}

/* Which record file to build: the predicted release's when the game has one;
 * when the release it will start with is known and has none, nothing -- the
 * records of another DXVK or VKD3D are pipelines this start never asks for,
 * built for minutes into Mesa's cache (it built the last start's then,
 * a review); when it is not known, the last start's, else the newest
 * (pipeline_prebuild_run). NULL: no prebuild. */
static const char *runtime_prebuild_tag( const char *target, const char *game, char *tag, size_t size )
{
    char file[NXP_TAG_MAX], path[1024], last[NXP_TAG_MAX];
    int known_last;

    runtime_prebuild_predict_tag( target, tag, size );
    known_last = runtime_prebuild_tag_path( path, sizeof(path), game ) &&
                 read_first_line( path, last, sizeof(last) ) && last[0];
    if (tag[0])
    {
        nxp_tag_file( file, tag );
        snprintf( path, sizeof(path), "%s/%s/%s" NXP_FILE_SUFFIX, NXP_PIPELINES_DIR, game, file );
        if (!access( path, F_OK )) return "the game's settings";
        if (known_last && strcmp( tag, last ))
            log_line( "[PREBUILD] %s: nothing recorded yet with %s, which the settings choose; the records of the "
                      "last start are %s's, which this start does not use: no prebuild", game, tag, last );
        else
            log_line( "[PREBUILD] %s: nothing recorded yet with %s, which the settings choose: no prebuild", game, tag );
        return NULL;
    }
    if (known_last)
    {
        snprintf( tag, size, "%s", last );
        return "the last start";
    }
    tag[0] = 0;
    return "the newest record file";
}

/* The shader prebuild for the program the launcher picked, on its screen
 * (launcher.c): the game's records by nxp_game_dir of the path the launcher
 * gives -- the first program of the chain, whose settings apply and whose
 * name the recorder takes (runtime_chain_owner_or); the record file of the
 * release it will start with (runtime_prebuild_tag). [MEMUSE] and the lent
 * regions after it, when there was anything to look at. */
static void runtime_prebuild( const char *target,
                              int (*progress)( void *user, unsigned done, unsigned total, unsigned eta_s,
                                               const char *what ), void *user )
{
    struct nxp_prebuild_ui ui = { user, progress };
    struct nxp_prebuild_result result;
    char game[NXP_GAME_MAX], tag[NXP_TAG_MAX], dir[640];
    const char *from;
    int ret;

    if (!&pipeline_prebuild_run || !target || !target[0]) return;
    nxp_game_dir( game, target );
    snprintf( dir, sizeof(dir), "%s/%s", NXP_PIPELINES_DIR, game );
    if (access( dir, F_OK ))   /* nothing recorded for it: its clean exit marks all it records */
    {
        if (&pipeline_prebuild_note_start) pipeline_prebuild_note_start( game );
        return;
    }
    if (!(from = runtime_prebuild_tag( target, game, tag, sizeof(tag) )))
    {
        if (&pipeline_prebuild_note_start) pipeline_prebuild_note_start( game );
        return;
    }
    if (tag[0]) log_line( "[PREBUILD] %s: tag %s, by %s", game, tag, from );
    runtime_report_memory( NULL, NULL );
    log_lent_memory( "the launcher, before the shader prebuild" );
    ret = pipeline_prebuild_run( &ui, game, tag[0] ? tag : NULL, &result );
    if (result.records)
    {
        runtime_report_memory( NULL, NULL );
        log_lent_memory( "the shader prebuild" );
    }
    if (ret == PREBUILD_RESTART)
        runtime_prebuild_restart = &pipeline_prebuild_threads_ended && pipeline_prebuild_threads_ended() ? 1 : 2;
}

/* A prebuild worker crashed or hangs in the driver, whose locks are then in
 * doubt: the game waits in run-next.txt and Autorun starts again, which takes
 * it from there without the launcher and so without a prebuild
 * too). The prebuild left its Vulkan device as it was; Mesa's workers end and
 * the driver is taken apart as when a program ends (return_to_launcher), each
 * on a thread of its own with a time limit. A worker still in the driver, a
 * step that did not finish or a page still lent, and the loader must not have
 * the process: it is closed, and the next start of Autorun starts the game. */
static int runtime_prebuild_restart_game( const char *target )
{
    static char translated[FS_MAX_PATH], line[600];
    const char *name = strrchr( target, '/' );
    int mine = 0;

    name = name ? name + 1 : target;
    /* Past the SD cache: the process may be closed next. */
    if (!card_write_direct( WINE_NX_RUNTIME_ROOT "/run-next.txt", target, translated, line, sizeof(line) ))
        log_line( "[PREBUILD] could not write run-next.txt; the launcher opens again" );
    if (runtime_prebuild_restart == 2)
    {
        log_flushed( "[PREBUILD] a worker is still in the graphics driver: Autorun closes; started again, it "
                     "starts %s", name );
        runtime_close_now();
    }
    log_flushed( "[PREBUILD] Autorun starts again straight into %s", name );
    if (!run_closing_step( stop_mesa_workers, 5, "ending the graphics library's worker threads" ) ||
        !run_closing_step( release_lent_memory, 15, "giving the graphics driver's pages back" ))
    {
        log_flushed( "[PREBUILD] the graphics driver did not let go: Autorun closes; started again, it starts %s",
                     name );
        runtime_close_now();
    }
    clear_heap_attributes();
    memory_left_behind_ex( 1, &mine );
    if (mine || !envHasNextLoad() || !own_nro[0] || R_FAILED( envSetNextLoad( own_nro, own_nro ) ))
    {
        log_flushed( "[PREBUILD] %s: Autorun closes; started again, it starts %s",
                     mine ? "pages are still lent out" : "Autorun cannot start again by itself now", name );
        runtime_close_now();
    }
    leave_cleanly();
    return 0;
}

/* The program ended by itself, and Mesa's disk$ queue was written out before
 * its workers ended (mesa_cache_queue.c; without that count nothing is
 * known and nothing is marked): every pipeline of the record file is in
 * Mesa's cache, so the next start needs no probe (level 2).
 * The game and the release are those the recorder wrote under (nx_pipeline.h).
 * An end by an unhandled exception is none (pipeline_prebuild_exit_by_exception):
 * it once removed the journal and let prebuilds start again. */
static void runtime_prebuild_clean_exit( void )
{
    extern unsigned int wine_nx_mesa_cache_queued( void ) __attribute__((weak));
    extern char wine_nx_pipeline_tag[NXP_TAG_MAX] __attribute__((weak));
    extern char wine_nx_pipeline_game[NXP_GAME_MAX] __attribute__((weak));
    const char *tag = wine_nx_pipeline_tag, *game = wine_nx_pipeline_game;

    if (!&pipeline_prebuild_mark_clean_exit || !tag || !game || !tag[0] || !game[0] ||
        __atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ))
        return;
    if (pipeline_prebuild_exit_by_exception( wine_nx_program_exit_code ))
    {
        log_line( "[PREBUILD] %s: the prebuild mark and its journal stay -- the game ended by exception 0x%08x, "
                  "not cleanly", game, wine_nx_program_exit_code );
        return;
    }
    if (!&wine_nx_mesa_cache_queued || wine_nx_mesa_cache_queued())
    {
        log_line( "[PREBUILD] %s: the prebuild mark stays -- Mesa's shader queue %s", game,
                  &wine_nx_mesa_cache_queued ? "was not written out" : "is not counted in this build" );
        return;
    }
    pipeline_prebuild_mark_clean_exit( game, tag );
}

/* The components setup takes the program's place when it has not run on this
 * card; the program goes to run-next.txt, which the runtime started again
 * afterwards picks up. Only when this runtime can start itself again, so the
 * program is not left waiting for the next time Autorun is opened. */
static void run_components_first( char *target, size_t size )
{
    const char *name = strrchr( target, '/' );

    if (!access( COMPONENTS_DONE, F_OK ) || access( COMPONENTS_SETUP, F_OK )) return;
    if (!strcasecmp( target, COMPONENTS_SETUP )) return;
    if (!envHasNextLoad() || !own_nro[0])
    {
        log_line( "[SETUP] Windows components not set up yet; this loader cannot start Autorun again, so "
                  "%s goes first", name ? name + 1 : target );
        return;
    }
    if (!write_line( WINE_NX_RUNTIME_ROOT "/run-next.txt", target ))
    {
        log_line( "[SETUP] could not write run-next.txt; the components setup waits for the next program" );
        return;
    }
    log_line( "[SETUP] first program on this card: setting up Windows components before %s",
              name ? name + 1 : target );
    snprintf( target, size, "%s", COMPONENTS_SETUP );
    runtime_components_run = 1;
}

/* The row of runtime_game_setups the program is, with the game's folder. */
static const struct runtime_game_setup *runtime_match_game_setup( const char *target, char *folder, size_t size )
{
    const char *name = path_basename( target );
    size_t len = name - target, i;
    char probe[800];
    struct stat st;

    if (len < 2 || len > size) return NULL;
    for (i = 0; i < ARRAY_SIZE(runtime_game_setups); i++)
    {
        const char *beside = runtime_game_setups[i].beside;
        char *slash;

        if (strcasecmp( name, runtime_game_setups[i].exe )) continue;
        memcpy( folder, target, len - 1 );
        folder[len - 1] = 0;
        snprintf( probe, sizeof(probe), "%s", folder );
        /* without "..", which the card's file system is not trusted to walk */
        if (!strncmp( beside, "../", 3 ))
        {
            if (!(slash = strrchr( probe, '/' ))) continue;
            *slash = 0;
            beside += 3;
        }
        snprintf( probe + strlen( probe ), sizeof(probe) - strlen( probe ), "/%s", beside );
        if (!stat( probe, &st )) return &runtime_game_setups[i];
    }
    return NULL;
}

/* A game in runtime_game_setups whose setup has not run for its folder: the
 * setup goes first, the game waits in run-next.txt. */
static void run_game_setup_first( char *target, size_t size )
{
    const struct runtime_game_setup *game;
    char folder[600], dos[600], setup[320];
    unsigned int hash = 2166136261u;
    const char *c;
    int length;

    if (!strcasecmp( target, COMPONENTS_SETUP )) return;
    if (!(game = runtime_match_game_setup( target, folder, sizeof(folder) ))) return;
    for (c = folder; *c; c++) hash = (hash ^ (unsigned char)tolower( (unsigned char)*c )) * 16777619u;
    snprintf( runtime_game_setup_done, sizeof(runtime_game_setup_done),
              WINE_NX_RUNTIME_ROOT "/registry/game-%s-%u-%08x.done", game->id, game->version, hash );
    if (!access( runtime_game_setup_done, F_OK )) return;
    snprintf( setup, sizeof(setup), LAUNCHER_DRIVE_C "/%s", game->setup );
    if (access( setup, F_OK ))
    {
        log_line( "[GAME] %s: its setup %s is not on the card; the game starts as it is", game->id, setup );
        return;
    }
    if (!envHasNextLoad() || !own_nro[0])
    {
        log_line( "[GAME] %s: this loader cannot start Autorun again; the game starts without its setup", game->id );
        return;
    }
    if (!target_to_dos_path( folder, dos, sizeof(dos) ) ||
        (length = snprintf( runtime_extra_environment, sizeof(runtime_extra_environment),
                            "WINE_NX_GAME_FOLDER=%s", dos )) <= 0 ||
        (size_t)length >= sizeof(runtime_extra_environment))
    {
        log_line( "[GAME] %s: the game's folder is too long to hand to its setup", game->id );
        return;
    }
    if (!write_line( WINE_NX_RUNTIME_ROOT "/run-next.txt", target ))
    {
        log_line( "[GAME] %s: could not write run-next.txt; the game starts without its setup", game->id );
        return;
    }
    runtime_extra_environment_size = length + 1;
    runtime_game_setup_run = 1;
    log_line( "[GAME] %s: running its setup for %s before the game", game->id, dos );
    snprintf( target, size, "%s", setup );
}

/* A program that asked for another and ended by itself with exit code 0,
 * drawing nothing of its own, is followed by that one
 * (wine_nx_note_child_program above). Only
 * when the runtime can start again now, and no other program waits in
 * run-next.txt (the components setup's or a game's setup's). */
static void runtime_chain_next( int still_lent )
{
    unsigned int code = wine_nx_program_exit_code, frames = runtime_chain_own_frames();
    char line[sizeof(chain_owner) + sizeof(chain_child) + sizeof(chain_child_args) + 16];
    const char *why = NULL;

    pthread_mutex_lock( &chain_mutex );
    /* Used up once the program has run; written again below for the next step. */
    if (chain_owner[0] && code != ~0u) remove( CHAIN_FILE );
    if (!chain_child[0]) why = "";
    else if (code == ~0u) why = "the program did not end by itself";
    else if (code) why = "the program did not end with exit code 0";
    else if (frames) why = "the program drew";
    else if (still_lent || !envHasNextLoad() || !own_nro[0]) why = "Autorun cannot start again by itself now";
    else if (!access( WINE_NX_RUNTIME_ROOT "/run-next.txt", F_OK )) why = "another program waits in run-next.txt";
    else if (access( chain_child, F_OK )) why = "it is not there";
    else
    {
        snprintf( line, sizeof(line), "%u\t%s\t%s\t%s", chain_depth + 1, runtime_chain_owner_or( chain_running ),
                  chain_child, chain_child_args );
        if (!write_line( CHAIN_FILE, line ) || !write_line( WINE_NX_RUNTIME_ROOT "/run-next.txt", chain_child ))
        {
            remove( CHAIN_FILE );
            why = "run-next.txt could not be written";
        }
    }
    pthread_mutex_unlock( &chain_mutex );
    if (!why)
        log_line( "[CHAIN] the program ended by itself (exit code 0x%x) without drawing; starting %s next, "
                  "step %u (launch-chain)", code, chain_child, chain_depth + 1 );
    else if (why[0])
        log_line( "[CHAIN] %s is not started: %s (exit code 0x%x, %u frames)", chain_child, why, code, frames );
}

static int return_to_launcher( void )
{
    int i, still_lent = 0;

    /* A close from HOME from here on leaves Mesa's queue to this way out. */
    wine_nx_home_flush_quitting();
    /* Only reached with the program's threads already gone. Both of these wait
     * for the thread they end: a thread of the runtime's own has no quit point
     * to stop at, and while it runs it holds the heap pages of its stack. */
    {
        /* dlls/win32u/winnx_drv.c: polls the sticks and presents the screen. */
        extern void wine_nx_input_thread_stop( void ) __attribute__((weak));

        if (&wine_nx_input_thread_stop) wine_nx_input_thread_stop();
    }
    /* A motor the program left running would go on in the menu. */
    wine_nx_xinput_vibration_stop();
    wine_nx_compositor_stop();
    wine_nx_profile_stop();
    {
        /* dlls/win32u/nx_pipeline_record.c: the pipelines recorded and not
         * written yet go to the card, its writer thread is joined (it holds
         * heap pages while it runs), and the run's [PIPEREC] line said. */
        extern void wine_nx_pipeline_record_finish( void ) __attribute__((weak));

        if (&wine_nx_pipeline_record_finish) wine_nx_pipeline_record_finish();
    }
#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_stop(void);
        wine_nx_usb_stop();
    }
#endif
    release_thread_local_pages();
    /* Mesa's worker threads outlive the program that made work for them;
     * their shader cache's queue is written out first. */
    write_out_mesa_cache();
    run_closing_step( stop_mesa_workers, 5, "ending the graphics library's worker threads" );
    /* What Mesa wrote is held in chunks up to 200 ms: on the card before the
     * mark that says it is there. */
    wine_nx_sd_cache_flush();
    runtime_prebuild_clean_exit();
    for (i = 0; i < 200 && wine_nx_threads_other(); i++) svcSleepThread( 10000000LL );
    /* A thread that has unregistered is not finished: it still runs its own
     * teardown, which touches memory that is about to be taken away. Its stack
     * is given back as it really ends, so wait for the lent regions to settle
     * before touching anything. */
    {
        int previous = -1, now, still = 0;

        for (i = 0; i < 60 && still < 3; i++)
        {
            svcSleepThread( 50000000LL );
            now = memory_left_behind( 0 );
            still = now == previous ? still + 1 : 0;
            previous = now;
        }
        log_line( "[QUIT] threads finished after %d ms, %d regions lent", i * 50, previous );
    }
    {
        /* Joining an ended thread is what gives its stack back to the heap. */
        int i, count = __atomic_load_n( &quit_joinable_count, __ATOMIC_SEQ_CST );
        int joined = 0;

        if (count > QUIT_JOIN_MAX) count = QUIT_JOIN_MAX;
        for (i = 0; i < count; i++)
            if (!pthread_join( quit_joinable[i], NULL )) joined++;
        log_line( "[QUIT] %d of %d ended threads joined, %d regions lent", joined, count,
                  memory_left_behind( 0 ) );
    }
    {
        /* dlls/win32u/font.c: the console's fonts are shared memory this process
         * keeps while it draws. The loader starts this program again in the same
         * process, so one left mapped is left for good. */
        extern void wine_nx_release_shared_fonts( void ) __attribute__((weak));

        if (&wine_nx_release_shared_fonts) wine_nx_release_shared_fonts();
    }
    {
        /* Translated code lives in kernel code memory over heap pages, which are
         * lent to it while the arena lives. Nothing runs guest code any more. */
        extern unsigned int wine_nx_box64_release_arenas( unsigned long long *bytes )
            __attribute__((weak));
        unsigned long long bytes = 0;

        if (&wine_nx_box64_release_arenas)
        {
            unsigned int closed = wine_nx_box64_release_arenas( &bytes );

            log_line( "[QUIT] %u code arenas given back, %lluMB, %d regions lent",
                      closed, bytes >> 20, memory_left_behind( 0 ) );
        }
    }
    {
        /* The thread that ends is joined by the next one to end, in Wine and in
         * the server both, so the last of each is still holding its stack. */
        extern unsigned int horizon_release_thread_stacks( void ) __attribute__((weak));

        if (&horizon_release_thread_stacks)
        {
            unsigned int joined = horizon_release_thread_stacks();

            log_line( "[QUIT] %u stacks of ended threads given back, %d regions lent",
                      joined, memory_left_behind( 0 ) );
        }
    }
#ifdef WINE_NX_FEX
    if (wine_nx_fex_active)
    {
        size_t retained = wine_nx_fex_jit_release();
        wine_nx_fex_exception_detach();
        log_line( "[FEX] code memory retained at exit: %zu bytes", retained );
    }
#endif
    /* After everything above has been written: a close from HOME until here
     * still writes out first. Its threads end before the pages are counted. */
    wine_nx_home_flush_stop( "the program ended" );
    socketExit();
    stop_log_flusher();
#ifdef WINE_NX_SWAP_POC
    if (game_swap_open)
    {
        horizon_swap_report();
        runtime_report_swap_io();
        if (runtime_profile) horizon_swap_native_profile();
        horizon_swap_configure( NULL );
    }
#endif
    {
        /* Wine's code mappings outlive its threads; the loader must not find them. */
        extern void horizon_release_code_mappings( unsigned int *released, unsigned int *failed )
            __attribute__((weak));
        unsigned int released = 0, failed = 0;

        if (&horizon_release_code_mappings)
        {
            horizon_release_code_mappings( &released, &failed );
            log_line( "[QUIT] %u code mappings given back, %u refused", released, failed );
        }
    }
    /* Name whatever is left: at this point there should be nothing but the
     * pages the loader itself lent out before this program started. */
    release_lent_memory();
    clear_heap_attributes();
#ifdef WINE_NX_SWAP_POC
    if (game_swap_open)
    {
        swap_file_close( &game_swap );
        __atomic_store_n( &game_swap_open, 0, __ATOMIC_RELEASE );
    }
#endif
    {
        int mine = 0, left = memory_left_behind_ex( 1, &mine );

        log_line( "[QUIT] %u threads and %d lent regions left, %d of them ours",
                  wine_nx_threads_other(), left, mine );
        /* The loader takes the process back by unmapping this program and
         * resetting the heap, and the kernel refuses both over a page that is
         * still lent: it gives up with InvalidCurrentMemory (0xd401) and the
         * console dies with a crash report. So a page of ours left over is
         * reason enough not to go that way, and the log says which. With
         * switch/wine/loader-anyway.txt the loader is handed the process as it
         * is, to find out what it will still take. */
        if (mine && !runtime_loader_anyway)
        {
            log_step( "pages are still lent out; the loader must not take the process back" );
            log_memory_map( "exit" );
            still_lent = 1;
        }
    }
    if (runtime_game_setup_run)
    {
        char done[64];

        /* Marked whatever it answered, as the components setup is: the log
         * says how it went, and the game is not held behind it every time. */
        snprintf( done, sizeof(done), "exit code 0x%x", wine_nx_program_exit_code );
        write_line( runtime_game_setup_done, done );
        log_line( wine_nx_program_exit_code ? "[GAME] its setup ran, but a step failed (%s)"
                                            : "[GAME] its setup ran (%s)", done );
    }
    if (runtime_components_run)
    {
        char done[64];

        /* Marked whatever it answered, so a step that cannot work does not
         * run before every program; the log and the mark say how it went. */
        snprintf( done, sizeof(done), "version %d, exit code 0x%x", COMPONENTS_VERSION, wine_nx_program_exit_code );
        write_line( COMPONENTS_DONE, done );
        log_line( wine_nx_program_exit_code ? "[SETUP] Windows components set up, but a step failed (%s)"
                                            : "[SETUP] Windows components set up (%s)", done );
    }
    runtime_chain_next( still_lent );
    /* A program waiting in run-next.txt (after the components setup) is started
     * by the runtime started again, whether or not the launcher would be. */
    if (!still_lent && (runtime_reopen_launcher || !access( WINE_NX_RUNTIME_ROOT "/run-next.txt", F_OK )) &&
        envHasNextLoad() && own_nro[0] && R_SUCCEEDED( envSetNextLoad( own_nro, own_nro ) ))
    {
        log_step( "starting this program again for the launcher" );
        return 0;
    }
    __nx_applet_exit_mode = 1;
    log_step( "closing this program; the console goes back to the menu" );
    return 0;
}

/* The host address-space width is fixed when Horizon creates the process. */
static int runtime_address_space_bits( void )
{
    u64 base = 0, size = 0, limit;

    if (R_FAILED( svcGetInfo( &base, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0 ) ) ||
        R_FAILED( svcGetInfo( &size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 ) ))
        return 0;
    limit = base + size;
    if (limit <= 0x100000000ull) return 32;
    if (limit <= 0x1000000000ull) return 36;
    return 39;
}

/* Which system memory the console booted from. Atmosphere answers through a
 * configuration item of its own; without it there is no way to tell, and the
 * caller says so rather than guessing. */
static int runtime_on_emummc( void )
{
    const SplConfigItem ExosphereEmummcType = (SplConfigItem)65007;
    u64 type = 0;
    int result = -1;

    if (R_SUCCEEDED( splInitialize() ))
    {
        if (R_SUCCEEDED( splGetConfig( ExosphereEmummcType, &type ) )) result = type != 0;
        splExit();
    }
    return result;
}

/* What the forwarder installer has to say, as it says it. */
static void log_line_plain( const char *line )
{
    log_line( "%s", line );
}

/* What the forwarder that starts this NRO with 39 or 32 bits is built from. */
static struct wine_nx_forwarder runtime_forwarder_request( int address_space_32bit )
{
    struct wine_nx_forwarder request =
    {
        .nro_path = RUNTIME_DIR "/wine-nx-runtime.nro",
        .args = NULL,
        .name = address_space_32bit ? "Autorun 32-bit" : "Autorun",
        .author = "ticoverse.com",
        .icon = address_space_32bit ? wine_nx_icon_32bit : wine_nx_icon_any,
        .icon_size = address_space_32bit ? wine_nx_icon_32bit_size : wine_nx_icon_any_size,
        .address_space_32bit = address_space_32bit,
    };

    return request;
}

/* Build the forwarder that starts this NRO with 39 or 32 bits, and install it. */
static unsigned int launcher_install_forwarder_space( int address_space_32bit, const char **step )
{
    struct wine_nx_forwarder request = runtime_forwarder_request( address_space_32bit );
    unsigned int rc;

    wine_nx_forwarder_report = log_line_plain;
    rc = wine_nx_forwarder_install( &request, step );
    log_line( "[LAUNCHER] %d-bit forwarder %016llx: rc=0x%x%s%s", address_space_32bit ? 32 : 39,
              wine_nx_forwarder_title_id_space( request.nro_path, NULL, address_space_32bit ), rc,
              rc && step && *step ? " at " : "", rc && step && *step ? *step : "" );
    return rc;
}

static unsigned int launcher_install_forwarder( const char **step )
{
    return launcher_install_forwarder_space( 0, step );
}

static unsigned int launcher_install_forwarder_32bit( const char **step )
{
    return launcher_install_forwarder_space( 1, step );
}

/* Whether the console has this application. */
static int launcher_title_installed( unsigned long long id )
{
    bool installed = false;

    if (!id || R_FAILED( nsInitialize() )) return 0;
    if (R_FAILED( nsIsAnyApplicationEntityInstalled( id, &installed ) )) installed = false;
    nsExit();
    return installed;
}

/* Asks the console to close this application and open that one. */
static int launcher_launch_title( unsigned long long id )
{
    Result rc = appletRequestLaunchApplication( id, NULL );

    if (R_FAILED( rc )) log_line( "[LAUNCHER] could not start %016llx: rc=0x%x", id, (unsigned)rc );
    else log_line( "[LAUNCHER] handing over to %016llx", id );
    return R_SUCCEEDED( rc );
}

/* Whether a program needs the low 4 GB: its Address space option, or its own
 * header when the option is Auto (launcher.c, program_needs_low). */
static int runtime_program_needs_low( const char *program )
{
    struct launcher_kv kv;
    struct launcher_settings settings;
    char path[512];

    if (program[1] != ':' && launcher_program_settings_path( RUNTIME_DIR, program, path, sizeof(path) ) &&
        launcher_kv_load( &kv, path ))
    {
        launcher_settings_read( &kv, &settings );
        if (settings.address_space >= 0) return settings.address_space != 0;
    }
    return launcher_program_address_space( program ) == LAUNCHER_ADDRESS_LOW;
}

/* Whether a program goes through the alias window: Auto with a fixed-low
 * header whose image a window holds (launcher.c, program_runs_in_window). */
static int runtime_program_window( const char *program )
{
    struct launcher_kv kv;
    struct launcher_settings settings;
    struct launcher_program_header header;
    char path[512];

    if (program[1] != ':' && launcher_program_settings_path( RUNTIME_DIR, program, path, sizeof(path) ) &&
        launcher_kv_load( &kv, path ))
    {
        launcher_settings_read( &kv, &settings );
        if (settings.address_space >= 0) return 0;
    }
    return launcher_program_header_read( program, &header ) == LAUNCHER_ADDRESS_LOW &&
           wine_nx_alias_window_size_for( header.image_end );
}

/* Leave the program in run-next.txt for Autorun 32-bit and ask the console for
 * it. Returns what the launcher shows meanwhile, or why it could not. */
static const char *runtime_hand_over_32bit( const char *program )
{
    unsigned long long id = wine_nx_forwarder_title_id_space( RUNTIME_DIR "/wine-nx-runtime.nro", NULL, 1 );

    log_line( "[LAUNCHER] %s needs the low 4 GB; handing it to Autorun 32-bit", program );
    if (!launcher_title_installed( id ))
        return "This game needs the low 4 GB. Install Autorun 32-bit in Settings > System.";
    if (!write_line( WINE_NX_RUNTIME_ROOT "/run-next.txt", program ))
        return "Could not write run-next.txt for Autorun 32-bit.";
    if (!launcher_launch_title( id ))
    {
        remove( WINE_NX_RUNTIME_ROOT "/run-next.txt" );
        return "The console refused to open Autorun 32-bit.";
    }
    return "Opening Autorun 32-bit...";
}

/* A 32-bit game in a process whose layout the kernel made poor for it: the
 * low addresses taken by one of its regions (Test Drive Unlimited had
 * 180 MB below 4 GB), or no room for the large window an image needs. The
 * kernel places its regions at random when it makes a process, so a new
 * process is a new draw: the game waits in run-next.txt (picked up first
 * thing, main) and the application starts again, at most
 * RUNTIME_LAYOUT_RETRIES times in a row. Returns only when it did not. */
#define RUNTIME_LAYOUT_RETRIES 3
#define RUNTIME_LAYOUT_RETRY_FILE WINE_NX_RUNTIME_ROOT "/layout-retries.txt"

static int runtime_layout_retries(void)
{
    char line[16];

    return read_first_line( RUNTIME_LAYOUT_RETRY_FILE, line, sizeof(line) ) ? atoi( line ) : 0;
}

static void runtime_restart_for_layout( const char *target, const char *why )
{
    int retries = runtime_layout_retries();
    char line[16];
    Result rc;

    if (retries >= RUNTIME_LAYOUT_RETRIES)
    {
        log_line( "[VA] bad layout for this 32-bit game: %s; still after %d new processes, so it starts here anyway",
                  why, retries );
        remove( RUNTIME_LAYOUT_RETRY_FILE );
        return;
    }
    if (appletGetAppletType() != AppletType_Application)
    {
        log_line( "[VA] bad layout for this 32-bit game: %s; not started as an application, so it starts here anyway",
                  why );
        return;
    }
    snprintf( line, sizeof(line), "%d", retries + 1 );
    if (!write_line( RUNTIME_LAYOUT_RETRY_FILE, line ) || !write_line( WINE_NX_RUNTIME_ROOT "/run-next.txt", target ))
    {
        log_line( "[VA] bad layout for this 32-bit game: %s; could not note it for a new process", why );
        return;
    }
    log_line( "[VA] bad layout for this 32-bit game: %s; starting Autorun again in a new process (%d of %d)",
              why, retries + 1, RUNTIME_LAYOUT_RETRIES );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
    rc = appletRestartProgram( NULL, 0 );
    /* On success the process ends in there. */
    log_line( "[VA] the console refused a new process: rc=0x%x; the game starts here", (unsigned)rc );
    remove( WINE_NX_RUNTIME_ROOT "/run-next.txt" );
    remove( RUNTIME_LAYOUT_RETRY_FILE );
}

static unsigned int launcher_install_game_forwarder( const struct wine_nx_forwarder *request, const char **step )
{
    bool installed = false;
    Result rc;
    *step = "reading " AUTORUN_NRO;
    if (access( AUTORUN_NRO, R_OK )) return MAKERESULT( Module_Libnx, LibnxError_NotFound );
    *step = "checking the Autorun forwarder";
    if (R_FAILED( rc = nsInitialize() )) return rc;
    rc = nsIsAnyApplicationEntityInstalled( AUTORUN_TITLE_ID, &installed );
    nsExit();
    if (R_FAILED( rc )) return rc;
    if (!installed && (rc = launcher_install_forwarder( step ))) return rc;
    wine_nx_forwarder_report = log_line_plain;
    return wine_nx_forwarder_install( request, step );
}

/* The forwarders on the HOME menu built before this release (forwarder.h):
 * every one once said video capture was automatic, and am took 96 MB of
 * the application pool for its recording buffer before Autorun started. The
 * launcher rebuilds them in place when it comes up (launcher_forwarder.c,
 * launcher_forwarder_update_all) -- the same request the buttons that made
 * them send, with a game shortcut's own name, author and icon read back from
 * the console. Game shortcuts first, Autorun 32-bit next, and the forwarder
 * this process may well be running from last. */
struct runtime_stale_forwarder
{
    unsigned long long id;
    unsigned int game_id;   /* 0 for Autorun and Autorun 32-bit */
    int address_space_32bit;
};
static struct runtime_stale_forwarder *runtime_stale_forwarders;
static int runtime_stale_forwarder_count;

static int runtime_forwarder_skipped( unsigned long long id );

/* 1 when the console has this forwarder and it is ours, built before. */
static int runtime_forwarder_stale( unsigned long long id, NacpStruct *nacp )
{
    if (runtime_forwarder_skipped( id )) return 0;
    if (wine_nx_forwarder_read_control( id, nacp, sizeof(*nacp), NULL, NULL )) return 0;
    return !wine_nx_forwarder_nacp_state( nacp, sizeof(*nacp), id );
}

#define RUNTIME_FORWARDER_RESTART_FILE WINE_NX_RUNTIME_ROOT "/forwarders-restarted.txt"
/* Forwarders the console would not let us rebuild, one title id per line: left
 * alone after that, so the launcher does not try and warn at every start. One
 * the user installs again is current and needs no rebuild anyway. */
#define RUNTIME_FORWARDER_SKIP_FILE WINE_NX_RUNTIME_ROOT "/forwarders-skip.txt"
static int runtime_forwarders_updated;

static int runtime_forwarder_skipped( unsigned long long id )
{
    char line[64], want[24];
    FILE *file = fopen( RUNTIME_FORWARDER_SKIP_FILE, "r" );
    int found = 0;

    if (!file) return 0;
    snprintf( want, sizeof(want), "%016llx", id );
    while (!found && fgets( line, sizeof(line), file )) found = !strncmp( line, want, 16 );
    fclose( file );
    return found;
}

static void runtime_forwarder_skip( unsigned long long id )
{
    FILE *file = fopen( RUNTIME_FORWARDER_SKIP_FILE, "a" );

    if (!file) return;
    fprintf( file, "%016llx\n", id );
    fclose( file );
}

/* 1 when this process was started from the forwarder with this id and the
 * kernel gave it less resource than that forwarder asks for now. */
static int runtime_forwarder_resource_short( unsigned long long id )
{
    u64 program = 0, resource = 0;

    if (R_FAILED( svcGetInfo( &program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) ) || program != id) return 0;
    if (R_FAILED( svcGetInfo( &resource, InfoType_SystemResourceSizeTotal, CUR_PROCESS_HANDLE, 0 ) )) return 0;
    if (resource >= wine_nx_forwarder_sys_resource( 0, 0 )) return 0;
    log_line( "[FORWARDER] %016llx: the kernel resource is %llu MB, this release asks for %u MB", id,
              (unsigned long long)resource >> 20, wine_nx_forwarder_sys_resource( 0, 0 ) >> 20 );
    /* Rebuilt already and started again, and still short: the console gives
     * this process another NPDM (an override on the card, say). Rebuilding
     * again at every start would change nothing; left alone from now on. */
    if (access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ) == 0)
    {
        log_line( "[FORWARDER] %016llx: still short after it was rebuilt and Autorun started again; not rebuilt "
                  "again (forwarders-skip.txt)", id );
        runtime_forwarder_skip( id );
        return 0;
    }
    return 1;
}

static int runtime_find_stale_forwarders( void )
{
    struct launcher_catalog *catalog = NULL;
    NacpStruct *nacp;
    int i, bits, count = 0;

    /* ns and ncm are an application's to use; the album the homebrew menu
     * runs in is left alone. */
    if (appletGetAppletType() != AppletType_Application) return 0;
    if (!(nacp = malloc( sizeof(*nacp) ))) return 0;
    if (!(runtime_stale_forwarders = calloc( LAUNCHER_MAX_ENTRIES + 2, sizeof(*runtime_stale_forwarders) )))
    {
        free( nacp );
        return 0;
    }
    /* Held open across the questions, rather than opened for each. */
    if (R_FAILED( nsInitialize() )) { free( nacp ); return 0; }
    if ((catalog = malloc( sizeof(*catalog) )) &&
        launcher_catalog_load( catalog, RUNTIME_DIR "/" LAUNCHER_CATALOG_FILE ) == LAUNCHER_CATALOG_OK)
        for (i = 0; i < catalog->count && count < LAUNCHER_MAX_ENTRIES; i++)
        {
            unsigned long long id = wine_nx_forwarder_game_title_id( catalog->entries[i].id );

            if (catalog->entries[i].id && runtime_forwarder_stale( id, nacp ))
                runtime_stale_forwarders[count++] = (struct runtime_stale_forwarder){ id, catalog->entries[i].id, 0 };
        }
    free( catalog );
    for (bits = 32; bits <= 39; bits += 7)
    {
        unsigned long long id = wine_nx_forwarder_title_id_space( RUNTIME_DIR "/wine-nx-runtime.nro", NULL, bits == 32 );

        if (runtime_forwarder_stale( id, nacp ))
            runtime_stale_forwarders[count++] = (struct runtime_stale_forwarder){ id, 0, bits == 32 };
        /* Running from an older Autorun build: its NPDM gave the kernel
         * 16 MB of resource, not the 48 it asks for now (forwarder.c,
         * wine_nx_forwarder_sys_resource). Only this process can tell, and only
         * of the forwarder it was started from: rebuilt as the video capture
         * ones are, and started again with the new NPDM. */
        else if (bits == 39 && !runtime_forwarder_skipped( id ) && runtime_forwarder_resource_short( id ))
            runtime_stale_forwarders[count++] = (struct runtime_stale_forwarder){ id, 0, 0 };
    }
    nsExit();
    free( nacp );
    for (i = 0; i < count; i++)
        log_line( "[FORWARDER] %016llx (%s) was built before this release (video capture on, or a 16 MB kernel "
                  "resource); the launcher updates it",
                  runtime_stale_forwarders[i].id, runtime_stale_forwarders[i].game_id ? "game shortcut" :
                  runtime_stale_forwarders[i].address_space_32bit ? "Autorun 32-bit" : "Autorun" );
    /* All up to date: the next rebuild may start Autorun again once more. */
    if (!count) remove( RUNTIME_FORWARDER_RESTART_FILE );
    return runtime_stale_forwarder_count = count;
}

/* After the forwarders are rebuilt, a new process of Autorun, which the console
 * gives the memory of the new NACP (the same appletRestartProgram the layout
 * retries use). A note on the card makes it once: should the forwarders still
 * look outdated after it, Autorun says so instead of starting over and over. */
static int launcher_forwarders_rebuilt( void )
{
    return runtime_forwarders_updated;
}

static int launcher_restart_program( void )
{
    Result rc;

    if (!runtime_forwarders_updated) return -1;  /* nothing rebuilt: the memory is as it was */
    if (!access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))
    {
        log_line( "[FORWARDER] already started again once for the rebuilt forwarders; not again" );
        return -1;
    }
    if (!write_line( RUNTIME_FORWARDER_RESTART_FILE, "1" )) return -1;
    log_line( "[FORWARDER] starting Autorun again in a new process for the rebuilt forwarders" );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
    rc = appletRestartProgram( NULL, 0 );
    /* On success the process ends in there. */
    log_line( "[FORWARDER] the console refused a new process: rc=0x%x", (unsigned)rc );
    return -1;
}

/* Rebuild each of them in place (forwarder.c, wine_nx_forwarder_update): one
 * that cannot be is left as it was and still starts. Returns how many could
 * not be, with the first of them in report. */
static int launcher_update_forwarders( char *report, size_t size )
{
    int i, failed = 0;

    report[0] = 0;
    wine_nx_forwarder_report = log_line_plain;
    for (i = 0; i < runtime_stale_forwarder_count; i++)
    {
        const struct runtime_stale_forwarder *stale = &runtime_stale_forwarders[i];
        struct wine_nx_forwarder request = runtime_forwarder_request( stale->address_space_32bit );
        NacpStruct *nacp = NULL;
        unsigned char *icon = NULL;
        size_t icon_size = 0;
        char name[0x200] = "", author[0x100] = "";
        const char *label = stale->game_id ? "a game shortcut" : request.name;
        const char *step = NULL;
        unsigned int rc = 0;

        if (stale->game_id)
        {
            /* The shortcut's own name, author and icon, as the user made it. */
            step = "reading the installed shortcut";
            if (!(nacp = malloc( sizeof(*nacp) ))) rc = MAKERESULT( Module_Libnx, LibnxError_OutOfMemory );
            else if (!(rc = wine_nx_forwarder_read_control( stale->id, nacp, sizeof(*nacp), &icon, &icon_size )))
            {
                const NacpLanguageEntry *titles = (const NacpLanguageEntry *)nacp;

                snprintf( name, sizeof(name), "%.*s", (int)sizeof(titles[0].name), titles[0].name );
                snprintf( author, sizeof(author), "%.*s", (int)sizeof(titles[0].author), titles[0].author );
                if (name[0]) label = name;
                request = (struct wine_nx_forwarder){ .nro_path = AUTORUN_NRO, .name = name, .author = author,
                    .icon = icon, .icon_size = icon_size, .game_id = stale->game_id };
                if (!icon || !icon_size)
                {
                    request.icon = wine_nx_icon_any;
                    request.icon_size = wine_nx_icon_any_size;
                }
            }
        }
        if (!rc) rc = wine_nx_forwarder_update( &request, &step );
        log_line( "[FORWARDER] update %016llx (%s): rc=0x%x%s%s", stale->id, label, rc,
                  rc && step ? " while " : "", rc && step ? step : "" );
        if (rc) runtime_forwarder_skip( stale->id );
        else runtime_forwarders_updated++;
        if (rc && !failed++)
            snprintf( report, size, "%s: the console refused while %s (0x%X).", label,
                      step ? step : "updating it", rc );
        free( icon );
        free( nacp );
    }
    if (failed)
    {
        size_t used = strlen( report );

        snprintf( report + used, size - used, "\n\n%d of %d HOME Menu entries could not be updated. They start "
                  "as before -- with video recording on (96 MB less memory for games) or with less room for a "
                  "game's memory mappings -- and are left alone from now on; installing one again from Quick setup "
                  "brings it up to date.",
                  failed, runtime_stale_forwarder_count );
    }
    return failed;
}

static int runtime_forwarded_game( char *target, size_t size )
{
    struct autorun_game_launch launch = {0};
    struct launcher_catalog *catalog;
    AppletStorage storage;
    s64 bytes = 0;
    Result rc;
    int found = 0, i;

    if (R_FAILED( appletPopLaunchParameter( &storage, AppletLaunchParameterKind_UserChannel ) )) return 0;
    rc = appletStorageGetSize( &storage, &bytes );
    if (R_SUCCEEDED( rc ) && bytes == sizeof(launch)) rc = appletStorageRead( &storage, 0, &launch, sizeof(launch) );
    appletStorageClose( &storage );
    if (R_FAILED( rc ) || !autorun_game_launch_valid( &launch, bytes )) return -1;
    if (!(catalog = malloc( sizeof(*catalog) ))) return -1;
    if (launcher_catalog_load( catalog, RUNTIME_DIR "/" LAUNCHER_CATALOG_FILE ) == LAUNCHER_CATALOG_OK)
        for (i = 0; i < catalog->count; i++)
            if (catalog->entries[i].id == launch.game_id)
            {
                if (strlen( catalog->entries[i].path ) < size)
                {
                    strcpy( target, catalog->entries[i].path );
                    found = 1;
                }
                break;
            }
    free( catalog );
    return found ? 1 : -1;
}

static unsigned long long runtime_title_id( void )
{
    u64 id = 0;

    if (R_FAILED( svcGetInfo( &id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) )) return 0;
    return id;
}

/* What the NACP of the title this process started as says about recording:
 * with 2, am gave 96 MB of the application pool to the recording buffer
 * before this process started, and [INIT] memory= is that much lower. A
 * forwarder from an early build, or a game taken over from the homebrew menu. */
/* The same, kept for the game's own log: a game's log starts after these
 * lines, and it is the one people send. */
static char runtime_video_capture_note[320];

static void runtime_log_video_capture( void )
{
    unsigned long long id = runtime_title_id();
    NacpStruct *nacp;
    unsigned int rc;
    int state;
    u64 limit_handle = 0;
    s64 limit = 0, current = 0;
    char pool[96] = "pool limit unknown";

    if (appletGetAppletType() != AppletType_Application || !id || !(nacp = malloc( sizeof(*nacp) ))) return;
    /* What the kernel lets this process have and what is taken: 3285 MB with
     * the recording buffer left out, 3189 MB with it. */
    if (R_SUCCEEDED( svcGetInfo( &limit_handle, InfoType_ResourceLimit, INVALID_HANDLE, 0 ) ) && limit_handle)
    {
        if (R_SUCCEEDED( svcGetResourceLimitLimitValue( &limit, (Handle)limit_handle, LimitableResource_Memory ) ) &&
            R_SUCCEEDED( svcGetResourceLimitCurrentValue( &current, (Handle)limit_handle, LimitableResource_Memory ) ))
            snprintf( pool, sizeof(pool), "pool limit %lld MB, %lld MB in use", (long long)limit >> 20,
                      (long long)current >> 20 );
        svcCloseHandle( (Handle)limit_handle );
    }
    rc = wine_nx_forwarder_read_control( id, nacp, sizeof(*nacp), NULL, NULL );
    if (rc) snprintf( runtime_video_capture_note, sizeof(runtime_video_capture_note),
                      "this title's NACP could not be read: rc=0x%x; %s", rc, pool );
    else
    {
        state = wine_nx_forwarder_nacp_state( nacp, sizeof(*nacp), id );
        snprintf( runtime_video_capture_note, sizeof(runtime_video_capture_note),
                  "this title's video capture: %u (%s); %s; %s; %s", nacp->video_capture,
                  nacp->video_capture == 2 ? "automatic: 96 MB of the application pool went to the recording buffer" :
                  nacp->video_capture == 1 ? "manual: nothing is set aside unless the program asks" :
                  nacp->video_capture == 0 ? "off: the application pool keeps the 96 MB" : "unknown",
                  state > 0 ? "an Autorun forwarder as built now" :
                  !state ? "an Autorun forwarder built before this release" : "not an Autorun forwarder",
                  pool, access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ) ? "started from the HOME Menu or hbmenu" :
                  "started again by Autorun itself after its forwarders were rebuilt" );
    }
    log_line( "[FORWARDER] %s", runtime_video_capture_note );
    free( nacp );
}

static void runtime_boost_thread_limit(void)
{
    if (appletGetAppletType() != AppletType_Application || R_FAILED(pmshellInitialize())) return;
    pmshellBoostApplicationThreadResourceLimit();
    pmshellExit();
}

int main( int argc, char **argv )
{
    char target[512] = DEFAULT_TARGET;
    TEB *teb;
    void *module = NULL;
    void *entry = NULL;
    SIZE_T view_size = 0;
    struct runtime_module *registered_main;
    RTL_USER_PROCESS_PARAMETERS *params;
    UNICODE_STRING main_nt_name;
    char dos_path[512];
    unsigned int status;
    unsigned int ldr_status = STATUS_INVALID_IMAGE_FORMAT;
    unsigned int attach_status = STATUS_INVALID_IMAGE_FORMAT;
    int autorun, resumed_program = 0, forwarded_game;
    const char *launch_error = NULL;
    int low_window_available, alias_window_available = 0, window_game = 0;
    USHORT target_machine;
    int sd_cache = wine_nx_sd_cache_install();  /* before any file on the card is opened */

#ifdef WINE_NX_SWAP_POC
    if (wine_nx_fex_exception_attach()) return 1;
#endif

    log_main_thread = pthread_self();
    log_main_thread_set = 1;
    if (argc > 0 && argv[0] && strstr( argv[0], ".nro" )) snprintf( own_nro, sizeof(own_nro), "%s", argv[0] );
    else snprintf( own_nro, sizeof(own_nro), "%s", WINE_NX_RUNTIME_NRO );
    /* Before the console, whose framebuffer is lent to the graphics driver:
     * what is lent now is the loader's, and everything after it is ours. */
    note_loader_lent_memory();
    consoleInit( NULL );
    /* One empty frame, so the screen is this program's and blank from the start
     * rather than whatever was on it before. */
    consoleUpdate( NULL );
    mkdir( "sdmc:/switch", 0777 );
    mkdir( RUNTIME_DIR, 0777 );
    mkdir( WINE_DRIVE_C, 0777 );
    mkdir( WINE_NX_RUNTIME_WINDOWS, 0777 );
    mkdir( WINE_NX_RUNTIME_WINDOWS "/temp", 0777 );
    mkdir( WINE_SYSTEM_DIR, 0777 );
    mkdir( WINE_DRIVE_C "/Program Files", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files (x86)", 0777 );
    mkdir( WINE_DRIVE_C "/ProgramData", 0777 );
    mkdir( WINE_DRIVE_C "/users", 0777 );
    mkdir( WINE_DRIVE_C "/users/Public", 0777 );
    mkdir( WINE_DRIVE_C "/users/Public/Documents", 0777 );
    mkdir( WINE_DRIVE_C "/users/Public/Documents/Steam", 0777 );
    mkdir( WINE_USER_DIR, 0777 );
    mkdir( WINE_USER_DIR "/AppData", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Local", 0777 );
    mkdir( WINE_USER_DIR "/AppData/LocalLow", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Local/Autorun", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Roaming", 0777 );
    /* SHGetFolderPath refuses a folder that is not there unless the caller
     * asked for it to be created, and a game that ignores that failure reads
     * its settings from the drive root instead. These are the per-user folders
     * shell32 marks KFDF_PRECREATE and a Wine prefix comes with. */
    mkdir( WINE_USER_DIR "/Desktop", 0777 );
    mkdir( WINE_USER_DIR "/Documents", 0777 );
    mkdir( WINE_USER_DIR "/Downloads", 0777 );
    mkdir( WINE_USER_DIR "/Music", 0777 );
    mkdir( WINE_USER_DIR "/Pictures", 0777 );
    mkdir( WINE_USER_DIR "/Saved Games", 0777 );
    mkdir( WINE_USER_DIR "/Videos", 0777 );
    /* Whether the log goes to the card at all, before its first line. */
    mkdir( CONFIG_DIR, 0777 );
    wine_nx_config_load( &runtime_config, CONFIG_FILE );
    runtime_log_on = wine_nx_config_bool( &runtime_config, "log", 0 );
    if (runtime_log_on) mkdir( RUNTIME_LOGS, 0777 );
    log_file = runtime_log_on ? fopen( RUNTIME_LOGS "/autorun_runtime.log", "w" ) : log_nowhere();
    if (log_file)
    {
        if (runtime_log_on) setvbuf( log_file, log_file_buffer, _IOFBF, sizeof(log_file_buffer) );
        log_flusher_running = !pthread_create( &log_flusher_thread, NULL, log_flusher, NULL );
        /* Above the program's threads (59) and below the audio feeder (56), so
         * it is read even when they are all busy waiting. */
        if (R_SUCCEEDED( threadCreate( &stall_watch_thread, stall_watch, NULL, NULL, 0x8000, 0x38, -2 ) ) &&
            R_FAILED( threadStart( &stall_watch_thread ) ))
            threadClose( &stall_watch_thread );
        else stall_watch_running = 1;
    }
    start_crash_watch();
    /* First, before anything else: which build this is and which file it was
     * started from. Without it a log from an older NRO on the card reads just
     * like one from the new one. */
    log_line( "[BUILD] %s from %s (address space %d bits)", WINE_NX_RUNTIME_BUILD, own_nro,
              runtime_address_space_bits() );
    log_line( "[LOWVA] forwarder title %016llx", runtime_title_id() );
    runtime_log_video_capture();
    low_window_available = wine_nx_low_window_probe( log_line_plain );
    /* Without the low window, whether this console has room for the alias
     * window: a game set to Window then runs here (launcher.c). */
    if (!low_window_available && runtime_address_space_bits() == 39)
        alias_window_available = wine_nx_alias_window_probe( log_line_plain );
    {
        int recovered = autorun_install_recover( RUNTIME_DIR, strstr( own_nro, "/updates/previous.nro" ) != NULL );
        if (recovered < 0)
        {
            wine_nx_console_quiet = 0;
            PadState pad;
            log_line( "[UPDATE] Recovery failed. Restore switch/wine/updates/previous.nro before starting a game. Press + to close." );
            padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
            padInitializeDefault( &pad );
            while (appletMainLoop())
            {
                padUpdate( &pad );
                if (padGetButtonsDown( &pad ) & HidNpadButton_Plus) break;
                consoleUpdate( NULL );
                svcSleepThread( 16000000 );
            }
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
        if (recovered == 2)
        {
            log_line( "[UPDATE] Restored the previous runtime; restarting" );
            if (!launcher_schedule_restart()) log_line( "[UPDATE] Restart Autorun from the HOME menu" );
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
    }
    /* The launcher can access SteamGridDB before a game is selected. */
    log_memory_map( "start-up" );
    log_line( "[MAP] start-up: %d regions the loader already had lent", loader_lent_count );
    wine_nx_runtime_network_init();
    log_lent_memory( "the network" );

#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_start(void);

        wine_nx_usb_start();
    }
#endif
    mkdir( CONFIG_DIR, 0777 );
    wine_nx_config_load( &runtime_config, CONFIG_FILE );
    autorun = config_bool( "run-the-chosen-program", 0, "run-entry.txt", 0 );
    runtime_log_on = config_bool( "log", 0, "log.txt", 0 );
    wine_nx_runtime_verbose = config_bool( "verbose-log", 0, "verbose.txt", 0 );
    /* Pinned GPU buffers are CPU-cacheable unless asked for the old mapping,
     * which is there to compare the two. */
    if (&wine_nx_nouveau_pin_cached && !config_bool( "gl-pinned-buffers-cached", 1, "gl-uncached.txt", 1 ))
        wine_nx_nouveau_pin_cached = 0;
    if (&wine_nx_nouveau_skip_clean && !config_bool( "gl-clean-before-submit", 1, "gl-noclean.txt", 1 ))
        wine_nx_nouveau_skip_clean = 1;
    else if (&wine_nx_nouveau_skip_clean && config_bool( "gl-clean-test", 0, "gl-clean-test.txt", 0 ))
        clean_alternates = 1;
    if (&wine_nx_nouveau_pin_cached && &wine_nx_nouveau_skip_clean)
        log_line( "[INIT] pinned GPU buffers %s, cache clean before submissions %s",
                  wine_nx_nouveau_pin_cached ? "cacheable" : "uncached",
                  wine_nx_nouveau_skip_clean ? "off" : clean_alternates ? "alternating from 60 s, 30 s off/30 s on" : "on" );
    if (!config_bool( "core-balancing", 1, "no-balance.txt", 1 )) wine_nx_balance_enabled = 0;
    log_line( "[INIT] core balancing %s", wine_nx_balance_enabled ? "on" : "off" );
    runtime_shared_cores_all = wine_nx_config_bool( &runtime_config, "shared-cores", 1 );
    log_line( "[INIT] shared cores (shared-cores in settings.json): %s", runtime_shared_cores_all ? "on" : "off" );
    runtime_profile = config_bool( "profiler", 0, "profile.txt", 0 );
    if (!config_bool( "display-devices", 1, "no-display-devices.txt", 1 )) wine_nx_display_devices = 0;
    log_line( "[INIT] display devices %s", wine_nx_display_devices ? "registered" : "off" );
    if (!config_bool( "windows-through-opengl", 1, "framebuffer.txt", 1 )) wine_nx_compositor_mode = 0;
    log_line( "[INIT] windows shown by %s",
              wine_nx_compositor_mode ? "the OpenGL compositor" : "the framebuffer" );
    /* Both are wanted on the way out, when the card is a poor thing to ask. */
    runtime_loader_anyway = config_bool( "hand-the-process-back-anyway", 0, "loader-anyway.txt", 0 );
    runtime_reopen_launcher = config_bool( "reopen-the-launcher-on-exit", 1, "reload-launcher.txt", 0 );
    runtime_dxvk_on_add = wine_nx_config_bool( &runtime_config, "dxvk-for-new-games", 1 );
#ifdef WINE_NX_MESA_SWITCH
    runtime_dxvk_pipeline_libraries_only = wine_nx_config_bool( &runtime_config, "dxvk-pipeline-libraries-only", 1 );
    runtime_dxvk_cache_keep = wine_nx_config_bool( &runtime_config, "dxvk-shader-cache-keep-entries", 1 );
    log_line( "[INIT] our DXVK 3 build: pipeline libraries only %s (dxvk-pipeline-libraries-only), shader cache "
              "entries kept %s (dxvk-shader-cache-keep-entries)", runtime_dxvk_pipeline_libraries_only ? "on" : "off",
              runtime_dxvk_cache_keep ? "on" : "off" );
#endif
    wine_nx_swkbd_auto_enabled = config_bool( "keyboard-on-text-focus", 1, "no-swkbd-auto.txt", 1 );
    log_line( "[INIT] on-screen keyboard opens on text focus: %s", wine_nx_swkbd_auto_enabled ? "yes" : "no" );
    if (&wine_nx_sleep_without_yield)
    {
        wine_nx_sleep_without_yield = wine_nx_config_bool( &runtime_config, "sleep-without-yield", 1 );
        log_line( "[INIT] a timed sleep %s (sleep-without-yield)",
                  wine_nx_sleep_without_yield ? "sleeps at once, on the monotonic clock" : "yields first, as before" );
    }
    if (&wine_nx_affinity_all_cores_free)
    {
        wine_nx_affinity_all_cores_free = wine_nx_config_bool( &runtime_config, "affinity-all-cores-free", 1 );
        log_line( "[INIT] a thread the program gives all cores %s (affinity-all-cores-free)",
                  wine_nx_affinity_all_cores_free ? "stays the core placement's"
                                                  : "is pinned there at core 0, as before" );
    }
    if (&wine_nx_fast_qpc) wine_nx_fast_qpc = wine_nx_config_bool( &runtime_config, "fast-qpc", 0 );
    /* native_heap.c: newlib's free room for an aligned block the aligned
     * storage has none for, before the reserve. */
    wine_nx_native_aligned_small = wine_nx_config_bool( &runtime_config, "heap-aligned-in-small", 1 );
    log_line( "[INIT] an aligned block with no room among the aligned blocks %s (heap-aligned-in-small)",
              wine_nx_native_aligned_small ? "is tried in newlib's free room before the reserve goes"
                                           : "goes to the reserve, newlib's free room not tried, as before" );
    if (&wine_nx_file_object_names)
    {
        wine_nx_file_object_names = wine_nx_config_bool( &runtime_config, "file-object-names", 1 );
        log_line( "[INIT] a file's name for GetFinalPathNameByHandle %s (file-object-names)",
                  wine_nx_file_object_names ? "is made from its unix name, C:\\... or Z:\\..."
                                            : "is not known, as before" );
    }
    if (&wine_nx_file_unix_name)
    {
        wine_nx_file_unix_name = wine_nx_config_bool( &runtime_config, "file-unix-name", 1 );
        log_line( "[INIT] a file's unix name for wine_get_unix_file_name (the Bink player's movies) %s (file-unix-name)",
                  wine_nx_file_unix_name ? "comes from the server's get_handle_unix_name"
                                         : "is not known, as before" );
    }
    if (&wine_nx_object_id_from_path)
    {
        wine_nx_object_id_from_path = wine_nx_config_bool( &runtime_config, "object-id-from-path", 1 );
        log_line( "[INIT] a file on the card, which has no inode number, %s (object-id-from-path)",
                  wine_nx_object_id_from_path ? "has an object id made from its path, CopyFile over another file works"
                                              : "has the object id of every other, as before" );
    }
    wine_nx_maximized_show_message = wine_nx_config_bool( &runtime_config, "show-message-on-maximize", 1 );
    log_line( "[INIT] the main window maximized for the screen %s (show-message-on-maximize)",
              wine_nx_maximized_show_message ? "gets WM_SHOWWINDOW, as for the show it asked"
                                             : "gets no WM_SHOWWINDOW, as before" );
    if (&wine_nx_mouse_windows_wine)
    {
        wine_nx_mouse_windows_wine = wine_nx_config_bool( &runtime_config, "mouse-windows-wine", 1 );
        log_line( "[INIT] the window under the mouse %s (mouse-windows-wine)",
                  wine_nx_mouse_windows_wine ? "is found from the desktop down, and a child window of another "
                                               "thread gets the mouse, as Wine"
                                             : "is the top-level one, WindowFromPoint finds none, as before" );
    }
    if (&wine_nx_paint_children)
    {
        wine_nx_paint_children = wine_nx_config_bool( &runtime_config, "paint-children", 1 );
        log_line( "[INIT] a window's child controls %s (paint-children)",
                  wine_nx_paint_children ? "paint after their parent, and new paint work wakes the window's thread"
                                         : "may paint before their parent, as before" );
    }
    if (&wine_nx_dir_names_wine)
    {
        wine_nx_dir_names_wine = wine_nx_config_bool( &runtime_config, "dir-names-wine", 1 );
        log_line( "[INIT] names in a folder listing %s (dir-names-wine)",
                  wine_nx_dir_names_wine ? "are read as UTF-8 and matched by Wine's rules, short 8.3 names too"
                                         : "are read byte by byte and matched in ASCII, as before" );
    }
    if (&wine_nx_unix_call_faults_return)
    {
        wine_nx_unix_call_faults_return = wine_nx_config_bool( &runtime_config, "unix-call-faults-return", 1 );
        log_line( "[INIT] a fault in Wine's Unix side of a program's call %s (unix-call-faults-return)",
                  wine_nx_unix_call_faults_return ? "returns its status to the call, as Wine on Linux"
                                                  : "goes to the program as an exception, as before" );
    }
    if (&wine_nx_afd_poll_timeout_exact)
    {
        wine_nx_afd_poll_timeout_exact = wine_nx_config_bool( &runtime_config, "afd-poll-timeout-exact", 1 );
        log_line( "[INIT] a socket poll's timeout %s (afd-poll-timeout-exact)",
                  wine_nx_afd_poll_timeout_exact ? "under 1 ms waits 1 ms, an absolute one waits until then"
                                                 : "under 1 ms does not wait, an absolute one polls once, as before" );
    }
    if (&wine_nx_tcp_keepalive_tolerant)
    {
        wine_nx_tcp_keepalive_tolerant = wine_nx_config_bool( &runtime_config, "tcp-keepalive-tolerant", 1 );
        log_line( "[INIT] keepalive timing the socket service refuses %s (tcp-keepalive-tolerant)",
                  wine_nx_tcp_keepalive_tolerant ? "is left to it; the program is not told it failed"
                                                 : "fails the program's call, as before" );
    }
    runtime_launch_chain = wine_nx_config_bool( &runtime_config, "launch-chain", 1 );
    log_line( "[INIT] a program that asks for another and ends without drawing %s (launch-chain)",
              runtime_launch_chain ? "is followed by that one" : "ends there, as before" );
    wine_nx_xinput_vibration = wine_nx_config_bool( &runtime_config, "controller-vibration", 1 );
    runtime_audio_linear_resample = runtime_audio_linear_resample_all =
        wine_nx_config_bool( &runtime_config, "audio-linear-resample", 1 );
    log_line( "[INIT] a game's XInput rumble %s (controller-vibration)",
              wine_nx_xinput_vibration ? "goes to the controller's HD Rumble" : "is not sent, as before" );
    runtime_shader_cache_setup( wine_nx_config_bool( &runtime_config, "shader-cache-outside-wine", 1 ) );
    {
        /* Builds of DXVK the package brought and no longer does: unpacking
         * A new build over an old one leaves them, and they were listed and stood in as ours
         * */
        char removed[256];
        int gone = dxvk_remove_retired( RUNTIME_DIR, removed, sizeof(removed) );

        if (gone)
            log_line( "[INIT] DXVK: %s of an earlier Autorun %s; a game that chose it runs Autorun's own DXVK of "
                      "the same release", removed, gone > 0 ? "removed from the card" : "could not be removed" );
    }
    if (&wine_nx_mesa_cache_write_out)
    {
        wine_nx_mesa_cache_write_out = wine_nx_config_bool( &runtime_config, "shader-cache-written-at-exit", 1 );
        log_line( "[INIT] Mesa's shader cache queue %s (shader-cache-written-at-exit)",
                  wine_nx_mesa_cache_write_out ? "written to the card before Mesa's workers end at the exit"
                                               : "left to Mesa's workers being ended at the exit, as before" );
    }
    {
        /* The shader prebuild (pipeline_prebuild.h): on in test builds, each
         * part with its switch; prebuild-threads only for A/B runs. */
        struct pipeline_prebuild_options prebuild = {0};
        struct prebuild_layout layout = {0};

        prebuild.enabled = config_bool( NXP_SWITCH_PREBUILD, 1, NXP_SWITCH_PREBUILD_OFF, 1 );
        prebuild.boost = wine_nx_config_bool( &runtime_config, NXP_SWITCH_BOOST, 1 );
        prebuild.core3 = wine_nx_config_bool( &runtime_config, PREBUILD_SWITCH_CORE3, 1 );
        prebuild.threads = config_int( PREBUILD_SWITCH_THREADS, 0 );
        prebuild.crash_at = (unsigned)config_int( PREBUILD_SWITCH_CRASH_AT, 0 );
        runtime_prebuild_on = prebuild.enabled && &pipeline_prebuild_run;
        if (&pipeline_prebuild_configure) pipeline_prebuild_configure( &prebuild );
        if (&pipeline_prebuild_layout) pipeline_prebuild_layout( &prebuild, &layout );
        log_line( "[INIT] shader prebuild before a game (pipeline-prebuild): %s; %u workers%s, FastLoad boost "
                  "(prebuild-cpu-boost) %s%s", !&pipeline_prebuild_run ? "not in this build" :
                  prebuild.enabled ? "on" : "off", layout.count,
                  layout.count > PREBUILD_THREADS_DEFAULT ? " (core 3 at 63, prebuild-core3)" : "",
                  prebuild.boost ? "on" : "off", prebuild.crash_at ? ", prebuild-crash-at set" : "" );
    }
    runtime_home_flush = wine_nx_config_bool( &runtime_config, "home-flush", 1 );
    log_line( "[INIT] a game closed from the HOME menu %s (home-flush)",
              runtime_home_flush ? "first writes out what is held for the card, 3 s at most"
                                 : "is ended where it stands, as before" );
    runtime_fork_dlls = config_bool( "fork-dlls", 1, "no-fork-dlls.txt", 1 );
    log_line( "[INIT] the fork's own Windows modules and FEX (fork-dlls): %s", runtime_fork_dlls ? "on" : "off" );
    runtime_pipeline_record = config_bool( NXP_SWITCH_RECORD, 1, NXP_SWITCH_RECORD_OFF, 1 );
    log_line( "[INIT] Vulkan pipelines a game makes recorded for the launcher to build before it (%s): %s",
              NXP_SWITCH_RECORD, runtime_pipeline_record ? "on" : "off" );
    if (runtime_config_moved && wine_nx_config_save( &runtime_config, CONFIG_FILE ))
        log_line( "[CONFIG] settings written to %s", CONFIG_FILE );
#ifdef WINE_NX_MESA_SWITCH
    /* This runtime links mesa-switch (switch-dev image); vulkan-probe.txt
     * reports what its NVK offers, for Vulkan and DXVK (vulkan_probe.c). */
    {
        int vulkan_probe = config_bool( "vulkan-probe", 0, "vulkan-probe.txt", 0 );

        log_line( "[INIT] Mesa from mesa-switch: OpenGL through nvc0, Vulkan through NVK; Vulkan probe %s",
                  vulkan_probe ? "on" : "off" );
        if (vulkan_probe)
        {
            extern void wine_nx_vulkan_probe( void );

            wine_nx_vulkan_probe();
            log_lent_memory( "the Vulkan probe" );
        }
    }
#endif
#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_wait(void);

        wine_nx_usb_wait();
    }
#endif
    forwarded_game = runtime_forwarded_game( target, sizeof(target) );
    if (forwarded_game < 0) launch_error = "This shortcut no longer matches a game in the library. Create it again from the game's Library settings.";
    else if (forwarded_game > 0 && access( target, R_OK ))
    {
        launch_error = "The shortcut's game is unavailable. Connect its USB drive or use Locate executable in the game's Library settings.";
        forwarded_game = -1;
    }
    if (!forwarded_game && read_first_line( WINE_NX_RUNTIME_ROOT "/run-next.txt", target, sizeof(target) ) && target[0])
    {
        remove( WINE_NX_RUNTIME_ROOT "/run-next.txt" );
        autorun = resumed_program = 1;
        log_line( "[SETUP] resuming %s", target );
        runtime_chain_resume( target );
    }
    /* A program started without the launcher -- from its forwarder, resumed
     * after the components setup, or named on the command line -- needs the
     * card's Windows DLLs as much as one chosen there. Without them, or with
     * DLLs from an earlier release that do not match this runtime, Wine could
     * only stop in the loader, and on the screen that is a black one. The
     * launcher offers them instead. */
    if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
    {
        char why[160];

        if (!horizon_dlls_ready( RUNTIME_DIR, horizon_dll_runtime_features,
                                 sizeof(horizon_dll_runtime_features) / sizeof(horizon_dll_runtime_features[0]),
                                 why, sizeof(why) ))
        {
            log_line( "[DLLS] %s The launcher offers them.", why );
            launch_error = "Games need Autorun's Windows DLLs. Download them in Settings > System > Windows DLLs.";
            forwarded_game = -1;
            resumed_program = autorun = 0;
        }
    }
    /* A program linked for a fixed low address cannot run in a 39-bit process
     * without the low window, however it came here. The launcher hands such a
     * game over itself; a HOME menu shortcut, run-next.txt (which this forwarder
     * may pick up before Autorun 32-bit does, and then run the components setup
     * first) and the command line do not, so they are handed over here. */
    if ((forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0])) &&
        !low_window_available && runtime_address_space_bits() == 39)
    {
        const char *program = forwarded_game > 0 || resumed_program ? target : argv[1];

        if (runtime_program_needs_low( program ) && !(alias_window_available && runtime_program_window( program )))
        {
            launch_error = runtime_hand_over_32bit( program );
            forwarded_game = -1;
            resumed_program = autorun = 0;
        }
    }
    if (!launch_error && read_first_line( LAUNCH_NOTE, launch_note, sizeof(launch_note) ))
    {
        launch_error = launch_note;
        remove( LAUNCH_NOTE );
    }
    if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
    {
        const char *name;

        autorun = 1;
        if (!resumed_program && !forwarded_game) snprintf( target, sizeof(target), "%s", argv[1] );
        name = strrchr( target, '/' );
        log_line( "[TARGET] starting %s", name ? name + 1 : target );
    }
    else
    {
        struct wine_nx_launcher_options options =
        {
            .runtime_dir = RUNTIME_DIR,
            .emummc = runtime_on_emummc(),
            .build = WINE_NX_RUNTIME_BUILD,
            .machine_of = launcher_machine,
#ifdef WINE_NX_USB_STORAGE
            .list_usb = wine_nx_usb_list,
#endif
            .address_space_bits = runtime_address_space_bits(),
            .low_window = low_window_available,
            .alias_window = alias_window_available,
            .four_cores_available = wine_nx_four_cores_available(),
            .own_forwarder = runtime_title_id() == wine_nx_forwarder_title_id( RUNTIME_DIR "/wine-nx-runtime.nro", NULL ),
            .reopen_launcher = runtime_reopen_launcher,
            .dxvk_on_add = runtime_dxvk_on_add,
            .install_forwarder = launcher_install_forwarder,
            .install_forwarder_32bit = launcher_install_forwarder_32bit,
            .main_forwarder_id = wine_nx_forwarder_title_id_space( RUNTIME_DIR "/wine-nx-runtime.nro", NULL, 0 ),
            .forwarder_32bit_id = wine_nx_forwarder_title_id_space( RUNTIME_DIR "/wine-nx-runtime.nro", NULL, 1 ),
            .title_installed = launcher_title_installed,
            .launch_title = launcher_launch_title,
            .install_game_forwarder = launcher_install_game_forwarder,
            .forwarders_outdated = runtime_find_stale_forwarders(),
            .update_forwarders = launcher_update_forwarders,
            .restart_program = appletGetAppletType() == AppletType_Application ? launcher_restart_program : NULL,
            .forwarders_rebuilt = launcher_forwarders_rebuilt,
            .launch_error = launch_error,
            .schedule_restart = envHasNextLoad() ? launcher_schedule_restart : NULL,
            .prebuild = runtime_prebuild_on ? runtime_prebuild : NULL,
#ifdef WINE_NX_MESA_SWITCH
            .vulkan = 1,
#endif
            .log = runtime_log_on,
            .verbose = wine_nx_runtime_verbose,
            .profile = runtime_profile,
            .framebuffer = !wine_nx_compositor_mode,
            .swkbd_auto = wine_nx_swkbd_auto_enabled,
        };
        int chosen;

        /* Without a program on the command line, let the user choose one;
         * target.txt only preselects the last choice. The launcher draws with
         * SDL, so the console gives up the screen until it returns. */
        read_first_line( RUNTIME_DIR "/target.txt", target, sizeof(target) );
        pthread_mutex_lock( &log_mutex );
        if (log_file) fflush( log_file );
        pthread_mutex_unlock( &log_mutex );
        log_line( "[LAUNCHER] bringing the screen up: closing the console" );
        consoleExit( NULL );
        wine_nx_console_active = 0;
        log_lent_memory( "the settings" );
        log_line( "[LAUNCHER] bringing the screen up: the launcher" );
        wine_nx_runtime_network_fast( 1 );
        chosen = wine_nx_launcher_run( &options, target, sizeof(target) );
        wine_nx_runtime_network_fast( 0 );
        log_lent_memory( "the launcher" );
        /* The console stays off from here: after SDL's EGL surface let the
         * screen go, libnx's console was set up but could not dequeue a buffer,
         * and its first line aborted in framebufferBegin (build 106). The log
         * goes to the file until the compositor or the framebuffer, which set
         * up every buffer as EGL does, takes the screen. */
        pthread_mutex_lock( &log_mutex );
        if (log_file) fflush( log_file );
        pthread_mutex_unlock( &log_mutex );
        runtime_log_on = options.log;
        runtime_log_to_card( runtime_log_on );
        wine_nx_runtime_verbose = options.verbose;
        runtime_profile = options.profile;
        wine_nx_compositor_mode = !options.framebuffer;
        /* The launcher changes settings; keeping them is the runtime's, which
         * owns the file and knows every other setting in it. */
        wine_nx_config_set_bool( &runtime_config, "log", options.log );
        wine_nx_config_set_bool( &runtime_config, "verbose-log", options.verbose );
        wine_nx_config_set_bool( &runtime_config, "profiler", options.profile );
        wine_nx_config_set_bool( &runtime_config, "windows-through-opengl", !options.framebuffer );
        wine_nx_config_set_bool( &runtime_config, "reopen-the-launcher-on-exit", options.reopen_launcher );
        runtime_reopen_launcher = options.reopen_launcher;
        wine_nx_config_set_bool( &runtime_config, "dxvk-for-new-games", options.dxvk_on_add );
        runtime_dxvk_on_add = options.dxvk_on_add;
        wine_nx_config_set_bool( &runtime_config, "keyboard-on-text-focus", options.swkbd_auto );
        wine_nx_swkbd_auto_enabled = options.swkbd_auto;
        wine_nx_config_save( &runtime_config, CONFIG_FILE );
        if (chosen && runtime_prebuild_restart) return runtime_prebuild_restart_game( target );
        if (!chosen)
        {
            log_line( "[LAUNCHER] closed without starting a program" );
            if (options.reboot_requested)
            {
                Result rc = bpcInitialize();
                if (R_SUCCEEDED( rc ))
                {
                    fflush( NULL );
                    rc = bpcRebootSystem();
                    bpcExit();
                }
                log_line( "[SETUP] Console restart returned 0x%x; restart from the HOME menu if needed", rc );
            }
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
        autorun = 1;
    }

    run_components_first( target, sizeof(target) );
    run_game_setup_first( target, sizeof(target) );

    /* From here a thread may be asked to end; this one comes back here. */
    if (setjmp( quit_jump )) return return_to_launcher();
    quit_jump_ready = 1;

    /* The program's own settings, written by the launcher next to it, over the global files. */
    {
        struct launcher_settings settings;
        struct launcher_kv kv;
        char settings_path[520];
        const char *settings_target = runtime_settings_target;

        runtime_d3d = LAUNCHER_D3D_DXVK;
        runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;
        runtime_dxvk_hud = 0;
        runtime_fork_game = 1;
        runtime_fork_kernelbase64 = 1;
        runtime_file_pages = 1;
        runtime_compress_memory = 1;
        runtime_registry_fill_game = 1;
        runtime_game_config = 1;
        wine_nx_dialog_answer = 1;
#ifdef WINE_NX_FEX
        runtime_fex = 1;
#else
        runtime_fex = 0;
#endif
        runtime_cpu_chosen = 0;
        runtime_four_cores = 1;
        runtime_thread_spread = 1;
        runtime_shared_cores = 1;
        runtime_lock_boost = 1;
        runtime_targeted_wakes = 1;
        runtime_xmm_guard = 2;
        runtime_screen_fit = 0;
        runtime_screen_fit_from = "default";
        runtime_async_key_poll = 1;
        runtime_audio_signal_thread = 1;
        runtime_audio_linear_resample = runtime_audio_linear_resample_all;
        runtime_audio_linear_resample_from = "settings.json";
        runtime_sock_poll_unlocked = 1;
        runtime_fast_waits = 1;
        runtime_cs_wait_slices = 1;
        runtime_own_core_open = 1;
        runtime_audio_core3 = 1;
        runtime_allow_1080p = 0;
        runtime_allow_1080p_from = "default";
        runtime_first_run_low = 1;
        runtime_first_run_low_from = "default";
        runtime_game_fix = 1;
        runtime_d3d12_mark_on = 1;
        runtime_d3d12_mark[0] = 0;
        runtime_d3d12_mark_from = "default";
        runtime_d3d12_game_api = 0;
        runtime_dxvk_conf_written = 0;
        runtime_profile_dxvk_taken = 0;
        runtime_low_memory = 1;
        runtime_low_memory_from = "default";
        runtime_low_memory_dxvk_on = 0;
        runtime_low_memory_always = 0;
        runtime_low_memory_small_said = 0;
        runtime_low_memory_vulkan_count = 0;
        runtime_nvk_cached = 1;
        runtime_locale_setting[0] = 0;
        horizon_fast_sync_enabled = 0;
        runtime_settings_path[0] = 0;
        runtime_sync_auto = 1;
        runtime_sync_auto_mark = runtime_sync_auto_written = runtime_sync_auto_unity = runtime_sync_auto_unreal = 0;
        runtime_sync_auto_unreal3[0] = 0;
#ifdef WINE_NX_MESA_SWITCH
        wine_nx_graphics_configure( 0, 1 );
        wine_nx_upscaling_configure( 0, 0.4f );
#endif
#ifdef WINE_NX_LSFG
        wine_nx_lsfg_configure( 0, 1, 1 );
#endif
        runtime_vkd3d_version[0] = 0;
        runtime_dxvk_version[0] = 0;
        wine_nx_lazy_file_views = 0;
        /* The settings are those of the program chosen, an Unreal game's
         * bootstrapper too, which the game beside it replaces here. */
        runtime_chain_start( target );
        snprintf( runtime_settings_target, sizeof(runtime_settings_target), "%s", runtime_chain_owner_or( target ) );
        if (target[1] != ':')
        {
            char keep[8];
            int enabled = 1;

            if (launcher_program_settings_path( RUNTIME_DIR, settings_target, settings_path, sizeof(settings_path) ) &&
                launcher_kv_load( &kv, settings_path ) && launcher_kv_get( &kv, "unreal-shipping", keep, sizeof(keep) ))
                enabled = strcmp( keep, "0" ) && strcasecmp( keep, "off" );
            runtime_unreal_bootstrapper( target, sizeof(target), enabled );
        }
        runtime_chain_running( target );
        runtime_low_memory_prepare( target, settings_target );
        if (settings_target[1] != ':' &&
            launcher_program_settings_path( RUNTIME_DIR, settings_target, settings_path, sizeof(settings_path) ) &&
            launcher_kv_load( &kv, settings_path ))
        {
            launcher_settings_read( &kv, &settings );
            horizon_fast_sync_enabled = launcher_sync_horizon( &settings );
            runtime_sync_auto = settings.sync == LAUNCHER_SYNC_AUTO;
            runtime_sync_auto_mark = settings.sync_auto_horizon;
            /* A Unity player in Auto that no run has decided for starts with
             * Horizon: Unity 6's Replaced reached the 96 threads on its first
             * run under Standard, DXVK was refused a thread and threw, and
             * the game closed while loading. As the mark, it
             * holds while the pool serves every worker; a refused one
             * writes Standard, and from then the mark decides. An Unreal
             * game the same: Queen's Domain's first run under Standard
             * reached the 96 threads and lost its sound. Unreal
             * Engine 3 too, told by its layout, as its version resource
             * does not say: DmC's first run under Standard reached the 96
             * threads and closed, the next with Horizon loaded. */
            if (runtime_sync_auto && !settings.sync_auto_set)
            {
                char unity_data[1024];
                if (game_profile_unity_player( target, unity_data, sizeof(unity_data) ))
                    horizon_fast_sync_enabled = runtime_sync_auto_mark = runtime_sync_auto_unity = 1;
                else if (runtime_unreal_game( target ))
                    horizon_fast_sync_enabled = runtime_sync_auto_mark = runtime_sync_auto_unreal = 1;
                else if (unreal3_engine_game( target, runtime_sync_auto_unreal3, sizeof(runtime_sync_auto_unreal3) ))
                    horizon_fast_sync_enabled = runtime_sync_auto_mark = 1;
            }
            memcpy( runtime_settings_path, settings_path, sizeof(runtime_settings_path) );
            wine_nx_lazy_file_views = settings.lazy_file_views;
            runtime_file_pages = settings.file_pages;
            runtime_compress_memory = settings.compress_memory;
            runtime_fork_game = settings.fork_dlls;
            runtime_fork_kernelbase64 = settings.fork_kernelbase64;
            runtime_registry_fill_game = settings.registry_fill;
            runtime_game_config = settings.game_config;
            wine_nx_dialog_answer = settings.dialog_ok;
#ifdef WINE_NX_FEX
            runtime_fex = settings.fex;
#endif
            runtime_cpu_chosen = settings.cpu_chosen;

            runtime_four_cores = settings.four_cores;
            runtime_thread_spread = settings.thread_spread;
            runtime_shared_cores = settings.shared_cores;
            runtime_lock_boost = settings.lock_boost;
            runtime_targeted_wakes = settings.targeted_wakes;
            runtime_nvk_cached = settings.nvk_cached_commands;
            if (!launcher_kv_get( &kv, "locale", runtime_locale_setting, sizeof(runtime_locale_setting) ))
                runtime_locale_setting[0] = 0;
            {
                char fit[8];

                if (launcher_kv_get( &kv, "screen-fit", fit, sizeof(fit) ))
                {
                    runtime_screen_fit = !strcmp( fit, "1" ) || !strcasecmp( fit, "on" );
                    runtime_screen_fit_from = "screen-fit in the game's settings";
                }
            }
            {
                char poll[8];

                if (launcher_kv_get( &kv, "async-key-poll", poll, sizeof(poll) ))
                    runtime_async_key_poll = strcmp( poll, "0" ) && strcasecmp( poll, "off" );
            }
            {
                char value[8];

                if (launcher_kv_get( &kv, "audio-signal-thread", value, sizeof(value) ))
                    runtime_audio_signal_thread = strcmp( value, "0" ) && strcasecmp( value, "off" );
                if (launcher_kv_get( &kv, "audio-linear-resample", value, sizeof(value) ))
                {
                    runtime_audio_linear_resample = strcmp( value, "0" ) && strcasecmp( value, "off" );
                    runtime_audio_linear_resample_from = "the game's settings";
                }
                if (launcher_kv_get( &kv, "sock-poll-unlocked", value, sizeof(value) ))
                    runtime_sock_poll_unlocked = strcmp( value, "0" ) && strcasecmp( value, "off" );
                if (launcher_kv_get( &kv, "fast-waits", value, sizeof(value) ))
                    runtime_fast_waits = strcmp( value, "0" ) && strcasecmp( value, "off" );
                if (launcher_kv_get( &kv, "cs-wait-slices", value, sizeof(value) ))
                    runtime_cs_wait_slices = strcmp( value, "0" ) && strcasecmp( value, "off" );
                if (launcher_kv_get( &kv, "own-core-open", value, sizeof(value) ))
                    runtime_own_core_open = strcmp( value, "0" ) && strcasecmp( value, "off" );
                if (launcher_kv_get( &kv, "audio-core3", value, sizeof(value) ))
                    runtime_audio_core3 = strcmp( value, "0" ) && strcasecmp( value, "off" );
            }
            {
                char allow[8];

                if (launcher_kv_get( &kv, "allow-1080p", allow, sizeof(allow) ))
                {
                    runtime_allow_1080p = !strcmp( allow, "1" ) || !strcasecmp( allow, "on" );
                    runtime_allow_1080p_from = "allow-1080p in the game's settings";
                }
            }
            {
                char low[8];

                if (launcher_kv_get( &kv, "first-run-low", low, sizeof(low) ))
                {
                    runtime_first_run_low = strcmp( low, "0" ) && strcasecmp( low, "off" );
                    runtime_first_run_low_from = "first-run-low in the game's settings";
                }
            }
            {
                char guard[8];

                if (launcher_kv_get( &kv, "xmm-guard", guard, sizeof(guard) ))
                    runtime_xmm_guard = !strcasecmp( guard, "log" ) ? 1 :
                                        !strcmp( guard, "0" ) || !strcasecmp( guard, "off" ) ? 0 : 2;
            }
            {
                char fix[8];

                if (launcher_kv_get( &kv, "game-fix", fix, sizeof(fix) ))
                    runtime_game_fix = strcmp( fix, "0" ) && strcasecmp( fix, "off" );
            }
            {
                char low[8];

                /* Only off: no-low-memory.txt, read before, wins over a 1. */
                if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, low, sizeof(low) ) && !low_memory_setting( low ))
                {
                    runtime_low_memory = 0;
                    runtime_low_memory_from = "low-memory=0 in the game's settings";
                }
                else if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, low, sizeof(low) ) && low_memory_setting_always( low ))
                    runtime_low_memory_always = 1;
            }
            {
                char mark[8];

                if (launcher_kv_get( &kv, D3D12_MARK_SETTING, mark, sizeof(mark) ) && !d3d12_mark_setting( mark ))
                {
                    runtime_d3d12_mark_on = 0;
                    runtime_d3d12_mark_from = "d3d12-mark=0 in the game's settings";
                }
            }
            {
                char bink[8];

                if (launcher_kv_get( &kv, "bink-player", bink, sizeof(bink) ))
                {
                    runtime_bink_player = bink_setup_setting( bink );
                    runtime_bink_player_from = "bink-player in the game's settings";
                }
            }
            if (settings.log >= 0) runtime_log_on = settings.log;
            if (settings.verbose >= 0) wine_nx_runtime_verbose = settings.verbose;
            if (settings.profile >= 0) runtime_profile = settings.profile;
            if (settings.framebuffer >= 0) wine_nx_compositor_mode = !settings.framebuffer;
#ifdef WINE_NX_MESA_SWITCH
            runtime_d3d = settings.d3d;
            runtime_dxvk_source = settings.dxvk_source;
            runtime_dxvk_hud = settings.dxvk_hud;
            wine_nx_graphics_configure( launcher_frame_limits[settings.frame_limit], settings.vsync );
            wine_nx_upscaling_configure( settings.upscaling, launcher_sharpness_values[settings.upscaling_sharpness] );
#ifdef WINE_NX_LSFG
            wine_nx_lsfg_configure( settings.lsfg_enabled, settings.lsfg_performance, settings.lsfg_flow );
#endif
            memcpy( runtime_vkd3d_version, settings.vkd3d_version, sizeof(runtime_vkd3d_version) );
            memcpy( runtime_dxvk_version, settings.dxvk_version, sizeof(runtime_dxvk_version) );
            runtime_d3d12_mark_take( target, settings_path );
            if (runtime_d3d != LAUNCHER_D3D_WINE)
            {
                struct launcher_kv graphics;
                struct dxvk_version selected;
                USHORT machine;

                if (!launcher_dxvk_config( &settings, graphics.text, sizeof(graphics.text) ))
                    return return_to_launcher();
                if (!runtime_target_machine( target, &machine ))
                {
                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,
                                               graphics.text, sizeof(graphics.text) ))
                    {
                        log_line( "[DXVK] the game profile's settings exceed the configuration limit" );
                        return return_to_launcher();
                    }
                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))
                    {
                        log_line( "[DXVK] the low-memory settings exceed the configuration limit" );
                        return return_to_launcher();
                    }
                    runtime_dxvk_stand_in( machine );
                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );
                    if (selected.installed &&
                        !runtime_dxvk_chunk_default( selected.version, graphics.text, sizeof(graphics.text) ))
                    {
                        log_line( "[DXVK] the chunk size line exceeds the configuration limit" );
                        return return_to_launcher();
                    }
                    if (selected.installed &&
                        !runtime_dxvk_shader_defaults( selected.version, graphics.text, sizeof(graphics.text) ))
                    {
                        log_line( "[DXVK] the shader option lines exceed the configuration limit" );
                        return return_to_launcher();
                    }
                    if (selected.installed && !dxvk_options_apply( &kv, runtime_dxvk_source, selected.version,
                                                                  graphics.text, sizeof(graphics.text) ))
                    {
                        log_line( "[DXVK] graphics settings exceed the configuration limit" );
                        return return_to_launcher();
                    }
                }
                {
                    struct launcher_kv game;
                    char game_conf[520], *slash;

                    snprintf( game_conf, sizeof(game_conf), "%s", target );
                    if ((slash = strrchr( game_conf, '/' )) &&
                        (size_t)(slash + 1 - game_conf) + sizeof("dxvk.conf") <= sizeof(game_conf))
                    {
                        strcpy( slash + 1, "dxvk.conf" );
                        if (launcher_kv_load( &game, game_conf ) && game.size)
                            log_line( launcher_dxvk_config_add( graphics.text, sizeof(graphics.text),
                                                                game.text, game.size )
                                      ? "[DXVK] %s read after the launcher's settings"
                                      : "[DXVK] %s left out: too large", game_conf );
                    }
                }
                graphics.size = strlen( graphics.text );
                if (!launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" ))
                {
                    log_line( "[DXVK] could not write graphics settings" );
                    return return_to_launcher();
                }
                runtime_dxvk_conf_written = 1;
                log_line( "[DXVK] HUD %s, frame limit %s, VSync %s",
                          launcher_hud_labels[settings.dxvk_hud], launcher_frame_limit_labels[settings.frame_limit],
                          settings.vsync ? "on" : "off" );
            }
#endif
            log_line( "[SETTINGS] %s: log %s, verbose %s, profiler %s, windows %s, Direct3D %s", settings_path,
                      settings.log < 0 ? "global" : settings.log ? "on" : "off",
                      settings.verbose < 0 ? "global" : settings.verbose ? "on" : "off",
                      settings.profile < 0 ? "global" : settings.profile ? "on" : "off",
                      settings.framebuffer < 0 ? "global" : settings.framebuffer ? "framebuffer" : "compositor",
#ifdef WINE_NX_MESA_SWITCH
                      settings.d3d == LAUNCHER_D3D_WINE ? "Wine" :
                      settings.d3d == LAUNCHER_D3D_DXVK ? "DXVK" : "DXVK + VKD3D" );
#else
                      settings.d3d != LAUNCHER_D3D_WINE ? "Wine (DXVK needs the Vulkan runtime)" : "Wine" );
#endif
        }
    }

    /* Views of files read on demand (horizon.c, horizon_lazy_file_view_wanted):
     * lazy-file-views=1 in the program's settings, or lazy-file-views.txt in
     * its folder, which a game's own setup can leave there. */
    if (!wine_nx_lazy_file_views)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*slazy-file-views.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ))
            wine_nx_lazy_file_views = 1;
    }
    /* The fork's modules and FEX left out for one game: no-fork-dlls.txt in its folder. */
    if (runtime_fork_game)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-fork-dlls.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_fork_game = 0;
    }
    /* The fork's 64-bit kernelbase.dll alone left out: no-fork-kernelbase64.txt in its folder. */
    if (runtime_fork_kernelbase64)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-fork-kernelbase64.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_fork_kernelbase64 = 0;
    }
    /* The game's own settings file left alone: no-game-config.txt in its folder. */
    if (runtime_game_config)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-game-config.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_game_config = 0;
    }
    /* File pages left off for one game: no-file-pages.txt in its folder. With
     * file-pages-verify.txt there, a page is also compared with the file byte
     * for byte before it is given up: slower, for checking only. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-file-pages.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_file_pages = 0;
        length = slash ? snprintf( marker, sizeof(marker), "%.*sfile-pages-verify.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        wine_nx_file_pages_verify = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );
    }
    /* Compressed memory left off for one game: no-compress-memory.txt in its folder. */
    if (runtime_compress_memory)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-compress-memory.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_compress_memory = 0;
        /* Its segments never moved down in place when there is no room
         * (cm_shift_segment): no-cmem-shift.txt. */
        length = slash ? snprintf( marker, sizeof(marker), "%.*sno-cmem-shift.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        wine_nx_cmem_no_shift = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );
        /* 2 MB windows taken in part as readily as whole (cm_window_plan):
         * no-cmem-windows.txt. */
        length = slash ? snprintf( marker, sizeof(marker), "%.*sno-cmem-windows.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        wine_nx_cmem_no_windows = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );
    }
    /* A compressed chunk, or file pages, with no room to come back fail at
     * once, without more given up and a retry (page_out_backing_again_locked):
     * no-refill-retry.txt. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-refill-retry.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        wine_nx_page_out_no_retry = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );
    }
    /* The fork's own ntdll.dll with the heap traps for one 64-bit game:
     * fork-ntdll.txt in its folder (runtime_fork_dlls_prepare). Apart from
     * heap-check.txt, which keeps working with either ntdll.dll: one thing
     * changes at a time. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sfork-ntdll.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        runtime_fork_ntdll = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );
    }
    /* Wine's heap checks for one game: heap-check.txt in its folder. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sheap-check.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        runtime_heap_check = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );
        /* Empty, the three flags a debugger sets; a number in it (0x10, 0x20,
         * 0x40 or a sum of them), only those: what the delayed free does apart
         * from the tails is told by one at a time. */
        if (runtime_heap_check)
        {
            FILE *file = fopen( marker, "r" );
            char text[32] = "";
            unsigned long flags;

            runtime_heap_check = RUNTIME_HEAP_CHECK_DEFAULT;
            if (file)
            {
                char *at = text;

                /* Hexadecimal only, with 0x: "10" would be ten, and Notepad
                 * starts its UTF-8 with a byte order mark. Anything else: the
                 * three, and the log says the file was not understood. */
                if (fgets( text, sizeof(text), file ))
                {
                    if (!memcmp( at, "\xef\xbb\xbf", 3 )) at += 3;
                    while (*at == ' ' || *at == '\t') at++;
                    if (at[0] == '0' && (at[1] == 'x' || at[1] == 'X') && (flags = strtoul( at, NULL, 16 )) &&
                        !(flags & ~(unsigned long)RUNTIME_HEAP_CHECK_DEFAULT))
                        runtime_heap_check = (int)flags;
                    else if (*at && *at != '\r' && *at != '\n')
                        log_line( "[HEAP] heap-check.txt not understood (\"%.12s\"): the three flags", at );
                }
                fclose( file );
            }
        }
    }
    /* Targeted wakes left off for one game: no-targeted-wakes.txt in its folder. */
    if (runtime_targeted_wakes)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-targeted-wakes.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_targeted_wakes = 0;
    }
    /* Packing above 4 GB left off for one game: no-va-pack.txt in its folder. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-va-pack.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_va_pack = 0;
        length = slash ? snprintf( marker, sizeof(marker), "%.*sno-large-views-2mb.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_large_views_2mb = 0;
    }
    /* The watch file left off for one game: no-watch-file.txt in its folder. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-watch-file.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_watch_on = 0;
    }
    /* [XMMGUARD] for one game: no-xmm-guard.txt in its folder turns it off,
     * xmm-guard-log.txt leaves it saying only. */
    if (runtime_xmm_guard)
    {
        static const char *const names[] = { "no-xmm-guard.txt", "xmm-guard-log.txt" };
        const char *slash = strrchr( target, '/' );
        char marker[520];
        int i, length;

        for (i = 0; slash && i < 2; i++)
        {
            length = snprintf( marker, sizeof(marker), "%.*s%s", (int)(slash + 1 - target), target, names[i] );
            if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ))
            {
                runtime_xmm_guard = i;
                break;
            }
        }
    }
    /* A known game's fix in memory left off: game-fix-off.txt in its folder. */
    if (runtime_game_fix)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sgame-fix-off.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK )) runtime_game_fix = 0;
    }

    /* Before the game makes its Vulkan device; the launcher's, made before
     * this, kept the driver's own choice. */
    setenv( "NVK_SWITCH_CPU_WRITE_MEM_UNCACHED", runtime_nvk_cached ? "0" : "1", 1 );
    /* The driver keeps up to 128 MB of freed GPU buffers for reuse
     * (nouveau_horizon_memory.c), memory the game shares with the GPU and
     * cannot have back. Megabonk lost its GPU with 160-190 MB free of about
     * 3 GB (a user's logs); 32 MB leaves it about 96 more. */
    setenv( "NOUVEAU_HORIZON_BO_CACHE_MB", "32", 0 );
    log_line( "[NVK] freed GPU buffers kept for reuse: %s MB (NOUVEAU_HORIZON_BO_CACHE_MB)",
              getenv( "NOUVEAU_HORIZON_BO_CACHE_MB" ) );
    /* Read by win32u (winnx_drv.c, wine_nx_screen_fit), as vulkan.c reads
     * WINE_FULLSCREEN_INTEGER_SCALING. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sscreen-fit.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ))
        {
            runtime_screen_fit = 1;
            runtime_screen_fit_from = "screen-fit.txt";
        }
        setenv( "WINE_NX_SCREEN_FIT", runtime_screen_fit ? "1" : "0", 1 );
        log_line( "[NXINPUT] screen-fit: %s (%s)", runtime_screen_fit ? "on" : "off", runtime_screen_fit_from );
    }
    /* Read by win32u (sysparams.c, nx_allow_large_modes). */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sallow-1080p.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ))
        {
            runtime_allow_1080p = 1;
            runtime_allow_1080p_from = "allow-1080p.txt";
        }
        setenv( "WINE_NX_ALLOW_1080P", runtime_allow_1080p ? "1" : "0", 1 );
        log_line( "[NXDRV] display modes above 720p: %s (%s)",
                  runtime_allow_1080p ? "listed" : "hidden from the list, still accepted", runtime_allow_1080p_from );
    }
    /* Read by win32u (input.c, nx_async_key_poll_due). */
    setenv( "WINE_NX_ASYNC_KEY_POLL", runtime_async_key_poll ? "1" : "0", 1 );
    log_line( "[NXINPUT] GetAsyncKeyState asks for events: %s",
              runtime_async_key_poll ? "every 8 ms a thread (async-key-poll=0: every call)" : "every call (async-key-poll=0)" );
    /* Read by audio_unix.c (nx_signal_thread_wanted) and horizon.c
     * (horizon_sock_poll_unlocked). */
    setenv( "WINE_NX_AUDIO_SIGNAL_THREAD", runtime_audio_signal_thread ? "1" : "0", 1 );
    setenv( "WINE_NX_SOCK_POLL_UNLOCKED", runtime_sock_poll_unlocked ? "1" : "0", 1 );
    /* Read by audio_unix.c (nx_linear_resample_wanted). */
    setenv( "WINE_NX_AUDIO_LINEAR_RESAMPLE", runtime_audio_linear_resample ? "1" : "0", 1 );
    log_line( "[AUDIO] sound at another rate than 48 kHz %s (audio-linear-resample, %s)",
              runtime_audio_linear_resample ? "resampled linearly between two frames"
                                            : "picked to the nearest earlier frame, as before",
              runtime_audio_linear_resample_from );
    log_line( "[SERVERLOCK] audio events: %s; socket poller: %s",
              runtime_audio_signal_thread ? "set by their own thread (audio-signal-thread=0: by the pump)"
                                          : "set by the pump (audio-signal-thread=0)",
              runtime_sock_poll_unlocked ? "asks the sockets outside the server's lock (sock-poll-unlocked=0: under it)"
                                         : "asks the sockets under the server's lock (sock-poll-unlocked=0)" );
    /* Before Wine starts: the console's language, unless the game's settings
     * name a locale. */
    {
        u64 code = 0;
        SetLanguage set_language;

        if (R_SUCCEEDED( setInitialize() ))
        {
            if (R_SUCCEEDED( setGetSystemLanguage( &code ) ) && R_SUCCEEDED( setMakeLanguage( code, &set_language ) ))
                runtime_console_language = set_language;
            setExit();
        }
        memcpy( runtime_console_language_code, &code, sizeof(code) );
        snprintf( runtime_locale, sizeof(runtime_locale), "%s",
                  windows_locale_name_valid( runtime_locale_setting ) ? runtime_locale_setting
                  : windows_locale_for_console_language( runtime_console_language ) );
    }
    horizon_server_profile_enabled = runtime_profile;
    snprintf( runtime_program, sizeof(runtime_program), "%s", target );
    open_game_log( target );
    log_line( "wine-nx-runtime: generic Wine ntdll PE loader path" );
    log_line( "[BUILD] %s", WINE_NX_RUNTIME_BUILD );
    runtime_log_versions();
    runtime_log_clocks();
    runtime_game_profile = game_profile_find( target );
#ifdef WINE_NX_FEX
    /* Before the window's choice below, which may take Box64 as well. */
    if (runtime_fex && !game_profile_fex( runtime_game_profile, runtime_cpu_chosen, runtime_fex ))
    {
        runtime_fex = 0;
        log_line( "[PROFILE] %s: Box64 by default (%s)", runtime_game_profile->name, runtime_game_profile->why );
    }
#endif
    /* Auto with a fixed-low header, and room for the window: Box64 reaches it,
     * and FEX through our build of it when that is on the card. */
    if (alias_window_available && !low_window_available && runtime_address_space_bits() == 39 &&
        (window_game = runtime_program_window( target )) && runtime_fex)
    {
        if (!access( WINE_SYSTEM_DIR "/" RUNTIME_FEX_WINDOW_DLL, R_OK )) runtime_fex_window = 1;
        else
        {
            log_line( "[WINDOW] no " RUNTIME_FEX_WINDOW_DLL " on the card; this game runs through Box64" );
            runtime_fex = 0;
        }
    }
    runtime_boost_thread_limit();
    log_line( "[SYNC] %s%s", runtime_sync_auto ? "Auto: " : "",
              horizon_fast_sync_enabled ? "Horizon queued waits" : "Standard" );
    if (runtime_sync_auto_unity)
        log_line( "[SYNC] Auto: a Unity player's first run, so Horizon from the start (Standard runs out of threads)" );
    if (runtime_sync_auto_unreal)
        log_line( "[SYNC] Auto: an Unreal game's first run, so Horizon from the start (Standard runs out of threads)" );
    if (runtime_sync_auto_unreal3[0])
        log_line( "[SYNC] Auto: an Unreal Engine 3 game's first run (its program under Binaries, %s beside it), so "
                  "Horizon from the start (Standard runs out of threads); Sync Standard in the game's settings keeps "
                  "Standard", runtime_sync_auto_unreal3 );
    wine_nx_thread_configure_cores( runtime_four_cores );
    wine_nx_thread_configure_spread( runtime_thread_spread );
    wine_nx_thread_configure_audio_core3( runtime_audio_core3 );
    wine_nx_thread_configure_shared( runtime_shared_cores_all && runtime_shared_cores );
    wine_nx_lock_boost_configure( runtime_lock_boost );
    wine_nx_thread_configure_open( runtime_own_core_open );
    /* Only now, for the game: the launcher and anything run before it waited
     * with every change waking every waiter, as they always did. */
    horizon_sync_targeted_wakes = runtime_targeted_wakes;
    log_line( "[SYNC] targeted wakes (targeted-wakes): %s",
              horizon_fast_sync_enabled ? "Horizon sync queues every wait anyway" :
              runtime_targeted_wakes ? "on: a change wakes only the server threads waiting for that object; a mutex, "
                                       "semaphore or auto-reset event goes to one waiter, and PulseEvent now releases "
                                       "the threads waiting at that moment, as on Windows (Standard sync lost it); "
                                       "targeted-wakes=0 or no-targeted-wakes.txt turns it off"
                                     : "off: every change wakes every waiting server thread "
                                       "(targeted-wakes=0 or no-targeted-wakes.txt)" );
    /* Set here, for the game, and with Horizon sync alone: Standard's waits
     * go through connection threads, which the fast path does not serve. */
    horizon_sync_fast_enabled = horizon_fast_sync_enabled && runtime_fast_waits;
    log_line( "[SYNC] fast waits (fast-waits): %s",
              !horizon_fast_sync_enabled ? "off with Standard sync" :
              runtime_fast_waits ? "on: events, semaphores and mutexes are set, released and waited for without the "
                                   "server's lock when nothing else waits for them there; fast-waits=0 turns it off"
                                 : "off: every event, semaphore and mutex request takes the server's lock "
                                   "(fast-waits=0)" );
    /* Only now, for the game, as the fast waits: the launcher's waits are
     * left as they were. */
    horizon_cs_wait_slices = runtime_cs_wait_slices;
    log_line( "[INIT] a critical section's wait (cs-wait-slices): %s",
              runtime_cs_wait_slices
                  ? "on: looked at every 50 ms, and a section given without a wake is taken within 50 ms, not after "
                    "5 s; a [CSWAIT] line says it, cs-wait-slices=0 turns it off"
                  : "off: a section given without a wake is taken after 5 s, as before; a [CSWAIT] line still says "
                    "it (cs-wait-slices=0)" );
    /* Only now, for the game: the launcher's views went where libnx put
     * them, and the map of reservations starts from what is there. */
    {
        extern int horizon_virtmem_pack_arm( int allowed );
        int armed;

        armed = horizon_virtmem_pack_arm( runtime_va_pack );
        log_line( "[VA] packing above 4 GB (no-va-pack.txt): %s",
                  !armed ? "none: no address space above 4 GB" :
                  runtime_va_pack ? "on once libnx holds 8 GB of reservations above 4 GB (views and memory "
                                    "committed in them) or its random search finds no room; "
                                    "the game's views then go next to each other, as on Windows; a 64-bit "
                                    "ASLR program's views of 32 MB and more go above 4 GB, leaving the area "
                                    "below to what must be there"
                                  : "off: views go where libnx's random search puts them, and below 4 GB first" );
    }
    /* Only now, for the game, as well: the launcher's views stay as they were. */
    {
        extern int wine_nx_large_views_2mb;

        __atomic_store_n( &wine_nx_large_views_2mb, runtime_large_views_2mb, __ATOMIC_RELAXED );
        log_line( "[INIT] large views on 2 MB (large-views-2mb): %s",
                  runtime_large_views_2mb ? "on: a 64-bit program's views of 2 MB and more that Wine places above "
                                            "4 GB start on a 2 MB boundary when there is room, so the kernel maps their 2 MB with "
                                            "one entry and compressed memory gives them back whole; "
                                            "no-large-views-2mb.txt turns it off"
                                          : "off (no-large-views-2mb.txt): on Wine's 64 KB as before" );
    }
    /* Only now, for the game, as well. */
    {
        extern int horizon_xmmguard_mode __attribute__((weak));

        if (&horizon_xmmguard_mode) horizon_xmmguard_mode = runtime_xmm_guard;
        log_line( "[INIT] vector registers after a fault (xmm-guard): %s",
                  !&horizon_xmmguard_mode || !runtime_fex ? "not watched: only with FEX" :
                  runtime_xmm_guard == 2 ? "put back: a context FEX continues as it was handed out gets back the "
                                           "vector registers it went with; a handler's are only said; "
                                           "xmm-guard=log or xmm-guard-log.txt only says, xmm-guard=0 or "
                                           "no-xmm-guard.txt turns it off" :
                  runtime_xmm_guard == 1 ? "log: vector registers lost while a fault was handled are said, "
                                           "never put back (xmm-guard=log or xmm-guard-log.txt)" :
                                           "off (xmm-guard=0 or no-xmm-guard.txt)" );
    }
    /* Before the game's image is mapped: virtual.c reads it there. */
    {
        extern int horizon_game_fix_mode __attribute__((weak));

        if (&horizon_game_fix_mode) horizon_game_fix_mode = runtime_game_fix;
        log_line( "[INIT] known games' fixes in memory (game-fix): %s",
                  runtime_game_fix ? "on: a known build of a game in the table gets its fix when its image is "
                                     "mapped, the file stays as it is ([GAMEFIX] says it); game-fix=0 or "
                                     "game-fix-off.txt turns it off"
                                   : "off (game-fix=0 or game-fix-off.txt)" );
    }
    log_line( "[SDCACHE] %s", sd_cache == 2 ? "sdmc reads cached: 128 KB chunks, 8 per file, 32 to 192 MB in all; "
                                           "files read in order are read ahead up to 512 KB a request; the card is "
                                           "read at an offset, outside the cache's lock, pread too"
                              : sd_cache ? "sdmc reads cached: 128 KB chunks, 8 per file, 32 to 192 MB in all; "
                                           "files read in order are read ahead up to 512 KB a request"
                                         : "no sdmc device; reads are not cached" );
    if (wine_nx_lazy_file_views)
        log_line( "[INIT] views of files read on demand (lazy-file-views): only the parts a program touches come from the card" );
    runtime_file_pages = horizon_file_pages_configure( runtime_file_pages );
    log_line( "[INIT] file pages (file-pages): %s", runtime_file_pages ?
              "on: when memory runs short, memory the game read from its files and left unchanged is given up "
              "and read again from the card when touched; nothing is written to the card" : "off" );
    if (runtime_file_pages && wine_nx_file_pages_verify)
        log_line( "[INIT] file pages are also compared with their file byte for byte (file-pages-verify.txt): "
                  "slower, for checking only" );
    /* FEX's code reserve (native_heap.c): 16 MB of the heap's 192 MB
     * reserve that only a block for FEX's code takes, for a game FEX runs;
     * no-fex-code-reserve.txt in its folder keeps the 192 MB as before. The
     * reserve is laid out again at the log flusher's next look. */
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*sno-fex-code-reserve.txt",
                                       (int)(slash + 1 - target), target ) : -1;
        int off = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );

        wine_nx_native_code_reserve = runtime_fex && !off;
        log_line( "[INIT] code reserve for FEX (no-fex-code-reserve.txt turns it off): %s",
                  wine_nx_native_code_reserve ?
                  "on: 16 MB of the heap's 192 MB reserve go only to FEX's code, when the heap has no room for "
                  "a code buffer, and are taken again when it has" :
                  off ? "off, the file is there: the reserve is 192 MB for anything" :
                        "off: the game does not run through FEX" );
        /* And FEX's own errors in this log (fex/errors-to-the-runtime-log.patch). */
        length = slash ? snprintf( marker, sizeof(marker), "%.*sno-fex-errors.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        runtime_fex_errors = !(length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ));
        if (runtime_fex)
            log_line( "[INIT] FEX's errors in this log (no-fex-errors.txt turns it off): %s", runtime_fex_errors ?
                      "on: the fork's FEX writes its errors, \"Couldn't allocate ... code buffer\" among them, as "
                      "[FEXLOG] lines, 64 at most" :
                      "off, the file is there" );
        /* FEX's thread mutex taken again (fex/thread-mutex-taken-again.patch). */
        length = slash ? snprintf( marker, sizeof(marker), "%.*sno-fex-recursive-lock.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        runtime_fex_recursive_lock = !(length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ));
        if (runtime_fex)
            log_line( "[INIT] FEX's thread mutex taken again (no-fex-recursive-lock.txt turns it off): %s", runtime_fex_recursive_lock ?
                      "on: a memory call that faults on code FEX guards goes on instead of hanging, said as "
                      "[FEXLOG] \"ThreadCreationMutex taken again\"; no-fex-recursive-lock.txt turns it off" :
                      "off (no-fex-recursive-lock.txt): FEX's plain mutex" );
        /* Hot code pages (fex/hot-code-pages-check-themselves.patch). */
        length = slash ? snprintf( marker, sizeof(marker), "%.*sno-fex-hot-smc.txt",
                                   (int)(slash + 1 - target), target ) : -1;
        runtime_fex_hot_smc = !(length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ));
        if (runtime_fex)
            log_line( "[INIT] FEX's hot code pages (no-fex-hot-smc.txt turns it off): %s", runtime_fex_hot_smc ?
                      "on: with SMC checks on MTrack, a code page written 16 times stays open and its blocks check "
                      "themselves, said as [FEXLOG] \"code page ... written\"; no-fex-hot-smc.txt turns it off" :
                      "off (no-fex-hot-smc.txt): every write to translated code faults" );
    }
    /* Only now, for the game: the launcher ran as if it were not built in. */
    {
        char line[600];

        runtime_cmem_memory_path_for( target );
        if (runtime_compress_memory) runtime_cmem_memory_load();
        runtime_compress_memory = horizon_cmem_configure( runtime_compress_memory, line, sizeof(line) );
        log_line( "%s", line );
    }
    /* On the card before the game runs: an earlier build hung with no log at all, so a run
     * that stops from here on still says how far it came and with what on. */
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
    wine_nx_sd_cache_flush();
    if (windows_locale_name_valid( runtime_locale_setting ))
        log_line( "[NLS] system locale %s for programs without Unicode, from locale= in the game's settings",
                  runtime_locale );
    else
    {
        if (runtime_locale_setting[0] && strcasecmp( runtime_locale_setting, "auto" ))
            log_line( "[NLS] locale=%s in the game's settings is not a locale name, such as ru-RU",
                      runtime_locale_setting );
        log_line( "[NLS] system locale %s for programs without Unicode, from the console's language (%s); "
                  "locale= in the game's settings sets another", runtime_locale,
                  runtime_console_language_code[0] ? runtime_console_language_code : "unknown" );
    }
    log_line( runtime_nvk_cached
              ? "[NVK] GPU command memory cached, cleaned when sent (NVK_SWITCH_CPU_WRITE_MEM_UNCACHED=0); "
                "nvk-cached-commands=0 in the game's settings turns it off"
              : "[NVK] GPU command memory uncached (NVK_SWITCH_CPU_WRITE_MEM_UNCACHED=1), "
                "as nvk-cached-commands=0 in the game's settings asks" );
    log_line( "[INIT] verbose traces %s (verbose.txt)", wine_nx_runtime_verbose ? "on" : "off" );
    log_line( "[INIT] profiler %s (profile.txt)", runtime_profile ? "on" : "off" );
    log_line( "[INIT] windows shown by %s", wine_nx_compositor_mode ? "the OpenGL compositor" : "the framebuffer" );
    if (horizon_cdrom_root())
    {
        unsigned int serial;
        const char *label = horizon_cdrom_label( &serial );

        log_line( "[CDROM] %c: = %s, label \"%s\", serial %04X-%04X", HORIZON_CDROM_LETTER, horizon_cdrom_root(),
                  label, serial >> 16, serial & 0xffff );
    }
    log_line( "[TARGET] %s", target );
    {
        /* Address space Auto goes by this header (launcher_catalog.c); when it
         * is unread, a fixed-low game gets no window and fails to start. */
        struct launcher_program_header header;

        if (launcher_program_header_read( target, &header ) == LAUNCHER_ADDRESS_UNKNOWN)
            log_line( "[IMAGE] Address space Auto cannot read this program's header: %s", header.problem );
    }
    remove( LAUNCH_NOTE );

    status = runtime_target_machine( target, &target_machine );
    if (status || (status = horizon_set_process_machine( target_machine )))
    {
        log_line( "[FAIL] target machine status=%08x", status );
        park_forever();
    }
    main_image_info.Machine = target_machine;
    /* Before anything of the game's: is there room for a 32-bit game in this
     * process's low addresses? A new process is the only cure. */
    if (target_machine == IMAGE_FILE_MACHINE_I386 && !low_window_available && runtime_address_space_bits() == 39)
    {
        uint64_t room = wine_nx_guest_room_below( 0x80000000 );

        if (room < WINE_NX_GUEST_ROOM_MIN)
        {
            char why[96];

            snprintf( why, sizeof(why), "%llu MB free below 2 GB", (unsigned long long)(room >> 20) );
            runtime_restart_for_layout( target, why );
        }
        else
        {
            log_line( "[VA] %llu MB free below 2 GB for this 32-bit game", (unsigned long long)(room >> 20) );
            /* A game in the window counts its new processes until it has one. */
            if (!window_game && runtime_layout_retries()) remove( RUNTIME_LAYOUT_RETRY_FILE );
        }
    }
    /* A 32-bit game outside the window: our build of the WoW64 FEX when it is
     * on the card and the fork's modules are on for the game. */
    runtime_fex_fork = runtime_choose_fex_fork( target_machine );
    /* A 64-bit game: our build of the ARM64EC FEX, on the same terms. */
    runtime_fex_arm64ec_fork = runtime_choose_fex_arm64ec_fork( target_machine );
    if (runtime_fex)
    {
#ifdef WINE_NX_FEX
        const char *cpu_module = target_machine == IMAGE_FILE_MACHINE_AMD64 ?
                                 (runtime_fex_arm64ec_fork ? WINE_SYSTEM_DIR "/" RUNTIME_FEX_ARM64EC_FORK_DLL :
                                                             WINE_SYSTEM_DIR "/libarm64ecfex.dll") :
                                 runtime_fex_window ? WINE_SYSTEM_DIR "/" RUNTIME_FEX_WINDOW_DLL :
                                 runtime_fex_fork ? WINE_SYSTEM_DIR "/" RUNTIME_FEX_FORK_DLL :
                                 WINE_SYSTEM_DIR "/libwow64fex.dll";

        if ((target_machine != IMAGE_FILE_MACHINE_AMD64 && target_machine != IMAGE_FILE_MACHINE_I386) ||
            access( cpu_module, R_OK ))
        {
            log_line( "[FAIL] FEX CPU module missing or unsupported target: %04x (%s)", target_machine, cpu_module );
            return return_to_launcher();
        }
        if (wine_nx_fex_exception_attach())
        {
            log_line( "[FAIL] FEX exception setup failed" );
            return return_to_launcher();
        }
        wine_nx_fex_active = 1;
#else
        log_line( "[FAIL] this runtime was built without FEX" );
        return return_to_launcher();
#endif
    }
    log_line( "[CPU] %s", target_machine == IMAGE_FILE_MACHINE_ARM64 ? "Native ARM64" :
                         runtime_fex_window ? "FEX-2611.1, alias window build" :
                         runtime_fex_fork ? "FEX-2611.1, fork build (" RUNTIME_FEX_FORK_DLL ")" :
                         runtime_fex_arm64ec_fork ? "FEX-2611.1, fork build (" RUNTIME_FEX_ARM64EC_FORK_DLL ")" :
                         runtime_fex ? "FEX-2609" : "Box64" );
    runtime_fork_dlls_prepare( runtime_fork_dlls && runtime_fork_game, runtime_fex_window || runtime_fex_fork,
                               target_machine );
    runtime_bink_prepare( target, target_machine );
    /* fork-ntdll.txt, and the fork's ntdll.dll is not going to run the game:
     * this build has none (tools/build-fork-dlls.sh leaves it out unless
     * asked), or the lines above say why (no list, off for it, another build,
     * size). One line either way. */
    if (runtime_fork_ntdll && runtime_fork_ntdll_listed < 0)
        log_line( "[FORKDLL] fork-ntdll.txt is in the game's folder, but this build has no ntdll.dll of the fork's "
                  "(the heap traps, HEAPTRAP); the DLL repository's runs it" );
    else if (runtime_fork_ntdll && runtime_fork_dll_index( "system32/ntdll.dll" ) < 0)
        log_line( "[FORKDLL] fork-ntdll.txt is in the game's folder, but the fork's ntdll.dll is not taken for it%s; "
                  "the DLL repository's runs it", target_machine != IMAGE_FILE_MACHINE_AMD64 ? " (64-bit games only)" : "" );
    /* Before any guest code runs or its image is mapped: keep the window's
     * addresses for it and tell Box64 where it is. */
    if (window_game && target_machine == IMAGE_FILE_MACHINE_I386)
    {
        extern BOOL wine_nx_box64_set_window( uintptr_t base ) __attribute__((weak));
        extern BOOL wine_nx_box64_set_window_limit( uintptr_t limit ) __attribute__((weak));
        struct launcher_program_header header;
        /* As large as the image needs: Cryostasis reaches 0x887d000, past
         * 128 MiB, and got c0000018 in a window that size. */
        uint64_t size = launcher_program_header_read( target, &header ) == LAUNCHER_ADDRESS_LOW ?
                        wine_nx_alias_window_size_for( header.image_end ) : WINE_NX_ALIAS_WINDOW_SIZE;
        uintptr_t base = size ? wine_nx_alias_window_reserve( size ) : 0;

        /* The window's base and limit reach the rest of the runtime through
         * Box64's (virtual.c, window_address), whichever translator runs the game. */
        if (base && wine_nx_box64_set_window && wine_nx_box64_set_window_limit &&
            wine_nx_box64_set_window_limit( size ) && wine_nx_box64_set_window( base ))
        {
            runtime_window_shift = __builtin_ctzll( base );
            runtime_window_bits = __builtin_ctzll( size );
            if (runtime_layout_retries()) remove( RUNTIME_LAYOUT_RETRY_FILE );
            log_line( "[WINDOW] in use (Auto, fixed-low header): guest addresses below %llu MiB live at %010llx; "
                      "the image is %#llx-%#llx", (unsigned long long)(size >> 20), (unsigned long long)base,
                      header.image_base, header.image_end );
        }
        else
        {
            if (!size)
                log_line( "[WINDOW] FAIL: the image is %#llx-%#llx, past the largest window (%llu MiB); "
                          "it goes to Autorun 32-bit", header.image_base, header.image_end,
                          (unsigned long long)(WINE_NX_ALIAS_WINDOW_MAX >> 20) );
            else
            {
                /* A large window needs free addresses above 128 MiB too, which a
                 * new process may well have. */
                if (size > WINE_NX_ALIAS_WINDOW_SIZE)
                {
                    char why[96];

                    snprintf( why, sizeof(why), "no room for a %llu MiB window", (unsigned long long)(size >> 20) );
                    runtime_restart_for_layout( target, why );
                }
                log_line( "[WINDOW] FAIL: no %llu MiB window for this game (base %010llx); it goes to Autorun 32-bit",
                          (unsigned long long)(size >> 20), (unsigned long long)base );
            }
            launch_error = runtime_hand_over_32bit( target );
            return return_to_launcher();
        }
    }
#ifdef WINE_NX_AMD64
    if (target_machine == IMAGE_FILE_MACHINE_AMD64)
    {
        void *start, *end;

        horizon_get_address_space_limits( &start, &end );
        if ((ULONG_PTR)end < 0x8000000000ULL)
        {
            log_line( "[FAIL] AMD64 requires the 39-bit forwarder; current address space %p-%p", start, end );
            park_forever();
        }
    }
#endif
#ifdef WINE_NX_SWAP_POC
    {
        struct launcher_kv kv;
        if (launcher_kv_load( &kv, RUNTIME_DIR "/launcher.txt" ) &&
            launcher_kv_get_int( &kv, "swap-mb", 0 ))
        {
            unsigned int size = launcher_kv_get_int( &kv, "swap-mb", 0 );
            u64 bits = 0;
            svcGetInfo( &bits, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 );
            if (bits < (UINT64_C(1) << 36) || swap_file_open( &game_swap, RUNTIME_DIR "/swap-poc", size ))
            {
                log_line( "[SWAP-GAME] startup failed: check SD swap files and the 39-bit forwarder (errno=%d fs=0x%x)",
                          errno, game_swap.store.fs_error );
                return return_to_launcher();
            }
            struct horizon_swap_storage storage = { &game_swap, swap_file_save, swap_file_load,
                                                    swap_file_discard, game_swap.store.size };
            horizon_swap_configure( &storage );
            __atomic_store_n( &game_swap_open, 1, __ATOMIC_RELEASE );
            log_line( "[SWAP-GAME] enabled capacity=%uMiB reserve=128MiB path=" RUNTIME_DIR "/swap-poc", size );
        }
    }
#endif
    wine_nx_runtime_platform_init();
    log_line( "[INIT] Wine paths/unix bridge ready" );
    virtual_init();
    log_line( "[INIT] virtual memory ready" );
    /* After the last restart for the layout above. */
    runtime_home_flush_start();
    /* After the launcher, where X may have turned it on or off, and after the
     * guest's reservations: libnx puts the sampler's stack at random in its
     * stack region, which on the 32-bit forwarder is where images go. Started
     * before them, a native mapping made before the image took 0x2762000,
     * inside the 0x400000-0x28f1000 Guitar Hero III cannot be moved from. */
    if (runtime_profile)
    {
        extern void wine_nx_profile_start( void );
        wine_nx_profile_start();
    }
    server_init_process( virtual_alloc_first_thread_data() );
    log_line( "[INIT] server process initialized" );

    wine_nx_runtime_environment_init();
    log_line( "[INIT] Wine NLS/environment ready" );
    status = map_pe_image( target, &module, &view_size );
    if (status || !runtime_describe_image( module, view_size, &entry ))
    {
        char note[400];

        log_line( "[FAIL] map target status=%08x", status );
        /* LEGO Batman's stood here until HOME closed it. Back to the
         * launcher instead, the way a program that ended goes, with a note. */
        snprintf( note, sizeof(note), "Autorun could not load %s (status %08x). The log says which check "
                  "of the executable failed.", path_basename( target ), status );
        if (!write_line( LAUNCH_NOTE, note )) log_line( "[FAIL] could not leave a note for the launcher" );
        wine_nx_leave_process( "the game's executable could not be loaded" );
    }
    main_module = module;
    virtual_alloc_first_teb();
    teb = NtCurrentTeb();
    if (!teb || NtCurrentTeb() != teb || !teb->Peb)
    {
        log_line( "[FAIL] virtual_alloc_first_teb" );
        park_forever();
    }
    if ((status = runtime_apply_startup_compat( target, module, view_size )))
    {
        log_line( "[FAIL] startup compatibility status=%08x", status );
        park_forever();
    }
    if ((status = runtime_prepare_prince_of_persia( target )))
        log_line( "[WARN] Prince of Persia resolution setup status=%08x", status );
    if (!game_settings_prepare( WINE_ROOT, target, target_machine ))
        log_line( "[WARN] Could not prepare game settings for %s", target );
    /* Upstream's start_main_thread does this; without it the PEB (and the
     * WoW64 PEB copied from it) reports zero processors to GetSystemInfo. */
    init_cpu_info();
    teb->Peb->NumberOfProcessors = cpu_count;
    /* Upstream's dbg_init also copies the debug channels to the page after
     * the WoW64 PEB, where the Windows-side ntdlls look them up. Left zeroed,
     * every channel is off there, so loader errors such as a missing DLL never
     * reach the log. dbg_init itself is not called because it moves the
     * unix-side debug buffers into TEBs, which the runtime's threads lack. */
    {
        struct __wine_debug_channel *options = (void *)((char *)teb->Peb + 2 * page_size);
        static const char channels[][15] = { "iphlpapi", "secur32", "winsock" };
        unsigned int i = 0;

        for (; wine_nx_runtime_verbose && i < ARRAY_SIZE(channels); i++)
        {
            memcpy( options[i].name, channels[i], sizeof(channels[i]) );
            options[i].flags = (1 << __WINE_DBCL_ERR) | (1 << __WINE_DBCL_WARN) |
                               (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_TRACE);
        }
        options[i].name[0] = 0;
        /* Wine reports a good deal at warning level and returns quietly after
         * it, which is where wined3d refuses to start, so verbose runs want it. */
        options[i].flags = (1 << __WINE_DBCL_ERR) |
                           (wine_nx_runtime_verbose ? (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_WARN) : 0);
    }
    {
        unsigned long long total, used;

        horizon_get_memory_info( &total, &used );
        log_line( "[INIT] processors=%u memory=%llu MB used=%llu MB", (unsigned int)teb->Peb->NumberOfProcessors,
                  total >> 20, used >> 20 );
        if (runtime_video_capture_note[0]) log_line( "[FORWARDER] %s", runtime_video_capture_note );
    }
    /* Box64's RDTSC is not the system counter shifted as FEX's is. */
    if (&wine_nx_fast_qpc_x86) wine_nx_fast_qpc_x86 = target_machine != IMAGE_FILE_MACHINE_I386 || runtime_fex;
    wine_nx_start_user_shared_data_clock();
    log_line( "[INIT] shared data clock initialized" );
    if (wine_nx_fast_qpc_note && wine_nx_fast_qpc_note[0])
        log_line( "[INIT] QueryPerformanceCounter %s (fast-qpc)", wine_nx_fast_qpc_note );

#ifdef WINE_NX_AMD64
    if (target_machine != IMAGE_FILE_MACHINE_AMD64)
#endif
    {
        status = runtime_init_process_done( NULL );
        if (status)
        {
            log_line( "[FAIL] init_process_done status=%08x", status );
            park_forever();
        }
    }

    /* With the image mapped, so no thread-local page can be put where it has
     * to go, and before the program runs or makes a thread of its own. */
    if (!low_window_available) hold_thread_local_pages( target_machine == IMAGE_FILE_MACHINE_AMD64 );
    else log_line( "[TLS] kernel TLS stays above 4 GiB; placeholder threads not needed" );
    /* The placeholders fill the thread limit on purpose and are refused at
     * once; from here a creation at the limit waits for a place (horizon.c,
     * __wrap_svcCreateThread). */
    {
        extern int wine_nx_thread_waits_for_place;

        wine_nx_thread_waits_for_place = 1;
    }
    {
        params = runtime_create_process_params( target, &main_nt_name, dos_path, sizeof(dos_path) );
        if (!params)
        {
            log_line( "[FAIL] process parameter allocation" );
            park_forever();
        }
        runtime_init_peb_process( teb, module, params );
        set_load_order_app_name( params->ImagePathName.Buffer );
        log_line( "[PEB] image=%s nt=\\??\\%s", dos_path, dos_path );
        runtime_witcher_install_folder( target );
        runtime_generals_install_path( target );
        runtime_dxhr_settings( target );
        runtime_gog_registry( target );
        runtime_registry_fill_prepare( target );
        runtime_first_run( target );
        runtime_mewgenics_settings( target );
        runtime_report_mesa_shader_cache();
        runtime_opengl_diagnostics( target );
        runtime_re2_settings( target );

#ifdef WINE_NX_AMD64
        if (target_machine == IMAGE_FILE_MACHINE_AMD64)
        {
            BOOL suspend = FALSE;
            extern void wine_nx_start_arm64ec_thread( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );

            status = runtime_prepare_arm64ec();
            if (!status) status = runtime_init_process_done( &suspend );
            log_line( "[AMD64] startup status=%08x", status );
            if (!status && autorun)
            {
                svcSetThreadPriority( CUR_THREAD_HANDLE, 0x3b );
                wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );
                wine_nx_start_arm64ec_thread( (PRTL_THREAD_START_ROUTINE)entry, teb->Peb, suspend, teb );
            }
            park_forever();
        }
#endif
#ifdef WINE_NX_BOX64_INTERPRETER
        if (target_machine == IMAGE_FILE_MACHINE_I386)
        {
            status = runtime_start_wow64( module, entry, params, &main_nt_name, autorun );
            log_line( "[WOW64] startup status=%08x", status );
            park_forever();
        }
#endif
        registered_main = register_module( target, module, view_size, 1 );
        if (registered_main)
        {
            status = wine_nx_loader_bootstrap( &main_nt_name );
            log_line( "[LDR] bootstrap status=%08x", status );
            if (!status)
            {
                ldr_status = wine_nx_loader_fixup_main_imports();
                log_line( "[LDR] fixup_imports status=%08x", ldr_status );
                if (ldr_status && wine_nx_loader_last_import_dll()[0])
                    log_line( "[LDR] last failed import=%s status=%08x",
                              wine_nx_loader_last_import_dll(),
                              wine_nx_loader_last_import_status() );
                if (ldr_status && wine_nx_loader_last_open_path()[0])
                    log_line( "[LDR] last dll open=%s status=%08x",
                              wine_nx_loader_last_open_path(),
                              wine_nx_loader_last_open_status() );
                if (ldr_status && wine_nx_loader_last_export_diag()[0])
                    log_line( "[LDR] export diag=%s", wine_nx_loader_last_export_diag() );
                if (!ldr_status)
                {
                    attach_status = wine_nx_loader_attach_main();
                    log_line( "[LDR] process_attach status=%08x", attach_status );
                }
            }
        }
        log_line( "[READY] PE image is mapped by Wine ntdll; entry=%p", entry );
        if (autorun && !ldr_status && !attach_status)
        {
            log_line( "[RUN] run-entry.txt enabled; jumping to PE entry after Wine loader attach" );
            log_line( "[RUN] entry returned %d", call_pe_entry_point( entry ) );
        }
        else if (autorun)
        {
            /* Nothing will draw now, so the screen goes back to being the only
             * place this can be read without a computer. */
            wine_nx_console_quiet = 0;
            log_line( "[BLOCK] run-entry.txt enabled, but loader status import=%08x attach=%08x",
                      ldr_status, attach_status );
        }
    }

    park_forever();
    return 0;
}
