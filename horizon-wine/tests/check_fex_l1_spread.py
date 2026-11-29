#!/usr/bin/env python3
"""fex/l1-lookup-spreads-aligned-targets.patch (Carafe FEX 0005, behind the
option L1SpreadAligned): the JIT L1 lookup cache slot is (RIP ^ (RIP >> 4)).

The slot is computed in places that must agree: the C++ lookup,
insertion and invalidation (LookupCache::L1Slot), and the JIT's lookups
(BranchOps.cpp ExitFunction; FEX-2611's dispatcher after a system call,
ThreadDispatchSyscallHandler) and insertion (the dispatcher), which work on
the slot's byte offset, RIP ^ (RIP << 4) under the pre-shifted L1Mask. An
entry put in one slot and invalidated in another would run freed code. On the
host: the patch's L1Slot against the JIT's instruction forms for every mask
FEX's dynamic L1 takes and both values of the option; a model of the dynamic
L1 (grown: emptied; shrunk: the slots below the new size kept) under random
insertions and invalidations, in which a lookup never finds an invalidated
block; how many slots 16-byte aligned targets use. Then the clock read once per
64 misses, the option's default here and in source/fex_options.h, and the fork
build's patch list. Each of a few mutants must fail.

With WINE_NX_FEX_SOURCE set to a FEX checkout at the build's revision, the
fork's patch stack is also applied to a shared clone of it in a temporary
directory, and no L1 index without L1Slot may remain."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
patch_path = horizon_wine / 'fex/l1-lookup-spreads-aligned-targets.patch'
build_script = (horizon_wine / 'tools/build-fex-window.sh').read_text()
options = (horizon_wine / 'source/fex_options.h').read_text()
work = Path(tempfile.mkdtemp(prefix='fex-l1-spread-'))
cxx = os.environ.get('WINE_NX_HOST_CXX', '/usr/bin/clang++')


def hunk(patch, path):
    """The added and context lines of one file's diff, '+'/' ' stripped."""
    section = patch.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]
    return [line[1:] for line in section.splitlines() if line[:1] in '+ ']


def l1slot_expression(patch):
    lines = hunk(patch, 'FEXCore/Source/Interface/Core/LookupCache.h')
    start = lines.index('  uint64_t L1Slot(uint64_t Address) const {')
    body = lines[start + 1].strip()
    assert body.startswith('return ') and body.endswith(';'), body
    return body[len('return '):-1]


ENTRY_SHIFT = 'FEXCore::ilog2(sizeof(LookupCache::LookupCacheEntry))'


def jit_forms(patch, path, rip):
    """The spread and plain instruction sequences of one L1 site, checked
    against the forms the model below computes."""
    text = re.sub(r'\s+', ' ', '\n'.join(hunk(patch, path)))
    sites = re.finditer(r'if \((?:CTX->Config\.L1SpreadAligned|L1SpreadAligned\(\))\) \{(.*?)\} else \{(.*?)\}', text)
    m = next((site for site in sites if f'TMP1, {rip}, {rip},' in site.group(1)), None)
    assert m, (path, rip)
    head, plain = m.group(1), m.group(2)
    want = [f'eor(ARMEmitter::Size::i64Bit, TMP1, {rip}, {rip}, ARMEmitter::ShiftType::LSL, {ENTRY_SHIFT});',
            'ldr(TMP2, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.L1Mask));',
            'and_(ARMEmitter::Size::i64Bit, TMP2, TMP2, TMP1);',
            'ldr(TMP1, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.L1Pointer));']
    got = [s.strip() + ';' for s in head.split(';') if s.strip()]
    assert got == want, got
    want = ['ldp<ARMEmitter::IndexType::OFFSET>(TMP1, TMP2, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.L1Pointer));',
            f'and_(ARMEmitter::Size::i64Bit, TMP2, TMP2, {rip}, ARMEmitter::ShiftType::LSL, {ENTRY_SHIFT});']
    got = [s.strip() + ';' for s in plain.split(';') if s.strip()]
    assert got == want, got
    # Then the entry address, TMP1 + TMP2, as before the patch.
    assert text[m.end():].lstrip().startswith('add(TMP1, TMP1, TMP2);'), path


FIXTURE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <vector>

struct Slots {
  bool Spread;
  uint64_t L1PointerMask;
  bool L1SpreadAligned() const { return Spread; }
  uint64_t L1Slot(uint64_t Address) const { return @EXPR@; }
};

