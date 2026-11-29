#!/usr/bin/env python3
"""Where a 32-bit WoW64 thread's x86 code stands, for the stall report, the
crash report and [DIALOG] (horizon-wine/source/thread_profile.h
nx_prof_guest_x86 and its helpers; thread_profile.c guest_read, guest_format,
wine_nx_guest_x86_here).

tests/guest_x86.c runs the header on the host over a TEB, CPU area and FEX
state laid out with literal offsets: FEX at a gate, in translated code, with
a newer CPU area, going back into translated code while read, a state that
does not hold; Box64's CPU area; the calls before return addresses; the
stack scan. Each of a few mutants must fail it. The sources must read the
thread while it is paused and name the addresses after it runs again, and
[DIALOG] must say who showed the box. When FEX's sources are unpacked
(horizon-wine/toolchains/fex-2611* and fex-2609*, or WINE_NX_FEX_DIR), the
slots, the control bits (FEX-2609) or the CHPEv2 area (FEX-2611) and the
CPUState layout the header assumes are checked against each.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/thread_profile.h').read_text()
profile = (root / 'horizon-wine/source/thread_profile.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
driver = (root / 'dlls/win32u/winnx_drv.c').read_text()
test = (root / 'horizon-wine/tests/guest_x86.c').read_text()
work = Path(tempfile.mkdtemp(prefix='guest-x86-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


# Wine's side of the layout, checked when the runtime is built.
for check in ('FIELD_OFFSET( I386_CONTEXT, Eip ) == NX_PROF_I386_EIP',
              'FIELD_OFFSET( WOW64_CPURESERVED, Machine ) == NX_PROF_CPU_MACHINE',
              'IMAGE_FILE_MACHINE_I386 == NX_PROF_MACHINE_I386',
              'FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_MAX_NUMBER - 3] ) == NX_PROF_TEB_FEX_THREAD',
              'FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_MAX_NUMBER - 2] ) == NX_PROF_TEB_FEX_CONTROL'):
    assert f'C_ASSERT( {check} );' in runtime, check

# The stall report reads while the thread is paused and names after.
report = function(profile, 'void wine_nx_threads_report_stalled( void )')
paused = report.index('ThreadActivity_Paused')
runnable = report.index('svcSetThreadActivity( handle, ThreadActivity_Runnable );')
assert paused < report.index('guest_read( registry[i].teb, &ctx, &guest, guest_stack, NX_GUEST_STACK_WORDS );') < runnable
assert runnable < report.index('pthread_mutex_unlock( &profile_mutex );', runnable) < report.index('guest_format(')
assert "kind == 'w'" in report
read = function(profile, 'static void guest_read(')
for banned in ('image_at', 'name_address', 'pthread_mutex', 'malloc', 'trace'):
    assert banned not in read, banned
assert 'wine_nx_box64_pc_to_x86( ctx->pc.x, &x86 )' in read
# Guest memory through a fixed-low game's alias window (virtual.c).
assert 'host = guest_host( esp );' in read and 'nx_prof_x86_frames_moved( esp,' in read
assert 'memcpy( stack, (const void *)(uintptr_t)host, w->words * 4 );' in read
assert 'host = guest_host( address - 8 );' in function(profile, 'static int guest_is_return(')
here = function(profile, 'size_t wine_nx_guest_x86_here(')
assert 'guest_read( (uintptr_t)teb, NULL, &w, stack, NX_GUEST_HERE_WORDS );' in here

# [DIALOG]: who showed the box, after the line that says what it is.
note = function(driver, 'static void nx_note_dialog( HWND hwnd )')
assert note.index('"[DIALOG] title=') < note.index('wine_nx_guest_x86_here( NtCurrentTeb(), text, sizeof(text) )') \
    < note.index('"[DIALOG] shown by thread %04x, %s"')
assert 'extern size_t wine_nx_guest_x86_here( const void *teb, char *buf, size_t size ) __attribute__((weak));' in driver

# FEX's side, against its sources when they are there.
candidates = [Path(os.environ['WINE_NX_FEX_DIR'])] if os.environ.get('WINE_NX_FEX_DIR') else []
for version in ('fex-2611*', 'fex-2609*'):
    found = [path for path in sorted((root / 'horizon-wine/toolchains').glob(version)) +
             sorted((Path.home() / 'autorun/horizon-wine/toolchains').glob(version))
             if (path / 'Source/Windows/WOW64/Module.cpp').exists()]
    candidates += found[:1]
checked = []
for fex in (path for path in candidates if (path / 'Source/Windows/WOW64/Module.cpp').exists()):
    module = (fex / 'Source/Windows/WOW64/Module.cpp').read_text()
    assert 'THREAD_STATE = WOW64_TLS_MAX_NUMBER - 3,' in module
    assert 'CONTROL_WORD = WOW64_TLS_MAX_NUMBER - 2,' in module
    winternl = (fex / 'Source/Windows/include/winternl.h').read_text()
    assert '#define WOW64_TLS_MAX_NUMBER 19' in winternl
    sys = module[module.index('static void HandleSyscallImpl'):]
    sys = sys[:sys.index('void HandleSyscall(')]
    if 'namespace ControlBits' in module:
        # FEX-2609: the control word
        assert re.search(r'IN_JIT \{1U << 0\}', module) and re.search(r'WOW_CPU_AREA_DIRTY \{1U << 2\}', module)
        unlock = 'Context::UnlockJITContext(TLS);'
    else:
        # FEX-2611: InSimulation, the first byte of the CHPEv2 area at the 64-bit
        # TEB's ChpeV2CpuAreaInfo (0x1788), set on entry and cleared at a gate
        assert 'CHPE_V2_CPU_AREA_INFO*& CpuArea() const {' in module
        assert 'return reinterpret_cast<__TEB*>(TEB)->ChpeV2CpuAreaInfo;' in module
        assert 'TLS.CpuArea()->InSimulation = -1;' in module and 'CpuArea->InSimulation = 0;' in module
        assert re.search(r'BOOLEAN InSimulation; +/\* 000 \*/', winternl)
        assert re.search(r'CHPE_V2_CPU_AREA_INFO\* ChpeV2CpuAreaInfo; /\* +/1788 \*/', winternl)
        unlock = 'Context::UnlockJITContext();'
    # rip and the continuation's esp are set before the gate says so.
    for gate in sys.split('} else if')[0:2]:
        assert gate.index('Frame->State.rip = ReturnRIP;') < gate.index(unlock), gate
    core = (fex / 'FEXCore/include/FEXCore/Core/CoreState.h').read_text()
    state = core[core.index('struct alignas(64) CPUState {'):]
    state = state[state.index('// Cacheline: 0'):]
    fields = re.findall(r'^\s+(?:NonAtomicRefCounter<uint64_t>|uint64_t|uint32_t) (\w+(?:\[16\])?)', state[:state.index('L1Pointer')],
                        re.M)
    assert fields == ['InlineJITBlockHeader', 'DeferredSignalRefCount', 'pf_raw', 'af_raw', 'rip', 'gregs[16]'], fields
    internal = (fex / 'FEXCore/include/FEXCore/Debug/InternalThreadState.h').read_text()
    body = internal[internal.index('InternalThreadState : public FEXCore::Allocator::FEXAllocOperators {'):]
    first = [line.strip() for line in body.splitlines()[1:] if line.strip() and not line.strip().startswith('//')][0]
    assert first == 'FEXCore::Core::CpuStateFrame* const CurrentFrame = &BaseFrameState;', first
    print(f'FEX layout matches {fex}')
    checked.append(fex)
if not checked:
    print('FEX sources not unpacked here: its layout not checked')


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'thread_profile.h').write_text(text)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            f'-I{tree}', str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

mutants = {
    'translated code taken for a gate': ('        if (control & NX_PROF_FEX_IN_JIT) return NX_PROF_X86_IN_JIT;\n', ''),
    'the stale CPU area under FEX': ('if (!(control & NX_PROF_FEX_AREA_DIRTY))', 'if (0)'),
    'the newer CPU area ignored': ('if (!(control & NX_PROF_FEX_AREA_DIRTY))', 'if (1)'),
    'rip read from the wrong field': ('#define NX_PROF_FEX_RIP         24', '#define NX_PROF_FEX_RIP         16'),
    'ebp taken for esp': ('#define NX_PROF_FEX_REG_ESP     4', '#define NX_PROF_FEX_REG_ESP     5'),
    'the wrong TLS slot': ('#define NX_PROF_TEB_FEX_THREAD  0x1500', '#define NX_PROF_TEB_FEX_THREAD  0x1508'),
    'eip from the wrong field': ('#define NX_PROF_I386_EIP        0xb8', '#define NX_PROF_I386_EIP        0xbc'),
    'any machine taken': ('    if ((mem->read32( cpu ) >> 16) != NX_PROF_MACHINE_I386) return NX_PROF_X86_UNKNOWN;\n', ''),
    'a frame outside its state': ('frame <= thread || frame - thread >= NX_PROF_FEX_THREAD_SPAN || ', ''),
    'FEX-2611\'s area ignored': ('        if (mem->readable( teb + NX_PROF_TEB_CHPE, 8 )) chpe = mem->read64( teb + NX_PROF_TEB_CHPE );\n',
                                 ''),
    'InSimulation not read': ('    if (chpe) return (mem->read32( chpe ) & 0xff)', '    if (0 && chpe) return (mem->read32( chpe ) & 0xff)'),
    'the wrong CHPEv2 field': ('(mem->read32( chpe ) & 0xff)', '(mem->read32( chpe ) & 0xff00)'),
    'the area taken unread': ('        if (chpe && ((chpe & 7) || !mem->readable( chpe, 4 ))) return NX_PROF_X86_UNKNOWN;\n', ''),
    'the control word not read again': (
        'return nx_prof_fex_control( teb, chpe, mem ) == control ? NX_PROF_X86_FEX : NX_PROF_X86_UNKNOWN;',
        'return NX_PROF_X86_FEX;'),
    'call rel32 one byte off': ('if (code[3] == 0xe8) return 1;', 'if (code[2] == 0xe8) return 1;'),
    'jumps taken for calls': ('if ((rm & 0xf8) == 0xd0) return 1;', 'if ((rm & 0xc0) == 0xc0) return 1;'),
    'the stack scan repeats itself': ('        if (j == n) out[n++] = word;', '        out[n++] = word;'),
    'the alias window ignored': ('uint32_t next = read( ebp + delta ), ret = read( (uint64_t)ebp + 4 + delta );',
                                 'uint32_t next = read( ebp ), ret = read( (uint64_t)ebp + 4 ) + 0 * delta;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Guest x86 check passed; scratch in {work}')
