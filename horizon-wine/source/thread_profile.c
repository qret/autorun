/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Where the CPU goes, without verbose traces. Threads register their kernel
 * handles as they start: Wine threads in ntdll's start_thread, the main thread
 * in runtime_start_wow64 and server connection threads in horizon.c. Each
 * [PROGRESS] report then adds a [THREADS] line with every thread's share of a
 * core over the interval, from the kernel's tick count, and the core it is on,
 * and a [SERVER] line with the time spent in round trips to Wine's server.
 *
 * With sdmc:/switch/wine/profile.txt, a sampler also pauses the busiest threads
 * every 2 ms, reads where they are and lets them run again. [PROF] lines split
 * each one's time between translated x86 code (named by module), ARM64 PE
 * modules (wow64.dll's thunks, ntdll.dll), the runtime's own code (Mesa, Wine's
 * unix side, the dynarec's helpers) and system calls (by svc number and the
 * caller of libnx's stub), and name the calls that led to each native or
 * system call sample: in the runtime, and in the x86 code the thread came from.
 * Runtime addresses are offsets into wine-nx-runtime.elf. Samples count whether
 * the thread was running or blocked.
 *
 * Under FEX translated code sits in its code cache, which names no module: a
 * sample there is put down to the guest instruction from FEX's state for the
 * thread -- the block it last entered and that block's RIP entries
 * (thread_profile.h, nx_prof_fex_where) -- and counted as x86 by its module;
 * a [PROF] FEX line says how many were exact and what stayed unnamed.
 *
 * While a thread is paused the sampler allocates nothing and takes no lock, so
 * the paused thread cannot hold up its own resumption.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "thread_profile.h"
#include "core_spread.h"
#include "core_place.h"
#include "horizon_sync_lock.h"

#define NX_PROF_MAX_THREADS  128
#define WINE_NX_STOP_SUSPEND 1
#define WINE_NX_STOP_END     2
#define WINE_NX_STOP_KERNEL  4
#define WINE_NX_STOP_HELD    8
#define WINE_NX_STOP_LEAVING 16
#define WINE_NX_STOP_GONE    32
#define NX_PROF_TARGETS      4
#define NX_PROF_PERIOD_NS    2000000
#define NX_PROF_MIN_PERMILLE 30  /* sample threads that used at least 3% of a core */
#define NX_PROF_DEPTH        8
#define NX_PROF_LINE         1000
#define NX_PROF_MAX_REQUESTS 1024

extern void wine_nx_runtime_trace( const char *msg );
extern int wine_nx_box64_pc_to_x86( uintptr_t pc, uintptr_t *x86 ) __attribute__((weak));
extern int wine_nx_image_at( const void *addr, void **base, char *name, size_t size ) __attribute__((weak));
extern int wine_nx_image_at_try( const void *addr, void **base, char *name, size_t size ) __attribute__((weak));
extern char __end__[];
/* dlls/ntdll/unix/server.c: round trips to the in-process server by request. */
extern unsigned int wine_nx_server_request_count __attribute__((weak));
extern unsigned int wine_nx_server_calls[] __attribute__((weak));
extern unsigned long long wine_nx_server_ticks[] __attribute__((weak));
extern const char *wine_nx_server_names[] __attribute__((weak));
/* dlls/ntdll/unix/horizon.c: the server's object lock and NtGetCurrentProcessorNumber. */
extern struct nx_sync_lock_stats wine_nx_sync_lock_stats __attribute__((weak));
extern struct nx_sock_poll_stats wine_nx_sock_poll_stats __attribute__((weak));
extern unsigned long long wine_nx_processor_number_calls __attribute__((weak));
/* ... how its waits slept and were woken, and whether targeted wakes are on. */
extern struct nx_sync_wake_stats wine_nx_sync_wake_stats __attribute__((weak));
extern int horizon_sync_targeted_wakes __attribute__((weak));
extern int horizon_fast_sync_enabled __attribute__((weak));
/* ... and its fast waits (horizon_sync_fast.h): whether on, and what they did. */
extern int horizon_sync_fast_enabled __attribute__((weak));
extern struct nx_sync_fast_stats wine_nx_sync_fast_stats __attribute__((weak));

enum nx_shader_affinity
{
    NX_SHADER_AFFINITY_NONE,
    NX_SHADER_AFFINITY_WORKER,
    NX_SHADER_AFFINITY_PIPELINE,
};

struct nx_prof_thread
{
    Handle handle;  /* 0: free */
    unsigned int tid;
    char kind;
    int parked;     /* stopped at a quit point, waiting to hear whether to end */
    s32 core;       /* as the thread saw itself when it registered */
    int fixed;      /* the program chose its cores */
    int helper;
    int migratable;
    int spread;                 /* a graphics worker taken off core 3 (core_spread.h) */
    int spilled;                /* a busy thread put on core 3 while cores 0-2 were full (core_spread.h) */
    unsigned int spill_load;    /* ... its load then: back from core 3 only when it gets less there */
    int main;                   /* the game's main thread: the first Wine thread registered */
    unsigned int spread_hold;   /* balancer rounds before it moves again */
    int boost;                  /* who sets its priority now (horizon_sync_lock.h) */
    char name[32];
    uint64_t start;             /* its entry point, for a thread without a name (wine_nx_thread_note_start) */
    s32 app_core, app_priority;
    u64 app_mask;
    uint64_t teb;
    uint64_t last_ticks, balance_ticks;
    volatile int stop[2];
    const void * volatile frame;
    const void * volatile changed_contexts;
    uint64_t end_since;         /* system tick when it was asked to end */
    unsigned int end_reports;   /* [TERMINATE] still running lines given for it */
    size_t stack;               /* the native stack libnx took from the heap for it ([MEMUSE]) */
    uint64_t core_looked;       /* system tick of its last look at its core (core_note) */
    unsigned int core_seen[NX_PROF_CORES];      /* its looks by core: written by the thread alone */
    unsigned int core_reported[NX_PROF_CORES];  /* core_seen at the last [THREADS] line */
    /* Its system calls, sampled 1 in 64 by 64 (signal_arm64.c,
     * wine_nx_do_syscall, through wine_nx_thread_syscalls), and the count at
     * the last [THREADS] line: sc=. Written by the thread alone. */
    unsigned int syscalls, syscalls_reported;
    unsigned int core_measured[NX_PROF_CORES];  /* ... and at the last round of spread_measure */
    uint64_t cores_ticks;       /* its tick count at the last round of spread_measure */
    int seen_core;              /* the core it was seen on most in the last round, -1 (spread_ours) */
    /* Shared cores (core_place.h): its smoothed load and runs, and its own
     * core plus one, 0 for none. */
    unsigned int place_smooth, place_high, place_low, place_hold;
    int place_own;
    /* Its own core opened to the others (nx_place_open_round), and whether
     * the placement raised it to 58 for that and owes it its 59 back. */
    int place_open, place_raised;
    /* The program's sound (thread_profile.h, NX_AUDIO_*): NX_AUDIO_WRITER
     * set by the thread itself, the rest by the report; never cleared. And
     * whether its [AUDIO] line was said. */
    unsigned int audio;
    int audio_said;
};

/* horizon.c: a moved Wine thread's server connection thread follows it. */
extern void horizon_follow_thread_cores( void *teb, unsigned int mask ) __attribute__((weak));
/* horizon.c: affinity-all-cores-free; and how many such requests came, for [PHYSX]. */
extern int wine_nx_affinity_all_cores_free __attribute__((weak));
static unsigned int affinity_all_cores;
static __thread int affinity_fixed;
int wine_nx_balance_enabled = 1;
static int four_cores_enabled;
static int spread_enabled = 1;
/* runtime.c registers the main thread before it enters Wine's loader, so
 * before the program can start any other thread. */
static int main_registered;

struct nx_prof_row
{
    Handle handle;
    unsigned int tid, permille;
    char kind;
    s32 core;
    u64 mask;
    unsigned int seen[NX_PROF_CORES];  /* looks by core over the interval (core_note) */
    unsigned int syscalls;             /* its system calls over the interval, sampled */
    unsigned int audio;                /* the program's sound (NX_AUDIO_*) */
    char name[32];
    uint64_t start;
    uint64_t teb;
};

struct nx_prof_target
{
    Handle handle;  /* 0: none */
    unsigned int tid;
    char kind;
    uint64_t teb;
    uint32_t samples, missed;
    uint32_t kinds[NX_PROF_KINDS];
    uint32_t fex[NX_PROF_FEX_WAYS];  /* samples in FEX's reach, by how they were put down (fex_sample) */
    struct nx_prof_table tables[NX_PROF_TABLES];
};

static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];
/* Held by the sampler for a round of samples, by the report and by threads
 * leaving; registry_mutex is never taken while holding it. */
static pthread_mutex_t profile_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_target targets[NX_PROF_TARGETS];
static int profiling;
/* The runtime's image: __start__ is an absolute 0, so the base comes from the
 * kernel's view of the code mapping. */
static uintptr_t runtime_base, runtime_end;

__thread volatile int *wine_nx_stop_word;
__thread unsigned int *wine_nx_thread_syscalls;
__thread const void *wine_nx_kernel_frame;
static __thread struct nx_prof_thread *self_thread;

extern int horizon_futex_wait( const int *addr, int value, long long timeout_ns );

extern Result __real_svcSetThreadCoreMask( Handle handle, s32 core, u32 mask );

/* libnx gives new pthreads every permitted core. Only graphics opt into core 3. */
Result __wrap_svcSetThreadCoreMask( Handle handle, s32 core, u32 mask )
{
    if (core == 3) core = -1;
    return __real_svcSetThreadCoreMask( handle, core, mask & ~8u );
}

/* The lock boost (horizon_sync_lock.h): every libnx mutex and condition
 * variable that has to wait in the kernel goes through svcArbitrateLock or
 * svcWaitProcessWideKeyAtomic, wrapped here at link time. On unless a game's
 * settings say lock-boost=0. */
static int lock_boost_enabled;
struct nx_lock_boost_stats wine_nx_lock_boost_stats;
/* [SYNC] wakes: the lock waits by the waiting thread's priority, from when a
 * game starts (wine_nx_lock_boost_configure); before that a wait is only
 * counted in waits, as it always was. A thread reads its priority on its
 * first wait and again every NX_LOCK_WAIT_PRIORITY_EVERY waits. */
static int lock_waits_by_priority;
static __thread unsigned int lock_wait_reads;
static __thread int lock_wait_bucket;

void wine_nx_lock_boost_configure( int enabled )
{
    u64 priorities = 0;

    /* A process whose main.npdm does not allow 58 never gets it. */
    if (enabled && (R_FAILED( svcGetInfo( &priorities, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0 ) ) ||
                    !(priorities & (1ull << NX_LOCK_BOOST_TO))))
    {
        wine_nx_runtime_trace( "[SYNC] lock boost unavailable: this process may not use priority 58" );
        enabled = 0;
    }
    else wine_nx_runtime_trace( enabled ? "[SYNC] lock boost on: a thread at priority 59 waits for a lock at 58 "
                                          "(lock-boost=0 turns it off)"
                                        : "[SYNC] lock boost off (lock-boost=0)" );
    __atomic_store_n( &lock_boost_enabled, enabled, __ATOMIC_RELAXED );
    __atomic_store_n( &lock_waits_by_priority, 1, __ATOMIC_RELAXED );
}

/* One wait more, and once a game runs, one more under its thread's priority:
 * read before any boost, so a boosted wait counts under its own 59. */
static inline __attribute__((always_inline)) void lock_wait_counted( void )
{
    s32 priority;

    __atomic_add_fetch( &wine_nx_lock_boost_stats.waits, 1, __ATOMIC_RELAXED );
    if (!__atomic_load_n( &lock_waits_by_priority, __ATOMIC_RELAXED )) return;
    if (!(lock_wait_reads++ % NX_LOCK_WAIT_PRIORITY_EVERY))
        lock_wait_bucket = R_SUCCEEDED( svcGetThreadPriority( &priority, CUR_THREAD_HANDLE ) )
                           ? nx_lock_wait_bucket( priority ) : NX_LOCK_WAIT_OTHER;
    __atomic_add_fetch( &wine_nx_lock_boost_stats.by_priority[lock_wait_bucket], 1, __ATOMIC_RELAXED );
}

/* Before a wait for a lock: 1 if the thread now waits at 58. Nothing here may
 * take a lock. The word is claimed before the priority is read, or the
 * balancer could give 63 in between and the wait take it for 59. A thread the
 * profiler does not know (self_thread NULL), one of Mesa's say, is never given
 * a priority by the balancer and needs no claim. */
static inline __attribute__((always_inline)) int lock_boost_begin( void )
{
    struct nx_prof_thread *thread = self_thread;
    int enabled = __atomic_load_n( &lock_boost_enabled, __ATOMIC_RELAXED );
    s32 priority;

    lock_wait_counted();
    /* A server thread runs at 57 and could at most be lent a higher one: it is
     * never at 59, so reading its priority on each wait only cost a system
     * call -- 25,000 a second in RE2's menu. */
    if (thread && thread->kind == 's') return 0;
    if (!enabled) return 0;
    if (thread && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_WAITING )) return 0;
    if (R_FAILED( svcGetThreadPriority( &priority, CUR_THREAD_HANDLE ) ) ||
        !nx_lock_boost_wanted( enabled, priority ) ||
        R_FAILED( svcSetThreadPriority( CUR_THREAD_HANDLE, NX_LOCK_BOOST_TO ) ))
    {
        if (thread) nx_lock_boost_release( &thread->boost );
        return 0;
    }
    __atomic_add_fetch( &wine_nx_lock_boost_stats.boosted, 1, __ATOMIC_RELAXED );
    return 1;
}

/* The wait is over: the thread holds the lock, or gave up on a timeout. */
static inline __attribute__((always_inline)) void lock_boost_end( int boosted )
{
    struct nx_prof_thread *thread = self_thread;

    if (!boosted) return;
    svcSetThreadPriority( CUR_THREAD_HANDLE, NX_LOCK_BOOST_FROM );
    if (thread) nx_lock_boost_release( &thread->boost );
}

extern Result __real_svcArbitrateLock( u32 owner, u32 *addr, u32 self );
extern Result __real_svcWaitProcessWideKeyAtomic( u32 *key, u32 *tag, u32 self, u64 timeout );

static inline __attribute__((always_inline)) Result lock_boost_arbitrate_lock( u32 owner, u32 *addr, u32 self )
{
    int boosted = lock_boost_begin();
    Result rc = __real_svcArbitrateLock( owner, addr, self );

    lock_boost_end( boosted );
    return rc;
}

static inline __attribute__((always_inline)) Result lock_boost_wait_key( u32 *key, u32 *tag, u32 self, u64 timeout )
{
    int boosted = lock_boost_begin();
    Result rc = __real_svcWaitProcessWideKeyAtomic( key, tag, self, timeout );

    lock_boost_end( boosted );
    return rc;
}

/* The two calls are wrapped where the program's memory is kept resident around
 * them -- swap_native.c in the SD swap's build, file_pages_native.c in every
 * other -- and those wrappers call these. */
Result wine_nx_lock_boost_arbitrate_lock( u32 owner, u32 *addr, u32 self )
{
    return lock_boost_arbitrate_lock( owner, addr, self );
}

Result wine_nx_lock_boost_wait_key( u32 *key, u32 *tag, u32 self, u64 timeout )
{
    return lock_boost_wait_key( key, tag, self, timeout );
}

int wine_nx_four_cores_available( void )
{
    u64 cores, priorities;

    return R_SUCCEEDED( svcGetInfo( &cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) ) &&
           R_SUCCEEDED( svcGetInfo( &priorities, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0 ) ) &&
           nx_thread_helper_available( cores, priorities );
}

void wine_nx_thread_configure_cores( int enabled )
{
    four_cores_enabled = enabled && wine_nx_four_cores_available();
    wine_nx_runtime_trace( four_cores_enabled ? "[CORES] graphics workers may use core 3 at priority 63" :
                           enabled ? "[CORES] core 3 unavailable; reinstall the Autorun forwarder and restart" :
                                     "[CORES] application cores 0-2" );
}

/* thread-spread=0 in a game's settings: the balancer alone, as before. */
void wine_nx_thread_configure_spread( int enabled )
{
    spread_enabled = enabled;
    wine_nx_runtime_trace( enabled ? "[CORES] thread spread on: graphics workers leave core 3 while cores 0-2 have "
                                     "room, busy neighbours are moved apart, a busy thread spills onto core 3 "
                                     "while cores 0-2 are full"
                                   : "[CORES] thread spread off (thread-spread=0)" );
}

static int offload_claimed_locked( struct nx_prof_thread *thread )
{
    if (R_FAILED( svcGetThreadCoreMask( &thread->app_core, &thread->app_mask, thread->handle ) ) ||
        R_FAILED( svcGetThreadPriority( &thread->app_priority, thread->handle ) )) return -1;
    if (thread->kind == 'w') thread->app_priority = nx_lock_boost_base( thread->app_priority );
    if (R_FAILED( __real_svcSetThreadCoreMask( thread->handle, 3, 8 ) )) return -1;
    if (R_FAILED( svcSetThreadPriority( thread->handle, 63 ) ))
    {
        svcSetThreadCoreMask( thread->handle, thread->app_core, thread->app_mask );
        return -1;
    }
    thread->helper = 1;
    return 1;
}

/* A thread waiting for a lock at 58 (the lock boost) is not moved this time. */
static int offload_thread_locked( struct nx_prof_thread *thread )
{
    int moved;

    if (!four_cores_enabled || thread->fixed || thread->helper) return 0;
    if (!nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_SETTING )) return -1;
    moved = offload_claimed_locked( thread );
    nx_lock_boost_release( &thread->boost );
    return moved;
}

static int restore_claimed_locked( struct nx_prof_thread *thread, s32 core, u32 mask )
{
    if (thread->helper && R_FAILED( svcSetThreadPriority( thread->handle, thread->app_priority ) )) return 0;
    if (R_FAILED( svcSetThreadCoreMask( thread->handle, core, mask ) ))
    {
        if (thread->helper) svcSetThreadPriority( thread->handle, 63 );
        return 0;
    }
    thread->helper = 0;
    thread->migratable = NX_SHADER_AFFINITY_NONE;
    if (thread->teb && &horizon_follow_thread_cores)
        horizon_follow_thread_cores( (void *)(uintptr_t)thread->teb, mask );
    return 1;
}

/* A helper runs at 63 and is not boosted, but it is at its old priority for
 * a moment before its cores change back, and at 63 again if they cannot. */
static int restore_thread_locked( struct nx_prof_thread *thread, s32 core, u32 mask )
{
    int helper = thread->helper, restored;

    if (helper && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_SETTING )) return 0;
    restored = restore_claimed_locked( thread, core, mask );
    if (helper) nx_lock_boost_release( &thread->boost );
    return restored;
}

static int migrate_shader_locked( struct nx_prof_thread *thread )
{
    u64 mask, previous_mask;
    s32 previous_core;

    if (thread->fixed || thread->migratable) return 0;
    if (R_FAILED( svcGetInfo( &mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) ) || !(mask &= 7) ||
        R_FAILED( svcGetThreadCoreMask( &previous_core, &previous_mask, thread->handle ) ) ||
        R_FAILED( svcSetThreadCoreMask( thread->handle, -1, mask ) )) return -1;
    thread->app_core = previous_core;
    thread->app_mask = previous_mask;
    thread->migratable = NX_SHADER_AFFINITY_WORKER;
    if (thread->teb && &horizon_follow_thread_cores)
        horizon_follow_thread_cores( (void *)(uintptr_t)thread->teb, mask );
    return (int)mask;
}

