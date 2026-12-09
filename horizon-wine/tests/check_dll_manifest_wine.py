#!/usr/bin/env python3
"""The launcher installs the Windows DLLs from one commit of the DLL
repository, the one this tree's horizon-dlls submodule is at, and only for the
Wine this runtime is built from (source/horizon_dlls.c,
horizon_dlls_fetch_manifest; HORIZON_DLLS_PIN and HORIZON_DLLS_WINE in
horizon_dlls.h).

The repository's main is the authors' to move: to other files, or to another
Wine. Only 28 of the 1611 files (at 67e2303d) require anything of the runtime,
so the rest of another Wine's would be taken. So the manifest is read at
HORIZON_DLLS_PIN, which must be the submodule's commit, on a first install and
on every check, and every file it names at main is fetched from that commit
too, its compressed copy as well. Its source.wine must still be
HORIZON_DLLS_WINE, which must be this tree's VERSION: a second line, should the
pin be moved to a commit of another Wine.

horizon_dlls.c is built with a transport that serves the pinned commit from
memory and fails any other URL: the manifest is asked at the pin; its URLs at
main, at the pin already, or at another commit all end up at the pin; a card is
installed from it, and a card with the same files recorded from main downloads
nothing again. 11.18 is taken, 12.0, 11.18.1, 11 and none at all are refused
with HORIZON_DLLS_WINE_MISMATCH (an arm64 flavor with
HORIZON_DLLS_FLAVOR_MISMATCH). The launcher must read HORIZON_DLLS_MANIFEST_URL
(launcher_dlls.c, worker). Then each mutant must fail."""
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
launcher = (source_dir / 'launcher_dlls.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

wine = re.search(r'#define HORIZON_DLLS_WINE\s+"([^"]+)"', header).group(1)
version = re.fullmatch(r'Wine version (\S+)\s*', (root / 'VERSION').read_text()).group(1)
assert wine == version, f'HORIZON_DLLS_WINE is {wine}, VERSION says {version}: a rebase onto another Wine moves both'

pin = re.search(r'#define HORIZON_DLLS_PIN\s+"([0-9a-f]{40})"', header).group(1)
tree = subprocess.run(['git', '-C', str(root), 'ls-tree', 'HEAD', 'horizon-dlls'], capture_output=True, text=True)
if tree.returncode == 0 and tree.stdout.strip():
    at = tree.stdout.split()[2]
    assert at == pin, f'HORIZON_DLLS_PIN is {pin}, the horizon-dlls submodule is at {at}: move it with the submodule'
    print(f"HORIZON_DLLS_PIN is the horizon-dlls submodule's commit, {pin[:8]}")
else:
    print('HORIZON_DLLS_PIN not compared with the submodule: git cannot read this tree here')


def launcher_reads_the_pin(text):
    return ('horizon_dlls_fetch_manifest( &transports[0], HORIZON_DLLS_MANIFEST_URL,' in text and
            '"main/' not in text and 'HORIZON_DLLS_RAW' not in text)


assert launcher_reads_the_pin(launcher), 'the launcher must read HORIZON_DLLS_MANIFEST_URL, the pinned manifest'

test = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_dlls.h"

#define X_PATH "switch/wine/drive_c/windows/system32/x.dll"
#define X_PACKED "compressed/switch/wine/drive_c/windows/system32/x.dll.z"
/* sha256 of "x", the file's one byte */
#define X_SHA "2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881"

static const char *served;
static unsigned int manifests, files;

/* The pinned commit, and nothing else. */
static enum horizon_dlls_result fetch( void *opaque, const char *url, horizon_dlls_sink sink, void *context,
                                       horizon_dlls_progress progress, void *progress_opaque )
{
    if (!strcmp( url, HORIZON_DLLS_AT "switch/wine/horizon-dlls/manifest.json" ))
    {
        manifests++;
        return sink( context, served, strlen( served ) ) ? HORIZON_DLLS_OK : HORIZON_DLLS_IO;
    }
    if (!strcmp( url, HORIZON_DLLS_AT X_PATH ))
    {
        files++;
        return sink( context, "x", 1 ) ? HORIZON_DLLS_OK : HORIZON_DLLS_IO;
    }
    fprintf( stderr, "asked for %s\n", url );
    return HORIZON_DLLS_NOT_FOUND;
}

static const struct horizon_dlls_transport transport = { fetch, NULL, NULL, NULL };

static enum horizon_dlls_result take( const char *text, struct horizon_dll_manifest *m )
{
    served = text;
    return horizon_dlls_fetch_manifest( &transport, HORIZON_DLLS_MANIFEST_URL, NULL, 0, m, NULL, NULL );
}

static enum horizon_dlls_result take_free( const char *text )
{
    struct horizon_dll_manifest m;
    enum horizon_dlls_result result = take( text, &m );

    if (result == HORIZON_DLLS_OK)
    {
        assert( !strcmp( m.wine, HORIZON_DLLS_WINE ) && m.count == 1 );
        horizon_dlls_free( &m );
    }
    return result;
}

#define FILE_AT(ref) "\"files\":[{\"name\":\"x.dll\",\"path\":\"drive_c/windows/system32\",\"size\":1," \
    "\"sha256\":\"" X_SHA "\",\"url\":\"" HORIZON_DLLS_RAW ref X_PATH "\"}]"
#define PACKED_AT(ref) "\"files\":[{\"name\":\"x.dll\",\"path\":\"drive_c/windows/system32\",\"size\":1," \
    "\"sha256\":\"" X_SHA "\",\"url\":\"" HORIZON_DLLS_RAW ref X_PATH "\",\"compressed\":{\"encoding\":\"zlib\"," \
    "\"size\":1,\"sha256\":\"1111111111111111111111111111111111111111111111111111111111111111\",\"url\":\"" \
    HORIZON_DLLS_RAW ref X_PACKED "\"}}]"
#define WITH(flavor, source, files) "{\"schema\":2,\"flavor\":\"" flavor "\"," source files "}"
#define WINE(w) "\"source\":{\"commit\":\"0f568da0\",\"wine\":\"" w "\"},"
#define AT(w, files) WITH( "arm64x", WINE( w ), files )

static void pinned_urls( const char *text, int packed )
{
    struct horizon_dll_manifest m;

    assert( take( text, &m ) == HORIZON_DLLS_OK && m.count == 1 );
    assert( !strcmp( m.files[0].url, HORIZON_DLLS_AT X_PATH ) );
    assert( packed ? !strcmp( m.files[0].packed_url, HORIZON_DLLS_AT X_PACKED ) : !m.files[0].packed_url[0] );
    horizon_dlls_free( &m );
}

int main( int argc, char **argv )
{
    const char *card = argv[1];
    struct horizon_dll_manifest remote, local;
    struct horizon_dlls_plan plan;
    char path[512];
    FILE *file;

    assert( argc == 2 );
    /* One commit, written out, not a branch. */
    assert( strlen( HORIZON_DLLS_PIN ) == 40 && !strstr( HORIZON_DLLS_MANIFEST_URL, "/main/" ) );
    assert( !strcmp( HORIZON_DLLS_MANIFEST_URL, HORIZON_DLLS_RAW HORIZON_DLLS_PIN
                                                "/switch/wine/horizon-dlls/manifest.json" ) );

    /* The pin's manifest names its files at main: they come from the pin. So
     * do ones named at the pin already, or at any other commit. */
    pinned_urls( AT( HORIZON_DLLS_WINE, FILE_AT( "main/" ) ), 0 );
    pinned_urls( AT( HORIZON_DLLS_WINE, PACKED_AT( "main/" ) ), 1 );
    pinned_urls( AT( HORIZON_DLLS_WINE, PACKED_AT( HORIZON_DLLS_PIN "/" ) ), 1 );
    pinned_urls( AT( HORIZON_DLLS_WINE, PACKED_AT( "0123456789abcdef0123456789abcdef01234567/" ) ), 1 );
    assert( manifests == 4 && !files );

    /* A card installed from it: the file from the pin, nothing else asked. */
    assert( take( AT( HORIZON_DLLS_WINE, FILE_AT( "main/" ) ), &remote ) == HORIZON_DLLS_OK );
    assert( horizon_dlls_plan( card, &remote, NULL, 0, NULL, NULL, &plan ) == HORIZON_DLLS_OK && plan.pending == 1 );
    assert( horizon_dlls_apply( card, &remote, NULL, &transport, 1, NULL, NULL ) == HORIZON_DLLS_OK && files == 1 );
    assert( horizon_dlls_load( card, NULL, 0, &local ) == HORIZON_DLLS_OK && local.count == 1 );
    assert( horizon_dlls_plan( card, &remote, &local, 0, NULL, NULL, &plan ) == HORIZON_DLLS_OK );
    assert( !plan.pending && plan.current == 1 );
    horizon_dlls_free( &local );
    horizon_dlls_free( &remote );

    /* A card that got the same files from main, earlier, and recorded them
     * so: nothing to download again. */
    snprintf( path, sizeof(path), "%s/" HORIZON_DLLS_MANIFEST, card );
    assert( (file = fopen( path, "w" )) );
    fputs( AT( HORIZON_DLLS_WINE, FILE_AT( "main/" ) ), file );
    assert( !fclose( file ) );
    assert( horizon_dlls_load( card, NULL, 0, &local ) == HORIZON_DLLS_OK && local.count == 1 );
    assert( take( AT( HORIZON_DLLS_WINE, FILE_AT( "main/" ) ), &remote ) == HORIZON_DLLS_OK );
    assert( horizon_dlls_plan( card, &remote, &local, 0, NULL, NULL, &plan ) == HORIZON_DLLS_OK );
    assert( !plan.pending && plan.current == 1 && files == 1 );
    horizon_dlls_free( &local );
    horizon_dlls_free( &remote );

    /* The second line: the pin's Wine. */
    assert( take_free( AT( HORIZON_DLLS_WINE, FILE_AT( "main/" ) ) ) == HORIZON_DLLS_OK );
    assert( take_free( AT( "12.0", FILE_AT( "main/" ) ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take_free( AT( HORIZON_DLLS_WINE ".1", FILE_AT( "main/" ) ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take_free( AT( "11", FILE_AT( "main/" ) ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take_free( WITH( "arm64x", "\"source\":{\"commit\":\"0f568da0\"},", FILE_AT( "main/" ) ) )
            == HORIZON_DLLS_WINE_MISMATCH );
    assert( take_free( WITH( "arm64x", "", FILE_AT( "main/" ) ) ) == HORIZON_DLLS_WINE_MISMATCH );
    assert( take_free( WITH( "arm64", WINE( HORIZON_DLLS_WINE ), FILE_AT( "main/" ) ) )
            == HORIZON_DLLS_FLAVOR_MISMATCH );
    assert( strstr( horizon_dlls_error( HORIZON_DLLS_WINE_MISMATCH ), "(" HORIZON_DLLS_WINE ")" ) );
    assert( strstr( horizon_dlls_error( HORIZON_DLLS_WINE_MISMATCH ), "keeps the DLLs it has" ) );
    puts( "DLL manifest: read at " HORIZON_DLLS_PIN ", every file from there; a card recorded from main kept; "
          "taken for Wine " HORIZON_DLLS_WINE " only" );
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
manifest_url = '#define HORIZON_DLLS_MANIFEST_URL HORIZON_DLLS_AT "switch/wine/horizon-dlls/manifest.json"'
assert header.count(manifest_url) == 1
pin_call = '''                if (!pin_url( out->files[i].url, sizeof(out->files[i].url) ) ||
                    !pin_url( out->files[i].packed_url, sizeof(out->files[i].packed_url) ))'''
assert dlls_c.count(pin_call) == 1
# (what, horizon_dlls.c, horizon_dlls.h)
mutants = [
    ('main again (up to the review)', dlls_c,
     header.replace(manifest_url, '#define HORIZON_DLLS_MANIFEST_URL HORIZON_DLLS_RAW '
                                  '"main/switch/wine/horizon-dlls/manifest.json"')),
    ('the files still from main', dlls_c.replace('    if (!url[0]) return 1;\n', '    if (url[0] || 1) return 1;\n'),
     header),
    ('the compressed copies still from main',
     dlls_c.replace(pin_call, '                if (!pin_url( out->files[i].url, sizeof(out->files[i].url) ))'), header),
    ('only main moved to the pin',
     dlls_c.replace("!(rest = strchr( url + sizeof(HORIZON_DLLS_RAW) - 1, '/' )))\n        return 0;",
                    "!(rest = strchr( url + sizeof(HORIZON_DLLS_RAW) - 1, '/' )))\n        return 0;\n"
                    '    if (strncmp( url + sizeof(HORIZON_DLLS_RAW) - 1, "main/", 5 )) return 1;'), header),
    ('no Wine check (as before)', dlls_c.replace(check, ''), header),
    ('only the start of the version compared',
     dlls_c.replace('strcmp( out->wine, HORIZON_DLLS_WINE ))', 'strncmp( out->wine, HORIZON_DLLS_WINE, 5 ))'), header),
    ('a manifest without a Wine taken',
     dlls_c.replace('strcmp( out->wine, HORIZON_DLLS_WINE ))',
                    'out->wine[0] && strcmp( out->wine, HORIZON_DLLS_WINE ))'), header),
    ('refused as another flavor',
     dlls_c.replace('result = HORIZON_DLLS_WINE_MISMATCH;', 'result = HORIZON_DLLS_FLAVOR_MISMATCH;'), header),
]
# The launcher reading main, by name or by URL, fails the source check.
for what, text in [('the launcher at main by URL',
                    launcher.replace('HORIZON_DLLS_MANIFEST_URL,', 'HORIZON_DLLS_RAW "main/switch/wine/horizon-dlls/manifest.json",')),
                   ('the launcher at another URL', launcher.replace('HORIZON_DLLS_MANIFEST_URL,', 'url,'))]:
    assert text != launcher and not launcher_reads_the_pin(text), what


# Without OpenSSL's headers, what horizon_dlls.c needs of them is declared here and
# libcrypto itself linked, as check_launcher_dlls.py does.
libs = ['-lzstd', '-lz', '-lpthread']
probe = subprocess.run([cc, '-x', 'c', '-fsyntax-only', '-'], input='#include <openssl/sha.h>\n',
                       capture_output=True, text=True)
crypto = ctypes.util.find_library('crypto')
libs.append('-lcrypto' if probe.returncode == 0 or not crypto else f'-l:{crypto}')


def run(work, name, body, head):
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
    (tree / 'horizon_dlls.h').write_text(head)
    (tree / 'test.c').write_text(test)
    card = tree / 'card'
    (card / 'drive_c/windows/system32').mkdir(parents=True)
    (card / 'horizon-dlls').mkdir()
    exe = tree / 'test'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-deprecated-declarations',
                            '-Wno-unused-parameter', '-O1', '-g', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', '-I', str(tree), '-I', str(source_dir),
                            str(tree / 'test.c'), str(tree / 'horizon_dlls.c'), *libs, '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(exe), str(card)], capture_output=True, text=True,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


work = Path(tempfile.mkdtemp(prefix='dll-manifest-wine-', dir=os.environ.get('TMPDIR')))
try:
    good = run(work, 'good', dlls_c, header)
    if good.returncode:
        sys.exit(f'FAIL DLL manifest pin and Wine:\n{good.stdout}{good.stderr}')
    print(good.stdout.strip())
    missed = []
    for i, (what, body, head) in enumerate(mutants):
        assert (body, head) != (dlls_c, header), what
        result = run(work, f'mutant{i}', body, head)
        print(('caught: ' if result.returncode else 'MISSED: ') + what)
        if not result.returncode:
            missed.append(what)
    if missed:
        sys.exit(f'FAIL DLL manifest pin and Wine: mutants missed: {", ".join(missed)}')
    print(f'mutants caught: {len(mutants)} of {len(mutants)}, and 2 of the launcher by the source check')
    print('PASS DLL manifest pin and Wine')
finally:
    shutil.rmtree(work, ignore_errors=True)
