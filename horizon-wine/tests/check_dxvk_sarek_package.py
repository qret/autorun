#!/usr/bin/env python3
"""Our patched DXVK (tools/build-dxvk.sh) reaches the card as a version of
its own, <release>-autorun, beside the releases the launcher downloads, and
verify-package.py refuses anything else in those folders, a build that logs
the release's version or lacks the options of the patches. The earlier variant
with Carafe's patches, 3.1.1-carafe-autorun, is gone:
build-dxvk.sh neither builds it nor leaves an old build of it where
package-autorun.py stages, and verify-package.py refuses it. Our DXVK Sarek
builds (tools/build-dxvk-sarek.sh) are its releases' DLLs without a change
of ours: now build.sh does not build them, package-autorun.py does not
stage them, and verify-package.py refuses a package with Sarek in it."""
import ast
from pathlib import Path
import re
import shutil
import struct
import subprocess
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
check_own_dxvk, _, check_no_sarek, _ = definitions(
    tools / 'verify-package.py', ['check_own_dxvk', 'OWN_DXVK', 'check_no_sarek', 'SAREK_FOLDERS'], {'re': re})
build_tool = (tools / 'build-dxvk-sarek.sh').read_text()
assert 'sdk@sha256:' in build_tool, 'the SDK image is not pinned by digest'
assert re.search(r"^(versions=')?1\.14\.1 [0-9a-f]{40}$", build_tool, re.M), 'Sarek 1.14.1 is not pinned to a commit'
assert not re.search(r'^\s*sh .*build-dxvk-sarek\.sh', (root / 'build.sh').read_text(), re.M), \
    'build.sh builds DXVK Sarek, which the package no longer brings'
package = (tools / 'package-autorun.py').read_text()
assert "toolchains/build-dxvk-sarek'" not in package and 'DXVK-Sarek-zlib.txt' not in package, \
    'package-autorun.py stages DXVK Sarek'
assert 'The archive holds no Windows modules' not in package, 'the old description of the archive is back'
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
            assert stage_own_dxvk(builds, stage, stage / 'licenses', k['folders'], k['license']) == [label]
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



# The variant with Carafe's patches (3.1.1-carafe-autorun) made DmC slower
# and is gone: not built, its patches not here, an old build of it moved out
# of what package-autorun.py stages, and refused in a package.
build_dxvk = (tools / 'build-dxvk.sh').read_text()
assert 'carafe' not in re.search(r"^versions='[^']*'$", build_dxvk, re.M).group(0), 'a Carafe DXVK is built again'
assert not (root / 'horizon-wine/patches/dxvk-3.1.1-carafe').exists(), "Carafe's DXVK patches are back"
begin = build_dxvk.index('for old in "$out"/*-autorun; do\n')
retire = build_dxvk[begin:build_dxvk.index('\ndone\n', begin) + 6]


def retired(script, versions):
    with tempfile.TemporaryDirectory(prefix='autorun-retire-') as temp:
        out = Path(temp) / 'build-dxvk'
        for name in ('3.1.1-autorun', '3.1.1-carafe-autorun', '3.1.0-autorun.new'):
            (out / name / 'x32').mkdir(parents=True)
            (out / name / 'build-info.txt').write_text(f'version {name}\n')
        (Path(temp) / 'build-dxvk.retired/3.1.1-carafe-autorun').mkdir(parents=True)
        subprocess.run(['sh', '-euc', f"out='{out}'\nversions='{versions}'\n{script}"], check=True,
                       capture_output=True, text=True)
        kept = sorted(p.name for p in out.iterdir())
        aside = sorted(p.name for p in (Path(temp) / 'build-dxvk.retired').iterdir())
        return kept, aside


kept, aside = retired(retire, '3.1.1 b1a1c99ab52b687cf950d62c88bc2fa316b41663')
assert kept == ['3.1.0-autorun.new', '3.1.1-autorun'], kept
# The earlier copy put aside stays; the new one goes beside it.
assert len(aside) == 2 and aside[0] == '3.1.1-carafe-autorun' and aside[1].startswith('3.1.1-carafe-autorun.'), aside
for what, script in (('a build not listed is kept', retire.replace('    mv "$old" "$aside"\n', '    :\n')),
                     ('a listed build moved', retire.replace(' && continue\n', '\n')),
                     ('an earlier copy put aside overwritten', retire.replace(
                         '    [ ! -e "$aside" ] || aside="$aside.$(date +%Y%m%d%H%M%S)"\n',
                         '    rm -rf "$aside"\n'))):
    assert script != retire, what
    try:
        result = retired(script, '3.1.1 b1a1c99ab52b687cf950d62c88bc2fa316b41663')
    except subprocess.CalledProcessError:
        result = None
    assert result != (kept, aside), f'mutant survived: {what}'
    print(f'mutant fails as it should: {what}')
with tempfile.TemporaryDirectory(prefix='autorun-carafe-') as temp:
    temp = Path(temp)
    builds, dlls = temp / 'build-dxvk', temp / 'dlls'
    dlls.mkdir()
    for label in ('3.1.1-autorun', '3.1.1-carafe-autorun'):
        for arch, machine in (('x32', 0x14c), ('x64', 0x8664)):
            (builds / label / arch).mkdir(parents=True)
            for name in KINDS['dxvk']['names']:
                (builds / label / arch / name).write_bytes(pe(machine, f'v{label}\0'.encode() + (
                    KINDS['dxvk']['options'] if name == 'd3d11.dll' else b'')))
        (builds / label / 'DXVK-zlib.txt').write_text('zlib\n')
        (builds / label / 'build-info.txt').write_text(f'version {label}\nsource s\ncommit c\nimage i\n')
    stage = temp / 'stage'
    (stage / 'licenses').mkdir(parents=True)
    stage_own_dxvk(builds, stage, stage / 'licenses', ('dxvk', 'dxvk64'), 'DXVK-zlib.txt')
    rejects(stage, dlls, 'dxvk', 'drive_c/dxvk/versions/3.1.1-carafe-autorun is not one of our builds')
print("PASS: DXVK with Carafe's patches is neither built, left to stage nor accepted in the package")

# DXVK Sarek: a package with any of it, or its licence alone, is refused.
with tempfile.TemporaryDirectory(prefix='autorun-no-sarek-') as temp:
    stage = Path(temp)
    (stage / 'licenses').mkdir()
    check_no_sarek(stage)
    for folder in ('drive_c/dxvk-sarek/versions/1.14.1-autorun', 'drive_c/dxvk-sarek64/versions/1.13.0-autorun'):
        (stage / folder).mkdir(parents=True)
        try:
            check_no_sarek(stage)
        except AssertionError as error:
            assert 'DXVK Sarek is not in the package' in str(error), error
        else:
            raise AssertionError(f'accepted a package with {folder}')
        shutil.rmtree(stage / 'drive_c')
    (stage / 'licenses/DXVK-Sarek-zlib.txt').write_text('zlib\n')
    try:
        check_no_sarek(stage)
    except AssertionError as error:
        assert "Sarek's license without Sarek" in str(error), error
    else:
        raise AssertionError('accepted a package with the Sarek licence')
print('PASS: DXVK Sarek is neither built, staged nor accepted in the package')
