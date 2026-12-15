#!/usr/bin/env python3
"""Keepalive timing the console's socket service refuses (dlls/ntdll/unix/socket.c,
horizon_keepalive_timing_refused; from CorkDeck, LGPL-2.1).

With tcp-keepalive-tolerant (the default) a refused TCP_KEEPIDLE or
TCP_KEEPINTVL is not the program's failure: setsockopt(TCP_KEEPALIVE) and
SIO_KEEPALIVE_VALS succeed with SO_KEEPALIVE on and the service's own timing,
said once in the log. Any other refused option still fails as before, and
switched off the timing's refusal fails as before.

do_setsockopt and the helper are built on the host with a setsockopt that
refuses what the test says; SIO_KEEPALIVE_VALS must ask the helper for both
options. Each of a few mutants must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/socket.c').read_text()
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
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
typedef unsigned int NTSTATUS;
typedef void *HANDLE;
typedef struct { NTSTATUS Status; } IO_STATUS_BLOCK;
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER 0xc000000d
#define FALSE 0
static int refused_option, calls, said;
static int fake_setsockopt( int fd, int level, int option, const void *value, socklen_t len )
{
    (void)fd; (void)level; (void)value; (void)len;
    calls++;
    if (option == refused_option) { errno = EINVAL; return -1; }
    return 0;
}
#define setsockopt fake_setsockopt
static NTSTATUS server_get_unix_fd( HANDLE h, unsigned int access, int *fd, int *needs_close, void *type, void *opt )
{
    (void)h; (void)access; (void)type; (void)opt;
    *fd = 7; *needs_close = FALSE;
    return 0;
}
static NTSTATUS sock_errno_to_status( int err ) { return err == EINVAL ? STATUS_INVALID_PARAMETER : 1; }
void wine_nx_runtime_trace( const char *line ) __attribute__((weak));
void wine_nx_runtime_trace( const char *line )
{
    assert( strstr( line, "[NET] " ) );
    if (strstr( line, "keepalive" )) said++;
}
HELPER
int main(void)
{
    IO_STATUS_BLOCK io;
    int value = 30;

    refused_option = TCP_KEEPIDLE;
    io.Status = 99;
    assert( do_setsockopt( 0, &io, IPPROTO_TCP, TCP_KEEPIDLE, &value, sizeof(value) ) == STATUS_SUCCESS );
    assert( io.Status == STATUS_SUCCESS && said == 1 );
    refused_option = TCP_KEEPINTVL;
    assert( do_setsockopt( 0, &io, IPPROTO_TCP, TCP_KEEPINTVL, &value, sizeof(value) ) == STATUS_SUCCESS );
    assert( said == 1 );
    refused_option = TCP_NODELAY;
    assert( do_setsockopt( 0, &io, IPPROTO_TCP, TCP_NODELAY, &value, sizeof(value) ) == STATUS_INVALID_PARAMETER );
    refused_option = SO_KEEPALIVE;
    assert( do_setsockopt( 0, &io, SOL_SOCKET, SO_KEEPALIVE, &value, sizeof(value) ) == STATUS_INVALID_PARAMETER );
    refused_option = 0;
    assert( do_setsockopt( 0, &io, IPPROTO_TCP, TCP_KEEPIDLE, &value, sizeof(value) ) == STATUS_SUCCESS );
    errno = 0;
    refused_option = TCP_KEEPIDLE;
    wine_nx_tcp_keepalive_tolerant = 0;
    assert( do_setsockopt( 0, &io, IPPROTO_TCP, TCP_KEEPIDLE, &value, sizeof(value) ) == STATUS_INVALID_PARAMETER );
    assert( !horizon_keepalive_timing_refused( IPPROTO_TCP, TCP_KEEPINTVL ) );
    wine_nx_tcp_keepalive_tolerant = 1;
    errno = EINVAL;
    assert( horizon_keepalive_timing_refused( IPPROTO_TCP, TCP_KEEPINTVL ) && errno == EINVAL );
    assert( !horizon_keepalive_timing_refused( SOL_SOCKET, TCP_KEEPIDLE ) );
    assert( said == 1 && calls == 6 );
    puts( "Keepalive timing: a refusal is the service's, said once; other options and the switch off still fail" );
    return 0;
}
'''

work = Path(tempfile.mkdtemp(prefix='tcp-keepalive-'))


def run(name, text):
    switch = text[text.index('/* tcp-keepalive-tolerant in settings.json'):]
    switch = switch[:switch.index('#endif')]
    code = switch + block(text, 'static NTSTATUS do_setsockopt(')
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(harness.replace('HELPER', code))
    built = subprocess.run([cc, '-std=gnu11', '-D__SWITCH__', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-Wno-unused-variable',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


def wired(text):
    """SIO_KEEPALIVE_VALS asks the helper for both of its timing options."""
    case = text[text.index('        case IOCTL_AFD_WINE_KEEPALIVE_VALS:'):]
    case = case[:case.index('        case IOCTL_AFD_WINE_GETPEERNAME:')]
    return all(f'TCP_{name}, &{var}, sizeof(int) ) < 0\n#ifdef __SWITCH__\n'
               f'                    && !horizon_keepalive_timing_refused( IPPROTO_TCP, TCP_{name} )\n#endif\n'
               in case for name, var in (('KEEPIDLE', 'idle'), ('KEEPINTVL', 'interval')))


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert wired(source)
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
assert 'wine_nx_config_bool( &runtime_config, "tcp-keepalive-tolerant", 1 )' in runtime

mutants = {
    'switch ignored': ('    if (!wine_nx_tcp_keepalive_tolerant || level != IPPROTO_TCP) return 0;\n',
                       '    if (level != IPPROTO_TCP) return 0;\n'),
    'every TCP option let go': ('    if (option != TCP_KEEPIDLE && option != TCP_KEEPINTVL) return 0;\n', ''),
    'level not checked': ('    if (!wine_nx_tcp_keepalive_tolerant || level != IPPROTO_TCP) return 0;\n',
                          '    if (!wine_nx_tcp_keepalive_tolerant) return 0;\n'),
    'do_setsockopt does not ask': ('    if (ret && horizon_keepalive_timing_refused( level, option )) ret = 0;\n', ''),
    'said every time': ('    if (&wine_nx_runtime_trace && !__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED ))\n',
                        '    if (&wine_nx_runtime_trace)\n'),
    'off by default': ('int wine_nx_tcp_keepalive_tolerant = 1;', 'int wine_nx_tcp_keepalive_tolerant = 0;'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    result = run(name.replace(' ', '-'), source.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'SIO_KEEPALIVE_VALS idle not tolerated': ('                    && !horizon_keepalive_timing_refused( IPPROTO_TCP, TCP_KEEPIDLE )\n', ''),
    'SIO_KEEPALIVE_VALS interval not tolerated': ('                    && !horizon_keepalive_timing_refused( IPPROTO_TCP, TCP_KEEPINTVL )\n', ''),
}.items():
    assert source.count(old) == 1, name
    assert not wired(source.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
shutil.rmtree(work)
print('TCP keepalive tolerance check passed')
