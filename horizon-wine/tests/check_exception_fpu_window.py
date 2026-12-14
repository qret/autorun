#!/usr/bin/env python3
"""An old kernel's switch inside the exception entry (fex_context.S;


Mesosphere before Atmosphere 1.12.2 keeps only q8-q15 of a thread it switches
out between the eret into a user exception handler and the handler's
svcReturnFromException: q0-q7 and q16-q31 come back as they were at the
thread's last full switch. The real entry runs under qemu-aarch64 (or on an
AArch64 host), once for every instruction it can stop at: there such a switch
gives v0-v7 and v16-v31 an old pattern and moves the counter on. Counted are
the places where it spoils
 - A, a fault taken into a slot: the dump's vector registers are not the ones
   the thread faulted with (a place in .Lfind counts as many times as the
   loop runs it for the slot used here); unseen when the dump's padding word
   (the entry's ticks) does not tell the handler;
 - B, the return from a handled fault (.Lrestore): the registers at its svc
   are not the context's.
The entry before this change stored the vector registers last and loaded them first:
hundreds of places; the old code left A 15 (one unseen) and B 5. Now, with four
registers to an st1 and ld1 and the resume's deadline set before its loads:
A no more than 9, one of them unseen; B no more than 3. Each mutant must
fail. A run of the counter with no switch also checks the dump, the restore
and the hand-on to libnx's entry are whole.
The windows by thread, one line every 10 s when there were any
(fex_window_tally.h), run first on the host with tests/fex_window_tally.c,
as it is and as mutants, and their wiring read from fex_exceptions.c.
Not modelled: the kernel's own part of the window, from setting the
handler's flag (with interrupts on) to its eret, which no code here can
shorten or see.

  --source PATH   measure another fex_context.S (the one before the fix fails),
                  without the mutants"""
from pathlib import Path
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
SLOT = 40           # the slot the thread finds, so .Lfind runs 41 times
A_LIMIT, A_UNSEEN_LIMIT, B_LIMIT = 9, 1, 3
WINDOW_TICKS = 16   # fex_exceptions.c, FEX_WINDOW_TICKS
FUNCTION = '__wrap___libnx_exception_entry'

INJECT = '''    stp x16, x17, [sp, #-16]!
    adrp x16, test_inject
    ldr w17, [x16, :lo12:test_inject]
    cbz w17, 1f
    str wzr, [x16, :lo12:test_inject]
{movi}
    adrp x16, test_clock
    ldr x17, [x16, :lo12:test_clock]
    add x17, x17, #4096
    str x17, [x16, :lo12:test_clock]
1:
    ldp x16, x17, [sp], #16
'''.format(movi='\n'.join(f'    movi v{n}.16b, #0xe{n % 10}' for n in list(range(8)) + list(range(16, 32))))


def stand_ins(text):
    text = text.replace('    svc #0x28', '    b test_return')
    text = text.replace('    mrs x2, tpidrro_el0', '    adrp x2, test_tls\n    ldr x2, [x2, :lo12:test_tls]')
    text = re.sub(r'    mrs (x\d+), cntpct_el0', r'    adrp \1, test_clock\n    ldr \1, [\1, :lo12:test_clock]', text)
    return text.replace('b __real___libnx_exception_entry', 'b test_original')


def variants(source):
    """The whole file once, then the entry again for every place, with the
    switch put before that place's instruction."""
    begin = source.index(FUNCTION + ':\n') + len(FUNCTION + ':\n')
    end = source.index('.size ' + FUNCTION)
    body = source[begin:end].splitlines(True)
    places = [i for i, line in enumerate(body)
              if line.startswith('    ') and not line.lstrip().startswith(('/*', '*', '.'))]
    labels = set(re.findall(r'^(\.L\w+):', ''.join(body), re.M))
    out = [stand_ins(source)]
    names = []
    for n, i in enumerate(places):
        lines = body[:i] + [INJECT] + body[i:]
        text = ''.join(lines)
        for label in sorted(labels, key=len, reverse=True):
            text = re.sub(re.escape(label) + r'\b', f'{label}_v{n}', text)
        name = f'entry_v{n}'
        out.append(f'.text\n.balign 4\n.global {name}\n.type {name}, %function\n{name}:\n' + stand_ins(text))
        names.append((name, body[i].strip(), find_weight(body, i)))
    return '\n'.join(out), names


