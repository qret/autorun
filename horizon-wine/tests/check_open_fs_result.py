#!/usr/bin/env python3
"""Run the Horizon server's create_file handler (horizon_server_handle_create_file
in dlls/ntdll/unix/horizon.c) against a fake card, and check that a file the
card refuses to open again while it is open for writing (FS result 0xe02, EIO
in libnx) is answered with a sharing violation.

When open() fails, the handler calls opendir() on the same path to see whether
it is a directory, and that call replaces libnx's last FS result: on a file it
leaves 0x202. The result has to be taken right after open(), or the 0xe02
check never matches and the program gets another status (The Sims Legacy
Collection, autorunhq/autorun PR #109: c000000d for its User*.iff files).

The fake opendir() replaces the result the way libnx's does. The handler as it
was, reading the result at the check, is made from the handler as it is, and
must fail.

Past 0xe02 a handle of ours on the same path whose descriptor serves the open
lends a dup() of it: run with a held handle, and with one
on another path, of the wrong mode, uncounted, or refused by Windows' sharing
first; four more mutants."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
source = (unix / 'horizon.c').read_text()


def function(name, text=source):
    start = text.index(name)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def struct(name):
    start = source.index('struct %s\n{' % name)
    return source[start:source.index('};', start) + 2]


handler = function('static int horizon_server_handle_create_file(')
taken = '            unsigned int open_result = fsdevGetLastResult();\n'
check = 'else if (open_errno == EIO && open_result == 0xe02)'
assert handler.count(taken) == 1 and handler.count(check) == 1
# The result is taken before anything else can call into the card.
assert handler.index('fd = open( filename, flags, 0666 );') < handler.index(taken) < handler.index('open_errno != EEXIST && (dir = opendir( filename ))')

statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_(?:SUCCESS|INVALID_PARAMETER|NO_MEMORY|ACCESS_DENIED|'
                                r'SHARING_VIOLATION) .*$', source, re.M))
defines = '\n'.join(re.findall(r'^#define (?:HORIZON_FILE_DIRECTORY_FILE|HORIZON_FILE_NON_DIRECTORY_FILE|'
                               r'FILE_OPEN|FILE_CREATE|FILE_OPEN_IF|FILE_OVERWRITE|FILE_OVERWRITE_IF|'
                               r'FILE_SUPERSEDE) .*$', source, re.M))

fixture = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "horizon_file_access.h"
@STATUSES@
@DEFINES@
enum { HORIZON_SERVER_OBJECT_FILE = 1 };
@STRUCTS@
struct horizon_server_connection { int reply_fd; };
struct horizon_server_object
{
    int type, file_fd, file_is_dir, file_shared;
    char *file_name;
    unsigned int file_access, file_options, file_sharing;
};
struct horizon_server_handle_entry
{
    struct horizon_server_handle_entry *next;
    unsigned int handle;
    struct horizon_server_object *object;
};
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry *horizon_server_handles;
static void horizon_trace( const char *format, ... ) { (void)format; }
static void horizon_dir_streams_close( void ) {}
static int horizon_is_null_fd( int fd ) { (void)fd; return 0; }
static unsigned int horizon_server_errno_status( int error ) { return 0xc0000000u | (unsigned int)error; }
static unsigned int horizon_server_object_attributes_size( const unsigned char *data, unsigned int data_size,
                                                           unsigned int *attr_size )
{
    (void)data; (void)data_size;
    *attr_size = 0;
    return HORIZON_STATUS_SUCCESS;
}
static void horizon_report_missing_file( const char *path, unsigned int status,
                                         const struct horizon_create_file_request *request, int error )
{
    (void)path; (void)status; (void)request; (void)error;
}
static int shared_reports;
static void horizon_report_shared_descriptor( const char *path, const struct horizon_create_file_request *request )
{
    (void)path; (void)request;
    shared_reports++;
}

/* The card: what open() does with the path, and libnx's last FS result,
 * which opendir() replaces as libnx's does on a file. */
static int open_errno, path_is_dir, opens, opendirs;
static unsigned int fs_result, open_fs_result;
static unsigned int fsdevGetLastResult( void ) { return fs_result; }
static int fake_open( const char *path, int flags, int mode )
{
    (void)path; (void)flags; (void)mode;
    opens++;
    fs_result = open_fs_result;
    if (!open_errno) return 42;
    errno = open_errno;
    return -1;
}
static DIR *fake_opendir( const char *path )
{
    (void)path;
    opendirs++;
    fs_result = path_is_dir ? 0 : 0x202;
    if (path_is_dir) return (DIR *)&opendirs;
    errno = ENOTDIR;
    return NULL;
}
static int fake_closedir( DIR *dir ) { assert( dir == (DIR *)&opendirs ); return 0; }
static int fake_close( int fd ) { assert( fd == 42 ); return 0; }
/* A copy of a descriptor one of our handles holds, as libsysbase's dup(). */
static int dups;
static int fake_dup( int fd ) { assert( fd == 42 ); dups++; return 43; }
#define open fake_open
#define opendir fake_opendir
#define closedir fake_closedir
#define close fake_close
#define dup fake_dup

static struct horizon_server_object created_object;
static struct horizon_server_handle_entry created_entry = { NULL, 0x40, &created_object };
static struct horizon_server_handle_entry *horizon_server_create_handle_locked( int type )
{
    assert( type == HORIZON_SERVER_OBJECT_FILE );
    free( created_object.file_name );
    memset( &created_object, 0, sizeof(created_object) );
    created_object.type = type;
    return &created_entry;
}

static struct horizon_create_file_reply last_reply;
static int horizon_server_write_reply( int fd, const void *reply, unsigned int size, const void *data, unsigned int len )
{
    (void)fd; (void)data; (void)len;
    assert( size == sizeof(last_reply) );
    memcpy( &last_reply, reply, size );
    return 0;
}

@OPEN_FLAGS@

@HANDLER@

/* CreateFileW of the path with this access, the open as it went, and the reply. */
static unsigned int create( unsigned int access, int error, unsigned int result, int is_dir )
{
    static const char name[] = "sdmc:/Sims/UserData/Characters/User00000.iff";
    struct horizon_create_file_request request;
    struct horizon_server_connection connection = { -1 };

    memset( &request, 0, sizeof(request) );
    request.access = access;
    request.sharing = 3;
    request.create = FILE_OPEN;
    /* FILE_NON_DIRECTORY_FILE for a file, backup semantics for a directory */
    request.options = is_dir ? 0x4020 : 0x60;
    open_errno = error;
    open_fs_result = result;
    path_is_dir = is_dir;
    memset( &last_reply, 0xcc, sizeof(last_reply) );
    assert( !horizon_server_handle_create_file( &connection, (const unsigned char *)&request,
                                                (const unsigned char *)name, sizeof(name) - 1 ) );
    return last_reply.header.error;
}

int main( void )
{
    /* Open for writing elsewhere: the card says 0xe02, and opendir() then
     * leaves 0x202. The program is told the file is shared out. */
    assert( create( 0x80100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SHARING_VIOLATION );
    assert( opens == 1 && opendirs == 1 && fs_result == 0x202 );
    assert( create( 0xc0100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SHARING_VIOLATION );
    /* Another failure of the card stays the error it is. */
    assert( create( 0x80100080, EIO, 0x202, 0 ) == (0xc0000000u | EIO) );
    assert( create( 0x80100080, ENOENT, 0x202, 0 ) == (0xc0000000u | ENOENT) );
    /* A directory still opens as one, and a file that opens is a handle. */
    assert( create( 0x80100080, EIO, 0xe02, 1 ) == HORIZON_STATUS_SUCCESS && created_object.file_is_dir );
    assert( last_reply.handle == 0x40 );
    assert( create( 0x80100080, 0, 0, 0 ) == HORIZON_STATUS_SUCCESS && !created_object.file_is_dir );
    assert( created_object.file_fd == 42 && created_object.file_name );
    free( created_object.file_name );
    created_object.file_name = NULL;
    puts( "create_file: 0xe02 kept past opendir() is a sharing violation; other failures, directories and opens as before" );

    /* A handle of ours holds the file on a descriptor open read-write, sharing
     * reads and writes: the read-only open the card refuses with 0xe02 shares
     * that descriptor (Mewgenics' SQLite copy of its save). */
    {
        static char held_name[] = "sdmc:/Sims/UserData/Characters/User00000.iff", other_name[] = "sdmc:/other.iff";
        struct horizon_server_object held = { .type = HORIZON_SERVER_OBJECT_FILE, .file_fd = 42, .file_shared = 1,
                                              .file_name = held_name, .file_access = horizon_file_map_access( 0xc0000000u ),
                                              .file_options = 0x60, .file_sharing = 3 };
        struct horizon_server_handle_entry entry = { NULL, 0x20, &held };

        horizon_server_handles = &entry;
        assert( create( 0x80100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SUCCESS );
        assert( dups == 1 && shared_reports == 1 && last_reply.handle == 0x40 );
        assert( created_object.file_fd == 43 && created_object.file_shared && !created_object.file_is_dir );
        assert( created_object.file_name && !strcmp( created_object.file_name, held_name ) );
        /* Another card failure is not shared past. */
        assert( create( 0x80100080, EIO, 0x202, 0 ) == (0xc0000000u | EIO) && dups == 1 );
        /* Not for an open the descriptor cannot serve, nor from a handle on
         * another path or without a counted descriptor. */
        held.file_access = horizon_file_map_access( 0x80000000u );
        assert( create( 0xc0100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SHARING_VIOLATION && dups == 1 );
        held.file_access = horizon_file_map_access( 0xc0000000u );
        held.file_name = other_name;
        assert( create( 0x80100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SHARING_VIOLATION && dups == 1 );
        held.file_name = held_name;
        held.file_shared = 0;
        assert( create( 0x80100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SHARING_VIOLATION && dups == 1 );
        held.file_shared = 1;
        /* What Windows refuses is refused before the card is asked: the held
         * handle shares reads only, and this one would write. */
        held.file_sharing = 1;
        opens = 0;
        assert( create( 0xc0100080, EIO, 0xe02, 0 ) == HORIZON_STATUS_SHARING_VIOLATION && !opens && dups == 1 );
        assert( shared_reports == 1 );
        horizon_server_handles = NULL;
        free( created_object.file_name );
    }
    puts( "create_file: past 0xe02 a read-write descriptor of ours on the path is shared; other paths, modes and "
          "Windows' refusals are not" );
    return 0;
}
'''

text = (fixture.replace('@STATUSES@', statuses).replace('@DEFINES@', defines)
        .replace('@STRUCTS@', '\n'.join(struct(name) for name in (
            'horizon_server_request_header', 'horizon_server_reply_header',
            'horizon_create_file_request', 'horizon_create_file_reply')))
        .replace('@OPEN_FLAGS@', function('static unsigned int horizon_server_file_open_flags(')))


def run(name, handler_text):
    c = work / (name + '.c')
    c.write_text(text.replace('@HANDLER@', handler_text))
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-I', str(unix), str(c), '-o', str(work / name)],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(work / name)], capture_output=True, text=True)


with tempfile.TemporaryDirectory(prefix='horizon-open-result-') as directory:
    work = Path(directory)
    result = run('handler', handler)
    print(result.stdout, end='')
    assert result.returncode == 0, result.stdout + result.stderr

    mutants = {
        # what it was: the result read at the check, after opendir()
        'result read at the check': handler.replace(taken, '').replace(check, check.replace(
            'open_result', 'fsdevGetLastResult()')),
        # the result not looked at
        'no 0xe02 check': handler.replace(check, check.replace('0xe02', '0xe03')),
        # the descriptor shared past 0xe02
        'no descriptor lent': handler.replace('                    fd = dup( object->file_fd );\n', ''),
        'any descriptor lent': handler.replace(
            '!horizon_file_fd_serves( object->file_access, access, flags )', '!((void)access, (void)flags, 1)'),
        'another path lent': handler.replace(
            '                        !horizon_unix_path_equal( object->file_name, filename ) ||\n'
            '                        !horizon_file_fd_serves(', '                        !horizon_file_fd_serves('),
        'a handle without a counted descriptor lent': handler.replace(
            'if (object->type != HORIZON_SERVER_OBJECT_FILE || !object->file_shared ||\n                        object->file_fd',
            'if (object->type != HORIZON_SERVER_OBJECT_FILE ||\n                        object->file_fd'),
    }
    for name, handler_text in mutants.items():
        assert handler_text != handler, f'mutant not made: {name}'
        result = run(name.replace(' ', '-'), handler_text)
        assert 'error:' not in result.stderr, result.stderr  # built, then failed
        assert result.returncode != 0, f'mutant survived: {name}\n' + result.stdout
        why = ([l for l in result.stderr.splitlines() if 'Assertion' in l] or ['?'])[-1]
        print(f'mutant fails as it should: {name} ({why.strip()})')
print('Open FS result check passed')
