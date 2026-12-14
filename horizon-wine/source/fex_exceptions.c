#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "fex_window_tally.h"

/*
 * Exception slots (fex_context.S, __wrap___libnx_exception_entry): a thread
 * with one takes its faults on a dump and a stack of its own and resumes with
 * every register as it was. A thread without one falls back to libnx's entry,
 * whose dump and stack (__nx_exceptiondump, __nx_exception_stack) are one for
 * the process, and to horizon_restore_exception_context, which gives up x17.
 * The kernel lets only one exception in at a time, but only until
 * svcReturnFromException, which libnx's entry calls before it runs the
 * handler (Mesosphere's EnterUserException/LeaveUserException): two such
 * threads faulting together share that one dump and stack. newlib's memcpy
 * keeps data in x16/x17.
 *
 * FEX gives a Windows thread its slot when it starts it (fex_unix.c,
 * attach_thread). Before, every other thread -- the runtime's own:
 * compressed memory's worker and helper, which read the program's memory and
 * so fault on it as any thread does, the servers, the compositor -- had none.
 * The SD swap (WINE_NX_SWAP_POC), which takes memory away under every thread
 * as compressed memory does, gave each thread a slot when it is created;
 * now every build does. A thread made
 * when all slots are taken still starts, as every thread did before, and is
 * counted (wine_nx_threads_without_slot).
 */

#define FEX_EXCEPTION_SLOTS 256
#define FEX_EXCEPTION_STACK 0x10000

/*
 * A slot's dump lies at the very bottom of its handler's stack: .Lsave
 * writes the 0x338 bytes of the dump at slot->dump and the handler runs from
 * stack_top down, with no guard page between. A handler that went 64 KB deep
 * would write over the saved pstate and esr, then q31...q0, and the thread
 * would go on with its vector registers spoiled and its other registers
 * whole. The stack's last bytes above the dump
 * hold a guard, written when the slot is made; the fault handler checks it
 * before it restores or hands on the dump (horizon.c,
 * horizon_check_exception_dump) and stops the thread if it is gone. A nested
 * fault's dump lies 4 KB or more above slot->dump (.Lcapture), so the guard
 * is the outermost dump's alone, and only that dump is checked.
 */
#define FEX_DUMP_SIZE        0x338
#define FEX_DUMP_GUARD_START 0x340
#define FEX_DUMP_GUARD_END   0x400
#define FEX_DUMP_GUARD       0x6675617264fec0ffull

_Static_assert( FEX_DUMP_GUARD_START >= FEX_DUMP_SIZE && FEX_DUMP_GUARD_END <= 0x400, "the dump's guard" );

static void fex_dump_guard_fill( void *dump )
{
    uint64_t *word = (uint64_t *)((char *)dump + FEX_DUMP_GUARD_START);
    uint64_t *end = (uint64_t *)((char *)dump + FEX_DUMP_GUARD_END);

    for (; word < end; word++) *word = FEX_DUMP_GUARD ^ (uintptr_t)word;
}

struct fex_exception_slot
{
    uintptr_t tls;
    void *dump;
    void *stack_top;
};

struct fex_exception_slot wine_nx_fex_exception_slots[FEX_EXCEPTION_SLOTS];
/* Whether FEX took the slot's thread (a Windows thread), or the slot came
 * with the thread's creation only (the runtime's own threads). By index. */
static unsigned char slot_from_fex[FEX_EXCEPTION_SLOTS];
unsigned int wine_nx_threads_without_slot;
static pthread_mutex_t slots_lock = PTHREAD_MUTEX_INITIALIZER;
static int slot_key = -1;
#define get_slot() ((struct fex_exception_slot *)threadTlsGet( slot_key ))
static int set_slot( void *slot ) { threadTlsSet( slot_key, slot ); return 0; }
static pthread_once_t slot_once = PTHREAD_ONCE_INIT;
static int key_error;

static void detach( void *pointer )
{
    struct fex_exception_slot *slot = pointer;
    pthread_mutex_lock( &slots_lock );
    __atomic_store_n( &slot_from_fex[slot - wine_nx_fex_exception_slots], 0, __ATOMIC_RELAXED );
    __atomic_store_n( &slot->tls, 0, __ATOMIC_RELEASE );
    free( slot->dump );
    slot->dump = slot->stack_top = NULL;
    pthread_mutex_unlock( &slots_lock );
}

static void make_key(void)
{
    if ((slot_key = threadTlsAlloc( detach )) < 0) key_error = ENOMEM;
}

