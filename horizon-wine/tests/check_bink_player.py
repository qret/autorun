#!/usr/bin/env python3
"""The fork's Bink player (dlls/binkw32, dlls/binkw64, source/bink_unix.c).

Runs tests/bink_player.c, which drives the frame queue (bink_player.h) with a
decoder of its own, the DLLs' part between RAD and the runtime (hybrid.h)
with a RAD of its own, BinkCopyToBuffer's conversion (bink_copy.h) and the
runtime's choice (bink_setup.h: a game's DLL by its exports and version),
under ASan and UBSan and, where it works, TSan; then each mutant below, which
must fail it. The pictures FFmpeg decodes are checked against ffmpeg's own by
check_bink_corpus.py, and the conversion against RAD's by bink_copy_rad.c;
both need a game's files and stay off this list.

The rest is read from the sources: bink_exports.h lists RAD's exports, which
binkw32.spec and binkw64.spec give by the same ordinals, each one either
handed on to RAD's DLL (main.c) or ours; the runtime's call table is in the
WoW64 list for binkw32.dll and the native one for binkw64.dll; FFmpeg has the
Bink decoder and demuxer; the modules are in fork-dlls; the loader finds them
there; the runtime turns the player on after the fork's modules are listed.
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fno-omit-frame-pointer', '-pthread']
PLACES = {'bink_player.h': 'horizon-wine/source', 'bink_setup.h': 'horizon-wine/source',
          'hybrid.h': 'dlls/binkw32', 'unixlib.h': 'dlls/binkw32', 'bink_copy.h': 'dlls/binkw32',
          'bink_versions.h': 'dlls/binkw32', 'bink_exports.h': 'dlls/binkw32', 'bink_player.c': 'horizon-wine/tests'}
SOURCES = {name: root / folder / name for name, folder in PLACES.items()}


def text(path):
    return Path(path).read_text(encoding='utf-8')


def tree(where, changes):
    """The test's sources laid out as in the tree, with changes as {file: [(old, new)]}."""
    for name, source in SOURCES.items():
        body = text(source)
        for old, new in changes.get(name, ()):
            assert body.count(old) == 1, (name, old)
            body = body.replace(old, new)
        folder = where / PLACES[name]
        folder.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text(body, encoding='utf-8')


