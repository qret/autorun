#!/usr/bin/env python3
"""Packed placement above 4 GB (horizon-wine/source/horizon_virtmem.c,
horizon_virtmem_place): tests/horizon_va_pack.c against the source, then
against mutants of it, each of which must fail; and the wiring -- Wine's
views without an address go through it (dlls/ntdll/unix/horizon.c,
horizon_mmap_alloc), and the runtime arms it for the game only, after
reading no-va-pack.txt (runtime.c).

An earlier build's Mewgenics was refused a gigabyte by libnx's random search, which had
512 GB to search and scattered views all over it.

A reservation goes in O(1) (__wrap_virtmemRemoveReservation): the node
is the token. tests/horizon_virtmem_remove.c makes 50 000 and takes them away
in a random order, then mutants of it: the old code walked the list for each, 1-2.4 ms
a compressed chunk on Mewgenics' level.

Then map_view (dlls/ntdll/unix/virtual.c, horizon_view_goes_high): a 64-bit
ASLR program's views of 32 MB and more go above 4 GB, not into the 2 GB Wine
keeps reserved below it, which 64 MB pools would fill; tests/horizon_va_high.c
against the function and the branch cut out of virtual.c, then mutants.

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
virtual = (root / 'dlls/ntdll/unix/virtual.c').read_text()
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


def run_remove(name, text):
    tree = work / ('remove-' + name)
    tree.mkdir()
    (tree / 'horizon_virtmem.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', '-pthread', f'-I{tests / "horizon_virtmem"}',
                            f'-I{source_dir}', f'-DVIRTMEM_SOURCE="{tree / "horizon_virtmem.c"}"',
                            str(tests / 'horizon_virtmem_remove.c'), '-o', str(tree / 'test')],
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
    game = runtime_text.rfind("Only now, for the game: the launcher's views", 0, arm)
    return 0 <= marker < game < arm


result = run('original', virtmem)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert wired(horizon, runtime), 'packing is not wired into horizon_mmap_alloc or armed for the game'

mutants = {
    'kernel map not asked': ('if (!pack_unmapped( at, at + size, &next ))', 'if (0 && !pack_unmapped( at, at + size, &next ))'),
    'stack region not kept out': ('{ InfoType_StackRegionAddress, InfoType_StackRegionSize } };',
                                  '{ InfoType_HeapRegionAddress, InfoType_HeapRegionSize } };'),
    'alias window not kept out': ('if (start < pack_window.end && pack_window.start < end) return pack_window.end;',
                                  ''),
    'alias window reserved after arming not seen': ('    pack_window_update();\n    length = pack_round_up( size );',
                                                    '    length = pack_round_up( size );'),
    'slot count stops at 255': ('#define PACK_FULL 0xffff', '#define PACK_FULL 255'),
    'packing named for what the random search placed': ('        turned = 1;\n    }', '        turned = 1;\n        *how = 2;\n    }'),
    'random search left below 4 GB': ('if ((uintptr_t)addr >= PACK_LOW || !pack_allowed', 'if (1 || !pack_allowed'),
    'reservations made before the map not in it': (
        'for (range = reservations; range; range = range->next) pack_mark( map, range->start, range->end, 1 );',
        '(void)range;'),
    'a reservation removed stays in the map': ('    va_note( range->start, range->end, 0 );\n', ''),
    'no-va-pack.txt ignored after a failure': ('if (pack_allowed && !tried && (addr = pack_find( size )))',
                                               'if (!tried && (addr = pack_find( size )))'),
    '8 GB in reservations does not turn it on': ('if (pack_allowed && !pack_on && va.above_bytes >= PACK_PRESSURE)',
                                          'if (0)'),
    'packing used before the random search': ('    va.random_calls++;\n    if ((addr = virtmemFindCodeMemory( size, 0x1000 )))\n',
                                              '    va.random_calls++;\n    if ((addr = pack_find( size )))\n'),
}
for name, (old, new) in mutants.items():
    assert virtmem.count(old) == 1, name
    result = run(re.sub(r'\W+', '-', name), virtmem.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

result = run_remove('original', virtmem)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
for name, (old, new) in {
    # a walk from the newest node to the one to remove
    'removal walks the list': ('    before = (struct reservation_range *)(range->back & ~(uintptr_t)RANGE_OURS);\n',
                               '    for (before = NULL, range = reservations; range != (struct reservation_range *)reservation;\n'
                               '         before = range, range = range->next) {}\n'),
    'the node after keeps its old back': ('    if (range->next) range->next->back = range->back;\n', ''),
    'the node before keeps its old next': ('    if (before) before->next = range->next;\n', '    if (before) {}\n'),
    'a new node is not the back of the old head': (
        '    if (reservations) reservations->back = (uintptr_t)range | RANGE_OURS;\n', ''),
    "libnx's own taken for the wrappers'": ('    if (!range || !(range->back & RANGE_OURS))\n', '    if (!range)\n'),
    'libnx handed the node, not its reservation': ('    __real_virtmemRemoveReservation( range->reservation );\n',
                                                   '    __real_virtmemRemoveReservation( reservation );\n'),
    "taken from the map, not from [VA]'s counts": ('            va.above_count--;\n', ''),
    # the counts in [VA]: removals, their time, the nodes held, libnx's own
    'removals not counted': ('    va.removed++;\n', ''),
    'removals not timed': ('    va.remove_ticks += ticks;\n', ''),
    'nodes held not counted down': ('    va.live--;\n', ''),
    "libnx's own not counted": ('    va.foreign++;\n', ''),
    'counts not in [VA]': ("removed %llu in %llu ms (longest %llu us), held %u, libnx's own %u\",",
                           "removed %llu in %llu ms (longest %llu us), held %u, libnx %u\","),
}.items():
    assert virtmem.count(old) == 1, name
    result = run_remove(re.sub(r'\W+', '-', name), virtmem.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

for name, (horizon_text, runtime_text) in {
    'horizon_mmap_alloc asks libnx alone': (
        horizon.replace('horizon_virtmem_place ? horizon_virtmem_place( size, &how ) : ', ''), runtime),
    'no-va-pack.txt not read': (horizon, runtime.replace('"%.*sno-va-pack.txt"', '"%.*sno-va-pack-unread.txt"')),
    'armed before the game': (horizon, runtime.replace("Only now, for the game: the launcher's views", "Before the game: the launcher's views")),
}.items():
    assert (horizon_text, runtime_text) != (horizon, runtime), name
    assert not wired(horizon_text, runtime_text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


def run_high(name, text):
    tree = work / ('high-' + name)
    tree.mkdir()
    start = text.index('extern int horizon_virtmem_large_high __attribute__((weak));')
    (tree / 'high.inc').write_text(text[start:text.index('\n}\n', start) + 3])
    view = function(text, 'static NTSTATUS map_view(')
    start = view.index('        void *start = address_space_start;')
    end_text = 'ptr = unmap_extra_space( ptr, view_size, host_size, free_mask );\n'
    (tree / 'branch.inc').write_text(view[start:view.index(end_text, start) + len(end_text)])
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            f'-DVIEW_HIGH_SOURCE="{tree / "high.inc"}"',
                            f'-DVIEW_BRANCH_SOURCE="{tree / "branch.inc"}"',
                            str(tests / 'horizon_va_high.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run_high('original', virtual)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert virtmem.count('__atomic_store_n( &horizon_virtmem_large_high, allowed, __ATOMIC_RELAXED );') == 1

for name, (old, new) in {
    'small views go above too': ('size < ((size_t)32 << 20)', 'size < ((size_t)0)'),
    'zero_bits views go above': ('if (limit_low || limit_high || top_down ||', 'if (limit_low || top_down ||'),
    'WoW64 goes above': ('return is_win64 && !is_wow64() && use_aslr();', 'return is_win64 && use_aslr();'),
    'without ASLR goes above': ('return is_win64 && !is_wow64() && use_aslr();', 'return is_win64 && !is_wow64();'),
    'no-va-pack.txt ignored': ('!__atomic_load_n( &horizon_virtmem_large_high, __ATOMIC_RELAXED )', '0'),
    'large views still below first': ('if (!high && (ptr = map_reserved_area(', 'if ((ptr = map_reserved_area('),
    'no last resort below when above is full': ('if (high && (ptr = map_reserved_area(', 'if (0 && high && (ptr = map_reserved_area('),
    'errno of the way below kept': ('                errno = err;   /* out of address space above', '                (void)err;   /* out of address space above'),
    # views on 2 MB (horizon_large_view_aligned) above 4 GB only, on 64 KB when there is no room
    '2 MB below 4 GB too': ('if (!high && (ptr = map_reserved_area( start, end, host_size, top_down, unix_prot, align_mask )))',
                            'if (!high && (ptr = map_reserved_area( start, end, host_size, top_down, unix_prot, free_mask )))'),
    'no room on 2 MB fails': ('                    continue;\n                }\n#endif\n', '                }\n#endif\n'),
    '2 MB not asked of the free space': ('            view_size = host_size + free_mask + 1;\n        }', '        }'),
    'views on 2 MB not counted': ('        if (free_mask != align_mask) __atomic_add_fetch( &wine_nx_large_views[0], 1, __ATOMIC_RELAXED );\n', ''),
}.items():
    assert virtual.count(old) == 1, name
    result = run_high(re.sub(r'\W+', '-', name), virtual.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

result = run('arm-leaves-map-view-below', virtmem.replace(
    '__atomic_store_n( &horizon_virtmem_large_high, allowed, __ATOMIC_RELAXED );', ''))
assert result.returncode != 0, 'mutant survived: arming does not send large views above'
print('mutant fails as it should: arming does not send large views above')
print(f'Packing above 4 GB check passed; scratch in {work}')
