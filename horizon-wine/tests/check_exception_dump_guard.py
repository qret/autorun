#!/usr/bin/env python3
"""The guard above an exception slot's dump (horizon-wine/source/fex_exceptions.c,
FEX_DUMP_GUARD; dlls/ntdll/unix/horizon.c, horizon_check_exception_dump;


A slot's dump lies at the very bottom of its handler's stack (fex_context.S,
.Lsave), and a handler that ran past the stack would write over the saved
vector registers first: the thread would resume with them spoiled and every
other register right. The real fex_exceptions.c (with the stand-ins
check_swap_threads.py uses) and the real horizon_exception_context,
horizon_resume_exception and what they check with, from horizon.c, run on
the host:
 - a slot made at a thread's creation and one FEX takes for a thread of its
   own both carry the guard; the dump .Lsave writes leaves it whole, and a
   handled fault resumes with every saved register;
 - a write into the stack's last bytes above the dump is seen: the fault is
   neither resumed nor handed on as a context, the thread says
   "[EXC] handler stack overran the dump" and stops as at a fault nobody
   handles (STATUS_STACK_BUFFER_OVERRUN);
 - a nested fault's dump (.Lcapture: 4 KB or more above the slot's dump) and
   a dump without the slot's mark are not checked, and the nested dump's
   lowest place lies above the guard (fex_context.S).
Each of a few mutants must fail."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
root = horizon_wine.parent
texts = {
    'slots': (horizon_wine / 'source/fex_exceptions.c').read_text(),
    'horizon': (root / 'dlls/ntdll/unix/horizon.c').read_text(),
    'context': (horizon_wine / 'source/fex_context.S').read_text(),
}


def function(source, head):
    begin = source.index(head)
    brace = source.index('{', begin)
    depth, stop = 1, brace + 1
    while depth:
        depth += (source[stop] == '{') - (source[stop] == '}')
        stop += 1
    return source[begin:stop]


fixture = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* libnx's dump, as horizon.c reads it */
typedef union { uint64_t x; } CpuRegister;
typedef struct
{
    uint32_t error_desc, pad[3];
    CpuRegister cpu_gprs[29], fp, lr, sp, pc;
    uint64_t padding;
    unsigned __int128 fpu_gprs[32];
    uint32_t pstate, afsr0, afsr1, esr;
    CpuRegister far;
} ThreadExceptionDump;
_Static_assert( offsetof(ThreadExceptionDump, fpu_gprs) == 288 && offsetof(ThreadExceptionDump, far) == 0x330, "dump" );

/* arm64's CONTEXT, the fields horizon_exception_context fills */
typedef struct
{
    uint32_t ContextFlags, Cpsr;
    uint64_t X[29], Fp, Lr, Sp, Pc;
    unsigned __int128 V[32];
    uint32_t Fpcr, Fpsr;
} CONTEXT;
#define CONTEXT_ARM64 0x400000
#define CONTEXT_ARM64_FULL 0x400007
#define CONTEXT_ARM64_X18 0x400010
#define STATUS_STACK_BUFFER_OVERRUN 0xc0000409u
typedef int BOOL;

struct thread_data { void *teb; };
static struct thread_data thread_data = { (void *)0x7eb000 };
static struct thread_data *get_thread_data( void ) { return &thread_data; }
static unsigned int sleeps;
static void svcSleepThread( unsigned long long ns ) { (void)ns; sleeps++; }

static char trace[512];
static unsigned int crash_status, continued, restored, parked;
static CONTEXT continued_with;
static jmp_buf back;
void wine_nx_runtime_trace( const char *msg ) { snprintf( trace, sizeof(trace), "%s", msg ); }
void wine_nx_native_crash( unsigned int status, unsigned long long pc, unsigned long long address, const void *teb )
{
    (void)pc; (void)address;
    assert( teb == thread_data.teb );
    crash_status = status;
}
void wine_nx_crash_park( const void *teb ) { (void)teb; parked++; longjmp( back, 1 ); }
int wine_nx_fex_active = 1;
__attribute__((noreturn)) void wine_nx_fex_continue_context( const CONTEXT *context )
{
    continued++;
    continued_with = *context;
    longjmp( back, 1 );
}
__attribute__((noreturn)) static void horizon_restore_exception_context( ThreadExceptionDump *ctx ) { (void)ctx; restored++; longjmp( back, 1 ); }
__attribute__((noreturn)) static void horizon_restore_exception_context_x9( ThreadExceptionDump *ctx ) { (void)ctx; restored++; longjmp( back, 1 ); }
static int (*wine_nx_box64_is_translated_pc)( uint64_t pc );

HORIZON

/* What .Lsave writes: the whole dump, with its mark. */
static void save( ThreadExceptionDump *dump, unsigned int seed )
{
    unsigned int i;

    memset( dump, 0xa5, sizeof(*dump) );
    ((uint32_t *)dump)[1] = 0x3000000;  /* fpcr */
    ((uint32_t *)dump)[2] = 0x10;       /* fpsr */
    ((uint32_t *)dump)[3] = 0xfec0;
    for (i = 0; i < 29; i++) dump->cpu_gprs[i].x = seed + i;
    dump->pc.x = 0x7100001000ull + seed;
    for (i = 0; i < 32; i++) dump->fpu_gprs[i] = (unsigned __int128)(0x3ff8000000000000ull + i) << 64 | (seed + i);
    dump->far.x = 0x55aa;
    dump->esr = 0x92000047;
}

static void reset( void )
{
    trace[0] = 0;
    crash_status = continued = restored = parked = 0;
}

static int resumed( ThreadExceptionDump *dump )
{
    reset();
    if (!setjmp( back )) horizon_resume_exception( dump );
    return continued;
}

static int as_context( ThreadExceptionDump *dump )
{
    CONTEXT context;

    reset();
    if (!setjmp( back ))
    {
        horizon_exception_context( dump, &context );
        return 1;
    }
    return 0;
}

static void stopped( const char *what )
{
    if (!parked || continued || crash_status != STATUS_STACK_BUFFER_OVERRUN ||
        !strstr( trace, "[EXC] handler stack overran the dump at " ) ||
        !strstr( trace, "stopping the thread" ))
    {
        printf( "%s: not stopped (parked %u continued %u status %#x line \"%s\")\n", what, parked, continued,
                crash_status, trace );
        exit( 1 );
    }
}

static void check_slot( const char *how )
{
    struct fex_exception_slot *slot = get_slot();
    ThreadExceptionDump *dump, *nested, other;
    unsigned char *bottom;
    unsigned int i;

    assert( slot && slot->dump );
    dump = slot->dump;
    bottom = slot->dump;

    /* a handled fault: the dump .Lsave wrote, resumed with every register */
    save( dump, 0x100 );
    if (!resumed( dump ) || parked || restored || continued_with.Pc != dump->pc.x ||
        memcmp( continued_with.V, dump->fpu_gprs, sizeof(continued_with.V) ) || continued_with.X[3] != 0x103)
    {
        printf( "%s: a whole dump was not resumed as it was (continued %u parked %u)\n", how, continued, parked );
        exit( 1 );
    }
    assert( as_context( dump ) && !parked );

    /* a nested fault's dump, 4 KB above (.Lcapture), is not the slot's: not
     * checked, even with the slot's guard spoiled by the handler below it */
    nested = (ThreadExceptionDump *)(bottom + 0x1000);
    save( nested, 0x200 );
    bottom[0x3f8] ^= 1;
    assert( resumed( nested ) && continued_with.X[0] == 0x200 && !parked );
    /* ...but the slot's own dump is, when the outer handler resumes */
    resumed( dump );
    stopped( how );
    bottom[0x3f8] ^= 1;
    assert( resumed( dump ) );

    /* the handler's stack run down onto the dump: each place of the guard */
    for (i = 0x338; i < 0x400; i += 8)
    {
        unsigned char was = bottom[i];

        bottom[i] = (unsigned char)~was;
        if (i >= 0x340)
        {
            resumed( dump );
            stopped( how );
            assert( !as_context( dump ) );
            stopped( how );
        }
        bottom[i] = was;
    }
    assert( resumed( dump ) && as_context( dump ) );

    /* without FEX (a Box64 game: every thread has a slot) the dump
     * is restored straight from the slot: checked the same */
    wine_nx_fex_active = 0;
    assert( !resumed( dump ) && restored == 1 && !parked );
    bottom[0x3c0] ^= 0x10;
    resumed( dump );
    stopped( how );
    assert( !restored );
    bottom[0x3c0] ^= 0x10;
    wine_nx_fex_active = 1;

    /* a dump that is not the slot's (libnx's, a context made up for
     * NtContinue): restored as it was, nothing checked */
    memset( &other, 0, sizeof(other) );
    other.pc.x = 0x1234;
    assert( !resumed( &other ) && restored == 1 && !parked );
}

static void creation_entry( void *arg )
{
    (void)arg;
    check_slot( "a slot made with the thread" );
    wine_nx_fex_exception_detach();
}

static void *fex_thread( void *arg )
{
    (void)arg;
    assert( !get_slot() && !wine_nx_fex_exception_attach() );
    check_slot( "a slot FEX took for a thread of its own" );
    wine_nx_fex_exception_detach();
    return NULL;
}

int threadTlsAlloc( void (*destroy)(void *) )
{
    pthread_key_t key;
    return pthread_key_create( &key, destroy ) ? -1 : (int)key;
}
void *threadTlsGet( int key ) { return pthread_getspecific( key ); }
void threadTlsSet( int key, void *value ) { assert( !pthread_setspecific( key, value ) ); }
Result __real_threadCreate( Thread *t, ThreadFunc entry, void *arg, void *stack, size_t size, int priority, int core )
{
    (void)stack; (void)size; (void)priority; (void)core;
    *t = (Thread){ .entry = entry, .arg = arg };
    return 0;
}
Result __real_threadClose( Thread *t ) { return t->started ? pthread_join( t->native, NULL ) : 0; }
static void *run( void *arg )
{
    Thread *t = arg;
    t->entry( t->arg );
    return NULL;
}

int main( void )
{
    Thread thread;
    pthread_t native;

    assert( !__wrap_threadCreate( &thread, creation_entry, NULL, NULL, 16384, 0, 0 ) );
    thread.started = 1;
    assert( !pthread_create( &thread.native, NULL, run, &thread ) );
    assert( !__wrap_threadClose( &thread ) );
    assert( !pthread_create( &native, NULL, fex_thread, NULL ) && !pthread_join( native, NULL ) );
    puts( "dump guard: whole dumps resumed from both kinds of slot, an overrun stops the thread, "
          "nested and other dumps left alone" );
    return 0;
}
'''


def horizon_part(h):
    start = h.index('/* runtime.c: says why a parked thread stopped and ends the run. */')
    end = h.index('/* The other half of the restore below:', start)
    part = h[start:end]
    for name in ('static BOOL horizon_fex_exception(', 'static BOOL horizon_uses_fex('):
        if name not in part:
            part = function(h, name) + '\n' + part
    # what the test stands in for is declared in the fixture already
    part = re.sub(r'extern void wine_nx_fex_continue_context\([^;]*;\n', '', part)
    part = re.sub(r'extern int wine_nx_fex_active[^;]*;\n', '', part)
    part = re.sub(r'extern int wine_nx_box64_is_translated_pc[^;]*;\n', '', part)
    part = part.replace(' __attribute__((weak))', '')
    return part


def error(t, name):
    # The nested dump's lowest place (.Lcapture) lies above the guard.
    m = re.search(r'    sub x5, x5, #(0x[0-9a-f]+)\n    and x5, x5, #-16\n    add x6, x3, #(0x[0-9a-f]+)\n'
                  r'    cmp x5, x6\n    b\.lo \.Loriginal\n', t['context'])
    end = re.search(r'#define FEX_DUMP_GUARD_END\s+(0x[0-9a-f]+)', t['slots'])
    if not m or not end or int(m.group(2), 16) < int(end.group(1), 16):
        return 'a nested dump may lie on the guard'
    # Both places a slot's dump is allocated fill its guard.
    allocs = re.findall(r'if \(!\(slot->dump = malloc\( FEX_EXCEPTION_STACK \+ 0x400 \)\)\) break;\n(.*)\n', t['slots'])
    if len(allocs) != 2 or any('fex_dump_guard_fill( slot->dump );' not in line for line in allocs):
        return 'a slot is made without its guard'
    source = t['slots'].replace('__asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );', 'tls = (uintptr_t)pthread_self();')
    program = source + fixture.replace('HORIZON', horizon_part(t['horizon']))
    with tempfile.TemporaryDirectory(prefix='autorun-dump-guard-', dir=os.environ.get('TMPDIR')) as directory:
        unit = Path(directory) / 'guard.c'
        binary = Path(directory) / 'guard'
        unit.write_text(program)
        built = subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-pthread', '-Wall', '-Wextra', '-Werror',
                                '-Wno-unused-function', '-Wno-pointer-bool-conversion', '-Wno-address', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                                '-I' + str(horizon_wine / 'tests/swap_threads'), str(unit), '-o', str(binary)],
                               capture_output=True, text=True)
        if built.returncode:
            return 'build: ' + built.stderr[-1500:]
        ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
        if ran.returncode:
            return 'run: ' + (ran.stdout + ran.stderr).strip()[-600:]
        print(ran.stdout.strip())
    return None


problem = error(texts, 'real')
if problem:
    sys.exit('FAIL: ' + problem)

mutants = {
    'resumed unchecked': ('horizon', '    horizon_check_exception_dump( ctx );\n#ifdef WINE_NX_SWAP_POC', '#ifdef WINE_NX_SWAP_POC'),
    'handed on unchecked': ('horizon', '    horizon_check_exception_dump( dump );\n    memset( context, 0, sizeof(*context) );',
                            '    memset( context, 0, sizeof(*context) );'),
    'a spoiled guard resumed': ('horizon', '        horizon_dump_overran( dump );\n}', '        return;\n}'),
    'only a mark-less dump checked': ('horizon', "if (((const unsigned int *)dump)[3] == 0xfec0 && wine_nx_fex_exception_dump_intact",
                                      "if (((const unsigned int *)dump)[3] != 0xfec0 && wine_nx_fex_exception_dump_intact"),
    'no guard at creation': ('slots', '        fex_dump_guard_fill( slot->dump );\n        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;\n'
                             '        __atomic_store_n( &slot_from_fex[i], 0',
                             '        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;\n'
                             '        __atomic_store_n( &slot_from_fex[i], 0'),
    'no guard when FEX takes a thread': ('slots', '        fex_dump_guard_fill( slot->dump );\n'
                                         '        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;\n'
                                         '        if ((error = set_slot( slot )))',
                                         '        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;\n'
                                         '        if ((error = set_slot( slot )))'),
    'the guard is not compared': ('slots', 'if (*word != (FEX_DUMP_GUARD ^ (uintptr_t)word)) return 0;', 'if (0) return 0;'),
    'a nested dump checked': ('slots', ' || dump != slot->dump) return 1;', ') return 1;'),
    'the guard on the dump': ('slots', '#define FEX_DUMP_GUARD_START 0x340', '#define FEX_DUMP_GUARD_START 0x330'),
    'the guard short of the stack': ('slots', '#define FEX_DUMP_GUARD_END   0x400', '#define FEX_DUMP_GUARD_END   0x380'),
    'a nested dump on the guard': ('context', '    add x6, x3, #0x1000\n', '    add x6, x3, #0x380\n'),
}
caught = 0
for i, (name, (key, old, new)) in enumerate(mutants.items()):
    assert texts[key].count(old) == 1, (name, texts[key].count(old))
    mutated = dict(texts)
    mutated[key] = texts[key].replace(old, new)
    why = error(mutated, f'mutant{i}')
    if why is None:
        sys.exit('FAIL: mutant survived: ' + name)
    if why.startswith('build:') and name != 'the guard on the dump':
        sys.exit(f'FAIL: mutant "{name}" does not build: {why}')
    print(f'caught: {name} -- {why.splitlines()[-1][:150]}')
    caught += 1
print('PASS exception dump guard (%d mutants caught)' % caught)
