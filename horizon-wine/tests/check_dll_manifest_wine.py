#!/usr/bin/env python3
"""The DLL repository's manifest is taken only for the Wine this runtime is
built from (source/horizon_dlls.c, horizon_dlls_fetch_manifest;
HORIZON_DLLS_WINE in horizon_dlls.h).

The launcher reads the manifest from the repository's main branch. Only 28 of
its 1611 files (at 67e2303d) require anything of the runtime, so a repository
moved to another Wine would otherwise bring the rest to this runtime. Its
source.wine must be HORIZON_DLLS_WINE, which must be this tree's VERSION.

horizon_dlls.c is built with a transport that serves a manifest from memory:
11.18 is taken, 12.0, 11.18.1, 11 and none at all are refused with
HORIZON_DLLS_WINE_MISMATCH (and an arm64 flavor still with
HORIZON_DLLS_FLAVOR_MISMATCH), which says what to do. Then each mutant of the
check must fail."""
from pathlib import Path
import ctypes.util
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source_dir = root / 'horizon-wine/source'
header = (source_dir / 'horizon_dlls.h').read_text()
dlls_c = (source_dir / 'horizon_dlls.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

wine = re.search(r'#define HORIZON_DLLS_WINE\s+"([^"]+)"', header).group(1)
version = re.fullmatch(r'Wine version (\S+)\s*', (root / 'VERSION').read_text()).group(1)
assert wine == version, f'HORIZON_DLLS_WINE is {wine}, VERSION says {version}: a rebase onto another Wine moves both'

test = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "horizon_dlls.h"

static const char *served;

static enum horizon_dlls_result fetch( void *opaque, const char *url, horizon_dlls_sink sink, void *context,
                                       horizon_dlls_progress progress, void *progress_opaque )
{
    assert( !strcmp( url, HORIZON_DLLS_MANIFEST_URL ) );
    return sink( context, served, strlen( served ) ) ? HORIZON_DLLS_OK : HORIZON_DLLS_IO;
}

static enum horizon_dlls_result take( const char *text )
{
    struct horizon_dlls_transport transport = { fetch, NULL, NULL, NULL };
    struct horizon_dll_manifest m;
    enum horizon_dlls_result result;

    served = text;
    result = horizon_dlls_fetch_manifest( &transport, HORIZON_DLLS_MANIFEST_URL, NULL, 0, &m, NULL, NULL );
    if (result == HORIZON_DLLS_OK)
    {
        assert( !strcmp( m.wine, HORIZON_DLLS_WINE ) && m.count == 1 );
        horizon_dlls_free( &m );
    }
    return result;
}

#define FILES "\"files\":[{\"name\":\"x.dll\",\"path\":\"drive_c/windows/system32\",\"size\":1,\"sha256\":\"" \
    "0000000000000000000000000000000000000000000000000000000000000000\",\"url\":\"" HORIZON_DLLS_RAW \
    "main/switch/wine/drive_c/windows/system32/x.dll\"}]"
#define WITH(flavor, source) "{\"schema\":2,\"flavor\":\"" flavor "\"," source FILES "}"

int main(void)
{
    assert( take( WITH( "arm64x", "\"source\":{\"commit\":\"0f568da0\",\"wine\":\"" HORIZON_DLLS_WINE "\"}," ) )
            == HORIZON_DLLS_OK );
    assert( take( WITH( "arm64x", "\"source\":{\"commit\":\"0f568da0\",\"wine\":\"12.0\"}," ) )
            == HORIZON_DLLS_WINE_MISMATCH );
    assert( take( WITH( "arm64x", "\"source\":{\"wine\":\"" HORIZON_DLLS_WINE ".1\"}," ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take( WITH( "arm64x", "\"source\":{\"wine\":\"11\"}," ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take( WITH( "arm64x", "\"source\":{\"commit\":\"0f568da0\"}," ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take( WITH( "arm64x", "" ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take( WITH( "arm64", "\"source\":{\"wine\":\"" HORIZON_DLLS_WINE "\"}," ) ) == HORIZON_DLLS_FLAVOR_MISMATCH );
    assert( strstr( horizon_dlls_error( HORIZON_DLLS_WINE_MISMATCH ), "(" HORIZON_DLLS_WINE ")" ) );
    assert( strstr( horizon_dlls_error( HORIZON_DLLS_WINE_MISMATCH ), "keeps the DLLs it has" ) );
    puts( "DLL manifest: taken for Wine " HORIZON_DLLS_WINE " only; another, or none, is refused and the card kept" );
    return 0;
}
'''

check = '''        else if (result == HORIZON_DLLS_OK && strcmp( out->wine, HORIZON_DLLS_WINE ))
        {
            horizon_dlls_free( out );
            result = HORIZON_DLLS_WINE_MISMATCH;
        }
'''
assert dlls_c.count(check) == 1
mutants = {
    'no Wine check (as before)': dlls_c.replace(check, ''),
    'only the start of the version compared':
        dlls_c.replace('strcmp( out->wine, HORIZON_DLLS_WINE ))', 'strncmp( out->wine, HORIZON_DLLS_WINE, 5 ))'),
    'a manifest without a Wine taken':
        dlls_c.replace('strcmp( out->wine, HORIZON_DLLS_WINE ))', 'out->wine[0] && strcmp( out->wine, HORIZON_DLLS_WINE ))'),
    'refused as another flavor':
        dlls_c.replace('result = HORIZON_DLLS_WINE_MISMATCH;', 'result = HORIZON_DLLS_FLAVOR_MISMATCH;'),
}


# Without OpenSSL's headers, what horizon_dlls.c needs of them is declared here and
# libcrypto itself linked, as check_launcher_dlls.py does.
libs = ['-lzstd', '-lz', '-lpthread']
probe = subprocess.run([cc, '-x', 'c', '-fsyntax-only', '-'], input='#include <openssl/sha.h>\n',
                       capture_output=True, text=True)
crypto = ctypes.util.find_library('crypto')
libs.append('-lcrypto' if probe.returncode == 0 or not crypto else f'-l:{crypto}')


def run(work, name, body):
    tree = work / name
    tree.mkdir()
    (tree / 'openssl').mkdir()
    (tree / 'openssl/sha.h').write_text(
        '#include <stddef.h>\n'
        'typedef struct SHA256state_st { unsigned int h[8], Nl, Nh, data[16], num, md_len; } SHA256_CTX;\n'
        'int SHA256_Init( SHA256_CTX *c );\n'
        'int SHA256_Update( SHA256_CTX *c, const void *data, size_t len );\n'
        'int SHA256_Final( unsigned char *md, SHA256_CTX *c );\n')
    (tree / 'horizon_dlls.c').write_text(body)
    (tree / 'test.c').write_text(test)
    exe = tree / 'test'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-deprecated-declarations',
                            '-Wno-unused-parameter', '-O1', '-g', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', '-I', str(source_dir),
                            *([] if probe.returncode == 0 else ['-I', str(tree)]), str(tree / 'test.c'),
                            str(tree / 'horizon_dlls.c'), *libs, '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(exe)], capture_output=True, text=True,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


work = Path(tempfile.mkdtemp(prefix='dll-manifest-wine-', dir=os.environ.get('TMPDIR')))
try:
    good = run(work, 'good', dlls_c)
    if good.returncode:
        sys.exit(f'FAIL DLL manifest Wine:\n{good.stdout}{good.stderr}')
    print(good.stdout.strip())
    missed = []
    for i, (what, body) in enumerate(mutants.items()):
        assert body != dlls_c, what
        result = run(work, f'mutant{i}', body)
        print(('caught: ' if result.returncode else 'MISSED: ') + what)
        if not result.returncode:
            missed.append(what)
    if missed:
        sys.exit(f'FAIL DLL manifest Wine: mutants missed: {", ".join(missed)}')
    print(f'mutants caught: {len(mutants)} of {len(mutants)}')
    print('PASS DLL manifest Wine')
finally:
    shutil.rmtree(work, ignore_errors=True)