unsigned int wine_nx_thread_pipeline_begin( void )
{
    Handle handle = threadGetCurHandle();
    unsigned int i, token = 0;

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];
        int moved;

        if (thread->handle != handle || thread->kind != 'w') continue;
        if (thread->helper) break;
        if ((moved = migrate_shader_locked( thread )) > 0)
        {
            thread->migratable = NX_SHADER_AFFINITY_PIPELINE;
            token = i + 1;
        }
        break;
    }
    pthread_mutex_unlock( &registry_mutex );
    return token;
}

void wine_nx_thread_pipeline_end( unsigned int token )
{
    struct nx_prof_thread *thread;
    int restored = 1;

    if (!token || token > NX_PROF_MAX_THREADS) return;
    pthread_mutex_lock( &registry_mutex );
    thread = &registry[token - 1];
    if (thread->handle == threadGetCurHandle() && thread->migratable == NX_SHADER_AFFINITY_PIPELINE)
    {
        /* Shared cores (core_place.h): where the placement has it now -- its
         * own core, kept through the compile, or the shared ones -- not the
         * cores it had at the start, which another thread may own since. */
        unsigned int shared = wine_nx_thread_shared_cores();
        s32 core = thread->app_core;
        u32 mask = thread->app_mask;

        if (shared && !thread->fixed)
        {
            mask = thread->place_own ? 1u << (thread->place_own - 1) : shared;
            if (core < 0 || !(mask & (1u << core))) core = __builtin_ctz( mask );
        }
        restored = restore_thread_locked( thread, core, mask );
    }
    pthread_mutex_unlock( &registry_mutex );
    if (!restored) wine_nx_runtime_trace( "[CORES] Vulkan compilation: could not restore affinity" );
}

void wine_nx_thread_set_name( unsigned int tid, const char *name )
{
    char line[128] = "";
    unsigned int i;

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];
        int moved;

        if (!thread->handle || thread->kind != 'w' || thread->tid != tid) continue;
        if ((thread->helper && !nx_thread_graphics_worker( name )) ||
            (thread->migratable && !nx_thread_shader_worker( name )))
            if (!restore_thread_locked( thread, thread->app_core, thread->app_mask )) break;
        snprintf( thread->name, sizeof(thread->name), "%s", name );
        if (nx_thread_shader_worker( name ))
        {
            if (thread->migratable == NX_SHADER_AFFINITY_PIPELINE)
                thread->migratable = NX_SHADER_AFFINITY_WORKER;
            if ((moved = migrate_shader_locked( thread )) > 0)
                snprintf( line, sizeof(line), "[CORES] %u %s: affinity %#x, priority unchanged", tid, name, moved );
            else if (moved < 0)
                snprintf( line, sizeof(line), "[CORES] %u %s: could not change shader affinity", tid, name );
        }
        else if (nx_thread_graphics_worker( name ))
        {
            /* One the spread took off core 3 stays where it was put. */
            if (!thread->spread && (moved = offload_thread_locked( thread )))
                snprintf( line, sizeof(line), "[CORES] %u %s: %s", tid, name,
                          moved > 0 ? "core 3, priority 63" : "could not offload graphics worker" );
        }
        break;
    }
    pthread_mutex_unlock( &registry_mutex );
    if (line[0]) wine_nx_runtime_trace( line );
}

void wine_nx_thread_set_affinity( unsigned int tid, unsigned int mask )
{
    unsigned int i;
    u64 allowed;
    int all, whole;

    mask &= 7;
    if (!mask) return;
    /* Every core the process has is no request (horizon.c,
     * wine_nx_affinity_all_cores_free): the thread is the placement's and
     * the balancer's again, which give it cores at their next round, where
     * before this it stayed on all of them at ideal core 0 for good. One the
     * program pinned to fewer before -- a main thread timed on core 0 --
     * is freed too, as Windows would let it run anywhere now. */
    all = R_SUCCEEDED( svcGetInfo( &allowed, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) ) && mask == (allowed & 7);
    whole = all && &wine_nx_affinity_all_cores_free && wine_nx_affinity_all_cores_free;
    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];

        if (!thread->handle || thread->kind != 'w' || thread->tid != tid) continue;
        if (all) __atomic_fetch_add( &affinity_all_cores, 1, __ATOMIC_RELAXED );
        if (whole) thread->fixed = 0;
        else if (restore_thread_locked( thread, __builtin_ctz( mask ), mask ))
            thread->fixed = 1;
        break;
    }
    pthread_mutex_unlock( &registry_mutex );
}

static uint64_t thread_ticks( Handle handle )
{
    static u32 info = InfoType_ThreadTickCount;
    u64 ticks;

    if (R_SUCCEEDED( svcGetInfo( &ticks, info, handle, UINT64_MAX ) )) return ticks;
    /* Before 13.0.0 the kernel numbers it differently. */
    if (info == InfoType_ThreadTickCount &&
        R_SUCCEEDED( svcGetInfo( &ticks, InfoType_ThreadTickCountDeprecated, handle, UINT64_MAX ) ))
    {
        info = InfoType_ThreadTickCountDeprecated;
        return ticks;
    }
    return 0;
}

/* The stack libnx allocated for the calling thread, 0 for one its creator
 * gave: a Wine thread's is kernel_stack_size, 1 MB (unix_private.h), taken
 * from the heap by threadCreate beside its reent and TLS. */
static size_t nx_thread_own_stack( void )
{
    Thread *self = threadGetSelf();

    return self && self->owns_stack_mem ? self->stack_sz : 0;
}

/* For [MEMUSE] (runtime.c): the native stacks of the threads listed here --
 * the program's, the server's connection threads and the compositor; the
 * GPU driver's, the audio's and the runtime's own are not -- and how many. */
size_t wine_nx_thread_stack_bytes( unsigned int *threads )
{
    size_t bytes = 0;
    unsigned int i, count = 0;

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        if (!registry[i].handle) continue;
        bytes += registry[i].stack;
        count++;
    }
    pthread_mutex_unlock( &registry_mutex );
    *threads = count;
    return bytes;
}

/* The calling thread's Windows id, 0 for one the profiler does not know: for
 * a line said from its own fault handler (fex_exceptions.c), to be found in
 * [THREADS] and [STALL]. */
unsigned int wine_nx_thread_self_tid( void )
{
    struct nx_prof_thread *thread = self_thread;

    return thread ? thread->tid : 0;
}

void wine_nx_thread_register( char kind, unsigned int tid, void *teb )
{
    Handle handle = threadGetCurHandle();
    unsigned int i, slot = NX_PROF_MAX_THREADS;
    s32 core = -1;
    u64 mask;

    if (R_FAILED( svcGetThreadCoreMask( &core, &mask, CUR_THREAD_HANDLE ) )) core = -1;
    pthread_mutex_lock( &registry_mutex );
    /* A handle still listed belonged to a thread that ended without saying so. */
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        if (registry[i].handle == handle) break;
        if (!registry[i].handle && slot == NX_PROF_MAX_THREADS) slot = i;
    }
    if (i < NX_PROF_MAX_THREADS) slot = i;
    if (slot < NX_PROF_MAX_THREADS)
    {
        memset( &registry[slot], 0, sizeof(registry[slot]) );
        registry[slot].handle = handle;
        registry[slot].tid = tid;
        registry[slot].kind = kind;
        registry[slot].core = core;
        registry[slot].teb = (uintptr_t)teb;
        registry[slot].fixed = affinity_fixed;
        registry[slot].seen_core = -1;  /* not seen yet: not core 0 */
        registry[slot].last_ticks = registry[slot].balance_ticks = registry[slot].cores_ticks = thread_ticks( handle );
        registry[slot].stack = nx_thread_own_stack();
        if (kind == 'w' && !main_registered) registry[slot].main = main_registered = 1;
        wine_nx_stop_word = registry[slot].stop;
        wine_nx_thread_syscalls = &registry[slot].syscalls;
        self_thread = &registry[slot];
        if (kind == 'c')
        {
            snprintf( registry[slot].name, sizeof(registry[slot].name), "compositor" );
            offload_thread_locked( &registry[slot] );
        }
    }
    pthread_mutex_unlock( &registry_mutex );
}

/* The thread's entry point. A thread the program never named shows in
 * [THREADS] by the module it starts in: in a Mafia II log the busy "44w"
 * was FMOD's mixer, found only by reading its stack by hand. A WOW64 thread's
 * entry is the program's x86 one, as Wine was given it. */
void wine_nx_thread_note_start( const void *start )
{
    if (self_thread) __atomic_store_n( &self_thread->start, (uintptr_t)start, __ATOMIC_RELAXED );
}

/* audio_unix.c, under its lock, for every buffer written: no lock here, and
 * the store only once. */
void wine_nx_thread_note_audio( void )
{
    struct nx_prof_thread *thread = self_thread;

    if (thread && !(__atomic_load_n( &thread->audio, __ATOMIC_RELAXED ) & NX_AUDIO_WRITER))
        __atomic_fetch_or( &thread->audio, NX_AUDIO_WRITER, __ATOMIC_RELAXED );
}

unsigned int wine_nx_threads_wake( void )
{
    Handle self = threadGetCurHandle();
    unsigned int i, woken = 0;

    /* No lock: a thread ending while this runs leaves a handle that is simply
     * refused, and waiting on a thread that is being told to end would not do. */
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        Handle handle = registry[i].handle;

        if (!handle || handle == self) continue;
        if (R_SUCCEEDED( svcCancelSynchronization( handle ) )) woken++;
        /* A thread held in a system call waits on its stop word, which no
         * cancel reaches (wait_while_held). */
        svcSignalToAddress( (void *)&registry[i].stop[0], SignalType_Signal, 0, -1 );
    }
    return woken;
}

/* A quit: threads the server paused through the kernel for SuspendThread
 * (wine_nx_thread_pause) never run again unless someone resumes them, and the
 * thread that would has stopped. They go on to their next system call, where
 * their stop word, which still says suspended, holds them and wait_while_held
 * takes them to the quit point. Returns how many were paused. */
unsigned int wine_nx_threads_unpause( void )
{
    Handle self = threadGetCurHandle();
    unsigned int i, count = 0;

    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        Handle handle = registry[i].handle;

        if (!handle || handle == self || registry[i].kind == 'c') continue;
        if (R_SUCCEEDED( svcSetThreadActivity( handle, ThreadActivity_Runnable ) )) count++;
    }
    return count;
}

/* A thread says it has stopped where it can be ended, or has gone back to work. */
void wine_nx_thread_parked( int parked )
{
    Handle handle = threadGetCurHandle();
    unsigned int i;

    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
        if (registry[i].handle == handle) registry[i].parked = parked;
}

unsigned int wine_nx_threads_program( void )
{
    Handle self = threadGetCurHandle();
    unsigned int i, count = 0;

    /* The presenter is the runtime's own and is stopped separately; everything
     * else belongs to the program that is being closed. */
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
        if (registry[i].handle && registry[i].handle != self && registry[i].kind != 'c') count++;
    return count;
}

unsigned int wine_nx_threads_other( void )
{
    Handle self = threadGetCurHandle();
    unsigned int i, count = 0;

    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
        if (registry[i].handle && registry[i].handle != self) count++;
    return count;
}

static void thread_name_ended( Handle handle, unsigned int tid, char kind );

void wine_nx_thread_unregister( void )
{
    Handle handle = threadGetCurHandle();
    unsigned int i;

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
        if (registry[i].handle == handle)
        {
            thread_name_ended( handle, registry[i].tid, registry[i].kind ? registry[i].kind : '?' );
            __atomic_fetch_or( &registry[i].stop[0], WINE_NX_STOP_GONE, __ATOMIC_SEQ_CST );
            svcSignalToAddress( (void *)&registry[i].stop[0], SignalType_Signal, 0, -1 );
            registry[i].handle = 0;
        }
    wine_nx_stop_word = NULL;
    wine_nx_thread_syscalls = NULL;
    self_thread = NULL;
    pthread_mutex_unlock( &registry_mutex );
    pthread_mutex_lock( &profile_mutex );
    for (i = 0; i < NX_PROF_TARGETS; i++)
        if (targets[i].handle == handle) targets[i].handle = 0;
    pthread_mutex_unlock( &profile_mutex );
}

static int in_runtime( uint64_t address )
{
    return address - runtime_base < runtime_end - runtime_base;
}

int wine_nx_thread_stop_request( const void *teb, unsigned int tid, int set, int clear, int code, Handle *handle )
{
    unsigned int i;
    int found = 0;

    if (!teb) return 0;
    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS && !found; i++)
    {
        struct nx_prof_thread *thread = &registry[i];

        if (!thread->handle || thread->teb != (uintptr_t)teb || thread->tid != tid) continue;
        if ((set & WINE_NX_STOP_END) && !(__atomic_load_n( &thread->stop[0], __ATOMIC_SEQ_CST ) & WINE_NX_STOP_END))
        {
            thread->end_since = armGetSystemTick();
            thread->end_reports = 0;
        }
        if (set & WINE_NX_STOP_END) thread->stop[1] = code;
        if (set) __atomic_fetch_or( &thread->stop[0], set, __ATOMIC_SEQ_CST );
        if (clear) __atomic_fetch_and( &thread->stop[0], ~clear, __ATOMIC_SEQ_CST );
        svcSignalToAddress( (void *)&thread->stop[0], SignalType_Signal, 0, -1 );
        if (handle) *handle = thread->handle;
        found = 1;
    }
    pthread_mutex_unlock( &registry_mutex );
    return found;
}

static int stop_state( struct nx_prof_thread *thread )
{
    return __atomic_load_n( &thread->stop[0], __ATOMIC_SEQ_CST );
}

static void stop_signal( struct nx_prof_thread *thread )
{
    svcSignalToAddress( (void *)&thread->stop[0], SignalType_Signal, 0, -1 );
}

/* runtime.c: a return to the launcher under way, and where a thread stops for it. */
extern volatile int wine_nx_quit_requested;
void wine_nx_quit_point( void );

static void wait_while_held( struct nx_prof_thread *thread )
{
    int state;

    while (((state = stop_state( thread )) & WINE_NX_STOP_HELD) && !(state & WINE_NX_STOP_END))
    {
        /* A quit ends every thread of the program, the held ones too: no
         * resume comes for them once the thread that suspended them has
         * stopped. Megabonk's garbage collector had seven threads held when
         * the game ended; the quit waited 5 s for them and the console went
         * to the HOME menu instead of the launcher. The quit point returns
         * when the quit is given up, and the thread is held again. */
        if (__atomic_load_n( &wine_nx_quit_requested, __ATOMIC_SEQ_CST ))
        {
            wine_nx_quit_point();
            continue;
        }
        horizon_futex_wait( (const int *)&thread->stop[0], state, -1 );
    }
}

static const void *take_changed( struct nx_prof_thread *thread )
{
    if (!__atomic_load_n( &thread->changed_contexts, __ATOMIC_ACQUIRE )) return NULL;
    return __atomic_exchange_n( &thread->changed_contexts, NULL, __ATOMIC_SEQ_CST );
}

/* Where the calling thread runs, at a system call and once a millisecond at
 * most (thread_profile.h, NX_PROF_CORES): a clock read otherwise, and no lock
 * ever. Only the thread itself writes its counts. */
#define NX_CORE_LOOK_TICKS 19200  /* 1 ms of the 19.2 MHz system clock */

static inline __attribute__((always_inline)) void core_note( struct nx_prof_thread *thread )
{
    uint64_t now = armGetSystemTick();
    u32 core;

    if (now - thread->core_looked < NX_CORE_LOOK_TICKS) return;
    thread->core_looked = now;
    core = svcGetCurrentProcessorNumber();
    if (core < NX_PROF_CORES)
        __atomic_store_n( &thread->core_seen[core], thread->core_seen[core] + 1, __ATOMIC_RELAXED );
}

const void *wine_nx_kernel_enter( const void *frame )
{
    struct nx_prof_thread *thread = self_thread;
    int state, next;

    if (!thread) return NULL;
    if (!frame)
    {
        __atomic_fetch_and( &thread->stop[0], ~WINE_NX_STOP_LEAVING, __ATOMIC_SEQ_CST );
        return NULL;
    }
    core_note( thread );
    __atomic_store_n( &thread->frame, frame, __ATOMIC_SEQ_CST );
    state = stop_state( thread );
    do
    {
        next = (state | WINE_NX_STOP_KERNEL) & ~WINE_NX_STOP_LEAVING;
        if ((state & WINE_NX_STOP_SUSPEND) && !(state & WINE_NX_STOP_END)) next |= WINE_NX_STOP_HELD;
    } while (!__atomic_compare_exchange_n( &thread->stop[0], &state, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST ));
    if (!(next & WINE_NX_STOP_HELD)) return NULL;
    stop_signal( thread );
    wait_while_held( thread );
    return take_changed( thread );
}

const void *wine_nx_kernel_leave( void )
{
    struct nx_prof_thread *thread = self_thread;
    int state, next;

    if (!thread) return NULL;
    state = stop_state( thread );
    for (;;)
    {
        if ((state & WINE_NX_STOP_HELD) && !(state & WINE_NX_STOP_END))
        {
            wait_while_held( thread );
            state = stop_state( thread );
            continue;
        }
        if ((state & WINE_NX_STOP_SUSPEND) && !(state & WINE_NX_STOP_END)) next = state | WINE_NX_STOP_HELD;
        else next = (state & ~(WINE_NX_STOP_KERNEL | WINE_NX_STOP_HELD)) | WINE_NX_STOP_LEAVING;
        if (!__atomic_compare_exchange_n( &thread->stop[0], &state, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST ))
            continue;
        if (!(next & WINE_NX_STOP_HELD)) break;
        stop_signal( thread );
        state = next;
    }
    return take_changed( thread );
}

int wine_nx_suspend_requested( void )
{
    return self_thread && (stop_state( self_thread ) & WINE_NX_STOP_SUSPEND);
}

static struct nx_prof_thread *registered_locked( const void *teb, unsigned int tid )
{
    unsigned int i;

    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
        if (registry[i].handle && registry[i].teb == (uintptr_t)teb && registry[i].tid == tid) return &registry[i];
    return NULL;
}

int wine_nx_thread_state( const void *teb, unsigned int tid, const void **frame )
{
    struct nx_prof_thread *thread;
    int state = -1;

    if (!teb) return -1;
    pthread_mutex_lock( &registry_mutex );
    if ((thread = registered_locked( teb, tid )))
    {
        state = stop_state( thread );
        if (frame) *frame = thread->frame;
    }
    pthread_mutex_unlock( &registry_mutex );
    return state;
}

