#!/usr/bin/env python3
"""Run the Horizon server's get_handle_fd handler
(horizon_server_handle_get_handle_fd in dlls/ntdll/unix/horizon.c) on file
handles opened with the access masks programs use, and check which of them the
client may keep in its fd cache. Then run the client's cache
(add_fd_to_cache, remove_fd_from_cache and horizon_fd_cache_admit in
dlls/ntdll/unix/server.c) over more files than it may hold.

A cached copy keeps the file open, and Horizon can neither rename nor delete an
open file, so only a handle that can do neither is cached. Without the cache,
every seek and read on a file is a round trip to the server thread: The Sims
seeks in its .far archives over two million times while it loads
(autorunhq/autorun PR #108).

Each cached copy is a second slot in libsysbase's one table of 1024
descriptors, and a cached descriptor is never closed before its handle, so the
client caches at most HORIZON_FD_CACHE_FILES files, and none while a new
descriptor's number is HORIZON_FD_CACHE_TOP or more. Mutants of both sides
must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text()
server = (unix / 'server.c').read_text()


def function(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def struct(source, name):
    start = source.index('struct %s\n{' % name)
    return source[start:source.index('};', start) + 2]


handler = function(horizon, 'static int horizon_server_handle_get_handle_fd(')
rule = 'reply.cacheable = entry->object->type == HORIZON_SERVER_OBJECT_FILE &&'
deny = '!(entry->object->file_access & 0x00010006u)'
assert handler.count(rule) == 1 and handler.count(deny) == 1

server_fixture = r'''
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "horizon_file_access.h"
@STATUSES@
@FD_TYPES@
#define FILE_READ_DATA 0x0001
#define FILE_WRITE_DATA 0x0002
#define FILE_APPEND_DATA 0x0004
enum { HORIZON_SERVER_OBJECT_FILE = 1, HORIZON_SERVER_OBJECT_MAPPING, HORIZON_SERVER_OBJECT_SOCK,
       HORIZON_SERVER_OBJECT_NAMED_PIPE, HORIZON_SERVER_OBJECT_DEVICE };
@STRUCTS@
struct horizon_server_connection { int reply_fd; };
struct horizon_server_object { int type, file_fd, file_is_dir; unsigned int file_access, file_options; };
struct horizon_server_handle_entry { struct horizon_server_object *object; };

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry entry;
static struct horizon_get_handle_fd_reply last_reply;
static int queued_fd = -1;

static void horizon_server_sync_lock( struct horizon_server_connection *connection )
{
    (void)connection;
    pthread_mutex_lock( &horizon_server_objects_mutex );
}
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    return handle == 0x40 ? &entry : NULL;
}
static int horizon_is_null_fd( int fd ) { return fd == 9; }
static void horizon_server_queue_fd( int fd, unsigned int handle )
{
    (void)handle;
    queued_fd = fd;
}
static int horizon_server_sync_reply( struct horizon_server_connection *connection, const void *reply,
                                      unsigned int size, const void *data, unsigned int data_size )
{
    (void)connection; (void)data; (void)data_size;
    assert( size == sizeof(last_reply) );
    memcpy( &last_reply, reply, size );
    return 0;
}

@BODY@

/* The reply to get_handle_fd for an object of this type opened with this access and these options. */
static struct horizon_get_handle_fd_reply object_fd( int type, unsigned int access, unsigned int options )
{
    struct horizon_server_object object = { type, 7, 0, horizon_file_map_access( access ), options };
    struct horizon_get_handle_fd_request request;
    struct horizon_server_connection connection = { 3 };

    memset( &request, 0, sizeof(request) );
    request.handle = 0x40;
    entry.object = &object;
    queued_fd = -1;
    assert( !horizon_server_handle_get_handle_fd( &connection, (const unsigned char *)&request ) );
    assert( !last_reply.header.error && queued_fd == 7 );
    return last_reply;
}

static struct horizon_get_handle_fd_reply file_fd( unsigned int access, unsigned int options )
{
    struct horizon_get_handle_fd_reply reply = object_fd( HORIZON_SERVER_OBJECT_FILE, access, options );

    assert( reply.type == HORIZON_FD_TYPE_FILE && reply.access == horizon_file_map_access( access ) );
    return reply;
}

int main( void )
{
    /* CreateFileW( GENERIC_READ ): The Sims's .far archives. Cached. */
    assert( file_fd( 0x80100080, 0x60 ).cacheable );
    /* FILE_READ_DATA | SYNCHRONIZE, and an attributes query. Cached. */
    assert( file_fd( 0x00100001, 0x60 ).cacheable );
    assert( file_fd( 0x00100080, 0x60 ).cacheable );

    /* GENERIC_WRITE, read and write, appending: a write handle stays uncached. */
    assert( !file_fd( 0x40100080, 0x60 ).cacheable );
    assert( !file_fd( 0xc0100080, 0x60 ).cacheable );
    assert( !file_fd( 0x00100004, 0x60 ).cacheable );
    /* DELETE can rename or delete the file through the handle; so can GENERIC_ALL. */
    assert( !file_fd( 0x80110080, 0x60 ).cacheable );
    assert( !file_fd( 0x10000000, 0x60 ).cacheable );
    /* FILE_DELETE_ON_CLOSE deletes it when the last handle closes. */
    assert( !file_fd( 0x80100080, 0x60 | 0x1000 ).cacheable );
    /* A section's descriptor stays as it was, read-only or not. */
    assert( !object_fd( HORIZON_SERVER_OBJECT_MAPPING, 0x80100080, 0 ).cacheable );
    /* Sockets and pipes are cached as before. */
    assert( object_fd( HORIZON_SERVER_OBJECT_SOCK, 0xc0100080, 0 ).cacheable );
    assert( object_fd( HORIZON_SERVER_OBJECT_NAMED_PIPE, 0xc0100080, 0 ).cacheable );

    puts( "server: read-only file handles cached; write, delete, delete-on-close and section handles not" );
    return 0;
}
'''

statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_(?:INVALID_HANDLE|OBJECT_TYPE_MISMATCH|BAD_DEVICE_TYPE) .*$',
                                horizon, re.M))
fd_types = '\n'.join(re.findall(r'^#define HORIZON_FD_TYPE_\w+ .*$', horizon, re.M))
assert statuses.count('\n') == 2 and 'HORIZON_FD_TYPE_CHAR' in fd_types


def server_source(handler_text):
    return (server_fixture.replace('@STATUSES@', statuses).replace('@FD_TYPES@', fd_types)
            .replace('@STRUCTS@', '\n'.join(struct(horizon, name) for name in (
                'horizon_server_request_header', 'horizon_server_reply_header',
                'horizon_get_handle_fd_request', 'horizon_get_handle_fd_reply')))
            .replace('@BODY@', handler_text))


# The client's side: its fd cache, and how many files it takes.
limits = server[server.index('#define HORIZON_FD_CACHE_FILES'):server.index('#endif', server.index('static void horizon_fd_cache_forget('))]
cache = '\n\n'.join(function(server, name) for name in (
    'static BOOL add_fd_to_cache(', 'static inline NTSTATUS get_cached_fd(', 'static int remove_fd_from_cache('))
get_fd = function(server, 'int server_get_unix_fd(')
admit = '''                    if (!reply->cacheable || !horizon_fd_cache_admit( fd, reply->type )) *needs_close = 1;
                    else if (!add_fd_to_cache( handle, fd, reply->type, reply->access, reply->options ))
                    {
                        horizon_fd_cache_forget( reply->type );
                        *needs_close = 1;
                    }'''
assert get_fd.count(admit) == 1
forget = '        if (cache.data) horizon_fd_cache_forget( cache.s.type );\n'
assert cache.count(forget) == 1

client_fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
typedef int BOOL;
typedef int LONG;
typedef long long LONG64;
typedef unsigned int NTSTATUS;
typedef void *HANDLE;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_HANDLE 0xc0000008u
#define C_ASSERT(e) _Static_assert(e, #e)
#define FIXME(...) ((void)0)
enum server_fd_type { FD_TYPE_INVALID, FD_TYPE_FILE, FD_TYPE_DIR, FD_TYPE_SOCKET, FD_TYPE_SERIAL, FD_TYPE_CHAR,
                      FD_TYPE_DEVICE, FD_TYPE_NB_TYPES };
static unsigned int wine_server_obj_handle( HANDLE handle ) { return (unsigned int)(uintptr_t)handle; }
static LONG64 interlocked_xchg64( LONG64 *dest, LONG64 value ) { return __atomic_exchange_n( dest, value, __ATOMIC_SEQ_CST ); }
static LONG64 InterlockedCompareExchange64( LONG64 *dest, LONG64 value, LONG64 compare )
{
    __atomic_compare_exchange_n( dest, &compare, value, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST );
    return compare;
}
static void *anon_mmap_alloc( size_t size, int prot ) { return mmap( NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 ); }

@UNION@
@LIMITS@
@CACHE@

static int logged;
void wine_nx_runtime_trace( const char *message )
{
    assert( strstr( message, "[FDCACHE]" ) );
    puts( message );
    logged++;
}

struct reply { int cacheable; enum server_fd_type type; unsigned int access, options; };

/* What server_get_unix_fd does with a descriptor it was sent: 0 if it keeps it. */
static int take( HANDLE handle, int fd, enum server_fd_type type )
{
    const struct reply reply_data = { 1, type, 1, 0 }, *reply = &reply_data;
    int closes = 0, *needs_close = &closes;

@ADMIT@
    return closes;
}

static HANDLE handle( unsigned int i ) { return (HANDLE)(uintptr_t)(4 * (i + 1)); }

int main( void )
{
    int fd, kept, i, type;

    /* More read-only files than are cached, at low descriptor numbers. */
    for (i = kept = 0; i < 300; i++)
        kept += !take( handle( i ), 10 + i, FD_TYPE_FILE );
    assert( kept == HORIZON_FD_CACHE_FILES && logged == 1 );
    assert( !get_cached_fd( handle( 0 ), &fd, NULL, NULL, NULL ) && fd == 10 );
    assert( get_cached_fd( handle( 299 ), &fd, NULL, NULL, NULL ) == STATUS_INVALID_HANDLE );
    /* Sockets are cached whatever the count. */
    assert( !take( handle( 400 ), 410, FD_TYPE_SOCKET ) );
    /* Closing a cached file's handle makes room for another. */
    for (i = 0; i < 10; i++) assert( remove_fd_from_cache( handle( i ) ) == 10 + i );
    assert( remove_fd_from_cache( handle( 299 ) ) == -1 );
    for (i = 300, kept = 0; i < 320; i++)
        kept += !take( handle( i ), 10 + i, FD_TYPE_FILE );
    assert( kept == 10 );
    /* A descriptor past HORIZON_FD_CACHE_TOP: the table is that full. */
    for (i = 10; i < 60; i++) remove_fd_from_cache( handle( i ) );
    assert( take( handle( 500 ), HORIZON_FD_CACHE_TOP, FD_TYPE_FILE ) );
    assert( !take( handle( 501 ), HORIZON_FD_CACHE_TOP - 1, FD_TYPE_FILE ) );
    /* All closed: nothing counted any more. */
    for (i = 0; i < 1024; i++) remove_fd_from_cache( handle( i ) );
    for (i = kept = 0; i < HORIZON_FD_CACHE_FILES; i++)
        kept += !take( handle( i ), 10 + i, FD_TYPE_FILE );
    assert( kept == HORIZON_FD_CACHE_FILES );
    for (i = 0; i < 1024; i++) remove_fd_from_cache( handle( i ) );
    for (type = FD_TYPE_DIR; type < FD_TYPE_NB_TYPES; type++) assert( !take( handle( 600 + type ), 700, type ) );
    printf( "client: %d files cached at most, none past descriptor %d, sockets as before, room again on close\n",
            HORIZON_FD_CACHE_FILES, HORIZON_FD_CACHE_TOP );
    return 0;
}
'''


def client_source(limits_text, cache_text):
    union = server[server.index('union fd_cache_entry\n{'):server.index('static inline unsigned int handle_to_index(')]
    union += function(server, 'static inline unsigned int handle_to_index(') + '\n'
    return (client_fixture.replace('@UNION@', union).replace('@LIMITS@', limits_text)
            .replace('@CACHE@', cache_text).replace('@ADMIT@', admit))


def run(name, text):
    c = work / (name + '.c')
    c.write_text(text)
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-D__SWITCH__', '-I', str(unix), str(c),
                            '-o', str(work / name)], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(work / name)], capture_output=True, text=True)


with tempfile.TemporaryDirectory(prefix='file-fd-cache-') as directory:
    work = Path(directory)
    for name, text in (('server', server_source(handler)), ('client', client_source(limits, cache))):
        result = run(name, text)
        print(result.stdout, end='')
        assert result.returncode == 0, result.stdout + result.stderr

    top = 'cached < HORIZON_FD_CACHE_FILES && fd < HORIZON_FD_CACHE_TOP'
    assert limits.count(top) == 1
    mutants = {
        # what it was: no file is cached
        'no file cached': server_source(handler.replace(rule, 'reply.cacheable = 0 && ' + rule[len('reply.cacheable = '):])),
        # DELETE ignored: a handle that can rename or delete is cached
        'delete cached': server_source(handler.replace(deny, '!(entry->object->file_access & 0x00000006u)')),
        # sections cached too, as the PR does
        'sections cached': server_source(handler.replace(rule, 'reply.cacheable = ')),
        # no limit on the count
        'no count limit': client_source(limits.replace(top, 'fd < HORIZON_FD_CACHE_TOP'), cache),
        # no limit on the descriptor's number
        'no number limit': client_source(limits.replace(top, 'cached < HORIZON_FD_CACHE_FILES'), cache),
        # a closed handle's file still counted
        'closed still counted': client_source(limits, cache.replace(forget, '')),
    }
    for name, text in mutants.items():
        result = run(name.replace(' ', '-'), text)
        assert 'error:' not in result.stderr, result.stderr  # built, then failed
        assert result.returncode != 0, f'mutant survived: {name}\n' + result.stdout
        why = ([l for l in result.stderr.splitlines() if 'Assertion' in l] or ['?'])[-1]
        print(f'mutant fails as it should: {name} ({why.strip()})')
print('File fd cache check passed')
