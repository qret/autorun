#!/usr/bin/env python3
"""Packed placement above 4 GB (horizon-wine/source/horizon_virtmem.c,
horizon_virtmem_place): tests/horizon_va_pack.c against the source, then
against mutants of it, each of which must fail; and the wiring -- Wine's
views without an address go through it (dlls/ntdll/unix/horizon.c,
horizon_mmap_alloc), and the runtime arms it for the game only, after
reading no-va-pack.txt (runtime.c).

An earlier build's Mewgenics was refused a gigabyte by libnx's random search, which had
512 GB to search and scattered views all over it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source_dir = root / 'horizon-wine/source'
tests = root / 'horizon-wine/tests'
virtmem = (source_dir / 'horizon_virtmem.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (source_dir / 'runtime.c').read_text(encoding='utf-8')
work = Path(tempfile.mkdtemp(prefix='va-pack-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'horizon_virtmem.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', '-pthread', f'-I{tests / "horizon_virtmem"}',
                            f'-I{source_dir}', f'-DVIRTMEM_SOURCE="{tree / "horizon_virtmem.c"}"',
                            str(tests / 'horizon_va_pack.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


def function(text, name):
    start = text.index(name)
    return text[start:text.index('\n}\n', start) + 3]


def wired(horizon_text, runtime_text):
    alloc = function(horizon_text, 'static void *horizon_mmap_alloc(')
    if 'horizon_virtmem_place( size, &how )' not in alloc or 'horizon_va_packing_note( size, addr, how )' not in alloc:
        return False
    marker = runtime_text.find('"%.*sno-va-pack.txt"')
    arm = runtime_text.find('horizon_virtmem_pack_arm( runtime_va_pack )')
    game = runtime_text.rfind('Only now, for the game', 0, arm)
    return 0 <= marker < game < arm


result = run('original', virtmem)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert wired(horizon, runtime), 'packing is not wired into horizon_mmap_alloc or armed for the game'

mutants = {
    'kernel map not asked': ('if (!pack_unmapped( at, at + size, &next ))', 'if (0 && !pack_unmapped( at, at + size, &next ))'),
    'stack region not kept out': ('{ InfoType_StackRegionAddress, InfoType_StackRegionSize } };',
                                  '{ InfoType_HeapRegionAddress, InfoType_HeapRegionSize } };'),
    'alias window not kept out': ('if (wine_nx_alias_window_range( &base, &size ) && size <= UINT64_MAX - base)',
                                  'if (0 && wine_nx_alias_window_range( &base, &size ))'),
    'reservations made before the map not in it': (
        'for (range = reservations; range; range = range->next) pack_mark( map, range->start, range->end, 1 );',
        '(void)range;'),
    'a reservation removed stays in the map': ('        va_note( range->start, range->end, 0 );\n', ''),
    'no-va-pack.txt ignored after a failure': ('if (pack_allowed && !tried && (addr = pack_find( size )))',
                                               'if (!tried && (addr = pack_find( size )))'),
    '8 GB reserved does not turn it on': ('if (pack_allowed && !pack_on && va.above_bytes >= PACK_PRESSURE)',
                                          'if (0)'),
    'packing used before the random search': ('    va.random_calls++;\n    if ((addr = virtmemFindCodeMemory( size, 0x1000 ))) return addr;',
                                              '    va.random_calls++;\n    if ((addr = pack_find( size ))) return addr;'),
}
for name, (old, new) in mutants.items():
    assert virtmem.count(old) == 1, name
    result = run(re.sub(r'\W+', '-', name), virtmem.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

for name, (horizon_text, runtime_text) in {
    'horizon_mmap_alloc asks libnx alone': (
        horizon.replace('horizon_virtmem_place ? horizon_virtmem_place( size, &how ) : ', ''), runtime),
    'no-va-pack.txt not read': (horizon, runtime.replace('"%.*sno-va-pack.txt"', '"%.*sno-va-pack-unread.txt"')),
    'armed before the game': (horizon, runtime.replace('Only now, for the game: the launcher', 'Before the game: the launcher')),
}.items():
    assert (horizon_text, runtime_text) != (horizon, runtime), name
    assert not wired(horizon_text, runtime_text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Packing above 4 GB check passed; scratch in {work}')
