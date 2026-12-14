#!/usr/bin/env python3
"""Run the Horizon server's socket bind and setsockopt ioctls against real host
sockets.

Fallout New Vegas ships GOG Galaxy, whose RakNet sets five socket options and
then binds. The server implemented none of them, so each returned
STATUS_NOT_IMPLEMENTED (build 110 log) and Galaxy tore its RakNet instance down
mid-startup. Bind must behave as wineserver's IOCTL_AFD_BIND does: reply with
the address the socket ended up on, keeping the requested address with the port
the kernel chose, and refuse a second bind with STATUS_ADDRESS_ALREADY_ASSOCIATED.

SO_EXCLUSIVEADDRUSE is kept as server/sock.c keeps it, against SO_REUSEADDR
both ways (a Steam emulator's LAN socket gave up on WSAEOPNOTSUPP), and
socket.c lets a multicast option the socket service refuses go. Mutants of the
source must fail."""
from pathlib import Path
import re
import socket
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
original = (root / 'dlls/ntdll/unix/horizon.c').read_text()
socket_c = (root / 'dlls/ntdll/unix/socket.c').read_text()
source = original
sockaddr_header = (root / 'dlls/ntdll/unix/horizon_sockaddr.h').read_text()


def fixture_for(source):
    def block(marker):
        start = source.index(marker)
        end = source.index('{', start) + 1
        depth = 1
        while depth:
            depth += (source[end] == '{') - (source[end] == '}')
            end += 1
        return source[start:end]

    defines = '\n'.join(line for line in source.splitlines()
                        if re.match(r'#define HORIZON_(STATUS_|WS_AF_INET6?\b|IOCTL_AFD_(BIND|WINE_SET_|WINE_GET_SO_EXCLUSIVE))', line))
    return FIXTURE.replace('DEFINES', defines).replace('BLOCKS', '\n'.join(block(m) for m in BLOCKS))


