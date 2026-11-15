#!/usr/bin/env python3
"""windowscodecs' own registry lists in the registry server's seed
(dlls/ntdll/unix/horizon_wic_registry.h, loaded by horizon_registry_init in
horizon_registry_server.h): the header is what horizon-wine/tools/
make-wic-registry.py makes of dlls/windowscodecs/regsvr.c, it is loaded after
the seed and before classes.reg and system.reg, and tests/registry_server.c
reads it as windowscodecs' info.c does. Then makes sure each of a few mutants
of the header, the generator and the load fails.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
tool = root / 'horizon-wine/tools/make-wic-registry.py'
header = (unix / 'horizon_wic_registry.h').read_text()
server = (unix / 'horizon_registry_server.h').read_text()
test = (root / 'horizon-wine/tests/registry_server.c').read_text()
work = Path(tempfile.mkdtemp(prefix='wic-registry-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
         '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{root / "include"}']
if 'clang' not in Path(cc).name:
    flags += ['-Wno-misleading-indentation', '-Wno-format-truncation']  # what gcc says of the test as it is


def generate_check(tree, output):
    return subprocess.run([sys.executable, '-I', str(tool), str(tree), str(output), '--check'],
                          capture_output=True, text=True)


# The header in the tree is what regsvr.c gives now.
result = generate_check(root, unix / 'horizon_wic_registry.h')
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert '8 decoders' in result.stdout and '30 pixel formats' in result.stdout

# Read after the seed, before the DLL repository's classes and the saved hive.
init = server[server.index('static unsigned int horizon_registry_init(void)'):]
wic = init.index('horizon_reg_load( &horizon_registry, machine, horizon_wic_registry,')
assert init.index('machine_seed, sizeof(machine_seed) - 1') < wic
assert wic < init.index('horizon_registry_load_hive( machine, "horizon-dlls/classes.reg" )')
assert wic < init.index('horizon_registry_load_hive( machine, HORIZON_REGISTRY_SUBDIR "system.reg" )')


def run(name, server_text, header_text):
    tree = work / name
    (tree / 'dlls/ntdll/unix').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir(parents=True)
    (tree / 'scratch').mkdir()
    for part in ('horizon_registry.h', 'horizon_registry_wire.h', 'horizon_registry_paths.h',
                 'horizon_runtime_paths.h', 'horizon_registry_fill.h'):
        (tree / 'dlls/ntdll/unix' / part).write_text((unix / part).read_text())
    (tree / 'dlls/ntdll/unix/horizon_registry_server.h').write_text(server_text)
    (tree / 'dlls/ntdll/unix/horizon_wic_registry.h').write_text(header_text)
    (tree / 'horizon-wine/tests/registry_server.c').write_text(test)
    built = subprocess.run([cc, *flags, str(tree / 'horizon-wine/tests/registry_server.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True)


result = run('original', server, header)
assert result.returncode == 0, result.stdout + result.stderr
line = [l for l in result.stdout.splitlines() if l.startswith('WIC registry:')]
assert line and line[0].endswith('passed'), result.stdout
print(line[0])

load = ('        horizon_reg_load( &horizon_registry, machine, horizon_wic_registry, sizeof(horizon_wic_registry) - 1,\n'
        '                          &errors );\n')
png_instance = ('    "[Software\\\\\\\\Classes\\\\\\\\CLSID\\\\\\\\{7ED96837-96F0-4812-B211-F13C24117ED3}\\\\\\\\Instance'
                '\\\\\\\\{389EA17B-5078-4CDE-B6EF-25C15175C751}]\\n"\n')
mutants = {
    'not loaded': ('server', load, '        (void)errors;\n'),
    'PNG signature a byte off': ('header', '"\\"Pattern\\"=hex:89,50,4e,47,0d,0a,1a,0a\\n"',
                                 '"\\"Pattern\\"=hex:89,50,4e,47,0d,0a,1a,0b\\n"'),
    'PNG not among the decoders': ('header', png_instance, ''),
    'JPEG pattern lost': ('header', '"\\"Pattern\\"=hex:ff,d8\\n"', '"\\"Pattern\\"=hex:ff\\n"'),
}
# 32bpp BGRA's alpha mask, cut to one byte.
alpha = '"\\"3\\"=hex:00,00,00,ff\\n"'
start = header.index('{6FDDC324-4E03-4BFE-B185-3D77768DC90F}\\\\\\\\ChannelMasks]')
end = header.index(alpha, start) + len(alpha)
mutants['alpha mask cut to a byte'] = ('header', header[start:end],
                                       header[start:end].replace('hex:00,00,00,ff', 'hex:ff'))
for name, (where, old, new) in mutants.items():
    text = server if where == 'server' else header
    assert text.count(old) >= 1, name
    changed = text.replace(old, new, 1)
    result = run(name.replace(' ', '-'), changed if where == 'server' else server,
                 changed if where == 'header' else header)
    assert result.returncode != 0, f'mutant survived: {name}'
    if where == 'header':
        (work / 'mutant.h').write_text(changed)
        assert generate_check(root, work / 'mutant.h').returncode != 0, f'--check missed: {name}'
    print(f'mutant fails as it should: {name}')

# The generator itself: a regsvr.c with a decoder's pattern changed gives
# another header, so --check fails against the one in the tree.
regsvr = (root / 'dlls/windowscodecs/regsvr.c').read_text()
old = 'static const BYTE png_magic[] = {137,80,78,71,13,10,26,10};'
assert regsvr.count(old) == 1
fake = work / 'tree'
(fake / 'include').mkdir(parents=True)
(fake / 'dlls/windowscodecs').mkdir(parents=True)
for path in (root / 'include').glob('wincodec*.idl'):
    shutil.copy(path, fake / 'include')
for path in (root / 'dlls/windowscodecs').iterdir():
    if path.is_file():
        shutil.copy(path, fake / 'dlls/windowscodecs')
assert generate_check(fake, unix / 'horizon_wic_registry.h').returncode == 0, 'the copy is not the tree'
(fake / 'dlls/windowscodecs/regsvr.c').write_text(regsvr.replace(old, old.replace('137,80', '137,81')))
assert generate_check(fake, unix / 'horizon_wic_registry.h').returncode != 0, 'generator ignored regsvr.c'
print('mutant fails as it should: regsvr.c changed under the header')
print(f'WIC registry check passed; scratch in {work}')