int wine_nx_thread_hold( const void *teb, unsigned int tid, const void **frame, int *changed )
{
    struct nx_prof_thread *thread;
    int state, held = 0;

    if (!teb) return 0;
    pthread_mutex_lock( &registry_mutex );
    if ((thread = registered_locked( teb, tid )))
    {
        state = stop_state( thread );
        while ((state & WINE_NX_STOP_SUSPEND) && !(state & WINE_NX_STOP_END))
        {
            if (state & WINE_NX_STOP_HELD) held = 1;
            else if (!(state & WINE_NX_STOP_KERNEL)) break;
            else if (__atomic_compare_exchange_n( &thread->stop[0], &state, state | WINE_NX_STOP_HELD, 0,
                                                  __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST ))
            {
                stop_signal( thread );
                held = 1;
            }
            if (held) break;
        }
        if (held)
        {
            *frame = thread->frame;
            *changed = __atomic_load_n( &thread->changed_contexts, __ATOMIC_SEQ_CST ) != NULL;
        }
    }
    pthread_mutex_unlock( &registry_mutex );
    return held;
}

void wine_nx_thread_signal( const void *teb, unsigned int tid )
{
    struct nx_prof_thread *thread;

    if (!teb) return;
    pthread_mutex_lock( &registry_mutex );
    if ((thread = registered_locked( teb, tid )))
    {
        __atomic_fetch_or( &thread->stop[0], WINE_NX_STOP_HELD, __ATOMIC_SEQ_CST );
        stop_signal( thread );
    }
    pthread_mutex_unlock( &registry_mutex );
}

void wine_nx_thread_release( const void *teb, unsigned int tid, const void *changed )
{
    struct nx_prof_thread *thread;

    if (!teb) return;
    pthread_mutex_lock( &registry_mutex );
    if ((thread = registered_locked( teb, tid )))
    {
        if (changed) __atomic_store_n( &thread->changed_contexts, changed, __ATOMIC_SEQ_CST );
        __atomic_fetch_and( &thread->stop[0], ~WINE_NX_STOP_HELD, __ATOMIC_SEQ_CST );
        stop_signal( thread );
    }
    pthread_mutex_unlock( &registry_mutex );
}

void wine_nx_thread_wait_change( const void *teb, unsigned int tid, int observed )
{
    struct nx_prof_thread *thread;

    if (!teb) return;
    pthread_mutex_lock( &registry_mutex );
    thread = registered_locked( teb, tid );
    pthread_mutex_unlock( &registry_mutex );
    /* Bounded, so the waiting server thread looks at the thread again and can
     * say in the log that it still waits. */
    if (thread) horizon_futex_wait( (const int *)&thread->stop[0], observed, 250000000LL );
}

void wine_nx_stop_sleep( s64 ns )
{
    volatile int *word = wine_nx_stop_word;
    int value;

    if (!word) svcSleepThread( ns );
    else if (!((value = __atomic_load_n( word, __ATOMIC_ACQUIRE )) & WINE_NX_STOP_END))
        svcWaitForAddress( (void *)word, ArbitrationType_WaitIfEqual, value, ns );
    /* Asked to end, a sleep the program asked for returns at once and the
     * thread ends after it (wine_nx_stop_point). The emulator's own sleep has
     * no program frame and does not end the thread, so it sleeps on: returning
     * at once would turn its loop into a spin. */
    else if (!wine_nx_kernel_frame) svcSleepThread( ns );
}

/* A thread asked to end goes on until its next system call, sleep, wait or
 * exception in the program's code: one counting in a loop never gets there,
 * and whoever waits for its handle waits on. Said in the log every 5 s or so,
 * at most 6 times a thread, so a hang of that kind can be seen. */
#define NX_END_REPORT_NS 5000000000ull
#define NX_END_REPORTS   6

void wine_nx_threads_report_ending( void )
{
    char lines[4][80];
    unsigned int i, count = 0;
    uint64_t now = armGetSystemTick();

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS && count < 4; i++)
    {
        struct nx_prof_thread *thread = &registry[i];
        uint64_t ns;

        if (!thread->handle || !(stop_state( thread ) & WINE_NX_STOP_END) || thread->end_reports >= NX_END_REPORTS)
            continue;
        ns = armTicksToNs( now - thread->end_since );
        if (ns < (thread->end_reports + 1) * NX_END_REPORT_NS) continue;
        thread->end_reports++;
        snprintf( lines[count++], sizeof(lines[0]), "[TERMINATE] tid=%04x still running after %llu s", thread->tid,
                  (unsigned long long)(ns / 1000000000ull) );
    }
    pthread_mutex_unlock( &registry_mutex );
    for (i = 0; i < count; i++) wine_nx_runtime_trace( lines[i] );
}

int wine_nx_in_runtime_code( uint64_t address )
{
    MemoryInfo info;
    u32 page;

    if (!runtime_end)
    {
        if (R_FAILED( svcQueryMemory( &info, &page, (u64)(uintptr_t)&wine_nx_in_runtime_code ) )) return 1;
        runtime_base = info.addr;
        runtime_end = (uintptr_t)__end__;
    }
    return in_runtime( address );
}

int wine_nx_thread_pause_granted( void )
{
    return envIsSyscallHinted( 0x32 ) && envIsSyscallHinted( 0x33 );
}

/* The server pauses a thread through the kernel (SuspendThread of a 64-bit
 * thread without a doorbell, outside a system call). The registry's lock is
 * taken before the pause, not after it: a thread paused while it held the lock
 * (registering, unregistering) would stop the server for good at its next look
 * at the registry. A thread found in the runtime's code may also be waiting
 * for the lock, which the kernel would hand to it paused, so unless it is
 * leaving a call with its frame known it is let go before the lock is.
 * Returns the paused thread's handle, its kernel context and, for one leaving
 * a call, the call's frame (NULL otherwise); 0 when it was not paused. */
Handle wine_nx_thread_pause( const void *teb, unsigned int tid, ThreadContext *kernel, const void **frame )
{
    struct nx_prof_thread *thread;
    Handle handle = 0;
    int state;

    *frame = NULL;
    if (!teb) return 0;
    pthread_mutex_lock( &registry_mutex );
    if ((thread = registered_locked( teb, tid )) &&
        R_SUCCEEDED( svcSetThreadActivity( thread->handle, ThreadActivity_Paused ) ))
    {
        handle = thread->handle;
        state = stop_state( thread );
        if (R_FAILED( svcGetThreadContext3( kernel, handle ) ) ||
            (wine_nx_in_runtime_code( kernel->pc.x ) &&
             (!(state & WINE_NX_STOP_LEAVING) || (state & WINE_NX_STOP_KERNEL) || !(*frame = thread->frame))))
        {
            svcSetThreadActivity( handle, ThreadActivity_Runnable );
            *frame = NULL;
            handle = 0;
        }
    }
    pthread_mutex_unlock( &registry_mutex );
    return handle;
}

static uint64_t read_word( uint64_t address )
{
    return *(const uint64_t *)(uintptr_t)address;
}

static uint32_t read_word32( uint64_t address )
{
    return *(const uint32_t *)(uintptr_t)address;
}

static int readable_size( uint64_t address, uint64_t size, MemoryInfo *info )
{
    uint64_t offset;
    u32 page;

    if (!size || R_FAILED( svcQueryMemory( info, &page, address ) ) || !(info->perm & Perm_R) ||
        info->type == MemType_Unmapped || address < info->addr) return 0;
    offset = address - info->addr;
    return offset <= info->size && size <= info->size - offset;
}

static int readable( uint64_t address, MemoryInfo *info )
{
    return readable_size( address, 1, info );
}

/* dlls/ntdll/unix/virtual.c: a fixed-low game's guest addresses below its
 * alias window's limit are reached at the window's base; any other as it is. */
extern void *wine_nx_window_address( const void *addr ) __attribute__((weak));

static uint64_t guest_host( uint32_t address )
{
    return &wine_nx_window_address ? (uintptr_t)wine_nx_window_address( (const void *)(uintptr_t)address ) : address;
}

/* Both walks run while the thread is paused: memory reads and system calls. */
static unsigned int walk_callers( const ThreadContext *ctx, uint64_t *callers )
{
    MemoryInfo info;

    if (!readable( ctx->sp, &info )) return 0;
    return nx_prof_callers( ctx->lr, ctx->fp, ctx->sp > info.addr ? ctx->sp : info.addr, info.addr + info.size,
                            read_word, callers, NX_PROF_DEPTH );
}

static unsigned int walk_x86( uint64_t teb, uint32_t *callers )
{
    MemoryInfo info;
    uint64_t cpu, context;

    if (!teb || !(cpu = read_word( teb + NX_PROF_TEB_CPU_AREA ))) return 0;
    context = cpu + NX_PROF_CPU_CONTEXT;
    if (!readable( read_word32( context + NX_PROF_I386_ESP ), &info )) return 0;
    return nx_prof_x86_callers( read_word32( context + NX_PROF_I386_ESP ), read_word32( context + NX_PROF_I386_EBP ),
                                info.addr, info.addr + info.size, read_word32, callers, NX_PROF_DEPTH );
}

/* Inside translated code, the x86 frame chain from the guest's EBP and ESP,
 * through a fixed-low game's alias window. */
static unsigned int walk_x86_frames( uint32_t esp, uint32_t ebp, uint32_t *callers )
{
    uint64_t host = guest_host( esp ), delta = host - esp;
    MemoryInfo info;

    if (!readable( host, &info )) return 0;
    return nx_prof_x86_frames_moved( esp, ebp, info.addr - delta, info.addr + info.size - delta, delta, read_word32,
                                     callers, NX_PROF_DEPTH );
}

static int live_readable( uint64_t address, uint64_t size );
static const struct nx_prof_memory live_memory;

/* The registers FEX's state is read with (thread_profile.h). */
static void fex_host_regs( const ThreadContext *ctx, struct nx_prof_host_regs *host )
{
    memset( host, 0, sizeof(*host) );
    host->pc = ctx->pc.x;
    host->lr = ctx->lr;
    host->sp = ctx->sp;
    host->x23 = ctx->cpu_gprs[NX_PROF_X64_RSP_REG].x;
    host->x28 = ctx->cpu_gprs[NX_PROF_FEX_STATE_REG].x;
    host->x29 = ctx->fp;
    host->x27 = ctx->cpu_gprs[NX_PROF_X64_RBX_REG].x;
    host->x8 = ctx->cpu_gprs[NX_PROF_X86_ESP_REG].x;
    host->x9 = ctx->cpu_gprs[NX_PROF_X86_EBP_REG].x;
}

/* A sample in code FEX runs for the game (thread_profile.h, nx_prof_fex_way):
 * the guest address it counts for, from FEX's state for the thread and the
 * block it is in, and for a 32-bit game in a block, the x86 frame chain.
 * Read while the thread is paused: memory and kernel calls only. Returns
 * the way, or -1 for a thread FEX does not run or one out of translated
 * code. The x64 reading goes first: its frame must sit in the CHPEv2 area,
 * which a 32-bit thread's leaves empty. */
static int fex_sample( uint64_t teb, const ThreadContext *ctx, uint64_t *guest, uint32_t *x86_callers,
                       unsigned int *x86_count )
{
    struct nx_prof_host_regs host;
    struct nx_prof_x64_regs regs;
    enum nx_prof_x64_where where;

    fex_host_regs( ctx, &host );
    if ((where = nx_prof_guest_x64( teb, &host, &live_memory, &regs )) == NX_PROF_X64_UNKNOWN)
    {
        where = nx_prof_guest_x86_jit( teb, &host, &live_memory, &regs );
        if (where == NX_PROF_X64_EXACT)
            *x86_count = walk_x86_frames( (uint32_t)regs.rsp, (uint32_t)regs.rbp, x86_callers );
    }
    return nx_prof_fex_way( where, &regs, guest );
}

static void record( struct nx_prof_target *target, const ThreadContext *ctx, int translated, uintptr_t x86,
                    const uint64_t *callers, unsigned int count, const uint32_t *x86_callers, unsigned int x86_count )
{
    uintptr_t pc = ctx->pc.x;
    uint32_t sites[2] = { NX_PROF_NO_SITE, NX_PROF_NO_SITE };
    int native = in_runtime( pc ), svc = -1;
    unsigned int i, n = 0, wrapped = 0;
    enum nx_prof_kind kind;
    uint64_t key;

    if (!translated && native && pc - runtime_base >= 4)
        svc = nx_prof_svc_at( *(const uint32_t *)pc, *(const uint32_t *)(pc - 4) );
    kind = nx_prof_classify( translated, native, svc );
    if (kind == NX_PROF_X86) key = x86 & ~0x1full;
    else if (kind == NX_PROF_IMAGE) key = pc & ~0xffull;
    else if (kind == NX_PROF_SVC)
    {
        /* A lock wait's stub is called by the lock boost's wrapper: keyed by
         * the wrapper's caller (mutexLock, condvarWaitTimeout), as before it. */
        if (nx_prof_svc_wrapped( svc ) && count > 1 && callers[0] == ctx->lr) wrapped = 1;
        key = nx_prof_svc_key( svc, (wrapped ? callers[1] : ctx->lr) - runtime_base );
    }
    else key = (pc - runtime_base) & ~0x1full;
    target->samples++;
    target->kinds[kind]++;
    nx_prof_add( &target->tables[kind], key );
    if (kind == NX_PROF_X86)
    {
        /* Who called the function running: which lock a spin loop is on, say. */
        if (x86_count)
            nx_prof_add( &target->tables[NX_PROF_X86_FRAMES],
                         nx_prof_pair_key( x86_callers[0], x86_count > 1 ? x86_callers[1] : NX_PROF_NO_SITE ) );
        return;
    }

    /* Outside translated code the x86 context is the one exported at the last
     * gate: at a system call or unix call, the x86 code that made it. */
    if (x86_count > 1)
        nx_prof_add( &target->tables[NX_PROF_X86_CALLERS],
                     nx_prof_pair_key( x86_callers[1], x86_count > 2 ? x86_callers[2] : NX_PROF_NO_SITE ) );
    if (kind == NX_PROF_IMAGE) return;

    /* The two calls outside the sample's own function: a system call's key
     * already names the stub's caller. */
    for (i = kind == NX_PROF_SVC && count && callers[0] == ctx->lr ? 1 + wrapped : 0; i < count && n < 2; i++)
    {
        if (!in_runtime( callers[i] )) break;
        sites[n++] = (uint32_t)(callers[i] - runtime_base);
    }
    nx_prof_add( &target->tables[NX_PROF_CHAIN], nx_prof_pair_key( sites[0], sites[1] ) );
}

extern volatile int wine_nx_quit_requested __attribute__((weak));

static void sampler( void *arg )
{
    uint64_t callers[NX_PROF_DEPTH];
    uint32_t x86_callers[NX_PROF_DEPTH];
    unsigned int i, tries, count, x86_count;
    uintptr_t x86 = 0;
    uint64_t guest = 0;
    int translated, way;

    (void)arg;
    wine_nx_thread_name_self( "sampler" );
    for (;;)
    {
        svcSleepThread( NX_PROF_PERIOD_NS );
        /* It reads other threads' stacks and contexts, so it must stop before
         * they and the memory they ran in are taken away. */
        if (&wine_nx_quit_requested && wine_nx_quit_requested) break;
        pthread_mutex_lock( &profile_mutex );
        for (i = 0; i < NX_PROF_TARGETS; i++)
        {
            struct nx_prof_target *target = &targets[i];
            ThreadContext ctx;
            Result rc;

            if (!target->handle) continue;
            if (R_FAILED( svcSetThreadActivity( target->handle, ThreadActivity_Paused ) ))
            {
                target->missed++;
                continue;
            }
            /* The pause takes hold once the thread is off its core. */
            for (tries = 0; R_FAILED( rc = svcGetThreadContext3( &ctx, target->handle ) ) && tries < 4; tries++)
                svcSleepThread( 0 );
            count = x86_count = 0;
            translated = 0;
            way = -1;
            if (R_SUCCEEDED( rc ))
            {
                count = walk_callers( &ctx, callers );
                if (&wine_nx_box64_pc_to_x86) translated = wine_nx_box64_pc_to_x86( ctx.pc.x, &x86 );
                /* Box64 keeps the guest's ESP and EBP in x14 and x15. */
                if (translated)
                    x86_count = walk_x86_frames( (uint32_t)ctx.cpu_gprs[14].x, (uint32_t)ctx.cpu_gprs[15].x,
                                                 x86_callers );
                else if (!in_runtime( ctx.pc.x ) &&
                         nx_prof_fex_guest( way = fex_sample( target->teb, &ctx, &guest, x86_callers, &x86_count ) ))
                {
                    translated = 1;
                    x86 = guest;
                }
                else x86_count = walk_x86( target->teb, x86_callers );
            }
            svcSetThreadActivity( target->handle, ThreadActivity_Runnable );
            if (R_SUCCEEDED( rc ))
            {
                record( target, &ctx, translated, x86, callers, count, x86_callers, x86_count );
                if (way >= 0) target->fex[way]++;
            }
            else target->missed++;
        }
        pthread_mutex_unlock( &profile_mutex );
    }
}

/* The sampler's own thread, waited for and closed by wine_nx_profile_stop.
 * libnx keeps its threads in a list through this structure, so it stays where
 * it was created and is never copied. */
static Thread sampler_thread;

void wine_nx_profile_start( void )
{
    Thread *thread = &sampler_thread;
    MemoryInfo info;
    char line[200];
    u32 page;
    Result rc;

    if (__atomic_load_n( &profiling, __ATOMIC_RELAXED )) return;
    /* A system call the process is not granted ends it. */
    if (!envIsSyscallHinted( 0x32 ) || !envIsSyscallHinted( 0x33 ))
    {
        wine_nx_runtime_trace( "[PROF] sampler not started: svcSetThreadActivity or svcGetThreadContext3 is not granted" );
        return;
    }
    if (R_FAILED( rc = svcQueryMemory( &info, &page, (u64)(uintptr_t)&wine_nx_profile_start ) ))
    {
        snprintf( line, sizeof(line), "[PROF] sampler not started: svcQueryMemory failed (rc=%#x)", (unsigned int)rc );
        wine_nx_runtime_trace( line );
        return;
    }
    runtime_base = info.addr;
    runtime_end = (uintptr_t)__end__;
    /* Above every program thread (priority 59) and the audio feeder (56). */
    rc = threadCreate( thread, sampler, NULL, NULL, 0x4000, 0x24, 2 );
    if (R_FAILED( rc )) rc = threadCreate( thread, sampler, NULL, NULL, 0x4000, 0x24, -2 );
    if (R_SUCCEEDED( rc ) && R_FAILED( rc = threadStart( thread ) )) threadClose( thread );
    profiling = R_SUCCEEDED( rc );
    snprintf( line, sizeof(line), "[PROF] sampler %s (rc=%#x): every %u ms, the %u busiest threads; runtime %#lx-%#lx",
              profiling ? "started" : "not started", (unsigned int)rc, NX_PROF_PERIOD_NS / 1000000, NX_PROF_TARGETS,
              (unsigned long)runtime_base, (unsigned long)runtime_end );
    wine_nx_runtime_trace( line );
}

/* The sampler leaves its loop as soon as a quit is asked for, but its stack is
 * heap the kernel lent it, and only threadClose gives that back. Called on the
 * way out, after the threads it was sampling have ended. */
