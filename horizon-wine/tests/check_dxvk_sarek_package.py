#!/usr/bin/env python3
"""Our DXVK Sarek builds (tools/build-dxvk-sarek.sh) and our patched DXVK
(tools/build-dxvk.sh) reach the card as versions of their own,
<release>-autorun, beside the releases the launcher downloads, and
verify-package.py refuses anything else in those folders: for the patched
DXVK also a build that logs the release's version or lacks the options of
the patches."""
import ast
from pathlib import Path
import re
import shutil
import struct
import tempfile


root = Path(__file__).resolve().parents[2]
tools = root / 'horizon-wine/tools'


def definitions(path, names, namespace):
    tree = ast.parse(path.read_text(), filename=str(path))
    nodes = [node for node in tree.body
             if (isinstance(node, ast.FunctionDef) and node.name in names) or
             (isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id in names for t in node.targets))]
    module = ast.Module(body=nodes, type_ignores=[])
    ast.fix_missing_locations(module)
    exec(compile(module, str(path), 'exec'), namespace)
    return [namespace[name] for name in names]


stage_own_dxvk, = definitions(tools / 'package-autorun.py', ['stage_own_dxvk'], {'shutil': shutil})
check_own_dxvk, _ = definitions(tools / 'verify-package.py', ['check_own_dxvk', 'OWN_DXVK'], {'re': re})
build_tool = (tools / 'build-dxvk-sarek.sh').read_text()
assert 'sdk@sha256:' in build_tool, 'the SDK image is not pinned by digest'
assert re.search(r"^(versions=')?1\.14\.1 [0-9a-f]{40}$", build_tool, re.M), 'Sarek 1.14.1 is not pinned to a commit'
assert 'tools/build-dxvk-sarek.sh' in (root / 'build.sh').read_text(), 'build.sh does not build DXVK Sarek'
build_tool = (tools / 'build-dxvk.sh').read_text()
assert 'sdk@sha256:' in build_tool, 'the SDK image is not pinned by digest'
assert re.search(r"^(versions=')?3\.1\.1 [0-9a-f]{40}'?$", build_tool, re.M), 'DXVK 3.1.1 is not pinned to a commit'
assert 'tools/build-dxvk.sh' in (root / 'build.sh').read_text(), 'build.sh does not build our DXVK'
assert sorted((root / 'horizon-wine/patches/dxvk-3.1.1').glob('*.patch')), 'DXVK 3.1.1 has no patches'
assert 'echo "$patch_lines"' in build_tool and '[ "$described" = "v$label" ]' in build_tool, \
    'the build does not record its patches or check the version it logs'
# A change to the script is a new build: its hash is recorded and compared.
assert 'echo "script $script"' in build_tool and 'grep -qx "script $script" "$info"' in build_tool and \
    'script="$(sha256sum < "$horizon_wine/tools/build-dxvk.sh"' in build_tool, \
    'the build does not record the script that made it or rebuilds without it'


def pe(machine, text=b''):
    image = bytearray(256)
    image[:2] = b'MZ'
    struct.pack_into('<I', image, 0x3c, 128)
    image[128:132] = b'PE\0\0'
    struct.pack_into('<H', image, 132, machine)
    return bytes(image) + text


def rejects(stage, dlls, kind, why):
    try:
        check_own_dxvk(stage, dlls, kind)
    except AssertionError as error:
        assert why in str(error), error
    else:
        raise AssertionError(f'accepted a {kind} package with {why}')


KINDS = {
    'sarek': dict(builds='build-dxvk-sarek', version='1.14.1', older='1.13.0', folders=('dxvk-sarek', 'dxvk-sarek64'),
                  license='DXVK-Sarek-zlib.txt', logged=b'DXVK-Sarek v1.14.1\0', options=b'',
                  names=('d3d8.dll', 'd3d9.dll', 'd3d10core.dll', 'd3d11.dll', 'dxgi.dll')),
    'dxvk': dict(builds='build-dxvk', version='3.1.1', older='3.1.0', folders=('dxvk', 'dxvk64'),
                 license='DXVK-zlib.txt', logged=b'v3.1.1-autorun\0',
                 options=b'd3d11.downscaleTextures\0d3d11.downscaleLevels\0dxvk.maxChunkSize\0',
                 names=('d3d8.dll', 'd3d9.dll', 'd3d10core.dll', 'd3d11.dll', 'dxgi.dll')),
}

