#!/usr/bin/env python3
"""Wine Mono on the console (source/wine_mono.c): the launcher downloads WineHQ's
release, or takes the one copied to the card, checks its SHA-256 and unpacks the
files tools/wine_mono_payload.py keeps into C:\\windows\\mono\\mono-2.0, where
mscoree looks first. Built for the host with tests/wine_mono_install.c and run
on GNU tar archives made here: the files kept, a link made a copy, long names,
an install replacing the last one, and every archive that has to be refused
(a hash, a way out of the folder, a link with no file, a duplicate the card
cannot tell apart, a missing or wrong runtime, a cancel) leaving the card as it
was. Then each mutant of the code must fail the same run.

With WINE_MONO_ARCHIVE naming the real wine-mono-11.3.0-arm64.tar.xz, it is
installed too and must give the files, byte for byte, that
tools/wine_mono_payload.py stages from it.

Needs a C compiler, libcurl and liblzma (lzma.h; WINE_NX_LZMA_INCLUDE names a
folder with it, WINE_NX_LZMA_LIB the library to link)."""
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
root = horizon_wine.parent
source_dir = horizon_wine / 'source'
code = (source_dir / 'wine_mono.c').read_text()
header = (source_dir / 'wine_mono.h').read_text()

spec = importlib.util.spec_from_file_location('wine_mono_payload', horizon_wine / 'tools/wine_mono_payload.py')
payload = importlib.util.module_from_spec(spec)
spec.loader.exec_module(payload)


def define(name):
    return re.search(rf'#define {name} "([^"]*)"', header).group(1)


# One release everywhere: what mscoree asks for, the package tool and the launcher.
version = define('WINE_MONO_VERSION')
mscoree = (root / 'dlls/mscoree/mscoree_private.h').read_text()
assert f'#define WINE_MONO_VERSION "{version}"' in mscoree, 'mscoree wants another Wine Mono'
assert version == payload.VERSION and define('WINE_MONO_SHA256') == payload.ARCHIVE_SHA256
assert '#define WINE_MONO_DIR WINE_MONO_PARENT "/mono-2.0"' in header
assert define('WINE_MONO_PARENT') + '/mono-2.0' == payload.INSTALL_PATH.as_posix()[len('switch/wine/'):]
ROOT = payload.ROOT
ARCHIVE_NAME = f'wine-mono-{version}-arm64.tar.xz'
MONO_DIR = 'drive_c/windows/mono/mono-2.0'
OK, HASH, CARD, INVALID, IO, CANCELLED = 0, 2, 3, 4, 5, 7

compiler = os.environ.get('CC', 'cc')
lzma_include = os.environ.get('WINE_NX_LZMA_INCLUDE')
lzma_lib = os.environ.get('WINE_NX_LZMA_LIB', '-llzma')


def pe(machine):
    image = bytearray(128)
    image[0:2] = b'MZ'
    image[0x3c] = 64
    image[64:68] = b'PE\0\0'
    image[68:70] = machine.to_bytes(2, 'little')
    return bytes(image)


