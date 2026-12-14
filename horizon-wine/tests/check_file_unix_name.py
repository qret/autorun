#!/usr/bin/env python3
"""A file's unix name on Horizon for kernel32's wine_get_unix_file_name
(dlls/ntdll/unix/file.c: NtQueryInformationFile's WineFileUnixNameInformation,
horizon_unix_name_info; the switch file-unix-name in runtime.c).

wineserver answers WineFileUnixNameInformation in get_file_info (server/fd.c);
the Horizon server has no get_file_info and answered STATUS_NOT_IMPLEMENTED, so
wine_get_unix_file_name gave NULL for every file and the fork's Bink player sent
every movie from a file back to RAD's decoder (DmC: [BINK] fallback ...
reason=path, eight of eight). ntdll now answers it from the unix name
the server keeps (get_handle_unix_name), sized as server/fd.c sizes it.

The test runs kernel32's real wine_get_unix_file_name on the real branch of
NtQueryInformationFile with horizon_unix_name_info, against a server that keeps
a unix name per handle and answers get_file_info as the Horizon one does. First
the old way (file-unix-name off) gives NULL, the hypothesis; then the name, a
name longer than kernel32's first buffer, one a byte short of it (ASan sees a
write past it), a buffer too small for the head, and a handle without a name.
Each mutant must fail."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
file_c0 = (root / 'dlls/ntdll/unix/file.c').read_text(errors='surrogateescape')
kernel32 = (root / 'dlls/kernel32/path.c').read_text(errors='surrogateescape')
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')


def function(source, head):
    start = source.index(head)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def branch(file_c):
    query = function(file_c, 'NTSTATUS WINAPI NtQueryInformationFile(')
    start = query.index('    if (class == WineFileUnixNameInformation)\n')
    return query[start:query.index('    if (class <= 0 || class >= FileMaximumInformation)', start)]


FIXTURE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
typedef wchar_t WCHAR;
typedef void *HANDLE;
typedef int BOOL;
typedef unsigned int ULONG, DWORD, NTSTATUS, ACCESS_MASK;
typedef unsigned short USHORT;
typedef unsigned long ULONG_PTR;
typedef const WCHAR *LPCWSTR;
typedef char *LPSTR;
#define CDECL
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_BUFFER_OVERFLOW 0x80000005
#define STATUS_INFO_LENGTH_MISMATCH 0xc0000004
#define STATUS_INVALID_HANDLE 0xc0000008
#define STATUS_NOT_IMPLEMENTED 0xc0000002
#define STATUS_NO_MEMORY 0xc0000017
#define GENERIC_READ 0x80000000
#define SYNCHRONIZE 0x00100000
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_SYNCHRONOUS_IO_NONALERT 0x20
#define FILE_DIRECTORY_FILE 1
#define CP_UNIXCP 65010
typedef struct { USHORT Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
typedef struct { ULONG Length; HANDLE RootDirectory; UNICODE_STRING *ObjectName; ULONG Attributes; } OBJECT_ATTRIBUTES;
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
typedef struct { ULONG Length; char Name[1]; } WINE_FILE_UNIX_NAME_INFORMATION;
enum { WineFileUnixNameInformation = 1000, FileMaximumInformation = 80 };
#define InitializeObjectAttributes( a, n, at, r, s ) \
    ((a)->Length = sizeof(*(a)), (a)->ObjectName = (n), (a)->Attributes = (at), (a)->RootDirectory = (r))

static const char *server_name;   /* the unix name the server keeps, NULL: none */
static int server_calls;
static unsigned int last_error;
static void SetLastError( unsigned int e ) { last_error = e; }
static unsigned int RtlNtStatusToDosError( NTSTATUS s ) { return s; }
static BOOL set_ntstatus( NTSTATUS status ) { if (status) SetLastError( RtlNtStatusToDosError( status ) ); return !status; }
static HANDLE GetProcessHeap( void ) { return (HANDLE)1; }
static void *RtlAllocateHeap( HANDLE h, ULONG f, size_t n ) { (void)h; (void)f; return malloc( n ); }
static BOOL RtlFreeHeap( HANDLE h, ULONG f, void *p ) { (void)h; (void)f; free( p ); return TRUE; }
static void RtlFreeUnicodeString( UNICODE_STRING *s ) { free( s->Buffer ); }
static BOOL CloseHandle( HANDLE h ) { (void)h; return TRUE; }
static BOOL RtlDosPathNameToNtPathName_U( LPCWSTR dos, UNICODE_STRING *nt, void *a, void *b )
{
    size_t n = 0, i;
    (void)a; (void)b;
    while (dos[n]) n++;   /* 16-bit WCHAR (-fshort-wchar): not libc's wcslen */
    nt->Buffer = malloc( (n + 5) * sizeof(WCHAR) );
    nt->Buffer[0] = '\\'; nt->Buffer[1] = '?'; nt->Buffer[2] = '?'; nt->Buffer[3] = '\\';
    for (i = 0; i <= n; i++) nt->Buffer[4 + i] = dos[i];
    nt->Length = (n + 4) * sizeof(WCHAR);
    nt->MaximumLength = nt->Length + sizeof(WCHAR);
    return TRUE;
}
static NTSTATUS NtOpenFile( HANDLE *h, ACCESS_MASK a, OBJECT_ATTRIBUTES *attr, IO_STATUS_BLOCK *io, ULONG s, ULONG o )
{ (void)a; (void)attr; (void)io; (void)s; (void)o; *h = (HANDLE)0x40; return STATUS_SUCCESS; }
static int WideCharToMultiByte( unsigned int cp, ULONG f, const WCHAR *w, int n, char *out, int size, void *d, void *u )
{ (void)cp; (void)f; (void)w; (void)n; (void)out; (void)size; (void)d; (void)u; abort(); }

/* The Horizon server: get_handle_unix_name, and no get_file_info. */
static unsigned int server_get_unix_name( HANDLE handle, char **unix_name )
{
    (void)handle;
    server_calls++;
    if (!server_name) return STATUS_INVALID_HANDLE;
    *unix_name = strdup( server_name );
    return *unix_name ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}
static NTSTATUS server_get_file_info( HANDLE h, IO_STATUS_BLOCK *io, void *p, ULONG len, int c )
{ (void)h; (void)p; (void)len; (void)c; io->Information = 0; return io->Status = STATUS_NOT_IMPLEMENTED; }

static int wine_nx_file_unix_name = 1;
@HELPER@

static NTSTATUS NtQueryInformationFile( HANDLE handle, IO_STATUS_BLOCK *io, void *ptr, ULONG len, int class )
{
    unsigned int status;

    io->Information = 0;
@BRANCH@
    (void)status;
    abort();
}

@KERNEL32@

int main( void )
{
    char *name, long_name[600], edge[300];
    IO_STATUS_BLOCK io;
    char small[2];

    /* As before: the server's answer, no name (the hypothesis). */
    server_name = "sdmc:/switch/wine/drive_c/Games/DmC/DevilGame/Movies/cs00_020_OpeningCredits.bik";
    wine_nx_file_unix_name = 0;
    assert( !wine_get_unix_file_name( L"C:\\Games\\DmC\\DevilGame\\Movies\\cs00_020_OpeningCredits.bik" ) );
    printf( "server's answer: no name, error %#x\n", last_error );
    wine_nx_file_unix_name = 1;

    /* The name. */
    name = wine_get_unix_file_name( L"C:\\Games\\DmC\\DevilGame\\Movies\\cs00_020_OpeningCredits.bik" );
    assert( name && !strcmp( name, server_name ) );
    printf( "unix name: %s\n", name );
    free( name );

    /* Longer than kernel32's first 256 bytes: asked again with the size the
     * first answer said. */
    memset( long_name, 'a', sizeof(long_name) - 1 );
    memcpy( long_name, "sdmc:/", 6 );
    long_name[sizeof(long_name) - 1] = 0;
    server_name = long_name;
    name = wine_get_unix_file_name( L"C:\\x.bik" );
    assert( name && !strcmp( name, long_name ) );
    free( name );
    /* 253 bytes: the head and the name need 257, one past 256. */
    memset( edge, 'b', sizeof(edge) );
    memcpy( edge, "sdmc:/", 6 );
    edge[253] = 0;
    server_name = edge;
    name = wine_get_unix_file_name( L"C:\\y.bik" );
    assert( name && !strcmp( name, edge ) );
    free( name );

    /* Smaller than the head; a handle without a name. */
    assert( NtQueryInformationFile( (HANDLE)0x40, &io, small, sizeof(small), WineFileUnixNameInformation ) ==
            STATUS_INFO_LENGTH_MISMATCH && !io.Information );
    /* What the call says it gave, as server/fd.c: all of it, or the head. */
    {
        char buffer[64];
        WINE_FILE_UNIX_NAME_INFORMATION *info = (void *)buffer;
        server_name = "sdmc:/a.bik";
        assert( !NtQueryInformationFile( (HANDLE)0x40, &io, buffer, sizeof(buffer), WineFileUnixNameInformation ) &&
                io.Information == offsetof( WINE_FILE_UNIX_NAME_INFORMATION, Name[11] ) && info->Length == 11 &&
                !memcmp( info->Name, "sdmc:/a.bik", 11 ) );
        assert( NtQueryInformationFile( (HANDLE)0x40, &io, buffer, 8, WineFileUnixNameInformation ) ==
                STATUS_BUFFER_OVERFLOW && io.Information == sizeof(*info) && info->Length == 11 );
    }
    server_name = NULL;
    assert( !wine_get_unix_file_name( L"C:\\z.bik" ) );
    printf( "file unix name: all cases pass\n" );
    return 0;
}
'''


def build_run(tmp, name, file_c):
    helper = function(file_c, 'static unsigned int horizon_unix_name_info(')
    code = (FIXTURE.replace('@HELPER@', helper).replace('@BRANCH@', branch(file_c))
            .replace('@KERNEL32@', function(kernel32, 'char * CDECL wine_get_unix_file_name(')))
    src = Path(tmp) / f'{name}.c'
    src.write_text(code)
    exe = Path(tmp) / name
    built = subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-fshort-wchar', '-D__SWITCH__', '-Wall',
                            '-Wno-unused-function', '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        return False, built.stderr
    ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return ran.returncode == 0, ran.stdout + ran.stderr


with tempfile.TemporaryDirectory() as tmp:
    passed, output = build_run(tmp, 'unix_name', file_c0)
    print(output, end='')
    assert passed, output
    mutants = [
        ('the switch ignored', '        if (wine_nx_file_unix_name)\n', '        if (1)\n'),
        ('left to the server', '        if (wine_nx_file_unix_name)\n', '        if (0)\n'),
        ('the length not told on overflow', '    info->Length = name_len;\n    if (len < need)\n',
         '    if (len < need)\n'),
        ('the head not counted', 'need = offsetof( WINE_FILE_UNIX_NAME_INFORMATION, Name[name_len] );',
         'need = name_len;'),
        ('no head check', '    if (len < sizeof(*info)) return io->Status = STATUS_INFO_LENGTH_MISMATCH;\n', ''),
        ('success without the size', '    io->Information = need;\n    return io->Status = STATUS_SUCCESS;',
         '    return io->Status = STATUS_SUCCESS;'),
    ]
    for label, old, new in mutants:
        assert file_c0.count(old) == 1, label
        passed, output = build_run(tmp, 'mutant', file_c0.replace(old, new))
        assert not passed, f'mutant passes: {label}'
        print(f'mutant fails as it should: {label}')

assert 'int wine_nx_file_unix_name = 1;' in file_c0
assert 'wine_nx_file_unix_name = wine_nx_config_bool( &runtime_config, "file-unix-name", 1 );' in runtime
assert 'extern int wine_nx_file_unix_name __attribute__((weak));' in runtime
print('File unix name on Horizon: all cases and mutants pass')
