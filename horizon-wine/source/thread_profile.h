/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The runtime's thread profiler (thread_profile.c): its entry points, and the
 * parts that need no kernel, shared with tests/thread_profile.c.
 */
#ifndef WINE_NX_THREAD_PROFILE_H
#define WINE_NX_THREAD_PROFILE_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

int wine_nx_four_cores_available( void );
void wine_nx_thread_configure_cores( int enabled );
/* After wine_nx_thread_configure_cores: thread spreading on or off (core_spread.h). */
void wine_nx_thread_configure_spread( int enabled );
/* After it: shared cores on or off (core_place.h), from shared-cores. */
void wine_nx_thread_configure_shared( int enabled );
/* After it and the lock boost's: an idle own core opened to the others or
 * not (core_place.h, nx_place_open_round), from own-core-open. */
void wine_nx_thread_configure_open( int enabled );
/* The game's sound thread to core 3 first or not (core_spread.h,
 * NX_SPREAD_AUDIO_*), from audio-core3. */
void wine_nx_thread_configure_audio_core3( int enabled );
unsigned int wine_nx_thread_shared_cores( void );
/* The lock boost on or off (horizon_sync_lock.h), from lock-boost in the game's settings. */
void wine_nx_lock_boost_configure( int enabled );
void wine_nx_thread_set_name( unsigned int tid, const char *name );
void wine_nx_thread_set_affinity( unsigned int tid, unsigned int mask );
unsigned int wine_nx_thread_pipeline_begin( void );
void wine_nx_thread_pipeline_end( unsigned int token );

static inline int nx_thread_graphics_worker( const char *name )
{
    return !strcmp( name, "dxvk-cs" ) || !strcmp( name, "wined3d_cs" ) || !strcmp( name, "vkd3d_queue" );
}

static inline int nx_thread_shader_worker( const char *name )
{
    return !strcmp( name, "dxvk-shader" ) || !strcmp( name, "dxvk-shader-h" ) ||
           !strcmp( name, "dxvk-shader-n" ) || !strcmp( name, "dxvk-shader-l" );
}

static inline int nx_thread_helper_available( uint64_t cores, uint64_t priorities )
{
    return !!(cores & 8) && !!(priorities & (UINT64_C(1) << 63));
}

/* [PHYSX]: a thread of PhysX or APEX, told by the module its entry point is
 * in, as [THREADS] names an unnamed one: PhysX 2.x starts each scene's
 * simulation thread in PhysXCore.dll (Mafia II: 7 threads, two of them busy,
 * none named), DmC's own 2.8 build is NTPhysX_Core_x86_r.dll, APEX's workers
 * (PxWorker00...) start in ApexFramework. The generation, from the name alone:
 * "2.x", "3.x" (PhysX3*.dll), "4.x+" (PhysX_64.dll), "APEX", "" for another
 * PhysX module (loader, cooking); NULL for none. */
static inline const char *nx_prof_physx_module( const char *name )
{
    char low[64];
    size_t i;

    for (i = 0; name[i] && i < sizeof(low) - 1; i++)
        low[i] = name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] - 'A' + 'a') : name[i];
    low[i] = 0;
    if (!strncmp( low, "apex", 4 )) return "APEX";
    if (!strstr( low, "physx" )) return NULL;
    if (strstr( low, "physx3" )) return "3.x";
    if (strstr( low, "physxcore" ) || strstr( low, "physx_core" )) return "2.x";
    if (!strncmp( low, "physx_", 6 )) return "4.x+";
    return "";
}

#define NX_PROF_PHYSX_MODULES 3
#define NX_PROF_PHYSX_BUSY    4

struct nx_prof_physx
{
    unsigned int threads, permille, busy;
    unsigned int busy_tid[NX_PROF_PHYSX_BUSY], busy_permille[NX_PROF_PHYSX_BUSY];
    unsigned int modules;
    struct { char name[32]; const char *generation; unsigned int threads; } module[NX_PROF_PHYSX_MODULES];
};

/* One thread of a PhysX module, its load in thousandths of a core; the
 * busiest kept, in the order given (the report's, busiest first). */
static inline void nx_prof_physx_add( struct nx_prof_physx *p, const char *module, const char *generation,
                                      unsigned int tid, unsigned int permille )
{
    unsigned int m;

    p->threads++;
    p->permille += permille;
    if (permille >= 5 && p->busy < NX_PROF_PHYSX_BUSY)
    {
        p->busy_tid[p->busy] = tid;
        p->busy_permille[p->busy++] = permille;
    }
    for (m = 0; m < p->modules; m++)
        if (!strcmp( p->module[m].name, module )) break;
    if (m == p->modules)
    {
        if (m == NX_PROF_PHYSX_MODULES) return;
        snprintf( p->module[m].name, sizeof(p->module[m].name), "%s", module );
        p->module[m].generation = generation;
        p->modules++;
    }
    p->module[m].threads++;
}

/* The line: threads, the share of a core they took, by module, the busiest;
 * and how many times the program asked for all cores for a thread, which
 * PhysX 2.x does for each of its threads, and what came of it. */
static inline int nx_prof_physx_line( char *line, size_t size, const struct nx_prof_physx *p,
                                      unsigned int all_cores, int all_cores_free )
{
    unsigned int i;
    int len;

    len = snprintf( line, size, "[PHYSX] %u threads start in PhysX/APEX, %u.%02u cores:", p->threads,
                    p->permille / 1000, p->permille % 1000 / 10 );
    for (i = 0; i < p->modules && len > 0 && (size_t)len < size; i++)
        len += snprintf( line + len, size - len, " %s%s%s%s %u", p->module[i].name,
                         p->module[i].generation[0] ? " (" : "", p->module[i].generation,
                         p->module[i].generation[0] ? ")" : "", p->module[i].threads );
    for (i = 0; i < p->busy && len > 0 && (size_t)len < size; i++)
        len += snprintf( line + len, size - len, "%s %uw %u.%u%%", i ? "" : "; busiest", p->busy_tid[i],
                         p->busy_permille[i] / 10, p->busy_permille[i] % 10 );
    if (len > 0 && (size_t)len < size)
        len += snprintf( line + len, size - len, "; asked for all cores %u times: %s", all_cores,
                         all_cores_free ? "the core placement's (affinity-all-cores-free)"
                                        : "pinned there, as before (affinity-all-cores-free off)" );
    return len;
}

/* The game's sound threads, marked ~audio in [THREADS] and taken first onto
 * core 3 by the spread's spill (core_spread.h). A program's own mixer is
 * dear under FEX -- Mafia II's FMOD 17-73% of a core, DmC's Wwise 67-72%,
 * Queen's Domain's Unreal mixer 15-36% -- and our part,
 * the device and its pump, is not: so the marks look for the program's.
 * Four ways, kept once found: it writes to the audio device (audio_unix.c,
 * nx_release_render_buffer: XAudio2's, DirectSound's and FMOD's feeder
 * threads); its name says sound (AudioMixerRenderThread, AK::EventManager,
 * FAudio_AudioClientThread, wine_dsound_mixer); it starts in a sound library
 * (fmodex.dll, xaudio2_9.dll); or it starts where a writer starts and few
 * threads do -- Mafia II's FMOD is in its exe, unnamed, and its mixer and
 * feeder share one entry (0x776d06), while a C runtime's one entry for every
 * thread of a program is shared by many. Our own audout threads, the device's
 * pump, match none of the words. */