def find_weight(body, i):
    """How often the slot's thread runs this instruction."""
    text = ''.join(body)
    if '.Lfind:\n' not in text:
        return 1
    start = next(k for k, line in enumerate(body) if line.startswith('.Lfind:'))
    stop = next(k for k, line in enumerate(body) if k > start and line.strip() == 'b.ne .Lfind')
    if not start < i <= stop:
        return 1
    found = next(k for k, line in enumerate(body) if k > start and 'b.eq .Lcapture' in line)
    return SLOT + 1 if i <= found else SLOT


DRIVER = r'''
.text
.global test_call
test_call:  /* (struct regs *in, entry, info, error) */
    adrp x9, test_saved
    add x9, x9, :lo12:test_saved
    stp x19, x20, [x9, #0]
    stp x21, x22, [x9, #16]
    stp x23, x24, [x9, #32]
    stp x25, x26, [x9, #48]
    stp x27, x28, [x9, #64]
    stp x29, x30, [x9, #80]
    stp d8, d9, [x9, #96]
    stp d10, d11, [x9, #112]
    stp d12, d13, [x9, #128]
    stp d14, d15, [x9, #144]
    mov x10, sp
    str x10, [x9, #160]
    mov x16, x1
    mov x1, x2
    mov w17, w3
    ldp q0, q1, [x0, #256]
    ldp q2, q3, [x0, #288]
    ldp q4, q5, [x0, #320]
    ldp q6, q7, [x0, #352]
    ldp q8, q9, [x0, #384]
    ldp q10, q11, [x0, #416]
    ldp q12, q13, [x0, #448]
    ldp q14, q15, [x0, #480]
    ldp q16, q17, [x0, #512]
    ldp q18, q19, [x0, #544]
    ldp q20, q21, [x0, #576]
    ldp q22, q23, [x0, #608]
    ldp q24, q25, [x0, #640]
    ldp q26, q27, [x0, #672]
    ldp q28, q29, [x0, #704]
    ldp q30, q31, [x0, #736]
    ldp x9, x10, [x0, #72]
    ldp x11, x12, [x0, #88]
    ldp x13, x14, [x0, #104]
    ldp x15, x18, [x0, #120]
    ldp x19, x20, [x0, #152]
    ldp x21, x22, [x0, #168]
    ldp x23, x24, [x0, #184]
    ldp x25, x26, [x0, #200]
    ldp x27, x28, [x0, #216]
    ldp x29, x30, [x0, #232]
    mov x8, x16
    mov w0, w17
    br x8

.global test_original
test_original:
    adrp x2, test_where
    mov w3, #2
    str w3, [x2, :lo12:test_where]
    b test_out
.global test_return
test_return:
    adrp x2, test_where
    mov w3, #1
    str w3, [x2, :lo12:test_where]
test_out:
    adrp x2, test_live
    add x2, x2, :lo12:test_live
    stp q0, q1, [x2, #256]
    stp q2, q3, [x2, #288]
    stp q4, q5, [x2, #320]
    stp q6, q7, [x2, #352]
    stp q8, q9, [x2, #384]
    stp q10, q11, [x2, #416]
    stp q12, q13, [x2, #448]
    stp q14, q15, [x2, #480]
    stp q16, q17, [x2, #512]
    stp q18, q19, [x2, #544]
    stp q20, q21, [x2, #576]
    stp q22, q23, [x2, #608]
    stp q24, q25, [x2, #640]
    stp q26, q27, [x2, #672]
    stp q28, q29, [x2, #704]
    stp q30, q31, [x2, #736]
    stp x9, x10, [x2, #72]
    stp x11, x12, [x2, #88]
    stp x13, x14, [x2, #104]
    stp x15, x16, [x2, #120]
    stp x17, x18, [x2, #136]
    stp x19, x20, [x2, #152]
    stp x21, x22, [x2, #168]
    stp x23, x24, [x2, #184]
    stp x25, x26, [x2, #200]
    stp x27, x28, [x2, #216]
    stp x29, x30, [x2, #232]
    adrp x9, test_saved
    add x9, x9, :lo12:test_saved
    ldr x10, [x9, #160]
    mov sp, x10
    ldp x19, x20, [x9, #0]
    ldp x21, x22, [x9, #16]
    ldp x23, x24, [x9, #32]
    ldp x25, x26, [x9, #48]
    ldp x27, x28, [x9, #64]
    ldp x29, x30, [x9, #80]
    ldp d8, d9, [x9, #96]
    ldp d10, d11, [x9, #112]
    ldp d12, d13, [x9, #128]
    ldp d14, d15, [x9, #144]
    ret

.global __libnx_exception_returnentry
__libnx_exception_returnentry:
    brk #1
.section .note.GNU-stack,"",%progbits
'''