def block(marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


BLOCKS = ('static unsigned int horizon_sock_errno_status(', 'static unsigned int horizon_ws_sockaddr_to_unix_for(',
          'static unsigned int horizon_ws_sockaddr_to_unix(', 'static unsigned int horizon_ws_sockaddr_from_unix_as(',
          'static unsigned int horizon_sock_ioctl_bind(', 'static int horizon_sock_exclusive(',
          'static void horizon_sock_set_reuseaddr(', 'static unsigned int horizon_sock_ioctl_exclusive(',
          'static unsigned int horizon_sock_ioctl_setsockopt(')

FIXTURE = f'''
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
DEFINES

static void horizon_trace( const char *format, ... ) {{ (void)format; }}

{sockaddr_header}

/* One socket stands in for the server's object table. */
struct horizon_server_object {{ int file_fd; int sock_bound; int sock_family; int sock_reuseaddr, sock_exclusive; }};
static struct horizon_server_object test_socket = {{ -1, 0, 0, 0, 0 }};
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;

static unsigned int horizon_server_find_sock_locked( unsigned int handle,
                                                     struct horizon_server_object **object )
{{
    *object = NULL;
    if (handle != 1) return HORIZON_STATUS_INVALID_HANDLE;
    *object = &test_socket;
    return HORIZON_STATUS_SUCCESS;
}}

static unsigned int horizon_server_get_sock_fd( unsigned int handle, int *fd, int *nonblocking )
{{
    struct horizon_server_object *object;
    unsigned int status = horizon_server_find_sock_locked( handle, &object );

    if (status) return status;
    if (object->file_fd == -1) return HORIZON_STATUS_INVALID_HANDLE;
    *fd = object->file_fd;
    if (nonblocking) *nonblocking = 0;
    return HORIZON_STATUS_SUCCESS;
}}

BLOCKS

/* A Windows sockaddr_in: 16-bit family, port and address in network order. */
static void ws_addr( unsigned char *params, unsigned short family, unsigned short port,
                     const char *address )
{{
    struct in_addr in;

    memset( params, 0, 20 );
    memcpy( params + 4, &family, sizeof(family) );
    port = htons( port );
    memcpy( params + 6, &port, sizeof(port) );
    inet_aton( address, &in );
    memcpy( params + 8, &in, sizeof(in) );
}}

static unsigned int reply_port( const unsigned char *out )
{{
    unsigned short port;
    memcpy( &port, out + 2, sizeof(port) );
    return ntohs( port );
}}

int main( void )
{{
    unsigned char params[20], out[16];
    unsigned int out_size, status, bound_port;
    int value, second;
    struct linger linger_value;
    socklen_t len;

    test_socket.file_fd = socket( AF_INET, SOCK_DGRAM, 0 );

    /* Options come before the bind, the order RakNet uses. */
    value = 1;
    printf( "broadcast %08x\\n",
            horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_BROADCAST, 1,
                                           (unsigned char *)&value, sizeof(value) ) );
    len = sizeof(value); value = 0;
    getsockopt( test_socket.file_fd, SOL_SOCKET, SO_BROADCAST, &value, &len );
    printf( "broadcast-value %d\\n", value != 0 );

    value = 65536;
    printf( "rcvbuf %08x\\n",
            horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_RCVBUF, 1,
                                           (unsigned char *)&value, sizeof(value) ) );
    printf( "sndbuf %08x\\n",
            horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_SNDBUF, 1,
                                           (unsigned char *)&value, sizeof(value) ) );

    /* Windows LINGER is two 16-bit fields where BSD has two ints. */
    {{
        unsigned short linger_params[2] = {{ 1, 7 }};
        printf( "linger %08x\\n",
                horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_LINGER, 1,
                                               (unsigned char *)linger_params, sizeof(linger_params) ) );
    }}
    len = sizeof(linger_value);
    memset( &linger_value, 0, sizeof(linger_value) );
    getsockopt( test_socket.file_fd, SOL_SOCKET, SO_LINGER, &linger_value, &len );
    printf( "linger-value %d %d\\n", (int)linger_value.l_onoff, (int)linger_value.l_linger );

    value = 1;
    printf( "hdrincl %08x\\n",
            horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_IP_HDRINCL, 1,
                                           (unsigned char *)&value, sizeof(value) ) );
    value = 0;
    printf( "short-option %08x\\n",
            horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_RCVBUF, 1,
                                           (unsigned char *)&value, 2 ) );

    /* Port 0: the kernel picks one, and the reply carries it. */
    ws_addr( params, HORIZON_WS_AF_INET, 0, "127.0.0.1" );
    out_size = 0;
    status = horizon_sock_ioctl_bind( 1, params, sizeof(params), out, sizeof(out), &out_size );
    bound_port = reply_port( out );
    printf( "bind %08x size=%u port=%u ip=%u.%u.%u.%u\\n", status, out_size, bound_port,
            out[4], out[5], out[6], out[7] );

    /* Windows refuses a second bind on the same socket. */
    ws_addr( params, HORIZON_WS_AF_INET, 0, "127.0.0.1" );
    out_size = 0;
    printf( "rebind %08x\\n",
            horizon_sock_ioctl_bind( 1, params, sizeof(params), out, sizeof(out), &out_size ) );

    /* A port already in use, on a second socket. */
    second = socket( AF_INET, SOCK_DGRAM, 0 );
    test_socket.file_fd = second;
    test_socket.sock_bound = 0;
    ws_addr( params, HORIZON_WS_AF_INET, (unsigned short)bound_port, "127.0.0.1" );
    out_size = 0;
    printf( "busy %08x\\n",
            horizon_sock_ioctl_bind( 1, params, sizeof(params), out, sizeof(out), &out_size ) );

    /* A family no socket has, and a payload without an address. */
    ws_addr( params, 99, 0, "127.0.0.1" );
    out_size = 0;
    printf( "family %08x\\n",
            horizon_sock_ioctl_bind( 1, params, sizeof(params), out, sizeof(out), &out_size ) );

    /* An IPv6 socket, an IPv4 one underneath: :: binds any address and is
     * reported back as IPv6; an address with no IPv4 behind it is not local. */
    {{
        unsigned char params6[4 + 28], out6[28];
        static const unsigned char zero16[16];

        close( second );
        second = socket( AF_INET, SOCK_DGRAM, 0 );
        test_socket.file_fd = second;
        test_socket.sock_bound = 0;
        test_socket.sock_family = 23;
        memset( params6, 0, sizeof(params6) );
        params6[4] = 23;
        out_size = 0;
        status = horizon_sock_ioctl_bind( 1, params6, sizeof(params6), out6, sizeof(out6), &out_size );
        printf( "bind6 %08x size=%u family=%u port=%u any=%d\\n", status, out_size, out6[0],
                (out6[2] << 8) | out6[3], !memcmp( out6 + 8, zero16, 16 ) );
        params6[4 + 8] = 0xfe; params6[4 + 9] = 0x80; params6[4 + 23] = 1;
        test_socket.sock_bound = 0;
        out_size = 0;
        printf( "bind6-v6-only-address %08x\\n",
                horizon_sock_ioctl_bind( 1, params6, sizeof(params6), out6, sizeof(out6), &out_size ) );
        /* The rest on a fresh IPv4 socket. */
        close( second );
        second = socket( AF_INET, SOCK_DGRAM, 0 );
        test_socket.file_fd = second;
        test_socket.sock_bound = 0;
        test_socket.sock_family = 0;
    }}
    ws_addr( params, HORIZON_WS_AF_INET, 0, "127.0.0.1" );
    out_size = 0;
    printf( "short %08x\\n", horizon_sock_ioctl_bind( 1, params, 8, out, sizeof(out), &out_size ) );

    /* No room for the address is not a failure: the socket is still bound. */
    out_size = 0;
    status = horizon_sock_ioctl_bind( 1, params, sizeof(params), out, 0, &out_size );
    printf( "no-room %08x size=%u\\n", status, out_size );

    close( second );

    /* SO_EXCLUSIVEADDRUSE on a fresh datagram socket, as the Steam emulator's
     * LAN socket: kept and read back, against SO_REUSEADDR both ways. */
    test_socket.file_fd = socket( AF_INET, SOCK_DGRAM, 0 );
    test_socket.sock_bound = test_socket.sock_reuseaddr = test_socket.sock_exclusive = 0;
    value = 1;
    printf( "exclusive-set %08x\\n", horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE, 1,
            (unsigned char *)&value, sizeof(value), out, sizeof(out), &out_size ) );
    value = 7; out_size = 0;
    status = horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE, 1, NULL, 0,
                                           (unsigned char *)&value, sizeof(value), &out_size );
    printf( "exclusive-get %08x %d size=%u\\n", status, value, out_size );
    value = 1;
    printf( "reuse-while-exclusive %08x\\n", horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR, 1,
            (unsigned char *)&value, sizeof(value) ) );
    value = 0;
    printf( "exclusive-off %08x\\n", horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE, 1,
            (unsigned char *)&value, sizeof(value), out, sizeof(out), &out_size ) );
    value = 1;
    printf( "reuse %08x\\n", horizon_sock_ioctl_setsockopt( HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR, 1,
            (unsigned char *)&value, sizeof(value) ) );
    printf( "exclusive-after-reuse %08x\\n", horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE, 1,
            (unsigned char *)&value, sizeof(value), out, sizeof(out), &out_size ) );
    printf( "exclusive-short %08x\\n", horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE, 1,
            (unsigned char *)&value, 2, out, sizeof(out), &out_size ) );
    printf( "exclusive-get-short %08x\\n", horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE, 1,
            NULL, 0, out, 2, &out_size ) );
    printf( "exclusive-bad-handle %08x\\n", horizon_sock_ioctl_exclusive( HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE, 2,
            NULL, 0, out, sizeof(out), &out_size ) );
    /* Then its bind, with SO_REUSEADDR, as the emulator does on its discovery port. */
    ws_addr( params, HORIZON_WS_AF_INET, 0, "0.0.0.0" );
    out_size = 0;
    printf( "bind-reused %08x\\n", horizon_sock_ioctl_bind( 1, params, sizeof(params), out, sizeof(out), &out_size ) );
    close( test_socket.file_fd );
    return 0;
}}
'''

def run(source):
    """The rows the fixture printed, or None when it does not build or run."""
    with tempfile.TemporaryDirectory(prefix='wine-nx-sock-bind-') as tmp:
        tmp = Path(tmp)
        (tmp / 'test.c').write_text(fixture_for(source))
        if subprocess.run(['cc', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                           str(tmp / 'test.c'), '-o', str(tmp / 'test')]).returncode:
            return None
        ran = subprocess.run([str(tmp / 'test')], capture_output=True, text=True)
        if ran.returncode:
            return None
    return {line.split()[0]: line.split()[1:] for line in ran.stdout.splitlines()}


def judge(rows):
    if rows is None:
        return 'does not build or run'
    try:
        check(rows)
    except AssertionError as e:
        return 'fails: %s' % (e,)
    return None


def check(rows):
    NOT_IMPLEMENTED = '0000000c0000002'[-8:]

    for name in ('broadcast', 'rcvbuf', 'sndbuf', 'linger', 'bind', 'no-room'):
        assert rows[name][0] == '00000000', (name, rows[name])
    assert rows['broadcast-value'] == ['1'], rows['broadcast-value']
    assert rows['linger-value'] == ['1', '7'], rows['linger-value']
    # IP_HDRINCL on a datagram socket may be refused, but never as "not implemented".
    assert rows['hdrincl'][0] != NOT_IMPLEMENTED, rows['hdrincl']
    assert rows['short-option'][0] == '%08x' % 0xc000000d, rows['short-option']

    size, port, ip = rows['bind'][1:]
    assert size == 'size=16' and ip == 'ip=127.0.0.1', rows['bind']
    assert int(port.removeprefix('port=')) > 0, rows['bind']
    assert rows['rebind'][0] == '%08x' % 0xc0000238, rows['rebind']
    assert rows['busy'][0] == '%08x' % 0xc0000043, rows['busy']
    assert rows['family'][0] == '%08x' % 0xc00000bb, rows['family']
    assert rows['bind6'][0] == '00000000' and rows['bind6'][1:3] == ['size=28', 'family=23'], rows['bind6']
    assert int(rows['bind6'][3].removeprefix('port=')) > 0 and rows['bind6'][4] == 'any=1', rows['bind6']
    assert rows['bind6-v6-only-address'][0] == '%08x' % 0xc0000207, rows['bind6-v6-only-address']
    assert rows['short'][0] == '%08x' % 0xc000000d, rows['short']
    assert rows['no-room'][1] == 'size=0', rows['no-room']

    assert rows['exclusive-set'] == ['00000000'], rows['exclusive-set']
    assert rows['exclusive-get'] == ['00000000', '1', 'size=4'], rows['exclusive-get']
    assert rows['reuse-while-exclusive'] == ['%08x' % 0xc000000d], rows['reuse-while-exclusive']
    assert rows['exclusive-off'] == ['00000000'] and rows['reuse'] == ['00000000'], (rows['exclusive-off'], rows['reuse'])
    assert rows['exclusive-after-reuse'] == ['%08x' % 0xc000000d], rows['exclusive-after-reuse']
    assert rows['exclusive-short'] == ['%08x' % 0xc0000023], rows['exclusive-short']
    assert rows['exclusive-get-short'] == ['%08x' % 0xc0000023], rows['exclusive-get-short']
    assert rows['exclusive-bad-handle'] == ['%08x' % 0xc0000008], rows['exclusive-bad-handle']
    assert rows['bind-reused'][0] == '00000000', rows['bind-reused']


rows = run(original)
problem = judge(rows)
assert not problem, problem

# The server dispatches both, by wineserver's numbers (include/wine/afd.h, 297 and 298).
afd = (root / 'include/wine/afd.h').read_text()
assert '#define IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE          WINE_AFD_IOC(297)' in afd
assert '#define IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE          WINE_AFD_IOC(298)' in afd


def wired(source):
    return ('    case HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE:\n'
            '    case HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE:\n'
            '        status = horizon_sock_ioctl_exclusive( request->code, handle, data, data_size, out, out_max, &out_size );'
            in source and '#define HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE 0x001204a4' in source and
            '#define HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE 0x001204a8' in source and
            'object->sock_reuseaddr = object->sock_exclusive = 0;' in source)


def lenient(text):
    part = text[text.index('static NTSTATUS do_setsockopt('):]
    part = part[:part.index('\n}\n')]
    return ('#ifdef __SWITCH__' in part and '        ret = 0;\n    }\n' in part and
            all(o in part for o in ('option == IP_ADD_MEMBERSHIP', 'option == IP_MULTICAST_IF', 'option == IP_MULTICAST_TTL',
                                    'option == IP_MULTICAST_LOOP')) and
            'if (!__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED ) && &wine_nx_runtime_trace)' in part and
            part.index('        ret = 0;\n    }\n') < part.index('if (ret) return sock_errno_to_status( errno );'))


assert wired(original) and lenient(socket_c)
mutants = {
    'exclusive not kept': ('    else object->sock_exclusive = !!value;\n', '    else object->sock_exclusive = 0;\n'),
    'exclusive over reuse': ('    if (value && object->sock_reuseaddr) status = HORIZON_STATUS_INVALID_PARAMETER;\n    else ',
                             '    '),
    'reuse over exclusive': ('    if (code == HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR && value &&\n        horizon_sock_exclusive( handle )) return',
                             '    if (code == HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR && value &&\n        0) return'),
    'reuse not remembered': ('if (!status && code == HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR) horizon_sock_set_reuseaddr( handle, value );',
                             'if (0) horizon_sock_set_reuseaddr( handle, value );'),
    'a short value taken': ('    if (in_size < sizeof(value)) { status = HORIZON_STATUS_BUFFER_TOO_SMALL; goto done; }\n', ''),
    'any handle a socket': ('    if ((status = horizon_server_find_sock_locked( handle, &object ))) goto done;\n    if (code == HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE)',
                            '    if ((status = horizon_server_find_sock_locked( 1, &object ))) goto done;\n    if (code == HORIZON_IOCTL_AFD_WINE_GET_SO_EXCLUSIVEADDRUSE)'),
}
for name, (old, new) in mutants.items():
    assert original.count(old) == 1, name
    assert judge(run(original.replace(old, new))), 'mutant survived: ' + name
    print('mutant fails as it should:', name)
for name, (old, new) in {
    'not dispatched': ('    case HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE:\n        status = horizon_sock_ioctl_exclusive(',
                       '        status = horizon_sock_ioctl_exclusive('),
    'numbered as the next': ('#define HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE 0x001204a8',
                             '#define HORIZON_IOCTL_AFD_WINE_SET_SO_EXCLUSIVEADDRUSE 0x001204ac'),
    'a new socket keeps the last flags': ('        object->sock_reuseaddr = object->sock_exclusive = 0;\n', ''),
}.items():
    assert original.count(old) == 1 and not wired(original.replace(old, new)), 'mutant survived: ' + name
    print('mutant fails as it should:', name)
for name, (old, new) in {
    'a refused group fails the socket': ('        ret = 0;\n    }\n    if (ret && horizon_keepalive_timing_refused(',
                                         '    }\n    if (ret && horizon_keepalive_timing_refused('),
    'the refusal said each time': ('if (!__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED ) && &wine_nx_runtime_trace)',
                                   'if (&wine_nx_runtime_trace)'),
}.items():
    assert socket_c.count(old) == 1 and not lenient(socket_c.replace(old, new)), 'mutant survived: socket.c, ' + name
    print('mutant fails as it should: socket.c,', name)
print('Socket bind: options set, port assigned and reported, second bind, busy port, '
      'bad family and short requests refused as Windows does, IPv6 bound on IPv4')