#define NX_AUDIO_WRITER       1u
#define NX_AUDIO_NAMED        2u
#define NX_AUDIO_MODULE       4u
#define NX_AUDIO_SIBLING      8u
#define NX_AUDIO_SIBLINGS_MAX 6   /* threads at one entry, the writer's among them, at most */
#define NX_AUDIO_CACHE        32  /* entry points whose module was looked at */

static inline int nx_prof_has_word( const char *text, const char *const *words )
{
    char low[64];
    size_t i;

    for (i = 0; text[i] && i < sizeof(low) - 1; i++)
        low[i] = text[i] >= 'A' && text[i] <= 'Z' ? (char)(text[i] - 'A' + 'a') : text[i];
    low[i] = 0;
    for (i = 0; words[i]; i++)
        if (strstr( low, words[i] )) return 1;
    return 0;
}

static inline int nx_thread_audio_name( const char *name )
{
    static const char *const words[] = { "audio", "sound", "fmod", "mixer", "wwise", "ak::", "xaudio", "faudio",
                                         "dsound", "openal", NULL };

    if (!name || !name[0]) return 0;
    return nx_prof_has_word( name, words );
}

static inline int nx_thread_audio_module( const char *module )
{
    static const char *const words[] = { "fmod", "xaudio", "x3daudio", "dsound", "wwise", "aksound", "mss32",
                                         "mss64", "openal", "soft_oal", NULL };

    return module && module[0] && nx_prof_has_word( module, words );
}

/* The writers' siblings: each thread whose entry is a writer's, when at most
 * NX_AUDIO_SIBLINGS_MAX threads have that entry. starts: 0 for unknown. */
static inline void nx_thread_audio_siblings( const uint64_t *starts, unsigned int *marks, unsigned int count )
{
    unsigned int i, j, n;

    for (i = 0; i < count; i++)
    {
        if (!(marks[i] & NX_AUDIO_WRITER) || !starts[i]) continue;
        for (j = n = 0; j < count; j++) n += starts[j] == starts[i];
        if (n > NX_AUDIO_SIBLINGS_MAX) continue;
        for (j = 0; j < count; j++)
            if (j != i && starts[j] == starts[i]) marks[j] |= NX_AUDIO_SIBLING;
    }
}

/* Why a thread is the program's sound, for its [AUDIO] line. */
static inline const char *nx_thread_audio_why( unsigned int marks )
{
    if (marks & NX_AUDIO_WRITER) return "writes to the audio device";
    if (marks & NX_AUDIO_NAMED) return "its name";
    if (marks & NX_AUDIO_MODULE) return "starts in a sound library";
    if (marks & NX_AUDIO_SIBLING) return "starts where the device's writer does";
    return "";
}

/* audio_unix.c: the calling thread writes to the audio device. */
void wine_nx_thread_note_audio( void );

/* Called by a thread as it starts and ends; kind is 'w' for Wine threads and
 * 's' for server connection threads (tid is then their client's). teb is a
 * Wine thread's own TEB, through which the sampler finds its x86 context. */
void wine_nx_thread_register( char kind, unsigned int tid, void *teb );
void wine_nx_thread_unregister( void );
unsigned int wine_nx_thread_self_tid( void );
/* The calling thread's entry point, for [THREADS] when it has no name. */
void wine_nx_thread_note_start( const void *start );
/* For [MEMUSE]: the native stacks of the threads registered, in bytes, and how many. */
size_t wine_nx_thread_stack_bytes( unsigned int *threads );
/* Starts the sampler behind the [PROF] lines. */
void wine_nx_profile_start( void );
/* Waits for the sampler and gives its stack back, on the way to the launcher. */
void wine_nx_profile_stop( void );
/* With each [PROGRESS] report: the [THREADS] line, and [PROF] when sampling. */
void wine_nx_thread_report( void );
/* Interrupts every registered thread's wait but this one's, so each reaches its
 * next check; returns how many it interrupted. */
unsigned int wine_nx_threads_wake( void );
/* For a quit: lets every thread the kernel holds paused for SuspendThread go on
 * to its next system call; returns how many were paused. */
unsigned int wine_nx_threads_unpause( void );
/* Registered threads other than this one. */
unsigned int wine_nx_threads_other( void );
/* The same, without the runtime's presenter: the threads of the program itself. */
unsigned int wine_nx_threads_program( void );
/* A thread stopping at a quit point, or going back to work. */
void wine_nx_thread_parked( int parked );
/* Where every thread is standing: for a program that has stopped making progress
 * without stopping. One line each, with the frames that could be walked. */
void wine_nx_threads_report_stalled( void );
/* The watch file's report (runtime.c), without the log or a lock it cannot
 * have within 50 ms: a thread's "<tid><kind>" by handle, the registered
 * handles, and pc/lr of a thread while pausing is allowed (begin/end). */
int wine_nx_thread_describe( unsigned int handle, char *buf, size_t size );
unsigned int wine_nx_threads_list( unsigned int *handles, unsigned int max );
int wine_nx_threads_pause_begin( void );
void wine_nx_threads_pause_end( void );
int wine_nx_thread_where_brief( unsigned int handle, char *buf, size_t size );
/* A thread of the runtime's own names itself for the watch file's report
 * (wine_nx_thread_describe), as it starts; those named, for the report. */
void wine_nx_thread_name_self( const char *name );
unsigned int wine_nx_threads_named_list( unsigned int *handles, unsigned int max );
/* Their ticks since the last call, for the second [CORES] line (core_spread.h,
 * nx_spread_native_line). */
struct nx_spread_native;
unsigned int wine_nx_threads_named_ticks( struct nx_spread_native *out, unsigned int max );
/* A lock the watch file's report names when a thread waits for it: the
 * address of its word (pthread_mutex_t's .normal, a libnx Mutex). */
void wine_nx_lock_note( const void *word, const char *name );
/* Where the calling thread's x86 code stands, if it is a 32-bit WoW64 thread
 * inside a system call: "x86 at module+offset < callers | stack: ...", or
 * nothing (0) for any other. teb is the thread's own (64-bit) TEB. */
size_t wine_nx_guest_x86_here( const void *teb, char *buf, size_t size );
/* Writes which threads have not stopped, by id and kind. */
void wine_nx_threads_report_unparked( void );
/* Called by a thread whose cores the program chose; the balancer leaves it. */
void wine_nx_thread_affinity_fixed( void );
/* Every two seconds: moves threads so the busiest ones get cores of their own
 * ([BALANCE]). Cleared by sdmc:/switch/wine/no-balance.txt. */
void wine_nx_thread_balance( void );
extern int wine_nx_balance_enabled;
/* Every two seconds: names a thread asked to end that still runs ([TERMINATE]). */
void wine_nx_threads_report_ending( void );

/* The balancer's view of a thread: load in thousandths of a core, core an index
 * into the process's cores or -1 where the thread may run on any of them. */
struct nx_balance_thread
{
    unsigned int load;
    int core, fixed, new_core;
};

#define NX_BALANCE_MAX_CORES 8
#define NX_BALANCE_LIGHT     10  /* a thread below 1% of a core stays where it is */
#define NX_BALANCE_SLACK     30  /* a core must be 3% less loaded to be preferred */

