#!/usr/bin/env python3
"""The launcher's check of the Windows DLLs (source/launcher_dlls.c, worker) on
a card that has every file and no record of them -- the dead end where Download
stays off, nothing ever writes the record and every start reads 1 GB again: the
check writes the record, and when the card cannot be written, the player is told
to fix the archive bit. Builds tests/launcher_dlls.c around the launcher's own
source with a part of the DLL repository's checkout (horizon-dlls/) for a card,
runs it, then makes sure each of a few mutants of launcher_dlls.c fails it.

Needs SDL2 (pkg-config sdl2), zlib and zstd. Where SDL_ttf's or OpenSSL's
headers are missing, the little the test needs of them is declared here (the
launcher draws nothing in it, and libcrypto itself is still linked)."""
from pathlib import Path
import ctypes.util
import json
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
horizon_wine = root / 'horizon-wine'
repo = root / 'horizon-dlls'
source = (horizon_wine / 'source/launcher_dlls.c').read_text()
work = Path(tempfile.mkdtemp(prefix='launcher-dlls-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
manifest = repo / 'switch/wine/horizon-dlls/manifest.json'
if not manifest.exists():
    sys.exit(f'no DLL repository in {repo}')

shims = work / 'shims'
(shims / 'openssl').mkdir(parents=True)
(shims / 'SDL_ttf.h').write_text('typedef struct _TTF_Font TTF_Font;\n')
(shims / 'openssl/sha.h').write_text(
    '#include <stddef.h>\n'
    'typedef struct SHA256state_st { unsigned int h[8], Nl, Nh, data[16], num, md_len; } SHA256_CTX;\n'
    'int SHA256_Init( SHA256_CTX *c );\n'
    'int SHA256_Update( SHA256_CTX *c, const void *data, size_t len );\n'
    'int SHA256_Final( unsigned char *md, SHA256_CTX *c );\n')
sdl = subprocess.run(['pkg-config', '--cflags', '--libs', 'sdl2'], check=True, capture_output=True,
                     text=True).stdout.split()
libs = ['-lzstd', '-lz']
if sys.platform != 'darwin':
    probe = subprocess.run([cc, '-x', 'c', '-fsyntax-only', '-'], input='#include <openssl/sha.h>\n',
                           capture_output=True, text=True)
    crypto = ctypes.util.find_library('crypto')
    libs.append('-lcrypto' if probe.returncode == 0 or not crypto else f'-l:{crypto}')
subprocess.run([sys.executable, str(horizon_wine / 'tools/runtime_features.py'), '--header',
                str(work / 'horizon_dll_features.h')], check=True)

# A part of the repository, with every file a program needs before its own code.
wanted = {
    'drive_c/windows/system32': {'ntdll.dll', 'wow64.dll', 'wow64win.dll', 'winebox64.dll', 'win32u.dll',
                                 'apisetschema.dll', 'kernel32.dll', 'kernelbase.dll'},
    'drive_c/windows/syswow64': {'ntdll.dll', 'kernel32.dll', 'kernelbase.dll', 'msvcrt.dll', 'quartz.dll',
                                 'devenum.dll'},
}
m = json.loads(manifest.read_text())
m['files'] = [f for f in m['files'] if f['name'] in wanted.get(f['path'], ())]
assert len(m['files']) == sum(map(len, wanted.values())), len(m['files'])
(work / 'served.json').write_text(json.dumps(m, indent=1))
card = work / 'card'
for f in m['files']:
    (card / f['path']).mkdir(parents=True, exist_ok=True)
    shutil.copyfile(repo / 'switch/wine' / f['path'] / f['name'], card / f['path'] / f['name'])


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'launcher_dlls.c').write_text(text)
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-deprecated-declarations', '-O1', '-g',
             '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{horizon_wine / "source"}',
             f'-I{work}', '-idirafter', str(shims), f'-DLAUNCHER_DLLS_SOURCE="{tree / "launcher_dlls.c"}"']
    subprocess.run([cc, *flags, str(horizon_wine / 'tests/launcher_dlls.c'), str(horizon_wine / 'source/horizon_dlls.c'),
                    *sdl, *libs, '-lpthread', '-o', str(tree / 'test')], check=True)
    shutil.copytree(card, tree / 'card', symlinks=False)
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0', SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy')
    return subprocess.run([str(tree / 'test'), str(work / 'served.json'), str(tree / 'card')], env=env,
                          capture_output=True, text=True, timeout=300)


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    'no record written': ('if (d->result == HORIZON_DLLS_OK && files_without_record( d ))',
                          'if (d->result == HORIZON_DLLS_OK && files_without_record( d ) && 0)'),
    'with files to download': ('!d->have_local && !d->plan.pending && d->plan.current', '!d->have_local && d->plan.current'),
    'over a record': ('!d->have_local && !d->plan.pending', '!d->plan.pending'),
    'the record not read back': ('the record is written" );\n                replan( d, 0 );',
                                 'the record is written" );'),
    'nothing logged': ('                wine_nx_runtime_trace( "[DLLS] the card had the files but no record of them; '
                       'the record is written" );\n', ''),
    'a failure not kept': ('                d->record_failed = 1;\n', ''),
    'no advice before a game': ('    if (d->record_failed) snprintf( text, sizeof(text), "%s", record_failed_text );\n'
                                '    else snprintf', '    snprintf'),
    'no notice of it': ('d->record_failed ? "Windows DLLs: the card could not be written.', '0 ? "Windows DLLs: the card could not be written.'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    result = run(name.replace(' ', '-'), source.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Launcher DLLs check passed; scratch in {work}')
