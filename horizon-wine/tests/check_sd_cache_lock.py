#!/usr/bin/env python3
"""Every take of the card cache's lock counted (source/sd_cache.c,
sd_lock_counted and the macros after it; wine_nx_sd_cache_report's
sd_lock_waits, sd_lock_ms, sd_held_ms, sd_held_max_us, sd_held_at).

tests/sd_cache_device.c's lock-counted test, built with the real clock
(SD_TEST_REAL_CLOCK): a stat waiting while another thread holds the lock is a
wait of its length, the hold is timed and named by the function that took it,
from a lock and from a trylock, the report starts the longest over, and a sleep
in a condition variable is no hold. Then the source: sd_cache_mutex is taken
raw nowhere but in the counting functions. Each mutant must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         '-pthread', '-Wno-deprecated-declarations', '-Wno-sign-compare', '-DSD_TEST_REAL_CLOCK']
SOURCES = ('sd_stat_cache.h', 'sd_cache.c', 'sd_read_cache.h', 'sd_write_buffer.h', 'config_json.h')
COUNTERS = ('sd_lock_taken', 'sd_lock_released', 'sd_lock_counted', 'sd_trylock_counted', 'sd_unlock_counted',
            'sd_cond_wait_counted')


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos]


def raw_outside(text):
    """Raw takes of the lock outside the counting functions."""
    for name in COUNTERS:
        text = text.replace(function(text, name), '')
    return re.findall(r'\(pthread_(?:mutex_lock|mutex_trylock|mutex_unlock|cond_wait)\)\(\s*[^)]*sd_cache_mutex',
                      text)


def tree(where, changes):
    (where / 'source').mkdir(parents=True)
    for name in SOURCES:
        text = (wine / 'source' / name).read_text()
        if name in changes:
            old, new = changes[name]
            assert text.count(old) == 1, (name, old)
            text = text.replace(old, new)
        (where / 'source' / name).write_text(text)
    shutil.copytree(wine / 'tests' / 'sd-cache-shims', where / 'tests' / 'sd-cache-shims')
    shutil.copy(wine / 'tests' / 'sd_cache_device.c', where / 'tests' / 'sd_cache_device.c')


def run(where, extra=()):
    tests = where / 'tests'
    built = subprocess.run([cc, *flags, *extra, '-I' + str(tests / 'sd-cache-shims'), str(tests / 'sd_cache_device.c'),
                            '-o', str(where / 'device')], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    result = subprocess.run([str(where / 'device'), 'lock-counted'], capture_output=True, text=True, timeout=120)
    return result.returncode == 0, result.stdout + result.stderr


sd_cache = (wine / 'source/sd_cache.c').read_text()
assert not raw_outside(sd_cache), raw_outside(sd_cache)
# The macros come before the first take of the lock.
assert sd_cache.index('#define pthread_mutex_lock( mutex ) sd_lock_counted(') < sd_cache.index('static void sd_cache_lock(void)')
assert raw_outside(sd_cache.replace('static void sd_cache_lock(void)\n{\n    pthread_mutex_lock( &sd_cache_mutex );',
                                    'static void sd_cache_lock(void)\n{\n    (pthread_mutex_lock)( &sd_cache_mutex );'))
print('sd_cache_mutex: taken raw only by the counting functions')

mutants = {
    'lock not counted': ('#define pthread_mutex_lock( mutex ) sd_lock_counted( mutex, __func__, __LINE__ )\n', ''),
    'unlock not counted': ('#define pthread_mutex_unlock( mutex ) sd_unlock_counted( mutex )\n', ''),
    'trylock not counted': ('#define pthread_mutex_trylock( mutex ) sd_trylock_counted( mutex, __func__, __LINE__ )\n', ''),
    'sleep counted as hold': ('    sd_lock_released();\n    ret = (pthread_cond_wait)( cond, mutex );\n    sd_lock_taken( func, line );\n',
                              '    ret = (pthread_cond_wait)( cond, mutex );\n'),
    'a stat past the count': ('    pthread_mutex_lock( &sd_cache_mutex );\n    if (sd_stat_lookup(',
                              '    (pthread_mutex_lock)( &sd_cache_mutex );\n    if (sd_stat_lookup('),
    'waits not timed': ('        __atomic_add_fetch( &wine_nx_sd_lock_wait_ns, armTicksToNs( armGetSystemTick() - start ), __ATOMIC_RELAXED );\n    }\n    sd_lock_taken',
                        '    }\n    sd_lock_taken'),
    'longest never starts over': ('unsigned long long held_max = __atomic_exchange_n( &sd_lock_held_max, 0, __ATOMIC_RELAXED );',
                                  'unsigned long long held_max = __atomic_load_n( &sd_lock_held_max, __ATOMIC_RELAXED );'),
    'where not kept': ('    __atomic_store_n( &sd_lock_held_max_func, sd_lock_func, __ATOMIC_RELAXED );\n', ''),
}

work = Path(tempfile.mkdtemp(prefix='sd-cache-lock-'))
try:
    tree(work / 'real', {})
    ok, out = run(work / 'real')
    print(out, end='')
    assert ok, 'the test fails on the source as it is'
    for i, (name, change) in enumerate(mutants.items()):
        where = work / f'mutant{i}'
        tree(where, {'sd_cache.c': change})
        ok, _ = run(where, ('-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-but-set-variable',
                            '-Wno-unused-function'))
        assert not ok, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('check_sd_cache_lock: ok')