/* Threads the program pinned, and light ones already on a core, stay; the rest
 * go heaviest first to the least loaded core, keeping their own unless another
 * is clearly less loaded. Sets new_core (-1 for a pinned thread on no single
 * core) and returns the busiest core's load after; *before is the busiest
 * before, not counting threads on no single core. */
static inline unsigned int nx_balance_assign( struct nx_balance_thread *threads, unsigned int count,
                                              unsigned int cores, unsigned int *before )
{
    unsigned int load_before[NX_BALANCE_MAX_CORES] = {0}, load_after[NX_BALANCE_MAX_CORES] = {0};
    unsigned int i, c, best, after = 0;

    if (cores > NX_BALANCE_MAX_CORES) cores = NX_BALANCE_MAX_CORES;
    for (i = 0; i < count; i++)
    {
        struct nx_balance_thread *thread = &threads[i];
        int on_core = thread->core >= 0 && (unsigned int)thread->core < cores;

        if (on_core) load_before[thread->core] += thread->load;
        if (thread->fixed && !on_core) thread->new_core = -1;
        else if (on_core && (thread->fixed || thread->load < NX_BALANCE_LIGHT))
        {
            thread->new_core = thread->core;
            load_after[thread->core] += thread->load;
        }
        else thread->new_core = -2;  /* to place */
    }
    for (;;)
    {
        struct nx_balance_thread *heaviest = NULL;

        for (i = 0; i < count; i++)
            if (threads[i].new_core == -2 && (!heaviest || threads[i].load > heaviest->load)) heaviest = &threads[i];
        if (!heaviest) break;
        best = heaviest->core >= 0 && (unsigned int)heaviest->core < cores ? (unsigned int)heaviest->core : 0;
        for (c = 0; c < cores; c++)
            if (load_after[c] + NX_BALANCE_SLACK <= load_after[best]) best = c;
        heaviest->new_core = (int)best;
        load_after[best] += heaviest->load;
    }
    *before = 0;
    for (c = 0; c < cores; c++)
    {
        if (load_before[c] > *before) *before = load_before[c];
        if (load_after[c] > after) after = load_after[c];
    }
    return after;
}

/* The number of an AArch64 "svc #imm" instruction, or -1. A thread blocked in
 * the kernel reports the instruction after its svc as its pc. */
static inline int nx_prof_svc_number( uint32_t insn )
{
    return (insn & 0xffe0001f) == 0xd4000001 ? (int)((insn >> 5) & 0xffff) : -1;
}

/* A thread paused in a system call reports its pc at the svc instruction or
 * just after it (hardware showed the former); the svc number, or -1. */
static inline int nx_prof_svc_at( uint32_t insn, uint32_t insn_before )
{
    int svc = nx_prof_svc_number( insn );

    return svc >= 0 ? svc : nx_prof_svc_number( insn_before );
}

/* The return addresses that led to a sample, innermost first: the link
 * register, which names the caller of a function that has not saved it (as
 * libnx's svc stubs and memcpy never do), then the AArch64 frame records from
 * fp while they stay inside the stack mapping [lo, hi) and move up it. read
 * returns the 8 bytes at an address inside that range. */
static inline unsigned int nx_prof_callers( uint64_t lr, uint64_t fp, uint64_t lo, uint64_t hi,
                                            uint64_t (*read)( uint64_t ), uint64_t *out, unsigned int max )
{
    unsigned int n = 0;

    if (max && lr) out[n++] = lr;
    while (n < max && fp >= lo && hi >= 16 && fp <= hi - 16 && !(fp & 7))
    {
        uint64_t next = read( fp ), ret = read( fp + 8 );

        if (ret && (!n || out[n - 1] != ret)) out[n++] = ret;
        if (next <= fp) break;
        fp = next;
    }
    return n;
}

/* A WoW64 thread's x86 context while it is outside translated code, at a system
 * call or unix call: its TEB's WOW64_TLS_CPURESERVED slot points at the CPU
 * area, whose I386_CONTEXT follows the 4-byte header. runtime.c checks these
 * against Wine's headers. */
#define NX_PROF_TEB_CPU_AREA 0x1488
#define NX_PROF_CPU_CONTEXT  4
#define NX_PROF_I386_EBP     0xb4
#define NX_PROF_I386_ESP     0xc4

/* Return addresses on that x86 stack, innermost first: the two words at esp
 * (at a gate, the returns into the stub and into its caller), then the frame
 * chain from ebp ([ebp] the saved ebp, [ebp + 4] the return address) while it
 * stays in the stack mapping [lo, hi) and moves up it. */
static inline unsigned int nx_prof_x86_callers( uint32_t esp, uint32_t ebp, uint64_t lo, uint64_t hi,
                                                uint32_t (*read)( uint64_t ), uint32_t *out, unsigned int max )
{
    unsigned int n = 0, i;

    for (i = 0; i < 2 && n < max; i++)
        if (esp >= lo && (uint64_t)esp + 4 * (i + 1) <= hi) out[n++] = read( (uint64_t)esp + 4 * i );
    while (n < max && ebp >= lo && ebp >= esp && (uint64_t)ebp + 8 <= hi && !(ebp & 3))
    {
        uint32_t next = read( ebp ), ret = read( (uint64_t)ebp + 4 );

        if (ret && (!n || out[n - 1] != ret)) out[n++] = ret;
        if (next <= ebp) break;
        ebp = next;
    }
    return n;
}

/* The frame chain alone, for a thread inside translated code, where Box64 keeps
 * the guest's ESP and EBP in x14 and x15 and the words at esp are not return
 * addresses in the middle of a function. */
static inline unsigned int nx_prof_x86_frames_moved( uint32_t esp, uint32_t ebp, uint64_t lo, uint64_t hi,
                                                     uint64_t delta, uint32_t (*read)( uint64_t ), uint32_t *out,
                                                     unsigned int max );

static inline unsigned int nx_prof_x86_frames( uint32_t esp, uint32_t ebp, uint64_t lo, uint64_t hi,
                                               uint32_t (*read)( uint64_t ), uint32_t *out, unsigned int max )
{
    return nx_prof_x86_frames_moved( esp, ebp, lo, hi, 0, read, out, max );
}

/* The same for a stack the runtime reaches delta bytes above its guest
 * addresses, as a fixed-low game's alias window puts it: lo and hi are guest
 * addresses, and each word is read at its guest address plus delta. */
static inline unsigned int nx_prof_x86_frames_moved( uint32_t esp, uint32_t ebp, uint64_t lo, uint64_t hi,
                                                     uint64_t delta, uint32_t (*read)( uint64_t ), uint32_t *out,
                                                     unsigned int max )
{
    unsigned int n = 0;

    while (n < max && ebp >= lo && ebp >= esp && (uint64_t)ebp + 8 <= hi && !(ebp & 3))
    {
        uint32_t next = read( ebp + delta ), ret = read( (uint64_t)ebp + 4 + delta );

        if (ret && (!n || out[n - 1] != ret)) out[n++] = ret;
        if (next <= ebp) break;
        ebp = next;
    }
    return n;
}