def run(where, sanitizer='address,undefined', extra=(), timeout=120):
    binary = where / ('bink-' + sanitizer.replace(',', '-'))
    built = subprocess.run([cc, *flags, '-fsanitize=' + sanitizer, *extra, '-I' + str(where / 'horizon-wine/source'),
                            str(where / 'horizon-wine/tests/bink_player.c'), '-o', str(binary)],
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    try:
        result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return False, 'timed out'
    return result.returncode == 0 and 'PASS' in result.stdout, result.stdout + result.stderr[-3000:]


def tsan_works():
    probe = Path(tempfile.mkdtemp(prefix='bink-tsan-'))
    try:
        (probe / 'p.c').write_text('int main(void) { return 0; }\n')
        built = subprocess.run([cc, '-fsanitize=thread', str(probe / 'p.c'), '-o', str(probe / 'p')],
                               capture_output=True, text=True)
        return built.returncode == 0 and subprocess.run([str(probe / 'p')], capture_output=True).returncode == 0
    finally:
        shutil.rmtree(probe, ignore_errors=True)


# --- what the sources say -------------------------------------------------

exports = re.findall(r'^\s+([TH])\( (\w+), (\d+) \)', text(root / 'dlls/binkw32/bink_exports.h'), re.M)
assert len(exports) == 77, len(exports)
ours = sorted(name for kind, name, _ in exports if kind == 'H')
assert ours == ['BinkClose', 'BinkCopyToBuffer', 'BinkCopyToBufferRect', 'BinkDoFrame', 'BinkGetRects', 'BinkOpen',
                'BinkRegisterFrameBuffers'], ours
for spec_name, bits in (('dlls/binkw32/binkw32.spec', 32), ('dlls/binkw64/binkw64.spec', 64)):
    spec = [line for line in text(root / spec_name).splitlines() if line and not line.startswith('#')]
    assert len(spec) == 77, (spec_name, len(spec))
    for index, (line, (kind, name, size)) in enumerate(zip(spec, exports)):
        export = f'_{name}@{size}' if bits == 32 else name
        m = re.fullmatch(r'(\d+) stdcall -norelay (\S+)\(([a-z0-9 ]*)\) (\w+)', line)
        assert m and int(m[1]) == index + 1 and m[2] == export, (spec_name, line)
        args = m[3].split()
        assert len(args) * 4 == int(size), (spec_name, line)
        if kind == 'H':
            assert m[4] == 'hybrid_' + name, (spec_name, line)
        else:
            assert m[4] == ('thunk_' if bits == 32 else 'fwd_') + name, (spec_name, line)
            assert bits == 32 or set(args) <= {'int64'}, (spec_name, line)
main = text(root / 'dlls/binkw32/main.c')
for needle in ('BINK_EXPORTS( BINK_THUNK, BINK_NONE )', 'BINK_EXPORTS( BINK_FWD, BINK_NONE )',
               '"jmp *_rad_ptr_" #name', 'static const char *const rad_names[] = { BINK_EXPORTS( BINK_NAME, BINK_NAME ) };',
               '*rad_slots[i] = bink_stub( rad_bytes[i] );', 'bink_version_find( ms, ls, BINK_BITS )',
               'fallback reason=version', 'fallback reason=rad-missing', 'L"binkw32_rad.dll"', 'L"binkw64_rad.dll"'):
    assert needle in main, needle
# every argument size of an export has its stub and its 64-bit forwarder
for size in sorted({int(size) for _, _, size in exports}):
    assert f'BINK_STUB( {size} )' in main and f'#define BINK_FWD_{size}( n )' in main, size
versions = text(root / 'dlls/binkw32/bink_versions.h')
assert '{ 0x00010009, 0x00630000, 32, "1.99r", 0x3c, 0x40,' in versions

virtual = text(root / 'dlls/ntdll/unix/virtual.c')
wow64 = virtual[virtual.index('wine_nx_static_wow64_unix_libs[]'):]
wow64 = wow64[:wow64.index('};')]
assert '{ "binkw32.dll", wine_nx_bink_unix_funcs, &wine_nx_bink_unix_count }' in wow64
native = virtual[virtual.index('wine_nx_static_unix_libs[]'):]
native = native[:native.index('};')]
assert '{ "binkw64.dll", wine_nx_bink_unix_funcs },' in native and 'binkw32' not in native
unix = text(wine / 'source/bink_unix.c')
assert 'C_ASSERT( sizeof(wine_nx_bink_unix_funcs) / sizeof(wine_nx_bink_unix_funcs[0]) == bink_call_count );' in unix

media = text(wine / 'cmake/Media.cmake')
assert re.search(r'--enable-decoder=[\w,]*\bbink\b', media) and re.search(r'--enable-demuxer=[\w,]*\bbink\b', media)
assert 'target_sources(wine-nx-runtime PRIVATE source/bink_unix.c source/bink_ffmpeg.c)' in media
assert ('set_source_files_properties(source/bink_unix.c source/bink_ffmpeg.c PROPERTIES COMPILE_DEFINITIONS '
        'WINE_UNIX_LIB)') in media
assert 'COPYING.LGPLv2.1' in media and '--enable-gpl' not in media and '--enable-nonfree' not in media

fork = text(wine / 'tools/build-fork-dlls.sh')
assert ('\nsyswow64:dlls/binkw32/i386-windows/binkw32.dll:\nsystem32:dlls/binkw64/aarch64-windows/binkw64.dll:"'
        in fork)
configure_ac = text(root / 'configure.ac')
configure = text(root / 'configure')
for name, archs in (('binkw32', 'i386'), ('binkw64', 'aarch64,arm64ec')):
    assert f'enable_{name}=${{enable_{name}:-{archs}}}' in configure_ac and f'WINE_CONFIG_MAKEFILE(dlls/{name})' in configure_ac
    assert f'enable_{name}=${{enable_{name}:-{archs}}}' in configure
    assert f'wine_fn_config_makefile dlls/{name} enable_{name}' in configure
assert 'PARENTSRC = ../binkw32' in text(root / 'dlls/binkw64/Makefile.in')

loader = text(root / 'dlls/ntdll/unix/loader.c')
assert re.search(r'int index = horizon_fork_dlls_find\( &horizon_fork_dlls, WINE_NX_RUNTIME_WINDOWS, ptr \);\s*char \*fork;',
                 loader), 'find_builtin_dll does not look in fork-dlls'

runtime = text(wine / 'source/runtime.c')
prepare = runtime.index('    runtime_fork_dlls_prepare( runtime_fork_dlls && runtime_fork_game')
assert runtime.index('    runtime_bink_prepare( target, target_machine );', prepare) - prepare < 300
assert runtime.index('    runtime_bink_prepare( target, target_machine );') < runtime.index('wine_nx_runtime_platform_init();')
body = runtime[runtime.index('static void runtime_bink_prepare('):]
body = body[:body.index('\n}\n')]
for needle in ('IMAGE_FILE_MACHINE_I386', 'IMAGE_FILE_MACHINE_AMD64', 'no-bink-player.txt', 'bink_setup_parse(',
               'runtime_fork_dll_index( arch->module ) >= 0', 'setenv( "WINEDLLOVERRIDES"',
               '[BINK] player=on', '[BINK] player=off', '[BINK] fallback reason=version', '[BINK] fallback reason=exports'):
    assert needle in body, needle
assert 'launcher_kv_get( &kv, "bink-player"' in runtime and 'static int runtime_bink_player = 1;' in runtime
for needle in ('[BINK] open ', '[BINK] fallback ', '"stats-end" : "stats"', '[BINK] bench ', 'bink_copy( &movie->copy'):
    assert needle in unix, needle

# --- the tests, and their mutants -----------------------------------------

mutants = {
    'the thread writes past the slots the caller keeps': {'bink_player.h': [(
        '        if (p->produced >= p->keep + p->slots)\n        {\n            bink_wait(',
        '        if (p->produced > p->keep + p->slots)\n        {\n            bink_wait(')]},
    'the frame before the one given is not kept': {'bink_player.h': [(
        '    if (s && s - 1 > p->keep) p->keep = s - 1;', '    if (s > p->keep) p->keep = s;')]},
    'a late frame from across a jump': {'bink_player.h': [(
        '(n + p->frames - bink_frame_of( p, p->last )) % p->frames <= BINK_LATE_FRAMES)',
        '1)')]},
    'never a late frame': {'bink_player.h': [(
        '            if (p->last != BINK_NONE && p->produced > from &&', '            if (0 &&')]},
    'a jump back is not a restart': {'bink_player.h': [(
        '        if (fwd > (uint64_t)(n - 1) + p->slots)', '        if (0)')]},
    'the restart frame counted from 0': {'bink_player.h': [(
        '    return (unsigned int)((p->base_frame - 1 + seq) % p->frames) + 1;',
        '    return (unsigned int)((p->base_frame + seq) % p->frames) + 1;')]},
    'the edge not repeated': {'bink_player.h': [(
        '        if (w > cols) memset( row + cols, row[cols - 1], w - cols );', '')]},
    'a missing frame not seen': {'bink_player.h': [(
        '            p->failed = 1;\n            p->failure = "frame-order";\n', '')]},
    'one buffer set only': {'hybrid.h': [(
        '    index = fb->TotalFrames == 2 && fb->FrameNum == 1 ? 1 : 0;', '    index = 0;')]},
    'RAD\'s empty set shown when none is ready': {'hybrid.h': [(
        '        else if (movie->shown >= 0) fb->FrameNum = movie->shown;', '')]},
    'BinkGetRects says RAD\'s, not ours': {'hybrid.h': [(
        '    count = movie->fresh ? 1 : 0;', '    count = rad;')]},
    'the rectangles left where RAD had them': {'hybrid.h': [(
        '    memcpy( fields + h->version->num_rects_at, &count, sizeof(count) );', '')]},
    'RAD\'s video left on with the game\'s buffers': {'hybrid.h': [(
        '    if (take) h->video_off( bink );\n    else if (drop)', '    if (0) h->video_off( bink );\n    else if (drop)')]},
    'RAD\'s video left on after the first copy': {'hybrid.h': [(
        '    if (take) h->video_off( bink );\n}\n\nstatic void bink_hybrid_close', '}\n\nstatic void bink_hybrid_close')]},
    'buffers not as bink.h has them taken': {'hybrid.h': [(
        '        if (bink_hybrid_buffers_ok( movie, buffers ))', '        if (1)')]},
    'RAD\'s own buffers taken for the game\'s': {'hybrid.h': [(
        '    movie->mode = (flags & BINK_NOFRAMEBUFFERS) ? BINK_MODE_BUFFERS_WAIT : BINK_MODE_COPY_WAIT;',
        '    movie->mode = BINK_MODE_BUFFERS_WAIT;')]},
    'a new copy picture each BinkDoFrame': {'hybrid.h': [(
        '        if (n != movie->frame) movie->fresh = 1;', '        movie->fresh = 1;')]},
    'BinkCopyToBuffer\'s whole frame as none': {'hybrid.h': [(
        '    params.src_w = src_w ? src_w : movie->width;', '    params.src_w = src_w;')]},
    'a version not checked taken by the DLL': {'hybrid.h': [(
        '    if (!bink || !h->native || !h->version) return bink;', '    if (!bink || !h->native) return bink;')]},
    'the rectangles\' place not the version\'s': {'bink_versions.h': [(
        '"1.99r", 0x3c, 0x40,', '"1.99r", 0x40, 0x44,')]},
    'a scaled copy made as a plain one': {'bink_copy.h': [(
        '    if (flags & ~(BINK_SURFACE_MASK | BINK_COPY_ALL)) return 0;\n', '')]},
    'red and blue swapped in 32-bit': {'bink_copy.h': [(
        'case BINK_SURFACE_32: case BINK_SURFACE_32A: out[0] = b; out[1] = g; out[2] = r;',
        'case BINK_SURFACE_32: case BINK_SURFACE_32A: out[0] = r; out[1] = g; out[2] = b;')]},
    'the fourth byte not 0': {'bink_copy.h': [(
        'out[2] = r; out[3] = 0; break;', 'out[2] = r; out[3] = 255; break;')]},
    'a copy past the pitch': {'bink_copy.h': [(
        '    if ((size_t)sw * bpp > pitch - (size_t)dx * bpp) sw = (unsigned int)((pitch - (size_t)dx * bpp) / bpp);\n',
        '')]},
    'YV12\'s U and V swapped': {'bink_copy.h': [(
        '*vplane = dest + pitch * dest_height, *uplane = vplane + cpitch * crows;',
        '*uplane = dest + pitch * dest_height, *vplane = uplane + cpitch * crows;')]},
    'a version not checked taken by the runtime': {'bink_setup.h': [(
        '    if (!pe->has_version || !bink_version_find( pe->file_ms, pe->file_ls, arch->bits )) return BINK_SETUP_VERSION;\n',
        '')]},
    'a DLL with an export more taken': {'bink_setup.h': [(
        '    if (pe->unknown || !pe->exports) return BINK_SETUP_EXPORTS;\n', '')]},
    'a DLL of the other machine taken': {'bink_setup.h': [(
        '    if (!parsed || pe->machine != arch->machine) return BINK_SETUP_FILE;',
        '    if (!parsed) return BINK_SETUP_FILE;')]},
    'an override of the game\'s replaced': {'bink_setup.h': [(
        "(p[base_len] == '=' || p[base_len] == ',' || p[base_len] == '.')) return 0;", '0) return 0;')]},
}

# --- the [BINK2] probe's header reading (ntdll/unix/file.c) ----------------

file_c = text(root / 'dlls/ntdll/unix/file.c')
header_fn = file_c[file_c.index('static int horizon_bink2_header('):]
header_fn = header_fn[:header_fn.index('\n}\n') + 3]
assert 'if (!status) horizon_note_bink2( unix_name );' in file_c and 'pread( fd, header, sizeof(header), 0 )' in file_c
assert 'horizon_bink2_probe = runtime_bink_player;' in runtime
BINK2_TEST = r"""
#include <stdio.h>
#include <string.h>
%s
static void put( unsigned char *h, int at, unsigned int v ) { h[at] = v; h[at + 1] = v >> 8; h[at + 2] = v >> 16; h[at + 3] = v >> 24; }
int main( void )
{
    unsigned char h[44] = "KB2j";
    char out[200];

    put( h, 8, 1234 ); put( h, 20, 1920 ); put( h, 24, 1080 ); put( h, 28, 30000 ); put( h, 32, 1001 );
    put( h, 36, 0x100000 ); put( h, 40, 2 );
    if (!horizon_bink2_header( h, 44, out, sizeof(out) ) ||
        strcmp( out, "sig=KB2j 1920x1080 frames=1234 fps=30000/1001 flags=0x100000 tracks=2" )) return 1;
    if (horizon_bink2_header( h, 43, out, sizeof(out) )) return 2;
    memcpy( h, "BIKi", 4 );
    if (horizon_bink2_header( h, 44, out, sizeof(out) )) return 3;
    memcpy( h, "KB2\x01", 4 );
    if (!horizon_bink2_header( h, 44, out, sizeof(out) ) || strncmp( out, "sig=KB2? ", 9 )) return 4;
    puts( "PASS" );
    return 0;
}
"""
BINK2_MUTANTS = {
    'Bink 1 files taken for Bink 2': ("h[0] != 'K' || h[1] != 'B' || h[2] != '2'", "0"),
    'width and height swapped': ('U32( 20 ),\n              U32( 24 )', 'U32( 24 ),\n              U32( 20 )'),
    'a short read taken': ('size < 44 ||', ''),
}


def bink2_ok(body):
    where = Path(tempfile.mkdtemp(prefix='bink2-'))
    try:
        (where / 't.c').write_text(BINK2_TEST % body)
        built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-fsanitize=address,undefined', str(where / 't.c'),
                                '-o', str(where / 't')], capture_output=True, text=True)
        assert built.returncode == 0, built.stderr
        return subprocess.run([str(where / 't')], capture_output=True, text=True).stdout.strip() == 'PASS'
    finally:
        shutil.rmtree(where, ignore_errors=True)


