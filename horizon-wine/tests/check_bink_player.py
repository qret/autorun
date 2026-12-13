#!/usr/bin/env python3
"""The fork's Bink player for DmC (dlls/binkw32, source/bink_unix.c).

Runs tests/bink_player.c, which drives the frame queue (bink_player.h) with a
decoder of its own, binkw32.dll's part between RAD and the runtime
(hybrid.h) with a RAD of its own, and the runtime's choice (bink_setup.h),
under ASan and UBSan and, where it works, TSan; then each mutant below, which
must fail it. The pictures FFmpeg decodes are checked against ffmpeg's own by
check_bink_corpus.py, which needs the game's movies and stays off this list.

The rest is read from the sources: binkw32.spec gives RAD's 77 exports by
their ordinals, each one either a thunk to the same export of RAD's DLL
(main.c) or ours; the runtime's call table is in the WoW64 list for
binkw32.dll; FFmpeg has the Bink decoder and demuxer; the module is in
fork-dlls; the loader finds it there; the runtime turns it on only for the
DLL it was made for, after the fork's modules are listed.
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
SOURCES = {'bink_player.h': wine / 'source/bink_player.h', 'bink_setup.h': wine / 'source/bink_setup.h',
           'hybrid.h': root / 'dlls/binkw32/hybrid.h', 'unixlib.h': root / 'dlls/binkw32/unixlib.h',
           'bink_player.c': wine / 'tests/bink_player.c'}


def text(path):
    return Path(path).read_text(encoding='utf-8')


def tree(where, changes):
    """The test's sources laid out as in the tree, with changes as {file: [(old, new)]}."""
    places = {'bink_player.h': 'horizon-wine/source', 'bink_setup.h': 'horizon-wine/source',
              'hybrid.h': 'dlls/binkw32', 'unixlib.h': 'dlls/binkw32', 'bink_player.c': 'horizon-wine/tests'}
    for name, source in SOURCES.items():
        body = text(source)
        for old, new in changes.get(name, ()):
            assert body.count(old) == 1, (name, old)
            body = body.replace(old, new)
        folder = where / places[name]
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

spec = [line for line in text(root / 'dlls/binkw32/binkw32.spec').splitlines() if line and not line.startswith('#')]
main = text(root / 'dlls/binkw32/main.c')
names = re.search(r'static const char \*const rad_names\[77\] =\s*\{(.*?)\};', main, re.S)
assert names, 'main.c: rad_names'
names = re.findall(r'"([^"]+)"', names.group(1))
assert len(spec) == 77 and len(names) == 77, (len(spec), len(names))
ours = {}
for index, line in enumerate(spec):
    m = re.fullmatch(r'(\d+) stdcall -norelay _(\w+)@(\d+)\(([a-z ]*)\) (\w+)', line)
    assert m, line
    ordinal, name, size, args, target = int(m[1]), m[2], int(m[3]), m[4].split(), m[5]
    assert ordinal == index + 1 and names[index] == f'_{name}@{size}' and len(args) * 4 == size, line
    if target == 'thunk_' + name:
        assert f'THUNK( {name}, {size}, {index} )' in main, f'no thunk to RAD\'s {name} at {index}'
    else:
        assert target == 'hybrid_' + name, line
        ours[name] = index
assert sorted(ours) == ['BinkClose', 'BinkDoFrame', 'BinkGetRects', 'BinkOpen', 'BinkRegisterFrameBuffers'], ours
assert len(re.findall(r'^THUNK\( ', main, re.M)) == 72
for define, name in (('RAD_CLOSE', 'BinkClose'), ('RAD_DOFRAME', 'BinkDoFrame'), ('RAD_GETRECTS', 'BinkGetRects'),
                     ('RAD_OPEN', 'BinkOpen'), ('RAD_REGISTERFRAMEBUFFERS', 'BinkRegisterFrameBuffers'),
                     ('RAD_SETVIDEOONOFF', 'BinkSetVideoOnOff')):
    m = re.search(rf'#define {define} +(\d+)', main)
    assert m and names[int(m[1])].startswith(f'_{name}@'), define
# Without RAD's DLL, or with one missing an export, ours refuses to load and
# says why: it has nothing to hand the calls on to. The runtime turns it on
# only once the copy is written (runtime_bink_prepare).
assert 'missing++' in main and 'return FALSE' in main and 'reason=rad-version' in main

