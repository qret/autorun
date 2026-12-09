#!/usr/bin/env python3
"""The DLL release archive taken whole on one connection (source/horizon_dlls.c,
horizon_dlls_download, to_growing): when the archive outgrows memory, or
BUNDLE_MAX, the sink stops the download, and the transport reports a stopped
sink as a failed write, HORIZON_DLLS_IO (horizon_dlls_curl.c). The launcher
takes IO as final (launcher_dlls.c, worker) and never fell back to the files
one by one. A stop for want of memory is
now HORIZON_DLLS_MEMORY, after which the launcher goes on to the files.

horizon_dlls.c is built on the host with a transport that has no size, so one
connection takes it all: an archive past BUNDLE_MAX gives MEMORY; a transport
failing on its own still gives IO; a cancel stays a cancel; a small archive
comes back whole. Then each mutant must fail."""
from pathlib import Path
import ctypes.util
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source_dir = root / 'horizon-wine/source'
dlls_c = (source_dir / 'horizon_dlls.c').read_text()
launcher = (source_dir / 'launcher_dlls.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

# The launcher falls back to the files on anything but a cancel or IO.
fallback = 'if (d->result != HORIZON_DLLS_CANCELLED && d->result != HORIZON_DLLS_IO) d->result = HORIZON_DLLS_OK;'
assert launcher.count(fallback) == 1, 'the launcher no longer falls back as this test assumes'

test = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_dlls.h"

static int mode;  /* 0 whole, 1 past the limit, 2 the transport fails, 3 cancelled, 4 both 1 and 3 */

/* As horizon_dlls_curl.c: a stopped sink is a failed write. */
static enum horizon_dlls_result fetch( void *opaque, const char *url, horizon_dlls_sink sink, void *context,
                                       horizon_dlls_progress progress, void *progress_opaque )
{
    static const char chunk[4096];

    (void)opaque; (void)url; (void)progress; (void)progress_opaque;
    if (!sink( context, chunk, sizeof(chunk) )) return HORIZON_DLLS_IO;
    switch (mode)
    {
    case 1: return sink( context, chunk, (size_t)2 << 30 ) ? HORIZON_DLLS_OK : HORIZON_DLLS_IO;
    case 2: return HORIZON_DLLS_IO;
    case 3: return HORIZON_DLLS_CANCELLED;
    case 4: sink( context, chunk, (size_t)2 << 30 ); return HORIZON_DLLS_CANCELLED;
    }
    return sink( context, chunk, 100 ) ? HORIZON_DLLS_OK : HORIZON_DLLS_IO;
}

static enum horizon_dlls_result take( int how, unsigned long long *size )
{
    struct horizon_dlls_transport transport = { fetch, NULL, NULL, NULL };
    struct horizon_dlls_bundle_stats stats;
    enum horizon_dlls_result result;
    unsigned char *data;

    mode = how;
    result = horizon_dlls_download( &transport, 1, "https://example.invalid/b.zip", &data, size, NULL, NULL, &stats );
    assert( (result == HORIZON_DLLS_OK) == (data != NULL) );
    free( data );
    return result;
}

int main(void)
{
    unsigned long long size;

    assert( take( 0, &size ) == HORIZON_DLLS_OK && size == 4096 + 100 );
    assert( take( 1, &size ) == HORIZON_DLLS_MEMORY && !size );
    assert( take( 2, &size ) == HORIZON_DLLS_IO );
    assert( take( 3, &size ) == HORIZON_DLLS_CANCELLED );
    assert( take( 4, &size ) == HORIZON_DLLS_CANCELLED );  /* the player's cancel first */
    puts( "DLL archive: past memory MEMORY, so the files follow; a failure IO, a cancel a cancel" );
    return 0;
}
'''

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
                            '-fno-sanitize-recover=all', '-I', str(tree), '-I', str(source_dir),
                            str(tree / 'test.c'), str(tree / 'horizon_dlls.c'), *libs, '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(exe)], capture_output=True, text=True)


def mutant(old, new):
    assert dlls_c.count(old) == 1, old
    return dlls_c.replace(old, new)


convert = 'if (g.full && result != HORIZON_DLLS_OK && result != HORIZON_DLLS_CANCELLED) result = HORIZON_DLLS_MEMORY;'
mutants = [
    ('a stop for memory left as IO (as before)', mutant(convert, '')),
    ('every failure taken for memory', mutant(convert, 'if (result == HORIZON_DLLS_IO) result = HORIZON_DLLS_MEMORY;')),
    ('a cancel taken for memory', mutant(convert, 'if (g.full && result != HORIZON_DLLS_OK) result = HORIZON_DLLS_MEMORY;')),
    ('past BUNDLE_MAX not marked', mutant('    if (size > BUNDLE_MAX - g->size) return !(g->full = 1);',
                                          '    if (size > BUNDLE_MAX - g->size) return 0;')),
]

work = Path(tempfile.mkdtemp(prefix='dll-bundle-memory-', dir=os.environ.get('TMPDIR')))
try:
    good = run(work, 'good', dlls_c)
    if good.returncode:
        sys.exit(f'FAIL DLL archive memory:\n{good.stdout}{good.stderr}')
    print(good.stdout.strip())
    missed = []
    for i, (what, body) in enumerate(mutants):
        result = run(work, f'mutant{i}', body)
        print(('caught: ' if result.returncode else 'MISSED: ') + what)
        if not result.returncode:
            missed.append(what)
    if missed:
        sys.exit(f'FAIL DLL archive memory: mutants missed: {", ".join(missed)}')
    print(f'mutants caught: {len(mutants)} of {len(mutants)}')
    print('PASS DLL archive memory')
finally:
    shutil.rmtree(work, ignore_errors=True)