/* Where a 32-bit WoW64 thread's x86 code stands, for the stall report, the
 * crash report and [DIALOG] (thread_profile.c, nx_guest_*).
 *
 * The CPU area starts with its Flags and Machine. Box64 (dlls/winebox64,
 * wow64_box64_bridge.c) keeps the thread's context there and, at each system
 * call or unix call, publishes the continuation before making it: eip is the
 * return into the ntdll stub and esp is past that return address. FEX writes
 * the CPU area only when asked (a suspend, a context change), so a thread
 * waiting in a system call there shows registers from long before. FEX's own
 * state is exact instead whenever the thread is outside translated code
 * (FEX-2609: Source/Windows/WOW64/Module.cpp, TLS::Slot and ControlBits;
 * FEXCore's CPUState and InternalThreadState): the TEB's WoW64 TLS slot
 * MAX_NUMBER - 3 holds the thread's InternalThreadState, whose first member
 * points at its CpuStateFrame in the same allocation; slot MAX_NUMBER - 2 is
 * the control word, IN_JIT while translated code runs (rip is then not kept)
 * and WOW_CPU_AREA_DIRTY while the CPU area is the newer of the two. Its
 * HandleSyscallImpl sets rip and esp to the continuation before it clears
 * IN_JIT, as Box64 does. The frame's CPUState has rip at 24 and the 16
 * general registers from 32, esp the fourth and ebp the fifth. As Carafe
 * reads them (its patches 0122-0124). FEX-2611 (our builds) keeps no control
 * word: it gives each thread a CHPEv2 CPU area (the 64-bit TEB's
 * ChpeV2CpuAreaInfo), whose InSimulation is set while translated code runs
 * and cleared at a gate, after HandleSyscallImpl has set rip and esp and
 * written the context to the CPU area as well; the area's first byte is
 * read as the control word's IN_JIT, and neither copy is the older. The
 * DLL repository's FEX-2609 leaves ChpeV2CpuAreaInfo empty. runtime.c checks
 * the TEB offsets and the I386_CONTEXT fields against Wine's headers;
 * tests/check_guest_x86.py checks the FEX ones against FEX's sources when the
 * toolchain is unpacked. */
#define NX_PROF_CPU_MACHINE     2
#define NX_PROF_MACHINE_I386    0x14c
#define NX_PROF_I386_EIP        0xb8
#define NX_PROF_TEB_FEX_THREAD  0x1500
#define NX_PROF_TEB_FEX_CONTROL 0x1508
#define NX_PROF_TEB_CHPE        0x1788
#define NX_PROF_FEX_IN_JIT      1u
#define NX_PROF_FEX_AREA_DIRTY  4u
#define NX_PROF_FEX_THREAD_SPAN 0x10000
#define NX_PROF_FEX_RIP         24
#define NX_PROF_FEX_GREGS       32
#define NX_PROF_FEX_REG_ESP     4
#define NX_PROF_FEX_REG_EBP     5

/* Reads of another thread's memory: every read is checked with readable first. */
struct nx_prof_memory
{
    int (*readable)( uint64_t address, uint64_t size );
    uint64_t (*read64)( uint64_t address );
    uint32_t (*read32)( uint64_t address );
};

enum nx_prof_x86_where
{
    NX_PROF_X86_UNKNOWN,   /* not a 32-bit WoW64 thread, or its state did not hold together */
    NX_PROF_X86_IN_JIT,    /* FEX is running translated code, which keeps no exact address */
    NX_PROF_X86_FEX,       /* at a system call or unix call, from FEX's own state */
    NX_PROF_X86_CPU_AREA,  /* from the CPU area at Box64's last gate */
    NX_PROF_X86_FEX_AREA,  /* from the CPU area, newer than FEX's state: not at a gate */
    NX_PROF_X86_FEX_JIT,   /* IN_JIT read further from the paused thread's registers (nx_prof_guest_x86_jit) */
};

struct nx_prof_x86_regs
{
    uint32_t eip, esp, ebp;
};

/* FEX's control word: FEX-2609's own, or IN_JIT from FEX-2611's InSimulation
 * (chpe the thread's CHPEv2 CPU area, 0 for none). */
static inline uint32_t nx_prof_fex_control( uint64_t teb, uint64_t chpe, const struct nx_prof_memory *mem )
{
    if (chpe) return (mem->read32( chpe ) & 0xff) ? NX_PROF_FEX_IN_JIT : 0;
    return mem->read32( teb + NX_PROF_TEB_FEX_CONTROL );
}

static inline enum nx_prof_x86_where nx_prof_guest_x86( uint64_t teb, const struct nx_prof_memory *mem,
                                                        struct nx_prof_x86_regs *regs )
{
    uint64_t cpu, context, thread, frame, chpe = 0;
    uint32_t control;

    if (!teb || !mem->readable( teb + NX_PROF_TEB_CPU_AREA, 8 )) return NX_PROF_X86_UNKNOWN;
    cpu = mem->read64( teb + NX_PROF_TEB_CPU_AREA );
    if (!cpu || (cpu & 3) || !mem->readable( cpu, NX_PROF_CPU_CONTEXT + NX_PROF_I386_ESP + 4 ))
        return NX_PROF_X86_UNKNOWN;
    if ((mem->read32( cpu ) >> 16) != NX_PROF_MACHINE_I386) return NX_PROF_X86_UNKNOWN;
    context = cpu + NX_PROF_CPU_CONTEXT;
    if (mem->readable( teb + NX_PROF_TEB_FEX_THREAD, 16 ) && (thread = mem->read64( teb + NX_PROF_TEB_FEX_THREAD )))
    {
        if (mem->readable( teb + NX_PROF_TEB_CHPE, 8 )) chpe = mem->read64( teb + NX_PROF_TEB_CHPE );
        if (chpe && ((chpe & 7) || !mem->readable( chpe, 4 ))) return NX_PROF_X86_UNKNOWN;
        control = nx_prof_fex_control( teb, chpe, mem );
        if (control & NX_PROF_FEX_IN_JIT) return NX_PROF_X86_IN_JIT;
        if (!(control & NX_PROF_FEX_AREA_DIRTY))
        {
            if ((thread & 7) || !mem->readable( thread, 8 )) return NX_PROF_X86_UNKNOWN;
            frame = mem->read64( thread );
            if (frame <= thread || frame - thread >= NX_PROF_FEX_THREAD_SPAN || (frame & 7) ||
                !mem->readable( frame, NX_PROF_FEX_GREGS + (NX_PROF_FEX_REG_EBP + 1) * 8 ))
                return NX_PROF_X86_UNKNOWN;
            regs->eip = (uint32_t)mem->read64( frame + NX_PROF_FEX_RIP );
            regs->esp = (uint32_t)mem->read64( frame + NX_PROF_FEX_GREGS + NX_PROF_FEX_REG_ESP * 8 );
            regs->ebp = (uint32_t)mem->read64( frame + NX_PROF_FEX_GREGS + NX_PROF_FEX_REG_EBP * 8 );
            /* Back into translated code while it was read: none of it holds. */
            return nx_prof_fex_control( teb, chpe, mem ) == control ? NX_PROF_X86_FEX : NX_PROF_X86_UNKNOWN;
        }
        regs->eip = mem->read32( context + NX_PROF_I386_EIP );
        regs->esp = mem->read32( context + NX_PROF_I386_ESP );
        regs->ebp = mem->read32( context + NX_PROF_I386_EBP );
        return NX_PROF_X86_FEX_AREA;
    }
    regs->eip = mem->read32( context + NX_PROF_I386_EIP );
    regs->esp = mem->read32( context + NX_PROF_I386_ESP );
    regs->ebp = mem->read32( context + NX_PROF_I386_EBP );
    return NX_PROF_X86_CPU_AREA;
}

