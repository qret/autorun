#!/usr/bin/env python3
"""[XMMGUARD] (dlls/ntdll/unix/horizon.c): a context handed out with an
exception (call_user_exception_dispatcher) and continued as it was
(NtContinueEx) comes back with the vector registers it was handed out with.

Mewgenics found xmm6 zeroed in frames that never wrote it after loading it,
on threads that had been handed faults just before.
Most of those faults are FEX's own lazy commits, which continue the native
context they were given (ResetToConsistentState -> NtContinueNative).

Runs the guard as it is in the source, with stand-ins for the TEB and the log:
a context whose pc, sp and general registers come back as they went gets its
vector registers back and the change is said; one continued elsewhere or with
other general registers is left alone; v16-v31 only when the context came back
whole (not through an x64 context); nested exceptions, the ring of kept
contexts and another thread's context. Also the low halves of q6-q8 in the
"[EXC] fault N to the program" line, and the call sites. Then makes sure each
of a few mutants fails it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
server = (root / 'dlls/ntdll/unix/server.c').read_text()
process = (root / 'dlls/ntdll/unix/process.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='xmm-guard-'))


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


def pieces(text):
    start = text.index('#define HORIZON_XMMGUARD_KEPT')
    end = text.index('int horizon_xmmguard_report( char *line, size_t size )', start)
    guard = text[start:end] + function(text, 'int horizon_xmmguard_report( char *line, size_t size )')
    trace = function(text, 'static void horizon_trace_program_fault( const ThreadExceptionDump *ctx')
    return guard, trace


# The call sites: every context handed out is kept, every one continued is
# shown to the guard first -- before NtContinueEx waits for a suspend, which
# may change it on purpose -- and the counts are written.
dispatcher = signal[signal.index('NTSTATUS call_user_exception_dispatcher( struct thread_data *data'):]
dispatcher = dispatcher[:dispatcher.index('\n}\n')]
assert dispatcher.index('horizon_xmmguard_deliver( context );') < \
    dispatcher.index('return signal_set_full_context( &resume );'), 'the context handed out is not kept'
cont = server[server.index('NTSTATUS WINAPI NtContinueEx( CONTEXT *context, KCONTINUE_ARGUMENT *args )'):]
cont = cont[:cont.index('\n}\n')]
assert cont.index('horizon_xmmguard_continue( context );') < cont.index('wait_suspend( context );') < \
    cont.index('return signal_set_full_context( context );'), 'NtContinueEx does not show the context to the guard'
assert 'horizon_xmmguard_report( guard, sizeof(guard) )' in runtime, 'the counts are not written every ten seconds'
assert 'horizon_xmmguard_report( traps, sizeof(traps) )' in process, 'the counts are not written at the end'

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
    CONTEXT handed, back;

    (void)arg;
    test_teb.ClientId.UniqueThread = (void *)0x38;
    make( &handed, 0x7dc82f9ea8ull, 0x7f36f70000ull, 7 );
    horizon_xmmguard_deliver( &handed );
    give_turn( 1 );
    wait_turn( 2 );
    back = handed;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &handed, 0, 32 ) && "another thread's context was put back" );
    give_turn( 3 );
    return NULL;
}

int main( void )
{
    CONTEXT handed, back, outer, inner;
    pthread_t thread;
    char line[200];
    unsigned int i, restored;

    test_teb.ClientId.UniqueThread = (void *)0x98;

    /* FEX's lazy commit: the native context comes back whole, but xmm6,
     * xmm8 and a temporary of the translated code with other values. */
    make( &handed, 0x7dc82f9ea8ull, 0x7f36f70000ull, 1 );
    horizon_xmmguard_deliver( &handed );
    back = handed;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    memset( &back.V[8], 0, sizeof(back.V[8]) );
    back.V[20].Low ^= 1;
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &handed, 0, 32 ) && "the vector registers were not put back" );
    assert( strstr( logged, "[XMMGUARD] tid=0098 pc=0x7dc82f9ea8 sp=0x7f36f70000 restored v6: was "
                            "3f8000003f8000003f8000003f800000 would be 00000000000000000000000000000000; v8: was " ) );
    assert( strstr( logged, " 3 differed (mask 0x100140 of 32) (1)" ) );
    assert( counts( XMMGUARD_RESTORED ) == 1 && counts( XMMGUARD_RESTORED_REGS ) == 3 );
    assert( counts( XMMGUARD_COMPARED ) == 1 );
    printf( "a context continued as it was gets back xmm6, xmm8 and v20, and says so\n" );

    /* Through an x64 context (a handler of the program): x13, x14, x23, x24,
     * x28 and v16-v31 come back zero; only v0-v15 are compared. */
    make( &handed, 0x7fffc374dcull, 0x7f36f6fd70ull, 2 );
    horizon_xmmguard_deliver( &handed );
    back = handed;
    back.X[13] = back.X[14] = back.X[18] = back.X[23] = back.X[24] = back.X[28] = 0;
    memset( &back.V[16], 0, 16 * sizeof(back.V[0]) );
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &handed, 0, 16 ) && "xmm6 was not put back after an x64 context" );
    for (i = 16; i < 32; i++) assert( !back.V[i].Low && !back.V[i].High && "v16-v31 put back after an x64 context" );
    assert( counts( XMMGUARD_RESTORED ) == 2 && counts( XMMGUARD_RESTORED_REGS ) == 4 );
    /* x13, x14, x23, x24 and x28 zero when handed out: nothing tells the x64
     * context from a whole one, and v16-v31 are not compared. */
    make( &handed, 0x7fffc374e0ull, 0x7f36f6fd70ull, 12 );
    handed.X[13] = handed.X[14] = handed.X[23] = handed.X[24] = handed.X[28] = 0;
    horizon_xmmguard_deliver( &handed );
    back = handed;
    memset( &back.V[16], 0, 16 * sizeof(back.V[0]) );
    horizon_xmmguard_continue( &back );
    for (i = 16; i < 32; i++) assert( !back.V[i].Low && !back.V[i].High && "v16-v31 put back, x23 and x28 zero" );
    assert( counts( XMMGUARD_RESTORED ) == 2 && counts( XMMGUARD_COMPARED ) == 3 );
    printf( "through an x64 context only v0-v15 are compared\n" );

    /* The same registers: compared, nothing said. */
    make( &handed, 0x7dc7a00864ull, 0x7fffc10000ull, 3 );
    horizon_xmmguard_deliver( &handed );
    back = handed;
    i = lines;
    horizon_xmmguard_continue( &back );
    assert( lines == i && counts( XMMGUARD_COMPARED ) == 4 && counts( XMMGUARD_RESTORED ) == 2 );

    /* Continued elsewhere -- another pc, or another sp -- is left alone. */
    horizon_xmmguard_deliver( &handed );
    back = handed;
    back.Pc += 4;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && "a context continued at another pc was changed" );
    back = handed;
    back.Sp += 0x10;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && "a context continued at another sp was changed" );
    /* At its pc and sp but with other general registers: counted, left alone. */
    back = handed;
    back.X[0] = 0;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && "a context with other general registers was changed" );
    assert( counts( XMMGUARD_CHANGED ) == 1 && counts( XMMGUARD_RESTORED ) == 2 );
    back = handed;
    back.Lr = 0;
    horizon_xmmguard_deliver( &handed );
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && "a context with another lr was changed" );
    assert( counts( XMMGUARD_CHANGED ) == 2 );
    printf( "another pc, sp or general register: left alone, counted\n" );

    /* Nested: the inner one comes back first, then the outer, each with its
     * own registers; one handed out inside a handler that ended elsewhere
     * is counted when the outer comes back. */
    make( &outer, 0x140a2fe9cull, 0x48d9d2f8e0ull, 4 );
    make( &inner, 0x140a2fe9cull, 0x48d9d2f8e0ull, 5 );
    horizon_xmmguard_deliver( &outer );
    horizon_xmmguard_deliver( &inner );
    back = inner;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &inner, 0, 32 ) && "the inner context got other registers" );
    back = outer;
    memset( &back.V[7], 0, sizeof(back.V[7]) );
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &outer, 0, 32 ) && "the outer context got other registers" );
    restored = counts( XMMGUARD_RESTORED );
    assert( restored == 4 );
    i = counts( XMMGUARD_ELSEWHERE );
    make( &inner, 0x7fffc38648ull, 0x7f36f6fcc0ull, 6 );
    horizon_xmmguard_deliver( &outer );
    horizon_xmmguard_deliver( &inner );
    back = outer;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &outer, 0, 32 ) && "the outer context past an inner one was not put back" );
    assert( counts( XMMGUARD_ELSEWHERE ) >= i + 1 );
    /* That inner one is gone: coming back now it is not compared. */
    back = inner;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && "a context already given up was put back" );
    printf( "nested exceptions: each its own registers\n" );

    /* The ring: the oldest of more than HORIZON_XMMGUARD_KEPT is given up. */
    i = counts( XMMGUARD_ELSEWHERE );
    make( &handed, 0x7dc7ab588cull, 0x7f36f70000ull, 8 );
    horizon_xmmguard_deliver( &handed );
    for (restored = 0; restored < HORIZON_XMMGUARD_KEPT; restored++)
    {
        make( &back, 0x7dc7ab0000ull + restored * 4, 0x7f36f70000ull, 9 );
        horizon_xmmguard_deliver( &back );
    }
    back = handed;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low && counts( XMMGUARD_ELSEWHERE ) > i );

    /* Not a full context: not looked at. */
    make( &handed, 0x7dc7ab9000ull, 0x7f36f70000ull, 10 );
    horizon_xmmguard_deliver( &handed );
    back = handed;
    back.ContextFlags = 0x400002;
    memset( &back.V[6], 0, sizeof(back.V[6]) );
    horizon_xmmguard_continue( &back );
    assert( !back.V[6].Low );

    /* Another thread at the same pc and sp, kept and continued in between. */
    pthread_create( &thread, NULL, other_thread, NULL );
    wait_turn( 1 );
    make( &handed, 0x7dc82f9ea8ull, 0x7f36f70000ull, 11 );
    horizon_xmmguard_deliver( &handed );
    give_turn( 2 );
    wait_turn( 3 );
    back = handed;
    memset( &back.V[8], 0, sizeof(back.V[8]) );
    horizon_xmmguard_continue( &back );
    assert( same_vectors( &back, &handed, 0, 32 ) && "this thread got another thread's registers" );
    pthread_join( thread, NULL );
    assert( strstr( logged, "[XMMGUARD] tid=0038 " ) );
    printf( "another thread's context does not stand in for this one\n" );

    assert( horizon_xmmguard_report( line, sizeof(line) ) );
    printf( "%s\n", line );
    assert( strstr( line, "[XMMGUARD] snapshots=" ) && strstr( line, " restored=" ) && strstr( line, " changed=2 " ) );

    /* Without FEX: nothing kept, no line. */
    fex_on = 0;
    i = counts( XMMGUARD_SNAPSHOTS );
    horizon_xmmguard_deliver( &handed );
    assert( counts( XMMGUARD_SNAPSHOTS ) == i && !horizon_xmmguard_report( line, sizeof(line) ) );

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
    }
    printf( "the fault line says q6-q8\n" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    guard, trace = pieces(text)
    (tree / 'test.c').write_text(fixture + guard + trace + test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-Wno-unused-function', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-pthread', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return 'build', built.stderr
    ran = subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    return ran.returncode, ran.stdout + ran.stderr


rc, out = run('original', source)
print(out, end='')
if rc != 0:
    sys.exit(f'FAIL: the guard test does not pass ({rc})')

mutants = {
    'nothing put back': ('    for (i = 0; i < vectors; i++)\n        if (mask & (1u << i)) memcpy( &context->V[i], '
                         'found->v[i], sizeof(found->v[i]) );\n', ''),
    'general registers not compared': ('    if (!horizon_xmmguard_same_gprs( found, context ))\n',
                                       '    if (0)\n'),
    'lr not compared': ('    return kept->fp == context->Fp && kept->lr == context->Lr;',
                        '    return kept->fp == context->Fp;'),
    'sp not compared': ('if (kept->pc == context->Pc && kept->sp == context->Sp)', 'if (kept->pc == context->Pc)'),
    'one ring for all threads': ('static __thread struct horizon_xmmguard_context horizon_xmmguard_kept'
                                 '[HORIZON_XMMGUARD_KEPT];\nstatic __thread unsigned int horizon_xmmguard_handed, '
                                 'horizon_xmmguard_pending;',
                                 'static struct horizon_xmmguard_context horizon_xmmguard_kept'
                                 '[HORIZON_XMMGUARD_KEPT];\nstatic unsigned int horizon_xmmguard_handed, '
                                 'horizon_xmmguard_pending;'),
    'v16-v31 after an x64 context': ('        if (kept->x[native[i]] != context->X[native[i]]) return 16;\n', ''),
    'v16-v31 with x23 and x28 zero': ('    return any ? 32 : 16;', '    return any ? 32 : 32;'),
    'the oldest kept one matched': ('        kept = &horizon_xmmguard_kept[(horizon_xmmguard_handed - 1 - n) % '
                                    'HORIZON_XMMGUARD_KEPT];\n        if (!kept->pending) continue;\n        if',
                                    '        kept = &horizon_xmmguard_kept[(horizon_xmmguard_handed + n) % '
                                    'HORIZON_XMMGUARD_KEPT];\n        if (!kept->pending) continue;\n        if'),
    'a given up one still pending': ('        kept->pending = 0;\n        horizon_xmmguard_pending--;\n        '
                                     'ended++;\n', '        ended++;\n'),
    'q6-q8 from the wrong registers': ('&ctx->fpu_gprs[6 + i]', '&ctx->fpu_gprs[5 + i]'),
}
caught = 0
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, f'mutant "{name}": not in horizon.c once'
    tree_name = 'mutant-' + re.sub(r'\W+', '-', name)
    rc, out = run(tree_name, source.replace(old, new))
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
