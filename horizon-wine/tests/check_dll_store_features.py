"""Every file of the DLL repository fits the runtime built from this checkout.

The repository's manifest (horizon-dlls/, the copy the build uses) names what
each file requires: unix-call tables and iface:<name>:<hash> fingerprints of
the headers the file was built against (tools/runtime_features.py). A header
changed here changes the fingerprint, the runtime reports another one, and the
card's updater neither fetches nor checks those files ("N need another
runtime"). A line was added to dlls/xinput1_3/nx_pad.h, and for some time no
card without an older copy had XInput. So a build fails here instead.

Shown red first: the same check on a tree whose nx_pad.h has one more line must
find the six xinput files. And the log line's names (horizon_dlls.c,
horizon_dlls_unsupported_names) are built and checked on their own.
"""
from pathlib import Path
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
manifest_path = root / 'horizon-dlls/switch/wine/horizon-dlls/manifest.json'
if not manifest_path.exists():
    sys.exit(f'no DLL repository manifest at {manifest_path}: the build stand has one (horizon-dlls/)')
manifest = json.loads(manifest_path.read_text())
flavor = re.search(r'#define HORIZON_DLLS_FLAVOR\s+"([^"]+)"',
                   (root / 'horizon-wine/source/horizon_dlls.h').read_text()).group(1)


def load_features(tree):
    spec = importlib.util.spec_from_file_location('runtime_features', root / 'horizon-wine/tools/runtime_features.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module.root = tree
    module.horizon_wine = tree / 'horizon-wine'
    return set(module.features())


def unfit(features):
    """The files the runtime would leave as "need another runtime", as horizon_dlls_plan does."""
    result = []
    for f in manifest['files']:
        requires = f.get('requires', {})
        missing = [r for r in requires.get('features', []) if r not in features]
        if requires.get('flavor', flavor) != flavor:
            missing.append('flavor ' + requires['flavor'])
        if missing:
            result.append(f"{f['path']}/{f['name']} ({missing[0]})")
    return result


work = Path(tempfile.mkdtemp(prefix='dll-store.', dir=os.environ.get('TMPDIR')))
try:
    # Red first: nx_pad.h with one more line, as before.
    spec = importlib.util.spec_from_file_location('runtime_features', root / 'horizon-wine/tools/runtime_features.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    tree = work / 'tree'
    for path in ['dlls/ntdll/unix/virtual.c', 'horizon-wine/runtime-interfaces.json'] + module.interface_sources():
        (tree / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(root / path, tree / path)
    pad = tree / 'dlls/xinput1_3/nx_pad.h'
    pad.write_bytes(pad.read_bytes() + b'#define NX_SOMETHING_NEW 1\n')
    red = unfit(load_features(tree))
    assert len([r for r in red if '/xinput1_' in r]) == 6, f'the check does not see a changed nx_pad.h: {red}'

    # The checkout itself.
    bad = unfit(load_features(root))
    if bad:
        print(f'{len(bad)} files of the DLL repository need another runtime than this checkout builds:', file=sys.stderr)
        for line in bad:
            print('  ' + line, file=sys.stderr)
        print('Put back the header the fingerprint is taken from (horizon-wine/runtime-interfaces.json), or have '
              'the repository rebuilt against it first.', file=sys.stderr)
        sys.exit(1)

    # The names in the log line.
    source = (root / 'horizon-wine/source/horizon_dlls.c').read_text()
    start = source.index('void horizon_dlls_unsupported_names(')
    end = source.index('\n}\n', start) + 3
    (work / 'names.c').write_text(r'''#include "horizon_dlls.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
const char *const horizon_dlls_folders[] = { "drive_c/windows/system32", "drive_c/windows/syswow64" };
''' + source[start:end] + r'''
static struct horizon_dll_file files[4];

int main( void )
{
    struct horizon_dll_manifest m = { .files = files, .count = 4 };
    char out[256], small[48];

    strcpy( files[0].name, "xinput1_4.dll" ); files[0].folder = 0; files[0].state = HORIZON_DLL_UNSUPPORTED;
    strcpy( files[0].missing, "iface:xinput1_4.dll:ab9576c46973" );
    strcpy( files[1].name, "d3d9.dll" ); files[1].folder = 1; files[1].state = HORIZON_DLL_CURRENT;
    strcpy( files[2].name, "xinput1_1.dll" ); files[2].folder = 1; files[2].state = HORIZON_DLL_UNSUPPORTED;
    strcpy( files[2].missing, "flavor arm64ec" );
    strcpy( files[3].name, "dsound.dll" ); files[3].folder = 1; files[3].state = HORIZON_DLL_NEW;
    horizon_dlls_unsupported_names( &m, out, sizeof(out) );
    printf( "%s\n", out );
    assert( !strcmp( out, "system32/xinput1_4.dll (iface:xinput1_4.dll:ab9576c46973), "
                          "syswow64/xinput1_1.dll (flavor arm64ec)" ) );
    horizon_dlls_unsupported_names( &m, small, sizeof(small) );
    printf( "%s\n", small );
    assert( !strcmp( small, "and 2 more" ) );
    m.count = 2;
    horizon_dlls_unsupported_names( &m, out, sizeof(out) );
    assert( !strcmp( out, "system32/xinput1_4.dll (iface:xinput1_4.dll:ab9576c46973)" ) );
    files[0].state = HORIZON_DLL_CURRENT;
    horizon_dlls_unsupported_names( &m, out, sizeof(out) );
    assert( !out[0] );
    return 0;
}
''')
    cc = os.environ.get('CC') or 'clang'
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', str(root / 'horizon-wine/source'), str(work / 'names.c'), '-o', str(work / 'names')],
                   check=True)
    subprocess.run([str(work / 'names')], check=True)
finally:
    shutil.rmtree(work, ignore_errors=True)

print(f'DLL repository fits the runtime: {len(manifest["files"])} files, 0 need another runtime '
      f'(a changed nx_pad.h shows 6); the log line names them')
