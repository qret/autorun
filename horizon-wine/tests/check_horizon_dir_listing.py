#!/usr/bin/env python3
"""The Horizon server's directory listing (horizon_server_handle_query_directory_file
in dlls/ntdll/unix/horizon.c) over a folder of 3000 files and a smaller one
changed while it is listed.

Each NtQueryDirectoryFile asks the server for one name. The server used to open
the directory again for each and read past every name before it, so a listing
of n names took n*n/2 reads of the card (autorunhq/autorun issue #41: Mass
Effect 2's 2893 files). It now keeps the stream a query stops in for the next
query of the same scan (horizon_dir_stream_take/keep), and closes every kept
stream before the server creates, deletes or renames anything.

The handler as it was, opening the directory for every query, is made from the
handler as it is by taking those few lines back out. Both run side by side over
the same requests, a few thousand of them at random (scans, restarts, masks,
replies too small for the name, files made and deleted between queries, more
scans at once than streams are kept), and must answer every one alike: the
same name, status and position. The new one must also read the big folder in
a number of readdir calls linear in its size. Then a few mutants of the
handler must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from wine_names_fixture import wine_names  # noqa: E402

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
source = (unix / 'horizon.c').read_text()
# Names are matched by Wine's rules in file.c (dir-names-wine, check_dir_names.py).
names = wine_names((unix / 'file.c').read_text(errors='surrogateescape'))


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


handler = function('static int horizon_server_handle_query_directory_file(')
streams = source[source.index('#define HORIZON_DIR_STREAMS'):source.index('static int horizon_server_handle_query_directory_file(')]

# Where the server changes what a directory holds, it closes the kept streams first.
close = function('static unsigned int horizon_server_close_object_handle(')
assert close.index('horizon_dir_streams_close();') < close.index('rmdir( object->file_name ) : unlink( object->file_name )')
rename = function('static int horizon_server_handle_set_fd_name_info(')
assert rename.index('horizon_dir_streams_close();') < rename.index('unlink( target )') < rename.index('rename( object->file_name, target )')
create = function('static int horizon_server_handle_create_file(')
assert create.index('horizon_dir_streams_close();') < create.index('mkdir( filename, 0777 )')
assert create.index('if (flags & O_CREAT) horizon_dir_streams_close();') < create.index('fd = open( filename, flags, 0666 );')
release = function('static void horizon_server_free_object(')
assert 'horizon_dir_stream_drop( object );' in release

# The handler as it was before streams were kept.
fresh = '        if ((dir = horizon_dir_stream_take( object, object->dir_enum_index ))) raw_index = object->dir_enum_index;\n        else if (!(dir = opendir( object->file_name )))'
keep = '    if (dir && !reply.header.error) horizon_dir_stream_keep( object, dir, raw_index );\n    else if (dir) closedir( dir );'
assert handler.count(fresh) == 1 and handler.count(keep) == 1
old_handler = (handler.replace(fresh, '        if (!(dir = opendir( object->file_name )))')
               .replace(keep, '    if (dir) closedir( dir );')
               .replace('horizon_server_handle_query_directory_file(', 'old_query_directory_file('))

statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_(?:INVALID_PARAMETER|NO_MEMORY|INVALID_HANDLE|'
                                r'OBJECT_TYPE_MISMATCH|INFO_LENGTH_MISMATCH) .*$', source, re.M))
helpers = '\n\n'.join(function(name) for name in (
    'static unsigned int horizon_server_utf16_name_len(',
    'static void horizon_server_write_utf16_name(',
    'static char horizon_server_ascii_lower(',
    'static int horizon_server_wildcard_match_tail(',
    'static int horizon_server_wildcard_match(',
    'static char *horizon_server_dir_mask_from_utf16(',
    'static int horizon_server_dir_name_matches(',
    'static int horizon_dir_entry_is_resource_fork(',
    'static void horizon_report_resource_fork(',
))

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
@NAMES@
#include "horizon_file_access.h"
@STATUSES@
#define HORIZON_SERVER_OBJECT_FILE 1
static void horizon_trace( const char *format, ... ) { (void)format; }
@STRUCTS@
struct horizon_server_connection { int reply_fd; };
struct horizon_server_object
{
    int type, file_is_dir, dir_queried;
    char *file_name, *dir_mask;
    WCHAR *dir_mask_wide;
    unsigned int dir_mask_bytes, dir_enum_index;
};
struct horizon_server_handle_entry { unsigned int handle; struct horizon_server_object *object; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static void wine_nx_runtime_trace( const char *message ) { (void)message; }
static unsigned int horizon_server_errno_status( int error ) { return 0xc0000000u | error; }

/* Every stream and every name read is counted. */
static unsigned long long reads, opened, closed;
static DIR *counted_opendir( const char *path ) { DIR *dir = opendir( path ); if (dir) opened++; return dir; }
static struct dirent *counted_readdir( DIR *dir ) { reads++; return readdir( dir ); }
static int counted_closedir( DIR *dir ) { closed++; return closedir( dir ); }
#define opendir counted_opendir
#define readdir counted_readdir
#define closedir counted_closedir

/* Requests name a handle; the two handlers each have their own objects. */
#define HANDLES 12
static struct horizon_server_object objects[2][HANDLES];
static struct horizon_server_handle_entry entries[2][HANDLES];
static int side;
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    return handle && handle <= HANDLES ? &entries[side][handle - 1] : NULL;
}
static struct { unsigned int error, total_len, size; char name[512]; } last;
static int horizon_server_write_reply( int fd, const void *reply, unsigned int size, const void *data, unsigned int len )
{
    const struct horizon_query_directory_file_reply *r = reply;
    unsigned int i;
    (void)fd; assert(size == sizeof(*r));
    last.error = r->header.error; last.total_len = r->total_len; last.size = len; last.name[0] = 0;
    if (len)
    {
        const struct horizon_directory_file_entry *e = data;
        const unsigned short *w = (const unsigned short *)(e + 1);
        assert(e->name_len < 2 * sizeof(last.name));
        for (i = 0; i < e->name_len / 2; i++) last.name[i] = (char)w[i];
        last.name[i] = 0;
    }
    return 0;
}
@HELPERS@
@STREAMS@
@HANDLER@
@OLD@
'''

tests = r'''
static unsigned int random_state = 12345;
static unsigned int next_random( void ) { return random_state = random_state * 1103515245u + 12345u; }
static struct connection_holder { struct horizon_server_connection c; } holder;

/* One request to one handler; its answer in last. */
static void query( int which, unsigned int handle, int restart, const char *mask, unsigned int reply_size )
{
    struct horizon_query_directory_file_request request;
    unsigned char data[64];
    unsigned int len = 0, i;

    memset( &request, 0, sizeof(request) );
    request.header.reply_size = reply_size;
    request.handle = handle;
    request.restart_scan = restart;
    if (mask) for (i = 0; mask[i]; i++, len += 2) { data[len] = mask[i]; data[len + 1] = 0; }
    side = which;
    if (which) old_query_directory_file( &holder.c, (void *)&request, data, len );
    else horizon_server_handle_query_directory_file( &holder.c, (void *)&request, data, len );
}

static void setup( unsigned int handle, const char *path )
{
    for (int s = 0; s < 2; s++)
    {
        struct horizon_server_object *o = &objects[s][handle - 1];
        if (o->file_name) { side = s; if (!s) horizon_dir_stream_drop( o ); free( o->file_name ); free( o->dir_mask ); free( o->dir_mask_wide ); }
        memset( o, 0, sizeof(*o) );
        o->type = HORIZON_SERVER_OBJECT_FILE; o->file_is_dir = 1; o->file_name = strdup( path );
        entries[s][handle - 1].handle = handle; entries[s][handle - 1].object = o;
    }
}

/* Both handlers, the same request: the same answer, and the scans stand alike. */
static unsigned long long compared;
static void both( unsigned int handle, int restart, const char *mask, unsigned int reply_size )
{
    char name[512];
    unsigned int error, total;

    query( 0, handle, restart, mask, reply_size );
    error = last.error; total = last.total_len; strcpy( name, last.name );
    query( 1, handle, restart, mask, reply_size );
    if (error != last.error || total != last.total_len || strcmp( name, last.name ) ||
        objects[0][handle - 1].dir_enum_index != objects[1][handle - 1].dir_enum_index)
    {
        printf( "differs at %llu: handle %u restart %d mask %s size %u: new %08x %s, old %08x %s\n", compared,
                handle, restart, mask ? mask : "-", reply_size, error, name, last.error, last.name );
        exit( 1 );
    }
    compared++;
}

/* A whole scan with the new handler: its names, and how many reads it took. */
static unsigned int scan( unsigned int handle, const char *mask, char (*names)[32], unsigned int max )
{
    unsigned int count = 0;
    query( 0, handle, 1, mask, 4096 );
    while (!last.error)
    {
        assert( count < max );
        snprintf( names[count++], 32, "%s", last.name );
        query( 0, handle, 0, NULL, 4096 );
    }
    assert( last.error == 0x80000006u || last.error == 0xc000000fu );
    return count;
}

int main( int argc, char **argv )
{
    static char new_names[3200][32], old_names[3200][32];
    const char *big = argv[1], *small = argv[2];
    unsigned int n = atoi( argv[3] ), count, old_count, i, step;
    unsigned long long before;
    char path[512];

    (void)argc;
    holder.c.reply_fd = -1;
    /* The big folder: a scan reads each name once, where it used to read n*n/2. */
    setup( 1, big );
    before = reads;
    count = scan( 1, "*", new_names, 3200 );
    assert( count == n + 2 );  /* ".", ".." and the files */
    printf( "full scan of %u names: %llu readdir calls\n", count, reads - before );
    assert( reads - before <= 2ull * (n + 2) );
    before = reads;
    count = scan( 1, "*.afc", new_names, 3200 );
    printf( "masked scan, %u of them: %llu readdir calls\n", count, reads - before );
    assert( reads - before <= 2ull * (n + 2) );
    /* The same names in the same order as the handler that opened the directory every time. */
    count = scan( 1, "*", new_names, 3200 );
    side = 1; before = reads; old_count = 0;
    query( 1, 1, 1, "*", 4096 );
    while (!last.error) { snprintf( old_names[old_count++], 32, "%s", last.name ); query( 1, 1, 0, NULL, 4096 ); }
    printf( "the same scan as it was: %llu readdir calls\n", reads - before );
    assert( count == old_count );
    for (i = 0; i < count; i++) assert( !strcmp( new_names[i], old_names[i] ) );

    /* At random, side by side, over the small folder: scans on several handles
     * at once (more than are kept), restarts, masks, replies too small for a
     * name, and files made and deleted between queries as the server does it. */
    for (i = 1; i <= HANDLES; i++) setup( i, i == 1 ? big : small );
    for (step = 0; step < 20000; step++)
    {
        unsigned int r = next_random(), handle = 1 + (r >> 8) % HANDLES;
        static const char *const masks[] = { NULL, NULL, NULL, "*", "*.afc", "f1*", "nothing", "._*" };
        switch ((r >> 4) % 16)
        {
        case 0:
            both( handle, 1, masks[(r >> 12) % 8], 4096 );
            break;
        case 1:
            both( handle, 0, NULL, (r >> 12) % 2 ? 8 : 12 );  /* too small for most names */
            break;
        case 2:
            snprintf( path, sizeof(path), "%s/f%u.%s", small, (r >> 12) % 400, (r >> 20) % 2 ? "afc" : "tfc" );
            pthread_mutex_lock( &horizon_server_objects_mutex );
            horizon_dir_streams_close();
            pthread_mutex_unlock( &horizon_server_objects_mutex );
            if ((r >> 24) % 2) unlink( path ); else close( open( path, O_CREAT | O_WRONLY, 0666 ) );
            break;
        default:
            both( handle, 0, NULL, 4096 );
            break;
        }
    }
    printf( "%llu requests answered alike by both handlers\n", compared );
    for (i = 1; i <= HANDLES; i++) { side = 0; horizon_dir_stream_drop( &objects[0][i - 1] ); }
    printf( "streams: %llu opened, %llu closed\n", opened, closed );
    assert( opened == closed );
    puts( "directory listing: linear, and the same listing as before passed" );
    return 0;
}
'''

source_text = (fixture.replace('@NAMES@', names).replace('@STATUSES@', statuses)
               .replace('@STRUCTS@', '\n'.join(struct(name) for name in (
                   'horizon_server_request_header', 'horizon_server_reply_header', 'horizon_directory_file_entry',
                   'horizon_query_directory_file_request', 'horizon_query_directory_file_reply')))
               .replace('@HELPERS@', helpers))


def run(name, streams_text, handler_text):
    text = (source_text.replace('@STREAMS@', streams_text).replace('@HANDLER@', handler_text)
            .replace('@OLD@', old_handler)) + tests
    c = work / (name + '.c')
    c.write_text(text)
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-I', str(unix), str(c), '-o', str(work / name)],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(work / name), str(big), str(small), str(count)], capture_output=True, text=True,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


work = Path(tempfile.mkdtemp(prefix='horizon-dir-listing-'))
big, small, count = work / 'CookedPC', work / 'Saves', 3000
big.mkdir()
small.mkdir()
for i in range(count):
    (big / ('f%04u.%s' % (i, ('afc', 'tfc', 'upk')[i % 3]))).write_bytes(b'')
for i in range(0, 400, 3):
    (small / ('f%u.afc' % i)).write_bytes(b'')
(small / 'f7.afc').write_bytes(b'')
(small / '._f7.afc').write_bytes(b'')  # a macOS fork, kept out of the listing
(small / '._orphan').write_bytes(b'')  # a fork of nothing, listed

result = run('handler', streams, handler)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

take = '        if (horizon_dir_streams[i].index == index) return dir;\n'
assert streams.count(take) == 1
mutants = {
    # what it was: a stream each query
    'no stream kept': (streams, handler.replace(keep, '    if (dir) closedir( dir );')),
    # a kept stream used wherever the scan stands
    'stream used at any place': (streams.replace(take, take.replace('== index', '== index || 1')), handler),
    # changes to the folder leave the streams open
    'streams kept over changes': (streams.replace('static void horizon_dir_streams_close(void)\n{',
                                                  'static void horizon_dir_streams_close(void)\n{\n    return;'),
                                  handler),
    # one stream at most
    'one stream': (streams.replace('#define HORIZON_DIR_STREAMS 8', '#define HORIZON_DIR_STREAMS 1'), handler),
}
for name, (streams_text, handler_text) in mutants.items():
    result = run(name.replace(' ', '-'), streams_text, handler_text)
    if name == 'one stream':
        # Still the same listing, only slower when scans interleave: not a fault.
        assert result.returncode == 0, result.stdout + result.stderr
        print('one kept stream: same listing, as it should be')
        continue
    assert result.returncode != 0, f'mutant survived: {name}\n' + result.stdout
    assert 'error:' not in result.stderr, result.stderr  # built, then failed
    why = ([l for l in result.stderr.splitlines() if 'Assertion' in l] or result.stdout.strip().splitlines() or ['?'])[-1]
    print(f'mutant fails as it should: {name} ({why})')
print(f'Directory listing check passed; scratch in {work}')
