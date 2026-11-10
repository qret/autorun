#!/usr/bin/env python3
"""The queues that hand fds between a thread and its server connection
(horizon.c), as they are, on the host. A queued fd waits under the address of
its thread's request pipe; when that pipe goes, its fds go with it (closed),
so a later thread whose pipe comes at the same address does not take an fd
of a thread that ended before taking its own."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    if source[end] == ';':
        end += 1
    return source[start:end] + '\n'


pieces = ''.join(block(s) for s in (
    'struct horizon_pipe\n{', 'struct horizon_fd_message\n{', 'struct horizon_fd_queue\n{',
    'static struct horizon_fd_queue horizon_server_to_client_fds =',
    'static struct horizon_fd_queue horizon_client_to_server_fds =',
    'static void horizon_fd_queue_forget(', 'static void horizon_pipe_destroy(',
    'static void horizon_fd_queue_push(', 'static void horizon_fd_queue_report(',
    'static int horizon_fd_queue_pop('))
buffer = re.search(r'^#define HORIZON_PIPE_BUFFER_SIZE .*', source, re.M).group(0)

fixture = r'''
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

@BUFFER@
static struct { int pipes; } horizon_lifecycle;
static int traces;
void wine_nx_runtime_trace( const char *msg ) { (void)msg; traces++; }
static void horizon_cond_wait_quit( pthread_cond_t *cond, pthread_mutex_t *mutex )
{
    pthread_cond_wait( cond, mutex );
}

@PIECES@

static int failures;

static void check( const char *name, int ok )
{
    printf( "%s %s\n", ok ? "PASS" : "FAIL", name );
    failures += !ok;
}

static struct horizon_pipe *new_pipe( void )
{
    struct horizon_pipe *pipe = calloc( 1, sizeof(*pipe) );

    pthread_mutex_init( &pipe->mutex, NULL );
    pthread_cond_init( &pipe->can_read, NULL );
    pthread_cond_init( &pipe->can_write, NULL );
    horizon_lifecycle.pipes++;
    return pipe;
}

static int new_fd( void ) { return open( "/dev/null", O_RDONLY ); }
static int is_open( int fd ) { return fcntl( fd, F_GETFD ) != -1; }

int main( void )
{
    struct horizon_pipe *ended = new_pipe(), *other = new_pipe(), *third = new_pipe();
    const struct horizon_pipe *same_address;
    int ended_fd = new_fd(), other_fd = new_fd(), new_thread_fd = new_fd(), fd, a, b, c;
    unsigned int handle = 0;

    alarm( 30 );  /* a queue that lost its entries waits in pop for ever */
    /* A thread's fd is queued; the thread ends before it takes it, and its pipe goes. */
    horizon_fd_queue_push( &horizon_server_to_client_fds, ended_fd, 11, ended );
    horizon_fd_queue_push( &horizon_server_to_client_fds, other_fd, 12, other );
    same_address = ended;
    horizon_pipe_destroy( ended );
    check( "the-ended-threads-fd-is-closed", !is_open( ended_fd ) );
    check( "another-threads-fd-is-kept", is_open( other_fd ) );

    /* A new thread whose request pipe came at the same address takes its own fd. */
    horizon_fd_queue_push( &horizon_server_to_client_fds, new_thread_fd, 13, same_address );
    fd = horizon_fd_queue_pop( &horizon_server_to_client_fds, same_address, &handle, "server" );
    check( "the-new-thread-takes-its-own-fd", fd == new_thread_fd && handle == 13 );
    fd = horizon_fd_queue_pop( &horizon_server_to_client_fds, other, &handle, "server" );
    check( "the-other-thread-takes-its-own", fd == other_fd && handle == 12 );
    check( "the-queue-is-empty", !horizon_server_to_client_fds.head && !horizon_server_to_client_fds.tail );
    close( new_thread_fd );
    close( other_fd );

    /* Taken out of the middle and at the end: the queue keeps its order and its tail. */
    a = new_fd(); b = new_fd(); c = new_fd();
    horizon_fd_queue_push( &horizon_client_to_server_fds, a, 0, other );
    horizon_fd_queue_push( &horizon_client_to_server_fds, b, 0, third );
    horizon_fd_queue_push( &horizon_client_to_server_fds, c, 0, other );
    horizon_fd_queue_push( &horizon_client_to_server_fds, new_fd(), 0, third );
    horizon_pipe_destroy( third );
    check( "both-of-its-fds-are-closed", !is_open( b ) && horizon_lifecycle.pipes == 1 );
    fd = new_fd();
    horizon_fd_queue_push( &horizon_client_to_server_fds, fd, 0, other );
    check( "order-kept", horizon_fd_queue_pop( &horizon_client_to_server_fds, other, NULL, "client" ) == a &&
                         horizon_fd_queue_pop( &horizon_client_to_server_fds, other, NULL, "client" ) == c &&
                         horizon_fd_queue_pop( &horizon_client_to_server_fds, other, NULL, "client" ) == fd );
    check( "and-the-tail", !horizon_client_to_server_fds.head && !horizon_client_to_server_fds.tail );
    close( a ); close( c ); close( fd );
    horizon_pipe_destroy( other );

    printf( "fd queue owner: %d failures\n", failures );
    return failures != 0;
}
'''

code = fixture.replace('@BUFFER@', buffer).replace('@PIECES@', pieces)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'fd_queue_owner.c'
    c.write_text(code)
    exe = Path(directory) / 'fd_queue_owner'
    subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-Wno-unused-function', '-pthread', '-fsanitize=address,undefined', str(c), '-o', str(exe)],
                   check=True)
    subprocess.run([str(exe)], check=True)
