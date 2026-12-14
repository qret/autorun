#!/usr/bin/env python3
"""[XMMGUARD] (dlls/ntdll/unix/horizon.c): a context handed out with an
exception (call_user_exception_dispatcher) and continued as it was
(NtContinueEx) comes back with the vector registers it was handed out with.

Mewgenics found xmm6 zeroed in frames that never wrote it after loading it,
on threads that had been handed faults just before.
Most of those faults are FEX's own lazy commits, which continue the native
context they were given (ResetToConsistentState -> NtContinueNative), at the
very address the frame was written to.

Runs the guard as it is in the source, with stand-ins for the TEB and the log:
a context FEX continues in its own frame, pc, sp and general registers as they
went, gets its vector registers back and the change is said; a handler's copy
(another address) is only said, never changed; one continued elsewhere or with
other general registers is left alone; v16-v31 only in FEX's own frame; nested
exceptions, the ring of kept contexts, a frame written over a kept one's, a
kept one used up, and another thread's context; xmm-guard=log and xmm-guard=0.
Also how the runtime reads xmm-guard and the marker files, the low halves of
q6-q8 in the "[EXC] fault N to the program" line, and the call sites. Then
makes sure each of a few mutants fails it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
files = {
    'horizon.c': (root / 'dlls/ntdll/unix/horizon.c').read_text(),
    'runtime.c': (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8'),
}
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text(encoding='utf-8')
server = (root / 'dlls/ntdll/unix/server.c').read_text()
process = (root / 'dlls/ntdll/unix/process.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='xmm-guard-'))


def block(text, start):
    """From start to the end of the first brace block after it."""
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


def function(text, head):
    return block(text, text.index(head))


def pieces(text):
    start = text.index('#define HORIZON_XMMGUARD_KEPT')
    end = text.index('int horizon_xmmguard_report( char *line, size_t size )', start)
    guard = text[start:end] + function(text, 'int horizon_xmmguard_report( char *line, size_t size )')
    trace = (function(text, 'static BOOL horizon_fault_is_doorbell( unsigned int esr )') + '\n' +
             function(text, 'static void horizon_trace_program_fault( const ThreadExceptionDump *ctx'))
    return guard, trace


def runtime_pieces(text):
    setting = block(text, text.rindex('{', 0, text.index('char guard[8];')))
    markers = block(text, text.index('    if (runtime_xmm_guard)\n'))
    return setting, markers


# The call sites: every context handed out is kept with the address of its
# frame, every one continued is shown to the guard first -- before
# NtContinueEx waits for a suspend, which may change it on purpose -- the
# counts are written and the runtime hands the game's choice over and says it.
dispatcher = signal[signal.index('NTSTATUS call_user_exception_dispatcher( struct thread_data *data'):]
dispatcher = dispatcher[:dispatcher.index('\n}\n')]
assert dispatcher.index('resume.Sp = stack;') < dispatcher.index('horizon_xmmguard_deliver( context, stack, sizeof(frame) );') < \
    dispatcher.index('return signal_set_full_context( &resume );'), 'the context handed out is not kept where it went'
cont = server[server.index('NTSTATUS WINAPI NtContinueEx( CONTEXT *context, KCONTINUE_ARGUMENT *args )'):]
cont = cont[:cont.index('\n}\n')]
assert cont.index('horizon_xmmguard_continue( context );') < cont.index('wait_suspend( context );') < \
    cont.index('return signal_set_full_context( context );'), 'NtContinueEx does not show the context to the guard'
runtime = files['runtime.c']
assert 'horizon_xmmguard_report( guard, sizeof(guard) )' in runtime, 'the counts are not written every ten seconds'
assert 'horizon_xmmguard_report( traps, sizeof(traps) )' in process, 'the counts are not written at the end'
assert runtime.count('runtime_xmm_guard = 2;') == 1, 'xmm-guard is not put back on for each game'
assert runtime.index('    if (runtime_xmm_guard)\n') < \
    runtime.index('if (&horizon_xmmguard_mode) horizon_xmmguard_mode = runtime_xmm_guard;') < \
    runtime.index('"[INIT] vector registers after a fault (xmm-guard): %s"'), 'the game\'s xmm-guard is not handed over'

fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef unsigned long long DWORD64;
typedef unsigned long ULONG_PTR;
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define HandleToULong(h) ((unsigned long)(uintptr_t)(h))
#define CONTEXT_ARM64_FULL 0x400007
typedef struct { DWORD64 Low; long long High; } NEON128;
typedef struct
{
    unsigned int ContextFlags, Cpsr;
    DWORD64 X[29], Fp, Lr, Sp, Pc;
    NEON128 V[32];
    unsigned int Fpcr, Fpsr;
} CONTEXT;
typedef struct { struct { void *UniqueProcess, *UniqueThread; } ClientId; } TEB;
static __thread TEB test_teb;
static TEB *NtCurrentTeb( void ) { return &test_teb; }
static int fex_on = 1;
static BOOL horizon_uses_fex( void ) { return fex_on; }

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static char logged[1 << 16];
static unsigned int lines;
static void wine_nx_runtime_trace( const char *line )
{
    pthread_mutex_lock( &log_lock );
    assert( strlen( logged ) + strlen( line ) + 2 < sizeof(logged) );
    strcat( logged, line );
    strcat( logged, "\n" );
    lines++;
    pthread_mutex_unlock( &log_lock );
}

/* For horizon_trace_program_fault. */
typedef uint32_t u32;
#define STATUS_DATATYPE_MISALIGNMENT 0x80000002
#define EXCEPTION_READ_FAULT 0
#define EXCEPTION_WRITE_FAULT 1
#define EXCEPTION_EXECUTE_FAULT 8
typedef struct { unsigned long long x; } reg64;
typedef struct
{
    u32 error_desc, pad[3];
    reg64 cpu_gprs[29], fp, lr, sp, pc, padding;
    unsigned __int128 fpu_gprs[32];
    u32 pstate, afsr0, afsr1, esr;
    reg64 far;
} ThreadExceptionDump;
typedef struct
{
    unsigned int ExceptionCode, ExceptionFlags, NumberParameters;
    ULONG_PTR ExceptionInformation[15];
} EXCEPTION_RECORD;
static unsigned long long armGetSystemTick( void ) { return 0; }
static unsigned long long armTicksToNs( unsigned long long ticks ) { return ticks; }
static void horizon_trace_fault_registers( const ThreadExceptionDump *ctx, TEB *teb ) { (void)ctx; (void)teb; }
'''

test = r'''
static unsigned int counts( enum horizon_xmmguard_count which )
{
    return __atomic_load_n( &horizon_xmmguard_counts[which], __ATOMIC_RELAXED );
}

/* call_user_exception_dispatcher's frames, sizeof(frame) == 0x470 each, the
 * context first: what FEX's NtContinueNative gives back. */
#define FRAME 0x470
static unsigned char stack[24][FRAME] __attribute__((aligned(16)));

static CONTEXT *frame_at( unsigned int slot, unsigned int offset )
{
    return (CONTEXT *)(stack[slot] + offset);
}

/* Hands out a context the way call_user_exception_dispatcher does: written to
 * its frame, kept with the frame's address. */
static CONTEXT *hand_out( const CONTEXT *context, CONTEXT *frame )
{
    *frame = *context;
    horizon_xmmguard_deliver( context, (ULONG_PTR)frame, FRAME );
    return frame;
}

/* A fault in FEX's translated code as an earlier run had it (tid 0098): guest
 * rsp in x23, FEX's state in x28; xmm6 = 4 x 1.0f, xmm8 = 1.5. */
static void make( CONTEXT *c, DWORD64 pc, DWORD64 sp, unsigned int seed )
{
    unsigned int i;

    memset( c, 0, sizeof(*c) );
    c->ContextFlags = CONTEXT_ARM64_FULL | 0x10;
    for (i = 0; i < 29; i++) c->X[i] = 0x7400000000ull + seed * 0x1000 + i;
    c->X[18] = 0x10105f000ull;
    c->X[23] = 0x48d9d2f8a8ull;
    c->X[28] = 0x7fc7eb0140ull;
    c->Fp = 0x48d9d2f9e0ull;
    c->Lr = 0x7dc82f7ac8ull;
    c->Sp = sp;
    c->Pc = pc;
    for (i = 0; i < 32; i++)
    {
        c->V[i].Low = 0x5100000000000000ull | (DWORD64)seed << 16 | i;
        c->V[i].High = 0x7700000000000000ll | (long long)seed << 16 | i;
    }
    c->V[6].Low = 0x3f8000003f800000ull;
    c->V[6].High = 0x3f8000003f800000ll;
    c->V[8].Low = 0x3ff8000000000000ull;
}

static int same_vectors( const CONTEXT *a, const CONTEXT *b, unsigned int first, unsigned int end )
{
    return !memcmp( &a->V[first], &b->V[first], (end - first) * sizeof(a->V[0]) );
}

static void zero_v( CONTEXT *c, unsigned int i )
{
    memset( &c->V[i], 0, sizeof(c->V[i]) );
}

/* Another thread's context at the same pc and sp is not this thread's. */
static pthread_mutex_t turn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_cond = PTHREAD_COND_INITIALIZER;
static int turn;

static void wait_turn( int want )
{
    pthread_mutex_lock( &turn_lock );
    while (turn != want) pthread_cond_wait( &turn_cond, &turn_lock );
    pthread_mutex_unlock( &turn_lock );
}

static void give_turn( int next )
{
    pthread_mutex_lock( &turn_lock );
    turn = next;
    pthread_cond_broadcast( &turn_cond );
    pthread_mutex_unlock( &turn_lock );
}

static void *other_thread( void *arg )
{
    CONTEXT handed, *back;

    (void)arg;
    test_teb.ClientId.UniqueThread = (void *)0x38;
    make( &handed, 0x7dc82f9ea8ull, 0x7f36f70000ull, 7 );
    back = hand_out( &handed, frame_at( 20, 0 ) );
    give_turn( 1 );
    wait_turn( 2 );
    zero_v( back, 6 );
    horizon_xmmguard_continue( back );
    assert( same_vectors( back, &handed, 0, 32 ) && "another thread's context was put back" );
    give_turn( 3 );
    return NULL;
}

int main( void )
{
    CONTEXT handed, back, outer, inner, other, *frame;
    pthread_t thread;
    char line[256];
    unsigned int i, restored;

    test_teb.ClientId.UniqueThread = (void *)0x98;

    /* FEX's lazy commit: its own frame comes back whole, but xmm6, xmm8 and
     * a temporary of the translated code with other values. */
    make( &handed, 0x7dc82f9ea8ull, 0x7f36f70000ull, 1 );
    frame = hand_out( &handed, frame_at( 0, 0 ) );
    zero_v( frame, 6 );
    zero_v( frame, 8 );
    frame->V[20].Low ^= 1;
    horizon_xmmguard_continue( frame );
    assert( same_vectors( frame, &handed, 0, 32 ) && "the vector registers were not put back" );
    assert( strstr( logged, "[XMMGUARD] tid=0098 pc=0x7dc82f9ea8 sp=0x7f36f70000 restored v6: was "
                            "3f8000003f8000003f8000003f800000 would be 00000000000000000000000000000000; v8: was " ) );
    assert( strstr( logged, " 3 differed (mask 0x100140 of 32) (1)" ) );
    assert( counts( XMMGUARD_RESTORED ) == 1 && counts( XMMGUARD_RESTORED_REGS ) == 3 );
    assert( counts( XMMGUARD_COMPARED ) == 1 && counts( XMMGUARD_DIFFERED ) == 1 );
    /* Used: the same frame again is not compared. */
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a kept context was used twice" );
    printf( "FEX's own frame continued as it was gets back xmm6, xmm8 and v20, and says so\n" );

    /* A handler's copy (the PE side's NtContinue, an x64 context): x13, x14,
     * x23, x24, x28 and v16-v31 come back zero, xmm6 other -- said, left. */
    make( &handed, 0x7fffc374dcull, 0x7f36f6fd70ull, 2 );
    hand_out( &handed, frame_at( 1, 0 ) );
    back = handed;
    back.X[13] = back.X[14] = back.X[18] = back.X[23] = back.X[24] = back.X[28] = 0;
    memset( &back.V[16], 0, 16 * sizeof(back.V[0]) );
    zero_v( &back, 6 );
    i = lines;
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && !back.V[6].High && "a handler's copy was changed" );
    for (i = 16; i < 32; i++) assert( !back.V[i].Low && !back.V[i].High && "v16-v31 put back in a handler's copy" );
    assert( strstr( logged, "[XMMGUARD] tid=0098 pc=0x7fffc374dc sp=0x7f36f6fd70 left (a handler's copy) v6: was "
                            "3f8000003f8000003f8000003f800000 now 00000000000000000000000000000000; "
                            "1 differed (mask 0x40 of 16) (2)" ) );
    assert( counts( XMMGUARD_DIFFERED ) == 2 && counts( XMMGUARD_RESTORED ) == 1 && counts( XMMGUARD_COMPARED ) == 2 );
    /* Even a whole copy at another address is the handler's. */
    make( &handed, 0x7fffc374e0ull, 0x7f36f6fd70ull, 12 );
    hand_out( &handed, frame_at( 1, 0 ) );
    back = handed;
    zero_v( &back, 7 );
    horizon_xmmguard_continue( &back );
    assert( !back.V[7].Low && "a whole copy at another address was changed" );
    assert( counts( XMMGUARD_RESTORED ) == 1 && counts( XMMGUARD_COMPARED ) == 3 );
    printf( "a handler's copy is said, never changed; only v0-v15 compared\n" );

    /* The same registers: compared, nothing said. */
    make( &handed, 0x7dc7a00864ull, 0x7fffc10000ull, 3 );
    frame = hand_out( &handed, frame_at( 2, 0 ) );
    i = lines;
    horizon_xmmguard_continue( frame );
    assert( lines == i && counts( XMMGUARD_COMPARED ) == 4 && counts( XMMGUARD_DIFFERED ) == 3 );

    /* Continued elsewhere -- another pc, or another sp -- is left alone. */
    frame = hand_out( &handed, frame_at( 2, 0 ) );
    frame->Pc += 4;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a context continued at another pc was changed" );
    *frame = handed;
    frame->Sp += 0x10;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a context continued at another sp was changed" );
    /* At its pc and sp but with other general registers: counted, left alone,
     * and used up -- as it went it is not compared afterwards. */
    *frame = handed;
    frame->X[0] = 0;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a context with other general registers was changed" );
    assert( counts( XMMGUARD_CHANGED ) == 1 && counts( XMMGUARD_RESTORED ) == 1 );
    *frame = handed;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a context found changed was compared again" );
    frame = hand_out( &handed, frame_at( 2, 0 ) );
    frame->Lr = 0;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a context with another lr was changed" );
    assert( counts( XMMGUARD_CHANGED ) == 2 );
    printf( "another pc, sp or general register: left alone, counted\n" );

    /* Nested: the inner one comes back first, then the outer, each with its
     * own registers; one handed out inside a handler that ended elsewhere
     * is counted when the outer comes back. */
    make( &outer, 0x140a2fe9cull, 0x48d9d2f8e0ull, 4 );
    make( &inner, 0x140a2fe9cull, 0x48d9d2f8e0ull, 5 );
    frame = hand_out( &outer, frame_at( 3, 0 ) );
    back = *hand_out( &inner, frame_at( 4, 0 ) );
    zero_v( frame_at( 4, 0 ), 6 );
    horizon_xmmguard_continue( frame_at( 4, 0 ) );
    assert( same_vectors( frame_at( 4, 0 ), &inner, 0, 32 ) && "the inner context got other registers" );
    zero_v( frame, 7 );
    horizon_xmmguard_continue( frame );
    assert( same_vectors( frame, &outer, 0, 32 ) && "the outer context got other registers" );
    assert( counts( XMMGUARD_RESTORED ) == 3 );
    i = counts( XMMGUARD_ELSEWHERE );
    make( &inner, 0x7fffc38648ull, 0x7f36f6fcc0ull, 6 );
    frame = hand_out( &outer, frame_at( 3, 0 ) );
    hand_out( &inner, frame_at( 5, 0 ) );
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( same_vectors( frame, &outer, 0, 32 ) && "the outer context past an inner one was not put back" );
    assert( counts( XMMGUARD_ELSEWHERE ) == i + 1 );
    /* That inner one is gone: coming back now it is not compared. */
    zero_v( frame_at( 5, 0 ), 6 );
    horizon_xmmguard_continue( frame_at( 5, 0 ) );
    assert( !frame_at( 5, 0 )->V[6].Low && "a context already given up was put back" );
    printf( "nested exceptions: each its own registers\n" );

    /* The ring: the oldest of more than HORIZON_XMMGUARD_KEPT is given up. */
    i = counts( XMMGUARD_EVICTED );
    make( &handed, 0x7dc7ab588cull, 0x7f36f70000ull, 8 );
    frame = hand_out( &handed, frame_at( 6, 0 ) );
    for (restored = 0; restored < HORIZON_XMMGUARD_KEPT; restored++)
    {
        make( &back, 0x7dc7ab0000ull + restored * 4, 0x7f36f70000ull, 9 );
        hand_out( &back, frame_at( 7 + restored, 0 ) );
    }
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && counts( XMMGUARD_EVICTED ) == i + 1 );

    /* A frame written over a kept one's: FEX sent the first fault on to the
     * program (RethrowGuestException, another pc), and the next fault of its
     * translated code wrote its frame at the same sp. The first one, coming
     * back there now, is not compared; the second is. */
    make( &handed, 0x7dc7ac0000ull, 0x7f36f70000ull, 13 );
    make( &other, 0x7dc7ac0100ull, 0x7f36f70000ull, 14 );
    i = counts( XMMGUARD_OVERWRITTEN );
    hand_out( &handed, frame_at( 11, 0 ) );
    frame = hand_out( &other, frame_at( 11, 0 ) );
    assert( counts( XMMGUARD_OVERWRITTEN ) == i + 1 );
    *frame = handed;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "a context whose frame was written over was put back" );
    *frame = other;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( same_vectors( frame, &other, 0, 32 ) && "the context written over another was not put back" );
    /* Written over in part: gone as well; one apart from it is not. */
    make( &handed, 0x7dc7ac0200ull, 0x7f36f70000ull, 15 );
    hand_out( &handed, frame_at( 12, 0 ) );
    hand_out( &other, frame_at( 18, 0 ) );
    hand_out( &outer, frame_at( 11, 0x200 ) );
    assert( counts( XMMGUARD_OVERWRITTEN ) == i + 2 );
    *frame_at( 12, 0 ) = handed;
    zero_v( frame_at( 12, 0 ), 6 );
    horizon_xmmguard_continue( frame_at( 12, 0 ) );
    assert( !frame_at( 12, 0 )->V[6].Low && "a context whose frame was written over in part was put back" );
    zero_v( frame_at( 18, 0 ), 6 );
    horizon_xmmguard_continue( frame_at( 18, 0 ) );
    assert( same_vectors( frame_at( 18, 0 ), &other, 0, 32 ) && "a frame apart was taken as written over" );
    printf( "a frame written over: its context is gone\n" );

    /* Not a full context: not looked at. */
    make( &handed, 0x7dc7ab9000ull, 0x7f36f70000ull, 10 );
    frame = hand_out( &handed, frame_at( 14, 0 ) );
    frame->ContextFlags = 0x400002;
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low );

    /* Another thread at the same pc and sp, kept and continued in between. */
    restored = counts( XMMGUARD_RESTORED );
    pthread_create( &thread, NULL, other_thread, NULL );
    wait_turn( 1 );
    make( &handed, 0x7dc82f9ea8ull, 0x7f36f70000ull, 11 );
    frame = hand_out( &handed, frame_at( 15, 0 ) );
    give_turn( 2 );
    wait_turn( 3 );
    zero_v( frame, 8 );
    horizon_xmmguard_continue( frame );
    assert( same_vectors( frame, &handed, 0, 32 ) && "this thread got another thread's registers" );
    pthread_join( thread, NULL );
    assert( counts( XMMGUARD_RESTORED ) == restored + 2 );
    printf( "another thread's context does not stand in for this one\n" );

    assert( horizon_xmmguard_report( line, sizeof(line) ) );
    printf( "%s\n", line );
    assert( strstr( line, "[XMMGUARD] snapshots=" ) && strstr( line, " differed=" ) && strstr( line, " changed=2 " ) &&
            strstr( line, " overwritten=2" ) );

    /* xmm-guard=log: FEX's own frame too is only said (counts from 0, so
     * that the line is one of those said). */
    horizon_xmmguard_mode = HORIZON_XMMGUARD_LOG;
    memset( horizon_xmmguard_counts, 0, sizeof(horizon_xmmguard_counts) );
    make( &handed, 0x7dc7ad0000ull, 0x7f36f70000ull, 16 );
    frame = hand_out( &handed, frame_at( 16, 0 ) );
    zero_v( frame, 6 );
    horizon_xmmguard_continue( frame );
    assert( !frame->V[6].Low && "xmm-guard=log put registers back" );
    assert( !counts( XMMGUARD_RESTORED ) && counts( XMMGUARD_DIFFERED ) == 1 );
    assert( strstr( logged, "[XMMGUARD] tid=0098 pc=0x7dc7ad0000 sp=0x7f36f70000 left (xmm-guard=log) v6: was "
                            "3f8000003f8000003f8000003f800000 now 00000000000000000000000000000000; " ) );
    assert( horizon_xmmguard_report( line, sizeof(line) ) );
    horizon_xmmguard_mode = HORIZON_XMMGUARD_RESTORE;
    printf( "xmm-guard=log: said, not put back\n" );

    /* xmm-guard=0, and without FEX: nothing kept, no line. */
    horizon_xmmguard_mode = HORIZON_XMMGUARD_OFF;
    i = counts( XMMGUARD_SNAPSHOTS );
    hand_out( &handed, frame_at( 17, 0 ) );
    assert( counts( XMMGUARD_SNAPSHOTS ) == i && !horizon_xmmguard_report( line, sizeof(line) ) &&
            "xmm-guard=0 kept a context" );
    horizon_xmmguard_mode = HORIZON_XMMGUARD_RESTORE;
    fex_on = 0;
    hand_out( &handed, frame_at( 17, 0 ) );
    assert( counts( XMMGUARD_SNAPSHOTS ) == i && !horizon_xmmguard_report( line, sizeof(line) ) );
    printf( "xmm-guard=0 or no FEX: nothing kept\n" );

    /* The fault line says the low halves of q6-q8. */
    {
        ThreadExceptionDump dump;
        EXCEPTION_RECORD rec;
        TEB teb;

        memset( &dump, 0, sizeof(dump) );
        memset( &rec, 0, sizeof(rec) );
        memset( &teb, 0, sizeof(teb) );
        teb.ClientId.UniqueThread = (void *)0x98;
        for (i = 0; i < 32; i++) dump.fpu_gprs[i] = (unsigned __int128)0xdead0000u << 64 | (0x1000u + i);
        dump.fpu_gprs[6] = (unsigned __int128)0x3f8000003f800000ull << 64 | 0x3f8000003f800000ull;
        dump.pc.x = 0x7dc82f9ea8ull;
        rec.ExceptionCode = 0xc0000005;
        rec.NumberParameters = 2;
        horizon_trace_program_fault( &dump, &rec, &teb );
        assert( strstr( logged, "[EXC] fault 1 to the program: tid=0098 code=0xc0000005 reading 0x0 pc=0x7dc82f9ea8" ) );
        assert( strstr( logged, " esr=0x0 q6=3f8000003f800000 q7=1007 q8=1008\n" ) );
        /* FEX's suspend doorbell (brk #0xcafe) is said as what it is. */
        dump.esr = 0xf200cafe;
        rec.ExceptionCode = 0xc000001d;
        rec.NumberParameters = 0;
        horizon_trace_program_fault( &dump, &rec, &teb );
        assert( strstr( logged, " esr=0xf200cafe q6=3f8000003f800000 q7=1007 q8=1008; FEX suspend doorbell "
                                "(brk #0xcafe), not a fault\n" ) );
    }
    printf( "the fault line says q6-q8, and FEX's suspend doorbell\n" );
    return 0;
}
'''

# How the runtime reads xmm-guard from the game's settings and the marker
# files from its folder (runtime.c).
runtime_test = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int runtime_xmm_guard;
static const char *setting;

static int launcher_kv_get( const int *kv, const char *key, char *out, size_t size )
{
    (void)kv;
    if (!setting || strcmp( key, "xmm-guard" )) return 0;
    snprintf( out, size, "%s", setting );
    return 1;
}

static int from_setting( const char *value )
{
    int kv = 0;

    setting = value;
    runtime_xmm_guard = 2;
SETTING
    return runtime_xmm_guard;
}

static int from_markers( const char *target, int start )
{
    runtime_xmm_guard = start;
MARKERS
    return runtime_xmm_guard;
}

static void touch( const char *dir, const char *name )
{
    char path[512];
    FILE *file;

    snprintf( path, sizeof(path), "%s/%s", dir, name );
    file = fopen( path, "w" );
    assert( file );
    fclose( file );
}

int main( int argc, char **argv )
{
    char target[512];

    assert( argc == 2 );
    assert( from_setting( NULL ) == 2 && from_setting( "1" ) == 2 && from_setting( "on" ) == 2 );
    assert( from_setting( "0" ) == 0 && from_setting( "off" ) == 0 && from_setting( "OFF" ) == 0 );
    assert( from_setting( "log" ) == 1 && from_setting( "Log" ) == 1 );
    printf( "xmm-guard: on by default, 0 or off turns it off, log only says\n" );
    snprintf( target, sizeof(target), "%s/Game.exe", argv[1] );
    assert( from_markers( target, 2 ) == 2 && from_markers( target, 1 ) == 1 );
    touch( argv[1], "xmm-guard-log.txt" );
    assert( from_markers( target, 2 ) == 1 && from_markers( target, 0 ) == 0 );
    touch( argv[1], "no-xmm-guard.txt" );
    assert( from_markers( target, 2 ) == 0 && from_markers( target, 1 ) == 0 );
    assert( from_markers( "Game.exe", 2 ) == 2 );
    printf( "xmm-guard-log.txt only says, no-xmm-guard.txt turns it off\n" );
    return 0;
}
'''


def build(tree, text):
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-Wno-unused-function', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-pthread', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    return built.returncode, built.stderr


def run(name, texts):
    out = ''
    tree = work / name
    tree.mkdir()
    guard, trace = pieces(texts['horizon.c'])
    rc, err = build(tree, fixture + guard + trace + test)
    if rc:
        return 'build', err
    ran = subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    out += ran.stdout + ran.stderr
    if ran.returncode:
        return ran.returncode, out
    tree = work / name / 'runtime'
    (tree / 'game').mkdir(parents=True)
    setting_block, markers_block = runtime_pieces(texts['runtime.c'])
    rc, err = build(tree, runtime_test.replace('SETTING', setting_block).replace('MARKERS', markers_block))
    if rc:
        return 'build', err
    ran = subprocess.run([str(tree / 'test'), str(tree / 'game')], capture_output=True, text=True, timeout=60,
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    return ran.returncode, out + ran.stdout + ran.stderr


rc, out = run('original', files)
print(out, end='')
if rc != 0:
    sys.exit(f'FAIL: the guard test does not pass ({rc})')

mutants = {
    'nothing put back': ('horizon.c', '    if (!restore) return;\n    for (i = 0; i < vectors; i++)\n        if (mask & '
                         '(1u << i)) memcpy( &context->V[i], found->v[i], sizeof(found->v[i]) );\n', ''),
    'general registers not compared': ('horizon.c', '    if (!horizon_xmmguard_same_gprs( found, context ))\n',
                                       '    if (0)\n'),
    'lr not compared': ('horizon.c', '    return kept->fp == context->Fp && kept->lr == context->Lr;',
                        '    return kept->fp == context->Fp;'),
    'sp not compared': ('horizon.c', 'if (kept->pc == context->Pc && kept->sp == context->Sp)',
                        'if (kept->pc == context->Pc)'),
    'one ring for all threads': ('horizon.c', 'static __thread struct horizon_xmmguard_context horizon_xmmguard_kept'
                                 '[HORIZON_XMMGUARD_KEPT];\nstatic __thread unsigned int horizon_xmmguard_handed, '
                                 'horizon_xmmguard_pending;',
                                 'static struct horizon_xmmguard_context horizon_xmmguard_kept'
                                 '[HORIZON_XMMGUARD_KEPT];\nstatic unsigned int horizon_xmmguard_handed, '
                                 'horizon_xmmguard_pending;'),
    'the oldest kept one matched': ('horizon.c', '        kept = &horizon_xmmguard_kept[(horizon_xmmguard_handed - 1 - n) '
                                    '% HORIZON_XMMGUARD_KEPT];\n        if (!kept->pending) continue;\n        if',
                                    '        kept = &horizon_xmmguard_kept[(horizon_xmmguard_handed + n) % '
                                    'HORIZON_XMMGUARD_KEPT];\n        if (!kept->pending) continue;\n        if'),
    'a given up one still pending': ('horizon.c', '        if (kept->pending) horizon_xmmguard_drop( kept, '
                                     'XMMGUARD_ELSEWHERE );\n',
                                     '        if (kept->pending) horizon_xmmguard_count( XMMGUARD_ELSEWHERE, 1 );\n'),
    'q6-q8 from the wrong registers': ('horizon.c', '&ctx->fpu_gprs[6 + i]', '&ctx->fpu_gprs[5 + i]'),
    # 1. Only FEX's own frame is put back.
    "a handler's copy put back": ('horizon.c', '    own = (ULONG_PTR)context == found->frame;', '    own = 1;'),
    "v16-v31 in a handler's copy": ('horizon.c', '    vectors = own ? 32 : 16;', '    vectors = 32;'),
    # 2. Stale ones.
    'a frame written over still kept': ('horizon.c', '            horizon_xmmguard_drop( kept, XMMGUARD_OVERWRITTEN );',
                                        '            horizon_xmmguard_count( XMMGUARD_OVERWRITTEN, 0 );'),
    'only the same address written over': ('horizon.c', 'kept->frame < frame + size && frame < kept->frame + kept->size',
                                           'kept->frame == frame'),
    'one found changed still kept': ('horizon.c', '    found->pending = 0;\n    horizon_xmmguard_pending--;\n', ''),
    # 3. The switch.
    'xmm-guard=log puts back': ('horizon.c', '    restore = own && horizon_xmmguard_mode == HORIZON_XMMGUARD_RESTORE;',
                                '    restore = own;'),
    'xmm-guard=0 still keeps': ('horizon.c', '    return horizon_xmmguard_mode != HORIZON_XMMGUARD_OFF && '
                                'horizon_uses_fex();', '    return horizon_uses_fex();'),
    'xmm-guard=log read as on': ('runtime.c', '!strcasecmp( guard, "log" ) ? 1 :', '!strcmp( guard, "LOG" ) ? 1 :'),
    'xmm-guard=off read as on': ('runtime.c', '!strcmp( guard, "0" ) || !strcasecmp( guard, "off" ) ? 0 : 2;',
                                 '!strcmp( guard, "0" ) ? 0 : 2;'),
    'marker files swapped': ('runtime.c', '{ "no-xmm-guard.txt", "xmm-guard-log.txt" }',
                             '{ "xmm-guard-log.txt", "no-xmm-guard.txt" }'),
}
caught = 0
for name, (where, old, new) in mutants.items():
    assert files[where].count(old) == 1, f'mutant "{name}": not in {where} once'
    tree_name = 'mutant-' + re.sub(r'\W+', '-', name)
    rc, out = run(tree_name, dict(files, **{where: files[where].replace(old, new)}))
    if rc == 'build':
        sys.exit(f'FAIL: mutant "{name}" does not build:\n{out}')
    if rc == 0:
        print(f'MISSED: mutant "{name}" passes the test')
        continue
    caught += 1
    why = next((line for line in out.splitlines() if 'Assertion' in line or 'runtime error' in line), f'exit {rc}')
    print(f'mutant fails: {name} -- {why.strip()[-120:]}')
print(f'mutants caught: {caught} of {len(mutants)}')
if caught != len(mutants):
    sys.exit('FAIL: a mutant passed')
print(f'PASS check_xmm_guard ({work})')