LONG = 'System.Assembly.With.A.Name.Long.Enough.For.GNU.Long.Names'
LONG_FILE = f'lib/mono/gac/{LONG}/4.0.0.0__b77a5c561934e089/{LONG}.dll'
FILES = {
    'bin/libmono-2.0-x86.dll': pe(0x14c),
    'bin/libmono-2.0-x86_64.dll': pe(0x8664),
    'bin/libmono-2.0-arm64.dll': pe(0xaa64),
    'etc/mono/config': b'config',
    'etc/mono/4.5/machine.config': b'machine',
    'etc/mono/mconfig/config.xml': b'mconfig',
    'lib/mono/4.5/mscorlib.dll': b'corlib',
    'lib/mono/gac/System/4.0.0.0__key/System.dll': b'assembly',
    LONG_FILE: b'long',
    'lib/x86/MonoPosixHelper.dll': b'posix',
    'lib/x86_64/MonoPosixHelper.dll': b'x86_64 posix',
    'lib/arm64/MonoPosixHelper.dll': b'arm64 posix',
    'lib/x86/SDL3.dll': b'unused',
    'lib/mono/4.5/Facades/netstandard.dll': b'facade',
    'lib/mono/4.5/mcs.exe': b'compiler',
    'lib/mono/4.5/Microsoft.CodeAnalysis.dll': b'compiler support',
    'lib/mono/4.5-api/mscorlib.dll': b'reference assembly',
    'lib/mono/xbuild/tasks.dll': b'build tools',
    'lib/mono/gac/Microsoft.Build/4.0.0.0__key/Microsoft.Build.dll': b'build',
    'lib/mono/gac/Microsoft.Xna.Framework/4.0.0.0__key/Microsoft.Xna.Framework.dll': b'xna',
    'support/winemono-support.cab': b'support',
}
LINKS = {
    'lib/mono/4.5/System.dll': '../gac/System/4.0.0.0__key/System.dll',
    f'lib/mono/4.5/{LONG}.dll': f'../gac/{LONG}/4.0.0.0__b77a5c561934e089/{LONG}.dll',
    'lib/mono/4.5/mscorlib.dll.alias': 'mscorlib.dll',
}
EXPECTED = {
    'bin/libmono-2.0-x86.dll': FILES['bin/libmono-2.0-x86.dll'],
    'bin/libmono-2.0-x86_64.dll': FILES['bin/libmono-2.0-x86_64.dll'],
    'etc/mono/config': b'config', 'etc/mono/4.5/machine.config': b'machine',
    'lib/mono/4.5/mscorlib.dll': b'corlib',
    'lib/mono/gac/System/4.0.0.0__key/System.dll': b'assembly',
    'lib/mono/4.5/System.dll': b'assembly',
    LONG_FILE: b'long', f'lib/mono/4.5/{LONG}.dll': b'long',
    'lib/mono/4.5/Facades/netstandard.dll': b'facade',
    'lib/x86/MonoPosixHelper.dll': b'posix',
    'lib/x86_64/MonoPosixHelper.dll': b'x86_64 posix',
}


def make_archive(path, files=None, links=None, extra=None, omit=(), hardlink=False, corrupt=False):
    files = dict(FILES if files is None else files)
    files.update(extra or {})
    for name in omit:
        del files[name]
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode='w', format=tarfile.GNU_FORMAT) as archive:
        for name in (ROOT, ROOT + '/bin'):
            info = tarfile.TarInfo(name)
            info.type = tarfile.DIRTYPE
            archive.addfile(info)
        for name, data in files.items():
            info = tarfile.TarInfo(ROOT + '/' + name)
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))
        for name, target in (LINKS if links is None else links).items():
            info = tarfile.TarInfo(ROOT + '/' + name)
            info.type = tarfile.SYMTYPE
            info.linkname = target
            archive.addfile(info)
        if hardlink:
            info = tarfile.TarInfo(ROOT + '/lib/mono/4.5/Hard.dll')
            info.type = tarfile.LNKTYPE
            info.linkname = ROOT + '/lib/mono/4.5/mscorlib.dll'
            archive.addfile(info)
    data = bytearray(buffer.getvalue())
    if corrupt:
        data[600] ^= 0x20  # in the name of the second header: its checksum no longer holds
    import lzma
    path.write_bytes(lzma.compress(bytes(data), format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64))
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build(source, output, strict=True):
    # A mutant may leave a helper unused: only the code as it is has to build clean.
    command = [compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror' if strict else '-Wno-error', '-O1', '-g',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-I', str(source), '-I', str(horizon_wine / 'tests/wine-mono-shims')]
    if lzma_include:
        command += ['-I', lzma_include]
    command += [str(horizon_wine / 'tests/wine_mono_install.c'), '-o', str(output), '-lcurl', lzma_lib]
    subprocess.run(command, check=True, capture_output=not strict)


def run(binary, *arguments, env=None):
    result = subprocess.run([str(binary), *map(str, arguments)], capture_output=True, text=True,
                            env={**os.environ, **(env or {})})
    if result.returncode:
        raise AssertionError(f'{arguments[0]} exited {result.returncode}: {result.stdout}{result.stderr}')
    fields = dict(item.split('=', 1) for item in result.stdout.split())
    return int(fields['result']), int(fields['installed']), fields.get('version', ''), result.stderr


def tree(path):
    return {p.relative_to(path).as_posix(): p.read_bytes() for p in path.rglob('*') if p.is_file()}


def expect(condition, message):
    if not condition:
        raise AssertionError(message)