TEST = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* x[i] at 8*i, q[n] at 256+16*n, as test_call and test_out lay them */
struct regs { uint64_t x[32]; unsigned char q[32][16]; };
struct kernel_context { uint64_t x[9], lr, sp, pc; uint32_t pstate, afsr0, afsr1, esr; uint64_t far; };
struct dump { uint32_t error, fpcr, fpsr, magic; uint64_t x[29], fp, lr, sp, pc, padding; unsigned char v[32][16];
              uint32_t pstate, afsr0, afsr1, esr; uint64_t far; };
struct context { uint32_t flags, pstate; uint64_t x[31], sp, pc; unsigned char v[32][16]; uint32_t fpcr, fpsr; };
_Static_assert( __builtin_offsetof(struct dump, v) == 288 && __builtin_offsetof(struct context, v) == 272, "layout" );
struct slot { uintptr_t tls; void *dump, *top; } wine_nx_fex_exception_slots[256];
uint64_t wine_nx_fex_vector_reloads, test_clock, test_tls, test_saved[24];
unsigned int test_inject, test_where;
struct regs test_live;
extern void test_call( const struct regs *, void (*entry)(void), struct kernel_context *, unsigned int );
extern void wine_nx_fex_continue_context(void), __libnx_exception_returnentry(void);
VARIANT_DECLS
static const struct { void (*entry)(void); const char *what; unsigned int weight; } places[] = { VARIANTS };
static unsigned char stack[0x10400] __attribute__((aligned(16)));
static struct context context;
static struct regs in;
static struct kernel_context info;

static void fill( unsigned char *q, unsigned int seed )
{
    for (unsigned int i = 0; i < 512; i++) q[i] = (unsigned char)(seed + i * 7 + (i >> 4));
}

/* A fault into slot SLOT from code outside its stack. */
static void fault( void (*entry)(void), unsigned int inject )
{
    struct slot *slot = &wine_nx_fex_exception_slots[SLOT];

    memset( stack, 0, sizeof(stack) );
    slot->tls = test_tls;
    slot->dump = stack;
    slot->top = stack + sizeof(stack);
    for (unsigned int i = 0; i < 32; i++) in.x[i] = 0x9000 + i;
    fill( &in.q[0][0], 0x31 );
    memset( &info, 0, sizeof(info) );
    for (unsigned int i = 0; i < 9; i++) info.x[i] = 0x100 + i;
    info.lr = 0x777; info.sp = 0x1000; info.pc = 0x71000040; info.pstate = 0x20000000;
    info.esr = 0x92000047; info.far = 0x55aa;
    test_inject = inject; test_clock = 1000; test_where = 0;
    test_call( &in, entry, &info, 0x301 );
}

