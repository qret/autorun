#!/usr/bin/env python3
"""The socket poller asks the bsd service outside the server's object lock
(dlls/ntdll/unix/horizon.c: horizon_sock_poll_round, horizon_sock_async_probes_locked,
horizon_sock_event_query, horizon_sock_event_apply_locked,
horizon_sock_event_probe_current_locked; horizon_async.h: horizon_async_probed_idle).

DmC's poller held the lock 54-71 ms with poll, getpeername and getsockopt under
it, and the audio pump, setting its events through the server, missed its looks
The functions are cut out of horizon.c and
run on real loopback sockets; poll, getpeername and getsockopt are counted with
the lock held or free.

1. An operation waiting on a socket with nothing to read: no request under the
   lock, it stays queued; data come and the next look makes it ready (one poll
   under the lock, the one that confirms it).
2. With sock-poll-unlocked=0 (unlocked=0) every look polls under the lock, as before.
3. An operation replaced while the poller asked outside (another id), or its
   socket given another descriptor: polled again under the lock, not taken as
   idle.
4. WSAEventSelect: data and a finished connect signal the socket's event once,
   with no request under the lock; locked mode does the same with them under it.
5. A socket whose mask changed while the poller asked outside: the answer is
   dropped, no event.
6. More sockets than the first list holds (20): every one is signalled, none
   asked under the lock.
7. WINE_NX_SOCK_POLL_UNLOCKED=0 turns it off; runtime.c hands the setting over.
Each mutant must fail."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon_path = root / 'dlls/ntdll/unix/horizon.c'
header_path = root / 'dlls/ntdll/unix/horizon_async.h'
source0 = horizon_path.read_text(errors='surrogateescape')
header0 = header_path.read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')


def definition(source, name):
    for match in re.finditer(r'^static [^;{(]*?\b' + name + r'\(', source, re.M):
        brace = source.index('{', match.end())
        if ';' in source[match.end():brace]:
            continue
        end, depth = brace + 1, 1
        while depth:
            depth += (source[end] == '{') - (source[end] == '}')
            end += 1
        return source[match.start():end]
    raise SystemExit(f'{name} not found')


def struct(source, name):
    start = source.index(f'struct {name}\n{{')
    return source[start:source.index('};', start) + 2]


FUNCTIONS = ('horizon_sock_errno_status', 'horizon_sock_poll_unlocked',
             'horizon_sock_poll_asyncs_locked', 'horizon_sock_poll_all_asyncs_locked',
             'horizon_sock_async_probes_locked', 'horizon_sock_event_wanted', 'horizon_sock_event_probe_connect',
             'horizon_sock_event_probe_init', 'horizon_sock_event_query', 'horizon_sock_event_apply_locked',
             'horizon_sock_event_probes_locked', 'horizon_sock_event_probe_current_locked',
             'horizon_sock_poll_round')

FIXTURE = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
@DEFINES@
@HEADER@
#include "horizon_sync_lock.h"

enum { HORIZON_SERVER_OBJECT_EVENT = 1, HORIZON_SERVER_OBJECT_SOCK, HORIZON_SERVER_OBJECT_NAMED_PIPE };
struct horizon_server_object
{
    int type, file_fd;
    unsigned int sock_event_handle;
    int sock_event_mask, sock_pending_events, sock_err_ticks, sock_connect_status;
};
struct horizon_server_handle_entry
{
    struct horizon_server_handle_entry *next;
    unsigned int handle;
    struct horizon_server_object *object;
};
struct horizon_byte_pipe_end;
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_async_list horizon_asyncs;
static struct horizon_server_handle_entry entries[64], *horizon_server_handles;
static struct horizon_server_object objects[64];
static unsigned int next_handle = 1, signals[64], notified;
static unsigned long long fake_now = 1000000;
static int under_lock, outside;
/* Called after the next request asked outside the lock, once. */
static void (*outside_hook)(void);

static void count_call(void)
{
    if (pthread_mutex_trylock( &horizon_server_objects_mutex )) { under_lock++; return; }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    outside++;
    if (outside_hook) { void (*hook)(void) = outside_hook; outside_hook = NULL; hook(); }
}
/* The hook runs once the answer is in: what changes then, the poller has not seen. */
static int test_poll( struct pollfd *fds, nfds_t n, int timeout )
{ int ret = poll( fds, n, timeout ); count_call(); return ret; }
static int test_getpeername( int fd, struct sockaddr *a, socklen_t *l )
{ int ret = getpeername( fd, a, l ); count_call(); return ret; }
static int test_getsockopt( int fd, int level, int name, void *v, socklen_t *l )
{ int ret = getsockopt( fd, level, name, v, l ); count_call(); return ret; }
static int horizon_poll_one( struct pollfd *fd, int timeout ) { return test_poll( fd, 1, timeout ); }
static unsigned long long armGetSystemTick( void ) { return 0; }
static unsigned long long horizon_async_now( void ) { return fake_now; }
static void horizon_trace( const char *format, ... ) { (void)format; }
static void horizon_sync_notify_async_locked( void ) { notified++; }
static void horizon_server_signal_object_locked( unsigned int handle ) { signals[handle]++; }
static struct horizon_byte_pipe_end *horizon_byte_pipe_from_fd( int fd ) { (void)fd; return NULL; }
struct horizon_byte_pipe_end { struct { pthread_mutex_t mutex; int connected, message_mode; void *incoming[2]; } *pipe; int side; };
static int horizon_pipe_message_fits( void *in, unsigned int size ) { (void)in; (void)size; return 1; }
static int horizon_sock_accept_async_locked( struct horizon_server_object *listener, struct horizon_async *async )
{ (void)listener; (void)async; abort(); }
static unsigned int horizon_server_find_sock_locked( unsigned int handle, struct horizon_server_object **object )
{
    *object = NULL;
    if (!handle || handle >= next_handle || !entries[handle].object) return HORIZON_STATUS_INVALID_HANDLE;
    if (entries[handle].object->type != HORIZON_SERVER_OBJECT_SOCK) return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    *object = entries[handle].object;
    return 0;
}
static unsigned int horizon_server_find_io_object_locked( unsigned int handle, struct horizon_server_object **object )
{ return horizon_server_find_sock_locked( handle, object ); }

#define poll test_poll
#define getpeername test_getpeername
#define getsockopt test_getsockopt
@STRUCT@
@STATICS@
@FUNCTIONS@
#undef poll
#undef getpeername
#undef getsockopt

static unsigned int new_sock( int fd, int mask )
{
    unsigned int handle = next_handle++;
    struct horizon_server_object *o = &objects[handle];

    memset( o, 0, sizeof(*o) );
    o->type = HORIZON_SERVER_OBJECT_SOCK;
    o->file_fd = fd;
    o->sock_event_mask = mask;
    o->sock_event_handle = mask ? handle : 0;
    entries[handle].handle = handle;
    entries[handle].object = o;
    entries[handle].next = horizon_server_handles;
    horizon_server_handles = &entries[handle];
    return handle;
}

static void socket_pair( int *a, int *b )
{
    int fds[2];
    assert( !socketpair( AF_UNIX, SOCK_STREAM, 0, fds ) );
    fcntl( fds[0], F_SETFL, O_NONBLOCK );
    fcntl( fds[1], F_SETFL, O_NONBLOCK );
    *a = fds[0]; *b = fds[1];
}

static struct horizon_async ops[8];
static struct horizon_async *queue_recv( unsigned int sock )
{
    static unsigned int n;
    struct horizon_async *async = &ops[n++];
    memset( async, 0, sizeof(*async) );
    async->id = horizon_async_new_id( &horizon_asyncs );
    async->sock = sock;
    async->direction = HORIZON_ASYNC_READ;
    async->state = HORIZON_ASYNC_QUEUED;
    async->kind = HORIZON_ASYNC_IO;
    horizon_async_add( &horizon_asyncs, async );
    return async;
}

static int peer_fd, swapped_id;
static struct horizon_async *swap_async;
static void send_data( void ) { assert( write( peer_fd, "x", 1 ) == 1 ); }
static void new_id( void ) { swap_async->id = horizon_async_new_id( &horizon_asyncs ); swapped_id = 1; }
static int other_fd;
static void new_fd( void ) { objects[swap_async->sock].file_fd = other_fd; }
static struct horizon_server_object *mask_object;
static void change_mask( void ) { mask_object->sock_event_mask = HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_WRITE; }

static void reset( void ) { under_lock = outside = 0; notified = 0; memset( signals, 0, sizeof(signals) ); }

int main( int argc, char **argv )
{
    struct horizon_async *recv_op;
    unsigned int sock_h, ev_h, many[20], i;
    int a, b, ea, eb, ma[20], mb[20];

    if (argc > 1 && !strcmp( argv[1], "switch" ))
    {
        setenv( "WINE_NX_SOCK_POLL_UNLOCKED", "0", 1 );
        assert( !horizon_sock_poll_unlocked() );
        printf( "switch off: polls under the lock\n" );
        return 0;
    }
    assert( horizon_sock_poll_unlocked() );

    /* 1. Nothing to read: asked outside only, still queued. */
    socket_pair( &a, &b );
    sock_h = new_sock( a, 0 );
    recv_op = queue_recv( sock_h );
    reset();
    assert( horizon_sock_poll_round( 0, 1 ) == 1 );
    printf( "idle: under_lock=%d outside=%d\n", under_lock, outside );
    assert( !under_lock && outside == 1 && recv_op->state == HORIZON_ASYNC_QUEUED );
    /* Data come: ready at the next look, confirmed by one poll under the lock. */
    assert( write( b, "x", 1 ) == 1 );
    reset();
    horizon_sock_poll_round( 0, 1 );
    printf( "ready: under_lock=%d outside=%d state=%d\n", under_lock, outside, recv_op->state );
    assert( under_lock == 1 && recv_op->state == HORIZON_ASYNC_READY && notified == 1 );
    { char c; assert( read( a, &c, 1 ) == 1 ); }
    horizon_async_remove( &horizon_asyncs, recv_op );

    /* Data that come after the question wait for the next look. */
    recv_op = queue_recv( sock_h );
    peer_fd = b;
    reset();
    outside_hook = send_data;
    horizon_sock_poll_round( 0, 1 );
    assert( !under_lock && recv_op->state == HORIZON_ASYNC_QUEUED );
    horizon_sock_poll_round( 0, 1 );
    assert( recv_op->state == HORIZON_ASYNC_READY );
    { char c; assert( read( a, &c, 1 ) == 1 ); }
    horizon_async_remove( &horizon_asyncs, recv_op );

    /* 2. Switched off: polled under the lock. */
    recv_op = queue_recv( sock_h );
    reset();
    horizon_sock_poll_round( 0, 0 );
    printf( "locked: under_lock=%d outside=%d\n", under_lock, outside );
    assert( under_lock == 1 && !outside && recv_op->state == HORIZON_ASYNC_QUEUED );

    /* 3. Replaced while asked about: polled again under the lock. */
    swap_async = recv_op;
    swapped_id = 0;
    reset();
    outside_hook = new_id;
    horizon_sock_poll_round( 0, 1 );
    printf( "replaced: under_lock=%d outside=%d\n", under_lock, outside );
    assert( swapped_id && under_lock == 1 );
    /* Its socket given another descriptor meanwhile (AcceptEx), one with data:
     * polled again under the lock, and ready. */
    {
        int c, d;
        socket_pair( &c, &d );
        assert( write( d, "w", 1 ) == 1 );
        other_fd = c;
        reset();
        outside_hook = new_fd;
        horizon_sock_poll_round( 0, 1 );
        printf( "new descriptor: under_lock=%d state=%d\n", under_lock, recv_op->state );
        assert( under_lock == 1 && recv_op->state == HORIZON_ASYNC_READY );
        objects[sock_h].file_fd = a;
    }
    horizon_async_remove( &horizon_asyncs, recv_op );
    assert( !horizon_asyncs.head && !horizon_asyncs.probes && !horizon_asyncs.probe_count );

    /* 4. WSAEventSelect: data, and a finished connect. */
    socket_pair( &ea, &eb );
    ev_h = new_sock( ea, HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_CONNECT );
    assert( write( eb, "y", 1 ) == 1 );
    reset();
    horizon_sock_poll_round( 1, 1 );
    printf( "event: under_lock=%d outside=%d signals=%u pending=%#x\n", under_lock, outside, signals[ev_h],
            objects[ev_h].sock_pending_events );
    assert( !under_lock && outside >= 2 && signals[ev_h] == 1 );
    assert( objects[ev_h].sock_pending_events == (HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_CONNECT) );
    reset();
    horizon_sock_poll_round( 1, 1 );
    assert( !signals[ev_h] );
    objects[ev_h].sock_pending_events = 0;  /* WSAEnumNetworkEvents */
    reset();
    horizon_sock_poll_round( 1, 0 );
    printf( "event locked: under_lock=%d outside=%d signals=%u\n", under_lock, outside, signals[ev_h] );
    assert( under_lock >= 2 && !outside && signals[ev_h] == 1 );
    assert( objects[ev_h].sock_pending_events == (HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_CONNECT) );

    /* 5. The mask changed while asked about: the answer is dropped. */
    objects[ev_h].sock_pending_events = 0;
    objects[ev_h].sock_event_mask = HORIZON_AFD_POLL_READ;
    mask_object = &objects[ev_h];
    reset();
    outside_hook = change_mask;
    horizon_sock_poll_round( 1, 1 );
    printf( "changed: signals=%u pending=%#x\n", signals[ev_h], objects[ev_h].sock_pending_events );
    assert( !signals[ev_h] && !objects[ev_h].sock_pending_events );
    objects[ev_h].sock_event_mask = 0;

    /* 6. Twenty sockets: all signalled, none asked under the lock. */
    for (i = 0; i < 20; i++)
    {
        socket_pair( &ma[i], &mb[i] );
        many[i] = new_sock( ma[i], HORIZON_AFD_POLL_READ );
        assert( write( mb[i], "z", 1 ) == 1 );
    }
    reset();
    horizon_sock_poll_round( 1, 1 );
    printf( "twenty: under_lock=%d outside=%d\n", under_lock, outside );
    assert( !under_lock );
    for (i = 0; i < 20; i++) assert( signals[many[i]] == 1 );
    printf( "socket poller: all cases pass\n" );
    return 0;
}
'''


def build(tmp, name, source, header):
    defines = '\n'.join(line for line in source.splitlines()
                        if re.match(r'#define HORIZON_(STATUS_\w+ |AFD_POLL_\w+|ASYNC_STALE)\b', line))
    statics = '\n'.join(line for line in source.splitlines()
                        if re.match(r'static (struct horizon_sock_event_probe \*horizon_sock_event_probes;|'
                                    r'unsigned int horizon_sock_event_probe_capacity;)', line))
    statics += '\nstruct nx_sock_poll_stats wine_nx_sock_poll_stats;'
    code = (FIXTURE.replace('@DEFINES@', defines).replace('@HEADER@', header)
            .replace('@STRUCT@', struct(source, 'horizon_sock_event_probe'))
            .replace('@STATICS@', statics)
            .replace('@FUNCTIONS@', '\n\n'.join(definition(source, f) for f in FUNCTIONS)))
    path = Path(tmp) / f'{name}.c'
    path.write_text(code)
    exe = Path(tmp) / name
    cc = os.environ.get('CC', 'cc')
    result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wno-unused-function', '-Werror', '-fsanitize=address,undefined',
                             '-I', str(root / 'dlls/ntdll/unix'), str(path), '-o', str(exe)],
                            capture_output=True, text=True)
    if result.returncode:
        return None, result.stderr
    return exe, ''


def run(exe, *args):
    return subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=60)


with tempfile.TemporaryDirectory() as tmp:
    exe, error = build(tmp, 'poll', source0, header0)
    assert exe, error
    result = run(exe)
    print(result.stdout, end='')
    assert result.returncode == 0, result.stderr
    result = run(exe, 'switch')
    print(result.stdout, end='')
    assert result.returncode == 0, result.stderr

    mutants = [
        ('idle operations polled again under the lock', 'source',
         '        if (horizon_async_probed_idle( &horizon_asyncs, async, pfd.fd )) continue;\n', ''),
        ('probes not handed to the locked look', 'source',
         '    horizon_asyncs.probes = probes;\n', '    horizon_asyncs.probes = NULL;\n'),
        ('a replaced operation taken as idle', 'header',
         ' && probe->id == async->id)', ')'),
        ('a probe on another descriptor taken as idle', 'header',
         'return probe->fd == fd && !probe->ready;', 'return !probe->ready;'),
        ('event sockets asked under the lock', 'source',
         'if (scan) event_count = horizon_sock_event_probes_locked( 1 );',
         'if (scan) event_count = horizon_sock_event_probes_locked( 0 );'),
        ('an answer applied to a changed mask', 'source',
         ' || o->sock_event_mask != probe->mask)', ')'),
        ('the list never grows', 'source',
         'unsigned int capacity = count ? count * 2 : 16;', 'unsigned int capacity = count ? count : 0;'),
        ('locked mode asks outside', 'source',
         '    if (unlocked)\n    {\n        if (horizon_asyncs.head) probe_count',
         '    if (1)\n    {\n        if (horizon_asyncs.head) probe_count'),
        ('locked mode skips the event sockets', 'source',
         '    if (scan && !unlocked) horizon_sock_event_probes_locked( 0 );\n', ''),
        ('the switch ignored', 'source',
         'value = !env || strcmp( env, "0" );', 'value = 1;'),
    ]
    for name, where, old, new in mutants:
        source, header = source0, header0
        if where == 'source':
            assert source.count(old) == 1, name
            source = source.replace(old, new)
        else:
            assert header.count(old) == 1, name
            header = header.replace(old, new)
        exe, error = build(tmp, 'mutant', source, header)
        failed = exe is None or run(exe).returncode != 0 or run(exe, 'switch').returncode != 0
        assert failed, f'mutant passes: {name}'
        print(f'mutant fails as it should: {name}')

# The poller runs the look with the switch; runtime.c hands the setting over.
thread = definition(source0, 'horizon_sock_poller_thread')
assert 'busy = horizon_sock_poll_round( scan, horizon_sock_poll_unlocked() );' in thread
assert '"sock-poller"' in thread
assert 'setenv( "WINE_NX_SOCK_POLL_UNLOCKED", runtime_sock_poll_unlocked ? "1" : "0", 1 );' in runtime
assert 'launcher_kv_get( &kv, "sock-poll-unlocked", value, sizeof(value) )' in runtime
assert re.search(r'runtime_sock_poll_unlocked = 1;\n', runtime.split('runtime_async_key_poll = 1;', 1)[1][:200])
print('Socket poller outside the lock: all cases and mutants pass')