def suite(binary, tmp):
    """Every case, on fresh folders; raises on the first that fails."""
    archives = tmp / 'archives'
    archives.mkdir()
    card = tmp / 'card'
    mono = card / MONO_DIR
    (tmp / 'unit').mkdir(exist_ok=True)
    run_unit = subprocess.run([str(binary), 'unit', str(tmp / 'unit')], capture_output=True, text=True)
    expect(run_unit.returncode == 0, f'unit checks: {run_unit.stdout}{run_unit.stderr}')

    good = archives / 'good.tar.xz'
    good_sha = make_archive(good)
    result, installed, got_version, log = run(binary, 'archive', card, good, good_sha)
    expect((result, installed, got_version) == (OK, 1, version), f'good archive: {result} {installed} {got_version}\n{log}')
    files = tree(mono)
    marker = files.pop('autorun-wine-mono.txt')
    expect(files == EXPECTED, f'kept files differ: {sorted(set(files) ^ set(EXPECTED))}')
    expect(f'version={version}\nsha256={good_sha}\n'.encode() in marker, marker)
    expect(not (card / 'drive_c/windows/mono/mono-2.0.new').exists(), 'the unpacked folder was left beside')

    # Installed again over a runtime with a file of its own: replaced whole.
    (mono / 'stray.dll').write_bytes(b'old')
    result, installed, _, log = run(binary, 'archive', card, good, good_sha)
    expect((result, installed) == (OK, 1) and not (mono / 'stray.dll').exists(), f'reinstall: {result}\n{log}')
    expect(sorted(p.name for p in mono.parent.iterdir()) == ['mono-2.0'], f'left in mono: {list(mono.parent.iterdir())}')
    (mono / 'stray.dll').write_bytes(b'old')

    def refused(name, expected, archive_args=None, sha=None, env=None, path=None):
        path = path or archives / f'{name}.tar.xz'
        if archive_args is not None:
            digest = make_archive(path, **archive_args)
        else:
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
        result, installed, _, log = run(binary, 'archive', card, path, sha or digest, env=env)
        expect(result == expected, f'{name}: result {result}, expected {expected}\n{log}')
        expect(installed == 1 and (mono / 'stray.dll').read_bytes() == b'old',
               f'{name}: the runtime on the card was not left as it was')
        expect(not (mono.parent / 'mono-2.0.new').exists() and not (mono.parent / 'mono-2.0.old').exists(),
               f'{name}: a folder was left beside the runtime')

    refused('hash', HASH, {}, sha='0' * 64)
    refused('outside-link', INVALID, {'links': {**LINKS, 'lib/mono/4.5/System.dll': '../../../../outside.dll'}})
    refused('cyclic-link', INVALID, {'links': {**LINKS, 'lib/mono/4.5/System.dll': 'System.dll'}})
    refused('missing-link', INVALID, {'links': {**LINKS, 'lib/mono/4.5/System.dll': 'missing.dll'}})
    refused('unkept-link', INVALID, {'links': {**LINKS, 'lib/mono/4.5/Api.dll': '../4.5-api/mscorlib.dll'}})
    refused('outside-path', INVALID, {'extra': {'lib/mono/4.5/../../../../outside.dll': b'bad'}})
    refused('case-duplicate', INVALID, {'extra': {'lib/mono/4.5/MSCorLib.dll': b'duplicate'}})
    refused('no-corlib', INVALID, {'omit': ['lib/mono/4.5/mscorlib.dll']})
    refused('no-x86-64', INVALID, {'omit': ['bin/libmono-2.0-x86_64.dll']})
    refused('wrong-machine', INVALID, {'extra': {'bin/libmono-2.0-x86_64.dll': pe(0x14c)}})
    refused('hard-link', INVALID, {'hardlink': True})
    refused('bad-header', INVALID, {'corrupt': True})
    truncated = archives / 'truncated.tar.xz'
    truncated.write_bytes(good.read_bytes()[:len(good.read_bytes()) // 2])
    refused('truncated', INVALID, path=truncated)
    refused('cancel', CANCELLED, {}, env={'WINE_MONO_CANCEL_AFTER': '3'})

    # Copied to the card by hand: installed from there and kept.
    fresh = tmp / 'fresh'
    copied = fresh / 'drive_c/windows/mono' / ARCHIVE_NAME
    copied.parent.mkdir(parents=True)
    shutil.copyfile(good, copied)
    result, installed, _, log = run(binary, 'card', fresh, good_sha)
    expect((result, installed) == (OK, 1) and copied.is_file(), f'card archive: {result}\n{log}')
    expect(tree(fresh / MONO_DIR).keys() - {'autorun-wine-mono.txt'} == EXPECTED.keys(), 'card archive files')
    result, installed, _, log = run(binary, 'card', fresh, '0' * 64)
    expect(result == CARD and installed == 1, f'card archive with another hash: {result}\n{log}')


with tempfile.TemporaryDirectory(prefix='wine-mono-') as temporary:
    tmp = Path(temporary)
    binary = tmp / 'wine_mono_install'
    build(source_dir, binary)
    work = tmp / 'run'
    work.mkdir()
    suite(binary, work)
    print('Wine Mono install: kept files, links, long names, replacement and every refusal passed')

    if real := os.environ.get('WINE_MONO_ARCHIVE'):
        real = Path(real)
        card = tmp / 'real-card'
        result, installed, got_version, log = run(binary, 'archive', card, real, define('WINE_MONO_SHA256'))
        assert (result, installed, got_version) == (OK, 1, version), log
        installed_files = tree(card / MONO_DIR)
        installed_files.pop('autorun-wine-mono.txt')
        staged = tmp / 'staged'
        payload.stage_wine_mono(real, staged)
        staged_files = tree(staged)
        assert installed_files.keys() == staged_files.keys(), sorted(installed_files.keys() ^ staged_files.keys())
        differ = [name for name in staged_files if staged_files[name] != installed_files[name]]
        assert not differ, differ
        print(f'{real.name}: {len(installed_files)} files, '
              f'{sum(map(len, installed_files.values())) / 1048576:.1f} MiB, the same as tools/wine_mono_payload.py')
        print(log.strip().splitlines()[-1])

    mutants = [
        ('if (strcmp( hex, mono_sha256 ))', 'if (0)', 'an archive with another hash'),
        ('if (!strncmp( p, "..", 2 ) && (!p[2] || p[2] == \'/\')) return 0;', '', 'a way out of the folder'),
        ('if (PART( 2, "4.5" ) && n > 4 && !PART( 3, "Facades" )) return 0;', '', 'every 4.5 subfolder'),
        ('if (!strncmp( name, excluded_assemblies[i], strlen( excluded_assemblies[i] ) )) return 0;', '',
         'the compilers and frameworks'),
        ('if ((result = copy_file( u, entry->path, link->path )) != WINE_MONO_OK) return result;', '',
         'links without their copies'),
        ('if (!entry || !entry->kept) return fail( u, WINE_MONO_INVALID, "Invalid Wine Mono link"',
         'if (!entry) return fail( u, WINE_MONO_INVALID, "Invalid Wine Mono link"', 'a link to a file not kept'),
        ('!strcasecmp( u->entries[i].path, path )', '!strcmp( u->entries[i].path, path )',
         'names the card cannot tell apart'),
        ('if (!runtime_complete( u->dest ))', 'if (0)', 'runtimes of another machine'),
        ('if (result != WINE_MONO_OK) remove_tree( fresh );', '', 'a refused archive left unpacked'),
        ("if (type == 'L' || type == 'K')", "if (type == 'K')", 'GNU long names'),
        ('return result == WINE_MONO_HASH ? WINE_MONO_CARD_ARCHIVE : result;', 'return result;',
         'a copied archive that is not the release'),
        ('strstr( line, ":err:mscoree:" ) && ', '', 'any line saying it'),
        ('if (u->progress && u->progress( u->opaque, WINE_MONO_UNPACK, u->reader->consumed, u->reader->total ))\n'
         '            return WINE_MONO_CANCELLED;', '', 'no way to stop'),
        ('else if (rename( fresh, final ))', 'else if (remove_tree( final ), 0)', 'the new runtime not in place'),
    ]
    for i, (old, new, what) in enumerate(mutants):
        assert code.count(old) == 1, old
        folder = tmp / f'mutant{i}'
        folder.mkdir()
        (folder / 'wine_mono.c').write_text(code.replace(old, new))
        shutil.copyfile(source_dir / 'wine_mono.h', folder / 'wine_mono.h')
        mutant = folder / 'wine_mono_install'
        build(folder, mutant, strict=False)
        try:
            work = folder / 'run'
            work.mkdir()
            suite(mutant, work)
        except AssertionError:
            print(f'mutant caught: {what}')
            continue
        sys.exit(f'FAIL: mutant "{what}" passed the test')
print('PASS: Wine Mono install')
