#!/usr/bin/env python3
"""The registers of a fault the program gets (dlls/ntdll/unix/horizon.c,
horizon_trace_fault_registers) and of the one it ends on
(horizon_report_unhandled_fault, from NtTerminateProcess).

A run of Mewgenics: each new thread reads a few addresses far below its
sp, inside its own stack's reservation, and handles the faults; they took
all six dumps, and the fault the game ended on, in Wine's heap, came with
none. A fault in memory reserved and not
committed, or in a page the kernel lets nothing touch, is a probe now: kept,
not written. Every fault is kept with its registers, and the thread that
ends the program on an exception's status gets its last ones written.

Runs that part of horizon.c as it is in the source, with stand-ins for the
kernel, the mappings and the log, on an earlier run's faults, then makes sure
each of a few mutants fails it."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
process = (root / 'dlls/ntdll/unix/process.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

start = source.index('#define HORIZON_FAULT_DUMPS 6')
end = source.index('static void horizon_trace_program_fault( const ThreadExceptionDump *ctx')
part = source[start:end]

# NtTerminateProcess(self) says the unhandled fault before the process goes.
terminate = process[process.index('NTSTATUS WINAPI NtTerminateProcess( HANDLE handle, LONG exit_code )'):]
assert terminate.index('wine_nx_runtime_trace( buf );') < \
    terminate.index('horizon_report_unhandled_fault( HandleToULong( NtCurrentTeb()->ClientId.UniqueThread ),') < \
    terminate.index('wine_nx_leave_process( "the program terminated itself" )'), \
    'NtTerminateProcess does not say the unhandled fault before the process goes'

fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int BOOL;
typedef uint32_t u32;
#define TRUE 1
#define FALSE 0
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define R_FAILED(rc) ((rc) != 0)
#define HandleToULong(h) ((unsigned long)(uintptr_t)(h))
typedef struct { unsigned long long x; } reg64;
typedef struct
{
    u32 error_desc;
    reg64 cpu_gprs[29], fp, lr, sp, pc;
    u32 esr;
    reg64 far;
} ThreadExceptionDump;
typedef struct { unsigned long long addr, size; u32 type, attr, perm, ipc_refcount, device_refcount; } MemoryInfo;
typedef struct { struct { void *UniqueProcess, *UniqueThread; } ClientId; } TEB;

static char logged[1 << 21];
static void wine_nx_runtime_trace( const char *line )
{
    size_t used = strlen( logged );

    assert( used + strlen( line ) + 2 < sizeof(logged) );
    strcpy( logged + used, line );
    strcat( logged + used, "\n" );
}

/* The mappings and the kernel as an earlier run showed them for each address. */
static const char *test_state( unsigned long long addr )
{
    if (addr >= 0x7e00000000ull && addr < 0x8000000000ull) return (addr & 0xffff) >= 0x5000 ? "reserved, not committed" : "mapped";
    if (addr >= 0x5000000000ull && addr < 0x5100000000ull) return "given up";
    return "nothing mapped there";
}
static const char *horizon_fault_mapping_state( uintptr_t addr, unsigned long long *start, unsigned long long *end )
{
    *start = addr & ~0xffffull;
    *end = *start + 0x10000;
    return test_state( addr );
}
static u32 svcQueryMemory( MemoryInfo *info, u32 *page_info, unsigned long long addr )
{
    const char *state = test_state( addr );

    memset( info, 0, sizeof(*info) );
    *page_info = 0;
    info->addr = addr & ~0xfffull;
    info->size = 0x1000;
    /* a guard page: mapped, no permission; given up: mapped, read-write */
    if (!strcmp( state, "mapped" )) info->type = 8;
    else if (!strcmp( state, "given up" )) { info->type = 8; info->perm = 3; }
    return 0;
}
static int horizon_page_history( uintptr_t addr, char *line, size_t size ) { return 0; }

PART

static TEB tebs[0x200];
static u32 fault_esr = 0x92000006;   /* a data abort, a read */
static void fault( unsigned int tid, unsigned long long far, unsigned long long sp, unsigned long long pc,
                   unsigned long long rax )
{
    ThreadExceptionDump ctx;
    unsigned int i;

    memset( &ctx, 0, sizeof(ctx) );
    for (i = 0; i < 29; i++) ctx.cpu_gprs[i].x = 0x1000 * tid + i;
    ctx.cpu_gprs[8].x = rax;
    ctx.far.x = far;
    ctx.sp.x = sp;
    ctx.pc.x = pc;
    ctx.lr.x = pc + 4;
    ctx.fp.x = 0xc4dff050;
    ctx.esr = fault_esr;
    tebs[tid].ClientId.UniqueThread = (void *)(uintptr_t)tid;
    horizon_trace_fault_registers( &ctx, &tebs[tid] );
}

static const char *mark;
static void begin( void ) { mark = logged + strlen( logged ); }
static int count( const char *what )
{
    int n = 0;
    const char *at;

    for (at = mark; (at = strstr( at, what )); at++) n++;
    return n;
}
static void say( const char *what )
{
    if (!strstr( mark, what ))
    {
        fprintf( stderr, "missing in the log: %s\n--- log since the step ---\n%s\n", what, mark );
        exit( 1 );
    }
}
static void say_not( const char *what )
{
    if (strstr( mark, what ))
    {
        fprintf( stderr, "in the log, and should not be: %s\n--- log since the step ---\n%s\n", what, mark );
        exit( 1 );
    }
}

int main( void )
{
    unsigned int i;

    /* The probes of new threads, far below their sp, in their
     * stacks' reservations and guard pages -- none written now... */
    begin();
    fault( 0x2c, 0x7f9dc6f758, 0x7fc828fd70, 0x7fffc374c4, 0x1f75 );
    fault( 0x2c, 0x7f9dc5f120, 0x7fc8290000, 0x3afe5c376c, 1 );
    fault( 0x2c, 0x7f9dc54df0, 0x7fc8290000, 0x3afe0b588c, 2 );
    fault( 0x2c, 0x7f9dc52320, 0x7fc8290000, 0x3afe0b808c, 3 );
    fault( 0x30, 0x7f9386f758, 0x7fc81bfd70, 0x7fffc374c4, 4 );
    fault( 0x2c, 0x7f9dc51de0, 0x7fc828fcc0, 0x7fffc38630, 5 );
    for (i = 0; i < 40; i++) fault( 0x34 + 4 * (i % 8), 0x7f00006000 + 0x100000ull * i, 0x7fc0000000, 0x7fffc374c4, i );
    /* ...and one at a guard page near its sp, as before: not even kept */
    fault( 0x44, 0x7ff2125528, 0x7ff255fd70, 0x7fffc374c4, 6 );
    say_not( "[EXC]" );

    /* ...so the fault the game ended on, in Wine's heap, has its registers. */
    fault( 0x98, 0x2042fe0030, 0xcd5af9b0, 0x18009b88c, 0x2042fe0000 );
    say( "[EXC] tid=0098 fault at 2042fe0030: nothing mapped there [2042fe0000-2042ff0000]; kernel type=0 attr=0 perm=0" );
    say( "[EXC] tid=0098 x86 rax=2042fe0000 rcx=98000 rdx=98001 rbx=9801b rbp=c4dff050 " );
    say( "[EXC] tid=0098 pc=18009b88c lr=18009b890 sp=cd5af9b0 x0=98000 " );
    say( " x28=9801c" );
    /* the exception goes on and probes again before it ends the program */
    fault( 0x98, 0x7f68656840, 0x7fc0000000, 0x3afe74a9f4, 7 );

    /* The thread ends the program on the status: its faults, oldest first. */
    begin();
    horizon_report_unhandled_fault( 0x98, 0xc0000005 );
    say( "[EXC] tid=0098 the program ends on c0000005; the last faults this thread was handed: 2 of 2 kept\n"
         "[EXC] tid=0098 kept fault #47: reading 0x2042fe0030 pc=0x18009b88c esr=0x92000006; "
         "its registers were written when it came\n"
         "[EXC] tid=0098 fault at 2042fe0030: nothing mapped there" );
    say( "[EXC] tid=0098 kept fault #48: reading 0x7f68656840 pc=0x3afe74a9f4 esr=0x92000006; a probe\n" );
    assert( count( "[EXC] tid=0098 x86 " ) == 2 );
    say_not( "tid=002c" );
    say_not( "tid=0044" );

    /* A clean end, or another thread's: nothing. */
    begin();
    horizon_report_unhandled_fault( 0x98, 0 );
    horizon_report_unhandled_fault( 0x98, 0x40010005 );
    horizon_report_unhandled_fault( 0, 0xc0000005 );
    say_not( "[EXC]" );
    horizon_report_unhandled_fault( 0x99, 0xc0000005 );
    say( "[EXC] tid=0099 the program ends on c0000005; the last faults this thread was handed: 0 of 0 kept\n" );
    assert( count( "[EXC]" ) == 1 );

    /* The dumps spent on faults that are no probes: the one the program ends
     * on has none when it comes, and gets them when it ends the program,
     * past a hundred faults of other threads. */
    for (i = 0; i < 6; i++) fault( 0x50, 0x5000001000 + 0x1000 * i, 0x7fc0000000, 0x140001000 + i, i );
    begin();
    fault( 0xa0, 0x713eb60030, 0x7f00000000, 0x140b6ee74, 0xffffff9e00000000ull );
    for (i = 0; i < 100; i++) fault( 0x60 + 4 * (i % 4), 0x7f10006000 + 0x10000ull * i, 0x7fc0000000, 0x7fffc374c4, i );
    say_not( "[EXC]" );
    horizon_report_unhandled_fault( 0xa0, 0xc0000005 );
    say( "[EXC] tid=00a0 the program ends on c0000005; the last faults this thread was handed: 1 of 1 kept\n"
         "[EXC] tid=00a0 kept fault #" );
    say( ": reading 0x713eb60030 pc=0x140b6ee74 esr=0x92000006\n[EXC] tid=00a0 fault at 713eb60030: nothing mapped there" );
    say( "[EXC] tid=00a0 x86 rax=ffffff9e00000000 rcx=a0000 " );
    say_not( "when it came" );

    /* Six faults of one thread across the ring's end: the last four, oldest
     * first. */
    for (i = 0; i < 98; i++) fault( 0x80, 0x7f30006000 + 0x10000ull * i, 0x7fc0000000, 0x7fffc374c4, i );
    assert( horizon_kept_fault_seq == 253 );
    for (i = 0; i < 6; i++) fault( 0xb0, 0x4000000000 + 0x1000 * i, 0x7fc0000000, 0x140002000 + i, i );
    begin();
    horizon_report_unhandled_fault( 0xb0, 0xc0000005 );
    say( "the last faults this thread was handed: 4 of 6 kept" );
    say_not( "pc=0x140002000 " );
    say_not( "pc=0x140002001 " );
    say( "pc=0x140002002 esr=0x92000006\n" );
    assert( strstr( mark, "pc=0x140002002 " ) < strstr( mark, "pc=0x140002005 " ) );

    /* Past the ring: another 200 faults of other threads, and the thread's
     * own are gone -- none said wrongly. */
    for (i = 0; i < 200; i++) fault( 0x70, 0x7f20006000 + 0x10000ull * i, 0x7fc0000000, 0x7fffc374c4, i );
    begin();
    horizon_report_unhandled_fault( 0xb0, 0xc0000005 );
    say( "the last faults this thread was handed: 0 of 0 kept" );
    assert( count( "[EXC]" ) == 1 );

    /* Elderfield: FEX's suspend doorbell, brk #0xcafe in its code arena
     * (reserved, not committed to the mappings), said as what it is -- not a
     * write of its FAR, not a probe; another brk is said as before. */
    fault_esr = 0xf200cafe;
    fault( 0xc0, 0x7e00005404, 0x7fc0000000, 0x7e00005404, 0 );
    fault_esr = 0xf2000001;
    fault( 0xc0, 0x7e00006408, 0x7fc0000000, 0x7e00006408, 0 );
    fault_esr = 0x92000006;
    begin();
    horizon_report_unhandled_fault( 0xc0, 0xc000001d );
    say( ": FEX suspend doorbell (brk #0xcafe), not a fault: pc=0x7e00005404 esr=0xf200cafe\n" );
    say_not( "writing 0x7e00005404" );
    say( ": reading 0x7e00006408 pc=0x7e00006408 esr=0xf2000001; a probe\n" );

    puts( "fault registers: probes kept and not written, the fault after them written, the unhandled one written "
          "at the end with its thread's last faults, a clean end silent, the ring's own passed, FEX's doorbell "
          "said as such" );
    return 0;
}
'''


def build_source(text):
    return fixture.replace('PART', text)


mutants = [
    ('the doorbell said as a write', '        if (horizon_fault_is_doorbell( fault.esr ))\n', '        if (0)\n'),
    ('any brk taken for the doorbell', 'return (esr >> 26) == 0x3c && (esr & 0xffff) == 0xcafe;',
     'return (esr >> 26) == 0x3c;'),
    ('probes take the dumps', 'fault.written = !horizon_fault_is_probe( &fault ) &&', 'fault.written = 1 &&'),
    ('a guard page is no probe',
     'return !strcmp( fault->state, "mapped" ) && fault->kernel_type != 0xff && !fault->kernel_perm;', 'return FALSE;'),
    ('a reservation is no probe', 'if (!strcmp( fault->state, "reserved, not committed" )) return TRUE;', ''),
    ('faults not kept', '    *kept = fault;\n', ''),
    ("the report takes another thread's faults",
     'if (__atomic_load_n( &horizon_kept_faults[i].tid, __ATOMIC_ACQUIRE ) != tid) continue;',
     'if (!__atomic_load_n( &horizon_kept_faults[i].tid, __ATOMIC_ACQUIRE )) continue;'),
    ('the report on a clean end', "if ((status & 0xc0000000) != 0xc0000000 || !tid) return;", 'if (!tid) return;'),
    ('the report says the oldest',
     'first = count > HORIZON_FAULTS_UNHANDLED ? count - HORIZON_FAULTS_UNHANDLED : 0;', 'first = 0;'),
    ('the report out of order', 'for (j = count++; j && seqs[j - 1] > seq; j--) seqs[j] = seqs[j - 1];',
     'for (j = count++; 0; j--) seqs[j] = seqs[j - 1];'),
    ('stack probes near sp kept again', '        far + 0x4000000ull > ctx->sp.x)\n        return;',
     '        far + 0x4000000ull > ctx->sp.x)\n        ;'),
]

work = Path(tempfile.mkdtemp(prefix='fault-registers-'))


def run(text, name):
    c = work / f'{name}.c'
    c.write_text(build_source(text))
    exe = work / name
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-Wno-unused-function', '-O1', '-g', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', str(c), '-o', str(exe)], capture_output=True, text=True)
    if built.returncode:
        return 'build', built.stderr
    ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120,
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    return ran.returncode, ran.stdout + ran.stderr


rc, out = run(part, 'fault_registers')
print(out.strip()[-3000:])
if rc != 0:
    sys.exit(f'FAIL: the fault registers test does not pass ({rc})')
caught = 0
for i, (what, old, new) in enumerate(mutants):
    assert part.count(old) == 1, f'mutant "{what}": {old!r} is not in horizon.c once'
    rc, out = run(part.replace(old, new), f'mutant{i}')
    if rc == 'build':
        sys.exit(f'FAIL: mutant "{what}" does not build:\n{out}')
    if rc == 0:
        print(f'MISSED: mutant "{what}" passes the test')
    else:
        caught += 1
        why = next((line for line in out.splitlines() if 'missing in the log' in line or 'should not be' in line
                    or 'Assertion' in line or 'runtime error' in line), f'exit {rc}')
        print(f'caught: {what} -- {why.strip()[:150]}')
print(f'mutants caught: {caught} of {len(mutants)}')
if caught != len(mutants):
    sys.exit('FAIL: a mutant passed')
print(f'PASS fault registers (scratch in {work})')
