#!/usr/bin/env python3
"""The arena of an address by the page pool's index (dlls/ntdll/unix/
horizon_pool.h, horizon_pages_arena): tests/horizon_pool_index.c against
the header, then against mutants of it, each of which must fail; and the
wiring -- file_pages_in_arena (horizon.c), asked of every chunk compressed,
asks the index too.

Before this change, each lookup walked the whole array of arenas, 2048 places of 544
bytes for an earlier build's ~1100 arenas of Mewgenics, three to five times a compressed
chunk under mapping_mutex, and a block taken in walked it twice more on each
free.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_pool.h').read_text()
horizon = (unix / 'horizon.c').read_text()
test = root / 'horizon-wine/tests/horizon_pool_index.c'
work = Path(tempfile.mkdtemp(prefix='pool-index-', dir=os.environ.get('TMPDIR')))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'horizon_pool.h').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', f'-DPOOL_SOURCE="{tree / "horizon_pool.h"}"', str(test),
                            '-o', str(tree / 'test')], capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:   # an index too full to end a probe fails too
        return subprocess.CompletedProcess([], 1, '', 'timed out')


def function(text, name):
    start = text.index(name)
    return text[start:text.index('\n}\n', start) + 3]


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
in_arena = function(horizon, 'static BOOL file_pages_in_arena(')
assert 'return horizon_pages_arena( &backing_pages, ptr ) != NULL;' in in_arena, 'file_pages_in_arena walks the arenas'

mutants = {
    "an arena of the pool's own not in the index": (
        '        horizon_pages_index_add( pool, arena );\n        arena->free_pages = HORIZON_POOL_PAGES - pages;',
        '        arena->free_pages = HORIZON_POOL_PAGES - pages;'),
    'slices taken in not in the index': ('        horizon_pages_index_add( pool, arena );\n        arena->block = block;',
                                         '        arena->block = block;'),
    "a block's slices stay in the index": (
        '        horizon_pages_index_drop( pool, arena );\n        memset( arena, 0, sizeof(*arena) );\n'
        '        pool->active_arenas--;\n        pool->reclaims++;\n    }\n    free( block );',
        '        memset( arena, 0, sizeof(*arena) );\n'
        '        pool->active_arenas--;\n        pool->reclaims++;\n    }\n    free( block );'),
    'a freed arena stays in the index': ('                horizon_pages_index_drop( pool, arena );\n                free( arena->memory );',
                                         '                free( arena->memory );'),
    'a trimmed arena stays in the index': ('        horizon_pages_index_drop( pool, arena );\n        free( arena->memory );',
                                           '        free( arena->memory );'),
    'not made again when the array grows': ('    if (pool->index_size < 2 * pool->capacity) horizon_pages_reindex( pool );',
                                            '    if (!pool->index) horizon_pages_reindex( pool );'),
    'the run after a gap not moved up': (
        '        if (at < next ? at < home && home <= next : at < home || home <= next) continue;',
        '        (void)home;\n        continue;'),
    'an entry moved up past its home': (
        '        if (at < next ? at < home && home <= next : at < home || home <= next) continue;', '        (void)home;'),
    'the index kept after the last arena': (
        '        free( pool->index );\n        pool->index = NULL;\n        pool->index_size = 0;\n    }\n    return freed;',
        '    }\n    return freed;'),
    'a block given back with a slice in use': (
        '        if ((arena = horizon_pages_arena( pool, block + i * HORIZON_POOL_ARENA )) && arena->block == block &&\n'
        '            arena->free_pages != HORIZON_POOL_PAGES)\n            return 0;\n', '        (void)0;\n'),
    'the arenas walked with an index': ('    if (pool->index)\n    {\n        uint32_t entry;',
                                        '    if (0)\n    {\n        uint32_t entry;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(re.sub(r'\W+', '-', name), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Pool index check passed; scratch in {work}')