/* Whether the eight bytes before a return address (code[7] the last) end in
 * a call: E8 rel32, or FF /2 through a register, [reg], [reg+disp8],
 * [reg+disp32], [disp32], or a SIB byte with each displacement. */
static inline int nx_prof_x86_after_call( const uint8_t code[8] )
{
    unsigned int rm;

    if (code[3] == 0xe8) return 1;
    if (code[6] == 0xff)
    {
        rm = code[7];
        if ((rm & 0xf8) == 0xd0) return 1;
        if ((rm & 0xf8) == 0x10 && (rm & 7) != 4 && (rm & 7) != 5) return 1;
    }
    if (code[5] == 0xff && (code[6] == 0x14 || ((code[6] & 0xf8) == 0x50 && (code[6] & 7) != 4))) return 1;
    if (code[4] == 0xff && code[5] == 0x54) return 1;
    if (code[2] == 0xff && (code[3] == 0x15 || ((code[3] & 0xf8) == 0x90 && (code[3] & 7) != 4))) return 1;
    if (code[1] == 0xff && code[2] == 0x94) return 1;
    return 0;
}

/* Return addresses on an x86 stack whose code keeps no frame pointer, as
 * most games' and the CRT's: each of the words copied from it (words[0] the
 * one at esp) that is_return takes for one, those already in out[0..n)
 * skipped. Returns the new count. */
static inline unsigned int nx_prof_x86_scan( const uint32_t *words, unsigned int count,
                                             int (*is_return)( uint32_t address ), uint32_t *out,
                                             unsigned int n, unsigned int max )
{
    unsigned int i, j;

    for (i = 0; i < count && n < max; i++)
    {
        uint32_t word = words[i];

        if (word < 0x10000 || !is_return( word )) continue;
        for (j = 0; j < n && out[j] != word; j++) continue;
        if (j == n) out[n++] = word;
    }
    return n;
}

/* Where a 64-bit game's x64 code stands under FEX-2611 as ARM64EC, for the
 * stall report (thread_profile.c, guest_read_x64). A paused thread's pc is
 * then an address in FEX's code cache, which names nothing, and its frame
 * pointer is the guest's rbp; FEX's own sources say how to get from there to
 * the game's instruction (FEX-2611.1):
 *  - the 64-bit TEB's ChpeV2CpuAreaInfo (0x1788, as for WoW64 above) holds
 *    InSimulation in its first byte, set while translated code or FEX's
 *    dispatcher runs and cleared on the way out to ARM64EC code (Module.S,
 *    ExitToX64 and ExitFunctionEC), and in EmulatorData[0] and [1] the
 *    thread's CpuStateFrame and InternalThreadState (ARM64EC/Module.cpp).
 *    The pair is taken only as heap.c heap_trap_fex_xmm6 takes it: the frame
 *    aligned to 64, within the thread's allocation, pointing back to it
 *    (Thread, 0x528 in FEX-2611.1 and 0x5e0 in FEX-2609);
 *  - translated code keeps the frame in x28 (Arm64Emitter.h, STATE), the
 *    guest's rsp in x23 and rbp in x29 (Arm64Emitter.cpp, x64::SRA for
 *    arm64ec), and on entry to each block writes the block's start, its
 *    JITCodeHeader, to State.InlineJITBlockHeader (JIT.cpp, EmitEntryPoint);
 *  - the header's OffsetToBlockTail leads to the JITCodeTail: Size of the
 *    whole block from its header, RIP of its first guest instruction, and the
 *    RIP entries after it -- pairs of host and guest offsets, each from the
 *    one before, packed as vl64pair (CPUBackend.h, JIT.cpp CompileCode;
 *    Utils/variable_length_integer.h). FEX finds a faulting instruction by
 *    walking them (Core.cpp, RestoreRIPFromHostPC), and so does this.
 * Out of translated code the guest's stack is the thread's own: ARM64EC
 * code shares it, and sp is where the game's last call left rsp. State.rip
 * and gregs are written only when FEX itself needs them (a block's exit to
 * the dispatcher, a call into its compiler), so they are the last word only
 * when the thread is in FEX's own code. tests/check_guest_x86.py checks the
 * offsets against FEX's sources.
 * Inside a block every statically allocated guest register is in its host
 * register (x64::SRA and SRAFPR for arm64ec): rbx in x27, xmm0-xmm15 in
 * v0-v15. The stall report shows rbx, the double at [rbx+0x30] and xmm6 and
 * xmm7 there, and only there: in code a block called v6 and v7 are the
 * host's to clobber, and out of blocks nothing says the registers are the
 * guest's (Mewgenics' swf catch-up loop, whose
 * accumulator is [rbx+0x30], its dt xmm6 and its step xmm7). */
#define NX_PROF_CHPE_FRAME            0x30   /* EmulatorData[0] */
#define NX_PROF_CHPE_THREAD           0x38   /* EmulatorData[1] */
#define NX_PROF_FEX_FRAME_THREAD      0x528  /* offsetof(CpuStateFrame, Thread), FEX-2611.1 */
#define NX_PROF_FEX_FRAME_THREAD_2609 0x5e0  /* the same in FEX-2609 */
#define NX_PROF_FEX_INLINE_HEADER     0      /* State.InlineJITBlockHeader */
#define NX_PROF_FEX_TAIL_SIZE         0      /* JITCodeTail.Size */
#define NX_PROF_FEX_TAIL_RIP          8      /* JITCodeTail.RIP */
#define NX_PROF_FEX_TAIL_ENTRIES      24     /* JITCodeTail.NumberOfRIPEntries */
#define NX_PROF_FEX_TAIL_TO_ENTRIES   28     /* JITCodeTail.OffsetToRIPEntries */
#define NX_PROF_FEX_TAIL_BYTES        32
#define NX_PROF_FEX_STATE_REG         28
#define NX_PROF_X64_RSP_REG           23
#define NX_PROF_X64_RBP_REG           29
#define NX_PROF_X64_RBX_REG           27
#define NX_PROF_X86_ESP_REG           8      /* a 32-bit guest's (x32::SRA) */
#define NX_PROF_X86_EBP_REG           9
#define NX_PROF_X64_XMM6_VREG         6      /* xmm<n> is v<n> */
#define NX_PROF_X64_XMM7_VREG         7
#define NX_PROF_X64_RBX_FIELD         0x30   /* the double shown at [rbx + this] */
#define NX_PROF_FEX_BLOCK_MAX         0x1000000  /* a block larger is not one */
#define NX_PROF_FEX_RIP_ENTRIES_MAX   4096

/* One vl64pair from data (avail bytes there): the host and guest offsets and
 * its length, or 0 where it would run past avail. The type is in the first
 * byte: bit 7 clear, a nibble of host instructions less one and three bits of
 * guest bytes less one; bits 7-6 0b10, six signed bits of guest bytes and a
 * signed byte of host instructions after; 0xc0, two signed 32-bit offsets;
 * anything else, two 64-bit ones. */
