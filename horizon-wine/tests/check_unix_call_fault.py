#!/usr/bin/env python3
"""A fault in a Unix call returns its status (unix-call-faults-return).

On Linux a fault in Wine's Unix side of a program's call returns the fault's
status from the call (handle_syscall_fault). On Horizon it went to the program
as an exception at an address it knows nothing of: Wolfenstein: The New Order's
glIsSync(0) faulted in opengl32's thunk, and the ARM64EC unwind of it never
ended. Now the fault handler sends the thread to wine_nx_unix_call_escape,
which leaves the call as the dispatcher would.

The real dispatcher (signal_arm64.c, __wine_unix_call_dispatcher and its C
half), the real escape and the handler's real decision (horizon.c,
horizon_unix_call_fault) run under qemu-aarch64; a SIGSEGV handler stands in
for __libnx_exception_handler. A caller in assembly fills every callee-saved
register and checks them after the call. Then each mutant must fail."""
from pathlib import Path
import os
import platform
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()


def function_end(source, start):
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return end


def function(source, name):
    start = source.index(name)
    return source[start:function_end(source, start)]


def asm_block(source, first_line):
    start = source.index('__asm__(\n    ' + first_line)
    return source[start:source.index('\n);\n', start) + 4]


dispatcher = asm_block(signal, '".global __wine_unix_call_dispatcher\\n"')
escape = asm_block(signal, '".global wine_nx_unix_call_escape\\n"')
marks_start = signal.index('#define UNIX_CALL_OUTER')
marks = signal[marks_start:function_end(signal, signal.index('void wine_nx_unix_call_escaped', marks_start))]
decide_start = horizon.index('/* signal_arm64.c: the Unix call a fault is in, and the way out of it. */')
decide = horizon[decide_start:function_end(horizon, horizon.index('static BOOL horizon_unix_call_fault', decide_start))]

# Where the handler asks: after the memory handlers and __TRY, before the
# program hears of the fault; in both of its branches.
handler = function(horizon, 'void __libnx_exception_handler( ThreadExceptionDump *ctx )')
fex = handler[handler.index('if (horizon_fex_exception( ctx ) && data && data->teb)'):]
assert fex.index('data->jmp_buf = NULL;') < fex.index('if (horizon_unix_call_fault( ctx, status )) horizon_resume_exception( ctx );') \
    < fex.index('horizon_trace_program_fault( ctx, &rec, data->teb );')
assert handler.index('"[EXC] returning to the __TRY handler that probed it"') < \
    handler.index('if (status && get_thread_data() && horizon_unix_call_fault( ctx, status )) horizon_resume_exception( ctx );') \
    < handler.index('unhandled_exception:\n')
assert 'wine_nx_unix_call_faults_return = wine_nx_config_bool( &runtime_config, "unix-call-faults-return", 1 );' in runtime
assert 'int wine_nx_unix_call_faults_return = 1;' in marks
# The escape's frame is the dispatcher's.
assert '"    stp x29, x30, [sp, #-416]!\\n"' in dispatcher and '"    ldp x29, x30, [sp], #416\\n"' in escape
for words in ('x19, x20, [sp, #16]', 'x21, x22, [sp, #32]', 'x23, x24, [sp, #256]', 'x25, x26, [sp, #272]',
              'x27, x28, [sp, #288]', 'q8, q9, [sp, #96]', 'q14, q15, [sp, #192]', 'q6, q7, [sp, #224]'):
    assert f'"    stp {words}\\n"' in dispatcher and f'"    ldp {words}\\n"' in escape, words

fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>

typedef unsigned long ULONG_PTR;
typedef unsigned int NTSTATUS;
typedef unsigned long long unixlib_handle_t;
typedef int BOOL;
typedef unsigned long long u64;
typedef NTSTATUS (*unixlib_entry_t)( void *args );
#define TRUE 1
#define FALSE 0
#define STATUS_INVALID_PARAMETER 0xc000000du
#define STATUS_ACCESS_VIOLATION  0xc0000005u

/* The kernel frame as signal_arm64.c keeps it: set for a call the program
 * made (program_frame), the outer one again on the way out. */
