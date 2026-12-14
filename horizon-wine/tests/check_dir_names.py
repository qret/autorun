#!/usr/bin/env python3
"""Names out of ASCII and Wine's mask rules in the Horizon server's directory
listing (dlls/ntdll/unix/horizon.c: horizon_server_handle_query_directory_file,
horizon_server_utf16_name_len, horizon_server_write_utf16_name,
horizon_server_dir_name_matches; dlls/ntdll/unix/file.c:
horizon_directory_name_matches, horizon_directory_short_name and the short
names horizon_query_directory_file gives; the switch dir-names-wine in
runtime.c).

The server gave each byte of a card name's UTF-8 as a UTF-16 character of its
own, matched masks in ASCII with '?' for every other character, and had no
short names (Carafe 0139, 0140). The test runs the real handler over a folder
of names in Cyrillic, Japanese, an emoji, a long name and plain ones: first
with the switch off, where "Сохранение1.sav" comes out byte by byte (the bug);
then the names as Python encodes them in UTF-16, masks in Cyrillic and
Japanese matched without case, a long name found by its short name, a legal
8.3 name with none, kernelbase's "*.*", and the mask a scan keeps as Wine's
dir_data_cache does. Each mutant must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from wine_names_fixture import function, wine_names  # noqa: E402

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon0 = (unix / 'horizon.c').read_text(errors='surrogateescape')
file_c0 = (unix / 'file.c').read_text(errors='surrogateescape')
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')

NAMES = ['Сохранение1.sav', 'сохранение2.SAV', 'Save.dat', 'セーブ.dat', 'LongFileName.dat', 'README',
         'a.b.c', '\U0001F600x.txt']

FIXTURE = r'''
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
static struct horizon_server_object object;
static struct horizon_server_handle_entry entry = { 1, &object };
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    return handle == 1 ? &entry : NULL;
}
static struct { unsigned int error, units; WCHAR name[600]; } last;
static int horizon_server_write_reply( int fd, const void *reply, unsigned int size, const void *data, unsigned int len )
{
    const struct horizon_query_directory_file_reply *r = reply;
    (void)fd; assert( size == sizeof(*r) );
    last.error = r->header.error;
    last.units = 0;
    if (len)
    {
        const struct horizon_directory_file_entry *e = data;
        assert( e->name_len % 2 == 0 && e->name_len < sizeof(last.name) && sizeof(*e) + e->name_len <= len );
        last.units = e->name_len / 2;
        memcpy( last.name, e + 1, e->name_len );
    }
    return 0;
}
@HELPERS@
@STREAMS@
@HANDLER@

static struct horizon_server_connection connection = { -1 };
static const char *folder;

static void query( int restart, const char *mask )
{
    struct horizon_query_directory_file_request request;
    WCHAR data[64];
    DWORD bytes = 0;

    memset( &request, 0, sizeof(request) );
    request.header.reply_size = 4096;
    request.handle = 1;
    request.restart_scan = restart;
    if (mask) RtlUTF8ToUnicodeN( data, sizeof(data), &bytes, mask, strlen( mask ) );
    horizon_server_handle_query_directory_file( &connection, (void *)&request, (void *)data, bytes );
}

/* The handle opened afresh: no mask, no scan. */
static void reopen( void )
{
    horizon_dir_stream_drop( &object );
    free( object.dir_mask );
    free( object.dir_mask_wide );
    memset( &object, 0, sizeof(object) );
    object.type = HORIZON_SERVER_OBJECT_FILE;
    object.file_is_dir = 1;
    object.file_name = (char *)folder;
}

static void print_name( void )
{
    unsigned int i;
    for (i = 0; i < last.units; i++) printf( "%04x", last.name[i] );
    printf( "," );
}

/* One scan to its end, its names in hex UTF-16; the first query restarts with
 * mask, the second gives next_mask as a continuation. */
static void scan( const char *label, const char *mask, const char *next_mask )
{
    printf( "SCAN %s:", label );
    query( 1, mask );
    if (!last.error) { print_name(); query( 0, next_mask ); }
    while (!last.error) { print_name(); query( 0, NULL ); }
    assert( last.error == 0x80000006u || last.error == 0xc000000fu );  /* NO_MORE_FILES, NO_SUCH_FILE */
    printf( "\n" );
}

int main( int argc, char **argv )
{
    static const WCHAR long_name[] = { 'L','o','n','g','F','i','l','e','N','a','m','e','.','d','a','t' };
    WCHAR short_name[13], cyrillic[40], kernelbase[] = { '*', '"', '*' };
    char short_utf8[13], short_mask[16];
    DWORD bytes;
    unsigned int i, n;

    assert( argc == 2 && setlocale( LC_ALL, "C.UTF-8" ) );
    folder = argv[1];

    /* As before: each byte a character. */
    wine_nx_dir_names_wine = 0;
    reopen();
    scan( "off", NULL, NULL );
    wine_nx_dir_names_wine = 1;

    reopen(); scan( "all", NULL, NULL );
    reopen(); scan( "cyrillic", "сохранение*", NULL );
    reopen(); scan( "cyrillic-one", "СОХРАНЕНИЕ1*", NULL );
    reopen(); scan( "sav", "*.sav", NULL );
    reopen(); scan( "japanese", "セーブ*", NULL );
    reopen(); scan( "question", "Save.???", NULL );
    reopen(); scan( "nothing", "Сохр", NULL );

    /* Short names, as Wine makes them: the long name found by its own. */
    n = horizon_directory_short_name( long_name, 16, short_name );
    for (i = 0; i < n; i++) short_utf8[i] = short_name[i];
    short_utf8[n] = 0;
    printf( "SHORT %s\n", short_utf8 );
    reopen(); scan( "short", short_utf8, NULL );
    memcpy( short_mask, short_utf8, 5 );
    strcpy( short_mask + 5, "*" );
    reopen(); scan( "short-prefix", short_mask, NULL );
    reopen(); scan( "short-legal", "READ~*", NULL );
    RtlUTF8ToUnicodeN( cyrillic, sizeof(cyrillic), &bytes, "Сохранение1.sav", strlen( "Сохранение1.sav" ) );
    n = horizon_directory_short_name( cyrillic, bytes / 2, short_name );
    for (i = 0; i < n; i++) short_utf8[i] = short_name[i] < 0x80 ? short_name[i] : '#';
    short_utf8[n] = 0;
    printf( "SHORT %s\n", short_utf8 );
    assert( horizon_directory_name_matches( long_name, 16, kernelbase, sizeof(kernelbase) ) );

    /* kernelbase's "*.*" (fixup_mask): every name, with a dot or not. */
    {
        char star[] = "*\"*";
        reopen(); scan( "star-dot-star", star, NULL );
    }

    /* The mask a scan keeps, as Wine's dir_data_cache: a continuation's own
     * mask is not looked at, a restart without one keeps it, a restart with
     * one replaces it. */
    reopen();
    scan( "kept-on-continuation", "*.dat", "README" );
    scan( "kept-on-restart", NULL, NULL );
    scan( "replaced-on-restart", "README", NULL );
    reopen();
    puts( "DONE" );
    return 0;
}
'''


def hexes(name):
    data = name.encode('utf-16-le')
    return ''.join('%04x' % int.from_bytes(data[i:i + 2], 'little') for i in range(0, len(data), 2))


def source(horizon, file_c):
    statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_(?:INVALID_PARAMETER|NO_MEMORY|INVALID_HANDLE|'
                                    r'OBJECT_TYPE_MISMATCH|INFO_LENGTH_MISMATCH|NO_MORE_FILES|NO_SUCH_FILE) .*$',
                                    horizon, re.M))

    def struct(name):
        start = horizon.index('struct %s\n{' % name)
        return horizon[start:horizon.index('};', start) + 2]

    helpers = '\n\n'.join(function(horizon, name) for name in (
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
    streams = horizon[horizon.index('#define HORIZON_DIR_STREAMS'):
                      horizon.index('static int horizon_server_handle_query_directory_file(')]
    return (FIXTURE.replace('@NAMES@', wine_names(file_c)).replace('@STATUSES@', statuses)
            .replace('@STRUCTS@', '\n'.join(struct(name) for name in (
                'horizon_server_request_header', 'horizon_server_reply_header', 'horizon_directory_file_entry',
                'horizon_query_directory_file_request', 'horizon_query_directory_file_reply')))
            .replace('@HELPERS@', helpers)
            .replace('@STREAMS@', streams)
            .replace('@HANDLER@', function(horizon, 'static int horizon_server_handle_query_directory_file(')))


def run(work, label, horizon, file_c):
    c = work / f'{label}.c'
    c.write_text(source(horizon, file_c), encoding='utf-8')
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', '-Wno-multichar',
                            '-fsanitize=address,undefined', '-I', str(unix), str(c), '-o', str(work / label)],
                           capture_output=True, text=True)
    if built.returncode:
        return None, built.stderr
    ran = subprocess.run([str(work / label), str(work / 'folder')], capture_output=True, text=True,
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'), timeout=120)
    if ran.returncode:
        return None, ran.stdout + ran.stderr
    scans, shorts = {}, []
    for line in ran.stdout.splitlines():
        if line.startswith('SCAN '):
            label_, names = line[5:].split(':', 1)
            scans[label_] = sorted(n for n in names.split(',') if n)
        elif line.startswith('SHORT '):
            shorts.append(line[6:])
    return (scans, shorts), ran.stdout


def check(result):
    """Raises AssertionError where the listing is not as it should be."""
    scans, shorts = result
    dots = [hexes('.'), hexes('..')]
    named = lambda *names: sorted(hexes(n) for n in names)
    plain = lambda label: [n for n in scans[label] if n not in dots]
    # The switch off: the old listing, byte by byte (what was wrong).
    widened = ''.join('%04x' % b for b in 'Сохранение1.sav'.encode('utf-8'))
    assert widened in scans['off'] and hexes('Сохранение1.sav') not in scans['off'], 'off'
    assert scans['all'] == sorted(dots + [hexes(n) for n in NAMES]), 'all'
    assert plain('cyrillic') == named('Сохранение1.sav', 'сохранение2.SAV'), 'cyrillic'
    assert plain('cyrillic-one') == named('Сохранение1.sav'), 'cyrillic-one'
    assert plain('sav') == named('Сохранение1.sav', 'сохранение2.SAV'), 'sav'
    assert plain('japanese') == named('セーブ.dat'), 'japanese'
    assert plain('question') == named('Save.dat'), 'question'
    assert plain('nothing') == [], 'nothing'
    assert re.fullmatch(r'LONG~[A-Z0-5]{3}\.DAT', shorts[0]), shorts
    assert re.fullmatch(r'_{4}~[A-Z0-5]{3}\.SAV', shorts[1]), shorts
    assert plain('short') == named('LongFileName.dat'), 'short'
    assert plain('short-prefix') == named('LongFileName.dat'), 'short-prefix'
    assert plain('short-legal') == [], 'short-legal'
    assert plain('star-dot-star') == named(*NAMES), 'star-dot-star'
    dat = named('Save.dat', 'セーブ.dat', 'LongFileName.dat')
    assert plain('kept-on-continuation') == dat, 'kept-on-continuation'
    assert plain('kept-on-restart') == dat, 'kept-on-restart'
    assert plain('replaced-on-restart') == named('README'), 'replaced-on-restart'


work = Path(tempfile.mkdtemp(prefix='horizon-dir-names-'))
try:
    (work / 'folder').mkdir()
    for name in NAMES:
        (work / 'folder' / name).write_bytes(b'')
    result, output = run(work, 'names', horizon0, file_c0)
    assert result, output
    check(result)
    print(output, end='')
    print('names and masks: all cases pass')

    mutants = [
        ('horizon.c', 'name length byte by byte',
         '    if (!wine_nx_dir_names_wine) return strlen( name ) * sizeof(unsigned short);\n',
         '    return strlen( name ) * sizeof(unsigned short);\n'),
        ('horizon.c', 'name written byte by byte',
         '    if (name && wine_nx_dir_names_wine)\n    {\n        RtlUTF8ToUnicodeN',
         '    if (0)\n    {\n        RtlUTF8ToUnicodeN'),
        ('horizon.c', 'ASCII matching', '    if (!wine_nx_dir_names_wine) return horizon_server_wildcard_match(',
         '    return horizon_server_wildcard_match('),
        ('horizon.c', 'the switch not heard', '    if (!wine_nx_dir_names_wine) return strlen',
         '    if (0) return strlen'),
        ('horizon.c', 'mask replaced on a continuation',
         '        if (mask_changed && (!wine_nx_dir_names_wine || !object->dir_queried || request->restart_scan))',
         '        if (mask_changed)'),
        ('horizon.c', 'a restart drops the mask',
         '    else if (request->restart_scan && !wine_nx_dir_names_wine) mask_changed = 1;',
         '    else if (request->restart_scan) mask_changed = 1;'),
        ('horizon.c', 'mask one character short',
         '            object->dir_mask_bytes = new_mask_wide ? data_size : 0;',
         '            object->dir_mask_bytes = new_mask_wide ? data_size - 2 : 0;'),
        ('file.c', 'no short names', '    return short_length && match_filename( short_name, short_length, &pattern );',
         '    return FALSE;'),
        ('file.c', 'a short name for a legal 8.3 name',
         '    if (length && !is_legal_8dot3_name( name, length ))\n        short_length = hash_short_file_name',
         '    if (length)\n        short_length = hash_short_file_name'),
        ('file.c', 'short name not upper case', '    short_name[short_length] = 0;\n    wcsupr( short_name );',
         '    short_name[short_length] = 0;'),
    ]
    for where, label, old, new in mutants:
        horizon, file_c = horizon0, file_c0
        if where == 'horizon.c':
            assert horizon.count(old) == 1, label
            horizon = horizon.replace(old, new)
        else:
            assert file_c.count(old) == 1, label
            file_c = file_c.replace(old, new)
        result, output = run(work, 'mutant', horizon, file_c)
        try:
            assert result, output
            check(result)
        except AssertionError as error:
            print(f'mutant fails as it should: {label} ({str(error).splitlines()[0][:80] if str(error) else "?"})')
            continue
        raise SystemExit(f'mutant passes: {label}')
finally:
    shutil.rmtree(work, ignore_errors=True)

# horizon_query_directory_file gives the short name it matched by, under the switch.
client = function(file_c0, 'static NTSTATUS horizon_query_directory_file(')
assert 'if (wine_nx_dir_names_wine) horizon_directory_short_name( long_name, name_chars, short_name );' in client
assert 'names.short_name = short_name;' in client
assert 'extern int wine_nx_dir_names_wine __attribute__((weak));' in runtime
assert 'wine_nx_dir_names_wine = wine_nx_config_bool( &runtime_config, "dir-names-wine", 1 );' in runtime
print('Directory names and masks on Horizon: all cases and mutants pass')