static inline unsigned int nx_prof_vl64pair( const uint8_t *data, uint64_t avail, uint64_t *arm, uint64_t *x86 )
{
    uint64_t a = 0, b = 0;
    unsigned int i;

    if (!avail) return 0;
    if (!(data[0] & 0x80))
    {
        *arm = (uint64_t)((data[0] & 0xf) + 1) << 2;
        *x86 = ((data[0] >> 4) & 7) + 1;
        return 1;
    }
    if ((data[0] >> 6) == 2)
    {
        if (avail < 2) return 0;
        *x86 = (uint64_t)(int64_t)((int8_t)(uint8_t)(data[0] << 2) >> 2);
        *arm = (uint64_t)((int64_t)(int8_t)data[1] * 4);
        return 2;
    }
    if (data[0] == 0xc0)
    {
        if (avail < 9) return 0;
        for (i = 0; i < 4; i++)
        {
            a |= (uint64_t)data[1 + i] << (8 * i);
            b |= (uint64_t)data[5 + i] << (8 * i);
        }
        *arm = (uint64_t)(int64_t)(int32_t)(uint32_t)a;
        *x86 = (uint64_t)(int64_t)(int32_t)(uint32_t)b;
        return 9;
    }
    if (avail < 17) return 0;
    for (i = 0; i < 8; i++)
    {
        a |= (uint64_t)data[1 + i] << (8 * i);
        b |= (uint64_t)data[9 + i] << (8 * i);
    }
    *arm = a;
    *x86 = b;
    return 17;
}

/* A byte of the paused thread's memory, through the aligned word holding it. */
static inline uint8_t nx_prof_read8( const struct nx_prof_memory *mem, uint64_t address )
{
    return (uint8_t)(mem->read32( address & ~UINT64_C(3) ) >> (8 * (address & 3)));
}

/* The guest instruction a host pc inside a block came from, as FEX's
 * RestoreRIPFromHostPC finds it: from the block's first, entry after entry
 * while pc is at or past the host code it starts. The whole block has been
 * found readable; an entry running past it ends the walk. */
static inline uint64_t nx_prof_fex_rip( uint64_t block, uint64_t tail, uint64_t size, uint64_t pc,
                                        const struct nx_prof_memory *mem )
{
    uint64_t at, end = block + size, host = block, rip = mem->read64( tail + NX_PROF_FEX_TAIL_RIP ), arm, x86;
    uint32_t count = mem->read32( tail + NX_PROF_FEX_TAIL_ENTRIES ), i;
    uint8_t data[17];
    unsigned int n, k;

    at = tail + mem->read32( tail + NX_PROF_FEX_TAIL_TO_ENTRIES );
    if (count > NX_PROF_FEX_RIP_ENTRIES_MAX) count = NX_PROF_FEX_RIP_ENTRIES_MAX;
    for (i = 0; i < count && at >= tail && at < end; i++)
    {
        k = end - at < sizeof(data) ? (unsigned int)(end - at) : sizeof(data);
        for (n = 0; n < k; n++) data[n] = nx_prof_read8( mem, at + n );
        if (!(n = nx_prof_vl64pair( data, k, &arm, &x86 ))) break;
        at += n;
        if (pc < host + arm) break;
        host += arm;
        rip += x86;
    }
    return rip;
}

enum nx_prof_x64_where
{
    NX_PROF_X64_UNKNOWN,   /* not a thread FEX runs x64 code on, or its state did not hold together */
    NX_PROF_X64_EXACT,     /* in a translated block: its guest instruction, from FEX's RIP entries */
    NX_PROF_X64_CALLED,    /* in code a block called (lr into it): the guest instruction that called */
    NX_PROF_X64_DISPATCH,  /* translated code's registers, outside any block: State.rip, the next block's */
    NX_PROF_X64_FEX,       /* in FEX's own code (compiling, say): State as it last wrote it */
    NX_PROF_X64_NATIVE,    /* out of translated code, in ARM64EC code the game called: rsp is sp */
};

/* The registers of a paused thread that matter here. */
struct nx_prof_host_regs
{
    uint64_t pc, lr, sp, x23, x28, x29;
    uint64_t x27;
    uint64_t v6[2], v7[2];   /* low, high */
    uint64_t x8, x9;         /* a 32-bit guest's esp and ebp in a block (x32::SRA) */
};

struct nx_prof_x64_regs
{
    uint64_t rip, rsp, rbp;  /* rip 0 where not known; rbp 0 where x29 may not hold it */
    uint64_t block;          /* the guest address the block starts at, or 0 */
    int      guest;          /* rbx, xmm6 and xmm7 below are the guest's: in a block only */
    int      field_read;     /* [rbx + NX_PROF_X64_RBX_FIELD] was readable and is in field */
    uint64_t rbx, field;
    uint64_t xmm6[2], xmm7[2];
};

/* Whether frame is thread's CpuStateFrame: it points back at it (Thread,
 * FEX-2611.1's or FEX-2609's). The frame has been found readable that far. */
static inline int nx_prof_fex_frame_of( uint64_t frame, uint64_t thread, const struct nx_prof_memory *mem )
{
    return mem->read64( frame + NX_PROF_FEX_FRAME_THREAD ) == thread ||
           mem->read64( frame + NX_PROF_FEX_FRAME_THREAD_2609 ) == thread;
}

/* Where in translated code a thread stands whose x28 is its CpuStateFrame,
 * the same for both guests: the guest instruction in the block it last
 * entered, or the one that called out of it, from the block's RIP entries;
 * else State.rip. entry is the guest address that block starts at, 0 where
 * the block does not hold together. Every entry point, a call's return
 * target too, writes its header to the frame first (JIT.cpp,
 * EmitEntryPoint), so the header is the current block's. */
static inline enum nx_prof_x64_where nx_prof_fex_where( uint64_t frame, const struct nx_prof_host_regs *host,
                                                        const struct nx_prof_memory *mem, uint64_t *rip,
                                                        uint64_t *entry )
{
    uint64_t block, tail, size;
    uint32_t offset;

    *rip = mem->read64( frame + NX_PROF_FEX_RIP );
    *entry = 0;
    block = mem->read64( frame + NX_PROF_FEX_INLINE_HEADER );
    if (!block || (block & 3) || !mem->readable( block, 4 )) return NX_PROF_X64_DISPATCH;
    offset = mem->read32( block );
    tail = block + offset;
    if (offset < 4 || offset >= NX_PROF_FEX_BLOCK_MAX || (tail & 7) || !mem->readable( tail, NX_PROF_FEX_TAIL_BYTES ))
        return NX_PROF_X64_DISPATCH;
    size = mem->read64( tail + NX_PROF_FEX_TAIL_SIZE );
    if (size <= offset + NX_PROF_FEX_TAIL_BYTES || size > NX_PROF_FEX_BLOCK_MAX ||
        !mem->readable( block, (size + 3) & ~UINT64_C(3) ))
        return NX_PROF_X64_DISPATCH;
    *entry = mem->read64( tail + NX_PROF_FEX_TAIL_RIP );
    if (host->pc - block < size)
    {
        *rip = nx_prof_fex_rip( block, tail, size, host->pc, mem );
        return NX_PROF_X64_EXACT;
    }
    /* lr is past the call: the call itself is the instruction before. */
    if (host->lr - block - 4 < size - 4)
    {
        *rip = nx_prof_fex_rip( block, tail, size, host->lr - 4, mem );
        return NX_PROF_X64_CALLED;
    }
    return NX_PROF_X64_DISPATCH;
}

