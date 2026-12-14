#!/usr/bin/env python3
"""AFD_POLL's timeout in poll()'s milliseconds (dlls/ntdll/unix/horizon.c,
horizon_afd_poll_timeout_ms; from CorkDeck, LGPL-2.1).

The timeout is NT time in 100 ns ticks: negative is relative, positive an
absolute system time. With afd-poll-timeout-exact (the default) a part of a
millisecond waits a whole one, so a select() of a few hundred microseconds in
a loop sleeps instead of spinning, and an absolute timeout waits until then;
the first such timeout is said once in the log. Switched off, the timeout is
what it was before: truncated, an absolute one polled once.

The helper is built on the host with a clock the test sets; the poll must
take its timeout from it. Each of a few mutants must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def block(text, marker):
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef union { long long QuadPart; } LARGE_INTEGER;
static long long clock_now;
static int said;
static void NtQuerySystemTime( LARGE_INTEGER *now ) { now->QuadPart = clock_now; }
static void wine_nx_runtime_trace( const char *line )
{
    assert( strstr( line, "[NET] AFD_POLL: " ) && strstr( line, "(afd-poll-timeout-exact)" ) );
    said++;
}
#define horizon_trace(...) ((void)0)
static int wine_nx_afd_poll_timeout_exact = 1;
HELPER
int main(void)
{
    const long long infinite = 0x7fffffffffffffffLL, most = -0x7fffffffffffffffLL - 1;

    assert( horizon_afd_poll_timeout_ms( infinite ) == -1 );
    assert( horizon_afd_poll_timeout_ms( 0 ) == 0 );
    assert( !said );
    assert( horizon_afd_poll_timeout_ms( -1 ) == 1 );
    assert( said == 1 );
    assert( horizon_afd_poll_timeout_ms( -5000 ) == 1 );
    assert( horizon_afd_poll_timeout_ms( -10000 ) == 1 );
    assert( horizon_afd_poll_timeout_ms( -10001 ) == 2 );
    assert( horizon_afd_poll_timeout_ms( -160000 ) == 16 );
    assert( horizon_afd_poll_timeout_ms( most ) == 0x7fffffff );
    clock_now = 132000000000000000LL;
    assert( horizon_afd_poll_timeout_ms( clock_now + 25000 ) == 3 );
    assert( horizon_afd_poll_timeout_ms( clock_now + 30000 ) == 3 );
    assert( horizon_afd_poll_timeout_ms( clock_now ) == 0 );
    assert( horizon_afd_poll_timeout_ms( clock_now - 1 ) == 0 );
    assert( said == 1 );

    wine_nx_afd_poll_timeout_exact = 0;
    assert( horizon_afd_poll_timeout_ms( infinite ) == -1 );
    assert( horizon_afd_poll_timeout_ms( -5000 ) == 0 );
    assert( horizon_afd_poll_timeout_ms( -10000 ) == 1 );
    assert( horizon_afd_poll_timeout_ms( -19999 ) == 1 );
    assert( horizon_afd_poll_timeout_ms( clock_now + 25000 ) == 0 );
    assert( horizon_afd_poll_timeout_ms( most ) == 0x7fffffff );
    assert( said == 1 );
    puts( "AFD_POLL timeout: rounded up to 1 ms, absolute waits until then, said once; off as before" );
    return 0;
}
'''

work = Path(tempfile.mkdtemp(prefix='afd-poll-timeout-'))


def run(name, text):
    helper = block(text, 'static int horizon_afd_poll_timeout_ms(')
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(harness.replace('HELPER', helper))
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


def wired(text):
    """The poll takes its timeout from the helper, nothing else; the switch is on by default."""
    poll = block(text, 'static unsigned int horizon_sock_ioctl_poll(')
    return (poll.count('timeout_ms = horizon_afd_poll_timeout_ms( timeout );') == 1 and
            poll.count('timeout_ms =') == 1 and
            'int wine_nx_afd_poll_timeout_exact = 1;' in text)


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert wired(source)
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
assert 'wine_nx_config_bool( &runtime_config, "afd-poll-timeout-exact", 1 )' in runtime

mutants = {
    'not rounded up': ('ms = ticks / 10000 + (ticks % 10000 != 0);', 'ms = ticks / 10000;'),
    'absolute polled once': ('            if (now.QuadPart >= timeout) return 0;\n',
                             '            if (now.QuadPart >= timeout || 1) return 0;\n'),
    'most negative overflows': ('(unsigned long long)(-(timeout + 1)) + 1 : 0;', '(unsigned long long)(-timeout) : 0;'),
    'switch ignored': ('    if (!wine_nx_afd_poll_timeout_exact)\n', '    if (0)\n'),
    'said every time': ('(timeout > 0 || ticks % 10000) && !__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED )',
                        '(timeout > 0 || ticks % 10000)'),
    'off rounds too': ('        ms = ticks / 10000;\n    }', '        ms = (ticks + 9999) / 10000;\n    }'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    result = run(name.replace(' ', '-'), source.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'poll keeps its own sum': ('    timeout_ms = horizon_afd_poll_timeout_ms( timeout );\n',
                               '    timeout_ms = timeout < 0 ? (int)(-timeout / 10000) : -1;\n'),
    'off by default': ('int wine_nx_afd_poll_timeout_exact = 1;', 'int wine_nx_afd_poll_timeout_exact = 0;'),
}.items():
    assert source.count(old) == 1, name
    assert not wired(source.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
shutil.rmtree(work)
print('AFD_POLL timeout check passed')
