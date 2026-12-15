#!/usr/bin/env python3
"""FSCTL_GET_OBJECT_ID of a file on the card (dlls/ntdll/unix/file.c:
NtFsControlFile, horizon_file_object_id; horizon_unix_path_hash in
horizon_file_access.h; the switch object-id-from-path in runtime.c).

Wine answers the id with st_dev and st_ino; libnx's sdmc devoptab gives 0 for
both to every file, so all files had one id, and kernelbase's CopyFileExW
(is_same_file) refused CopyFile(src, dst, FALSE) over any file that exists
with ERROR_SHARING_VIOLATION. Carafe found it (patch 0141). The id of a file
without an inode is now a hash of its unix name, alike for the names
horizon_unix_path_equal calls equal (case, doubled and trailing slashes), so a
copy onto itself is still refused.

The test runs kernelbase's real is_same_file over the real branch of
NtFsControlFile, with a server that keeps a unix name and an inode per handle.
First the switch off: two files are one (the bug). Then two files, one file
under two spellings, files with inodes, a handle fstat fails on, a handle with
no unix name; then pairs of names at random, hashed alike exactly when
horizon_unix_path_equal calls them equal. Each mutant must fail."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
file_c0 = (root / 'dlls/ntdll/unix/file.c').read_text(errors='surrogateescape')
header0 = (root / 'dlls/ntdll/unix/horizon_file_access.h').read_text(errors='surrogateescape')
kernelbase = (root / 'dlls/kernelbase/file.c').read_text(errors='surrogateescape')
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')


def function(source, head):
    start = source.index(head)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def case(file_c):
    start = file_c.index('    case FSCTL_GET_OBJECT_ID:\n')
    return file_c[start:file_c.index('    case FSCTL_SET_SPARSE:', start)]


FIXTURE = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef void *HANDLE;
typedef int BOOL;
typedef unsigned char BYTE;
typedef int LONG;
typedef unsigned int ULONG, NTSTATUS;
typedef unsigned long ULONG_PTR;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_BUFFER_TOO_SMALL 0xc0000023
#define STATUS_INVALID_HANDLE 0xc0000008
#define STATUS_OBJECT_TYPE_MISMATCH 0xc0000024
#define STATUS_NO_MEMORY 0xc0000017
#define FSCTL_GET_OBJECT_ID 0x0009009c
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
typedef struct { BYTE ObjectId[16]; BYTE ExtendedInfo[48]; } FILE_OBJECTID_BUFFER;
#define InterlockedExchange( p, v ) __atomic_exchange_n( (p), (v), __ATOMIC_SEQ_CST )
static NTSTATUS errno_to_status( int err ) { return 0xc0010000u | err; }
@HEADER@

/* Handles: a unix name (NULL: none) and an inode; fstat fails on bad ones. */
static struct { const char *name; unsigned long ino; int bad; } handles[16];
static int traces;
void wine_nx_runtime_trace( const char *msg );
void wine_nx_runtime_trace( const char *msg ) { traces++; printf( "%s\n", msg ); }
static unsigned int server_get_unix_fd( HANDLE h, ULONG access, int *fd, int *needs_close, void *a, void *b )
{ (void)access; (void)a; (void)b; *fd = (int)(ULONG_PTR)h; *needs_close = 0; return STATUS_SUCCESS; }
static int fake_fstat( int fd, struct stat *st )
{
    memset( st, 0, sizeof(*st) );
    if (handles[fd].bad) { errno = EIO; return -1; }
    st->st_ino = handles[fd].ino;
    return 0;
}
#define fstat fake_fstat
static unsigned int server_get_unix_name( HANDLE h, char **unix_name )
{
    const char *name = handles[(ULONG_PTR)h].name;
    if (!name) return STATUS_OBJECT_TYPE_MISMATCH;
    *unix_name = strdup( name );
    return *unix_name ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

@HELPER@

static NTSTATUS NtFsControlFile( HANDLE handle, HANDLE event, void *apc, void *apc_context, IO_STATUS_BLOCK *io,
                                 ULONG code, void *in_buffer, ULONG in_size, void *out_buffer, ULONG out_size )
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG size = 0;
    (void)event; (void)apc; (void)apc_context; (void)in_buffer; (void)in_size;
    switch (code)
    {
@CASE@
    default: abort();
    }
    io->Status = status;
    io->Information = size;
    return status;
}

@SAME@

static HANDLE h( int i, const char *name, unsigned long ino, int bad )
{
    handles[i].name = name; handles[i].ino = ino; handles[i].bad = bad;
    return (HANDLE)(ULONG_PTR)i;
}

static unsigned int seed = 12345;
static unsigned int next( void ) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

int main( void )
{
    HANDLE save = h( 1, "sdmc:/switch/wine/drive_c/users/Public/Saves/slot1.sav", 0, 0 );
    HANDLE temp = h( 2, "sdmc:/switch/wine/drive_c/users/Public/Saves/slot1.tmp", 0, 0 );
    HANDLE again = h( 3, "sdmc:/switch/wine/drive_c/users/Public/Saves/slot1.sav", 0, 0 );
    HANDLE spelled = h( 4, "sdmc:/switch//wine/drive_c/USERS/Public/Saves/Slot1.SAV/", 0, 0 );
    HANDLE ino_a = h( 5, "romfs:/a.dat", 7, 0 ), ino_b = h( 6, "romfs:/a.dat", 8, 0 ), ino_a2 = h( 7, "romfs:/b.dat", 7, 0 );
    HANDLE bad = h( 8, "sdmc:/switch/wine/drive_c/users/Public/Saves/slot1.sav", 0, 1 );
    HANDLE nameless = h( 9, NULL, 0, 0 );
    FILE_OBJECTID_BUFFER id;
    IO_STATUS_BLOCK io;
    char a[48], b[48];
    int i, equal_pairs = 0;

    /* As before: every file on the card is one file (the bug). */
    wine_nx_object_id_from_path = 0;
    assert( is_same_file( save, temp ) );
    printf( "switch off: two files on the card are one\n" );
    wine_nx_object_id_from_path = 1;

    assert( !is_same_file( save, temp ) && !is_same_file( temp, save ) );
    assert( is_same_file( save, again ) && is_same_file( save, spelled ) && is_same_file( save, save ) );
    /* Files with inodes: Wine's answer, the name not looked at. */
    assert( !is_same_file( ino_a, ino_b ) && is_same_file( ino_a, ino_a2 ) );
    /* fstat failing, a handle with no name: an error, never "the same". */
    assert( NtFsControlFile( bad, 0, 0, 0, &io, FSCTL_GET_OBJECT_ID, NULL, 0, &id, sizeof(id) ) == (0xc0010000u | EIO) );
    assert( !is_same_file( bad, save ) );
    assert( NtFsControlFile( nameless, 0, 0, 0, &io, FSCTL_GET_OBJECT_ID, NULL, 0, &id, sizeof(id) ) ==
            STATUS_OBJECT_TYPE_MISMATCH && !is_same_file( nameless, h( 10, NULL, 0, 0 ) ) );
    assert( NtFsControlFile( save, 0, 0, 0, &io, FSCTL_GET_OBJECT_ID, NULL, 0, &id, sizeof(id) - 1 ) ==
            STATUS_BUFFER_TOO_SMALL );
    assert( !NtFsControlFile( save, 0, 0, 0, &io, FSCTL_GET_OBJECT_ID, NULL, 0, &id, sizeof(id) ) &&
            io.Information == sizeof(id) );
    for (i = 16; i < (int)sizeof(id); i++) assert( !((BYTE *)&id)[i] );   /* ExtendedInfo zeroed */
    assert( traces == 1 );

    /* Names at random: hashed alike exactly when horizon_unix_path_equal calls
     * them equal, both halves of the id told apart. */
    for (i = 0; i < 200000; i++)
    {
        static const char chars[] = "aAbB/./";
        unsigned char ha[16], hb[16];
        int n = 1 + next() % 12, j, k = 0, equal;

        for (j = 0; j < n; j++) a[j] = chars[next() % 7];
        a[n] = 0;
        if (next() % 2)   /* b spelled from a: case flipped, slashes doubled or added at the end */
        {
            for (j = 0; j < n && k < 40; j++)
            {
                char c = a[j];
                if (next() % 3 == 0 && c >= 'a' && c <= 'z') c -= 'a' - 'A';
                else if (next() % 3 == 0 && c >= 'A' && c <= 'Z') c += 'a' - 'A';
                b[k++] = c;
                if (c == '/' && next() % 2) b[k++] = '/';
            }
            if (next() % 2) b[k++] = '/';
            b[k] = 0;
        }
        else
        {
            n = 1 + next() % 12;
            for (j = 0; j < n; j++) b[j] = chars[next() % 7];
            b[n] = 0;
        }
        equal = horizon_unix_path_equal( a, b );
        equal_pairs += equal;
        horizon_unix_path_hash( a, ha );
        horizon_unix_path_hash( b, hb );
        if (equal) assert( !memcmp( ha, hb, 16 ) );
        else assert( memcmp( ha, hb, 8 ) && memcmp( ha + 8, hb + 8, 8 ) );
    }
    assert( equal_pairs > 50000 );
    printf( "object id: all cases pass (%d equal pairs of names)\n", equal_pairs );
    return 0;
}
'''


def build_run(tmp, name, file_c, header):
    code = (FIXTURE.replace('@HEADER@', header[header.index('static inline int horizon_unix_path_equal('):
                                                header.rindex('#endif')])
            .replace('@HELPER@', file_c[file_c.index('int wine_nx_object_id_from_path = 1;'):
                                        file_c.index('/* Where path goes on below root')])
            .replace('@CASE@', case(file_c))
            .replace('@SAME@', function(kernelbase, 'static BOOL is_same_file(')))
    src = Path(tmp) / f'{name}.c'
    src.write_text(code)
    exe = Path(tmp) / name
    built = subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-D__SWITCH__', '-Wall', '-Wno-unused-function',
                            '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        return False, built.stderr
    ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    return ran.returncode == 0, ran.stdout + ran.stderr


with tempfile.TemporaryDirectory() as tmp:
    passed, output = build_run(tmp, 'object_id', file_c0, header0)
    print(output, end='')
    assert passed, output
    mutants = [
        ('file.c', 'the switch ignored', '            if (wine_nx_object_id_from_path)\n', '            if (1)\n'),
        ('file.c', 'never from the path', '            if (wine_nx_object_id_from_path)\n', '            if (0)\n'),
        ('file.c', 'the inode not used', '    if (st.st_ino)\n    {\n        memcpy', '    if (0)\n    {\n        memcpy'),
        ('file.c', 'fstat failing not seen',
         '    if (fstat( fd, &st ) == -1) return errno_to_status( errno );\n    memset( info, 0, sizeof(*info) );\n    if (st.st_ino)',
         '    fstat( fd, &st );\n    memset( info, 0, sizeof(*info) );\n    if (st.st_ino)'),
        ('file.c', 'traced every time', '    if (!InterlockedExchange( &reported, 1 ) && &wine_nx_runtime_trace)',
         '    if (&wine_nx_runtime_trace)'),
        ('header', 'case kept in the hash', "        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';\n", ''),
        ('header', 'slashes kept in the hash',
         "        while (path[0] == '/' && (path[1] == '/' || !path[1])) path++;\n        if (!(c = *path++)) break;",
         "        if (!(c = *path++)) break;"),
        ('header', 'one half of the id', '    memcpy( out + 8, &h2, sizeof(h2) );\n', ''),
    ]
    for where, label, old, new in mutants:
        text = file_c0 if where == 'file.c' else header0
        assert text.count(old) == 1, label
        text = text.replace(old, new)
        passed, output = build_run(tmp, 'mutant', text if where == 'file.c' else file_c0,
                                   text if where == 'header' else header0)
        assert not passed, f'mutant passes: {label}'
        print(f'mutant fails as it should: {label}')

assert 'extern int wine_nx_object_id_from_path __attribute__((weak));' in runtime
assert 'wine_nx_object_id_from_path = wine_nx_config_bool( &runtime_config, "object-id-from-path", 1 );' in runtime
print('Object id of a file on the card: all cases and mutants pass')