void wine_nx_profile_stop( void )
{
    if (!profiling) return;
    profiling = 0;
    /* Bounded, and closed only once it really has exited: threadClose takes the
     * stack away from underneath a thread that is still running on it. */
    if (R_FAILED( waitSingle( waiterForThread( &sampler_thread ), 3000000000ULL ) ))
    {
        wine_nx_runtime_trace( "[PROF] the sampler did not end; its stack stays lent out" );
        return;
    }
    threadClose( &sampler_thread );
    wine_nx_runtime_trace( "[PROF] sampler ended" );
}

static int appendf( char *line, int len, const char *fmt, ... )
{
    va_list args;
    int ret;

    if (len < 0 || len >= NX_PROF_LINE) return len;
    va_start( args, fmt );
    ret = vsnprintf( line + len, NX_PROF_LINE - len, fmt, args );
    va_end( args );
    return ret < 0 ? len : len + ret;
}

/* Tenths of a percent. */
static unsigned int share( uint32_t count, uint32_t total )
{
    return total ? (unsigned int)((uint64_t)count * 1000 / total) : 0;
}

/* Waits for virtual_mutex: for the profiler's own tables, never a report of
 * where threads stand (image_at_free, below). */
static int image_at( uint64_t address, void **base, char *name, size_t size )
{
    return &wine_nx_image_at && wine_nx_image_at( (void *)(uintptr_t)address, base, name, size );
}

/* An address's image for the reports of where threads stand, which must not
 * wait on the threads they describe: virtual_mutex only if it is free
 * (wine_nx_image_at_try). The stall watch waited for it inside its [STALL]
 * report of a QueensDomain run, held by a thread that had stopped,
 * and neither the log nor the watch file said more. Busy, the address is not
 * named -- the report says how many were not (wine_nx_threads_report_stalled)
 * -- and a return address not taken for one: the stack is read for words in
 * a module, so it shows fewer callers. */
static unsigned int names_busy;

static int image_at_free( uint64_t address, void **base, char *name, size_t size )
{
    int ret;

    if (!&wine_nx_image_at_try) return 0;
    if ((ret = wine_nx_image_at_try( (void *)(uintptr_t)address, base, name, size )) >= 0) return ret;
    __atomic_add_fetch( &names_busy, 1, __ATOMIC_RELAXED );
    return 0;
}

static void name_address( uint64_t address, char *buf, size_t size )
{
    char module[64];
    void *base;

    if (image_at_free( address, &base, module, sizeof(module) ))
        snprintf( buf, size, "%s+%#lx", module[0] ? module : "exe", (unsigned long)(address - (uintptr_t)base) );
    else
        snprintf( buf, size, "%#lx", (unsigned long)address );
}

static void name_site( uint32_t site, int guest, char *buf, size_t size )
{
    if (site == NX_PROF_NO_SITE) snprintf( buf, size, "-" );
    else if (guest) name_address( site, buf, size );
    else snprintf( buf, size, "+%#x", (unsigned int)site );
}

/* Where a thread's x86 code stands (thread_profile.h, nx_prof_guest_x86): read
 * while the thread is paused -- memory and kernel calls only, nothing locked,
 * its stack copied -- and named once it runs again, since naming an address
 * takes Wine's virtual_mutex. The frame chain is exact; the rest are words on
 * the x86 stack that point just past a call in a mapped module, the callers of
 * code built without frame pointers, as most games' and the CRT's are. */
#define NX_GUEST_STACK_WORDS 2048  /* 8 KB of x86 stack, for the stall report */
#define NX_GUEST_HERE_WORDS  1024  /* 4 KB, on the caller's own stack */
#define NX_GUEST_CALLERS     24

struct nx_guest_where
{
    enum nx_prof_x86_where where;
    int translated;                   /* Box64 translated code: eip from its block map; FEX's: from its block */
    int fex_way;                      /* FEX's translated code: how eip was found (nx_prof_fex_way) */
    struct nx_prof_x86_regs regs;
    uint32_t callers[NX_GUEST_CALLERS];
    unsigned int exact;               /* callers[0..exact) from the frame chain */
    unsigned int words;               /* stack words copied */
};

static int live_readable( uint64_t address, uint64_t size )
{
    MemoryInfo info;

    return readable_size( address, size, &info );
}

static const struct nx_prof_memory live_memory = { live_readable, read_word, read_word32 };

/* ctx: the paused thread's kernel context, or NULL for the calling thread,
 * which is then in a system call. */
static void guest_read( uint64_t teb, const ThreadContext *ctx, struct nx_guest_where *w, uint32_t *stack,
                        unsigned int max )
{
    uintptr_t x86 = 0;
    MemoryInfo info;
    uint64_t top, host, delta;
    uint32_t esp;
    unsigned int n = 0;

    memset( w, 0, sizeof(*w) );
    if (ctx && &wine_nx_box64_pc_to_x86 && wine_nx_box64_pc_to_x86( ctx->pc.x, &x86 ))
    {
        /* Box64 keeps the guest's ESP and EBP in x14 and x15. */
        w->translated = 1;
        w->where = NX_PROF_X86_CPU_AREA;
        w->regs.eip = (uint32_t)x86;
        w->regs.esp = (uint32_t)ctx->cpu_gprs[14].x;
        w->regs.ebp = (uint32_t)ctx->cpu_gprs[15].x;
    }
    else w->where = nx_prof_guest_x86( teb, &live_memory, &w->regs );
    /* In FEX's translated code: its block's guest instruction, and in the
     * block itself the guest's esp and ebp (nx_prof_guest_x86_jit). */
    if (ctx && w->where == NX_PROF_X86_IN_JIT)
    {
        struct nx_prof_host_regs regs;
        struct nx_prof_x64_regs jit;
        uint64_t guest;

        fex_host_regs( ctx, &regs );
        w->fex_way = nx_prof_fex_way( nx_prof_guest_x86_jit( teb, &regs, &live_memory, &jit ), &jit, &guest );
        if (!nx_prof_fex_guest( w->fex_way )) return;
        w->where = NX_PROF_X86_FEX_JIT;
        w->translated = 1;
        w->regs.eip = (uint32_t)guest;
        if (w->fex_way != NX_PROF_FEX_EXACT) return;
        w->regs.esp = (uint32_t)jit.rsp;
        w->regs.ebp = (uint32_t)jit.rbp;
    }
    if (w->where != NX_PROF_X86_FEX && w->where != NX_PROF_X86_CPU_AREA && w->where != NX_PROF_X86_FEX_AREA &&
        w->where != NX_PROF_X86_FEX_JIT)
        return;
    esp = w->regs.esp;
    host = guest_host( esp );
    if (!readable_size( host, 4, &info )) return;
    /* The stack's mapping in guest addresses: the window moves it whole. */
    delta = host - esp;
    top = info.addr + info.size - delta;
    /* At a gate esp is past the return into the stub: the word there is the
     * return into the stub's caller. Anywhere else only the frame chain is. */
    if (!w->translated && w->where != NX_PROF_X86_FEX_AREA && read_word32( host ))
        w->callers[n++] = read_word32( host );
    n += nx_prof_x86_frames_moved( esp, w->regs.ebp, info.addr - delta, top, delta, read_word32, w->callers + n,
                                   NX_PROF_DEPTH < NX_GUEST_CALLERS - n ? NX_PROF_DEPTH : NX_GUEST_CALLERS - n );
    w->exact = n;
    w->words = (unsigned int)((top - esp) / 4 < max ? (top - esp) / 4 : max);
    memcpy( stack, (const void *)(uintptr_t)host, w->words * 4 );
}

static int guest_is_return( uint32_t address )
{
    uint8_t code[8];
    char name[8];
    void *base;

    uint64_t host;

    if (!image_at_free( address, &base, name, sizeof(name) ) || address - 8 < (uintptr_t)base) return 0;
    host = guest_host( address - 8 );
    if (!live_readable( host, 8 )) return 0;
    memcpy( code, (const void *)(uintptr_t)host, sizeof(code) );
    return nx_prof_x86_after_call( code );
}

/* " | x86 at module+offset esp= ebp= < callers | stack: ...", appended. Runs of
 * one module on the stack beyond two are folded into a count. */
static int guest_format( struct nx_guest_where *w, const uint32_t *stack, char *line, int len )
{
    char where[96], module[64], last[64] = "";
    unsigned int i, n, run = 0, folded = 0;
    void *base;

    if (w->where == NX_PROF_X86_IN_JIT)
        return appendf( line, len, " | x86: running translated code, where FEX keeps no exact address" );
    if (w->where == NX_PROF_X86_UNKNOWN) return len;
    name_address( w->regs.eip, where, sizeof(where) );
    /* Out of the block FEX's state gives no esp: the instruction alone. */
    if (w->where == NX_PROF_X86_FEX_JIT && w->fex_way != NX_PROF_FEX_EXACT)
        return appendf( line, len, " | x86 at %s (translated: %s)", where,
                        w->fex_way == NX_PROF_FEX_CALLED ? "called from" :
                        w->fex_way == NX_PROF_FEX_BLOCK ? "in the block from" : "next block" );
    len = appendf( line, len, " | x86 at %s%s esp=%#x ebp=%#x", where,
                   w->translated ? " (translated)" : w->where == NX_PROF_X86_FEX_AREA ? " (suspended)" : "",
                   w->regs.esp, w->regs.ebp );
    for (i = 0; i < w->exact; i++)
    {
        name_address( w->callers[i], where, sizeof(where) );
        len = appendf( line, len, " < %s", where );
    }
    n = nx_prof_x86_scan( stack, w->words, guest_is_return, w->callers, w->exact, NX_GUEST_CALLERS );
    if (n > w->exact) len = appendf( line, len, " | stack:" );
    for (i = w->exact; i < n; i++)
    {
        if (!image_at_free( w->callers[i], &base, module, sizeof(module) )) module[0] = 0;
        if (!module[0]) snprintf( module, sizeof(module), "exe" );
        if (run && !strcmp( module, last ))
        {
            if (++run > 2)
            {
                folded++;
                continue;
            }
        }
        else
        {
            if (folded) len = appendf( line, len, " (+%u in %s)", folded, last );
            folded = 0;
            run = 1;
            snprintf( last, sizeof(last), "%s", module );
        }
        name_address( w->callers[i], where, sizeof(where) );
        len = appendf( line, len, " %s", where );
    }
    if (folded) len = appendf( line, len, " (+%u in %s)", folded, last );
    return len;
}

/* Where a 64-bit game's thread under FEX stands (thread_profile.h,
 * nx_prof_guest_x64), read and named as the x86 one above: its block and
 * RIP entries read and its stack copied while it is paused, the addresses
 * named once it runs again. No frame chain: the game's x64 code keeps none
 * worth following, so the return addresses are the words on its stack that
 * point just past a call in a mapped module -- the call encodings are x86's
 * with a REX prefix before, which the last bytes checked do not reach. */
struct nx_guest_where64
{
    enum nx_prof_x64_where where;
    struct nx_prof_x64_regs regs;
    uint64_t callers[NX_GUEST_CALLERS];
    unsigned int words;               /* stack words copied */
    int native_vectors;               /* out of translated code: regs.xmm6/xmm7 hold the live v6/v7 */
};

/* Whether a paused thread stands just past an svc, so in it: the kernel then
 * gives only v8-v15 of its context (GetThreadContext3,
 * kern_k_thread_context.cpp), and v0-v7 read as 0. Unreadable code counts as
 * in an svc, so that nothing is said. */
static int paused_in_svc( uint64_t pc )
{
    uint32_t code;

    if (pc < 4 || !live_readable( pc - 4, 4 )) return 1;
    memcpy( &code, (const void *)(uintptr_t)(pc - 4), sizeof(code) );
    return (code & 0xffe0001f) == 0xd4000001;
}

static void guest_read_x64( uint64_t teb, const ThreadContext *ctx, struct nx_guest_where64 *w, uint64_t *stack,
                            unsigned int max )
{
    struct nx_prof_host_regs host = { ctx->pc.x, ctx->lr, ctx->sp, ctx->cpu_gprs[NX_PROF_X64_RSP_REG].x,
                                      ctx->cpu_gprs[NX_PROF_FEX_STATE_REG].x, ctx->fp,
                                      ctx->cpu_gprs[NX_PROF_X64_RBX_REG].x, { 0, 0 }, { 0, 0 }, 0, 0 };
    MemoryInfo info;
    uint64_t rsp, top;

    /* The kernel's copy of the paused thread's v6 and v7, as 128 bits each. */
    memcpy( host.v6, &ctx->fpu_gprs[NX_PROF_X64_XMM6_VREG], sizeof(host.v6) );
    memcpy( host.v7, &ctx->fpu_gprs[NX_PROF_X64_XMM7_VREG], sizeof(host.v7) );
    w->words = 0;
    w->native_vectors = 0;
    w->where = nx_prof_guest_x64( teb, &host, &live_memory, &w->regs );
    if (w->where == NX_PROF_X64_UNKNOWN) return;
    /* Out of translated code FEX cannot say the game's xmm6/xmm7, but a native
     * callee (a lock, a wake) seldom takes v6/v7: Replaced's dxvk-queue spun
     * in ntdll with a loop register that never moved
     * section 3). Said as the live ones, never as the game's. */
    if (w->where == NX_PROF_X64_NATIVE && !paused_in_svc( ctx->pc.x ))
    {
        memcpy( w->regs.xmm6, host.v6, sizeof(w->regs.xmm6) );
        memcpy( w->regs.xmm7, host.v7, sizeof(w->regs.xmm7) );
        w->native_vectors = 1;
    }
    rsp = w->regs.rsp;
    if (!readable_size( rsp, 8, &info )) return;
    top = info.addr + info.size;
    w->words = (unsigned int)((top - rsp) / 8 < max ? (top - rsp) / 8 : max);
    memcpy( stack, (const void *)(uintptr_t)rsp, w->words * 8 );
}

/* Whether the paused thread was in translated code, where x29 is the game's
 * rbp and a frame chain from it means nothing on the host. */
static int guest_x64_translated( const struct nx_guest_where64 *w )
{
    return w->where == NX_PROF_X64_EXACT || w->where == NX_PROF_X64_CALLED || w->where == NX_PROF_X64_DISPATCH;
}

static int guest_is_return64( uint64_t address )
{
    uint8_t code[8];
    char name[8];
    void *base;

    if (!image_at_free( address, &base, name, sizeof(name) ) || address - 8 < (uintptr_t)base) return 0;
    if (!live_readable( address - 8, 8 )) return 0;
    memcpy( code, (const void *)(uintptr_t)(address - 8), sizeof(code) );
    return nx_prof_x86_after_call( code );
}

static double guest_double( uint64_t bits )
{
    double d;

    memcpy( &d, &bits, sizeof(d) );
    return d;
}

/* " rbx=... [rbx+0x30]=d xmm6=d (high:low) xmm7=d (high:low)": a loop's
 * values in the game's code, where only these registers can tell a wrong
 * step from a wrong amount. The doubles
 * as a person reads them, the bits for what %g cannot say. */
static int guest_format_x64_regs( const struct nx_prof_x64_regs *regs, char *line, int len )
{
    len = appendf( line, len, " rbx=%#lx", (unsigned long)regs->rbx );
    if (regs->field_read)
        len = appendf( line, len, " [rbx+%#x]=%.9g", NX_PROF_X64_RBX_FIELD, guest_double( regs->field ) );
    len = appendf( line, len, " xmm6=%.9g (%016llx:%016llx) xmm7=%.9g (%016llx:%016llx)",
                   guest_double( regs->xmm6[0] ), (unsigned long long)regs->xmm6[1], (unsigned long long)regs->xmm6[0],
                   guest_double( regs->xmm7[0] ), (unsigned long long)regs->xmm7[1], (unsigned long long)regs->xmm7[0] );
    return len;
}

/* " | x64 at module+offset (how) block module+offset rsp= rbp= [rbx= xmm6=
 * xmm7=] | stack: ...", appended; runs of one module folded as guest_format
 * does. */
static int guest_format_x64( struct nx_guest_where64 *w, const uint64_t *stack, char *line, int len )
{
    static const char *const how[] = { "", "exact", "called from", "next block", "FEX's state" };
    char where[96], module[64], last[64] = "";
    unsigned int i, n, run = 0, folded = 0;
    void *base;

    if (w->where == NX_PROF_X64_UNKNOWN) return len;
    if (w->where == NX_PROF_X64_NATIVE)
    {
        len = appendf( line, len, " | x64: out of translated code, rsp=%#lx", (unsigned long)w->regs.rsp );
        if (w->native_vectors)
            len = appendf( line, len, " live v6=%.9g (%016llx:%016llx) v7=%.9g (%016llx:%016llx)",
                           guest_double( w->regs.xmm6[0] ), (unsigned long long)w->regs.xmm6[1],
                           (unsigned long long)w->regs.xmm6[0], guest_double( w->regs.xmm7[0] ),
                           (unsigned long long)w->regs.xmm7[1], (unsigned long long)w->regs.xmm7[0] );
    }
    else
    {
        name_address( w->regs.rip, where, sizeof(where) );
        len = appendf( line, len, " | x64 at %s (%s)", where, how[w->where] );
        if (w->regs.block)
        {
            name_address( w->regs.block, where, sizeof(where) );
            len = appendf( line, len, " block %s", where );
        }
        len = appendf( line, len, " rsp=%#lx", (unsigned long)w->regs.rsp );
        if (w->regs.rbp) len = appendf( line, len, " rbp=%#lx", (unsigned long)w->regs.rbp );
        if (w->regs.guest) len = guest_format_x64_regs( &w->regs, line, len );
    }
    n = nx_prof_x64_scan( stack, w->words, guest_is_return64, w->callers, 0, NX_GUEST_CALLERS );
    if (n) len = appendf( line, len, " | stack:" );
    for (i = 0; i < n; i++)
    {
        if (!image_at_free( w->callers[i], &base, module, sizeof(module) )) module[0] = 0;
        if (!module[0]) snprintf( module, sizeof(module), "exe" );
        if (run && !strcmp( module, last ))
        {
            if (++run > 2)
            {
                folded++;
                continue;
            }
        }
        else
        {
            if (folded) len = appendf( line, len, " (+%u in %s)", folded, last );
            folded = 0;
            run = 1;
            snprintf( last, sizeof(last), "%s", module );
        }
        name_address( w->callers[i], where, sizeof(where) );
        len = appendf( line, len, " %s", where );
    }
    if (folded) len = appendf( line, len, " (+%u in %s)", folded, last );
    return len;
}

size_t wine_nx_guest_x86_here( const void *teb, char *buf, size_t size )
{
    uint32_t stack[NX_GUEST_HERE_WORDS];
    struct nx_guest_where w;
    char line[NX_PROF_LINE];
    int len;

    if (!size) return 0;
    buf[0] = 0;
    guest_read( (uintptr_t)teb, NULL, &w, stack, NX_GUEST_HERE_WORDS );
    if (w.where == NX_PROF_X86_UNKNOWN) return 0;
    line[0] = 0;
    len = guest_format( &w, stack, line, 0 );
    if (len < 3) return 0;
    /* Without the " | " that joins it to a stall line. */
    snprintf( buf, size, "%s", line + 3 );
    return strlen( buf );
}

/* Where every thread is standing, once nothing has moved for a while. A program
 * waiting for something that will not come looks like an idle one from outside,
 * and the only difference is where its threads are stopped. Each is paused just
 * long enough to read it, as the sampler does, and set going again. */