for kind, k in KINDS.items():
    with tempfile.TemporaryDirectory(prefix=f'autorun-{kind}-') as temp:
        temp = Path(temp)
        builds, dlls = temp / k['builds'], temp / 'dlls'
        dlls.mkdir()
        label = f"{k['version']}-autorun"
        own = builds / label
        for arch, machine in (('x32', 0x14c), ('x64', 0x8664)):
            (own / arch).mkdir(parents=True)
            for name in k['names']:
                (own / arch / name).write_bytes(pe(machine, k['logged'] + (k['options'] if name == 'd3d11.dll' else b'')))
        (own / k['license']).write_text('zlib\n')
        (own / 'build-info.txt').write_text(f'version {label}\nsource https://example/{kind}.git v{k["version"]}\n'
                                            'commit 0123456789abcdef\nimage sdk@sha256:00\n')
        # A version still being built has no build-info.txt yet: not staged.
        (builds / f"{k['older']}-autorun.new/x64").mkdir(parents=True)

        def staged():
            stage = temp / 'stage'
            shutil.rmtree(stage, ignore_errors=True)
            (stage / 'licenses').mkdir(parents=True)
            assert stage_own_dxvk(builds, stage, stage / 'licenses',
                                  *(() if kind == 'sarek' else (k['folders'], k['license']))) == [label]
            return stage

        stage = staged()
        for folder in k['folders']:
            version = stage / 'drive_c' / folder / 'versions' / label
            assert sorted(p.name for p in version.iterdir()) == sorted([*k['names'], 'release.ini'])
            assert (version / 'release.ini').read_text().splitlines() == \
                [f'version={label}', f'source=https://example/{kind}.git v{k["version"]}',
                 'commit=0123456789abcdef', 'image=sdk@sha256:00']
        assert not (stage / 'drive_c' / k['folders'][0] / f"versions/{k['older']}-autorun.new").exists()
        assert (stage / 'licenses' / k['license']).is_file()
        check_own_dxvk(stage, dlls, kind)
        x32, x64 = (stage / 'drive_c' / f / 'versions' / label for f in k['folders'])

        # A release under its own number would stand in for the one the launcher downloads.
        shutil.copytree(x64, x64.parent / k['version'])
        rejects(stage, dlls, kind, 'is not one of our builds')
        stage = staged()
        (stage / 'drive_c' / k['folders'][1] / 'd3d9.dll').write_bytes(pe(0x8664))
        rejects(stage, dlls, kind, 'holds more than versions/')
        stage = staged()
        (x32 / 'd3d11.dll').write_bytes(pe(0x8664))
        rejects(stage, dlls, kind, 'is not for machine')
        stage = staged()
        (x64 / 'd3d9.dll').write_bytes(pe(0x8664, k['logged'].replace(k['version'].encode(), k['older'].encode())))
        rejects(stage, dlls, kind, 'is not of release')
        stage = staged()
        (x64 / 'dxgi.dll').unlink()
        rejects(stage, dlls, kind, 'lacks d3d9.dll or dxgi.dll')
        stage = staged()
        (stage / 'licenses' / k['license']).unlink()
        rejects(stage, dlls, kind, 'the license is not in licenses/')
        if kind == 'sarek':
            stage = staged()
            (dlls / 'drive_c/dxvk-sarek').mkdir(parents=True)
            rejects(stage, dlls, kind, 'the DLL repository has')
            shutil.rmtree(dlls / 'drive_c')
        else:
            # The DLL repository's bundled DXVK is in the same folders: only
            # a version of ours there too is refused.
            stage = staged()
            (dlls / 'drive_c/dxvk64').mkdir(parents=True)
            (dlls / 'drive_c/dxvk64/d3d11.dll').write_bytes(pe(0x8664))
            check_own_dxvk(stage, dlls, kind)
            (dlls / 'drive_c/dxvk64/versions' / label).mkdir(parents=True)
            rejects(stage, dlls, kind, 'the DLL repository has drive_c/dxvk64/versions/')
            shutil.rmtree(dlls / 'drive_c')
            # The release's version in the log is the release, not our build.
            stage = staged()
            (x64 / 'dxgi.dll').write_bytes(pe(0x8664, b'v3.1.1\0'))
            rejects(stage, dlls, kind, 'is not of release')
            # A build without the patches' options.
            for option in (b'd3d11.downscaleTextures', b'd3d11.downscaleLevels', b'dxvk.maxChunkSize'):
                stage = staged()
                (x32 / 'd3d11.dll').write_bytes(pe(0x14c, k['logged'] + k['options'].replace(option, b'other')))
                rejects(stage, dlls, kind, f'does not read {option.decode()}')
            stage = staged()
            (x64 / 'd3d11.dll').unlink()
            rejects(stage, dlls, kind, 'lacks d3d11.dll')
    print(f'PASS: our {kind} builds are staged as <release>-autorun versions and checked')