int wine_nx_fex_exception_attach(void)
{
    struct fex_exception_slot *slot;
    uintptr_t tls;
    unsigned int i;
    int error = ENOMEM;

    pthread_once( &slot_once, make_key );
    if (key_error) return key_error;
    /* Given when the thread was made: FEX takes it as it is. */
    if ((slot = get_slot()))
    {
        __atomic_store_n( &slot_from_fex[slot - wine_nx_fex_exception_slots], 1, __ATOMIC_RELAXED );
        return 0;
    }
    __asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );
    pthread_mutex_lock( &slots_lock );
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
    {
        slot = &wine_nx_fex_exception_slots[i];
        if (__atomic_load_n( &slot->tls, __ATOMIC_RELAXED )) continue;
        if (!(slot->dump = malloc( FEX_EXCEPTION_STACK + 0x400 ))) break;
        fex_dump_guard_fill( slot->dump );
        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;
        if ((error = set_slot( slot )))
        {
            free( slot->dump );
            slot->dump = slot->stack_top = NULL;
            break;
        }
        __atomic_store_n( &slot_from_fex[i], 1, __ATOMIC_RELAXED );
        __atomic_store_n( &slot->tls, tls, __ATOMIC_RELEASE );
        error = 0;
        break;
    }
    pthread_mutex_unlock( &slots_lock );
    return error;
}

void wine_nx_fex_exception_detach(void)
{
    /* The paging build keeps the context until libnx's thread TLS teardown. */
#ifndef WINE_NX_SWAP_POC
    void *slot;
    pthread_once( &slot_once, make_key );
    if (key_error || !(slot = get_slot())) return;
    set_slot( NULL );
    detach( slot );
#endif
}

/* For the fault handler (horizon.c): 0 no slot of its own, 1 a slot from the
 * thread's creation only (a thread of the runtime's own, or a Windows thread
 * before FEX took it), 2 FEX's. */
int wine_nx_fex_exception_slot_kind(void)
{
    struct fex_exception_slot *slot;

    if (slot_key < 0 || !(slot = get_slot())) return 0;
    return __atomic_load_n( &slot_from_fex[slot - wine_nx_fex_exception_slots], __ATOMIC_RELAXED ) ? 2 : 1;
}

/* 0 when dump is this thread's slot dump and its guard is gone, else 1 -- a
 * nested fault's dump, another dump, a thread without a slot. */
static int fex_exception_dump_intact( const void *dump )
{
    struct fex_exception_slot *slot;
    const uint64_t *word, *end;

    if (slot_key < 0 || !(slot = get_slot()) || dump != slot->dump) return 1;
    word = (const uint64_t *)((const char *)dump + FEX_DUMP_GUARD_START);
    end = (const uint64_t *)((const char *)dump + FEX_DUMP_GUARD_END);
    for (; word < end; word++)
        if (*word != (FEX_DUMP_GUARD ^ (uintptr_t)word)) return 0;
    return 1;
}

/*
 * The window of an old kernel (fex_context.S): switched out between its entry
 * and the stores of q0-q31, a thread gets v0-v7 and v16-v31 back as they were
 * at its last full switch, and the dump keeps them so. The entry leaves the
 * counter's ticks over its stores in the dump's padding word; a resume that
 * loaded the q registers again after a switch counts in
 * wine_nx_fex_vector_reloads. Both are said from the next fault's entry, the
 * first 8 times and then at powers of two. A line goes through the card's IPC,
 * whose message is built in the thread's TLS, so the TLS is put back
 * (horizon.c, horizon_fault_trace).
 */
/* 0.8 us of the 19.2 MHz counter, as FEX_VECTOR_RELOAD_TICKS (fex_context.S);
 * the stores take far less. It was 5 us before: in one run that
 * hung on Mewgenics' splash the line came at 6-49 us, half of them near the
 * old mark, and the fatal switch was never said -- a shorter one went unseen. */
#define FEX_WINDOW_TICKS 16

uint64_t wine_nx_fex_vector_reloads;
extern void wine_nx_runtime_trace( const char *message );
extern unsigned int wine_nx_thread_self_tid( void );
static unsigned int window_switches;
static uint64_t window_reloads_said;
/* By thread, said every 10 s when there were any (fex_window_tally.h). */
static struct fex_window_tally window_tally;