__thread const void *wine_nx_kernel_frame;
static int program = 1, enters, leaves;
static const void *enter_kernel( const ULONG_PTR *frame )
{
    const void *outer = wine_nx_kernel_frame;

    enters++;
    wine_nx_kernel_frame = program ? frame : NULL;
    return outer;
}
static void leave_kernel( const void *outer )
{
    leaves++;
    wine_nx_kernel_frame = outer;
}
void *wine_nx_current_teb( void ) { return (void *)0x7eb; }

typedef struct { u64 x; } reg_t;
typedef struct { reg_t cpu_gprs[29]; reg_t fp, lr, sp, pc; unsigned int esr; reg_t far; } ThreadExceptionDump;
extern char __executable_start[], etext[];
static int runtime_code = 1;
int wine_nx_in_runtime_code( uint64_t address )
{
    return runtime_code && address >= (uint64_t)__executable_start && address < (uint64_t)etext;
}
static int log_count;
static char last_log[256];
static void wine_nx_runtime_trace( const char *msg )
{
    log_count++;
    snprintf( last_log, sizeof(last_log), "%s", msg );
}
'''

harness = r'''
/* horizon.c: a Box64 run on this thread, and our locks held. */
static int box64_on, locks_on;
int wine_nx_box64_running( void ) { return box64_on; }
static BOOL unix_call_fault_locks_held( void ) { return locks_on; }
extern NTSTATUS __wine_unix_call_dispatcher( unixlib_handle_t handle, unsigned int index, void *args );
extern NTSTATUS checked_call( unixlib_handle_t handle, unsigned int index, void *args );
extern NTSTATUS unix_fault( void *args );
extern unsigned long check_bits;

enum { OK, FAULT, NULL_CALL, NESTED, CALLBACK_FAULT };
struct nested { unsigned int inner; int fault_after; NTSTATUS inner_status; unsigned long inner_bits; };
static unixlib_entry_t table[];

static NTSTATUS unix_ok( void *args ) { ++*(int *)args; return 0x1234; }
static NTSTATUS unix_null_call( void *args )
{
    NTSTATUS (*volatile func)( void * ) = NULL;
    return func( args ) + 1;
}
/* A callback to the program (enter_program, return_to_kernel) that makes a call of its own. */
static NTSTATUS unix_nested( void *args )
{
    struct nested *n = args;
    const void *saved = wine_nx_kernel_frame;
    int value = 0;

    wine_nx_kernel_frame = NULL;
    n->inner_status = checked_call( (ULONG_PTR)table, n->inner, n->inner == NESTED ? NULL : &value );
    n->inner_bits = check_bits;
    wine_nx_kernel_frame = saved;
    if (n->fault_after) return unix_fault( NULL );
    return 0x77;
}
/* The program's own code faulting in a callback: not the call's to take. */
static NTSTATUS unix_callback_fault( void *args )
{
    const void *saved = wine_nx_kernel_frame;
    NTSTATUS status;

    wine_nx_kernel_frame = NULL;
    status = unix_fault( NULL );
    wine_nx_kernel_frame = saved;
    return status;
}
static unixlib_entry_t table[] = { unix_ok, unix_fault, unix_null_call, unix_nested, unix_callback_fault };

static sigjmp_buf unhandled;
static int faults;
static void on_fault( int sig, siginfo_t *info, void *data )
{
    ucontext_t *uc = data;
    ThreadExceptionDump dump;
    unsigned int i;

    memset( &dump, 0, sizeof(dump) );
    for (i = 0; i < 29; i++) dump.cpu_gprs[i].x = uc->uc_mcontext.regs[i];
    dump.fp.x = uc->uc_mcontext.regs[29];
    dump.lr.x = uc->uc_mcontext.regs[30];
    dump.sp.x = uc->uc_mcontext.sp;
    dump.pc.x = uc->uc_mcontext.pc;
    dump.far.x = uc->uc_mcontext.fault_address;
    /* Data abort, translation fault; an instruction abort where the pc is the address. */
    dump.esr = (dump.pc.x == dump.far.x ? 0x21u : 0x25u) << 26 | 0x06;
    faults++;
    if (horizon_unix_call_fault( &dump, STATUS_ACCESS_VIOLATION ))
    {
        uc->uc_mcontext.regs[0] = dump.cpu_gprs[0].x;
        uc->uc_mcontext.sp = dump.sp.x;
        uc->uc_mcontext.pc = dump.pc.x;
        return;
    }
    siglongjmp( unhandled, 1 );
}