static inline enum nx_prof_x64_where nx_prof_guest_x64( uint64_t teb, const struct nx_prof_host_regs *host,
                                                        const struct nx_prof_memory *mem,
                                                        struct nx_prof_x64_regs *regs )
{
    enum nx_prof_x64_where where;
    uint64_t area, frame, thread;

    memset( regs, 0, sizeof(*regs) );
    if (!teb || !mem->readable( teb + NX_PROF_TEB_CHPE, 8 )) return NX_PROF_X64_UNKNOWN;
    area = mem->read64( teb + NX_PROF_TEB_CHPE );
    if (!area || (area & 7) || !mem->readable( area, NX_PROF_CHPE_THREAD + 8 )) return NX_PROF_X64_UNKNOWN;
    frame = mem->read64( area + NX_PROF_CHPE_FRAME );
    thread = mem->read64( area + NX_PROF_CHPE_THREAD );
    /* unsigned: a frame below its thread is as far as one past its span */
    if (!frame || !thread || (frame % 64) || frame - thread >= NX_PROF_FEX_THREAD_SPAN ||
        !mem->readable( frame, NX_PROF_FEX_FRAME_THREAD_2609 + 8 ))
        return NX_PROF_X64_UNKNOWN;
    if (!nx_prof_fex_frame_of( frame, thread, mem )) return NX_PROF_X64_UNKNOWN;
    if (!(mem->read32( area ) & 0xff))
    {
        regs->rsp = host->sp;
        return NX_PROF_X64_NATIVE;
    }
    if (host->x28 != frame)
    {
        regs->rip = mem->read64( frame + NX_PROF_FEX_RIP );
        regs->rsp = mem->read64( frame + NX_PROF_FEX_GREGS + NX_PROF_FEX_REG_ESP * 8 );
        regs->rbp = mem->read64( frame + NX_PROF_FEX_GREGS + NX_PROF_FEX_REG_EBP * 8 );
        return NX_PROF_X64_FEX;
    }
    /* x23 and x29 are callee-saved, so they hold rsp and rbp in anything a
     * block calls too, but only inside the block is x29 sure not the
     * callee's own frame pointer. */
    regs->rsp = host->x23;
    where = nx_prof_fex_where( frame, host, mem, &regs->rip, &regs->block );
    if (where != NX_PROF_X64_EXACT) return where;
    regs->rbp = host->x29;
    regs->guest = 1;
    regs->rbx = host->x27;
    memcpy( regs->xmm6, host->v6, sizeof(regs->xmm6) );
    memcpy( regs->xmm7, host->v7, sizeof(regs->xmm7) );
    /* rbx is whatever the game keeps there: read only what is mapped,
     * aligned, and not past the top of the address space */
    if (!(host->x27 & 7) && host->x27 + NX_PROF_X64_RBX_FIELD > host->x27 &&
        mem->readable( host->x27 + NX_PROF_X64_RBX_FIELD, 8 ))
    {
        regs->field = mem->read64( host->x27 + NX_PROF_X64_RBX_FIELD );
        regs->field_read = 1;
    }
    return NX_PROF_X64_EXACT;
}

/* The same for a 32-bit WoW64 thread under FEX-2611 (our three builds of
 * it: libwow64fex-fork.dll, libwow64fex-window.dll): the frame is the one
 * the TLS slot's InternalThreadState points at, as nx_prof_guest_x86 finds
 * it, pointing back at its thread as for x64; translated code runs while
 * InSimulation (FEX-2609: IN_JIT) is set. The block, its tail and RIP
 * entries and x28 are the x64 ones (the same JIT); esp and ebp are x8 and
 * x9 (Arm64Emitter.cpp, x32::SRA), caller-saved, so only inside the block.
 * The rip and entry are 32-bit guest addresses, in the alias window's too:
 * its pass moves memory accesses, not RIP (fex/alias-window.patch). */
static inline enum nx_prof_x64_where nx_prof_guest_x86_jit( uint64_t teb, const struct nx_prof_host_regs *host,
                                                            const struct nx_prof_memory *mem,
                                                            struct nx_prof_x64_regs *regs )
{
    enum nx_prof_x64_where where;
    uint64_t cpu, thread, frame, chpe = 0;

    memset( regs, 0, sizeof(*regs) );
    if (!teb || !mem->readable( teb + NX_PROF_TEB_CPU_AREA, 8 ) || !mem->readable( teb + NX_PROF_TEB_FEX_THREAD, 16 ))
        return NX_PROF_X64_UNKNOWN;
    cpu = mem->read64( teb + NX_PROF_TEB_CPU_AREA );
    if (!cpu || (cpu & 3) || !mem->readable( cpu, 4 ) || (mem->read32( cpu ) >> 16) != NX_PROF_MACHINE_I386)
        return NX_PROF_X64_UNKNOWN;
    thread = mem->read64( teb + NX_PROF_TEB_FEX_THREAD );
    if (!thread || (thread & 7) || !mem->readable( thread, 8 )) return NX_PROF_X64_UNKNOWN;
    frame = mem->read64( thread );
    if ((frame & 7) || frame <= thread || frame - thread >= NX_PROF_FEX_THREAD_SPAN ||
        !mem->readable( frame, NX_PROF_FEX_FRAME_THREAD_2609 + 8 ))
        return NX_PROF_X64_UNKNOWN;
    if (!nx_prof_fex_frame_of( frame, thread, mem )) return NX_PROF_X64_UNKNOWN;
    if (mem->readable( teb + NX_PROF_TEB_CHPE, 8 )) chpe = mem->read64( teb + NX_PROF_TEB_CHPE );
    if (chpe && ((chpe & 7) || !mem->readable( chpe, 4 ))) return NX_PROF_X64_UNKNOWN;
    if (!(nx_prof_fex_control( teb, chpe, mem ) & NX_PROF_FEX_IN_JIT)) return NX_PROF_X64_NATIVE;
    if (host->x28 != frame)
    {
        regs->rip = (uint32_t)mem->read64( frame + NX_PROF_FEX_RIP );
        return NX_PROF_X64_FEX;
    }
    where = nx_prof_fex_where( frame, host, mem, &regs->rip, &regs->block );
    if (where == NX_PROF_X64_EXACT)
    {
        regs->rsp = (uint32_t)host->x8;
        regs->rbp = (uint32_t)host->x9;
    }
    return where;
}

/* How a sample in FEX's reach was put down to the game's code. */
enum nx_prof_fex_way
{
    NX_PROF_FEX_EXACT,   /* in a translated block: its guest instruction */
    NX_PROF_FEX_CALLED,  /* in code a block called (FEX's helpers): the guest instruction that called */
    NX_PROF_FEX_BLOCK,   /* in translated code's reach, out of the block (the dispatcher, deeper
                          * helpers): the block it last entered, by its first instruction */
    NX_PROF_FEX_NEXT,    /* ... with no block to read: State.rip, the next block's */
    NX_PROF_FEX_OWN,     /* in FEX's own code (compiling, looking blocks up): not the game's */
    NX_PROF_FEX_LOST,    /* in translated code's reach, but FEX's state names no guest address */
    NX_PROF_FEX_WAYS
};

/* The way a sample went and, for one put down to the game's code, the guest
 * address it counts for; -1 for a thread FEX does not run or one out of
 * translated code (its time is ARM64 code's, counted as before). */
