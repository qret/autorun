#!/usr/bin/env python3
"""Reading the card ahead in the background (source/sd_read_cache.h,
sd_cache.c: sd_cache_ahead_plan, sd_ahead_main): its tests, then mutants that
must fail.

tests/sd_cache_device.c drives the device over a card in memory: a file read
in order 0.6 MB at a time is fetched ahead by the cache's thread, so the
reads ask the card for nothing (ahead-in-order); a read at bytes the thread
has out waits for them (ahead-wait); a close waits for the thread's request
before libnx ends the file (ahead-close); a write while the request is out
throws it away (ahead-write); reads here and there and sd-readahead false read
nothing ahead (ahead-random, ahead-off); and readers, a writer and a close
together keep every byte right (ahead-stress). The fills and races the cache
had before are run again with it (large-in-order ... stress), and a mutant is
the source with one safeguard taken out, built and run like the real one.
Built with AddressSanitizer, and the races once more with ThreadSanitizer when
the compiler has it. The first refusals of a read at an offset are said in
the log with the card's answer, a few a run (pread), with mutants too; so are
appends held for a file open once (append-held)."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fno-omit-frame-pointer', '-pthread',
         '-Wno-deprecated-declarations', '-Wno-sign-compare']
AHEAD_TESTS = ('ahead-in-order', 'ahead-wait', 'ahead-close', 'ahead-write', 'ahead-reader-out', 'ahead-random',
               'ahead-off', 'ahead-stress')
OLD_TESTS = ('append-held', 'large-in-order', 'end-in-order', 'pread', 'fill-unlocked', 'write-during-fill', 'close-during-fill',
             'same-chunk-twice', 'pool-bound', 'flying-counted', 'parallel', 'stress')
SOURCES = ('sd_stat_cache.h', 'sd_cache.c', 'sd_read_cache.h', 'sd_write_buffer.h', 'config_json.h')


def tree(where, changes):
    """A copy of what the tests include, with changes as {file: [(old, new)]}."""
    (where / 'source').mkdir(parents=True)
    for name in SOURCES:
        text = (wine / 'source' / name).read_text()
        for old, new in changes.get(name, ()):
            assert text.count(old) == 1, (name, old)
            text = text.replace(old, new)
        (where / 'source' / name).write_text(text)
    shutil.copytree(wine / 'tests' / 'sd-cache-shims', where / 'tests' / 'sd-cache-shims')
    shutil.copy(wine / 'tests' / 'sd_cache_device.c', where / 'tests' / 'sd_cache_device.c')


def build(where, sanitizer, extra=()):
    tests = where / 'tests'
    out = where / ('device-' + sanitizer)
    built = subprocess.run([cc, *flags, '-fsanitize=' + sanitizer, *extra, '-I' + str(tests / 'sd-cache-shims'),
                            str(tests / 'sd_cache_device.c'), '-o', str(out)], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return out


def run(where, extra=(), names=AHEAD_TESTS + OLD_TESTS, sanitizer='address,undefined'):
    """Whether every test passed, and what they printed."""
    device = build(where, sanitizer, extra)
    out = []
    ok = True
    for name in names:
        try:
            result = subprocess.run([str(device), name], capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            out.append(f'{name}: timed out\n')
            ok = False
            continue
        out.append(result.stdout)
        if result.returncode:
            out.append(result.stderr[-2000:])
        ok = ok and result.returncode == 0
    return ok, ''.join(out)


def tsan_works():
    probe = Path(tempfile.mkdtemp(prefix='sd-readahead-tsan-'))
    try:
        (probe / 'p.c').write_text('int main(void) { return 0; }\n')
        built = subprocess.run([cc, '-fsanitize=thread', str(probe / 'p.c'), '-o', str(probe / 'p')],
                               capture_output=True, text=True)
        return built.returncode == 0 and subprocess.run([str(probe / 'p')], capture_output=True).returncode == 0
    finally:
        shutil.rmtree(probe, ignore_errors=True)


mutants = {
    'no wait for the thread\'s bytes': {'sd_read_cache.h': [(
        '            if (lock && lock->wait && file->ahead_to && at >= file->ahead_at && at < file->ahead_to)',
        '            if (0)')]},
    'a close does not wait for the request': {'sd_cache.c': [(
        '    while (sd_ahead_key == fd) pthread_cond_wait( &sd_ahead_done, &sd_cache_mutex );\n', '')]},
    'a queued file not kept for the thread': {'sd_cache.c': [(
        '    file->busy++;\n    file->ahead_queued = 1;', '    file->ahead_queued = 1;')]},
    'the generation taken after the request': {'sd_cache.c': [
        ('    generation = file->generation;\n    file->ahead_at = start;', '    file->ahead_at = start;'),
        ('    sd_ahead_key = NULL;\n    file->ahead_at = file->ahead_to = 0;',
         '    sd_ahead_key = NULL;\n    generation = file->generation;\n    file->ahead_at = file->ahead_to = 0;')]},
    'read ahead out of order': {'sd_read_cache.h': [(
        'if (!depth || most <= SD_CACHE_CHUNK || file->window < most ||', 'if (!depth || most <= SD_CACHE_CHUNK ||')]},
    'one run ahead only': {'sd_cache.c': [(
        'static unsigned int sd_ahead_depth = 2;', 'static unsigned int sd_ahead_depth = 1;')]},
    'large reads not through the cache': {'sd_cache.c': [(
        '(len < sd_cache_most( &sd_cache_pool ) || sd_ahead_large( len ))', 'len < sd_cache_most( &sd_cache_pool )')]},
    'sd-readahead false ignored': {'sd_cache.c': [(
        '    return sd_ahead_mode > 0 && sd_cache_positional && len <= SD_CACHE_AHEAD_MOST &&',
        '    return sd_cache_positional && len <= SD_CACHE_AHEAD_MOST &&')]},
    'the thread asks again what a reader has out': {'sd_read_cache.h': [(
        '        if (file->fill_to && at >= file->fill_at && at < file->fill_to)\n',
        '        if (0)\n')]},
    'refused reads at an offset not said': {'sd_cache.c': [(
        '    if (n > SD_READ_AT_NOTES) return;', '    if (n) return;')]},
    'every refused read said': {'sd_cache.c': [(
        '    if (n > SD_READ_AT_NOTES) return;', '    if (!n) return;')]},
    'the card\'s answer not said': {'sd_cache.c': [(
        'who, (unsigned int)rc, size, offset, buf,', 'who, 0u, size, offset, buf,')]},
    'appends not held': {'sd_cache.c': [(
        'if (sd_write_hold && !file->shared && (!file->append || sd_write_append))',
        'if (sd_write_hold && !file->shared && !file->append)')]},
    'sd-write-append false ignored': {'sd_cache.c': [(
        'if (sd_write_hold && !file->shared && (!file->append || sd_write_append))',
        'if (sd_write_hold && !file->shared)')]},
    'an append held at the position': {'sd_cache.c': [(
        'at = file->append && wb && wb->len ? wb->start + (long long)wb->len : sd_write_position( wb, card );',
        'at = sd_write_position( wb, card );')]},
    'an append started at the position': {'sd_cache.c': [(
        'file->append ? sd_cache_card_size( r, fd ) : sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );',
        'sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );')]},
    'the pool\'s limit ignored by the thread': {'sd_read_cache.h': [(
        '        while (pool->used + pool->flying + need > pool->max && (old = sd_cache_oldest( pool )))',
        '        while (pool->used + need > pool->max && (old = sd_cache_oldest( pool )))')]},
}

work = Path(tempfile.mkdtemp(prefix='sd-readahead-'))
try:
    tree(work / 'real', {})
    ok, out = run(work / 'real')
    print(out, end='')
    assert ok, 'the tests fail on the source as it is'
    if tsan_works():
        # The stress tests race on the card in memory itself (a writer puts
        # bytes back while readers copy them), which is the test's own doing.
        for i in range(3):
            ok, out = run(work / 'real', ('-g',), names=('ahead-in-order', 'ahead-wait', 'ahead-close',
                                                         'ahead-write', 'ahead-reader-out'), sanitizer='thread')
            assert ok, 'ThreadSanitizer: ' + out
        print('ThreadSanitizer: the races of the thread ran three times without a report')
    else:
        print('ThreadSanitizer: not with this compiler, skipped')
    for i, (name, changes) in enumerate(mutants.items()):
        where = work / f'mutant{i}'
        tree(where, changes)
        # A mutant may leave a parameter or variable it no longer uses.
        ok, _ = run(where, ('-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-but-set-variable',
                            '-Wno-unused-function'))
        assert not ok, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('check_sd_readahead: ok')