// The JIT's byte offset: L1Mask is L1PointerMask << 4 (GetScaledL1PointerMask),
// the entry 16 bytes; eor with LSL 4, then and; or and with LSL 4.
static uint64_t JitOffset(uint64_t Rip, uint64_t Mask, bool Spread) {
  uint64_t Scaled = Mask << 4;
  return Spread ? (Rip ^ (Rip << 4)) & Scaled : Scaled & (Rip << 4);
}

int main(int argc, char**) {
  const bool InvalidatePlain = argc > 1;
  std::mt19937_64 Rng(2609);
  // FEX's dynamic L1: MIN_L1_ENTRIES 1 << 8 up to our cap 64K (cache_policy.h).
  for (bool Spread : {true, false}) {
    for (unsigned Bits = 8; Bits <= 18; Bits++) {
      Slots S {Spread, (1ULL << Bits) - 1};
      for (int i = 0; i < 20000; i++) {
        uint64_t Rip = i < 10000 ? Rng() & 0xffffffffULL : Rng() & ((1ULL << 47) - 1);
        assert(S.L1Slot(Rip) <= S.L1PointerMask);
        assert(JitOffset(Rip, S.L1PointerMask, Spread) == S.L1Slot(Rip) << 4);
        // Shrinking keeps the slots below the new size: one that is below it
        // is the one the smaller table computes.
        Slots Half {Spread, S.L1PointerMask >> 1};
        if (S.L1Slot(Rip) <= Half.L1PointerMask) assert(Half.L1Slot(Rip) == S.L1Slot(Rip));
      }
    }
  }

  // The dynamic L1 under random use: a hit is always a block still valid.
  struct Entry { uint64_t Guest = 0, Host = 0; };
  std::vector<Entry> L1(1 << 16);
  unsigned Bits = 8;
  std::map<uint64_t, uint64_t> Valid;
  uint64_t NextHost = 1;
  auto Slot = [&](uint64_t A) { return Slots {true, (1ULL << Bits) - 1}.L1Slot(A); };
  auto PlainSlot = [&](uint64_t A) { return Slots {false, (1ULL << Bits) - 1}.L1Slot(A); };
  for (int Step = 0; Step < 400000; Step++) {
    uint64_t A = 0x400000 + ((Rng() % 1500) << 4);
    // Resizes are rare next to lookups, as in FEX (at most one per second).
    uint64_t Op = Rng() % 1000;
    switch (Op < 4 ? 5 + Op % 2 : Op % 6 == 5 ? 7 : Op % 6) {
    case 0: case 1: case 2: {  // a lookup that misses L1 caches what L3 holds
      auto it = Valid.find(A);
      if (it != Valid.end()) L1[Slot(A)] = {A, it->second};
      break;
    }
    case 3: if (!Valid.count(A)) Valid[A] = NextHost++; break;  // compiled
    case 4: {  // invalidated: L1 slot cleared, block dropped
      Entry& E = L1[InvalidatePlain ? PlainSlot(A) : Slot(A)];
      if (E.Guest == A) E.Guest = 0;
      Valid.erase(A);
      break;
    }
    case 5:  // grown: FEX empties the table first
      if (Bits < 16) { for (auto& E : L1) E = {}; Bits++; }
      break;
    case 6:  // shrunk: the slots below the new size kept, the rest given back
      if (Bits > 8) { Bits--; for (size_t i = 1ULL << Bits; i < L1.size(); i++) L1[i] = {}; }
      break;
    default: {  // any lookup that hits must be valid and current
      const Entry& E = L1[Slot(A)];
      if (E.Guest == A) {
        auto it = Valid.find(A);
        if (it == Valid.end() || it->second != E.Host) { std::puts("stale L1 hit"); return 1; }
      }
    }
    }
  }

  // 4096 call targets 16-byte aligned in 64 KB, a 4096-slot L1.
  std::set<uint64_t> Plain, Spread;
  for (uint64_t i = 0; i < 4096; i++) {
    Plain.insert(Slots {false, 4095}.L1Slot(0x401000 + i * 16));
    Spread.insert(Slots {true, 4095}.L1Slot(0x401000 + i * 16));
  }
  std::printf("aligned targets: %zu slots plain, %zu spread\n", Plain.size(), Spread.size());
  assert(Plain.size() == 256 && Spread.size() == 4096);
  return 0;
}
'''


def check(patch, script, opts, name):
    expr = l1slot_expression(patch)
    jit_forms(patch, 'FEXCore/Source/Interface/Core/JIT/BranchOps.cpp', 'RipReg')
    jit_forms(patch, 'FEXCore/Source/Interface/Core/Dispatcher/Dispatcher.cpp', 'RipReg.R()')
    jit_forms(patch, 'FEXCore/Source/Interface/Core/Dispatcher/Dispatcher.cpp', 'TMP3')
    # The C++ sites: lookup, invalidation and insertion through L1Slot.
    added = '\n'.join(line for line in hunk(patch, 'FEXCore/Source/Interface/Core/LookupCache.h'))
    assert added.count('reinterpret_cast<LookupCacheEntry*>(L1Pointer)[L1Slot(Address)];') == 2
    assert added.count('reinterpret_cast<LookupCacheEntry*>(L1Pointer)[L1Slot(GuestAddress)];') == 1
    assert 'FEX_CONFIG_OPT(L1SpreadAligned, L1SPREADALIGNED);' in added
    # The clock once per 64 L2/L3 hits, before reading it.
    throttle = added.index('    if ((L2L3CacheHits & 63) != 0) {\n      return;\n    }')
    assert throttle < added.index('const auto CurrentTime = std::chrono::system_clock::now();')
    # One option, on by default in FEX and in the runtime's catalog.
    config = '\n'.join(hunk(patch, 'FEXCore/Source/Interface/Config/Config.json.in'))
    assert re.search(r'"L1SpreadAligned": \{\s*"Type": "bool",\s*"Default": "true",\s*"AffectsCodeGen": "true"', config)
    assert re.search(r'\{ NX_FEX_L1_SPREAD, "FEX_L1SPREADALIGNED",\s*"[^"]*",\s*1, 1, 2, \{ "0", "1" \}', opts)
    for path in ('FEXCore/Source/Interface/Context/Context.h', 'FEXCore/Source/Interface/Core/Dispatcher/Dispatcher.h'):
        assert 'FEX_CONFIG_OPT(L1SpreadAligned, L1SPREADALIGNED);' in '\n'.join(hunk(patch, path)), path
    # In the fork's build after BridgeReturn, not in the window's.
    fork = script.split('if [ "$fork" = 1 ]; then', 1)[1].split('else', 1)[0]
    assert re.search(r'bridge-leaves-as-a-return \\\n\s+l1-lookup-spreads-aligned-targets; do', fork)
    assert 'l1-lookup' not in script.split('else\n    source_dir="${WINE_NX_FEX_WINDOW_DIR', 1)[1].split('\nfi\n', 1)[0]
    assert 'l1-lookup' not in script.split('fixes=', 1)[1].split('if [ "$fork" = 1 ]', 1)[0]
    tree = work / name
    tree.mkdir()
    (tree / 'l1.cpp').write_text(FIXTURE.replace('@EXPR@', expr))
    subprocess.run([cxx, '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(tree / 'l1.cpp'), '-o', str(tree / 'l1')], check=True)
    out = subprocess.run([str(tree / 'l1')], capture_output=True, text=True)
    assert out.returncode == 0, out.stdout + out.stderr
    return out.stdout


def stale_with_plain_invalidation(patch):
    tree = work / 'plain-invalidation'
    tree.mkdir()
    (tree / 'l1.cpp').write_text(FIXTURE.replace('@EXPR@', l1slot_expression(patch)))
    subprocess.run([cxx, '-std=c++20', '-O2', str(tree / 'l1.cpp'), '-o', str(tree / 'l1')], check=True)
    return subprocess.run([str(tree / 'l1'), 'plain'], capture_output=True, text=True)


def applied_stack(source):
    """The fork's patches applied to a shared clone of a FEX checkout."""
    clone = work / 'fex'
    subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', source, str(clone)], check=True)
    revision = re.search(r'^revision=([0-9a-f]{40})$', build_script, re.M).group(1)
    subprocess.run(['git', '-C', str(clone), 'checkout', '-q', '--detach', revision], check=True)
    fixes = re.findall(r'\$horizon_wine/fex/([\w-]+)\.patch', build_script.split('if [ "$fork" = 1 ]', 1)[0])
    fork = build_script.split('if [ "$fork" = 1 ]; then', 1)[1].split('else', 1)[0]
    listed = re.search(r'for patch in ([^;]+); do', fork).group(1).replace('\\\n', ' ').split()
    first = re.search(r'patches="\$horizon_wine/fex/([\w-]+)\.patch \$fixes"', fork).group(1)
    for name in [first, *fixes, *listed]:
        subprocess.run(['git', '-C', str(clone), 'apply', str(horizon_wine / 'fex' / f'{name}.patch')], check=True)
    cache = (clone / 'FEXCore/Source/Interface/Core/LookupCache.h').read_text()
    assert 'L1PointerMask]' not in cache and cache.count('[L1Slot(') == 3
    for path, sites in (('FEXCore/Source/Interface/Core/JIT/BranchOps.cpp', 1),
                        ('FEXCore/Source/Interface/Core/Dispatcher/Dispatcher.cpp', 2)):
        text = (clone / path).read_text()
        assert text.count('State.L1Pointer') == 2 * sites and 'L1SpreadAligned' in text, path
    return listed


patch = patch_path.read_text()
sys.stdout.write(check(patch, build_script, options, 'original'))
result = stale_with_plain_invalidation(patch)
assert result.returncode != 0 and 'stale L1 hit' in result.stdout, 'a plain-slot invalidation went unseen'

mutants = {
    'plain slot in C++': (patch, 'Address ^ (Address >> 4)', 'Address'),
    'other shift in C++': (patch, 'Address ^ (Address >> 4)', 'Address ^ (Address >> 3)'),
    'JIT eor by 3': (patch, f'RipReg, RipReg, ARMEmitter::ShiftType::LSL, {ENTRY_SHIFT}', 'RipReg, RipReg, ARMEmitter::ShiftType::LSL, 3'),
    'syscall lookup eor by 3': (patch, f'TMP1, TMP3, TMP3, ARMEmitter::ShiftType::LSL, {ENTRY_SHIFT}',
                                'TMP1, TMP3, TMP3, ARMEmitter::ShiftType::LSL, 3'),
    'JIT and without eor': (patch, 'and_(ARMEmitter::Size::i64Bit, TMP2, TMP2, TMP1);',
                            'and_(ARMEmitter::Size::i64Bit, TMP2, TMP2, RipReg);'),
    'invalidation by plain slot': (patch, '+    auto& L1Entry = reinterpret_cast<LookupCacheEntry*>(L1Pointer)[L1Slot(Address)];\n     if (L1Entry.GuestCode == Address) {\n       L1Entry.GuestCode = 0;',
                                   '+    auto& L1Entry = reinterpret_cast<LookupCacheEntry*>(L1Pointer)[Address & L1PointerMask];\n     if (L1Entry.GuestCode == Address) {\n       L1Entry.GuestCode = 0;'),
    'clock on every miss': (patch, '+    if ((L2L3CacheHits & 63) != 0) {\n+      return;\n+    }\n', ''),
    'off by default in FEX': (patch, '"L1SpreadAligned": {\n+        "Type": "bool",\n+        "Default": "true"',
                              '"L1SpreadAligned": {\n+        "Type": "bool",\n+        "Default": "false"'),
}
failed = 0
for name, (text, old, new) in mutants.items():
    assert text.count(old) >= 1, name
    try:
        check(text.replace(old, new), build_script, options, name.replace(' ', '-'))
    except (AssertionError, subprocess.CalledProcessError, ValueError, IndexError):
        failed += 1
        continue
    raise SystemExit(f'mutant passed: {name}')
for name, (old, new) in {
    'not in the fork build': (' \\\n        l1-lookup-spreads-aligned-targets; do', '; do'),
    'in the window build too': ('fixes="$fixes $horizon_wine/fex/invalidation-skips-memory-without-code.patch"',
                                'fixes="$fixes $horizon_wine/fex/invalidation-skips-memory-without-code.patch '
                                '$horizon_wine/fex/l1-lookup-spreads-aligned-targets.patch"'),
}.items():
    assert build_script.count(old) == 1, name
    try:
        check(patch, build_script.replace(old, new), options, name.replace(' ', '-'))
    except (AssertionError, subprocess.CalledProcessError):
        failed += 1
        continue
    raise SystemExit(f'mutant passed: {name}')
for name, (old, new) in {
    'off by default in the runtime': ('1, 1, 2, { "0", "1" }, { "0 - Off", "1 - On" } },\n};',
                                      '1, 0, 2, { "0", "1" }, { "0 - Off", "1 - On" } },\n};'),
    'other option name': ('"FEX_L1SPREADALIGNED"', '"FEX_L1SPREAD"'),
}.items():
    assert options.count(old) == 1, name
    try:
        check(patch, build_script, options.replace(old, new), name.replace(' ', '-'))
    except AssertionError:
        failed += 1
        continue
    raise SystemExit(f'mutant passed: {name}')

source = os.environ.get('WINE_NX_FEX_SOURCE')
if source:
    print('fork stack applied:', ' '.join(applied_stack(source)))
print(f'L1 spread: slot agreed in C++ and the JIT\'s three sites, no stale hit, {failed} mutants failed; scratch {work}')