static void clean(void)
{
    assert( !wine_nx_kernel_frame && !unix_call_frame && enters == leaves );
}

/* Whether the call was left by the handler: 1 = returned status, 0 = the program would have the fault. */
static int call_unhandled( unsigned int index, void *args )
{
    if (sigsetjmp( unhandled, 1 ))
    {
        wine_nx_kernel_frame = NULL;
        unix_call_frame = NULL;
        enters = leaves = 0;
        return 1;
    }
    checked_call( (ULONG_PTR)table, index, args );
    return 0;
}

int main(void)
{
    struct sigaction sa;
    struct nested n;
    int value = 0;
    NTSTATUS status;

    memset( &sa, 0, sizeof(sa) );
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction( SIGSEGV, &sa, NULL );
    sigaction( SIGBUS, &sa, NULL );

    /* An ordinary call. */
    status = checked_call( (ULONG_PTR)table, OK, &value );
    assert( status == 0x1234 && value == 1 && !check_bits && !faults );
    clean();

    /* A fault: the call returns its status, every callee-saved register and fpcr as they were. */
    status = checked_call( (ULONG_PTR)table, FAULT, NULL );
    assert( status == STATUS_ACCESS_VIOLATION && !check_bits && faults == 1 );
    assert( log_count == 1 && strstr( last_log, "unix-call-faults-return" ) && strstr( last_log, "returns 0xc0000005" ) );
    clean();
    status = checked_call( (ULONG_PTR)table, NULL_CALL, &value );
    assert( status == STATUS_ACCESS_VIOLATION && !check_bits && faults == 2 );
    clean();
    status = checked_call( (ULONG_PTR)table, OK, &value );
    assert( status == 0x1234 && value == 2 && !check_bits );
    clean();
    printf( "a fault in a call returns 0xc0000005 to it, its registers whole\n" );

    /* A call in a callback inside a call: the inner one is left, the outer goes on. */
    n.inner = FAULT; n.fault_after = 0;
    status = checked_call( (ULONG_PTR)table, NESTED, &n );
    assert( n.inner_status == STATUS_ACCESS_VIOLATION && !n.inner_bits && status == 0x77 && !check_bits );
    clean();
    n.inner = FAULT; n.fault_after = 1;
    status = checked_call( (ULONG_PTR)table, NESTED, &n );
    assert( n.inner_status == STATUS_ACCESS_VIOLATION && status == STATUS_ACCESS_VIOLATION && !check_bits );
    clean();
    n.inner = OK; n.fault_after = 1;
    status = checked_call( (ULONG_PTR)table, NESTED, &n );
    assert( n.inner_status == 0x1234 && !n.inner_bits && status == STATUS_ACCESS_VIOLATION && !check_bits );
    clean();
    printf( "calls in callbacks: each left on its own\n" );

    /* Not ours: the program's code in a callback, a call without the kernel
     * frame (the emulator's own), code outside the runtime, the switch off. */
    faults = 0;
    assert( call_unhandled( CALLBACK_FAULT, NULL ) && faults == 1 );
    program = 0;
    assert( call_unhandled( FAULT, NULL ) && faults == 2 );
    program = 1;
    runtime_code = 0;
    assert( call_unhandled( FAULT, NULL ) && faults == 3 );
    runtime_code = 1;
    wine_nx_unix_call_faults_return = 0;
    assert( call_unhandled( FAULT, NULL ) && faults == 4 );
    wine_nx_unix_call_faults_return = 1;
    /* A Box64 run: its handler hands the fault on. One of our locks held:
     * a crash said as one, not a hang. */
    box64_on = 1;
    assert( call_unhandled( FAULT, NULL ) && faults == 5 );
    box64_on = 0;
    locks_on = 1;
    assert( call_unhandled( FAULT, NULL ) && faults == 6 );
    locks_on = 0;
    assert( log_count == 6 );  /* six calls left above, none of these */
    status = checked_call( (ULONG_PTR)table, FAULT, NULL );
    assert( status == STATUS_ACCESS_VIOLATION && !check_bits );
    clean();
    printf( "callbacks, the emulator's calls, other code and the switch off: the fault stays the program's\n" );
    return 0;
}
'''

calls = r'''
.text
/* x0-x2 as for the dispatcher. Fills x19-x28, d8-d15 and fpcr, calls, and
 * leaves in check_bits what differs after (with x18, which must be the TEB). */
