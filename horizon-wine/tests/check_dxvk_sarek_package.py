#!/usr/bin/env python3
"""Our DXVK Sarek builds (tools/build-dxvk-sarek.sh) reach the card as versions
of their own, <release>-autorun, beside the releases the launcher downloads,
and verify-package.py refuses anything else in those folders."""
import ast
from pathlib import Path
import re
import shutil
import struct
import tempfile


root = Path(__file__).resolve().parents[2]
tools = root / 'horizon-wine/tools'


def function(path, name, namespace):
    tree = ast.parse(path.read_text(), filename=str(path))
    node = next(node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name == name)
    module = ast.Module(body=[node], type_ignores=[])
    ast.fix_missing_locations(module)
    exec(compile(module, str(path), 'exec'), namespace)
    return namespace[name]


stage_own_dxvk = function(tools / 'package-autorun.py', 'stage_own_dxvk', {'shutil': shutil})
check_own_dxvk = function(tools / 'verify-package.py', 'check_own_dxvk', {'re': re})
build_tool = (tools / 'build-dxvk-sarek.sh').read_text()
assert 'sdk@sha256:' in build_tool, 'the SDK image is not pinned by digest'
assert re.search(r"^(versions=')?1\.14\.1 [0-9a-f]{40}$", build_tool, re.M), 'Sarek 1.14.1 is not pinned to a commit'
assert 'tools/build-dxvk-sarek.sh' in (root / 'build.sh').read_text(), 'build.sh does not build DXVK Sarek'


def pe(machine, text=b''):
    image = bytearray(256)
    image[:2] = b'MZ'
    struct.pack_into('<I', image, 0x3c, 128)
    image[128:132] = b'PE\0\0'
    struct.pack_into('<H', image, 132, machine)
    return bytes(image) + text


def rejects(stage, dlls, why):
    try:
        check_own_dxvk(stage, dlls)
    except AssertionError as error:
        assert why in str(error), error
    else:
        raise AssertionError(f'accepted a package with {why}')


with tempfile.TemporaryDirectory(prefix='autorun-dxvk-sarek-') as temp:
    temp = Path(temp)
    builds, dlls = temp / 'build-dxvk-sarek', temp / 'dlls'
    dlls.mkdir()
    own = builds / '1.14.1-autorun'
    for arch, machine in (('x32', 0x14c), ('x64', 0x8664)):
        (own / arch).mkdir(parents=True)
        for name in ('d3d8.dll', 'd3d9.dll', 'd3d10core.dll', 'd3d11.dll', 'dxgi.dll'):
            (own / arch / name).write_bytes(pe(machine, b'DXVK-Sarek v1.14.1\0'))
    (own / 'DXVK-Sarek-zlib.txt').write_text('zlib\n')
    (own / 'build-info.txt').write_text('version 1.14.1-autorun\nsource https://example/dxvk-sarek.git v1.14.1\n'
                                        'commit 0123456789abcdef\nimage sdk@sha256:00\n')
    # A version still being built has no build-info.txt yet: not staged.
    (builds / '1.13.0-autorun.new/x64').mkdir(parents=True)

    def staged():
        stage = temp / 'stage'
        shutil.rmtree(stage, ignore_errors=True)
        (stage / 'licenses').mkdir(parents=True)
        assert stage_own_dxvk(builds, stage, stage / 'licenses') == ['1.14.1-autorun']
        return stage

    stage = staged()
    for folder in ('dxvk-sarek', 'dxvk-sarek64'):
        version = stage / 'drive_c' / folder / 'versions/1.14.1-autorun'
        assert sorted(p.name for p in version.iterdir()) == \
            ['d3d10core.dll', 'd3d11.dll', 'd3d8.dll', 'd3d9.dll', 'dxgi.dll', 'release.ini']
        assert (version / 'release.ini').read_text().splitlines() == \
            ['version=1.14.1-autorun', 'source=https://example/dxvk-sarek.git v1.14.1',
             'commit=0123456789abcdef', 'image=sdk@sha256:00']
    assert not (stage / 'drive_c/dxvk-sarek/versions/1.13.0-autorun.new').exists()
    check_own_dxvk(stage, dlls)

    # A release under its own number would stand in for the one the launcher downloads.
    shutil.copytree(stage / 'drive_c/dxvk-sarek64/versions/1.14.1-autorun', stage / 'drive_c/dxvk-sarek64/versions/1.14.1')
    rejects(stage, dlls, 'is not one of our builds')
    stage = staged()
    (stage / 'drive_c/dxvk-sarek64/d3d9.dll').write_bytes(pe(0x8664))
    rejects(stage, dlls, 'holds more than versions/')
    stage = staged()
    (stage / 'drive_c/dxvk-sarek/versions/1.14.1-autorun/d3d11.dll').write_bytes(pe(0x8664))
    rejects(stage, dlls, 'is not for machine')
    stage = staged()
    (stage / 'drive_c/dxvk-sarek64/versions/1.14.1-autorun/d3d9.dll').write_bytes(pe(0x8664, b'DXVK-Sarek v1.13.0\0'))
    rejects(stage, dlls, 'is not of release')
    stage = staged()
    (stage / 'drive_c/dxvk-sarek64/versions/1.14.1-autorun/dxgi.dll').unlink()
    rejects(stage, dlls, 'lacks d3d9.dll or dxgi.dll')
    stage = staged()
    (stage / 'licenses/DXVK-Sarek-zlib.txt').unlink()
    rejects(stage, dlls, "license is not in licenses/")
    stage = staged()
    (dlls / 'drive_c/dxvk-sarek').mkdir(parents=True)
    rejects(stage, dlls, 'the DLL repository has')

print('PASS: our DXVK Sarek builds are staged as <release>-autorun versions and checked')
