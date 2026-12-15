#!/usr/bin/env python3
"""Hot code pages (horizon-wine/fex/hot-code-pages-check-themselves.patch;
runtime.c).

Under MTrack every guest write to a page FEX compiled code from faults,
invalidates the page's blocks and opens it until the next compile closes it
again: a packer that keeps its data on the page of the loop that writes it
pays a fault, an invalidation and a compile for every write (Carafe's FEX
0029). With the patch the 16th write fault of a page makes
it hot: it joins the natively written pages (NativeWriteIntervals), whose
blocks check their own code (the Frontend's ForceFullSMCDetection), and is
never trapped again until freed. WINE_NX_FEX_HOT_SMC=0 (no-fex-hot-smc.txt
in the game's folder) keeps every page trapped.

1. Static: the patch is in every FEX-2611 build; the fault path counts the
   page and puts it with the natively written pages under the compilation
   lock, only with MTrack's page traps and the switch on, says it after the
   lock; freeing clears the count; the runtime reads the mark, says it in
   [INIT] and sets the variable; this check runs with the rest. Mutants fail.
2. Host: the patch's HotCodePages, cut out of the patch: the 16th fault and
   only it makes a page hot, another page in the slot starts it again, a
   freed range starts again, a range at the top of the address space ends.
   Mutants must fail.
3. With FEX's source (WINE_NX_FEX_DIR; fails without it): this
   patch and the thread mutex patch apply in the fork's and the window's
   lists, as tools/build-fex-window.sh applies them, and the natively written
   pages are what QueryExecutableRange leaves untracked there."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
patch = (horizon_wine / 'fex/hot-code-pages-check-themselves.patch').read_text()
build = (horizon_wine / 'tools/build-fex-window.sh').read_text()
runtime = (horizon_wine / 'source/runtime.c').read_text(encoding='utf-8')
console = (horizon_wine / 'check-runtime-console.sh').read_text()
fex = Path(os.environ.get('WINE_NX_FEX_DIR', horizon_wine / 'toolchains/fex-2611-fork'))
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='fex-hot.', dir=os.environ.get('TMPDIR')))


def added(text, path):
    section = text.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]
    return '\n'.join(line[1:] for line in section.splitlines() if line.startswith('+'))


def struct(text):
    header = added(text, 'Source/Windows/Common/InvalidationTracker.h')
    start = header.index('struct HotCodePages {')
    end = header.index('\n};\n', start) + 4
    return header[start:end]


def static_error(t):
    if 'fixes="$fixes $horizon_wine/fex/hot-code-pages-check-themselves.patch"\n' not in t['build']:
        return 'not in every FEX-2611 build'
    cpp = added(t['patch'], 'Source/Windows/Common/InvalidationTracker.cpp')
    if '  HotPagesOn = PermissionSMC && !(HotSwitch && !strcmp(HotSwitch, "0"));' not in cpp or \
            'getenv("WINE_NX_FEX_HOT_SMC")' not in cpp:
        return 'not only with MTrack\'s page traps, or no switch'
    fault = re.search(r'      if \(!FEXCore::Allocator::HorizonProtectCode\(Page, false\)\) return false;\n'
                      r'(?:      //.*\n)*'
                      r'      if \(HotPagesOn && HotPages\.Fault\(Page\)\) \{\n'
                      r'        std::unique_lock IntervalLock\(IntervalsLock\);\n'
                      r'        NativeWriteIntervals\.Insert\(\{Page, Page \+ FEXCore::Utils::FEX_PAGE_SIZE\}\);\n'
                      r'        Hot = true;\n      \}\n', cpp)
    if not fault:
        return 'a hot page is not put with the natively written ones after it is opened'
    # Under the compilation lock: the block ends after the insert.
    whole = t['patch'].split('+++ b/Source/Windows/Common/InvalidationTracker.cpp\n', 1)[1]
    lock_at = whole.find('std::scoped_lock Lock(CTX.GetCodeInvalidationMutex());')
    hot_at = whole.find('+      if (HotPagesOn && HotPages.Fault(Page)) {')
    said_at = whole.find('+    if (Hot) {')
    if not 0 <= lock_at < hot_at or whole.find('\n     }\n', hot_at) > said_at or said_at < 0:
        return 'not under the compilation lock, or said under it'
    if cpp.count('    HotPages.Clear(') != 2:
        return 'a freed range keeps its count'
    if 'if (Made <= 4 || !(Made & (Made - 1))) {' not in cpp:
        return 'not said, or said every time'
    r = t['runtime']
    if '"%.*sno-fex-hot-smc.txt"' not in r or \
            '        runtime_fex_hot_smc = !(length > 0 && (size_t)length < sizeof(marker) && ' \
            '!access( marker, F_OK ));\n' not in r:
        return 'no-fex-hot-smc.txt not read'
    if '        static const char no_hot[] = "WINE_NX_FEX_HOT_SMC=0";\n' not in r or \
            '    if (!runtime_fex_hot_smc)\n' not in r:
        return 'WINE_NX_FEX_HOT_SMC=0 never set'
    if '[INIT] FEX\'s hot code pages (no-fex-hot-smc.txt turns it off): %s' not in r:
        return 'not said in [INIT]'
    if 'tests/check_fex_hot_code_pages.py' not in t['console']:
        return 'not run with the rest'
    return None


texts = {'patch': patch, 'build': build, 'runtime': runtime, 'console': console}
assert static_error(texts) is None, static_error(texts)
for name, (key, old, new) in {
    'not built': ('build', 'fixes="$fixes $horizon_wine/fex/hot-code-pages-check-themselves.patch"\n', ''),
    'without MTrack\'s traps too': ('patch', '+  HotPagesOn = PermissionSMC && !(HotSwitch',
                                    '+  HotPagesOn = true && !(HotSwitch'),
    'no switch': ('patch', 'getenv("WINE_NX_FEX_HOT_SMC")', 'getenv("WINE_NX_FEX_HOT")'),
    'never untracked': ('patch', '+        NativeWriteIntervals.Insert({Page, Page + FEXCore::Utils::FEX_PAGE_SIZE});\n',
                        '+        (void)0;\n'),
    'counted before it is opened': ('patch', '+      if (!FEXCore::Allocator::HorizonProtectCode(Page, false)) return false;\n'
                                    '+      // Hot', '+      // Hot'),
    'freed range keeps its count': ('patch', '+    HotPages.Clear(SectionBase, SectionSize);\n', ''),
    'said every time': ('patch', 'if (Made <= 4 || !(Made & (Made - 1))) {', 'if (Made) {'),
    'mark not read': ('runtime', '"%.*sno-fex-hot-smc.txt"', '"%.*sno-fex-hot.txt"'),
    'variable never set': ('runtime', '    if (!runtime_fex_hot_smc)\n', '    if (0)\n'),
    'not said in [INIT]': ('runtime', '[INIT] FEX\'s hot code pages (no-fex-hot-smc.txt turns it off): %s', '%s'),
    'not run with the rest': ('console', 'tests/check_fex_hot_code_pages.py', 'tests/check_fex_hot.py'),
}.items():
    mutated = dict(texts)
    assert mutated[key].count(old) >= 1, name
    mutated[key] = mutated[key].replace(old, new)
    assert static_error(mutated) is not None, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

probe = r'''
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>

#include "hot.inc"

static HotCodePages Hot;

static int faults_until_hot(uint64_t page, int most) {
  for (int i = 1; i <= most; i++)
    if (Hot.Fault(page)) return i;
  return 0;
}

int main() {
  const uint64_t A = 0x401000, B = A + HotCodePages::Slots * HotCodePages::PageSize;  // same slot
  if (int n = faults_until_hot(A, 40); n != 16) { printf("A hot after %d faults, 16 wanted\n", n); return 1; }
  for (int i = 0; i < 40; i++)
    if (Hot.Fault(A)) { puts("A made hot twice"); return 1; }
  // B takes A's slot: counted from its first fault; A, back, from its own.
  if (int n = faults_until_hot(B, 40); n != 16) { printf("B hot after %d faults, 16 wanted\n", n); return 1; }
  for (int i = 0; i < 10; i++) Hot.Fault(A);
  Hot.Fault(B);
  if (int n = faults_until_hot(A, 40); n != 16) { printf("A again hot after %d, 16 wanted\n", n); return 1; }
  // Freed: counted again from nothing.
  const uint64_t C = 0x7f0000;
  for (int i = 0; i < 15; i++) Hot.Fault(C);
  Hot.Clear(C + 100, 1);
  if (int n = faults_until_hot(C, 40); n != 16) { printf("C after free hot after %d, 16 wanted\n", n); return 1; }
  for (int i = 0; i < 15; i++) Hot.Fault(C);
  Hot.Clear(0, uint64_t(1) << 40);
  if (int n = faults_until_hot(C, 40); n != 16) { printf("C after a large free hot after %d\n", n); return 1; }
  // A range freed next to C leaves C's count.
  Hot.Clear(C, 1);
  for (int i = 0; i < 15; i++) Hot.Fault(C);
  Hot.Clear(C + HotCodePages::PageSize, 2 * HotCodePages::PageSize);
  if (!Hot.Fault(C)) { puts("a freed neighbour cleared C"); return 1; }
  // At the top of the address space the walk ends.
  const uint64_t Top = UINT64_MAX & ~(HotCodePages::PageSize - 1);
  for (int i = 0; i < 15; i++) Hot.Fault(Top);
  Hot.Clear(Top - HotCodePages::PageSize, 2 * HotCodePages::PageSize);
  if (int n = faults_until_hot(Top, 40); n != 16) { printf("top page after free hot after %d\n", n); return 1; }
  puts("hot code pages: the 16th fault only, a slot's new page and a freed range start again, the top ends");
  return 0;
}
'''


def host_run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'hot.inc').write_text(text)
    (tree / 'probe.cpp').write_text(probe)
    built = subprocess.run([cxx, '-std=gnu++20', '-O1', '-g', '-Wall', '-Werror', '-fsanitize=address,undefined',
                            str(tree / 'probe.cpp'), '-o', str(tree / 'probe')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'probe')], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


if not shutil.which(cxx):
    print(f'no {cxx}: HotCodePages not run on the host')
else:
    hot = struct(patch)
    result = host_run('original', hot)
    assert result.returncode == 0, result.stdout + result.stderr
    print(result.stdout, end='')
    for name, (old, new) in {
        'hot at every fault from the 16th': ('    return ++Slot.Count == Faults;', '    return ++Slot.Count >= Faults;'),
        'a new page in the slot keeps the count': ('      Slot.Count = 0;\n', ''),
        'free clears nothing': ('      if (Slot.Page == Page) {\n        Slot = {};', '      if (false) {\n        Slot = {};'),
        'free clears the whole table': ('    if (Size >= Slots * PageSize) {', '    if (Size) {'),
        'walk past the top': ('      if (Last - Page < PageSize) {', '      if (Page > Last) {'),
    }.items():
        assert hot.count(old) == 1, name
        assert host_run(name.replace(' ', '-'), hot.replace(old, new)).returncode != 0, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')

# 3. Both lists the build applies.
if not (fex / '.git').exists() or not shutil.which('git'):
    raise SystemExit(f'FAIL: FEX\'s source is not at {fex} (WINE_NX_FEX_DIR): the patches not applied to it')
else:
    revision = re.search(r'^revision=([0-9a-f]{40})$', build, re.M).group(1)
    fixes = re.findall(r'\$horizon_wine/fex/([\w-]+)\.patch', build.split('if [ "$fork" = 1 ]', 1)[0])
    assert {'thread-mutex-taken-again', 'hot-code-pages-check-themselves'} <= set(fixes)
    for stack, first in (('fork', ['horizon-2611']), ('window', ['horizon-2611', 'alias-window'])):
        clone = work / f'fex-{stack}'
        subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', str(fex), str(clone)], check=True)
        subprocess.run(['git', '-C', str(clone), 'checkout', '-q', '--detach', revision], check=True)
        for name in [*first, *fixes]:
            subprocess.run(['git', '-C', str(clone), 'apply', str(horizon_wine / 'fex' / f'{name}.patch')], check=True)
        tracker = (clone / 'Source/Windows/Common/InvalidationTracker.cpp').read_text()
        assert '!NativeWriteIntervals.Query(Page).Enclosed && FEXCore::Allocator::HorizonProtectCode(Page, true)' \
            in tracker, f'{stack}: natively written pages are tracked again'
        assert 'HotPages.Fault(Page)' in tracker
        frontend = (clone / 'FEXCore/Source/Interface/Core/Frontend.cpp').read_text()
        assert 'ExecutableRangeWritable && !ExecutableRangeWriteTracked' in frontend and \
            'BlockIt->ForceFullSMCDetection = true;' in frontend, f'{stack}: untracked blocks do not check themselves'
        print(f'{stack}: applied after {" and ".join(first)} and {len(fixes) - 2} fixes before the two')
print(f'FEX hot code pages check passed; scratch in {work}')
