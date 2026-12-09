#!/usr/bin/env python3
"""FEX's code arenas and the heap's reserve (horizon-wine/source/fex_jit.c,
native_heap.c): an arena's block of the heap larger than 16 MB is asked for
between wine_nx_native_ballast_keep(1) and (0), so a refused arena halves its
size or has FEX clear its code cache instead of taking the 192 MB the game's
memory and the GPU driver are kept; one of 16 MB, without which FEX stops, may
take it; and the counts [MEMUSE] gives as fex_code_mb,
fex_mapped_mb and fex_arenas follow the arenas and buffers there are, through
every failure path. Runs tests/fex_horizon_jit.c, the Switch side with the
kernel's calls faked, on this host, then makes sure each of a few mutants of
fex_jit.c fails it. The scratch folders are left in a new temporary
directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'horizon-wine/source/fex_jit.c').read_text()
test = (root / 'horizon-wine/tests/fex_horizon_jit.c').read_text()
stub = (root / 'horizon-wine/tests/fex_horizon/switch.h').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='fex-code-memory-'))


def run(name, text):
    tree = work / name
    for folder in ('source', 'tests/fex_horizon'):
        (tree / folder).mkdir(parents=True)
    (tree / 'source/fex_jit.c').write_text(text)
    (tree / 'source/fex_jit.h').write_text((root / 'horizon-wine/source/fex_jit.h').read_text())
    (tree / 'tests/fex_horizon_jit.c').write_text(test)
    (tree / 'tests/fex_horizon/switch.h').write_text(stub)
    built = subprocess.run([cc, '-g', '-Wall', '-Wextra', '-Werror', '-pthread', '-fsanitize=address,undefined',
                            '-D__SWITCH__', f'-I{tree / "tests/fex_horizon"}', str(tree / 'tests/fex_horizon_jit.c'),
                            '-o', str(tree / 'test')], capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=120,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run('original', source)
assert result.returncode == 0, result.stdout + result.stderr
print(result.stdout, end='')

mutants = {
    'arena takes the reserve': ('    if (keep) wine_nx_native_ballast_keep( 1 );\n', ''),
    'reserve kept from the thread after': ('    if (keep) wine_nx_native_ballast_keep( 0 );\n', ''),
    'every arena takes the reserve': ('    keep = size > FEX_ARENA_FIRST_SIZE && wine_nx_native_ballast_keep;',
                                      '    keep = 0;'),
    'FEX stopped for want of 16 MB': ('    keep = size > FEX_ARENA_FIRST_SIZE && wine_nx_native_ballast_keep;',
                                      '    keep = !!wine_nx_native_ballast_keep;'),
    # an arena is the chunk asked for, to 2 MB, not twice it
    'arena twice the chunk, as before': (
        '    if (capacity < FEX_ARENA_FIRST_SIZE) capacity += FEX_ARENA_FIRST_SIZE;\n'
        '    else if (capacity < FEX_ARENA_MAX_SIZE && !small_buffer_held()) capacity += FEX_ARENA_LARGE_ALIGNMENT;\n',
        '    capacity = capacity < FEX_ARENA_MAX_SIZE / 2 ? capacity * 2 : FEX_ARENA_MAX_SIZE;\n'
        '    if (capacity < FEX_ARENA_FIRST_SIZE) capacity = FEX_ARENA_FIRST_SIZE;\n'
        '    (void)small_buffer_held;\n'),
    # Exact arenas spent one more of Horizon's ten code memory objects than an earlier build
    # on FEX's chunks and its dispatcher's 16 KB: 7 against 6 at 256 MB.
    'arenas exact, one more than before': (
        '    if (capacity < FEX_ARENA_FIRST_SIZE) capacity += FEX_ARENA_FIRST_SIZE;\n'
        '    else if (capacity < FEX_ARENA_MAX_SIZE && !small_buffer_held()) capacity += FEX_ARENA_LARGE_ALIGNMENT;\n',
        '    if (capacity < FEX_ARENA_FIRST_SIZE) capacity = FEX_ARENA_FIRST_SIZE;\n'
        '    (void)small_buffer_held;\n'),
    'no room for a chunk beside a small buffer': (
        '    if (capacity < FEX_ARENA_FIRST_SIZE) capacity += FEX_ARENA_FIRST_SIZE;\n',
        '    if (capacity < FEX_ARENA_FIRST_SIZE) capacity = FEX_ARENA_FIRST_SIZE;\n'),
    'no room for a small buffer that comes after the chunks': (
        '    else if (capacity < FEX_ARENA_MAX_SIZE && !small_buffer_held()) capacity += FEX_ARENA_LARGE_ALIGNMENT;\n',
        '    (void)small_buffer_held;\n'),
    'room kept beside every chunk': ('!small_buffer_held()) capacity', '(small_buffer_held() || 1)) capacity'),
    'room kept beside the largest chunk': ('    else if (capacity < FEX_ARENA_MAX_SIZE && ', '    else if ('),
    'any buffer counted small': ('        if (mapping->size < FEX_ARENA_FIRST_SIZE) return 1;',
                                 '        return 1;'),
    'every arena of the largest chunk': (
        '    size_t capacity = (size + FEX_ARENA_LARGE_ALIGNMENT - 1) & ~(size_t)(FEX_ARENA_LARGE_ALIGNMENT - 1);',
        '    size_t capacity = FEX_ARENA_MAX_SIZE;'),
    'small buffers under the least arena': ('    if (capacity < FEX_ARENA_FIRST_SIZE) capacity += FEX_ARENA_FIRST_SIZE;',
                                            '    if (capacity < FEX_ARENA_FIRST_SIZE) {}'),
    'not to 2 MB': (
        '    size_t capacity = (size + FEX_ARENA_LARGE_ALIGNMENT - 1) & ~(size_t)(FEX_ARENA_LARGE_ALIGNMENT - 1);',
        '    size_t capacity = size;'),
    'arena freed still counted': ('    if (arena->backing) note_arena( arena->size, 0 );\n', ''),
    'arena counted before its block': ('    note_arena( size, 1 );\n', ''),
    'closed buffer still handed out': (
        '            *entry = next;\n            __atomic_sub_fetch( &mapped_bytes, mapping->size, __ATOMIC_RELAXED );\n'
        '            free( mapping );\n        }\n        break;',
        '            *entry = next;\n            free( mapping );\n        }\n        break;'),
    'released buffer still handed out': (
        '        else\n        {\n            *entry = next;\n'
        '            __atomic_sub_fetch( &mapped_bytes, mapping->size, __ATOMIC_RELAXED );\n',
        '        else\n        {\n            *entry = next;\n'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('\'', ''), source.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'FEX code memory check passed; scratch in {work}')
