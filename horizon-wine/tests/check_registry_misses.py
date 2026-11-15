#!/usr/bin/env python3
"""The [REGMISS] lines of the in-process registry server
(dlls/ntdll/unix/horizon_registry_server.h, horizon_registry_miss_line): a key
or value under Software that a program asked for and was not given is named
once, Windows' and Wine's own branches left out, at most 40 lines a run. Runs
tests/registry_server.c as it is, then makes sure each of a few mutants of
that code -- a branch not left out, the same name twice, no limit, other
keys than Software, values not named, the line written under the lock --
fails it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
server = (unix / 'horizon_registry_server.h').read_text()
test = (root / 'horizon-wine/tests/registry_server.c').read_text()
work = Path(tempfile.mkdtemp(prefix='registry-misses-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
         '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{root / "include"}']
if 'clang' not in Path(cc).name:
    flags += ['-Wno-misleading-indentation', '-Wno-format-truncation']  # what gcc says of the test as it is


def run(name, text):
    tree = work / name
    (tree / 'dlls/ntdll/unix').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir(parents=True)
    (tree / 'scratch').mkdir()
    for header in ('horizon_registry.h', 'horizon_registry_wire.h', 'horizon_registry_paths.h',
                   'horizon_runtime_paths.h', 'horizon_wic_registry.h', 'horizon_registry_fill.h'):
        (tree / 'dlls/ntdll/unix' / header).write_text((unix / header).read_text())
    (tree / 'dlls/ntdll/unix/horizon_registry_server.h').write_text(text)
    (tree / 'horizon-wine/tests/registry_server.c').write_text(test)
    subprocess.run([cc, *flags, str(tree / 'horizon-wine/tests/registry_server.c'), '-o', str(tree / 'test')],
                   check=True)
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True)


result = run('original', server)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

mutants = {
    'Wine not left out': ('"Microsoft", "Wine", "Classes"', '"Microsoft", "Classes"'),
    'Wow6432Node not looked through': ('branch += 12;', 'branch += 0;'),
    'a prefix taken for a branch': ("(!branch[len] || branch[len] == '\\\\' || branch[len] == ' ')", '1'),
    'the same name twice': ('if (horizon_registry_miss_seen[i] == hash) return 0;', ''),
    'HKLM and HKCU one name': ('    hash ^= hive[3];  /* HKLM and HKCU apart */\n', ''),
    'case counted': ('tolower( (unsigned char)rest[i] )', '(unsigned char)rest[i]'),
    'no limit': ('horizon_registry_misses < HORIZON_REGISTRY_MISS_LIMIT)\n        {\n            miss_at = 0;',
                 '1)\n        {\n            miss_at = 0;'),
    'last line not marked': ('" (and no more of these this run)"', '""'),
    'all of Machine': ('{ "Registry\\\\Machine\\\\Software\\\\", "HKLM\\\\SOFTWARE\\\\" },',
                       '{ "Registry\\\\Machine\\\\", "HKLM\\\\SOFTWARE\\\\" },'),
    'values not named': ('            horizon_registry_miss_line( miss, sizeof(miss), miss_path );\n        }\n        break;',
                         '        }\n        break;'),
    'written under the lock': ('    pthread_mutex_unlock( &horizon_server_objects_mutex );\n    if (trace[0])',
                               '    if (miss[0] && &wine_nx_runtime_trace) wine_nx_runtime_trace( miss );\n'
                               '    pthread_mutex_unlock( &horizon_server_objects_mutex );\n    if (trace[0])'),
}
for name, (old, new) in mutants.items():
    assert server.count(old) == 1, name
    result = run(name.replace(' ', '-'), server.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Registry misses check passed; scratch in {work}')