assert bink2_ok(header_fn), 'the [BINK2] header reading fails its test'
for name, (old, new) in BINK2_MUTANTS.items():
    assert header_fn.count(old) == 1, old
    assert not bink2_ok(header_fn.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print('the [BINK2] header reading passes, its mutants fail')

work = Path(tempfile.mkdtemp(prefix='bink-player-'))
try:
    tree(work / 'real', {})
    ok, out = run(work / 'real')
    assert ok, out
    print('bink_player.c passes under ASan and UBSan')
    if tsan_works():
        ok, out = run(work / 'real', 'thread')
        assert ok, out
        print('bink_player.c passes under TSan')
    else:
        print('TSan does not run here; skipped')
    for i, (name, changes) in enumerate(mutants.items()):
        where = work / f'mutant{i}'
        tree(where, changes)
        started = time.monotonic()
        ok, _ = run(where, timeout=20, extra=('-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-but-set-variable',
                                  '-Wno-unused-function', '-Wno-unused-label'))
        assert not ok, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name} ({time.monotonic() - started:.0f} s)')
finally:
    shutil.rmtree(work, ignore_errors=True)
print(f'PASS: the Bink player\'s queue, the DLLs\' part, the copy and the runtime\'s choice hold, '
      f'{len(mutants)} mutants fail them; the specs hand {77 - len(ours)} exports on to RAD and keep {len(ours)}')
