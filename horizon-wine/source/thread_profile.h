/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The runtime's thread profiler (thread_profile.c): its entry points, and the
 * parts that need no kernel, shared with tests/thread_profile.c.
 */
#ifndef WINE_NX_THREAD_PROFILE_H
#define WINE_NX_THREAD_PROFILE_H

#include <stdint.h>
#include <string.h>

int wine_nx_four_cores_available( void );
void wine_nx_thread_configure_cores( int enabled );
/* After wine_nx_thread_configure_cores: thread spreading on or off (core_spread.h). */
void wine_nx_thread_configure_spread( int enabled );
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

/* Called by a thread as it starts and ends; kind is 'w' for Wine threads and
 * 's' for server connection threads (tid is then their client's). teb is a
 * Wine thread's own TEB, through which the sampler finds its x86 context. */
void wine_nx_thread_register( char kind, unsigned int tid, void *teb );
void wine_nx_thread_unregister( void );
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