void wine_nx_threads_report_stalled( void )
{
    /* Only the stall watch's thread reports (runtime.c, stall_dump). One
     * 8 KB copy of the stack, in 32-bit words for an x86 thread or 64-bit
     * ones for an x64 thread under FEX. */
    static union
    {
        uint32_t x86[NX_GUEST_STACK_WORDS];
        uint64_t x64[NX_GUEST_STACK_WORDS / 2];
    } guest_stack;
    Handle self = threadGetCurHandle();
    unsigned int i, reported = 0, busy;

    __atomic_store_n( &names_busy, 0, __ATOMIC_RELAXED );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        uint64_t callers[NX_PROF_DEPTH];
        struct nx_guest_where guest;
        struct nx_guest_where64 guest64;
        char line[NX_PROF_LINE], where[96], kind;
        Handle handle = registry[i].handle;
        unsigned int frames, f, tid;
        ThreadContext ctx;
        Result rc;
        int tries, len;

        if (!handle || handle == self) continue;
        pthread_mutex_lock( &profile_mutex );
        if (R_FAILED( svcSetThreadActivity( handle, ThreadActivity_Paused ) ))
        {
            pthread_mutex_unlock( &profile_mutex );
            continue;
        }
        for (tries = 0; R_FAILED( rc = svcGetThreadContext3( &ctx, handle ) ) && tries < 4; tries++)
            svcSleepThread( 0 );
        tid = registry[i].tid;
        kind = registry[i].kind;
        guest.where = NX_PROF_X86_UNKNOWN;
        guest64.where = NX_PROF_X64_UNKNOWN;
        if (R_SUCCEEDED( rc ) && kind == 'w')
        {
            guest_read( registry[i].teb, &ctx, &guest, guest_stack.x86, NX_GUEST_STACK_WORDS );
            if (guest.where == NX_PROF_X86_UNKNOWN)
                guest_read_x64( registry[i].teb, &ctx, &guest64, guest_stack.x64, NX_GUEST_STACK_WORDS / 2 );
        }
        /* In translated code x29 is the game's rbp: no host frames above. */
        frames = R_SUCCEEDED( rc ) && !guest_x64_translated( &guest64 ) ? walk_callers( &ctx, callers ) : 0;
        svcSetThreadActivity( handle, ThreadActivity_Runnable );
        pthread_mutex_unlock( &profile_mutex );
        if (R_FAILED( rc )) continue;
        name_address( ctx.pc.x, where, sizeof(where) );
        len = snprintf( line, sizeof(line), "[STALL] thread %u%c at %s sp=%#lx lr=%#lx",
                        tid, kind, where,
                        (unsigned long)ctx.sp, (unsigned long)ctx.lr );
        for (f = 0; f < frames; f++)
        {
            name_address( callers[f], where, sizeof(where) );
            len = appendf( line, len, " < %s", where );
        }
        /* The game's own code under the translator's: what the host frames
         * above cannot name. */
        len = guest_format( &guest, guest_stack.x86, line, len );
        len = guest_format_x64( &guest64, guest_stack.x64, line, len );
        wine_nx_runtime_trace( line );
        reported++;
    }
    {
        char line[NX_PROF_LINE];

        int len = snprintf( line, sizeof(line), "[STALL] %u of %u threads read", reported, wine_nx_threads_other() );

        if ((busy = __atomic_load_n( &names_busy, __ATOMIC_RELAXED )))
            snprintf( line + len, sizeof(line) - len, "; %u addresses left bare: virtual_mutex was held", busy );
        wine_nx_runtime_trace( line );
    }
}

/* For the watch file (runtime.c, runtime_watch_report), which must go on when
 * the log and its locks have stopped: nothing below waits for a lock it cannot
 * have within 50 ms, writes to the log or allocates. The registry is read
 * without registry_mutex: its slots change whole while a thread starts or
 * ends, and a slot read half-way through only blurs a diagnostic. */

/* The runtime's own threads -- compression and its helper, the SD cache's
 * read-ahead, the log's flusher -- are not in the registry, which holds the
 * program's, the server's and the compositor, and drives their cores and
 * their end. A watch file had RE2's mapping_mutex held by "h0x3681e1",
 * a thread nothing could name. Each names itself here as it
 * starts (wine_nx_thread_name_self); a registered thread that ends keeps its
 * "<tid><kind>" a while, for what it may still hold on its way out. Read
 * without a lock: a slot's handle is stored last. */
#define NX_NAMED_THREADS 24
#define NX_ENDED_THREADS 16
struct nx_named_thread
{
    Handle handle;
    char name[16];
};
static struct nx_named_thread named_threads[NX_NAMED_THREADS];
static struct nx_named_thread ended_threads[NX_ENDED_THREADS];
static unsigned int named_taken, ended_next;

void wine_nx_thread_name_self( const char *name )
{
    unsigned int slot = __atomic_fetch_add( &named_taken, 1, __ATOMIC_RELAXED );

    if (slot >= NX_NAMED_THREADS) return;
    snprintf( named_threads[slot].name, sizeof(named_threads[slot].name), "%s", name );
    __atomic_store_n( &named_threads[slot].handle, threadGetCurHandle(), __ATOMIC_RELEASE );
}

/* Under registry_mutex. */
static void thread_name_ended( Handle handle, unsigned int tid, char kind )
{
    struct nx_named_thread *slot = &ended_threads[ended_next++ % NX_ENDED_THREADS];

    __atomic_store_n( &slot->handle, 0, __ATOMIC_RELAXED );
    snprintf( slot->name, sizeof(slot->name), "%u%c-ended", tid, kind );
    __atomic_store_n( &slot->handle, handle, __ATOMIC_RELEASE );
}

static const char *thread_named( Handle handle )
{
    unsigned int i;

    for (i = 0; handle && i < NX_NAMED_THREADS; i++)
        if (__atomic_load_n( &named_threads[i].handle, __ATOMIC_ACQUIRE ) == handle) return named_threads[i].name;
    for (i = 0; handle && i < NX_ENDED_THREADS; i++)
        if (__atomic_load_n( &ended_threads[i].handle, __ATOMIC_ACQUIRE ) == handle) return ended_threads[i].name;
    return NULL;
}

/* spread_measure's second [CORES] line (core_spread.h, nx_spread_native_line):
 * each named thread's ticks since the last call and its cores now, at most
 * max. A slot whose handle changed starts over; one whose thread is gone
 * (its tick count refused) is left out. Only the flusher calls this. */
unsigned int wine_nx_threads_named_ticks( struct nx_spread_native *out, unsigned int max )
{
    static Handle handles[NX_NAMED_THREADS];
    static uint64_t last[NX_NAMED_THREADS];
    unsigned int i, n = 0;
    uint64_t ticks;
    u64 mask;
    s32 core;

    for (i = 0; i < NX_NAMED_THREADS && n < max; i++)
    {
        Handle handle = __atomic_load_n( &named_threads[i].handle, __ATOMIC_ACQUIRE );

        if (!handle || !(ticks = thread_ticks( handle ))) continue;
        if (handles[i] != handle)
        {
            handles[i] = handle;
            last[i] = ticks;
        }
        if (R_FAILED( svcGetThreadCoreMask( &core, &mask, handle ) )) mask = 0;
        snprintf( out[n].name, sizeof(out[n].name), "%s", named_threads[i].name );
        out[n].ticks = ticks > last[i] ? ticks - last[i] : 0;
        out[n].mask = mask;
        last[i] = ticks;
        n++;
    }
    return n;
}

/* The runtime's own threads that named themselves, at most max. */
unsigned int wine_nx_threads_named_list( unsigned int *handles, unsigned int max )
{
    unsigned int i, n = 0;

    for (i = 0; i < NX_NAMED_THREADS && n < max; i++)
    {
        Handle handle = __atomic_load_n( &named_threads[i].handle, __ATOMIC_ACQUIRE );

        if (handle) handles[n++] = handle;
    }
    return n;
}

/* "<tid><kind>" of the registered thread with this handle, or the name a
 * thread of the runtime gave itself; 0 if none. */
int wine_nx_thread_describe( unsigned int handle, char *buf, size_t size )
{
    const char *name;
    unsigned int i;

    for (i = 0; handle && i < NX_PROF_MAX_THREADS; i++)
    {
        if (__atomic_load_n( &registry[i].handle, __ATOMIC_RELAXED ) != handle) continue;
        snprintf( buf, size, "%u%c", registry[i].tid, registry[i].kind ? registry[i].kind : '?' );
        return 1;
    }
    if (!(name = thread_named( handle ))) return 0;
    snprintf( buf, size, "%s", name );
    return 1;
}

/* Locks a report can name: a thread waiting in svcArbitrateLock has the
 * address of the lock's word in x1, and the word says who has it. Noted
 * once at start, from one thread (runtime.c, runtime_watch_open). */
#define NX_KNOWN_LOCKS 24
static struct { uintptr_t word; const char *name; } known_locks[NX_KNOWN_LOCKS];
static unsigned int known_lock_count;

void wine_nx_lock_note( const void *word, const char *name )
{
    unsigned int i, n = __atomic_load_n( &known_lock_count, __ATOMIC_ACQUIRE );

    if (!word || n >= NX_KNOWN_LOCKS) return;
    for (i = 0; i < n; i++)
        if (known_locks[i].word == (uintptr_t)word) return;
    known_locks[n].word = (uintptr_t)word;
    known_locks[n].name = name;
    __atomic_store_n( &known_lock_count, n + 1, __ATOMIC_RELEASE );
}

static const char *lock_named( uint64_t word )
{
    unsigned int i, n = __atomic_load_n( &known_lock_count, __ATOMIC_ACQUIRE );

    for (i = 0; i < n; i++)
        if (known_locks[i].word == word) return known_locks[i].name;
    return NULL;
}

/* The handles of the registered threads, at most max. */
unsigned int wine_nx_threads_list( unsigned int *handles, unsigned int max )
{
    unsigned int i, n = 0;

    for (i = 0; i < NX_PROF_MAX_THREADS && n < max; i++)
    {
        Handle handle = __atomic_load_n( &registry[i].handle, __ATOMIC_RELAXED );

        if (handle) handles[n++] = handle;
    }
    return n;
}

/* Whether the report may pause threads: profile_mutex, which the sampler
 * and the stall report hold while they do, within 50 ms. */
int wine_nx_threads_pause_begin( void )
{
    int i;

    if (!envIsSyscallHinted( 0x32 ) || !envIsSyscallHinted( 0x33 )) return 0;
    for (i = 0; i < 50; i++)
    {
        if (!pthread_mutex_trylock( &profile_mutex )) return 1;
        svcSleepThread( 1000000LL );
    }
    return 0;
}

void wine_nx_threads_pause_end( void )
{
    pthread_mutex_unlock( &profile_mutex );
}

static int brief_address( char *buf, size_t size, const char *prefix, uint64_t address )
{
    if (wine_nx_in_runtime_code( address ))
        return snprintf( buf, size, "%srt+%#lx", prefix, (unsigned long)(address - runtime_base) );
    return snprintf( buf, size, "%s%#lx", prefix, (unsigned long)address );
}

/* "pc=rt+0x1234 lr=rt+0x5678" (offsets into wine-nx-runtime.elf, as [PROF]
 * gives them; others as they are) of a thread paused just long enough to read
 * it, between wine_nx_threads_pause_begin and _end. 0 if it could not be read.
 * A thread waiting for a lock (svcArbitrateLock) says which, by name when it
 * is a known one (wine_nx_lock_note), and who has it, as
 * " waits heap=12w" ("!" for others waiting too), then who asked for it:
 * " < rt+0x..." up its frame chain. An earlier report had pc and lr alone, the
 * same for every lock. A wait on a condition variable names its
 * mutex the same way, " cv heap". */
int wine_nx_thread_where_brief( unsigned int handle, char *buf, size_t size )
{
    ThreadContext ctx;
    MemoryInfo info;
    Result rc;
    int tries, len = 0, lock = 0;
    uint64_t callers[NX_PROF_DEPTH], word = 0;
    unsigned int i, frames = 0;

    if (!handle || handle == threadGetCurHandle()) return 0;
    if (R_FAILED( svcSetThreadActivity( handle, ThreadActivity_Paused ) )) return 0;
    for (tries = 0; R_FAILED( rc = svcGetThreadContext3( &ctx, handle ) ) && tries < 4; tries++)
        svcSleepThread( 0 );
    if (R_SUCCEEDED( rc ))
    {
        if (ctx.pc.x - (uintptr_t)&__real_svcArbitrateLock < 8)
        {
            lock = 1;
            word = ctx.cpu_gprs[1].x;
        }
        else if (ctx.pc.x - (uintptr_t)&__real_svcWaitProcessWideKeyAtomic < 8)
        {
            lock = 2;
            word = ctx.cpu_gprs[0].x;
        }
        /* Who asked for the lock: the frames are read while it stands. */
        if (lock == 1) frames = walk_callers( &ctx, callers );
    }
    svcSetThreadActivity( handle, ThreadActivity_Runnable );
    if (R_FAILED( rc )) return 0;
    len += brief_address( buf + len, size - len, "pc=", ctx.pc.x );
    if ((size_t)len < size) len += brief_address( buf + len, size - len, " lr=", ctx.lr );
    if (lock && (size_t)len < size)
    {
        const char *name = lock_named( word );
        char owner[24];

        if (name) len += snprintf( buf + len, size - len, lock == 1 ? " waits %s" : " cv %s", name );
        else len += snprintf( buf + len, size - len, lock == 1 ? " waits %#lx" : " cv %#lx", (unsigned long)word );
        if (lock == 1 && (size_t)len < size && !(word & 3) && readable_size( word, 4, &info ))
        {
            unsigned int value = read_word32( word ), holder = value & ~0x40000000u;

            if (!holder) snprintf( owner, sizeof(owner), "free" );
            else if (!wine_nx_thread_describe( holder, owner, sizeof(owner) ))
                snprintf( owner, sizeof(owner), "h%#x", holder );
            len += snprintf( buf + len, size - len, "=%s%s", owner, value & 0x40000000u ? "!" : "" );
        }
    }
    /* The first caller is lr itself. */
    for (i = frames && callers[0] == ctx.lr ? 1 : 0; i < frames && i < 6 && (size_t)len < size; i++)
        len += brief_address( buf + len, size - len, " < ", callers[i] );
    return 1;
}

/* Translated code by module, busiest first. */
static void report_modules( const struct nx_prof_target *target, char *line )
{
    struct { void *base; char name[48]; uint32_t count; } modules[16], swap;
    const struct nx_prof_table *table = &target->tables[NX_PROF_X86];
    unsigned int count = 0, i, j;
    uint32_t unknown = 0;
    int len;

    for (i = 0; i < NX_PROF_BUCKETS; i++)
    {
        const struct nx_prof_bucket *bucket = &table->buckets[i];
        char name[48];
        void *base;

        if (!bucket->count) continue;
        if (!image_at( bucket->key, &base, name, sizeof(name) ))
        {
            unknown += bucket->count;
            continue;
        }
        for (j = 0; j < count && modules[j].base != base; j++) continue;
        if (j == count)
        {
            if (count == sizeof(modules) / sizeof(modules[0]))
            {
                unknown += bucket->count;
                continue;
            }
            modules[j].base = base;
            snprintf( modules[j].name, sizeof(modules[j].name), "%s", name[0] ? name : "exe" );
            modules[j].count = 0;
            count++;
        }
        modules[j].count += bucket->count;
    }
    for (i = 1; i < count; i++)
        for (j = i; j > 0 && modules[j - 1].count < modules[j].count; j--)
        {
            swap = modules[j - 1];
            modules[j - 1] = modules[j];
            modules[j] = swap;
        }
    len = appendf( line, 0, "[PROF] %u%c x86 by module:", target->tid, target->kind );
    for (i = 0; i < count && i < 8; i++)
        len = appendf( line, len, " %s %u.%u%%", modules[i].name, share( modules[i].count, target->samples ) / 10,
                       share( modules[i].count, target->samples ) % 10 );
    if (unknown) len = appendf( line, len, " unknown %u.%u%%", share( unknown, target->samples ) / 10,
                                share( unknown, target->samples ) % 10 );
    wine_nx_runtime_trace( line );
}

/* How the samples in code FEX runs for the game were put down to it: the
 * x86 shares above are theirs (the exact ones, those by the calling
 * instruction, those by the block last entered or the next one), then what
 * stayed with the pe share: FEX's own code, and translated code whose place
 * FEX's state did not give. */
static void report_fex( const struct nx_prof_target *target, char *line )
{
    static const char *const names[NX_PROF_FEX_WAYS] = { "exact", "called", "block", "next", "FEX's own code",
                                                         "not found" };
    uint32_t guest = 0, other = 0;
    unsigned int k;
    int len;

    for (k = 0; k < NX_PROF_FEX_WAYS; k++)
        if (nx_prof_fex_guest( k )) guest += target->fex[k];
        else other += target->fex[k];
    if (!guest && !other) return;
    len = appendf( line, 0, "[PROF] %u%c FEX: game code %u.%u%% (", target->tid, target->kind,
                   share( guest, target->samples ) / 10, share( guest, target->samples ) % 10 );
    for (k = 0; k < NX_PROF_FEX_WAYS && nx_prof_fex_guest( k ); k++)
        len = appendf( line, len, "%s%s %u.%u%%", k ? " " : "", names[k], share( target->fex[k], target->samples ) / 10,
                       share( target->fex[k], target->samples ) % 10 );
    len = appendf( line, len, ")" );
    for (; k < NX_PROF_FEX_WAYS; k++)
        if (target->fex[k])
            len = appendf( line, len, " | %s %u.%u%%", names[k], share( target->fex[k], target->samples ) / 10,
                           share( target->fex[k], target->samples ) % 10 );
    wine_nx_runtime_trace( line );
}