static inline int nx_prof_fex_way( enum nx_prof_x64_where where, const struct nx_prof_x64_regs *regs,
                                   uint64_t *guest )
{
    switch (where)
    {
    case NX_PROF_X64_EXACT:
        *guest = regs->rip;
        return NX_PROF_FEX_EXACT;
    case NX_PROF_X64_CALLED:
        *guest = regs->rip;
        return NX_PROF_FEX_CALLED;
    case NX_PROF_X64_DISPATCH:
        if ((*guest = regs->block)) return NX_PROF_FEX_BLOCK;
        if ((*guest = regs->rip)) return NX_PROF_FEX_NEXT;
        return NX_PROF_FEX_LOST;
    case NX_PROF_X64_FEX:
        return NX_PROF_FEX_OWN;
    default:
        return -1;
    }
}

/* Whether a way puts the sample down to the game's code. */
static inline int nx_prof_fex_guest( int way )
{
    return way >= 0 && way < NX_PROF_FEX_OWN;
}

/* nx_prof_x86_scan for a 64-bit stack. */
static inline unsigned int nx_prof_x64_scan( const uint64_t *words, unsigned int count,
                                             int (*is_return)( uint64_t address ), uint64_t *out,
                                             unsigned int n, unsigned int max )
{
    unsigned int i, j;

    for (i = 0; i < count && n < max; i++)
    {
        uint64_t word = words[i];

        if (word < 0x10000 || !is_return( word )) continue;
        for (j = 0; j < n && out[j] != word; j++) continue;
        if (j == n) out[n++] = word;
    }
    return n;
}

/* Two call sites as one key; each is an offset into the runtime, or
 * NX_PROF_NO_SITE where the chain left it (into translated code, say). */
#define NX_PROF_NO_SITE 0xffffffffu

static inline uint64_t nx_prof_pair_key( uint32_t inner, uint32_t outer )
{
    return ((uint64_t)inner << 32) | outer;
}

enum nx_prof_kind
{
    NX_PROF_X86,     /* translated guest code */
    NX_PROF_IMAGE,   /* ARM64 PE modules: wow64.dll's thunks, ntdll.dll */
    NX_PROF_NATIVE,  /* the runtime itself: Mesa, Wine's unix side, the dynarec's helpers */
    NX_PROF_SVC,     /* in a system call, blocked or not */
    NX_PROF_KINDS
};
/* The tables of callers, after the kinds': the runtime's own for native and
 * system call samples, the x86 code those came from, and the x86 callers of
 * translated code. */
#define NX_PROF_CHAIN       NX_PROF_KINDS
#define NX_PROF_X86_CALLERS (NX_PROF_KINDS + 1)
#define NX_PROF_X86_FRAMES  (NX_PROF_KINDS + 2)
#define NX_PROF_TABLES      (NX_PROF_KINDS + 3)

static inline enum nx_prof_kind nx_prof_classify( int translated, int in_runtime, int svc )
{
    if (translated) return NX_PROF_X86;
    if (!in_runtime) return NX_PROF_IMAGE;
    return svc >= 0 ? NX_PROF_SVC : NX_PROF_NATIVE;
}

/* A system call sample, by number and by the caller of libnx's svc stub. */
static inline uint64_t nx_prof_svc_key( int svc, uint64_t caller )
{
    return ((uint64_t)svc << 40) | (caller & 0xffffffffffull);
}

/* svcArbitrateLock and svcWaitProcessWideKeyAtomic: every call goes through
 * the lock boost's wrapper (thread_profile.c), one frame above the stub. */
static inline int nx_prof_svc_wrapped( int svc )
{
    return svc == 0x1a || svc == 0x1c;
}

#define NX_PROF_BUCKETS 512  /* a power of two */
#define NX_PROF_PROBES  64

struct nx_prof_bucket
{
    uint64_t key;
    uint32_t count;  /* 0: free */
};

struct nx_prof_table
{
    struct nx_prof_bucket buckets[NX_PROF_BUCKETS];
    uint32_t dropped;  /* samples that found neither their key nor a free bucket */
};

static inline void nx_prof_add( struct nx_prof_table *table, uint64_t key )
{
    unsigned int start = (unsigned int)((key * 0x9e3779b97f4a7c15ull) >> 55), i;

    for (i = 0; i < NX_PROF_PROBES; i++)
    {
        struct nx_prof_bucket *bucket = &table->buckets[(start + i) & (NX_PROF_BUCKETS - 1)];

        if (bucket->count && bucket->key != key) continue;
        bucket->key = key;
        bucket->count++;
        return;
    }
    table->dropped++;
}

/* The indices of up to k fullest buckets, fullest first; returns how many. */
static inline unsigned int nx_prof_top( const struct nx_prof_table *table, unsigned int *top, unsigned int k )
{
    unsigned int n = 0, i, j;

    for (i = 0; i < NX_PROF_BUCKETS; i++)
    {
        uint32_t count = table->buckets[i].count;

        if (!count) continue;
        j = n < k ? n++ : k;
        for (; j > 0 && table->buckets[top[j - 1]].count < count; j--)
            if (j < k) top[j] = top[j - 1];
        if (j < k) top[j] = i;
    }
    return n;
}

/* Thousandths of a core a thread used between two readings of its tick count. */
static inline unsigned int nx_prof_permille( uint64_t ticks, uint64_t last, uint64_t interval )
{
    if (!interval || ticks < last) return 0;
    return (unsigned int)((ticks - last) * 1000 / interval);
}

/* The core a thread runs on. Mesosphere keeps a thread's ticks for all cores
 * together: its count by core (svcGetInfo InfoType_ThreadTickCount with a core
 * number) is 0 outside debug kernels (KThread::GetCpuTime(core_id), 1.11.1).
 * So a Wine thread looks where it is at its system calls, once a millisecond
 * at most (thread_profile.c, core_note), and counts the looks by core. */
#define NX_PROF_CORES 4

/* For [THREADS]: the cores it was seen on, the most first -- "1", "0+2" --
 * those with at least a fifth of the looks and any its mask does not have, or
 * "?" without any look. Returns whether that says more than the ideal core
 * beside it: the thread may run on more than one core, or it was seen on one
 * its mask does not have. */
static inline int nx_prof_seen_cores( char *buf, size_t size, const unsigned int seen[NX_PROF_CORES],
                                      uint64_t mask )
{
    unsigned int c, best, total = 0, done = 0, n = 0;
    int outside = 0;

    for (c = 0; c < NX_PROF_CORES; c++)
    {
        total += seen[c];
        if (seen[c] && !(mask & (UINT64_C(1) << c))) outside = 1;
    }
    if (size < 2 * NX_PROF_CORES) return 0;
    if (!total) buf[n++] = '?';
    while (total)
    {
        best = NX_PROF_CORES;
        for (c = 0; c < NX_PROF_CORES; c++)
            if (!(done & (1u << c)) && (best == NX_PROF_CORES || seen[c] > seen[best])) best = c;
        if (best == NX_PROF_CORES || !seen[best]) break;
        done |= 1u << best;
        if ((uint64_t)seen[best] * 5 < total && (mask & (UINT64_C(1) << best))) continue;
        if (n) buf[n++] = '+';
        buf[n++] = (char)('0' + best);
    }
    buf[n] = 0;
    return (mask & (mask - 1)) != 0 || outside;
}

#endif
