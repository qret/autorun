#!/usr/bin/env python3
"""The launcher's check of the DLLs on the card lists each folder once
(source/horizon_dlls.c, horizon_dlls_plan, card_folders_list, card_has)
instead of asking the card for each of 1611 files twice: 3222 stats, 9 s on
every start.

horizon_dlls.c is built on the host, where a folder is listed with opendir
(the console lists with the device's dirnext, which gives the size with the
name). A card in a temporary folder holds: a file as the manifest has it; one
whose name differs in case only (FAT finds it); one missing; a folder with a
file's name; one of another size; an empty one, which a listing without sizes
would also show, so it is asked of the card alone; a folder not there at all;
and, unless run as root, a folder that cannot be listed but whose files can be
read, asked a file at a time. The states must be what stat gave, and the card
asked only for those two. Then each mutant must fail."""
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
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
as_root = hasattr(os, 'geteuid') and os.geteuid() == 0

test = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_dlls.h"

/* sha256 of "x" */
#define X_SHA "2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881"
#define ENTRY(name, path) "{\"name\":\"" name "\",\"path\":\"" path "\",\"size\":1,\"sha256\":\"" X_SHA \
    "\",\"url\":\"" HORIZON_DLLS_RAW "main/switch/wine/" path "/" name "\"}"
#define S32 "drive_c/windows/system32"

static const char manifest[] = "{\"schema\":2,\"flavor\":\"arm64x\",\"source\":{\"commit\":\"0f568da0\",\"wine\":\""
    HORIZON_DLLS_WINE "\"},\"files\":[" ENTRY( "x.dll", S32 ) "," ENTRY( "y.dll", S32 ) "," ENTRY( "z.dll", S32 ) ","
    ENTRY( "d.dll", S32 ) "," ENTRY( "w.dll", S32 ) "," ENTRY( "e.dll", S32 ) ","
    ENTRY( "a.dll", "drive_c/windows/syswow64" ) "," ENTRY( "b.dll", "drive_c/dxvk" ) "]}";

static unsigned char state( const struct horizon_dll_manifest *m, const char *name )
{
    unsigned int i;

    for (i = 0; i < m->count; i++) if (!strcmp( m->files[i].name, name )) return m->files[i].state;
    assert( !"no such file" );
    return 0;
}