static void profile_report( const struct nx_prof_row *rows, unsigned int count )
{
    static const char *const table_names[NX_PROF_TABLES] = { "x86", "pe", "native", "svc", "callers", "x86 callers",
                                                             "x86 frames" };
    char line[NX_PROF_LINE + 24], name[96], outer[96];
    unsigned int i, j, k, shown, top[12];
    int len;

    pthread_mutex_lock( &profile_mutex );
    for (i = 0; i < NX_PROF_TARGETS; i++)
    {
        const struct nx_prof_target *target = &targets[i];

        if (!target->samples) continue;
        len = appendf( line, 0, "[PROF] %u%c samples=%u missed=%u", target->tid, target->kind,
                       target->samples, target->missed );
        for (k = 0; k < NX_PROF_KINDS; k++)
            len = appendf( line, len, " %s=%u.%u%%", table_names[k], share( target->kinds[k], target->samples ) / 10,
                           share( target->kinds[k], target->samples ) % 10 );
        wine_nx_runtime_trace( line );
        report_fex( target, line );
        if (target->kinds[NX_PROF_X86]) report_modules( target, line );
        for (k = 0; k < NX_PROF_TABLES; k++)
        {
            const struct nx_prof_table *table = &target->tables[k];
            int guest = k == NX_PROF_X86_CALLERS || k == NX_PROF_X86_FRAMES;

            if (k < NX_PROF_KINDS ? !target->kinds[k] : !nx_prof_top( table, top, 1 )) continue;
            shown = nx_prof_top( table, top, k == NX_PROF_IMAGE ? 6 : 12 );
            len = appendf( line, 0, "[PROF] %u%c %s:", target->tid, target->kind, table_names[k] );
            for (j = 0; j < shown; j++)
            {
                const struct nx_prof_bucket *bucket = &table->buckets[top[j]];

                if (k == NX_PROF_X86 || k == NX_PROF_IMAGE) name_address( bucket->key, name, sizeof(name) );
                else if (k == NX_PROF_NATIVE) snprintf( name, sizeof(name), "+%#llx", (unsigned long long)bucket->key );
                else if (k == NX_PROF_SVC)
                    snprintf( name, sizeof(name), "svc%#llx<+%#llx", (unsigned long long)(bucket->key >> 40),
                              (unsigned long long)(bucket->key & 0xffffffffffull) );
                else
                {
                    name_site( (uint32_t)(bucket->key >> 32), guest, name, sizeof(name) );
                    name_site( (uint32_t)bucket->key, guest, outer, sizeof(outer) );
                    snprintf( name + strlen( name ), sizeof(name) - strlen( name ), "<%s", outer );
                }
                len = appendf( line, len, " %s %u.%u%%", name, share( bucket->count, target->samples ) / 10,
                               share( bucket->count, target->samples ) % 10 );
            }
            if (table->dropped) len = appendf( line, len, " (+%u in no bucket)", table->dropped );
            wine_nx_runtime_trace( line );
        }
    }
    /* The next interval samples the threads busiest in this one. */
    memset( targets, 0, sizeof(targets) );
    for (i = j = 0; i < count && j < NX_PROF_TARGETS && rows[i].permille >= NX_PROF_MIN_PERMILLE; i++, j++)
    {
        targets[j].handle = rows[i].handle;
        targets[j].tid = rows[i].tid;
        targets[j].kind = rows[i].kind;
        targets[j].teb = rows[i].teb;
    }
    pthread_mutex_unlock( &profile_mutex );
}

/* The server requests that took the most time since the last report, with
 * calls, average and total. A wait (select) includes the time it waited. */
static void server_report( void )
{
    static unsigned int last_calls[NX_PROF_MAX_REQUESTS], delta_calls[NX_PROF_MAX_REQUESTS];
    static unsigned long long last_ticks[NX_PROF_MAX_REQUESTS], delta_ticks[NX_PROF_MAX_REQUESTS];
    unsigned int count, i, j, top[8], shown = 0, calls = 0;
    unsigned long long ticks = 0;
    char line[NX_PROF_LINE + 24];
    int len;

    if (!&wine_nx_server_request_count || !&wine_nx_server_calls || !&wine_nx_server_ticks) return;
    count = wine_nx_server_request_count < NX_PROF_MAX_REQUESTS ? wine_nx_server_request_count : NX_PROF_MAX_REQUESTS;
    for (i = 0; i < count; i++)
    {
        unsigned int now_calls = __atomic_load_n( &wine_nx_server_calls[i], __ATOMIC_RELAXED );
        unsigned long long now_ticks = __atomic_load_n( &wine_nx_server_ticks[i], __ATOMIC_RELAXED );

        delta_calls[i] = now_calls - last_calls[i];
        delta_ticks[i] = now_ticks - last_ticks[i];
        last_calls[i] = now_calls;
        last_ticks[i] = now_ticks;
        calls += delta_calls[i];
        ticks += delta_ticks[i];
        if (!delta_calls[i]) continue;
        j = shown < 8 ? shown++ : 8;
        for (; j > 0 && delta_ticks[top[j - 1]] < delta_ticks[i]; j--)
            if (j < 8) top[j] = top[j - 1];
        if (j < 8) top[j] = i;
    }
    if (!calls) return;
    len = appendf( line, 0, "[SERVER] %u requests, %llu ms:", calls, (unsigned long long)armTicksToNs( ticks ) / 1000000 );
    for (i = 0; i < shown; i++)
    {
        unsigned long long ns = armTicksToNs( delta_ticks[top[i]] );
        const char *name = &wine_nx_server_names ? __atomic_load_n( &wine_nx_server_names[top[i]], __ATOMIC_RELAXED ) : NULL;

        len = appendf( line, len, " %s %u avg %lluus %llums", name ? name : "?", delta_calls[top[i]],
                       ns / delta_calls[top[i]] / 1000, ns / 1000000 );
    }
    wine_nx_runtime_trace( line );
}

/* [SYNC] wakes, profiler or not, after [SYNC] lock: how the server's waits
 * slept since the last report (horizon_sync_lock.h, nx_sync_wake_stats) --
 * queued, each woken by its own objects, or on the shared condition variable
 * that every change broadcasts -- the broadcasts and the sleeps they ended,
 * the targeted wake-ups and the sleeps they ended; targeted= on or off with
 * Standard sync, horizon with Horizon sync (whose waits are queued anyway);
 * then the libnx lock waits by the waiting thread's priority: the server's
 * 57, the program's 59, core 3's 63, any other. */
static void wake_report( u64 interval )
{
    static struct nx_sync_wake_stats last;
    static unsigned long long last_priority[NX_LOCK_WAIT_BUCKETS];
    struct nx_sync_wake_stats now = {0}, delta;
    unsigned long long priority[NX_LOCK_WAIT_BUCKETS];
    char line[NX_PROF_LINE];
    int i;

    if (&wine_nx_sync_wake_stats)
    {
        now.queued = __atomic_load_n( &wine_nx_sync_wake_stats.queued, __ATOMIC_RELAXED );
        now.shared = __atomic_load_n( &wine_nx_sync_wake_stats.shared, __ATOMIC_RELAXED );
        now.broadcasts = __atomic_load_n( &wine_nx_sync_wake_stats.broadcasts, __ATOMIC_RELAXED );
        now.broadcast_woken = __atomic_load_n( &wine_nx_sync_wake_stats.broadcast_woken, __ATOMIC_RELAXED );
        now.targeted = __atomic_load_n( &wine_nx_sync_wake_stats.targeted, __ATOMIC_RELAXED );
        now.targeted_woken = __atomic_load_n( &wine_nx_sync_wake_stats.targeted_woken, __ATOMIC_RELAXED );
    }
    delta.queued = now.queued - last.queued;
    delta.shared = now.shared - last.shared;
    delta.broadcasts = now.broadcasts - last.broadcasts;
    delta.broadcast_woken = now.broadcast_woken - last.broadcast_woken;
    delta.targeted = now.targeted - last.targeted;
    delta.targeted_woken = now.targeted_woken - last.targeted_woken;
    last = now;
    for (i = 0; i < NX_LOCK_WAIT_BUCKETS; i++)
    {
        unsigned long long count = __atomic_load_n( &wine_nx_lock_boost_stats.by_priority[i], __ATOMIC_RELAXED );

        priority[i] = count - last_priority[i];
        last_priority[i] = count;
    }
    if (!interval) return;
    appendf( line, 0, "[SYNC] wakes %llus: queued=%llu shared=%llu all=%llu all_woke=%llu one=%llu one_woke=%llu "
             "targeted=%s libnx_waits_57=%llu libnx_waits_59=%llu libnx_waits_63=%llu libnx_waits_other=%llu",
             (unsigned long long)armTicksToNs( interval ) / 1000000000ull, delta.queued, delta.shared,
             delta.broadcasts, delta.broadcast_woken, delta.targeted, delta.targeted_woken,
             &horizon_fast_sync_enabled && horizon_fast_sync_enabled ? "horizon" :
             &horizon_sync_targeted_wakes && horizon_sync_targeted_wakes ? "on" : "off",
             priority[NX_LOCK_WAIT_57], priority[NX_LOCK_WAIT_59], priority[NX_LOCK_WAIT_63],
             priority[NX_LOCK_WAIT_OTHER] );
    wine_nx_runtime_trace( line );
}

/* [SYNC] lock, profiler or not: the server's object lock since the last
 * report (horizon_sync_lock.h), the libnx lock waits and how many of them
 * waited at 58 (the lock boost), and the calls for the processor number. */
/* [SYNC] fast: what the fast waits did since the last line (horizon_sync_fast.h),
 * while they are on. */
static void fast_report( u64 interval )
{
    static unsigned long long last[10];
    unsigned long long now[10], delta[10];
    char line[NX_PROF_LINE];
    int i;

    if (!&wine_nx_sync_fast_stats) return;
    now[0] = __atomic_load_n( &wine_nx_sync_fast_stats.ops, __ATOMIC_RELAXED );
    now[1] = __atomic_load_n( &wine_nx_sync_fast_stats.waits, __ATOMIC_RELAXED );
    now[2] = __atomic_load_n( &wine_nx_sync_fast_stats.at_once, __ATOMIC_RELAXED );
    now[3] = __atomic_load_n( &wine_nx_sync_fast_stats.slept, __ATOMIC_RELAXED );
    now[4] = __atomic_load_n( &wine_nx_sync_fast_stats.woken, __ATOMIC_RELAXED );
    now[5] = __atomic_load_n( &wine_nx_sync_fast_stats.timed_out, __ATOMIC_RELAXED );
    now[6] = __atomic_load_n( &wine_nx_sync_fast_stats.kicked, __ATOMIC_RELAXED );
    now[7] = __atomic_load_n( &wine_nx_sync_fast_stats.to_server, __ATOMIC_RELAXED );
    now[8] = __atomic_load_n( &wine_nx_sync_fast_stats.missed, __ATOMIC_RELAXED );
    now[9] = __atomic_load_n( &wine_nx_sync_fast_stats.lock_waited, __ATOMIC_RELAXED );
    for (i = 0; i < 10; i++)
    {
        delta[i] = now[i] - last[i];
        last[i] = now[i];
    }
    if (!interval || !&horizon_sync_fast_enabled || !horizon_sync_fast_enabled) return;
    appendf( line, 0, "[SYNC] fast %llus: ops=%llu waits=%llu at_once=%llu slept=%llu woken=%llu timed_out=%llu "
             "kicked=%llu to_server=%llu missed=%llu lock_waited=%llu",
             (unsigned long long)armTicksToNs( interval ) / 1000000000ull, delta[0], delta[1], delta[2], delta[3],
             delta[4], delta[5], delta[6], delta[7], delta[8], delta[9] );
    wine_nx_runtime_trace( line );
}

static void sync_report( u64 interval )
{
    static struct nx_sync_lock_stats last;
    static unsigned long long last_waits, last_boosted, last_cpu;
    struct nx_sync_lock_stats lock = {0};
    unsigned long long waits = __atomic_load_n( &wine_nx_lock_boost_stats.waits, __ATOMIC_RELAXED );
    unsigned long long boosted = __atomic_load_n( &wine_nx_lock_boost_stats.boosted, __ATOMIC_RELAXED );
    unsigned long long cpu = &wine_nx_processor_number_calls
                             ? __atomic_load_n( &wine_nx_processor_number_calls, __ATOMIC_RELAXED ) : 0;
    char line[NX_PROF_LINE + 24];
    int len;

    if (&wine_nx_sync_lock_stats) nx_sync_lock_since( &wine_nx_sync_lock_stats, &last, &lock );
    waits -= last_waits;
    boosted -= last_boosted;
    cpu -= last_cpu;
    last_waits += waits;
    last_boosted += boosted;
    last_cpu += cpu;
    if (!interval)
    {
        wake_report( 0 );
        fast_report( 0 );
        return;
    }
    len = appendf( line, 0, "[SYNC] lock %llus: taken=%llu waited=%llu wait_ms=%llu wait_max_us=%llu held_ms=%llu "
                   "held_max_us=%llu libnx_waits=%llu boosted=%llu boost=%s cpu_number=%llu",
                   (unsigned long long)armTicksToNs( interval ) / 1000000000ull, lock.taken, lock.waited,
                   (unsigned long long)armTicksToNs( lock.wait_ticks ) / 1000000,
                   (unsigned long long)armTicksToNs( lock.wait_max ) / 1000,
                   (unsigned long long)armTicksToNs( lock.held_ticks ) / 1000000,
                   (unsigned long long)armTicksToNs( lock.held_max ) / 1000, waits, boosted,
                   __atomic_load_n( &lock_boost_enabled, __ATOMIC_RELAXED ) ? "on" : "off", cpu );
    /* Where the longest hold took the lock and let it go (horizon.c's
     * function:line): who held up the others. */
    if (lock.held_max && lock.held_max_taken.func)
        len = appendf( line, len, " held_max_at=%s:%u held_max_end=%s:%u", lock.held_max_taken.func,
                       lock.held_max_taken.line, lock.held_max_ended.func ? lock.held_max_ended.func : "-",
                       lock.held_max_ended.line );
    /* The socket poller's bsd requests made outside the lock: the
     * time that before was a hold (horizon_sock_poller_thread). */
    if (&wine_nx_sock_poll_stats)
    {
        static unsigned long long last_rounds, last_ticks;
        unsigned long long rounds = __atomic_load_n( &wine_nx_sock_poll_stats.rounds, __ATOMIC_RELAXED );
        unsigned long long ticks = __atomic_load_n( &wine_nx_sock_poll_stats.ticks, __ATOMIC_RELAXED );
        unsigned long long max = __atomic_exchange_n( &wine_nx_sock_poll_stats.max, 0, __ATOMIC_RELAXED );

        if (rounds != last_rounds)
            appendf( line, len, " sock_poll=%llu sock_poll_ms=%llu sock_poll_max_us=%llu", rounds - last_rounds,
                     (unsigned long long)armTicksToNs( ticks - last_ticks ) / 1000000,
                     (unsigned long long)armTicksToNs( max ) / 1000 );
        last_rounds = rounds;
        last_ticks = ticks;
    }
    wine_nx_runtime_trace( line );
    wake_report( interval );
    fast_report( interval );
}

/* Once, for a busy thread of the program: whether this kernel keeps a thread's
 * ticks by core after all (a debug kernel, or a changed one), in the log. */
static void core_ticks_told( Handle handle )
{
    u64 ticks, sum = 0, total = thread_ticks( handle );
    unsigned int c, read = 0;
    char line[200];

    for (c = 0; c < NX_PROF_CORES; c++)
        if (R_SUCCEEDED( svcGetInfo( &ticks, InfoType_ThreadTickCount, handle, c ) ))
        {
            sum += ticks;
            read++;
        }
    snprintf( line, sizeof(line), "[CORES] thread ticks by core: %llu of %llu on %u cores read%s",
              (unsigned long long)sum, (unsigned long long)total, read,
              sum ? "" : " (not kept by this kernel); [THREADS] [n] is where a thread was seen at its system calls" );
    wine_nx_runtime_trace( line );
}

/* [PHYSX] after [THREADS]: how much of the cores PhysX and APEX threads take,
 * the question "is it the physics" asked of every game that loads them. Said
 * when their number changes and while they take 1% of a core or more. A
 * thread's module is looked up once by entry point (naming takes Wine's
 * virtual_mutex: outside the registry's lock, on the flusher alone). */
#define NX_PHYSX_CACHE 32

static void physx_report( const struct nx_prof_row *rows, unsigned int count )
{
    static struct { uint64_t start; const char *generation; char name[32]; } cache[NX_PHYSX_CACHE];
    static unsigned int cached, said;
    struct nx_prof_physx physx;
    char line[NX_PROF_LINE], name[48];
    unsigned int i, c;
    void *base;

    memset( &physx, 0, sizeof(physx) );
    for (i = 0; i < count; i++)
    {
        const char *generation = NULL;

        if (rows[i].kind != 'w' || !rows[i].start) continue;
        for (c = 0; c < cached; c++)
            if (cache[c].start == rows[i].start) break;
        if (c == cached)
        {
            name[0] = 0;
            if (image_at( rows[i].start, &base, name, sizeof(name) ) && name[0])
                generation = nx_prof_physx_module( name );
            if (cached == NX_PHYSX_CACHE)
            {
                if (generation) nx_prof_physx_add( &physx, name, generation, rows[i].tid, rows[i].permille );
                continue;
            }
            cache[c].start = rows[i].start;
            cache[c].generation = generation;
            snprintf( cache[c].name, sizeof(cache[c].name), "%s", generation ? name : "" );
            cached++;
        }
        if (cache[c].generation)
            nx_prof_physx_add( &physx, cache[c].name, cache[c].generation, rows[i].tid, rows[i].permille );
    }
    if (!physx.threads || (physx.threads == said && physx.permille < 10)) return;
    said = physx.threads;
    nx_prof_physx_line( line, sizeof(line), &physx, __atomic_load_n( &affinity_all_cores, __ATOMIC_RELAXED ),
                        &wine_nx_affinity_all_cores_free && wine_nx_affinity_all_cores_free );
    wine_nx_runtime_trace( line );
}

/* The program's sound threads among the rows (thread_profile.h, NX_AUDIO_*):
 * a name or a module that says so, the writers' siblings; the marks kept in
 * the registry for the spread's spill, and an [AUDIO] line for each thread
 * the first time. A module is named once by entry point, outside the
 * registry's lock (it takes Wine's virtual_mutex), as for [PHYSX]. */
static void audio_marks( struct nx_prof_row *rows, unsigned int count )
{
    static struct { uint64_t start; int audio; } cache[NX_AUDIO_CACHE];
    static unsigned int cached;
    static uint64_t starts[NX_PROF_MAX_THREADS];
    static unsigned int marks[NX_PROF_MAX_THREADS];
    char lines[4][160], name[48];
    unsigned int i, c, said = 0;
    void *base;

    for (i = 0; i < count; i++)
    {
        starts[i] = rows[i].kind == 'w' ? rows[i].start : 0;
        marks[i] = rows[i].kind == 'w' ? rows[i].audio : 0;
        if (rows[i].kind != 'w') continue;
        if (nx_thread_audio_name( rows[i].name )) marks[i] |= NX_AUDIO_NAMED;
        if (!rows[i].start || (marks[i] & NX_AUDIO_MODULE)) continue;
        for (c = 0; c < cached; c++)
            if (cache[c].start == rows[i].start) break;
        if (c == cached)
        {
            int audio;

            name[0] = 0;
            audio = image_at( rows[i].start, &base, name, sizeof(name) ) && nx_thread_audio_module( name );
            if (audio) marks[i] |= NX_AUDIO_MODULE;
            if (cached == NX_AUDIO_CACHE) continue;
            cache[c].start = rows[i].start;
            cache[c].audio = audio;
            cached++;
        }
        else if (cache[c].audio) marks[i] |= NX_AUDIO_MODULE;
    }
    nx_thread_audio_siblings( starts, marks, count );
    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < count; i++)
    {
        unsigned int j;

        rows[i].audio = marks[i];
        if (!marks[i]) continue;
        for (j = 0; j < NX_PROF_MAX_THREADS; j++)
        {
            struct nx_prof_thread *thread = &registry[j];

            if (thread->handle != rows[i].handle || thread->tid != rows[i].tid) continue;
            __atomic_fetch_or( &thread->audio, marks[i] & ~NX_AUDIO_WRITER, __ATOMIC_RELAXED );
            if (!thread->audio_said && said < 4)
            {
                thread->audio_said = 1;
                snprintf( lines[said++], sizeof(lines[0]), "[AUDIO] the game's sound thread: %uw%s%s (%s), "
                          "%u.%u%% of a core; ~audio in [THREADS]", rows[i].tid, rows[i].name[0] ? ":" : "",
                          rows[i].name, nx_thread_audio_why( marks[i] ), rows[i].permille / 10, rows[i].permille % 10 );
            }
            break;
        }
    }
    pthread_mutex_unlock( &registry_mutex );
    for (i = 0; i < said; i++) wine_nx_runtime_trace( lines[i] );
}