.global checked_call
.type checked_call, %function
checked_call:
    stp x29, x30, [sp, #-176]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    str x18, [sp, #160]
    mrs x9, fpcr
    str x9, [sp, #168]
    msr fpcr, xzr
    mov x19, #0x1919
    mov x20, #0x2020
    mov x21, #0x2121
    mov x22, #0x2222
    mov x23, #0x2323
    mov x24, #0x2424
    mov x25, #0x2525
    mov x26, #0x2626
    mov x27, #0x2727
    mov x28, #0x2828
    fmov d8, x19
    fmov d9, x20
    fmov d10, x21
    fmov d11, x22
    fmov d12, x23
    fmov d13, x24
    fmov d14, x25
    fmov d15, x26
    mov x18, xzr
    bl __wine_unix_call_dispatcher
    mov x9, xzr
    .macro check reg, value
    mov x10, #\value
    eor x10, x10, \reg
    orr x9, x9, x10
    .endm
    .macro checkd reg, value
    fmov x11, \reg
    mov x10, #\value
    eor x10, x10, x11
    orr x9, x9, x10
    .endm
    check x19, 0x1919
    check x20, 0x2020
    check x21, 0x2121
    check x22, 0x2222
    check x23, 0x2323
    check x24, 0x2424
    check x25, 0x2525
    check x26, 0x2626
    check x27, 0x2727
    check x28, 0x2828
    checkd d8, 0x1919
    checkd d9, 0x2020
    checkd d10, 0x2121
    checkd d11, 0x2222
    checkd d12, 0x2323
    checkd d13, 0x2424
    checkd d14, 0x2525
    checkd d15, 0x2626
    check x18, 0x7eb
    mrs x10, fpcr
    orr x9, x9, x10
    adrp x10, check_bits
    str x9, [x10, :lo12:check_bits]
    ldr x9, [sp, #168]
    msr fpcr, x9
    ldr x18, [sp, #160]
    ldp d14, d15, [sp, #144]
    ldp d12, d13, [sp, #128]
    ldp d10, d11, [sp, #112]
    ldp d8, d9, [sp, #96]
    ldp x27, x28, [sp, #80]
    ldp x25, x26, [sp, #64]
    ldp x23, x24, [sp, #48]
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #176
    ret

/* A Unix function that spoils every callee-saved register and fpcr, then reads 0x10. */
.global unix_fault
.type unix_fault, %function
unix_fault:
    stp x29, x30, [sp, #-48]!
    mov x29, sp
    mov x19, #0xdead
    mov x20, x19
    mov x21, x19
    mov x22, x19
    mov x23, x19
    mov x24, x19
    mov x25, x19
    mov x26, x19
    mov x27, x19
    mov x28, x19
    fmov d8, x19
    fmov d9, x19
    fmov d10, x19
    fmov d11, x19
    fmov d12, x19
    fmov d13, x19
    fmov d14, x19
    fmov d15, x19
    mov x9, #0x1000000
    msr fpcr, x9
    mov x18, #0x18
    mov x9, #0x10
    ldr x0, [x9]
    ldp x29, x30, [sp], #48
    ret

.bss
.balign 8
.global check_bits
check_bits:
    .quad 0
'''


def tools():
    if platform.system() == 'Linux' and platform.machine() in ('aarch64', 'arm64'):
        return [os.environ.get('CC', 'cc')], []
    cc = shutil.which('aarch64-linux-gnu-gcc')
    qemu = shutil.which('qemu-aarch64-static') or shutil.which('qemu-aarch64')
    if cc and qemu:
        return [cc, '-static'], [qemu]
    return None, None


def run(pieces, cc, runner, tmp, name):
    folder = Path(tmp) / name
    folder.mkdir()
    (folder / 'test.c').write_text(fixture + pieces['marks'] + '\n' + pieces['decide'] + '\n' + pieces['dispatcher'] +
                                   '\n' + pieces['escape'] + '\n' + harness)
    (folder / 'calls.S').write_text(calls)
    subprocess.run(cc + ['-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-address', '-Werror',
                         '-o', str(folder / 'test'), str(folder / 'test.c'), str(folder / 'calls.S')], check=True)
    out = None if name == 'unix_call' else subprocess.DEVNULL
    return subprocess.run(runner + [str(folder / 'test')], stdout=out, stderr=out, timeout=120).returncode == 0


cc, runner = tools()
if not cc:
    print('SKIP: no aarch64 compiler and qemu-aarch64 (aarch64-linux-gnu-gcc, qemu-user-static)')
    sys.exit(0)

pieces = dict(dispatcher=dispatcher, escape=escape, marks=marks, decide=decide)
mutants = [
    ('escape', '    "    ldp x23, x24, [sp, #256]\\n"\n', '', 'x23 and x24 left spoiled'),
    ('escape', '    "    ldp q8, q9, [sp, #96]\\n"\n', '', 'd8 and d9 left spoiled'),
    ('escape', '    "    msr fpcr, x16\\n"\n', '', 'fpcr left as the call set it'),
    ('escape', '    "    mov x18, x0\\n"\n', '', 'x18 not the TEB'),
    ('escape', '    "    mov x0, x19\\n"\n', '', 'the status lost'),
    ('marks', '    unix_call_frame = (ULONG_PTR *)mark[UNIX_CALL_PREV];\n', '', 'a finished call stays the innermost'),
    ('marks', '    unix_call_frame = (ULONG_PTR *)frame[UNIX_CALL_PREV];\n', '', 'a left call stays the innermost'),
    ('marks', '    leave_kernel( (const void *)frame[UNIX_CALL_OUTER] );\n', '', 'the kernel frame not given back'),
    ('marks', '!frame || frame != wine_nx_kernel_frame', '!frame', 'a fault in a callback taken'),
    ('marks', '!wine_nx_unix_call_faults_return || ', '', 'the switch ignored'),
    ('decide', '? ctx->lr.x : ctx->pc.x', '? ctx->pc.x : ctx->pc.x', 'a call through 0 judged by its pc'),
    ('decide', 'if (!wine_nx_in_runtime_code( code ) || ', 'if ((void)code, ', 'code outside the runtime taken'),
    ('decide', '    ctx->cpu_gprs[0].x = status;\n', '', 'no status in x0'),
    ('decide', '(wine_nx_box64_running && wine_nx_box64_running()) || ', '', 'a Box64 run left'),
    ('decide', ' || unix_call_fault_locks_held()) return FALSE;', ' || (unix_call_fault_locks_held() && 0)) return FALSE;', 'a call left with our lock held'),
]

with tempfile.TemporaryDirectory(prefix='autorun-unix-call-', dir=os.environ.get('TMPDIR')) as tmp:
    if not run(pieces, cc, runner, tmp, 'unix_call'):
        sys.exit('FAIL: a fault in a Unix call')
    for i, (piece, old, new, what) in enumerate(mutants):
        assert pieces[piece].count(old) == 1, (piece, old)
        mutated = dict(pieces)
        mutated[piece] = pieces[piece].replace(old, new)
        if run(mutated, cc, runner, tmp, f'mutant{i}'):
            sys.exit(f'FAIL: mutant "{what}" passed the test')
        print(f'mutant caught: {what}')
print('PASS: a fault in a Unix call returns its status')
