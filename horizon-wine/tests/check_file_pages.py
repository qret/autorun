#!/usr/bin/env python3
"""File pages (dlls/ntdll/unix/horizon_file_pages.h): memory a read of a file
filled, given up under memory pressure while it still matches the file and
read back from it when touched.

Builds horizon-wine/tests/horizon_file_pages.c against the header, then
against mutants of it, each of which must fail: the rules that keep a page a
program changed, or a page a file no longer holds, from being handed back."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_file_pages.h').read_text()
test = (root / 'horizon-wine/tests/horizon_file_pages.c').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='file-pages.', dir=os.environ.get('TMPDIR')))


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'horizon_file_pages.h').write_text(text)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', f'-I{tree}', f'-I{root / "include"}',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    # joined although the file does not carry on there
    'reads joined without the file offset': ('          ext->offset + ext->size == note->offset &&\n', ''),
    # a write between the in-place check and the unmap is lost
    'no second check on the source': (
        '        if (fp_hash( (const char *)source + (size_t)i * FP_PAGE, FP_PAGE ) == ext->hashes[first + i]) continue;',
        '        if (1) continue;'),
    # a file that changed is handed to the program as it now is
    'refault not checked': (
        '            if (fp_hash( (char *)dst + (page - addr) + (size_t)j * FP_PAGE, FP_PAGE ) != ext->hashes[i + j])',
        '            if (0)'),
    # the edge of a buffer rounded the wrong way
    'partial first page fingerprinted': (
        '    uintptr_t first = fp_page_up( addr ), end = addr + size, last = fp_page_down( end );',
        '    uintptr_t first = fp_page_down( addr ), end = addr + size, last = fp_page_down( end );'),
    # the page two reads share, changed in between, taken for the file's
    'shared page not checked': ('           ext->tail_hash == note->head_prefix_hash)))', '           1)))'),
    # the in-place filter that keeps changed pages mapped
    'changed pages not filtered': (
        '                    clean = fp_hash( (const void *)(first + (uintptr_t)i * FP_PAGE), FP_PAGE ) == ext->hashes[i];',
        '                    clean = 1;'),
    # young reads given up at once
    'no minimum age': ('        if (now - ext->read_ns < FP_MIN_AGE_NS) break;  /* the rest are younger */\n', ''),
    # a page read back twice given up again at once
    'no hot pages': ('        if (ext->refault_ns && now - ext->refault_ns < FP_HOT_WINDOW_NS) ext->hot_until_ns = now + FP_HOT_NS;\n', ''),
    # scattered pages given up where the pool wants runs
    'runs of any length': ('                if (run && !whole && run >= FP_RUN_PAGES)', '                if (run && !whole)'),
    # a decommitted range keeps its record and comes back with the file's bytes
    'forget keeps the record': ('    if (!size || end < addr) return 0;\n    while', '    if (size) return 0;\n    while'),
    # a file opened for writing goes on being recorded
    'written file recorded': ('    if (!source || source->written || fp_excluded', '    if (!source || fp_excluded'),
    # memory lent to a device recorded again
    'exclusions ignored': ('        if (store->exclusions[i].start < addr + size && addr < store->exclusions[i].end) return 1;',
                           '        if (!addr && !size && 0) return 1;'),
    # the reclaim goes on while refaults flood in
    'no thrash pause': ('    if (now < store->thrash_until_ns) return 0;\n', ''),
    # a whole-only block given up in part
    'whole pieces in part': ('                else if (run && whole && run == hi - lo && run >= FP_SMALL_RUN_PAGES)',
                             '                else if (run && whole && run >= FP_SMALL_RUN_PAGES)'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

print(f'File pages check passed; scratch in {work}')