/* The handler's lines wait here for the log's flusher (runtime.c,
 * log_flusher, wine_nx_fex_window_drain). The handler looks at the windows on
 * entry, before the fault itself is understood, so the faulting thread may
 * hold sd_cache_mutex (copying a game's buffer whose page was compressed, in
 * sd_cache_write_file) or mapping_mutex; an [EXC] line is flushed at once and
 * the flush takes sd_cache_mutex, which then waited for itself or for the
 * thread that waits for this one's mapping_mutex. A slot is claimed by one
 * writer (0 -> 1), made ready (2) and given back (0) by the flusher; with all
 * of them taken the line is dropped and counted. */
#define FEX_WINDOW_PENDING 4
static struct
{
    unsigned int state;
    char line[512];
} window_pending[FEX_WINDOW_PENDING];
static unsigned int window_pending_dropped;

static char *fex_window_claim( void )
{
    unsigned int i, free_slot;

    for (i = 0; i < FEX_WINDOW_PENDING; i++)
    {
        free_slot = 0;
        if (__atomic_compare_exchange_n( &window_pending[i].state, &free_slot, 1, 0,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED ))
            return window_pending[i].line;
    }
    __atomic_add_fetch( &window_pending_dropped, 1, __ATOMIC_RELAXED );
    return NULL;
}

static void fex_window_leave( char *line, int ready )
{
    unsigned int i = (unsigned int)(((char *)line - window_pending[0].line) / sizeof(window_pending[0]));

    __atomic_store_n( &window_pending[i].state, ready ? 2 : 0, __ATOMIC_RELEASE );
}

/* For the log's flusher (runtime.c, log_flusher), every pass: an ordinary
 * thread that holds no lock of the memory or the SD cache. */
void wine_nx_fex_window_drain( void )
{
    char line[128];
    unsigned int i, dropped;

    for (i = 0; i < FEX_WINDOW_PENDING; i++)
    {
        if (__atomic_load_n( &window_pending[i].state, __ATOMIC_ACQUIRE ) != 2) continue;
        wine_nx_runtime_trace( window_pending[i].line );
        __atomic_store_n( &window_pending[i].state, 0, __ATOMIC_RELEASE );
    }
    if ((dropped = __atomic_exchange_n( &window_pending_dropped, 0, __ATOMIC_RELAXED )))
    {
        snprintf( line, sizeof(line), "[EXC] %u FPU window lines dropped: the flusher was behind", dropped );
        wine_nx_runtime_trace( line );
    }
}

static int fex_window_sampled( uint64_t count )
{
    return count <= 8 || !(count & (count - 1));
}

static void fex_exception_window_check( const void *dump )
{
    const uint64_t *words = dump;
    uint64_t ticks = words[35], reloads, said;
    unsigned int count;
    char *line;

    if (ticks > FEX_WINDOW_TICKS)
    {
        fex_tally_add( &window_tally, wine_nx_thread_self_tid(), 0, 1 );
        count = __atomic_add_fetch( &window_switches, 1, __ATOMIC_RELAXED );
        if (fex_window_sampled( count ) && (line = fex_window_claim()))
        {
            snprintf( line, sizeof(window_pending[0].line), "[EXC] the fault's entry stopped for %llu.%llu us before its vector registers "
                      "were saved, pc=0x%llx tid %04x: a switch there on a kernel before Atmosphere 1.12.2 gives "
                      "v0-v7 and v16-v31 back old (%u)",
                      (unsigned long long)(ticks * 100 / 192 / 10), (unsigned long long)(ticks * 100 / 192 % 10),
                      (unsigned long long)words[34], wine_nx_thread_self_tid(), count );
            fex_window_leave( line, 1 );
        }
    }
    reloads = __atomic_load_n( &wine_nx_fex_vector_reloads, __ATOMIC_RELAXED );
    said = __atomic_load_n( &window_reloads_said, __ATOMIC_RELAXED );
    if (reloads != said && fex_window_sampled( reloads ) &&
        __atomic_compare_exchange_n( &window_reloads_said, &said, reloads, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED ) &&
        (line = fex_window_claim()))
    {
        snprintf( line, sizeof(window_pending[0].line), "[EXC] a resume loaded the vector registers again: stopped "
                  "while it loaded them (%llu)", (unsigned long long)reloads );
        fex_window_leave( line, 1 );
    }
    fex_tally_reloads( &window_tally, reloads );
    if ((line = fex_window_claim()))
        fex_window_leave( line, fex_tally_summary( &window_tally, armGetSystemTick(), line,
                                                   sizeof(window_pending[0].line) ) );
}