void wine_nx_thread_report( void )
{
    static u64 last;
    static int core_ticks_said;
    struct nx_prof_row rows[NX_PROF_MAX_THREADS], row;
    u64 now = armGetSystemTick(), interval = last ? now - last : 0;
    unsigned int count = 0, total = 0, i, j, c;
    char line[NX_PROF_LINE + 24], seen[2 * NX_PROF_CORES];
    int len;

    last = now;
    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];
        uint64_t ticks;

        if (!thread->handle) continue;
        ticks = thread_ticks( thread->handle );
        row.handle = thread->handle;
        row.tid = thread->tid;
        row.kind = thread->kind;
        memcpy( row.name, thread->name, sizeof(row.name) );
        row.start = __atomic_load_n( &thread->start, __ATOMIC_RELAXED );
        row.audio = __atomic_load_n( &thread->audio, __ATOMIC_RELAXED );
        row.teb = thread->teb;
        row.permille = nx_prof_permille( ticks, thread->last_ticks, interval );
        if (R_FAILED( svcGetThreadCoreMask( &row.core, &row.mask, thread->handle ) ))
        {
            row.core = thread->core;
            row.mask = 0;
        }
        for (c = 0; c < NX_PROF_CORES; c++)
        {
            unsigned int looks = __atomic_load_n( &thread->core_seen[c], __ATOMIC_RELAXED );

            row.seen[c] = looks - thread->core_reported[c];
            thread->core_reported[c] = looks;
        }
        {
            unsigned int calls = __atomic_load_n( &thread->syscalls, __ATOMIC_RELAXED );

            row.syscalls = calls - thread->syscalls_reported;
            thread->syscalls_reported = calls;
        }
        thread->last_ticks = ticks;
        for (j = count++; j > 0 && rows[j - 1].permille < row.permille; j--) rows[j] = rows[j - 1];
        rows[j] = row;
        total += row.permille;
    }
    pthread_mutex_unlock( &registry_mutex );
    if (!interval)
    {
        sync_report( 0 );  /* the first call starts the counts */
        return;
    }

    /* tid, w (Wine) or s (server connection), @core, share of that core. The
     * core is the ideal one the kernel keeps; a Wine thread that may run on
     * more than one, or was seen off its one, has the cores it was seen on
     * after it: @-1[0+2] (thread_profile.h, nx_prof_seen_cores). Then its
     * system calls a second, in thousands, from 100 a second: sc=12.5k
     * (which thread makes them, and so what a cheaper call or a
     * call fewer would give it). */
    audio_marks( rows, count );
    len = appendf( line, 0, "[THREADS] %u threads use %u.%02u cores:", count, total / 1000, total % 1000 / 10 );
    for (i = 0; i < count && i < 12 && rows[i].permille >= 5; i++)
    {
        int shown = rows[i].kind == 'w' && nx_prof_seen_cores( seen, sizeof(seen), rows[i].seen, rows[i].mask );
        char module[48] = "", export[24], calls[24] = "";
        unsigned long long rate = (unsigned long long)rows[i].syscalls * 1000000000ull / armTicksToNs( interval );
        void *base;

        /* Unnamed: "<module+offset>", the offset telling apart threads of one module. */
        if (!rows[i].name[0] && rows[i].start && image_at( rows[i].start, &base, export, sizeof(export) ))
            snprintf( module, sizeof(module), "<%s+%llx>", export[0] ? export : "exe",
                      (unsigned long long)(rows[i].start - (uintptr_t)base) );
        if (rate >= 100) snprintf( calls, sizeof(calls), " sc=%llu.%lluk", rate / 1000, rate % 1000 / 100 );
        len = appendf( line, len, " %u%c%s%s%s%s@%d%s%s%s %u.%u%%%s", rows[i].tid, rows[i].kind,
                       rows[i].name[0] || module[0] ? ":" : "", rows[i].name, module,
                       rows[i].audio ? "~audio" : "", (int)rows[i].core,
                       shown ? "[" : "",
                       shown ? seen : "", shown ? "]" : "", rows[i].permille / 10, rows[i].permille % 10, calls );
    }
    wine_nx_runtime_trace( line );
    physx_report( rows, count );
    if (!core_ticks_said && count && rows[0].kind == 'w' && rows[0].permille >= 100)
    {
        core_ticks_said = 1;
        core_ticks_told( rows[0].handle );
    }
    sync_report( interval );
    if (profiling) server_report();
    if (profiling) profile_report( rows, count );
}

/* Names the threads that did not stop, so the wait they are in can be found. */
void wine_nx_threads_report_unparked( void )
{
    Handle self = threadGetCurHandle();
    char line[256];
    unsigned int i;
    int len;

    len = appendf( line, 0, "[QUIT] still running:" );
    for (i = 0; i < NX_PROF_MAX_THREADS && len < 200; i++)
    {
        if (!registry[i].handle || registry[i].handle == self || registry[i].kind == 'c') continue;
        if (registry[i].parked) continue;
        /* +held: in a system call, suspended; +suspended: asked to stop, not yet stopped. */
        len = appendf( line, len, " %u%c%s", registry[i].tid, registry[i].kind,
                       stop_state( &registry[i] ) & WINE_NX_STOP_HELD ? "+held" :
                       stop_state( &registry[i] ) & WINE_NX_STOP_SUSPEND ? "+suspended" : "" );
    }
    wine_nx_runtime_trace( line );
}

void wine_nx_thread_affinity_fixed( void )
{
    Handle handle = threadGetCurHandle();
    unsigned int i;

    affinity_fixed = 1;
    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
        if (registry[i].handle == handle)
        {
            registry[i].fixed = 1;
            registry[i].migratable = 0;
        }
    pthread_mutex_unlock( &registry_mutex );
}

/* Thread spreading (core_spread.h): how idle each core was, and one move a
 * round at most beside the balancer's. */
#define NX_SPREAD_LOG_ROUNDS 5  /* a [CORES] line every 10 s */

static struct nx_spread_core spread_cores[NX_SPREAD_CORES];
static struct nx_spread_state spread_state;
static unsigned int spread_moves[NX_SPREAD_KINDS];
/* The game's sound thread to core 3 first (core_spread.h, NX_SPREAD_AUDIO_*):
 * on unless audio-core3=0, and its gap guard. */
static int spread_audio_enabled = 1;
static struct nx_spread_audio spread_audio;
/* audio_unix.c: playback gaps so far. */
extern unsigned int wine_nx_audio_underruns __attribute__((weak));

/* Shared cores (core_place.h): the guard's mode, under the registry's lock;
 * the shared cores while the program's threads share them, 0 while pinned,
 * read without it by horizon_pin_current_thread for a new thread; the last
 * round's frames and ticks (spread_measure). OFF until the game is
 * configured (wine_nx_thread_configure_shared): the launcher stays pinned. */
static struct nx_place_state place_state;
/* An idle own core opened to the others (core_place.h): its state and
 * guard, under the registry's lock; OFF until configured
 * (wine_nx_thread_configure_open). */
static struct nx_place_open place_open_state;
static unsigned int place_shared_mask, place_owned_mask;
static unsigned int place_frames;
static u64 place_ticks;

/* The kernel gives a core's idle tick count only to a thread running on that
 * core (svcGetInfo InfoType_IdleTickCount; libnx: "only usable with current
 * thread's core"). The calling thread goes there on a one-core mask, reads it
 * and says when; a core it does not reach in a few tries is not read. */
static int core_idle_read( unsigned int core, u64 *idle, u64 *when )
{
    unsigned int tries;

    if (R_FAILED( __real_svcSetThreadCoreMask( CUR_THREAD_HANDLE, (s32)core, 1u << core ) )) return 0;
    for (tries = 0; tries < 4; tries++)
    {
        if (R_SUCCEEDED( svcGetInfo( idle, InfoType_IdleTickCount, INVALID_HANDLE, core ) ))
        {
            *when = armGetSystemTick();
            return 1;
        }
        svcSleepThread( 0 );
    }
    return 0;
}

/* runtime.c: every frame drawn so far, whichever way it reached the screen. */
extern unsigned int wine_nx_frames_now( void ) __attribute__((weak));

/* The listed threads' ticks since the last round, put on the cores they ran
 * on (core_spread.h, nx_spread_place), into ours. */
static void spread_ours( struct nx_spread_ours *ours )
{
    unsigned int seen[NX_SPREAD_CORES], i, c;
    uint64_t ticks;
    u64 mask;
    s32 core;

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];

        if (!thread->handle || !(ticks = thread_ticks( thread->handle ))) continue;
        if (R_FAILED( svcGetThreadCoreMask( &core, &mask, thread->handle ) )) mask = 0;
        thread->seen_core = -1;
        for (c = 0; c < NX_SPREAD_CORES; c++)
        {
            unsigned int looks = __atomic_load_n( &thread->core_seen[c], __ATOMIC_RELAXED );

            seen[c] = looks - thread->core_measured[c];
            thread->core_measured[c] = looks;
            if (seen[c] && (thread->seen_core < 0 || seen[c] > seen[thread->seen_core])) thread->seen_core = (int)c;
        }
        nx_spread_place( ours, ticks > thread->cores_ticks ? ticks - thread->cores_ticks : 0, mask, seen );
        thread->cores_ticks = ticks;
    }
    pthread_mutex_unlock( &registry_mutex );
}

/* Each core's busy share since the last call, into spread_cores, by the
 * balancer's thread (the log flusher, every two seconds), which visits cores
 * 0-2, and 3 where graphics workers may use it, for a few microseconds each
 * and then goes back to its own cores. The idle count sees what the thread
 * list cannot: the system's threads, the GPU driver's, the audio's. Every
 * NX_SPREAD_LOG_ROUNDS calls a [CORES] line gives the shares over that time
 * and the moves made so far, then what of each core the listed threads did
 * not use, and the frames a second, balancer or not, profiler or not. */
static void spread_measure( void )
{
    static u64 last_idle[NX_SPREAD_CORES], last_when[NX_SPREAD_CORES], sum_idle[NX_SPREAD_CORES];
    static unsigned long long sum_span[NX_SPREAD_CORES];
    static struct nx_spread_ours ours;
    static u64 frames_when, round_when;
    static unsigned int rounds, unread, frames_last, round_frames;
    struct nx_spread_core shown[NX_SPREAD_CORES];
    unsigned int c, count = four_cores_enabled ? NX_SPREAD_CORES : NX_SPREAD_CORE3, read = 0, frames = 0;
    u64 process_mask, mask, idle, when, window = 0, now;
    char line[NX_PROF_LINE];
    enum nx_place_mode mode;
    long fps = -1;
    s32 core;

    for (c = 0; c < NX_SPREAD_CORES; c++) spread_cores[c].known = 0;
    if (R_FAILED( svcGetInfo( &process_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) ) ||
        R_FAILED( svcGetThreadCoreMask( &core, &mask, CUR_THREAD_HANDLE ) )) return;
    for (c = 0; c < count; c++)
    {
        if (!(process_mask & (1ull << c)) || !core_idle_read( c, &idle, &when ))
        {
            last_when[c] = 0;
            continue;
        }
        read++;
        if (last_when[c] && when > last_when[c] && idle >= last_idle[c])
        {
            spread_cores[c].busy = nx_spread_busy( idle, last_idle[c], when - last_when[c] );
            spread_cores[c].known = 1;
            sum_idle[c] += idle - last_idle[c];
            sum_span[c] += when - last_when[c];
        }
        last_idle[c] = idle;
        last_when[c] = when;
    }
    __real_svcSetThreadCoreMask( CUR_THREAD_HANDLE, core, (u32)mask );
    spread_ours( &ours );
    /* The first round has no busy shares: what the threads did since they
     * started is not on the cores' account. */
    if (!rounds) memset( &ours, 0, sizeof(ours) );
    now = armGetSystemTick();
    if (&wine_nx_frames_now) frames = wine_nx_frames_now();
    if (!frames_when)
    {
        frames_when = round_when = now;
        frames_last = round_frames = frames;
    }
    /* The round's own, for the frame guard of shared cores. */
    place_frames = &wine_nx_frames_now ? frames - round_frames : 0;
    place_ticks = &wine_nx_frames_now ? now - round_when : 0;
    round_frames = frames;
    round_when = now;
    /* Every round, so that a core's peak fades at the same pace whether or not
     * the rules run. */
    nx_spread_remember( &spread_state, spread_cores );
    if (!read && !unread++)
        wine_nx_runtime_trace( "[CORES] idle ticks could not be read; thread spread has nothing to go by" );
    if (++rounds % NX_SPREAD_LOG_ROUNDS) return;
    if (&wine_nx_frames_now && now > frames_when)
        fps = (long)nx_spread_fps_tenths( frames - frames_last, now - frames_when );
    frames_when = now;
    frames_last = frames;
    for (c = 0; c < NX_SPREAD_CORES; c++)
    {
        shown[c].known = sum_span[c] != 0;
        shown[c].busy = nx_spread_busy( sum_idle[c], 0, sum_span[c] );
        if (sum_span[c] > window) window = sum_span[c];
    }
    pthread_mutex_lock( &registry_mutex );
    mode = place_state.mode;
    pthread_mutex_unlock( &registry_mutex );
    nx_place_cores_line( line, sizeof(line),
                         nx_spread_other_line( line, sizeof(line),
                                               nx_spread_cores_line( line, sizeof(line), shown, count,
                                                                     NX_SPREAD_LOG_ROUNDS * 2,
                                                                     spread_enabled && wine_nx_balance_enabled,
                                                                     spread_moves ),
                                               shown, sum_span, &ours, count, window, fps ),
                         mode, __atomic_load_n( &place_shared_mask, __ATOMIC_RELAXED ),
                         __atomic_load_n( &place_owned_mask, __ATOMIC_RELAXED ) );
    wine_nx_runtime_trace( line );
    {
        struct nx_spread_native natives[NX_SPREAD_NATIVES];
        unsigned int n = wine_nx_threads_named_ticks( natives, NX_SPREAD_NATIVES );

        if (nx_spread_native_line( line, sizeof(line), natives, n, shown, sum_span, &ours, count, window,
                                   NX_SPREAD_LOG_ROUNDS * 2 ) > 0)
            wine_nx_runtime_trace( line );
    }
    memset( &ours, 0, sizeof(ours) );
    for (c = 0; c < NX_SPREAD_CORES; c++) sum_idle[c] = sum_span[c] = 0;
}

/* One round of the rules, with the loads the balancer has just measured, by
 * registry slot. Writes the [BALANCE] line of a move made, or nothing. */
/* The gap guard of the game's sound thread on core 3, every round: more
 * playback gaps since it went, and it comes back to cores 0-2, none going for
 * a minute, none this run after the second time. Marks the sound threads
 * that must stay. 1 if it moved one. */
static int spread_audio_guard_locked( struct nx_spread_thread *threads, const unsigned int *owner,
                                      unsigned int count, char *line, size_t size )
{
    unsigned int gaps = &wine_nx_audio_underruns ? __atomic_load_n( &wine_nx_audio_underruns, __ATOMIC_RELAXED ) : 0;
    unsigned int i, led;
    enum nx_spread_audio_event event;
    int on = 0, moved = 0, to;

    for (i = 0; i < count; i++)
        if (threads[i].audio && threads[i].spilled && threads[i].helper) on = 1;
    event = nx_spread_audio_round( &spread_audio, gaps, on );
    for (i = 0; i < count; i++) threads[i].stay = threads[i].audio && !nx_spread_audio_allowed( &spread_audio );
    if (event == NX_SPREAD_AUDIO_NONE) return 0;
    led = spread_state.shared ? 7u & ~spread_state.shared : nx_spread_led( threads, count );
    for (i = 0; i < count; i++)
    {
        struct nx_prof_thread *thread = &registry[owner[i]];

        if (!threads[i].audio || !threads[i].spilled || !threads[i].helper) continue;
        if ((to = nx_spread_least( spread_cores, led )) < 0) to = 0;
        if (!restore_thread_locked( thread, to, spread_state.shared ? spread_state.shared : 1u << to )) continue;
        thread->spread = 1;
        thread->spilled = 0;
        thread->spread_hold = NX_SPREAD_HOLD;
        snprintf( line, size, "[BALANCE] spread %uw%s%s 3->%d: the game's sound thread back, %u playback gaps on "
                  "core 3 against %u in the 10 s before; %s", thread->tid, thread->name[0] ? ":" : "", thread->name,
                  to, spread_audio.told, spread_audio.before,
                  event == NX_SPREAD_AUDIO_OFF ? "no sound thread goes to core 3 again this run"
                                               : "none goes there for a minute" );
        moved = 1;
    }
    return moved;
}

static void spread_round_locked( const unsigned int *loads, char *line, size_t size )
{
    /* Off the flusher's stack, which the balancer already fills: the
     * registry's lock guards them. */
    static struct nx_spread_thread threads[NX_PROF_MAX_THREADS];
    static unsigned int owner[NX_PROF_MAX_THREADS];
    unsigned int count = 0, i, j;
    struct nx_prof_thread *thread;
    struct nx_spread_move move;
    int done = 0;
    u64 mask;
    s32 core;

    line[0] = 0;
    spread_state.shared = place_shared_mask;
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_spread_thread *t = &threads[count];

        thread = &registry[i];
        if (!thread->handle || thread->kind != 'w') continue;
        memset( t, 0, sizeof(*t) );
        t->id = thread->tid;
        t->load = loads[i];
        t->core = -1;
        t->graphics = nx_thread_graphics_worker( thread->name );
        t->helper = thread->helper;
        t->spread = thread->spread;
        t->spilled = thread->spilled;
        t->before = thread->spilled ? thread->spill_load : 0;
        t->fixed = thread->fixed || thread->migratable;
        t->main = thread->main;
        t->hold = thread->spread_hold;
        t->audio = spread_audio_enabled && thread->audio;
        if (R_SUCCEEDED( svcGetThreadCoreMask( &core, &mask, thread->handle ) ) && mask && !(mask & (mask - 1)))
            t->core = __builtin_ctzll( mask );
        /* Free on the shared cores: where it was seen most. */
        else if (spread_state.shared && thread->seen_core >= 0 && thread->seen_core < NX_SPREAD_CORE3)
            t->core = thread->seen_core;
        for (j = 0; j < NX_PROF_MAX_THREADS; j++)
            if (registry[j].handle && registry[j].kind == 's' && registry[j].tid == thread->tid) t->load += loads[j];
        owner[count++] = i;
    }
    if (spread_audio_enabled && spread_audio_guard_locked( threads, owner, count, line, size )) return;
    if (nx_spread_step( &spread_state, spread_cores, four_cores_enabled, threads, count, &move ) == NX_SPREAD_NONE)
        return;
    thread = &registry[owner[move.thread]];
    switch (move.kind)
    {
    case NX_SPREAD_OFF_CORE3:
        /* Its priority from before core 3, on the one core, or on the shared
         * ones while the program's threads share them. */
        if ((done = restore_thread_locked( thread, move.to,
                                           spread_state.shared ? spread_state.shared : 1u << move.to )))
        {
            thread->spread = 1;
            thread->spilled = 0;
        }
        break;
    case NX_SPREAD_BACK_CORE3:
        if ((done = offload_thread_locked( thread ) > 0)) thread->spread = 0;
        break;
    case NX_SPREAD_SPILL:
        if ((done = offload_thread_locked( thread ) > 0))
        {
            thread->spread = 0;
            thread->spilled = 1;
            thread->spill_load = threads[move.thread].load;
        }
        break;
    default:
        done = R_SUCCEEDED( svcSetThreadCoreMask( thread->handle, move.to, 1u << move.to ) );
        if (done && thread->teb && &horizon_follow_thread_cores)
            horizon_follow_thread_cores( (void *)(uintptr_t)thread->teb, 1u << move.to );
        break;
    }
    if (!done)
    {
        snprintf( line, size, "[BALANCE] spread %uw: could not move it %d->%d", thread->tid, move.from, move.to );
        return;
    }
    thread->spread_hold = NX_SPREAD_HOLD;
    spread_moves[move.kind]++;
    nx_spread_describe( line, size, &move, &threads[move.thread], thread->name, spread_cores,
                        spread_moves[move.kind] );
}

