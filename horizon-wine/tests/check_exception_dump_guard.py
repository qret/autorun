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
   lowest place lies above the guard (fex_context.S);
 - a guard lost after the last check (the tail of a delivery runs on the
   handler's stack once the registers are back) is said on the next fault's
   entry (__libnx_exception_handler, horizon_rearm_exception_dump: "[EXC]
   handler stack ran over the dump's guard") and set again; that fault is
   resumed whole. A loss while a fault is handled still stops the thread; a
   nested fault's entry never sets the outer guard again; a dump not the
   slot's and a thread without a slot are left alone
   as well). The entry's first steps are taken from the handler itself, and every
   resume in it (Box64's call-ret one too) goes through a check.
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
unsigned int wine_nx_thread_self_tid( void ) { return 0x104; }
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
#define horizon_count_fault_slot( ctx ) ((void)(ctx))

HORIZON

ENTRY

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
    dump->padding = 3;  /* the counter's ticks over the entry's vector stores */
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

/* After an entry that found the guard lost: set again, the thread going on,
 * and the line said for the first 8 such entries, then the 16th, 32nd... */
static unsigned int rearms;
static void said_again( const char *how, const ThreadExceptionDump *dump )
{
    char want[64], count[32];
    int said;

    rearms++;
    said = rearms <= 8 || !(rearms & (rearms - 1));
    snprintf( want, sizeof(want), "at %p after", (const void *)dump );
    snprintf( count, sizeof(count), "guard set again (%u)", rearms );
    if (said ? !strstr( trace, "[EXC] handler stack ran over the dump's guard " ) || !strstr( trace, want ) ||
               !strstr( trace, count )
             : trace[0] != 0)
    {
        printf( "%s: entry %u after a lost guard: line \"%s\", %s\n", how, rearms, trace,
                said ? "not said as it should be" : "said out of turn" );
        exit( 1 );
    }
    if (parked || crash_status || !wine_nx_fex_exception_dump_intact( dump ))
    {
        printf( "%s: a guard lost before the fault was not set again (parked %u)\n", how, parked );
        exit( 1 );
    }
}

/* A fault's entry: the handler's first steps, then nothing said. */
static void entered( ThreadExceptionDump *dump, int said )
{
    reset();
    if (!setjmp( back )) handler_entry( dump );
    if (!said && trace[0])
    {
        printf( "entry said \"%s\"\n", trace );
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

    /* the guard lost after the last check, by the tail of a delivery: the
     * next fault says so on entry, sets it again and is resumed whole */
    bottom[0x3a0] ^= 4;
    save( dump, 0x300 );
    entered( dump, 1 );
    said_again( how, dump );
    if (!resumed( dump ) || parked || continued_with.X[3] != 0x303 ||
        memcmp( continued_with.V, dump->fpu_gprs, sizeof(continued_with.V) ))
    {
        printf( "%s: the fault after a lost guard was not resumed whole (parked %u)\n", how, parked );
        exit( 1 );
    }
    /* every place of the guard */
    for (i = 0x340; i < 0x400; i += 8)
    {
        bottom[i + 3] ^= 0x80;
        save( dump, 0x310 );
        entered( dump, 1 );
        said_again( how, dump );
        assert( resumed( dump ) && !parked );
    }
    /* a whole guard: nothing said */
    save( dump, 0x320 );
    entered( dump, 0 );
    assert( resumed( dump ) );

    /* switched out before the entry's vector stores (an old kernel's window,
     * fex_context.S): said on entry, the fault resumed whole */
    save( dump, 0x324 );
    dump->padding = 200;
    entered( dump, 1 );
    /* the handler leaves its lines; the log's flusher says them */
    if (strstr( trace, "[EXC] the fault's entry stopped" ))
    {
        printf( "%s: a line said inside the fault handler: \"%s\"\n", how, trace );
        exit( 1 );
    }
    wine_nx_fex_window_drain();
    if (!strstr( trace, "[EXC] the fault's entry stopped for 10.4 us before its vector registers were saved, pc=0x7100001324 tid 0104:" ) ||
        !strstr( trace, "Atmosphere 1.12.2" ) || !resumed( dump ) || parked)
    {
        printf( "%s: a switch in the entry's window: line \"%s\" (parked %u)\n", how, trace, parked );
        exit( 1 );
    }
    /* a resume that loaded the vector registers again: said once */
    wine_nx_fex_vector_reloads++;
    save( dump, 0x328 );
    entered( dump, 1 );
    wine_nx_fex_window_drain();
    if (!strstr( trace, "[EXC] a resume loaded the vector registers again" ))
    {
        printf( "%s: a reload not said: \"%s\"\n", how, trace );
        exit( 1 );
    }
    save( dump, 0x32c );
    entered( dump, 0 );

    /* lost while this fault is handled: stopped, as before */
    save( dump, 0x330 );
    entered( dump, 0 );
    bottom[0x3e8] ^= 1;
    resumed( dump );
    stopped( how );
    bottom[0x3e8] ^= 1;

    /* lost by the outer handler, then a nested fault: its entry leaves the
     * outer guard alone, and the outer resume stops */
    save( dump, 0x340 );
    entered( dump, 0 );
    bottom[0x3f0] ^= 2;
    save( nested, 0x350 );
    entered( nested, 0 );
    assert( !wine_nx_fex_exception_dump_intact( dump ) );
    assert( resumed( nested ) && continued_with.X[0] == 0x350 && !parked );
    resumed( dump );
    stopped( how );
    bottom[0x3f0] ^= 2;

    /* without FEX (a Box64 game): the same on entry, restored straight */
    wine_nx_fex_active = 0;
    bottom[0x358] ^= 8;
    save( dump, 0x360 );
    entered( dump, 1 );
    said_again( how, dump );
    assert( !resumed( dump ) && restored == 1 && !parked );
    wine_nx_fex_active = 1;

    /* a dump that is not the slot's, with the mark: nothing on entry */
    save( &other, 0x370 );
    entered( &other, 0 );
    assert( wine_nx_fex_exception_dump_intact( dump ) );
}

/* A thread without a slot faults on libnx's dump: nothing on entry. */
static void *slotless_thread( void *arg )
{
    static ThreadExceptionDump shared;

    (void)arg;
    assert( !get_slot() );
    save( &shared, 0x400 );
    entered( &shared, 0 );
    assert( !parked && !crash_status );
    return NULL;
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
    assert( !pthread_create( &native, NULL, slotless_thread, NULL ) && !pthread_join( native, NULL ) );
    puts( "dump guard: whole dumps resumed from both kinds of slot, an overrun stops the thread, "
          "nested and other dumps left alone; a guard lost after the last check said and set again on the "
          "next fault's entry, never by a nested one" );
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


RESUMES = r'horizon_(resume_exception|exception_context|restore_exception_context\w*|check_exception_dump)\('


def handler_entry(h):
    # __libnx_exception_handler from wine_nx_kernel_enter up to the first
    # line that resumes, hands on or checks the dump: the fault's entry.
    body = function(h, 'void __libnx_exception_handler( ThreadExceptionDump *ctx )')
    mark = '    wine_nx_kernel_enter( NULL );\n'
    if mark not in body:
        return None, body
    steps = []
    for line in body[body.index(mark) + len(mark):].splitlines(True):
        if re.search(RESUMES, line):
            break
        steps.append(line)
    return 'static void handler_entry( ThreadExceptionDump *ctx )\n{\n' + ''.join(steps) + '}\n', body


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
    entry, body = handler_entry(t['horizon'])
    if not entry:
        return 'the handler has no entry steps'
    # Every resume straight from the dump in the handler is checked first
    # (Box64's call-ret one included), so a guard found lost on entry was
    # lost after its registers had gone back.
    for before in re.findall(r'\n([^\n]*)\n[^\n]*horizon_restore_exception_context(?:_x9)?\( ctx \);', body):
        if 'horizon_check_exception_dump( ctx );' not in before:
            return 'the handler resumes a dump unchecked: ' + before.strip()
    source = t['slots'].replace('__asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );', 'tls = (uintptr_t)pthread_self();')
    source = source.replace('#include "fex_window_tally.h"\n', (horizon_wine / 'source/fex_window_tally.h').read_text())
    program = source + fixture.replace('HORIZON', horizon_part(t['horizon'])).replace('ENTRY', entry)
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
    # a guard lost after the last check
    'no look at the guard on entry': ('horizon', '    horizon_rearm_exception_dump( ctx );\n    horizon_count_fault_slot( ctx );\n',
                                      '    horizon_count_fault_slot( ctx );\n'),
    'the guard not set again': ('slots', '    fex_dump_guard_fill( slot->dump );\n    return 1;\n', '    return 1;\n'),
    'a nested entry sets the outer guard again': (
        'slots', '    if (fex_exception_dump_intact( dump )) return 0;\n'
                 '    if (slot_key < 0 || !(slot = get_slot()) || dump != slot->dump) return 0;\n',
        '    (void)dump;\n'
        '    if (slot_key < 0 || !(slot = get_slot()) || fex_exception_dump_intact( slot->dump )) return 0;\n'),
    'the lost guard not said': ('horizon', '              "gone back; guard set again (%u)", (const void *)dump, count );\n'
                                '    wine_nx_runtime_trace( buf );\n',
                                '              "gone back; guard set again (%u)", (const void *)dump, count );\n'),
    'a lost guard stops the next fault': ('horizon', '    count = __atomic_add_fetch( &rearmed, 1, __ATOMIC_RELAXED );\n',
                                          '    horizon_dump_overran( dump );\n'
                                          '    count = __atomic_add_fetch( &rearmed, 1, __ATOMIC_RELAXED );\n'),
    'Box64\'s call-ret resume unchecked': ('horizon', '            horizon_check_exception_dump( ctx );\n'
                                           '            horizon_restore_exception_context_x9( ctx );\n',
                                           '            horizon_restore_exception_context_x9( ctx );\n'),
    # an old kernel's window (fex_context.S)
    'no look at the window on entry': ('slots', '    fex_exception_window_check( dump );\n', ''),
    'the window line never said': ('slots', '    if (ticks > FEX_WINDOW_TICKS)\n', '    if (0)\n'),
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
