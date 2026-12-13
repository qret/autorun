#!/usr/bin/env python3
"""Our Bink player (source/bink_unix.c) against real movies: every frame of every
file through the calls binkw32.dll makes must hash as ffmpeg -f framemd5 does
from the same FFmpeg (7.1.5, the runtime's), and the game's jumps must give the
same frames (tests/bink_corpus.c). Needs a host build of FFmpeg with its ffmpeg
program and the movies, so it is not part of check-runtime-console.sh, which
runs check_bink_player.py instead.

  python3 check_bink_corpus.py --ffmpeg PREFIX [--asan] [--jobs N] [--mutants N] MOVIE_OR_FOLDER...

--mutants N builds each mutant below in place of the real source and runs it
on the first N movies: every one must fail there.

PREFIX holds include/, lib/ and bin/ffmpeg (make install of a host build:
configure --disable-autodetect --enable-static --enable-pthreads)."""
import argparse
import atexit
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument('--ffmpeg', required=True)
parser.add_argument('--asan', action='store_true')
parser.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
parser.add_argument('--mutants', type=int, default=0, help='run the mutants on the first N movies instead')
parser.add_argument('paths', nargs='+')
args = parser.parse_args()
prefix = Path(args.ffmpeg)

files = []
for path in map(Path, args.paths):
    files += sorted(path.glob('*.bik')) if path.is_dir() else [path]
if not files:
    sys.exit('no movies')

MUTANTS = {
    'Cr and Cb swapped': ('    static const unsigned int order[3] = { 0, 2, 1 };',
                          '    static const unsigned int order[3] = { 0, 1, 2 };'),
    'frames numbered from 0': ('        number = s->packet->pts + 1;', '        number = s->packet->pts;'),
    'no seek on a rewind': ('    if (av_seek_frame( s->format, s->video, 0, AVSEEK_FLAG_BACKWARD ) < 0) return -1;\n', ''),
}
tmp = Path(tempfile.mkdtemp(prefix='bink-corpus.'))
atexit.register(shutil.rmtree, tmp, ignore_errors=True)
binary = tmp / 'bink_corpus'
flags = ['-std=gnu11', '-O2', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-pthread',
         '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64', f'-I{root}/include', f'-I{prefix}/include']
if args.asan:
    flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']


def build(source, out):
    subprocess.run(['cc', *flags, f'-I{root}/horizon-wine/source', str(source),
                    str(root / 'horizon-wine/tests/bink_corpus.c'),
                    f'{prefix}/lib/libavformat.a', f'{prefix}/lib/libavcodec.a',
                    f'{prefix}/lib/libswresample.a', f'{prefix}/lib/libavutil.a',
                    '-lm', '-o', str(out)], check=True)


build(root / 'horizon-wine/source/bink_unix.c', binary)


def reference(path):
    out = subprocess.run([str(prefix / 'bin/ffmpeg'), '-nostdin', '-v', 'error', '-i', str(path), '-map', '0:v:0',
                          '-fps_mode', 'passthrough', '-pix_fmt', 'yuv420p', '-f', 'framemd5', '-'],
                         check=True, capture_output=True, text=True).stdout
    return [line.split(',')[-1].strip() for line in out.splitlines() if line and not line.startswith('#')]


def ours(path, program=None):
    run = subprocess.run([str(program or binary), str(path)], capture_output=True, text=True)
    hashes = [line.rsplit(' ', 1)[1] for line in run.stdout.splitlines()]
    return run.returncode, hashes, run.stderr


def check(path):
    start = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        want, got = pool.submit(reference, path), pool.submit(ours, path)
        want, (status, hashes, log) = want.result(), got.result()
    if status:
        return path, False, f'exit {status}: ' + log.strip().splitlines()[-1] if log.strip() else f'exit {status}', 0, log
    if hashes != want:
        first = next((i for i, (a, b) in enumerate(zip(hashes, want)) if a != b), min(len(hashes), len(want)))
        return path, False, f'frame {first + 1} differs ({len(hashes)} frames, ffmpeg {len(want)})', len(want), log
    return path, True, f'{len(want)} frames in {time.monotonic() - start:.1f}s', len(want), log


if args.mutants:
    unix = (root / 'horizon-wine/source/bink_unix.c').read_text()
    unix = unix.replace('#include "../../dlls/binkw32/unixlib.h"', f'#include "{root}/dlls/binkw32/unixlib.h"')
    source = tmp / 'bink_unix_mutant.c'
    for name, (old, new) in MUTANTS.items():
        assert unix.count(old) == 1, old
        source.write_text(unix.replace(old, new))
        build(source, tmp / 'mutant')
        caught = 0
        for path in files[:args.mutants]:
            want, (status, hashes, _) = reference(path), ours(path, tmp / 'mutant')
            caught += bool(status or hashes != want)
        assert caught == len(files[:args.mutants]), f'mutant survived on {len(files[:args.mutants]) - caught}: {name}'
        print(f'mutant fails as it should on all {caught} movies: {name}', flush=True)
    print(f'PASS: {len(MUTANTS)} mutants fail on the first {args.mutants} movies')
    sys.exit(0)

failed, frames = 0, 0
with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs // 2)) as pool:
    for path, ok, what, count, log in pool.map(check, files):
        frames += count
        if not ok:
            failed += 1
        bench = [line for line in log.splitlines() if line.startswith('[BINK] bench')]
        print(f'{"ok  " if ok else "FAIL"} {path.name}: {what}' + (f' | {bench[0][13:]}' if bench and not ok else ''),
              flush=True)
print(f'{"FAIL" if failed else "PASS"}: {len(files) - failed} of {len(files)} movies, {frames} frames, '
      f'match ffmpeg framemd5 and the walk{" (ASan, UBSan)" if args.asan else ""}')
sys.exit(1 if failed else 0)