/* audio-core3=0 in a game's settings: the game's sound thread is spilled
 * onto core 3 only as any other thread (core_spread.h, NX_SPREAD_AUDIO_*). */
void wine_nx_thread_configure_audio_core3( int enabled )
{
    char line[320];

    pthread_mutex_lock( &registry_mutex );
    spread_audio_enabled = enabled;
    memset( &spread_audio, 0, sizeof(spread_audio) );
    pthread_mutex_unlock( &registry_mutex );
    if (!enabled) snprintf( line, sizeof(line), "[CORES] the game's sound thread to core 3 first: off (audio-core3=0)" );
    else snprintf( line, sizeof(line), "[CORES] the game's sound thread to core 3 first: on, while cores 0-2 are 80%% "
                   "busy and core 3 has room; back on more playback gaps (audio-core3=0 turns it off)" );
    wine_nx_runtime_trace( line );
}

/* Shared cores (core_place.h). After wine_nx_thread_configure_spread: they
 * go with thread spreading and the balancer's rounds, which measure for them. */
void wine_nx_thread_configure_shared( int enabled )
{
    const char *off = !enabled ? "shared-cores=0" : !wine_nx_balance_enabled ? "core balancing is off"
                    : !spread_enabled ? "thread spread is off" : NULL;
    char line[320];

    pthread_mutex_lock( &registry_mutex );
    memset( &place_state, 0, sizeof(place_state) );
    place_state.mode = off ? NX_PLACE_OFF : NX_PLACE_WAIT;
    __atomic_store_n( &place_shared_mask, 0, __ATOMIC_RELAXED );
    __atomic_store_n( &place_owned_mask, 0, __ATOMIC_RELAXED );
    pthread_mutex_unlock( &registry_mutex );
    if (off) snprintf( line, sizeof(line), "[CORES] shared cores off (%s): each thread pinned to one core", off );
    else snprintf( line, sizeof(line), "[CORES] shared cores on: once frames flow the game's threads share cores "
                   "0-2 and one 75%%+ busy gets a core of its own; a frame guard pins them again if that draws "
                   "fewer frames (shared-cores=0 turns it off)" );
    wine_nx_runtime_trace( line );
}

/* own-core-open=0 in a game's settings: an own core is never opened to the
 * other threads (core_place.h, nx_place_open_round). After
 * wine_nx_thread_configure_shared and the lock boost's: it needs shared
 * cores and priority 58. */
void wine_nx_thread_configure_open( int enabled )
{
    const char *off = !enabled ? "own-core-open=0" : place_state.mode == NX_PLACE_OFF ? "shared cores are off" : NULL;
    u64 priorities = 0;
    char line[320];

    if (!off && (R_FAILED( svcGetInfo( &priorities, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0 ) ) ||
                 !(priorities & (1ull << NX_PLACE_OPEN_PRIORITY))))
        off = "this process may not use priority 58";
    pthread_mutex_lock( &registry_mutex );
    nx_place_open_reset( &place_open_state, !off );
    pthread_mutex_unlock( &registry_mutex );
    if (off) snprintf( line, sizeof(line), "[CORES] own core opening off (%s)", off );
    else snprintf( line, sizeof(line), "[CORES] own core opening on: an own core under 70%% busy while the shared "
                   "cores are 90%% busy is opened to the other threads, its owner first at priority 58; a frame "
                   "guard closes it again if that draws fewer frames (own-core-open=0 turns it off)" );
    wine_nx_runtime_trace( line );
}

/* The owner of an open core at 58, or back at 59 (core_place.h). Not while
 * it waits for a lock at 58 (the lock boost): the next round. Raised only
 * from 59, and lowered only from 58: a priority the program or core 3 gave
 * it meanwhile is theirs. 1 if it is where it should be. */
static int place_priority_locked( struct nx_prof_thread *thread, int raise )
{
    s32 priority;
    int done = 0;

    if (!nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_SETTING )) return 0;
    if (R_SUCCEEDED( svcGetThreadPriority( &priority, thread->handle ) ))
    {
        if (!raise)
        {
            if (priority == NX_PLACE_OPEN_PRIORITY && !thread->helper)
                svcSetThreadPriority( thread->handle, NX_LOCK_BOOST_FROM );
            thread->place_raised = 0;
            done = 1;
        }
        else if (priority == NX_LOCK_BOOST_FROM && !thread->helper &&
                 R_SUCCEEDED( svcSetThreadPriority( thread->handle, NX_PLACE_OPEN_PRIORITY ) ))
            done = thread->place_raised = 1;
    }
    nx_lock_boost_release( &thread->boost );
    return done;
}

/* horizon_pin_current_thread: the cores a new thread of the program shares,
 * 0 while they are pinned. */
unsigned int wine_nx_thread_shared_cores( void )
{
    return __atomic_load_n( &place_shared_mask, __ATOMIC_RELAXED );
}

/* The one core a thread is pinned to when shared cores end: where it was seen
 * most, or its ideal core, or the next of the cores in turn. */
static unsigned int place_one_core( unsigned int allowed, int seen, s32 ideal )
{
    static unsigned int turn;
    unsigned int pick, c;

    if (seen >= 0 && seen < NX_PLACE_CORES && (allowed & (1u << seen))) return 1u << seen;
    if (ideal >= 0 && ideal < NX_PLACE_CORES && (allowed & (1u << ideal))) return 1u << ideal;
    pick = turn++ % (unsigned int)__builtin_popcount( allowed );
    for (c = 0; c < NX_PLACE_CORES; c++)
        if ((allowed & (1u << c)) && !pick--) return 1u << c;
    return allowed & -allowed;
}

/* A thread's cores set by the placement, its server connection thread
 * following: its ideal core kept if it is one of them, else the first. The
 * kernel moves a thread only if the core it runs on left its mask. */
static int place_set_locked( struct nx_prof_thread *thread, u32 want, s32 ideal )
{
    if (ideal < 0 || ideal >= NX_PLACE_CORES || !(want & (1u << ideal))) ideal = __builtin_ctz( want );
    if (R_FAILED( svcSetThreadCoreMask( thread->handle, ideal, want ) )) return 0;
    if (thread->teb && &horizon_follow_thread_cores)
        horizon_follow_thread_cores( (void *)(uintptr_t)thread->teb, want );
    return 1;
}

/* One round of shared cores, with the loads the balancer has just measured,
 * by registry slot: the guard, then while shared an own core given or taken
 * back, and every movable thread's cores made what the placement says. On
 * the way back to pinned each thread shared goes to one core. Writes the
 * [PLACE] lines of what happened into line and own. */
static void place_round_locked( const unsigned int *loads, char *line, char *own, char *opening, size_t size )
{
    /* Off the flusher's stack: the registry's lock guards them. */
    static struct nx_place_thread threads[NX_PROF_MAX_THREADS];
    static unsigned int owner[NX_PROF_MAX_THREADS];
    static u64 masks[NX_PROF_MAX_THREADS];
    static s32 ideals[NX_PROF_MAX_THREADS];
    unsigned int count = 0, allowed, owned, shared, opened, i, j;
    struct nx_place_change change;
    enum nx_place_event event;
    enum nx_place_open_event open_event;
    u64 process_mask;
    int now;

    line[0] = own[0] = opening[0] = 0;
    if (place_state.mode == NX_PLACE_OFF ||
        R_FAILED( svcGetInfo( &process_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) ) ||
        !(allowed = (unsigned int)process_mask & 7)) return;
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];
        struct nx_place_thread *t = &threads[count];

        if (!thread->handle || thread->kind != 'w') continue;
        memset( t, 0, sizeof(*t) );
        t->id = thread->tid;
        t->load = loads[i];
        for (j = 0; j < NX_PROF_MAX_THREADS; j++)
            if (registry[j].handle && registry[j].kind == 's' && registry[j].tid == thread->tid) t->load += loads[j];
        t->smooth = thread->place_smooth;
        t->high = thread->place_high;
        t->low = thread->place_low;
        t->hold = thread->place_hold;
        t->own = thread->place_own - 1;
        t->open = thread->place_open;
        t->core = ideals[count] = -1;
        if (R_FAILED( svcGetThreadCoreMask( &ideals[count], &masks[count], thread->handle ) )) masks[count] = 0;
        if (masks[count] && !(masks[count] & (masks[count] - 1))) t->core = __builtin_ctzll( masks[count] );
        t->seen = thread->seen_core < NX_PLACE_CORES ? thread->seen_core : -1;
        t->pinned = thread->fixed;
        /* Not one the program pinned, not on core 3 (core_spread.h has it),
         * not compiling a pipeline on all cores for a moment. */
        t->movable = masks[count] && !thread->fixed && !thread->helper &&
                     thread->migratable != NX_SHADER_AFFINITY_PIPELINE;
        t->candidate = t->movable && !thread->migratable && !nx_thread_graphics_worker( thread->name );
        t->paused = thread->migratable == NX_SHADER_AFFINITY_PIPELINE;
        t->main = thread->main;
        owner[count++] = i;
    }
    nx_place_observe( threads, count );
    event = nx_place_guard( &place_state, place_frames, place_ticks );
    now = nx_place_sharing( place_state.mode );
    nx_place_guard_line( line, size, event, &place_state );
    if (now && nx_place_choose( &place_state, spread_cores, allowed,
                                nx_place_fps( place_frames, place_ticks ) >= NX_PLACE_FLOW, threads, count,
                                &change ) != NX_PLACE_KEEP)
    {
        struct nx_place_thread *t = &threads[change.thread];

        t->own = change.kind == NX_PLACE_GIVE ? change.core : -1;
        t->hold = NX_PLACE_HOLD;
        nx_place_change_line( own, size, &change, t, registry[owner[change.thread]].name,
                              allowed & ~nx_place_owned( threads, count ) );
    }
    /* An idle own core opened, or closed; its owner at 58 for it, or back at
     * 59. One whose priority could not be raised is not opened: just picked,
     * not opened at all (nx_place_open_refused, its own line); open already,
     * closed the next round. None opened for a minute either way. */
    open_event = nx_place_open_round( &place_open_state, now, spread_cores, allowed, place_frames, place_ticks,
                                      threads, count );
    for (i = 0; i < count; i++)
    {
        struct nx_prof_thread *thread = &registry[owner[i]];

        if (threads[i].open != thread->place_raised && !place_priority_locked( thread, threads[i].open ) &&
            threads[i].open)
        {
            if (open_event == NX_PLACE_OPEN_OPENED && threads[i].id == place_open_state.id)
                open_event = nx_place_open_refused( &place_open_state, threads, count );
            else
            {
                threads[i].open = 0;
                place_open_state.since = 0;
            }
        }
        if (open_event != NX_PLACE_OPEN_NONE && threads[i].id == place_open_state.id)
            nx_place_open_line( opening, size, open_event, &place_open_state, thread->name );
    }
    /* Its owner gone: the line without its name. */
    if (open_event != NX_PLACE_OPEN_NONE && !opening[0])
        nx_place_open_line( opening, size, open_event, &place_open_state, "" );
    /* Pinned, an own core means nothing: the balancer may move any thread. */
    for (i = 0; !now && i < count; i++) threads[i].own = -1;
    owned = nx_place_owned( threads, count );
    opened = now ? nx_place_open_cores( threads, count ) : 0;
    shared = now ? allowed & ~owned : 0;
    for (i = 0; i < count; i++)
    {
        struct nx_prof_thread *thread = &registry[owner[i]];
        struct nx_place_thread *t = &threads[i];
        u32 want = 0;

        if (t->movable && now) want = t->own >= 0 ? 1u << t->own : shared | opened;
        /* Pinned: one core each, a shader worker's all of 0-2 as
         * migrate_shader_locked gives them. Every round, not only the one
         * leaving shared: a thread starting as the guard pins again, or out
         * of a pipeline's compile, may hold the shared cores, and the
         * balancer pins only busy threads. */
        else if (t->movable && !now && (masks[i] & (masks[i] - 1)))
            want = thread->migratable ? allowed : place_one_core( allowed, t->seen, ideals[i] );
        if (want && want != masks[i]) place_set_locked( thread, want, ideals[i] );
        thread->place_smooth = t->smooth;
        thread->place_high = t->high;
        thread->place_low = t->low;
        thread->place_hold = t->hold;
        thread->place_own = t->own + 1;
        thread->place_open = t->open;
    }
    __atomic_store_n( &place_shared_mask, shared | opened, __ATOMIC_RELAXED );
    __atomic_store_n( &place_owned_mask, now ? owned : 0, __ATOMIC_RELAXED );
}

/* Threads start pinned round-robin (horizon_pin_current_thread), before anyone
 * knows which will be busy: in NFSU2 the Direct3D drawing thread shared its
 * core with a worker and server threads while another core idled, and the main
 * thread ran on any core. This measures the last two seconds and moves threads
 * when that clearly lowers the busiest core's load, or when a busy thread is on
 * no single core. A server connection thread's load counts for its client.
 * In a round where it moves nothing, thread spreading may make one move of its
 * own (core_spread.h); a thread the spread moved is left alone for a while. */
void wine_nx_thread_balance( void )
{
    static u64 last;
    /* Only the flusher calls this: the [PLACE] lines off its stack. */
    static char place_line[320], own_line[320], open_line[320];
    struct nx_balance_thread balance[NX_PROF_MAX_THREADS];
    unsigned int loads[NX_PROF_MAX_THREADS], owner[NX_PROF_MAX_THREADS], core_ids[NX_BALANCE_MAX_CORES];
    unsigned int cores = 0, count = 0, before = 0, after = 0, i, j;
    u64 now = armGetSystemTick(), interval = last ? now - last : 0, process_mask, mask;
    char line[NX_PROF_LINE + 24], spread_line[NX_PROF_LINE];
    int len, urgent = 0, moved = 0, sharing;

    last = now;
    spread_line[0] = place_line[0] = own_line[0] = open_line[0] = 0;
    /* Outside the registry's lock: the thread visits every core. */
    spread_measure();
    if (!wine_nx_balance_enabled || R_FAILED( svcGetInfo( &process_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) ))
        return;
    process_mask &= 7;
    for (i = 0; i < 64 && cores < NX_BALANCE_MAX_CORES; i++)
        if (process_mask & (1ull << i)) core_ids[cores++] = i;

    pthread_mutex_lock( &registry_mutex );
    for (i = 0; i < NX_PROF_MAX_THREADS; i++)
    {
        uint64_t ticks;

        if (!registry[i].handle) continue;
        ticks = thread_ticks( registry[i].handle );
        loads[i] = nx_prof_permille( ticks, registry[i].balance_ticks, interval );
        registry[i].balance_ticks = ticks;
        if (registry[i].spread_hold) registry[i].spread_hold--;
    }
    /* Shared cores first: while the threads share cores the kernel lays them
     * out, and the balancer, which would pin every busy one, stays out. */
    if (interval) place_round_locked( loads, place_line, own_line, open_line, sizeof(place_line) );
    sharing = __atomic_load_n( &place_shared_mask, __ATOMIC_RELAXED ) != 0;
    for (i = 0; interval && cores > 1 && !sharing && i < NX_PROF_MAX_THREADS; i++)
    {
        struct nx_prof_thread *thread = &registry[i];
        s32 core;

        if (!thread->handle || thread->kind != 'w' || thread->helper) continue;
        balance[count].load = loads[i];
        balance[count].fixed = thread->fixed || thread->migratable || thread->spread_hold;
        balance[count].core = -1;
        if (R_SUCCEEDED( svcGetThreadCoreMask( &core, &mask, thread->handle ) ) && mask && !(mask & (mask - 1)))
            for (j = 0; j < cores; j++) if (mask == 1ull << core_ids[j]) balance[count].core = (int)j;
        for (j = 0; j < NX_PROF_MAX_THREADS; j++)
            if (registry[j].handle && registry[j].kind == 's' && registry[j].tid == thread->tid)
                balance[count].load += loads[j];
        if (balance[count].core < 0 && !balance[count].fixed && balance[count].load >= 2 * NX_BALANCE_LIGHT) urgent = 1;
        owner[count++] = i;
    }
    if (count)
    {
        after = nx_balance_assign( balance, count, cores, &before );
        moved = urgent || after + 5 * NX_BALANCE_SLACK / 3 < before;
    }
    if (!moved)
    {
        if (spread_enabled && interval) spread_round_locked( loads, spread_line, sizeof(spread_line) );
        pthread_mutex_unlock( &registry_mutex );
        if (place_line[0]) wine_nx_runtime_trace( place_line );
        if (own_line[0]) wine_nx_runtime_trace( own_line );
        if (open_line[0]) wine_nx_runtime_trace( open_line );
        if (spread_line[0]) wine_nx_runtime_trace( spread_line );
        return;
    }
    len = appendf( line, 0, "[BALANCE] busiest core %u.%u%% -> %u.%u%%:", before / 10, before % 10, after / 10, after % 10 );
    for (i = 0; i < count; i++)
    {
        struct nx_prof_thread *thread = &registry[owner[i]];
        unsigned int core_id;

        if (balance[i].new_core < 0 || balance[i].new_core == balance[i].core) continue;
        core_id = core_ids[balance[i].new_core];
        if (R_FAILED( svcSetThreadCoreMask( thread->handle, (s32)core_id, 1u << core_id ) )) continue;
        /* Still registered, so its TEB is still there. */
        if (thread->teb && &horizon_follow_thread_cores)
            horizon_follow_thread_cores( (void *)(uintptr_t)thread->teb, 1u << core_id );
        if (balance[i].core >= 0)
            len = appendf( line, len, " %uw %u->%u %u.%u%%", thread->tid, core_ids[balance[i].core], core_id,
                           balance[i].load / 10, balance[i].load % 10 );
        else
            len = appendf( line, len, " %uw any->%u %u.%u%%", thread->tid, core_id, balance[i].load / 10,
                           balance[i].load % 10 );
    }
    pthread_mutex_unlock( &registry_mutex );
    if (place_line[0]) wine_nx_runtime_trace( place_line );
    if (own_line[0]) wine_nx_runtime_trace( own_line );
    if (open_line[0]) wine_nx_runtime_trace( open_line );
    wine_nx_runtime_trace( line );
}
