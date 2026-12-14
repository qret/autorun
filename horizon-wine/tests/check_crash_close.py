#!/usr/bin/env python3
"""The end of a run after a crash in native code, with the crashed thread
stopped while it holds a lock (horizon-wine/source/runtime.c, "A crash in
native code"; stall_watch; sd_cache.c).

Mewgenics: thread 0038 faulted in memcpy inside NtWriteVirtualMemory,
which copies under virtual_mutex, and was parked with the lock held. The crash
watch asked the threads to stop and was to close the process 20 s later if
they did not, but it ran on the stall watch's thread, and that thread went on
to its stall report, which names addresses under virtual_mutex: it waited for
good, the close never came, and the screen stayed still. The note for the
launcher was not written either: fopen allocates, and the heap was refusing
even small allocations.

The real code of that section, of stall_watch, stall_dump, runtime_io_count,
log_lock_bounded, write_line, wine_nx_request_quit and of the SD cache's
probe runs on the host with a second worth 20 ms. A thread takes a lock, calls
wine_nx_native_crash and parks as the exception handler does, and the process
must be closed (svcExitProcess) within STALL_CRASH_STOP and a little, with the
crash's note written, and no stall report started after the crash. The lock is,
by scenario: virtual_mutex (the stall report waits for it), the newlib heap's
(fopen waits for it), none with the heap refusing (fopen fails), the SD cache's
(a flush waits for it), mapping_mutex (the IPC wrappers wait for it unless the
thread says it does its own I/O). A hang ends in alarm(), red. The code of
An earlier build fails the first four; each mutant below must fail at least one.

The crash says memory ran out (the heap's stubs refused 23 and gave the
reserve back), so the low-memory mark beside the game's settings
(low_memory.h, runtime_low_memory_check) must be on the card before the
close too, written by the crash watch straight through the FS service, in
every scenario."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
sd_cache = (root / 'horizon-wine/source/sd_cache.c').read_text()
rules = root / 'horizon-wine/source/stall_rules.h'
low_memory = root / 'horizon-wine/source/low_memory.h'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='crash-close.', dir=os.environ.get('TMPDIR')))

SCENARIOS = ('virtual_mutex', 'heap_lock', 'heap_refuses', 'sd_cache_lock', 'mapping_mutex')


def function(text, head):
    """The definition of the function head names, prototypes skipped."""
    start = text.index(head)
    while ';' in text[start:text.index('{', start)]:
        start = text.index(head, start + 1)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def maybe(text, head):
    return function(text, head) if head in text else ''


def line(text, start):
    i = text.index(start)
    return text[i:text.index('\n', i) + 1]


def section(text):
    start = text.index('/***********************************************************************\n * A crash in native code')
    return text[start:text.index('/* Every thread the program left has to end', start)]


PRELUDE = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SCALE 50   /* a console second is 20 ms here */
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint32_t Result;
typedef uint32_t Handle;
#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
#define FS_MAX_PATH 0x301
enum { FsOpenMode_Read = 1, FsOpenMode_Write = 2, FsOpenMode_Append = 4 };
enum { FsWriteOption_None = 0, FsWriteOption_Flush = 1 };

static int scenario;
static const char *note_path;
static char mark_path[600];
static struct timespec crash_time;
static volatile int crashed_yet, dumps_after_crash;

static double now_s( void )
{
    struct timespec t;

    clock_gettime( CLOCK_MONOTONIC, &t );
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void svcSleepThread( long long ns )
{
    if (ns > 0) usleep( (useconds_t)(ns / 1000 / SCALE) );
}

/* The locks a stopped thread can be holding. */
static pthread_mutex_t virtual_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sd_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;

/* file_pages_native.c: every IPC request is looked at under mapping_mutex
 * unless the thread says the I/O is its own. */
__thread unsigned int wine_nx_file_pages_io;
static void ipc_wrapper( void )
{
    if (wine_nx_file_pages_io) return;
    pthread_mutex_lock( &mapping_mutex );
    pthread_mutex_unlock( &mapping_mutex );
}

/* libnx threads over pthreads. */
typedef struct { pthread_t t; void (*fn)( void * ); void *arg; } Thread;
typedef struct { Thread *t; } Waiter;
static void *thread_entry( void *p ) { Thread *t = p; t->fn( t->arg ); return NULL; }
static Result threadCreate( Thread *t, void (*fn)( void * ), void *arg, void *stack, size_t size, int prio, int core )
{
    (void)stack; (void)size; (void)prio; (void)core;
    t->fn = fn;
    t->arg = arg;
    return 0;
}
static Result threadStart( Thread *t ) { return pthread_create( &t->t, NULL, thread_entry, t ) ? 1 : 0; }
static Result threadClose( Thread *t ) { (void)t; return 0; }
static Waiter waiterForThread( Thread *t ) { Waiter w = { t }; return w; }
static Result waitSingle( Waiter w, u64 ns )
{
    struct timespec t;

    clock_gettime( CLOCK_REALTIME, &t );
    ns /= SCALE;
    t.tv_sec += ns / 1000000000ull;
    t.tv_nsec += ns % 1000000000ull;
    if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
    return pthread_timedjoin_np( w.t->t, NULL, &t ) ? 1 : 0;
}

/* The FS service, straight: a file in the scratch folder. */
typedef struct { int unused; } FsFileSystem;
typedef struct { FILE *f; } FsFile;
static FsFileSystem sdmc;
static int fsdevTranslatePath( const char *path, FsFileSystem **device, char *out )
{
    if (strncmp( path, "sdmc:", 5 )) return -1;
    *device = &sdmc;
    snprintf( out, FS_MAX_PATH, "%s", path + 5 );
    return 0;
}
static const char *host_path( const char *translated )
{
    if (!strcmp( translated, "/Games/Mewgenics/Mewgenics.exe.wine-nx-lowmem.txt" )) return mark_path;
    return strcmp( translated, "/switch/wine/launch-note.txt" ) ? "/dev/null" : note_path;
}
static Result fsFsDeleteFile( FsFileSystem *fs, const char *path ) { (void)fs; ipc_wrapper(); return unlink( host_path( path ) ) ? 1 : 0; }
static Result fsFsCreateFile( FsFileSystem *fs, const char *path, long long size, u32 option )
{
    FILE *f;

    (void)fs; (void)size; (void)option;
    ipc_wrapper();
    if (!(f = (fopen)( host_path( path ), "wx" ))) return 1;
    fclose( f );
    return 0;
}
static Result fsFsOpenFile( FsFileSystem *fs, const char *path, u32 mode, FsFile *file )
{
    (void)fs; (void)mode;
    ipc_wrapper();
    return (file->f = (fopen)( host_path( path ), "r+" )) ? 0 : 1;
}
static Result fsFileWrite( FsFile *file, long long offset, const void *buf, u64 size, u32 option )
{
    (void)option;
    ipc_wrapper();
    fseek( file->f, offset, SEEK_SET );
    return fwrite( buf, 1, size, file->f ) == size ? 0 : 1;
}
static void fsFileClose( FsFile *file ) { ipc_wrapper(); fclose( file->f ); }

/* newlib's fopen: takes the heap's lock to allocate, fails when the heap refuses. */
static FILE *test_fopen( const char *path, const char *mode )
{
    if (scenario == 1) { pthread_mutex_lock( &heap_lock ); pthread_mutex_unlock( &heap_lock ); }
    if (scenario == 2) { errno = ENOMEM; return NULL; }
    if (!strcmp( path, "sdmc:/switch/wine/launch-note.txt" )) path = note_path;
    return (fopen)( path, mode );
}
#define fopen( path, mode ) test_fopen( path, mode )

/* The rest of the runtime. */
typedef struct { u64 addr, size; u32 type, attr, perm, ipc_refcount, device_refcount, padding; } MemoryInfo;
typedef struct { struct { void *UniqueProcess, *UniqueThread; } ClientId; } TEB;
#define HandleToULong( h ) ((unsigned long)(uintptr_t)(h))
#define WINE_NX_RUNTIME_ROOT "sdmc:/switch/wine"
static Result svcQueryMemory( MemoryInfo *info, u32 *page, u64 addr ) { (void)addr; memset( info, 0, sizeof(*info) ); *page = 0; return 1; }
static unsigned int wine_nx_native_heap_refusals( size_t *last ) { *last = 512; return 23; }
static int wine_nx_native_heap_refused_aligned( void ) { return 0; }
static unsigned int wine_nx_native_ballast_given( void ) { return 1; }
/* Vulkan's memory at the crash: 1 GB, so the mark is the graphics' too (low_memory_graphics). */
__attribute__((weak)) unsigned long long wine_nx_vulkan_total_bytes( unsigned long long *in_program )
{ if (in_program) *in_program = 0; return 1ull << 30; }
static int horizon_file_pages_crash_line( char *line, size_t size ) { (void)line; (void)size; return 0; }
static int horizon_cmem_crash_line( char *line, size_t size ) { (void)line; (void)size; return 0; }
static size_t wine_nx_guest_x86_here( const void *teb, char *buf, size_t size ) { (void)teb; (void)buf; (void)size; return 0; }
static void *main_module = (void *)1;
volatile int wine_nx_quit_requested;
static pthread_t log_main_thread;
static int log_main_thread_set;
static FILE *log_file, *game_log_file;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned int runtime_memuse_free_mb = 96, runtime_memuse_largest_mb = 63;
static int runtime_memuse_seen = 1;
static char runtime_program[512] = "C:\\Games\\Mewgenics\\Mewgenics.exe";
static volatile int stall_watch_quit;
static volatile int quit_go;   /* the program's threads never all stop here */
static unsigned int wine_nx_fb_frames;
unsigned int wine_nx_sd_reads, wine_nx_sd_hits, wine_nx_sd_stats, wine_nx_sd_stat_hits;
static unsigned int wine_nx_compositor_frames_fast( void ) { return 0; }

static void log_line( const char *fmt, ... )
{
    va_list args;

    va_start( args, fmt );
    vprintf( fmt, args );
    va_end( args );
    printf( "\n" );
    fflush( stdout );
}
static void wine_nx_runtime_trace( const char *msg ) { log_line( "%s", msg ); }
static void wine_nx_thread_name_self( const char *name ) { (void)name; }   /* thread_profile.c */
static void (*horizon_server_log_waiters)( void (*)( const char * ) );
static unsigned int wine_nx_threads_other( void ) { return 49; }
static unsigned int wine_nx_threads_wake( void ) { return 0; }
static unsigned int wine_nx_threads_unpause( void ) { return 0; }
/* A thread of the program at its quit point: the others never arrive. */
static void wine_nx_quit_point( void ) { svcSleepThread( 8000000000LL ); }

/* thread_profile.c: the report names addresses under virtual_mutex. */
static void wine_nx_threads_report_stalled( void )
{
    if (crashed_yet) dumps_after_crash++;
    pthread_mutex_lock( &virtual_mutex );
    pthread_mutex_unlock( &virtual_mutex );
}

static void wine_nx_sd_cache_flush( void )
{
    pthread_mutex_lock( &sd_cache_mutex );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* The watch file (runtime.c; tests/check_watch_file.py runs it): as nothing. */
static void runtime_watch_begin( void ) {}
static void runtime_watch_look( unsigned int frames, unsigned int noframe_s ) { (void)frames; (void)noframe_s; }
static void runtime_watch_event( char kind, const char *note ) { (void)kind; (void)note; }
static void runtime_watch_before_stall( void ) {}
static void runtime_watch_end( void ) {}

static int closing_ok( void );
static void svcExitProcess( void ) { _exit( closing_ok() ); }
'''

EPILOGUE = r'''
static char expected_note[sizeof(runtime_crash_note) + 1];

static int closing_ok( void )
{
    struct timespec t;
    char note[600] = "", mark[600] = "";
    double seconds;
    FILE *f;

    clock_gettime( CLOCK_MONOTONIC, &t );
    seconds = ((t.tv_sec - crash_time.tv_sec) + (t.tv_nsec - crash_time.tv_nsec) / 1e9) * SCALE;
    if ((f = (fopen)( note_path, "r" )))
    {
        if (!fgets( note, sizeof(note), f )) note[0] = 0;
        fclose( f );
    }
    if ((f = (fopen)( mark_path, "r" )))
    {
        if (!fgets( mark, sizeof(mark), f )) mark[0] = 0;
        fclose( f );
    }
    printf( "low-memory mark: %s", mark[0] ? mark : "(none)\n" );
    printf( "closed %.1f s after the crash; quit asked %d; stall reports after the crash %d; note: %s",
            seconds, wine_nx_quit_requested, dumps_after_crash, note[0] ? note : "(none)\n" );
    fflush( stdout );
    if (!wine_nx_quit_requested) return 4;
    if (seconds > STALL_CRASH_STOP + 6) return 5;
    if (strcmp( note, expected_note )) return 6;
    if (dumps_after_crash) return 7;
    /* The heap refused 23 and gave its reserve back, and the crash says
     * memory ran out: the mark is on the card before the close. */
    if (strcmp( mark, "memory ran out: 0 refusal line(s), 23 heap allocation(s) refused, the 192 MB reserve "
                      "given back 1 time(s), then a crash\n" )) return 8;
    return 0;
}

static void on_alarm( int sig )
{
    static const char text[] = "HUNG: the process was not closed\n";

    (void)sig;
    if (write( 1, text, sizeof(text) - 1 )) {}
    _exit( 2 );
}

static void *stall_thread( void *arg ) { stall_watch( arg ); return NULL; }

static void *crashing_thread( void *arg )
{
    static TEB teb = { { (void *)0x10, (void *)0x38 } };

    (void)arg;
    switch (scenario)
    {
    case 0: pthread_mutex_lock( &virtual_mutex ); break;
    case 1: pthread_mutex_lock( &heap_lock ); break;
    case 3: pthread_mutex_lock( &sd_cache_mutex ); break;
    case 4: pthread_mutex_lock( &mapping_mutex ); break;
    }
    clock_gettime( CLOCK_MONOTONIC, &crash_time );
    crashed_yet = 1;
    /* As __libnx_exception_handler does once nothing handles the fault. */
    wine_nx_native_crash( 0xc00000e8, 0x6796a79ca8ull, 0x7ff2c2fb30ull, &teb );
    for (;;)
    {
        wine_nx_crash_park( &teb );
        svcSleepThread( 1000ULL * 1000ULL * 1000ULL );
    }
    return NULL;
}

int main( int argc, char **argv )
{
    pthread_t stall, crashing;

    if (argc != 4) return 9;
    scenario = atoi( argv[1] );
    note_path = argv[2];
    unlink( note_path );
    snprintf( mark_path, sizeof(mark_path), "%s.lowmem", note_path );
    unlink( mark_path );
    snprintf( runtime_low_memory_mark, sizeof(runtime_low_memory_mark),
              "sdmc:/Games/Mewgenics/Mewgenics.exe.wine-nx-lowmem.txt" );
    if (!(log_file = (fopen)( argv[3], "w" ))) return 9;
    signal( SIGALRM, on_alarm );
    alarm( 5 );   /* 250 console seconds: well past STALL_CRASH_GONE */
    pthread_create( &stall, NULL, stall_thread, NULL );
    START_CRASH_WATCH
    svcSleepThread( 1000000000LL );
    pthread_create( &crashing, NULL, crashing_thread, NULL );
    for (;;)
    {
        svcSleepThread( 100000000LL );
        if (crashed_yet && runtime_crash_note[0] && !expected_note[0])
            snprintf( expected_note, sizeof(expected_note), "%s\n", runtime_crash_note );
    }
}
'''


def source(text, sd_text):
    crash = section(text)
    parts = [PRELUDE,
             f'#include "{rules}"\n',
             line(text, 'static unsigned int log_lines_dropped;'),
             line(text, '#define LAUNCH_NOTE '),
             f'#include "{low_memory}"\n',
             line(text, 'static unsigned int runtime_memory_refusals;'),
             line(text, 'static int runtime_low_memory = 1;'),
             line(text, 'static char runtime_low_memory_mark[1100];'),
             line(text, 'static int runtime_low_memory_dxvk_on;'),
             line(text, 'static int runtime_low_memory_written;'),
             line(text, 'static unsigned int runtime_low_memory_tries;'),
             line(text, 'static int runtime_low_memory_crash;'),
             line(text, 'static unsigned int runtime_low_memory_vulkan[LOW_MEMORY_VULKAN_SAMPLES];'),
             line(text, 'static unsigned int runtime_low_memory_vulkan_count;'),
             line(text, 'static int runtime_low_memory_always;'),
             line(text, 'static int runtime_low_memory_small_said;'),
             function(text, 'static const char *path_basename( const char *path )'),
             function(text, 'static int log_lock_bounded( void )'),
             function(text, 'static int write_line( const char *path, const char *text )'),
             maybe(sd_text, 'int wine_nx_sd_cache_idle('),
             function(text, 'void wine_nx_request_quit( const char *why )'),
             crash,
             function(text, 'static void stall_dump( void )'),
             function(text, 'static unsigned int runtime_io_count( void )'),
             function(text, 'static void stall_watch( void *arg )'),
             EPILOGUE.replace('START_CRASH_WATCH',
                              'start_crash_watch();' if 'static void start_crash_watch( void )' in crash else '')]
    return '\n'.join(parts)


def run(name, text, sd_text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(source(text, sd_text))
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-parameter', '-pthread', '-fsanitize=address,undefined',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    results = {}
    for number, scenario in enumerate(SCENARIOS):
        try:
            done = subprocess.run([str(tree / 'test'), str(number), str(tree / f'note-{number}.txt'),
                                   str(tree / f'log-{number}.txt')], capture_output=True, text=True, timeout=30)
            (tree / f'out-{number}.txt').write_text(done.stdout)
            results[scenario] = (done.returncode, done.stdout.strip().split('\n')[-1])
        except subprocess.TimeoutExpired:
            results[scenario] = (1, 'timed out')
    return results


def show(results):
    for scenario, (code, last) in results.items():
        print(f'  {scenario}: {"ok" if code == 0 else f"FAILS ({code})"}: {last}')


results = run('original', runtime, sd_cache)
show(results)
assert all(code == 0 for code, _ in results.values()), 'the process is not closed after a crash'
# The crash line names the heap that refused last (newlib's, with 345 MB
# free elsewhere).
said = (work / 'original' / 'out-0.txt').read_text()
assert 'memory had probably run out: 23 allocations refused (the last of 512 bytes, by the small heap and its '     'slabs)' in said, said

# Outside the section: the crash watch starts with the runtime and ends before
# the loader takes the process back; the stall watch no longer drives it.
start = runtime.index('static void start_crash_watch( void )')
assert runtime.count('start_crash_watch();') == 1
assert 'stop_crash_watch();' in function(runtime, 'static void stop_log_flusher( void )')
assert 'runtime_crash_watch' not in function(runtime, 'static void stall_watch( void *arg )')
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
assert 'tests/check_crash_close.py' in console

mutants = {
    'the close waits for the card': ('wine_nx_sd_cache_idle( 50 ) && ', ''),
    'the note written through newlib': ('crash_note_write( LAUNCH_NOTE, runtime_crash_note )',
                                        'write_line( LAUNCH_NOTE, runtime_crash_note )'),
    'the stall report taken after a crash': ('if (__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) || '
                                             'wine_nx_quit_requested) continue;', ''),
    'no crash watch of its own': ('    if (R_FAILED( threadCreate( &crash_watch_thread',
                                  '    if (1 || R_FAILED( threadCreate( &crash_watch_thread'),
    'the IPC wrappers let in': ('    wine_nx_file_pages_io = 1;\n', ''),
    'the low-memory mark written through newlib': (
        '    if (card_write_direct( runtime_low_memory_mark, text, translated, line, sizeof(line) ))\n',
        '    if (write_line( runtime_low_memory_mark, text ) + 0 * (translated[0] + line[0]))\n'),
    'the low-memory mark left to the flusher': ('    case STALL_CRASH_ASK_QUIT:\n        runtime_low_memory_check();\n',
                                                '    case STALL_CRASH_ASK_QUIT:\n'),
    'the crash watched from the stall watch again': (
        '        if (++slices % 10 == 0) runtime_crash_watch( 1 );\n',
        '        if (++slices % 10 == 0 && 0) runtime_crash_watch( 1 );\n'),
}
for name, (old, new) in mutants.items():
    text = runtime
    assert text.count(old) == 1, f'mutant does not apply: {name}'
    text = text.replace(old, new)
    if name == 'the crash watched from the stall watch again':
        # The watch back where it was before, after the stall report.
        watch = function(text, 'static void stall_watch( void *arg )')
        moved = watch.replace('            svcSleepThread( 100000000LL );\n',
                              '        {\n'
                              '            svcSleepThread( 100000000LL );\n'
                              '            if (++stall_slices % 10 == 0) runtime_crash_watch( 1 );\n'
                              '        }\n', 1)
        moved = moved.replace('    (void)arg;\n', '    static unsigned int stall_slices;\n\n    (void)arg;\n', 1)
        moved = moved.replace('if (__atomic_load_n( &runtime_crash_pending, __ATOMIC_ACQUIRE ) || '
                              'wine_nx_quit_requested) continue;', '')
        assert moved != watch
        text = text.replace(watch, moved)
    results = run(name.replace(' ', '-'), text, sd_cache)
    failed = [scenario for scenario, (code, _) in results.items() if code]
    assert failed, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name} ({", ".join(failed)})')
print(f'Crash close check passed; scratch in {work}')