int main( int argc, char **argv )
{
    struct horizon_dll_manifest remote, local;
    struct horizon_dlls_plan plan;
    unsigned int unlisted;

    assert( argc == 3 );
    unlisted = (unsigned int)atoi( argv[2] );
    assert( horizon_dlls_parse( manifest, sizeof(manifest) - 1, NULL, 0, &remote ) == HORIZON_DLLS_OK );
    assert( remote.count == 8 );
    /* With the card's record of every file, nothing is read but the folders:
     * this host's file system minds case where the card's does not. */
    assert( horizon_dlls_parse( manifest, sizeof(manifest) - 1, NULL, 0, &local ) == HORIZON_DLLS_OK );
    {
        assert( horizon_dlls_plan( argv[1], &remote, &local, 0, NULL, NULL, &plan ) == HORIZON_DLLS_OK );
        printf( "plan: %u folders listed, %u files asked one by one; %u current, %u to download\n",
                plan.listed, plan.stats, plan.current, plan.pending );
        assert( state( &remote, "x.dll" ) == HORIZON_DLL_CURRENT );
        assert( state( &remote, "y.dll" ) == HORIZON_DLL_CURRENT );   /* Y.DLL on the card */
        assert( state( &remote, "z.dll" ) == HORIZON_DLL_NEW );
        assert( state( &remote, "d.dll" ) == HORIZON_DLL_NEW );       /* a folder */
        assert( state( &remote, "w.dll" ) == HORIZON_DLL_CHANGED );   /* two bytes */
        assert( state( &remote, "e.dll" ) == HORIZON_DLL_CHANGED );   /* empty */
        assert( state( &remote, "a.dll" ) == HORIZON_DLL_NEW );       /* no syswow64 */
        assert( state( &remote, "b.dll" ) == HORIZON_DLL_CURRENT );
        assert( plan.listed == 14 - unlisted && plan.stats == 1 + unlisted );
    }
    horizon_dlls_free( &remote );
    horizon_dlls_free( &local );
    puts( "DLL plan: each folder listed once, the card asked only for what a listing cannot say" );
    return 0;
}
'''

libs = ['-lzstd', '-lz', '-lpthread']
probe = subprocess.run([cc, '-x', 'c', '-fsyntax-only', '-'], input='#include <openssl/sha.h>\n',
                       capture_output=True, text=True)
crypto = ctypes.util.find_library('crypto')
libs.append('-lcrypto' if probe.returncode == 0 or not crypto else f'-l:{crypto}')


def make_card(card):
    s32 = card / 'drive_c/windows/system32'
    s32.mkdir(parents=True)
    (s32 / 'x.dll').write_text('x')
    (s32 / 'Y.DLL').write_text('x')
    (s32 / 'd.dll').mkdir()
    (s32 / 'w.dll').write_text('xx')
    (s32 / 'e.dll').write_text('')
    dxvk = card / 'drive_c/dxvk'
    dxvk.mkdir()
    (dxvk / 'b.dll').write_text('x')
    if not as_root:
        dxvk.chmod(0o311)  # no listing, the file still read
        return 1
    return 0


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
    card = tree / 'card'
    unlisted = make_card(card)
    exe = tree / 'test'
    try:
        built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-deprecated-declarations',
                                '-Wno-unused-parameter', '-Wno-unused-function', '-O1', '-g',
                                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(tree),
                                '-I', str(source_dir), str(tree / 'test.c'), str(tree / 'horizon_dlls.c'), *libs,
                                '-o', str(exe)], capture_output=True, text=True)
        if built.returncode:
            return built
        return subprocess.run([str(exe), str(card), str(unlisted)], capture_output=True, text=True,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=1'))
    finally:
        (card / 'drive_c/dxvk').chmod(0o755)


def mutant(old, new):
    assert dlls_c.count(old) == 1, old
    return dlls_c.replace(old, new)


mutants = [
    ('names compared with their case',
     mutant('    return strcasecmp( ((const struct card_entry *)a)->name, ((const struct card_entry *)b)->name );',
            '    return strcmp( ((const struct card_entry *)a)->name, ((const struct card_entry *)b)->name );')),
    ('a folder taken for a file', mutant('        if (!entry || !entry->regular) return 0;', '        if (!entry) return 0;')),
    ('a folder not there asked a file at a time',
     mutant('    if (!(list = opendir( dir ))) return errno == ENOENT;', '    if (!(list = opendir( dir ))) return 0;')),
    ('a listed size of 0 trusted', mutant('        if (entry->size || !f->size)', '        if (1)')),
    ('stat for every file again', mutant('    if (folder->listed)\n    {', '    if (0)\n    {')),
    ('a folder that cannot be listed taken as empty',
     mutant('        if (!card_list( path, &folders[i] ))\n', '        if (!card_list( path, &folders[i] ) && 0)\n')),
]

work = Path(tempfile.mkdtemp(prefix='dll-plan-listing-', dir=os.environ.get('TMPDIR')))
try:
    good = run(work, 'good', dlls_c)
    if good.returncode:
        sys.exit(f'FAIL DLL plan listing:\n{good.stdout}{good.stderr}')
    print(good.stdout.strip())
    if as_root:
        print('run as root: every folder can be listed, the one that cannot is not tried')
    missed = []
    for i, (what, body) in enumerate(mutants):
        result = run(work, f'mutant{i}', body)
        print(('caught: ' if result.returncode else 'MISSED: ') + what)
        if not result.returncode:
            missed.append(what)
    if missed:
        sys.exit(f'FAIL DLL plan listing: mutants missed: {", ".join(missed)}')
    print(f'mutants caught: {len(mutants)} of {len(mutants)}')
    print('PASS DLL plan listing')
finally:
    shutil.rmtree(work, ignore_errors=True)