/* For the fault handler before it resumes the thread or hands the fault on
 * (horizon.c, horizon_check_exception_dump): fex_exception_dump_intact. It is
 * also the resume's moment for the tally of window B. */
int wine_nx_fex_exception_dump_intact( const void *dump )
{
    fex_tally_resume( &window_tally, wine_nx_thread_self_tid(),
                      __atomic_load_n( &wine_nx_fex_vector_reloads, __ATOMIC_RELAXED ) );
    return fex_exception_dump_intact( dump );
}

/* For the fault handler on entry (horizon.c, __libnx_exception_handler): 1
 * when this thread's slot dump had lost its guard before this fault, which is
 * then set again. Such a loss came after the last check, once the registers
 * had been handed back whole (the tail of a delivery
 * too); only a loss while this fault is handled stops the thread. */
int wine_nx_fex_exception_dump_rearm( const void *dump )
{
    struct fex_exception_slot *slot;

    fex_exception_window_check( dump );
    if (fex_exception_dump_intact( dump )) return 0;
    if (slot_key < 0 || !(slot = get_slot()) || dump != slot->dump) return 0;
    fex_dump_guard_fill( slot->dump );
    return 1;
}

_Static_assert( sizeof(struct fex_exception_slot) == 24, "exception slot ABI" );

struct exception_thread
{
    Thread *thread;
    ThreadFunc entry;
    void *arg;
    struct fex_exception_slot *slot;
    struct exception_thread *next;
    int entered;
};
static struct exception_thread *exception_threads;

static void exception_thread_entry( void *arg )
{
    struct exception_thread *start = arg;
    uintptr_t tls;
    start->entered = 1;
    set_slot( start->slot );
    __asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );
    __atomic_store_n( &start->slot->tls, tls, __ATOMIC_RELEASE );
    start->entry( start->arg );
}

extern Result __real_threadCreate( Thread *, ThreadFunc, void *, void *, size_t, int, int );
extern Result __real_threadClose( Thread * );

Result __wrap_threadCreate( Thread *thread, ThreadFunc entry, void *arg, void *stack,
                            size_t size, int priority, int core )
{
    struct exception_thread *start;
    unsigned int i;
    Result rc;
    pthread_once( &slot_once, make_key );
    if (key_error || !(start = calloc( 1, sizeof(*start) )))
    {
        __atomic_add_fetch( &wine_nx_threads_without_slot, 1, __ATOMIC_RELAXED );
        return __real_threadCreate( thread, entry, arg, stack, size, priority, core );
    }
    pthread_mutex_lock( &slots_lock );
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
    {
        struct fex_exception_slot *slot = &wine_nx_fex_exception_slots[i];
        if (__atomic_load_n( &slot->tls, __ATOMIC_RELAXED )) continue;
        if (!(slot->dump = malloc( FEX_EXCEPTION_STACK + 0x400 ))) break;
        fex_dump_guard_fill( slot->dump );
        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;
        __atomic_store_n( &slot_from_fex[i], 0, __ATOMIC_RELAXED );
        __atomic_store_n( &slot->tls, UINTPTR_MAX, __ATOMIC_RELEASE );
        start->slot = slot;
        break;
    }
    pthread_mutex_unlock( &slots_lock );
    /* No slot left: the thread starts as every thread did before. */
    if (!start->slot)
    {
        free( start );
        __atomic_add_fetch( &wine_nx_threads_without_slot, 1, __ATOMIC_RELAXED );
        return __real_threadCreate( thread, entry, arg, stack, size, priority, core );
    }
    start->thread = thread;
    start->entry = entry;
    start->arg = arg;
    rc = __real_threadCreate( thread, exception_thread_entry, start, stack, size, priority, core );
    if (R_FAILED(rc)) { detach( start->slot ); free( start ); return rc; }
    pthread_mutex_lock( &slots_lock );
    start->next = exception_threads;
    exception_threads = start;
    pthread_mutex_unlock( &slots_lock );
    return rc;
}

Result __wrap_threadClose( Thread *thread )
{
    struct exception_thread **link, *start = NULL;
    Result rc = __real_threadClose( thread );
    if (R_FAILED(rc)) return rc;
    pthread_mutex_lock( &slots_lock );
    for (link = &exception_threads; *link; link = &(*link)->next)
        if ((*link)->thread == thread) { start = *link; *link = start->next; break; }
    pthread_mutex_unlock( &slots_lock );
    if (start)
    {
        if (!start->entered) detach( start->slot );
        free( start );
    }
    return rc;
}