/* The return from a handled fault to the context. */
static void resume( void (*entry)(void), unsigned int inject )
{
    memset( &context, 0, sizeof(context) );
    for (unsigned int i = 0; i < 31; i++) context.x[i] = 0x5000 + i;
    context.sp = 0x6000; context.pc = 0x71000080; context.pstate = 0x60000000;
    fill( &context.v[0][0], 0x77 );
    for (unsigned int i = 0; i < 32; i++) in.x[i] = 0xdead0000 + i;
    fill( &in.q[0][0], 0x13 );
    memset( &info, 0, sizeof(info) );
    info.x[0] = (uintptr_t)&context;
    info.pc = (uintptr_t)wine_nx_fex_continue_context;
    test_inject = inject; test_clock = 1000; test_where = 0;
    test_call( &in, entry, &info, 0 );
}

int main( int argc, char **argv )
{
    const struct dump *dump = (const void *)stack;
    unsigned int a = 0, a_unseen = 0, b = 0, a_places = 0, b_places = 0, verbose = argc > 1;

    test_tls = (uintptr_t)&info;
    /* no switch: whole */
    fault( places[0].entry, 0 );
    if (test_where != 1 || info.x[0] != (uintptr_t)stack || info.pc != (uintptr_t)__libnx_exception_returnentry ||
        memcmp( dump->v, in.q, sizeof(dump->v) ) || dump->x[9] != 0x9009 || dump->x[28] != 0x901c ||
        dump->pc != 0x71000040 || dump->magic != 0xfec0 || dump->padding > WINDOW_TICKS)
    {
        printf( "FAIL: a fault with no switch is not dumped whole (where %u)\n", test_where );
        return 1;
    }
    resume( places[0].entry, 0 );
    if (test_where != 1 || memcmp( test_live.q, context.v, sizeof(context.v) ) || test_live.x[9] != 0x5009 ||
        test_live.x[29] != 0x501d || info.x[3] != 0x5003 || info.pc != 0x71000080 || info.sp != 0x6000)
    {
        printf( "FAIL: a resume with no switch is not whole (where %u)\n", test_where );
        return 1;
    }
    wine_nx_fex_exception_slots[SLOT].tls = 0;
    {
        struct regs before;
        for (unsigned int i = 0; i < 32; i++) in.x[i] = 0x9000 + i;
        fill( &in.q[0][0], 0x55 );
        before = in;
        memset( &info, 0, sizeof(info) );
        info.pc = 0x71000040;
        test_inject = 0; test_where = 0;
        test_call( &in, places[0].entry, &info, 0x301 );
        if (test_where != 2 || memcmp( test_live.q, before.q, sizeof(before.q) ))
        {
            printf( "FAIL: a fault without a slot is not handed to libnx whole (where %u)\n", test_where );
            return 1;
        }
    }

    for (unsigned int n = 0; n < sizeof(places) / sizeof(places[0]); n++)
    {
        fault( places[n].entry, 1 );
        if (!test_inject)
        {
            a_places++;
            if (test_where != 1)
            {
                printf( "FAIL: a fault with a switch at %u (%s) did not reach the svc\n", n, places[n].what );
                return 1;
            }
            if (memcmp( dump->v, in.q, sizeof(dump->v) ))
            {
                a += places[n].weight;
                if (dump->padding <= WINDOW_TICKS) a_unseen += places[n].weight;
                if (verbose) printf( "A %3u x%-2u %s%s\n", n, places[n].weight, places[n].what,
                                     dump->padding <= WINDOW_TICKS ? "  (unseen)" : "" );
            }
        }
        resume( places[n].entry, 1 );
        if (!test_inject)
        {
            b_places++;
            if (test_where != 1)
            {
                printf( "FAIL: a resume with a switch at %u (%s) did not reach the svc\n", n, places[n].what );
                return 1;
            }
            if (memcmp( test_live.q, context.v, sizeof(context.v) ))
            {
                b++;
                if (verbose) printf( "B %3u %s\n", n, places[n].what );
            }
        }
    }
    printf( "A %u %u %u B %u %u\n", a, a_unseen, a_places, b, b_places );
    return 0;
}
'''


def tools():
    if platform.system() == 'Linux' and platform.machine() in ('aarch64', 'arm64'):
        return [os.environ.get('CC', 'cc')], []
    cc = shutil.which('aarch64-linux-gnu-gcc')
    qemu = shutil.which('qemu-aarch64-static') or shutil.which('qemu-aarch64')
    if cc and qemu:
        return [cc, '-static'], [qemu]
    return None, None


def measure(source, cc, run):
    """(A, A unseen, B) or an error."""
    assembly, names = variants(source)
    decls = '\n'.join(f'extern void {name}(void);' for name, _, _ in names)
    table = ', '.join('{ %s, "%s", %d }' % (name, what.replace('"', "'"), weight) for name, what, weight in names)
    program = (TEST.replace('VARIANT_DECLS', decls).replace('VARIANTS', table)
               .replace('SLOT', str(SLOT)).replace('WINDOW_TICKS', str(WINDOW_TICKS)))
    with tempfile.TemporaryDirectory(prefix='autorun-fpu-window-', dir=os.environ.get('TMPDIR')) as directory:
        directory = Path(directory)
        (directory / 'entry.S').write_text(assembly)
        (directory / 'driver.S').write_text(DRIVER)
        (directory / 'test.c').write_text(program)
        binary = directory / 'test'
        built = subprocess.run(cc + ['-std=gnu11', '-O1', '-Wall', '-Werror', '-o', str(binary), str(directory / 'test.c'),
                                     str(directory / 'entry.S'), str(directory / 'driver.S')],
                               capture_output=True, text=True)
        if built.returncode:
            return 'build: ' + built.stderr[-1500:]
        ran = subprocess.run(run + [str(binary)] + (['-v'] if os.environ.get('FPU_WINDOW_VERBOSE') else []),
                             capture_output=True, text=True, timeout=300)
        if os.environ.get('FPU_WINDOW_VERBOSE'):
            print(ran.stdout)
        if ran.returncode:
            return 'run: ' + (ran.stdout + ran.stderr).strip()[-600:]
        m = re.search(r'^A (\d+) (\d+) (\d+) B (\d+) (\d+)$', ran.stdout, re.M)
        if not m:
            return 'run: ' + ran.stdout[-300:]
        return tuple(int(x) for x in m.groups())


def judge(numbers):
    if isinstance(numbers, str):
        return numbers
    a, unseen, _, b, _ = numbers
    if a > A_LIMIT or unseen > A_UNSEEN_LIMIT or b > B_LIMIT:
        return f'a switch spoils the fault at {a} places ({unseen} unseen), the resume at {b}'
    return None


def tally_check():
    """The tally on the host (any compiler), with its mutants."""
    host = os.environ.get('CC') or shutil.which('clang') or 'cc'
    header = (horizon_wine / 'source/fex_window_tally.h').read_text()
    test = (horizon_wine / 'tests/fex_window_tally.c').read_text()
    work = Path(tempfile.mkdtemp(prefix='fex-window-tally-', dir=os.environ.get('TMPDIR')))

    def run_tally(name, text):
        tree = work / name
        (tree / 'source').mkdir(parents=True)
        (tree / 'tests').mkdir()
        (tree / 'source/fex_window_tally.h').write_text(text)
        (tree / 'tests/fex_window_tally.c').write_text(test)
        built = subprocess.run([host, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                                '-pthread', str(tree / 'tests/fex_window_tally.c'), '-o', str(tree / 'tally')],
                               capture_output=True, text=True)
        if built.returncode:
            return built
        return subprocess.run([str(tree / 'tally')], capture_output=True, text=True, timeout=120)

    try:
        ran = run_tally('real', header)
        print(ran.stdout, end='')
        assert ran.returncode == 0, ran.stdout + ran.stderr
        mutants = {
            'said more often than every 10 s': ('#define FEX_TALLY_PERIOD  (10 * FEX_TALLY_TICKS)',
                                                '#define FEX_TALLY_PERIOD  (1 * FEX_TALLY_TICKS)'),
            'said with no windows': ('    if (!a && !b) return 0;\n', ''),
            'the first look says a line': ('    if (!since) return 0;\n', ''),
            'B not given to the resumed thread': ('if (resumed) fex_tally_add( t, resumed - 1, 1,',
                                                               'if (0) fex_tally_add( t, resumed - 1, 1,'),
            'the resumed thread not kept': ('        __atomic_store_n( &t->resumed, tid + 1, __ATOMIC_RELAXED );\n', ''),
            'counts kept past a line': ('if ((n = __atomic_exchange_n( &t->a[i], 0, __ATOMIC_RELAXED )))',
                                        'if ((n = __atomic_load_n( &t->a[i], __ATOMIC_RELAXED )))'),
            'threads past the table lost': ('        fex_tally_append( line, size, " others x%u", other );\n    fex_tally_append( line, size, "; B',
                                            '    fex_tally_append( line, size, "; B'),
            'the table never freed': ('            __atomic_compare_exchange_n( &t->tid[i], &tid, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED );\n', ''),
            'a count lost under threads': ('    __atomic_add_fetch( fex_tally_count( t, tid, b ), n, __ATOMIC_RELAXED );',
                                           '    { unsigned int *c = fex_tally_count( t, tid, b ); unsigned int v = *c; '
                                           'for (volatile int k = 0; k < 50; k++); *c = v + n; }'),
        }
        for name, (old, new) in mutants.items():
            assert header.count(old) == 1, name
            ran = run_tally(name.replace(' ', '-').replace(',', ''), header.replace(old, new))
            assert ran.returncode != 0, f'tally mutant survived: {name}'
            print(f'caught: tally, {name}')
    finally:
        shutil.rmtree(work, ignore_errors=True)
    # The wiring: A counted for the thread at the fault, B looked at on every
    # entry and given to the thread at the resume's check, the line out
    # through the trace that keeps the TLS.
    wiring = (horizon_wine / 'source/fex_exceptions.c').read_text()
    check = wiring[wiring.index('static void fex_exception_window_check( const void *dump )'):]
    check = check[:check.index('\n}\n')]
    assert check.index('    if (ticks > FEX_WINDOW_TICKS)\n    {\n        fex_tally_add( &window_tally, wine_nx_thread_self_tid(), 0, 1 );') >= 0
    assert '    fex_tally_reloads( &window_tally, reloads );\n' \
           '    if ((line = fex_window_claim()))\n' \
           '        fex_window_leave( line, fex_tally_summary( &window_tally, armGetSystemTick(), line,' in check
    # The handler says nothing itself: it may hold sd_cache_mutex or
    # mapping_mutex at the fault, and a line is flushed through the SD cache.
    # Its lines wait for the flusher, which drains them every pass.
    for banned in ('wine_nx_runtime_trace', 'fex_window_trace', 'log_line'):
        assert banned not in check, f'the fault handler says a line itself: {banned}'
    assert check.count('fex_window_leave( line, 1 );') == 2
    drain = wiring[wiring.index('void wine_nx_fex_window_drain( void )\n{'):]
    drain = drain[:drain.index('\n}\n')]
    assert drain.index('wine_nx_runtime_trace( window_pending[i].line );') < \
        drain.index('__atomic_store_n( &window_pending[i].state, 0, __ATOMIC_RELEASE );')
    runtime_c = (horizon_wine / 'source/runtime.c').read_text()
    flusher = runtime_c[runtime_c.index('static void *log_flusher( void *arg )'):]
    flusher = flusher[:flusher.index('\n}\n')]
    assert 'wine_nx_fex_window_drain();' in flusher, 'the handler\'s lines are never said'
    intact = wiring[wiring.index('int wine_nx_fex_exception_dump_intact( const void *dump )\n{'):]
    intact = intact[:intact.index('\n}\n')]
    assert 'fex_tally_resume( &window_tally, wine_nx_thread_self_tid(),' in intact
    rearm = wiring[wiring.index('int wine_nx_fex_exception_dump_rearm( const void *dump )\n{'):]
    assert 'if (fex_exception_dump_intact( dump )) return 0;' in rearm[:rearm.index('\n}\n')]
    print('PASS FPU window tally by thread (%d mutants caught)' % len(mutants))


tally_check()
cc, run = tools()
if cc is None:
    print('SKIP exception FPU window: needs an AArch64 host or aarch64-linux-gnu-gcc with qemu-aarch64')
    sys.exit(0)

if len(sys.argv) == 3 and sys.argv[1] == '--source':
    numbers = measure(Path(sys.argv[2]).read_text(), cc, run)
    if isinstance(numbers, str):
        sys.exit('FAIL: ' + numbers)
    print('A %d places (%d unseen) of %d reached, B %d places of %d reached' % numbers)
    problem = judge(numbers)
    sys.exit('FAIL: ' + problem if problem else 0)

source = (horizon_wine / 'source/fex_context.S').read_text()
numbers = measure(source, cc, run)
problem = judge(numbers)
if problem:
    sys.exit('FAIL: ' + problem)
print('exception FPU window: a switch spoils a fault at %d places (%d unseen) of %d, a resume at %d of %d' % numbers)

entry_stores = re.search(r'    mrs x7, cntpct_el0\n(?:    (?:adrp|add|st1) .*\n)+    mrs x8, cntpct_el0\n    sub x7, x8, x7\n',
                         source)
assert entry_stores, 'the entry does not begin with its vector stores'
mutants = {
    'vector stores after the first checks': (entry_stores.group(0), '', '    mrs x2, tpidrro_el0\n',
                                             entry_stores.group(0) + '    mrs x2, tpidrro_el0\n'),
    'no second load on a switch': ('    b.hs .Lreload\n', '    nop\n', None, None),
    'the dump copied through the registers an old kernel loses': (
        '    add x5, x3, #288\n    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6], #64\n'
        '    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64\n',
        '    add x5, x3, #288\n    ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x6], #64\n'
        '    st1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x5], #64\n', None, None),
    'q8-q15 stored before the registers an old kernel loses': (
        '    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2], #64\n    st1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x2]\n',
        '', '    add x2, x2, :lo12:wine_nx_fex_vector_save\n    st1',
        '    add x2, x2, :lo12:wine_nx_fex_vector_save\n    add x2, x2, #384\n'
        '    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2], #64\n    st1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x2]\n'
        '    sub x2, x2, #448\n    st1'),
    'the deadline read after the loads': (
        '    mrs x3, cntpct_el0\n    add x3, x3, #FEX_VECTOR_RELOAD_TICKS\n', '    mrs x3, cntpct_el0\n',
        '    mrs x4, cntpct_el0\n    cmp x4, x3\n',
        '    mrs x4, cntpct_el0\n    sub x4, x4, x3\n    cmp x4, #FEX_VECTOR_RELOAD_TICKS\n'),
}
caught = 0
for name, (old, new, old2, new2) in mutants.items():
    assert source.count(old) == 1, name
    mutated = source.replace(old, new)
    if old2:
        assert mutated.count(old2) == 1, name
        mutated = mutated.replace(old2, new2)
    why = judge(measure(mutated, cc, run))
    if why is None:
        sys.exit('FAIL: mutant survived: ' + name)
    if why.startswith(('build:', 'run:')):
        sys.exit(f'FAIL: mutant "{name}" does not run: {why}')
    print(f'caught: {name} -- {why}')
    caught += 1
print('PASS exception FPU window (%d mutants caught)' % caught)
