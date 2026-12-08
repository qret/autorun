#!/usr/bin/env python3
"""fex/block-list-in-segments.patch: FEX's block map (GuestToHostMap::BlockList)
never asks the heap for a large piece.

Mewgenics after its first battle: the plain ankerl map keeps its values
in one vector, which at 2^17 blocks wanted 10 MB in one piece; the runtime's
fragmented heap (largest free piece 6 MB) refused it, FEX wrote through the
null under the map's write lock, and the thread then waited for that lock
itself. The patch makes the map ankerl's segmented_map.

On the host: the map's type as the patch declares it, with the allocator
swapped for one that records the largest request, takes 2^19 entries of the
size FEX's BlockEntry has (40 bytes); no request may pass 128 KB. The same with
the plain map (what FEX had) must ask for more than 8 MB, which shows the
measure works. The patch must be in the list every FEX build applies (fixes in
tools/build-fex-window.sh). Needs the FEX checkout the build uses (for ankerl's
header): toolchains/fex-2611-fork, or WINE_NX_FEX_SOURCE.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
patch = (horizon_wine / 'fex/block-list-in-segments.patch').read_text()
build_script = (horizon_wine / 'tools/build-fex-window.sh').read_text()
source = Path(os.environ.get('WINE_NX_FEX_SOURCE', horizon_wine / 'toolchains/fex-2611-fork'))
ankerl = source / 'External/unordered_dense/include'
if not (ankerl / 'ankerl/unordered_dense.h').exists():
    sys.exit(f'no ankerl/unordered_dense.h under {ankerl}: the build stand has the FEX checkout')

# Every FEX build: the patch is in fixes, which all three lists take.
assert re.search(r'^fixes="\$fixes \$horizon_wine/fex/block-list-in-segments\.patch"$', build_script, re.M), \
    'block-list-in-segments.patch is not in fixes'
for name in ('patches="$horizon_wine/fex/horizon-2611.patch $fixes"',
             'patches="$horizon_wine/fex/horizon-2611.patch $horizon_wine/fex/alias-window.patch $fixes"'):
    assert name in build_script, name
assert build_script.index('block-list-in-segments.patch') < build_script.index('if [ "$fork" = 1 ]; then'), \
    'fixes gets the patch after the lists take it'

# The declaration the patch puts in, as one expression.
added = [line[1:] for line in patch.splitlines() if line.startswith('+') and not line.startswith('+++')]
code = ' '.join(line.strip() for line in added if not line.strip().startswith('//'))
assert code.endswith('BlockList;'), code
removed = [line[1:].strip() for line in patch.splitlines() if line.startswith('-') and not line.startswith('---')]
assert removed == ['fextl::robin_map<uint64_t, BlockEntry> BlockList;'], removed
declared = code[:-len('BlockList;')].strip()
assert declared.startswith('ankerl::unordered_dense::segmented_map<'), declared
assert 'fextl::FEXAlloc<std::pair<uint64_t, BlockEntry>>' in declared, declared

MODEL = r'''
#include <ankerl/unordered_dense.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

static size_t largest;
namespace fextl {
template<typename T>
struct FEXAlloc {
  using value_type = T;
  FEXAlloc() = default;
  template<class U> FEXAlloc(const FEXAlloc<U>&) {}
  T* allocate(size_t n) {
    if (n * sizeof(T) > largest) largest = n * sizeof(T);
    return static_cast<T*>(std::malloc(n * sizeof(T)));
  }
  void deallocate(T* p, size_t) { std::free(p); }
  template<class U> bool operator==(const FEXAlloc<U>&) const { return true; }
};
template<class T> using vector = std::vector<T, FEXAlloc<T>>;
}
struct BlockEntry {
  uint64_t HostCode;
  fextl::vector<uint64_t> CodePages;
};
static_assert(sizeof(std::pair<uint64_t, BlockEntry>) == 40);

int main() {
  TYPE BlockList;
  for (uint64_t i = 0; i < (1u << 19); i++) {
    auto& e = BlockList.insert_or_assign(0x140001000 + i * 0x10, BlockEntry {i, {}}).first->second;
    assert(e.HostCode == i);
  }
  for (uint64_t i = 0; i < (1u << 19); i += 4099) assert(BlockList.find(0x140001000 + i * 0x10)->second.HostCode == i);
  for (uint64_t i = 0; i < (1u << 19); i += 2) BlockList.erase(0x140001000 + i * 0x10);
  assert(BlockList.size() == (1u << 18));
  BlockList.clear();
  printf("%zu\n", largest);
}
'''

work = Path(tempfile.mkdtemp(prefix='fex-block-list.', dir=os.environ.get('TMPDIR')))
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
try:
    def largest(name, type_):
        (work / f'{name}.cpp').write_text(MODEL.replace('TYPE', type_))
        subprocess.run([cxx, '-std=c++20', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-I', str(ankerl), str(work / f'{name}.cpp'), '-o', str(work / name)], check=True)
        return int(subprocess.run([str(work / name)], check=True, capture_output=True, text=True).stdout)

    patched = largest('patched', declared)
    plain = largest('plain', 'ankerl::unordered_dense::map<uint64_t, BlockEntry, std::hash<uint64_t>, '
                             'std::equal_to<uint64_t>, fextl::FEXAlloc<std::pair<uint64_t, BlockEntry>>>')
    assert plain > 8 << 20, f'the plain map asked for {plain} bytes at most: the measure does not see it'
    assert patched <= 128 << 10, f'the patched block map asked for {patched} bytes in one piece'
finally:
    shutil.rmtree(work, ignore_errors=True)

print(f'FEX block map in pieces: 2^19 blocks, largest request {patched >> 10} KB (the plain map: {plain >> 20} MB)')
