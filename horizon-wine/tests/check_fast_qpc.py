#!/usr/bin/env python3
"""QueryPerformanceCounter without a system call (fast-qpc).

The unix side (dlls/ntdll/unix/virtual.c, usd_init_qpc) fills
KUSER_SHARED_DATA's QpcFrequency and our fields after it
(include/wine/horizon_qpc.h); kernelbase (dlls/kernelbase/sync.c, init_qpc,
QueryPerformanceCounter) reads the system counter itself, through FEX's
RDTSC in a 32-bit game, and must give what NtQueryPerformanceCounter gives,
horizon_interrupt_time: libnx's armTicksToNs over 100, at 10 MHz.

Both are cut out and run on the host (tests/fast_qpc.c) with the counter,
the TSC and CPUID played there, twice: with the 32-bit halves of i386 and
with the 64-bit multiply of ARM64. Values equal the unix side's over the
range and in order; fast-qpc off, Box64, a counter or CPUID that does not
fit, and a copy of the page keep the system call. Then each of the mutants
must fail.

Kernelbase says in one [QPC] line of the log which way it reads the
counter and why not in the process (init_qpc, qpc_note): earlier 64-bit games
still made the system call up to 290 thousand times in 10 s and nothing told
whether kernelbase had taken the fast way. The host test
checks the line for each case.

The ARM64 way of kernelbase, CNTPCT_EL0 read in place of
FEX's RDTSC, which is the one 64-bit games take (ARM64EC kernelbase.dll),
was never built here. Now the same cases are built for aarch64 and run under
qemu-aarch64 (the counter played: qemu's user mode traps CNTPCT_EL0 as Linux
does), the reader is built for ARM64EC with llvm-mingw, and in both binaries
every read of CNTPCT_EL0 must come right after an ISB. ARM's own mutants and
some shared ones must fail there. A missing tool is a failure, not a skip:
WINE_NX_LLVM_MINGW (llvm-mingw's folder; else toolchains/llvm-mingw-* of this
tree or of ~/autorun), WINE_NX_AARCH64_CC, WINE_NX_QEMU_AARCH64."""
from pathlib import Path
import glob
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
paths = {
    'virtual': root / 'dlls/ntdll/unix/virtual.c',
    'sync': root / 'dlls/kernelbase/sync.c',
    'header': root / 'include/wine/horizon_qpc.h',
}
sources = {name: path.read_text() for name, path in paths.items()}
harness = (root / 'horizon-wine/tests/fast_qpc.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
spec = (root / 'dlls/kernelbase/kernelbase.spec').read_text()
wdm = (root / 'include/ddk/wdm.h').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def span(text, start_marker, end_marker):
    """From start_marker to the end of the function that end_marker opens."""
    start = text.index(start_marker)
    end = text.index('\n}\n', text.index(end_marker, start)) + 3
    return text[start:end]


def cut_unix(text):
    cut = span(text, '/* settings.json fast-qpc (runtime.c)', 'static void usd_init_qpc( KUSER_SHARED_DATA *data )')
    for old, new in (('__asm__ __volatile__( "mrs %0, cntfrq_el0" : "=r" (frequency) );', 'frequency = test_frequency;'),
                     ('__asm__ __volatile__( "isb\\n\\tmrs %0, cntpct_el0" : "=r" (now) :: "memory" );', 'now = test_now;')):
        assert cut.count(old) == 1, old
        cut = cut.replace(old, new)
    return cut


ARM_READ = re.compile(r'__asm__ __volatile__\( "[^"]*cntpct_el0" : "=r" \(ret\) :: "memory" \);')


def cut_kernelbase(text, fake_arm_counter=False):
    cut = span(text, '/* Autorun (Horizon): QueryPerformanceCounter without the system call',
               'BOOL WINAPI DECLSPEC_HOTPATCH QueryPerformanceCounter( LARGE_INTEGER *counter )')
    for old, new in (('__asm__ __volatile__( "rdtsc" : "=a" (low), "=d" (high) );', 'fake_rdtsc( &low, &high );'),
                     ('__asm__ __volatile__( "cpuid" : "=a" (regs[0]), "=b" (regs[1]), "=c" (regs[2]), "=d" (regs[3])\n'
                      '                          : "a" (leaf), "c" (0) );', 'fake_cpuid( leaf, regs );'),
                     ('sizeof(void *) == 4', 'test_32bit')):
        assert cut.count(old) == 1, old
        cut = cut.replace(old, new)
    if fake_arm_counter:
        cut, n = ARM_READ.subn('ret = fake_cntpct();', cut)
        assert n == 1, 'the ARM64 read of CNTPCT_EL0'
    return cut


def wiring(srcs, rt, sp):
    """What the host build cannot see: where each piece is called from."""
    sync, virtual = srcs['sync'], srcs['virtual']
    init = span(sync, 'void init_user_shared_data(void)', 'void init_user_shared_data(void)')
    clock = span(virtual, 'void wine_nx_start_user_shared_data_clock(void)',
                 'void wine_nx_start_user_shared_data_clock(void)')
    main_rt = rt[rt.index('int main( int argc, char **argv )'):]
    checks = [
        # kernelbase decides once, after it knows where the page is
        init.rstrip().endswith('init_qpc();\n}'),
        init.index('user_shared_data = *ptr;') < init.index('init_qpc();'),
        # the unix side fills the fields before the clock thread runs
        clock.index('usd_init_qpc( data );') < clock.index('pthread_create('),
        'int wine_nx_fast_qpc = 1;' in virtual,
        # kernelbase has its own QueryPerformanceCounter, the frequency stays ntdll's 10 MHz
        '\n@ stdcall QueryPerformanceCounter(ptr)\n' in sp,
        '\n@ stdcall QueryPerformanceFrequency(ptr) ntdll.RtlQueryPerformanceFrequency\n' in sp,
        # settings.json fast-qpc, on unless set false; the translator before the page is filled; the line after
        main_rt.count('wine_nx_fast_qpc = wine_nx_config_bool( &runtime_config, "fast-qpc", 1 );') == 1,
        main_rt.count('wine_nx_fast_qpc_x86 = target_machine != IMAGE_FILE_MACHINE_I386 || runtime_fex;') == 1,
        main_rt.index('"fast-qpc", 1 );') < main_rt.index('wine_nx_fast_qpc_x86 = target_machine') <
        main_rt.index('wine_nx_start_user_shared_data_clock();') <
        main_rt.index('"[INIT] QueryPerformanceCounter %s (fast-qpc)"'),
        # the counter's 100 ns are the unix side's own
        'return horizon_ticks_to_interrupt_time( armGetSystemTick() );' in horizon,
        'return armTicksToNs( ticks ) / 100;' in horizon,
        'C_ASSERT( sizeof(KUSER_SHARED_DATA) == 0x738 );' in wdm,
    ]
    return all(checks)


work = Path(tempfile.mkdtemp(prefix='fast-qpc-', dir=os.environ.get('TMPDIR')))


def tool(env, *names):
    """The one $env names, else the first of names on PATH."""
    for name in [os.environ[env]] if os.environ.get(env) else names:
        if shutil.which(name):
            return shutil.which(name)
    raise SystemExit(f'FAIL: no {os.environ.get(env) or names[0]} for the ARM64 part ({env}): '
                     'not skipped, the check needs it')


def llvm_mingw():
    if os.environ.get('WINE_NX_LLVM_MINGW'):
        places = [os.environ['WINE_NX_LLVM_MINGW']]
    else:
        places = sorted(glob.glob(str(root / 'horizon-wine/toolchains/llvm-mingw-*')))
        places += sorted(glob.glob(os.path.expanduser('~/autorun/horizon-wine/toolchains/llvm-mingw-*')))
    for place in places:
        if not place:
            continue
        for b in (Path(place) / 'bin', Path(place)):
            if (b / 'arm64ec-w64-mingw32-clang').is_file() and (b / 'llvm-objdump').is_file():
                return b
    raise SystemExit('FAIL: no llvm-mingw with arm64ec-w64-mingw32-clang (WINE_NX_LLVM_MINGW, '
                     'toolchains/llvm-mingw-*, ~/autorun/horizon-wine/toolchains/llvm-mingw-*): '
                     'the ARM64EC part is not skipped')


aarch64_cc = tool('WINE_NX_AARCH64_CC', 'aarch64-linux-gnu-gcc')
aarch64_objdump = tool('WINE_NX_AARCH64_OBJDUMP', 'aarch64-linux-gnu-objdump')
qemu = tool('WINE_NX_QEMU_AARCH64', 'qemu-aarch64-static', 'qemu-aarch64')
mingw = llvm_mingw()
arm_flags = ['-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
             '-DQPC_ARM']


def isb_before_every_read(objdump):
    """Every read of CNTPCT_EL0 in the disassembly right after an ISB; how many."""
    insns = [m.group(1).strip().lower() for m in
             re.finditer(r'^\s*[0-9a-f]+:\s+(?:[0-9a-f]{8}|(?:[0-9a-f]{2} ){4})\s+(.*)$', objdump, re.M)]
    reads = [i for i, insn in enumerate(insns) if insn.startswith('mrs') and 'cntpct_el0' in insn]
    if not reads:
        return 'no read of CNTPCT_EL0'
    bare = [insns[i - 1] for i in reads if i == 0 or not insns[i - 1].startswith('isb')]
    return f'{len(bare)} of {len(reads)} reads of CNTPCT_EL0 without an ISB before (after {bare[:3]})' if bare \
        else len(reads)


def run_arm(name, srcs):
    """ARM64EC built, aarch64 built and run under qemu; the first stage that fails, or 0."""
    tree = work / ('arm-' + name)
    (tree / 'include/wine').mkdir(parents=True)
    (tree / 'include/wine/horizon_qpc.h').write_text(srcs['header'])
    real = harness.replace('USD_INIT\n', cut_unix(srcs['virtual'])).replace('KERNELBASE\n', cut_kernelbase(srcs['sync']))
    (tree / 'real.c').write_text(real)
    (tree / 'test.c').write_text(harness.replace('USD_INIT\n', cut_unix(srcs['virtual']))
                                        .replace('KERNELBASE\n', cut_kernelbase(srcs['sync'], True)))
    inc = ['-I', str(tree / 'include')]
    out = []
    # ARM64EC: the reader as kernelbase.dll has it, the asm kept; built and linked, not run.
    machine = '-DQPC_EXPECT_MACHINE="ARM64EC, the system counter"'
    built = subprocess.run([str(mingw / 'arm64ec-w64-mingw32-clang'), *arm_flags, machine, *inc,
                            str(tree / 'real.c'), '-o', str(tree / 'arm64ec.exe')], capture_output=True, text=True)
    if built.returncode:
        return 'arm64ec-build', built.stdout + built.stderr
    # the product's own format string, not the harness's expectation
    if b'[QPC] kernelbase (ARM64EC, the system counter): QueryPerformanceCounter is read in the process' \
            not in (tree / 'arm64ec.exe').read_bytes():
        return 'arm64ec-line', 'the [QPC] line does not name ARM64EC'
    dis = subprocess.run([str(mingw / 'llvm-objdump'), '-d', str(tree / 'arm64ec.exe')],
                         capture_output=True, text=True, check=True).stdout
    reads = isb_before_every_read(dis)
    if not isinstance(reads, int):
        return 'arm64ec-asm', reads
    if re.search(r'\brdtsc\b', dis):
        return 'arm64ec-asm', 'RDTSC in the ARM64EC build'
    out.append(f'ARM64EC: built and linked, {reads} reads of CNTPCT_EL0, each after an ISB, the line names ARM64EC\n')
    # aarch64: the same asm in an object; the cases run under qemu with the counter played.
    machine = '-DQPC_EXPECT_MACHINE="ARM64, the system counter"'
    built = subprocess.run([aarch64_cc, *arm_flags, machine, *inc, '-c', str(tree / 'real.c'), '-o', str(tree / 'real.o')],
                           capture_output=True, text=True)
    if built.returncode:
        return 'aarch64-build', built.stdout + built.stderr
    dis = subprocess.run([aarch64_objdump, '-d', str(tree / 'real.o')], capture_output=True, text=True, check=True).stdout
    reads = isb_before_every_read(dis)
    if not isinstance(reads, int):
        return 'aarch64-asm', reads
    out.append(f'aarch64: {reads} reads of CNTPCT_EL0, each after an ISB\n')
    built = subprocess.run([aarch64_cc, *arm_flags, machine, '-static', '-fsanitize=undefined',
                            '-fsanitize-undefined-trap-on-error', *inc, str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return 'aarch64-build', built.stdout + built.stderr
    ran = subprocess.run([qemu, str(tree / 'test')], capture_output=True, text=True, timeout=900)
    if ran.returncode:
        return 'aarch64-run', f'[aarch64 under qemu, rc {ran.returncode}]\n' + ran.stdout + ran.stderr
    return 0, ''.join(out) + ''.join('aarch64: ' + line + '\n' for line in ran.stdout.splitlines())


def run(name, srcs):
    tree = work / name
    (tree / 'include/wine').mkdir(parents=True)
    (tree / 'include/wine/horizon_qpc.h').write_text(srcs['header'])
    (tree / 'test.c').write_text(harness.replace('USD_INIT\n', cut_unix(srcs['virtual']))
                                        .replace('KERNELBASE\n', cut_kernelbase(srcs['sync'])))
    for variant, extra in (('halves', ['-DHORIZON_QPC_HALVES']), ('int128', [])):
        exe = tree / f'test-{variant}'
        built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                                '-Wno-unused-parameter', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                                *extra, '-I', str(tree / 'include'), str(tree / 'test.c'), '-o', str(exe)],
                               capture_output=True, text=True)
        if built.returncode:
            return 'build', built.stdout + built.stderr
        ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
        if ran.returncode:
            return ran.returncode, f'[{variant}]\n' + ran.stdout + ran.stderr
    return 0, ran.stdout


assert wiring(sources, runtime, spec), 'wiring'
rc, out = run('original', sources)
print(out, end='')
assert rc == 0, f'the original does not pass ({rc}):\n{out}'
rc, out = run_arm('original', sources)
print(out, end='')
assert rc == 0, f'the original does not pass on ARM ({rc}):\n{out}'

mutants = {
    'multiplier rounded down': ('header', '(((unsigned __int128)10000000 << 64) + frequency - 1) / frequency',
                                '(((unsigned __int128)10000000 << 64)) / frequency'),
    "halves lose the high part's carry": ('header', '(low_low >> 32) + (unsigned int)high_low + low_high',
                                          '(low_low >> 32) + high_low + low_high'),
    'TSC not shifted back': ('sync', 'return ((ULONGLONG)high << 32 | low) >> qpc_shift;',
                             'return ((ULONGLONG)high << 32 | low);'),
    'no check against the system call': ('sync', '    if (before > (ULONGLONG)system.QuadPart || (ULONGLONG)system.QuadPart > after)\n',
                                         '    if (0)\n'),
    'Box64 not refused': ('sync', '(flags & SHARED_GLOBAL_FLAGS_QPC_BYPASS_DISABLE_32BIT))', '(flags & 0))'),
    'invariant TSC not asked': ('sync', '    if (!(regs[3] & (1u << 8))) return "the TSC is not invariant (CPUID 0x80000007)";\n', ''),
    'counter rate not compared': ('sync', ' || regs[2] != qpc->frequency)\n', ')\n'),
    # A scale that is not a power of two is refused twice: by its own check and
    # by the check against the system call, which a TSC at that rate cannot
    # pass; so dropping the first alone changes nothing to see.
    'rate over 1 taken': ('sync', 'if (regs[0] != 1 || !regs[1]', 'if (!regs[1]'),
    'leaf 0x15 not asked for': ('sync', '    if (regs[0] < 0x15) return "no CPUID leaf 0x15";\n', ''),
    'a copy of the page taken': ('sync', '    if (qpc->page != (ULONG_PTR)user_shared_data)\n', '    if (0)\n'),
    'no line when taken': ('sync', '    qpc_in_process = TRUE;\n    qpc_note( NULL );\n', '    qpc_in_process = TRUE;\n'),
    'no line when refused': ('sync', '        qpc_note( "no multiplier" );\n', ''),
    'the refusal not said': ('sync', '        if (tsc)\n        {\n            qpc_note( tsc );\n',
                             '        if (tsc)\n        {\n            qpc_note( "" );\n'),
    'always in the process': ('sync', '    if (!qpc_in_process) return RtlQueryPerformanceCounter( counter );\n', ''),
    'unix: switch ignored': ('virtual', '    if (!wine_nx_fast_qpc)\n', '    if (0)\n'),
    'unix: Box64 not marked': ('virtual', '(wine_nx_fast_qpc_x86 ? 0 : SHARED_GLOBAL_FLAGS_QPC_BYPASS_DISABLE_32BIT)', '0'),
    'unix: rate not checked against armTicksToNs': ('virtual', '    if (!multiplier || i < ARRAY_SIZE(ticks))\n',
                                                     '    if (!multiplier)\n'),
    "unix: Windows' frequency not filled": ('virtual', '    data->QpcFrequency = TICKSPERSEC;\n', ''),
}
for name, (where, old, new) in mutants.items():
    assert sources[where].count(old) == 1, name
    changed = dict(sources, **{where: sources[where].replace(old, new)})
    rc, out = run(re.sub(r'\W+', '-', name).strip('-'), changed)
    if rc == 'build':
        raise SystemExit(f'FAIL: mutant "{name}" does not build:\n{out}')
    assert rc != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# ARM64 and ARM64EC: each mutant must fail at the stage named, not elsewhere
# (a mutant that only stops the build somewhere else would hide).
arm_mutants = {
    'ARM64EC reads FEX\'s RDTSC': ('arm64ec-build', 'sync',
        '#if defined(__arm64ec__) || defined(__aarch64__)\n    ULONGLONG ret;', '#if defined(__aarch64__)\n    ULONGLONG ret;'),
    'ARM64EC asks CPUID for a TSC': ('arm64ec-build', 'sync',
        '#if !defined(__arm64ec__) && !defined(__aarch64__)\n#if defined(__i386__) || defined(__x86_64__)\n    {',
        '#if !defined(__aarch64__)\n#if defined(__i386__) || defined(__x86_64__)\n    {'),
    'the line names x86_64 on ARM64EC': ('arm64ec-line', 'sync',
        '#if defined(__arm64ec__)\n#define QPC_MACHINE "ARM64EC, the system counter"\n#elif',
        '#if 0\n#define QPC_MACHINE "ARM64EC, the system counter"\n#elif'),
    'no barrier before the read': ('arm64ec-asm', 'sync', '"isb\\n\\tmrs %0, cntpct_el0"', '"mrs %0, cntpct_el0"'),
    'ARM64 refused as a machine without a counter': ('aarch64-run', 'sync',
        '#if !defined(__arm64ec__) && !defined(__aarch64__)\n#if defined(__i386__) || defined(__x86_64__)\n    {',
        '#if !defined(__arm64ec__)\n#if defined(__i386__) || defined(__x86_64__)\n    {'),
    'the line names another machine on ARM64': ('aarch64-run', 'sync',
        '#define QPC_MACHINE "ARM64, the system counter"', '#define QPC_MACHINE "ARM64"'),
    'ARM64: no check against the system call': ('aarch64-run', 'sync',
        '    if (before > (ULONGLONG)system.QuadPart || (ULONGLONG)system.QuadPart > after)\n', '    if (0)\n'),
    'ARM64: a copy of the page taken': ('aarch64-run', 'sync',
        '    if (qpc->page != (ULONG_PTR)user_shared_data)\n', '    if (0)\n'),
    'ARM64: always in the process': ('aarch64-run', 'sync',
        '    if (!qpc_in_process) return RtlQueryPerformanceCounter( counter );\n', ''),
    'ARM64: the multiplier rounded down': ('aarch64-run', 'header',
        '(((unsigned __int128)10000000 << 64) + frequency - 1) / frequency',
        '(((unsigned __int128)10000000 << 64)) / frequency'),
    'ARM64: unix switch ignored': ('aarch64-run', 'virtual', '    if (!wine_nx_fast_qpc)\n', '    if (0)\n'),
}
for name, (stage, where, old, new) in arm_mutants.items():
    assert sources[where].count(old) == 1, name
    changed = dict(sources, **{where: sources[where].replace(old, new)})
    rc, out = run_arm(re.sub(r'\W+', '-', name).strip('-'), changed)
    assert rc != 0, f'mutant survived: {name}'
    assert rc == stage, f'mutant "{name}" failed at {rc}, not at {stage}:\n{out[-2000:]}'
    print(f'mutant fails as it should: {name} ({stage})')

wired_mutants = {
    'forwarded to ntdll again': ('spec', '\n@ stdcall QueryPerformanceCounter(ptr)\n',
                                 '\n@ stdcall QueryPerformanceCounter(ptr) ntdll.RtlQueryPerformanceCounter\n'),
    'off by default': ('runtime', '"fast-qpc", 1 );', '"fast-qpc", 0 );'),
    'translator set after the page': ('runtime',
        '    if (&wine_nx_fast_qpc_x86) wine_nx_fast_qpc_x86 = target_machine != IMAGE_FILE_MACHINE_I386 || runtime_fex;\n'
        '    wine_nx_start_user_shared_data_clock();\n',
        '    wine_nx_start_user_shared_data_clock();\n'
        '    if (&wine_nx_fast_qpc_x86) wine_nx_fast_qpc_x86 = target_machine != IMAGE_FILE_MACHINE_I386 || runtime_fex;\n'),
    'kernelbase decides before it knows the page': ('sync', '        user_shared_data = *ptr;\n    init_qpc();\n',
                                                    '        user_shared_data = *ptr;\n'),
    'fields filled after the clock starts': ('virtual', '    usd_init_qpc( data );\n    usd_update_time();\n',
                                             '    usd_update_time();\n'),
}
for name, (where, old, new) in wired_mutants.items():
    texts = {'spec': spec, 'runtime': runtime, 'sync': sources['sync'], 'virtual': sources['virtual']}
    assert texts[where].count(old) == 1, name
    texts[where] = texts[where].replace(old, new)
    try:
        ok = wiring({'sync': texts['sync'], 'virtual': texts['virtual']}, texts['runtime'], texts['spec'])
    except ValueError:
        ok = False
    assert not ok, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

shutil.rmtree(work)
print('fast QPC check passed')