virtual = text(root / 'dlls/ntdll/unix/virtual.c')
wow64 = virtual[virtual.index('wine_nx_static_wow64_unix_libs[]'):]
wow64 = wow64[:wow64.index('};')]
assert '{ "binkw32.dll", wine_nx_bink_unix_funcs, &wine_nx_bink_unix_count }' in wow64
native = virtual[virtual.index('wine_nx_static_unix_libs[]'):]
assert 'binkw32' not in native[:native.index('};')], 'binkw32.dll is a 32-bit module only'
unix = text(wine / 'source/bink_unix.c')
assert 'C_ASSERT( sizeof(wine_nx_bink_unix_funcs) / sizeof(wine_nx_bink_unix_funcs[0]) == bink_call_count );' in unix

media = text(wine / 'cmake/Media.cmake')
assert re.search(r'--enable-decoder=[\w,]*\bbink\b', media) and re.search(r'--enable-demuxer=[\w,]*\bbink\b', media)
assert 'target_sources(wine-nx-runtime PRIVATE source/bink_unix.c)' in media
assert 'set_source_files_properties(source/bink_unix.c PROPERTIES COMPILE_DEFINITIONS WINE_UNIX_LIB)' in media
assert 'COPYING.LGPLv2.1' in media and '--enable-gpl' not in media and '--enable-nonfree' not in media

fork = text(wine / 'tools/build-fork-dlls.sh')
assert '\nsyswow64:dlls/binkw32/i386-windows/binkw32.dll:"' in fork
configure_ac = text(root / 'configure.ac')
assert 'enable_binkw32=${enable_binkw32:-i386}' in configure_ac and 'WINE_CONFIG_MAKEFILE(dlls/binkw32)' in configure_ac
configure = text(root / 'configure')
assert 'enable_binkw32=${enable_binkw32:-i386}' in configure and 'wine_fn_config_makefile dlls/binkw32 enable_binkw32' in configure

loader = text(root / 'dlls/ntdll/unix/loader.c')
assert re.search(r'int index = horizon_fork_dlls_find\( &horizon_fork_dlls, WINE_NX_RUNTIME_WINDOWS, ptr \);\s*char \*fork;',
                 loader), 'find_builtin_dll does not look in fork-dlls'

runtime = text(wine / 'source/runtime.c')
prepare = runtime.index('    runtime_fork_dlls_prepare( runtime_fork_dlls && runtime_fork_game')
assert runtime.index('    runtime_bink_prepare( target, target_machine );', prepare) - prepare < 300
assert runtime.index('    runtime_bink_prepare( target, target_machine );') < runtime.index('wine_nx_runtime_platform_init();')
body = runtime[runtime.index('static void runtime_bink_prepare('):]
body = body[:body.index('\n}\n')]
for needle in ('machine != IMAGE_FILE_MACHINE_I386', 'no-bink-player.txt', 'sha256CalculateHash',
               'runtime_fork_dll_index( BINK_SETUP_MODULE ) >= 0', 'setenv( "WINEDLLOVERRIDES"',
               '[BINK] player=on', '[BINK] player=off', '[BINK] fallback reason=rad-version'):
    assert needle in body, needle
assert 'launcher_kv_get( &kv, "bink-player"' in runtime and 'static int runtime_bink_player = 1;' in runtime
for needle in ('[BINK] open ', '[BINK] fallback ', '"stats-end" : "stats"', '[BINK] bench '):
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
        '!fb->FrameNum ? 1 : 0', '0 ? 1 : 0')]},
    'BinkGetRects says RAD\'s, not ours': {'hybrid.h': [(
        '    return fresh ? (rad > 0 ? rad : 1) : 0;', '    return rad;')]},
    'RAD\'s video left on': {'hybrid.h': [('    h->video_off( bink );\n', '')]},
    'RAD\'s own buffers taken': {'hybrid.h': [(
        '    if (!(flags & BINK_NOFRAMEBUFFERS))', '    if (0)')]},
    'another binkw32.dll taken': {'bink_setup.h': [(
        '    if (!sha256 || !bink_setup_known( sha256 )) return BINK_SETUP_VERSION;', '')]},
    'an override of the game\'s replaced': {'bink_setup.h': [(
        '(p[7] == \'=\' || p[7] == \',\' || p[7] == \'.\')) return 0;', '0) return 0;')]},
}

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
print(f'PASS: the Bink player\'s queue, binkw32.dll\'s part and the runtime\'s choice hold, '
      f'{len(mutants)} mutants fail them; the spec forwards {77 - len(ours)} exports to RAD and keeps {len(ours)}')
