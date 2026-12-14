#!/usr/bin/env python3
"""Where a 32-bit WoW64 thread's x86 code stands, for the stall report, the
crash report and [DIALOG] (horizon-wine/source/thread_profile.h
nx_prof_guest_x86 and its helpers; thread_profile.c guest_read, guest_format,
wine_nx_guest_x86_here).

tests/guest_x86.c runs the header on the host over a TEB, CPU area and FEX
state laid out with literal offsets: FEX at a gate, in translated code, with
a newer CPU area, going back into translated code while read, a state that
does not hold; Box64's CPU area; the calls before return addresses; the
stack scan; a 64-bit game's thread under FEX-2611 as ARM64EC: the guest
instruction in a translated block from FEX's RIP entries, by lr in code the
block called, State.rip outside, sp out of translated code, a pair or block
that does not hold. Each of a few mutants must fail it. The sources must read the
thread while it is paused and name the addresses after it runs again, and
[DIALOG] must say who showed the box. When FEX's sources are unpacked
(horizon-wine/toolchains/fex-2611* and fex-2609*, or WINE_NX_FEX_DIR), the
slots, the control bits (FEX-2609) or the CHPEv2 area (FEX-2611) and the
CPUState layout the header assumes are checked against each; against
FEX-2611 also the x64 side: the CHPEv2 area's frame and thread, x28, x23 and
x29, the block's header, tail and RIP entries -- the last by FEX's own
vl64pair encoder against the header's decoder.

The sampling profiler puts samples in FEX's code cache down to the game's
code the same way, for 32-bit WoW64 threads too (nx_prof_guest_x86_jit:
the frame from the TLS slot, esp and ebp in x8 and x9, x32::SRA, checked
against FEX's sources; nx_prof_fex_way): read while the thread is paused,
counted by guest module, and a [PROF] FEX line says how each was found --
its text is checked on the host from the source's own report_fex.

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
assert paused < report.index('guest_read( registry[i].teb, &ctx, &guest, guest_stack.x86, NX_GUEST_STACK_WORDS );') < runnable
assert runnable < report.index('pthread_mutex_unlock( &profile_mutex );', runnable) < report.index('guest_format(')
# x64 under FEX: read when the x86 reading found nothing, while paused; the
# host frame chain left out in translated code (x29 is the game's rbp); named
# after.
x64 = 'guest_read_x64( registry[i].teb, &ctx, &guest64, guest_stack.x64, NX_GUEST_STACK_WORDS / 2 );'
assert paused < report.index('if (guest.where == NX_PROF_X86_UNKNOWN)') < report.index(x64) < runnable
assert report.index(x64) < report.index('!guest_x64_translated( &guest64 ) ? walk_callers( &ctx, callers ) : 0;') < runnable
assert runnable < report.index('guest_format_x64( &guest64, guest_stack.x64, line, len );')
read64 = function(profile, 'static void guest_read_x64(')
for banned in ('image_at', 'name_address', 'pthread_mutex', 'malloc', 'trace'):
    assert banned not in read64, banned
assert 'ctx->cpu_gprs[NX_PROF_X64_RSP_REG].x' in read64 and 'ctx->cpu_gprs[NX_PROF_FEX_STATE_REG].x, ctx->fp' in read64
assert 'if (!readable_size( rsp, 8, &info )) return;' in read64
# rbx, xmm6 and xmm7 from the paused thread's context, shown only where the header says they are the guest's
assert 'ctx->cpu_gprs[NX_PROF_X64_RBX_REG].x' in read64
assert 'memcpy( host.v6, &ctx->fpu_gprs[NX_PROF_X64_XMM6_VREG], sizeof(host.v6) );' in read64
assert 'memcpy( host.v7, &ctx->fpu_gprs[NX_PROF_X64_XMM7_VREG], sizeof(host.v7) );' in read64
assert read64.index('memcpy( host.v7') < read64.index('nx_prof_guest_x64(')
format64 = function(profile, 'static int guest_format_x64(')
assert 'if (w->regs.guest) len = guest_format_x64_regs( &w->regs, line, len );' in format64
regs64 = function(profile, 'static int guest_format_x64_regs(')
assert 'if (regs->field_read)' in regs64 and 'regs->xmm6[1]' in regs64 and 'regs->xmm7[0] )' in regs64
translated = function(profile, 'static int guest_x64_translated(')
assert 'NX_PROF_X64_EXACT' in translated and 'NX_PROF_X64_DISPATCH' in translated and 'NATIVE' not in translated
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

# The sampler: FEX's code cache read while the thread is paused, the x64
# reading first, the way counted after it runs again; the report says it.
sampler = function(profile, 'static void sampler( void *arg )')
s_paused = sampler.index('svcSetThreadActivity( target->handle, ThreadActivity_Paused )')
s_runnable = sampler.index('svcSetThreadActivity( target->handle, ThreadActivity_Runnable );')
s_fex = sampler.index('fex_sample( target->teb, &ctx, &guest, x86_callers, &x86_count )')
assert s_paused < sampler.index('wine_nx_box64_pc_to_x86( ctx.pc.x, &x86 )') < s_fex < s_runnable
assert sampler.index('else if (!in_runtime( ctx.pc.x ) &&') < s_fex
assert s_runnable < sampler.index('if (way >= 0) target->fex[way]++;')
assert 'way = -1;' in sampler and 'x86 = guest;' in sampler
sample = function(profile, 'static int fex_sample(')
for banned in ('image_at', 'name_address', 'pthread_mutex', 'malloc', 'trace'):
    assert banned not in sample, banned
assert sample.index('nx_prof_guest_x64( teb, &host, &live_memory, &regs )') < \
    sample.index('nx_prof_guest_x86_jit( teb, &host, &live_memory, &regs )') < \
    sample.index('walk_x86_frames( (uint32_t)regs.rsp, (uint32_t)regs.rbp, x86_callers )')
hostregs = function(profile, 'static void fex_host_regs(')
for line in ('host->x8 = ctx->cpu_gprs[NX_PROF_X86_ESP_REG].x;', 'host->x9 = ctx->cpu_gprs[NX_PROF_X86_EBP_REG].x;',
             'host->x28 = ctx->cpu_gprs[NX_PROF_FEX_STATE_REG].x;', 'host->lr = ctx->lr;'):
    assert line in hostregs, line
frames = function(profile, 'static unsigned int walk_x86_frames(')
assert 'uint64_t host = guest_host( esp ), delta = host - esp;' in frames and 'nx_prof_x86_frames_moved(' in frames
assert 'report_fex( target, line );' in function(profile, 'static void profile_report(')
# The stall report: in FEX's translated code, the block's instruction.
assert read.index('if (ctx && w->where == NX_PROF_X86_IN_JIT)') < read.index('nx_prof_guest_x86_jit( teb, &regs, &live_memory, &jit )')
assert 'if (w->fex_way != NX_PROF_FEX_EXACT) return;' in read

# FEX's side, against its sources when they are there.
candidates = [Path(os.environ['WINE_NX_FEX_DIR'])] if os.environ.get('WINE_NX_FEX_DIR') else []
for version in ('fex-2611*', 'fex-2609*'):
    found = [path for path in sorted((root / 'horizon-wine/toolchains').glob(version)) +
             sorted((Path.home() / 'autorun/horizon-wine/toolchains').glob(version))
             if (path / 'Source/Windows/WOW64/Module.cpp').exists()]
    candidates += found[:1]
checked = []


def fex_x64(fex):
    """The x64 (ARM64EC) side of nx_prof_guest_x64 against FEX-2611.1."""
    module = (fex / 'Source/Windows/ARM64EC/Module.cpp').read_text()
    asm = (fex / 'Source/Windows/ARM64EC/Module.S').read_text()
    winternl = (fex / 'Source/Windows/include/winternl.h').read_text()
    assert 'CpuStateFrame*&>(Area->EmulatorData[0])' in module
    assert 'InternalThreadState*&>(Area->EmulatorData[1])' in module
    assert re.search(r'void\* EmulatorData\[4\]; +/\* 030 \*/', winternl)
    # InSimulation set on the way into translated code, cleared on the way out
    assert 'strb w16, [x17, #0x0] // ChpeV2CpuAreaInfo->InSimulation' in asm
    assert 'strb wzr, [x17, #0x0] // ChpeV2CpuAreaInfo->InSimulation' in asm
    emitter_h = (fex / 'FEXCore/Source/Interface/Core/ArchHelpers/Arm64Emitter.h').read_text()
    reg = lambda name: re.search(r'#define ' + name + r' +(\d+)', header).group(1)
    assert f'constexpr auto STATE = ARMEmitter::XReg::x{reg("NX_PROF_FEX_STATE_REG")};' in emitter_h
    emitter = (fex / 'FEXCore/Source/Interface/Core/ArchHelpers/Arm64Emitter.cpp').read_text()
    ec = emitter[emitter.index('namespace x64 {'):]
    ec = ec[ec.index('#else'):]
    sra = re.findall(r'ARMEmitter::Reg::r(\d+)', ec[:ec.index('};')])
    # gregs[RSP] and gregs[RBP], where the sampler takes them from
    assert sra[4] == reg('NX_PROF_X64_RSP_REG') and sra[5] == reg('NX_PROF_X64_RBP_REG'), sra
    # rbx, and xmm6 and xmm7 as v6 and v7 (SRAFPR for arm64ec), shown in a block
    assert sra[3] == reg('NX_PROF_X64_RBX_REG'), sra
    fpr = ec[ec.index('SRAFPR = {'):]
    fpr = re.findall(r'ARMEmitter::VReg::v(\d+)', fpr[:fpr.index('};')])
    assert fpr == [str(i) for i in range(16)], fpr
    assert fpr[6] == reg('NX_PROF_X64_XMM6_VREG') and fpr[7] == reg('NX_PROF_X64_XMM7_VREG')
    assert 'ctx->cpu_gprs[NX_PROF_X64_RSP_REG].x' in profile and \
        'ctx->fp,\n                                      ctx->cpu_gprs[NX_PROF_X64_RBX_REG].x' in profile
    jit = (fex / 'FEXCore/Source/Interface/Core/JIT/JIT.cpp').read_text()
    assert 'str(TMP1, STATE, offsetof(FEXCore::Core::CPUState, InlineJITBlockHeader));' in jit
    assert 'JITBlockTail.OffsetToRIPEntries = JITRIPEntriesBegin - JITBlockTailLocation;' in jit
    core = (fex / 'FEXCore/Source/Interface/Core/Core.cpp').read_text()
    restore = core[core.index('uint64_t ContextImpl::RestoreRIPFromHostPC('):]
    restore = restore[:restore.index('\n}\n')]
    for line in ('HostPC < reinterpret_cast<uint64_t>(BlockBegin + InlineTail->Size)',
                 'InlineHeader->OffsetToBlockTail + InlineTail->OffsetToRIPEntries',
                 'if (HostPC >= (StartingHostPC + Offset.IntegerARMPC)) {',
                 'StartingGuestRIP += Offset.IntegerX86RIP;'):
        assert line in restore, line
    h = header
    value = lambda name: re.search(r'#define ' + name + r' +(0x[0-9a-f]+|\d+)', h).group(1)
    program = f'''#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include "Utils/variable_length_integer.h"
extern "C" {{
#include "thread_profile.h"
}}
using FEXCore::Core::CpuStateFrame;
struct JITCodeHeader {{ uint32_t OffsetToBlockTail; }};
'''
    backend = (fex / 'FEXCore/Source/Interface/Core/CPUBackend.h').read_text()
    tail = backend[backend.index('    struct JITCodeTail {'):]
    tail = tail[:tail.index('\n    };') + 7]
    program += tail.replace('    struct JITCodeTail', 'struct JITCodeTail') + '\n'
    program += f'''static_assert(offsetof(CpuStateFrame, State) == 0 && alignof(CpuStateFrame) == 64, "the frame");
static_assert(offsetof(CpuStateFrame, State.InlineJITBlockHeader) == {value('NX_PROF_FEX_INLINE_HEADER')}, "header");
static_assert(offsetof(CpuStateFrame, State.rip) == {value('NX_PROF_FEX_RIP')}, "rip");
static_assert(offsetof(CpuStateFrame, State.gregs) == {value('NX_PROF_FEX_GREGS')}, "gregs");
static_assert(offsetof(CpuStateFrame, Thread) == {value('NX_PROF_FEX_FRAME_THREAD')}, "Thread");
static_assert(sizeof(CpuStateFrame) >= {value('NX_PROF_FEX_FRAME_THREAD_2609')} + 8, "frame read to 2609's Thread");
static_assert(FEXCore::X86State::REG_RSP == {value('NX_PROF_FEX_REG_ESP')} &&
              FEXCore::X86State::REG_RBP == {value('NX_PROF_FEX_REG_EBP')}, "rsp, rbp");
static_assert(offsetof(JITCodeTail, Size) == {value('NX_PROF_FEX_TAIL_SIZE')}, "Size");
static_assert(offsetof(JITCodeTail, RIP) == {value('NX_PROF_FEX_TAIL_RIP')}, "RIP");
static_assert(offsetof(JITCodeTail, NumberOfRIPEntries) == {value('NX_PROF_FEX_TAIL_ENTRIES')}, "entries");
static_assert(offsetof(JITCodeTail, OffsetToRIPEntries) == {value('NX_PROF_FEX_TAIL_TO_ENTRIES')}, "to entries");
static_assert(offsetof(JITCodeTail, OffsetToRIPEntries) + 4 <= {value('NX_PROF_FEX_TAIL_BYTES')}, "tail read");
// FEX's encoder against the header's decoder: pairs of every size and sign.
int main() {{
  uint64_t seed = 0x9e3779b97f4a7c15ull;
  for (int i = 0; i < 200000; i++) {{
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    int64_t arm, rip;
    switch (i % 5) {{
    case 0: arm = (int64_t)((seed & 15) + 1) * 4; rip = (int64_t)((seed >> 8) & 7) + 1; break;
    case 1: arm = ((int64_t)(seed & 255) - 128) * 4; rip = (int64_t)((seed >> 8) & 63) - 32; break;
    case 2: arm = (int32_t)seed; rip = (int32_t)(seed >> 32); break;
    case 3: arm = (int64_t)seed; rip = (int64_t)(seed * 3); break;
    default: arm = (int64_t)(seed & 0xffff) - 0x8000; rip = (int64_t)((seed >> 16) & 0xffff) - 0x8000; break;
    }}
    uint8_t buf[17] = {{}};
    size_t size = FEXCore::Utils::vl64pair::Encode(buf, arm, rip);
    auto fex = FEXCore::Utils::vl64pair::Decode(buf);
    uint64_t a, r;
    unsigned int n = nx_prof_vl64pair(buf, size, &a, &r);
    if (n != size || a != fex.IntegerARMPC || r != fex.IntegerX86RIP || fex.Size != size ||
        nx_prof_vl64pair(buf, size - 1, &a, &r)) {{
      printf("vl64pair %lld %lld: size %zu ours %u\\n", (long long)arm, (long long)rip, size, n);
      return 1;
    }}
  }}
  puts("FEX x64: offsets, JITCodeTail and 200000 vl64pair encodings match");
  return 0;
}}
'''
    tree = work / 'fex-x64'
    tree.mkdir(exist_ok=True)
    (tree / 'thread_profile.h').write_text(h)
    (tree / 'fex_x64.cpp').write_text(program)
    built = subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-DFMT_HEADER_ONLY', '-Wno-c99-designator',
                            f'-I{tree}', f'-I{fex / "FEXCore/include"}', f'-I{fex / "FEXCore/Source"}',
                            f'-I{fex / "FEXHeaderUtils"}', f'-I{fex / "External/fmt/include"}',
                            str(tree / 'fex_x64.cpp'), '-o', str(tree / 'fex_x64')], capture_output=True, text=True)
    assert not built.returncode, 'FEX x64 check does not build:\n' + built.stderr[-3000:]
    ran = subprocess.run([str(tree / 'fex_x64')], capture_output=True, text=True)
    assert ran.returncode == 0, ran.stdout + ran.stderr
    print(ran.stdout, end='')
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
    # A 32-bit guest's esp and ebp in a block (x32::SRA: rax, rcx, rdx, rbx, rsp, rbp)
    emitter32 = (fex / 'FEXCore/Source/Interface/Core/ArchHelpers/Arm64Emitter.cpp').read_text()
    x32 = emitter32[emitter32.index('namespace x32 {'):]
    x32 = re.findall(r'ARMEmitter::Reg::r(\d+)', x32[x32.index('SRA = {'):x32.index('};')])
    reg32 = lambda name: re.search(r'#define ' + name + r' +(\d+)', header).group(1)
    assert x32[4] == reg32('NX_PROF_X86_ESP_REG') and x32[5] == reg32('NX_PROF_X86_EBP_REG'), x32
    assert 'StaticRegisters = x32::SRA;' in emitter32
    jit32 = (fex / 'FEXCore/Source/Interface/Core/JIT/JIT.cpp').read_text()
    # every entry point, a call's return target too, writes the block's header
    entry = jit32[jit32.index('if (BlockIROp->EntryPoint) {'):]
    entry = entry[:entry.index('EmitEntryPoint(JITCodeHeaderLabel, CheckTF);')]
    assert 'BindOrRestart(&IsReturnTarget->second);' in entry
    assert 'str(TMP1, STATE, offsetof(FEXCore::Core::CPUState, InlineJITBlockHeader));' in jit32
    internal = (fex / 'FEXCore/include/FEXCore/Debug/InternalThreadState.h').read_text()
    body = internal[internal.index('InternalThreadState : public FEXCore::Allocator::FEXAllocOperators {'):]
    first = [line.strip() for line in body.splitlines()[1:] if line.strip() and not line.strip().startswith('//')][0]
    assert first == 'FEXCore::Core::CpuStateFrame* const CurrentFrame = &BaseFrameState;', first
    if '2611' in fex.name:
        fex_x64(fex)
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
    'the stack scan repeats itself': ('        if (j == n) out[n++] = word;\n    }\n    return n;\n}\n\n/* Where a 64-bit',
                                      '        out[n++] = word;\n    }\n    return n;\n}\n\n/* Where a 64-bit'),
    'x64: the block\'s instruction not walked to': ('        if (pc < host + arm) break;\n', '        if (pc < host + arm || 1) break;\n'),
    'x64: an entry\'s first instruction not its own': ('        if (pc < host + arm) break;\n',
                                                      '        if (pc <= host + arm) break;\n'),
    'x64: vl16 unsigned': ('(int8_t)(uint8_t)(data[0] << 2) >> 2', '(uint8_t)(data[0] << 2) >> 2'),
    'x64: vl16 host offset in bytes': ('(int64_t)(int8_t)data[1] * 4', '(int64_t)(int8_t)data[1]'),
    'x64: vl8 without its bias': ('*arm = (uint64_t)((data[0] & 0xf) + 1) << 2;', '*arm = (uint64_t)(data[0] & 0xf) << 2;'),
    'FEX: no back pointer asked': ('    return mem->read64( frame + NX_PROF_FEX_FRAME_THREAD ) == thread ||\n'
                                   '           mem->read64( frame + NX_PROF_FEX_FRAME_THREAD_2609 ) == thread;\n',
                                   '    return (frame | thread | (uintptr_t)mem) != 0;\n'),
    'FEX: FEX-2609 alone': ('    return mem->read64( frame + NX_PROF_FEX_FRAME_THREAD ) == thread ||\n',
                            '    return 0 ||\n'),
    'x64: an unaligned frame taken': ('(frame % 64) || frame - thread', 'frame - thread'),
    'x64: out of translated code taken for in': ('    if (!(mem->read32( area ) & 0xff))\n', '    if (0)\n'),
    'x64: FEX\'s own code taken for a block': ('    if (host->x28 != frame)\n    {\n        regs->rip = mem->read64(',
                                              '    if (0)\n    {\n        regs->rip = mem->read64('),
    'x64: lr not tried': ('    if (host->lr - block - 4 < size - 4)\n', '    if (0)\n'),
    'x64: lr taken as the call': ('nx_prof_fex_rip( block, tail, size, host->lr - 4, mem )', 'nx_prof_fex_rip( block, tail, size, host->lr, mem )'),
    'x64: a size short of the tail taken': ('if (size <= offset + NX_PROF_FEX_TAIL_BYTES || ', 'if ('),
    'x64: rbp kept outside the block': ('    if (where != NX_PROF_X64_EXACT) return where;\n    regs->rbp = host->x29;\n',
                                        '    regs->rbp = host->x29;\n    if (where != NX_PROF_X64_EXACT) return where;\n'),
    'x64: rbx and the xmm outside a block': ('    if (where != NX_PROF_X64_EXACT) return where;\n',
                                             '    if (where != NX_PROF_X64_EXACT) { regs->guest = 1; return where; }\n'),
    'x64: xmm6 and xmm7 swapped': ('memcpy( regs->xmm6, host->v6,', 'memcpy( regs->xmm6, host->v7,'),
    'x64: [rbx+0x30] read unaligned': ('    if (!(host->x27 & 7) && host->x27 + NX_PROF_X64_RBX_FIELD',
                                       '    if (host->x27 + NX_PROF_X64_RBX_FIELD'),
    'x64: [rbx+0x30] read unmapped': ('&&\n        mem->readable( host->x27 + NX_PROF_X64_RBX_FIELD, 8 ))', ')'),
    'x64: the field off by 8': ('#define NX_PROF_X64_RBX_FIELD         0x30', '#define NX_PROF_X64_RBX_FIELD         0x38'),
    'x64: the stack scan repeats itself': ('        if (j == n) out[n++] = word;\n    }\n    return n;\n}\n\n/* Two call sites',
                                           '        out[n++] = word;\n    }\n    return n;\n}\n\n/* Two call sites'),
    'x86 jit: esp from x23': ('regs->rsp = (uint32_t)host->x8;', 'regs->rsp = (uint32_t)host->x23;'),
    'x86 jit: esp not cut to 32 bits': ('regs->rsp = (uint32_t)host->x8;', 'regs->rsp = host->x8;'),
    'x86 jit: esp and ebp outside the block': ('    if (where == NX_PROF_X64_EXACT)\n    {\n        regs->rsp',
                                               '    if (1)\n    {\n        regs->rsp'),
    'x86 jit: InSimulation not asked': (
        '    if (!(nx_prof_fex_control( teb, chpe, mem ) & NX_PROF_FEX_IN_JIT)) return NX_PROF_X64_NATIVE;\n', ''),
    'x86 jit: FEX\'s own code taken for a block': ('    if (host->x28 != frame)\n    {\n        regs->rip = (uint32_t)',
                                                  '    if (0)\n    {\n        regs->rip = (uint32_t)'),
    'x86 jit: any machine taken': (' || (mem->read32( cpu ) >> 16) != NX_PROF_MACHINE_I386)\n        return NX_PROF_X64_UNKNOWN;',
                                   ')\n        return NX_PROF_X64_UNKNOWN;'),
    'x86 jit: a frame anywhere': ('    if ((frame & 7) || frame <= thread || frame - thread >= NX_PROF_FEX_THREAD_SPAN ||',
                                  '    if ((frame & 7) ||'),
    'x86 jit: an unaligned frame taken': ('    if ((frame & 7) || frame <= thread', '    if (frame <= thread'),
    'way: the last block not tried': ('        if ((*guest = regs->block)) return NX_PROF_FEX_BLOCK;\n', ''),
    'way: State.rip not tried': ('        if ((*guest = regs->rip)) return NX_PROF_FEX_NEXT;\n', ''),
    'way: FEX\'s own code put to the game': ('    case NX_PROF_X64_FEX:\n        return NX_PROF_FEX_OWN;',
                                            '    case NX_PROF_X64_FEX:\n        *guest = regs->rip;\n        return NX_PROF_FEX_EXACT;'),
    'way: out of translated code put to the game': ('    default:\n        return -1;', '    default:\n        *guest = regs->rip;\n        return NX_PROF_FEX_EXACT;'),
    'way: FEX\'s own code counted as the game\'s': ('return way >= 0 && way < NX_PROF_FEX_OWN;', 'return way >= 0 && way <= NX_PROF_FEX_OWN;'),
    'the alias window ignored': ('uint32_t next = read( ebp + delta ), ret = read( (uint64_t)ebp + 4 + delta );',
                                 'uint32_t next = read( ebp ), ret = read( (uint64_t)ebp + 4 ) + 0 * delta;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# The [PROF] FEX line, from the source's own report_fex on the host.
report_test = r'''#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "thread_profile.h"
#define NX_PROF_LINE 1000
struct nx_prof_target { unsigned int tid; char kind; uint32_t samples; uint32_t fex[NX_PROF_FEX_WAYS]; };
static char out[2 * NX_PROF_LINE];
static void wine_nx_runtime_trace( const char *msg ) { snprintf( out, sizeof(out), "%s", msg ); }
@FUNCTIONS@
int main(void)
{
    struct nx_prof_target t = { 108, 'w', 1000, { 701, 52, 31, 1, 20, 3 } };
    char line[NX_PROF_LINE + 24];

    report_fex( &t, line );
    puts( out );
    assert( !strcmp( out, "[PROF] 108w FEX: game code 78.5% (exact 70.1% called 5.2% block 3.1% next 0.1%)"
                          " | FEX's own code 2.0% | not found 0.3%" ) );
    t.fex[NX_PROF_FEX_LOST] = 0;
    t.fex[NX_PROF_FEX_NEXT] = 0;
    report_fex( &t, line );
    assert( !strcmp( out, "[PROF] 108w FEX: game code 78.4% (exact 70.1% called 5.2% block 3.1% next 0.0%)"
                          " | FEX's own code 2.0%" ) );
    /* a thread FEX does not run: no line */
    memset( t.fex, 0, sizeof(t.fex) );
    out[0] = 0;
    report_fex( &t, line );
    assert( !out[0] );
    return 0;
}
'''


def run_report(name, source):
    tree = work / ('report-' + name)
    tree.mkdir()
    (tree / 'thread_profile.h').write_text(header)
    parts = '\n'.join(function(source, head) for head in ('static int appendf(', 'static unsigned int share(',
                                                          'static void report_fex('))
    (tree / 'test.c').write_text(report_test.replace('@FUNCTIONS@', parts))
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', f'-I{tree}', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'report {name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run_report('original', profile)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
report_mutants = {
    'FEX\'s own code counted as game code': ('        if (nx_prof_fex_guest( k )) guest += target->fex[k];\n        else other += target->fex[k];',
                                           '        guest += target->fex[k];'),
    'a line for a thread FEX does not run': ('    if (!guest && !other) return;\n', '    if (!guest && !other && 0) return;\n'),
    'the unknown share left out': ('        if (target->fex[k])\n            len = appendf( line, len, " | %s',
                                   '        if (0)\n            len = appendf( line, len, " | %s'),
}
for name, (old, new) in report_mutants.items():
    assert profile.count(old) == 1, name
    result = run_report(name.replace(' ', '-').replace("'", ''), profile.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: report, {name}')
print(f'Guest x86 check passed; scratch in {work}')
