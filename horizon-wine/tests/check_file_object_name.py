#!/usr/bin/env python3
"""A file's NT name on Horizon (dlls/ntdll/unix/file.c, horizon_file_object_name).

wineserver gives get_object_name the NT name a file was opened with; the
Horizon server knows no get_object_name and answers STATUS_NOT_IMPLEMENTED,
which kernelbase's GetFinalPathNameByHandleW turns into ERROR_INVALID_FUNCTION
(1). MSVC's std::filesystem::canonical stands on that call: the Steam emulator
of PUKEY GODDESS SHOT TRICK (USNA) stopped at "user data filesystem error,
code=1". NtQueryObject(ObjectNameInformation) now makes the name
from the unix name the server keeps, through the drives the other way.

The test runs the real code: the name, NtQueryObject's ObjectNameInformation
case and FileNameInformation from ntdll, and kernelbase's whole
GetFinalPathNameByHandleW on top of them, against a server that answers
get_object_name as the Horizon one does. First it shows the old way gives
error 1 for a folder under AppData (the hypothesis), then that the new one
gives \\\\?\\C:\\users\\... . Then each mutant must fail the same test."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
file_c = (root / 'dlls/ntdll/unix/file.c').read_text()
kernelbase = (root / 'dlls/kernelbase/file.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
protocol = (root / 'include/wine/server_protocol.h').read_text()
errors = (root / 'dlls/ntdll/error.h').read_text()
paths = (root / 'dlls/ntdll/unix/horizon_runtime_paths.h').read_text()


def function(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def between(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start)]


# The facts behind the hypothesis, from the sources.
requests = between(protocol, 'enum request\n{', 'REQ_NB_REQUESTS').split('\n')[2:]
requests = [r.strip().rstrip(',') for r in requests if r.strip().startswith('REQ_')]
assert requests.index('REQ_get_object_name') == 247 and requests.index('REQ_get_object_info') == 246
assert '#define HORIZON_REQ_GET_OBJECT_INFO 246' in horizon
assert ' 247\n' not in ''.join(l + '\n' for l in horizon.split('\n') if l.startswith('#define HORIZON_REQ_'))
dispatch_default = between(horizon, '        case HORIZON_REQ_SET_SECURITY_OBJECT:', 'free( request_data );')
assert 'HORIZON_STATUS_NOT_IMPLEMENTED' in dispatch_default
assert re.search(r'ERROR_INVALID_FUNCTION,\s*/\* c0000002 \(STATUS_NOT_IMPLEMENTED\) \*/', errors)
assert '#define WINE_NX_RUNTIME_DRIVE_C WINE_NX_RUNTIME_ROOT "/drive_c"' in paths

# Where the code sits.
query = function(file_c, 'NTSTATUS WINAPI NtQueryObject')
name_case = between(query, '    case ObjectNameInformation:\n', '    case ObjectTypeInformation:\n')
assert name_case.index('horizon_file_object_name( handle, p, len, used_len, &status )') < \
    name_case.index('SERVER_START_REQ( get_object_name )')
helpers = between(file_c, '/* Where path goes on below root, or NULL,', '#endif\n\n#ifdef __SWITCH__\n/* The disc drive')
assert 'int wine_nx_file_object_names = 1;' in file_c
name_info = function(file_c, 'static NTSTATUS server_get_name_info')
name_info_switch = between(name_info, '#ifdef __SWITCH__\n', '#else\n')[len('#ifdef __SWITCH__\n'):]
assert 'horizon_nt_file_name( unix_name, &nt_len, &nt_path )' in name_info_switch
assert 'wine_nx_file_object_names = wine_nx_config_bool( &runtime_config, "file-object-names", 1 );' in runtime
final_path = function(kernelbase, 'DWORD WINAPI DECLSPEC_HOTPATCH GetFinalPathNameByHandleW')

fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

typedef wchar_t WCHAR;              /* built with -fshort-wchar: 16 bits, as on Windows */
typedef void *HANDLE;
typedef int BOOL;
typedef int LONG;
typedef unsigned int ULONG, DWORD, NTSTATUS;
typedef unsigned short USHORT;
typedef unsigned long ULONG_PTR;
typedef const WCHAR *LPCWSTR;
typedef WCHAR *LPWSTR;
typedef struct { USHORT Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
typedef struct { UNICODE_STRING Name; } OBJECT_NAME_INFORMATION;
typedef struct { ULONG FileNameLength; WCHAR FileName[1]; } FILE_NAME_INFORMATION;
typedef int OBJECT_INFORMATION_CLASS;

#define TRUE 1
#define FALSE 0
#define WINAPI
#define DECLSPEC_HOTPATCH
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ObjectNameInformation 1
#define STATUS_SUCCESS              0x00000000u
#define STATUS_BUFFER_OVERFLOW      0x80000005u
#define STATUS_NOT_IMPLEMENTED      0xc0000002u
#define STATUS_INFO_LENGTH_MISMATCH 0xc0000004u
#define STATUS_INVALID_HANDLE       0xc0000008u
#define STATUS_NO_MEMORY            0xc0000017u
#define STATUS_OBJECT_TYPE_MISMATCH 0xc0000024u
#define STATUS_NAME_TOO_LONG        0xc0000106u
#define ERROR_INVALID_FUNCTION      1
#define ERROR_INVALID_HANDLE        6
#define ERROR_NOT_ENOUGH_MEMORY     8
#define ERROR_GEN_FAILURE           31
#define ERROR_INVALID_PARAMETER     87
#define FILE_NAME_OPENED  0x8
#define VOLUME_NAME_DOS   0x0
#define VOLUME_NAME_GUID  0x1
#define VOLUME_NAME_NT    0x2
#define VOLUME_NAME_NONE  0x4
#define CSTR_EQUAL 2
#define MAX_PATH 260
#define HORIZON_CDROM_LETTER 'D'
#define WINE_NX_RUNTIME_DRIVE_C "sdmc:/switch/wine/drive_c"
#define TRACE(...) do { } while (0)
#define WARN(...) do { } while (0)
#define FIXME(...) do { } while (0)
#define debugstr_w(s) ""
#define debugstr_wn(s, n) ""

static const WCHAR dos_prefixW[] = {'\\','?','?','\\','A',':','\\'};

/* The disc's folder, when the test puts one there. */
static const char *cdrom;
static const char *horizon_cdrom_root(void) { return cdrom; }

/* The Horizon server: the unix names of file handles; get_object_name unknown. */
static const char *handle_names[32];
static int server_object_name_calls;

static unsigned int server_get_unix_name( HANDLE handle, char **unix_name )
{
    unsigned long h = (unsigned long)handle;

    if (h >= 32) return STATUS_INVALID_HANDLE;
    if (!handle_names[h]) return STATUS_OBJECT_TYPE_MISMATCH;  /* an event, a key: no unix name */
    *unix_name = strdup( handle_names[h] );
    return 0;
}

struct fake_req { unsigned int handle; };
struct fake_reply { unsigned int total; };
static struct fake_req the_req;
static struct fake_reply the_reply;
static unsigned int server_reply_size;
#define SERVER_START_REQ(type) do { struct fake_req *req = &the_req; struct fake_reply *reply = &the_reply; \
                                    memset( &the_reply, 0, sizeof(the_reply) ); server_reply_size = 0;
#define SERVER_END_REQ } while (0)
#define wine_server_obj_handle(h) ((unsigned int)(ULONG_PTR)(h))
#define wine_server_set_reply(req, ptr, size) ((void)(ptr), (void)(size))
#define wine_server_reply_size(reply) server_reply_size
#define wine_server_call(req) (server_object_name_calls++, STATUS_NOT_IMPLEMENTED)

/* UTF-8 to UTF-16 for the Basic Multilingual Plane, and back, as ntdll does it. */
static DWORD ntdll_umbstowcs( const char *src, DWORD srclen, WCHAR *dst, DWORD dstlen )
{
    DWORD i = 0, n = 0;

    while (i < srclen && n < dstlen)
    {
        unsigned char c = src[i];

        if (c < 0x80) { dst[n++] = c; i++; }
        else if ((c & 0xe0) == 0xc0) { dst[n++] = (c & 0x1f) << 6 | (src[i + 1] & 0x3f); i += 2; }
        else { dst[n++] = (c & 0x0f) << 12 | (src[i + 1] & 0x3f) << 6 | (src[i + 2] & 0x3f); i += 3; }
    }
    return n;
}

static int ntdll_wcstoumbs( const WCHAR *src, DWORD srclen, char *dst, DWORD dstlen, BOOL strict )
{
    DWORD i, n = 0;

    for (i = 0; i < srclen && n < dstlen; i++) dst[n++] = src[i] < 0x80 ? (char)src[i] : '?';
    return n;
}

static LONG InterlockedIncrement( LONG *value ) { return ++*value; }

/* Wide strings of 16 bits: the C library's are of 32. */
static size_t w_len( const WCHAR *s ) { size_t n = 0; while (s[n]) n++; return n; }
static int w_ncmp( const WCHAR *a, const WCHAR *b, size_t n )
{
    size_t i;

    for (i = 0; i < n; i++)
    {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        if (!a[i]) return 0;
    }
    return 0;
}
static int w_cmp( const WCHAR *a, const WCHAR *b ) { return w_ncmp( a, b, (size_t)-1 ); }
static WCHAR *w_cpy( WCHAR *d, const WCHAR *s ) { size_t i = 0; do d[i] = s[i]; while (s[i++]); return d; }
static WCHAR *w_cat( WCHAR *d, const WCHAR *s ) { w_cpy( d + w_len( d ), s ); return d; }
static void w_from( WCHAR *d, const char *s ) { while ((*d++ = (unsigned char)*s++)) ; }
static const char *w_str( const WCHAR *s )
{
    static char b[2048];
    size_t i;

    for (i = 0; s[i] && i < sizeof(b) - 1; i++) b[i] = s[i] < 0x80 ? (char)s[i] : '?';
    b[i] = 0;
    return b;
}
#define wcslen w_len
#define wcscmp w_cmp
#define wcsncmp w_ncmp

static char log_lines[16][512];
static int log_count;

int wine_nx_file_object_names = 1;
'''

query_wrapper = r'''
static unsigned int query_name( HANDLE handle, void *ptr, ULONG len, ULONG *used_len )
{
    unsigned int status;

    if (used_len) *used_len = 0;
    switch (ObjectNameInformation)
    {
@CASE@
    }
    return status;
}
#define NtQueryObject( handle, class, ptr, len, used ) query_name( handle, ptr, len, used )

static NTSTATUS server_get_name_info( HANDLE handle, FILE_NAME_INFORMATION *info, LONG *name_len )
{
@NAMEINFO@
}

/* kernelbase */
static DWORD last_error;
static void SetLastError( DWORD error ) { last_error = error; }
static DWORD RtlNtStatusToDosError( NTSTATUS status )
{
    switch (status)
    {
    case STATUS_NOT_IMPLEMENTED: return ERROR_INVALID_FUNCTION;   /* error.h, checked above */
    case STATUS_INVALID_HANDLE: return ERROR_INVALID_HANDLE;
    case STATUS_OBJECT_TYPE_MISMATCH: return ERROR_INVALID_HANDLE;
    default: return 317;  /* ERROR_MR_MID_NOT_FOUND */
    }
}
static BOOL set_ntstatus( NTSTATUS status )
{
    if (status) SetLastError( RtlNtStatusToDosError( status ));
    return !status;
}
static void *GetProcessHeap(void) { return NULL; }
static int heap_blocks;
#define HeapAlloc(heap, flags, size) (heap_blocks++, malloc( size ))
#define HeapFree(heap, flags, ptr) (heap_blocks--, free( ptr ))
static int lstrlenW( const WCHAR *s ) { return w_len( s ); }
static WCHAR *lstrcpyW( WCHAR *d, const WCHAR *s ) { return w_cpy( d, s ); }
static WCHAR *lstrcatW( WCHAR *d, const WCHAR *s ) { return w_cat( d, s ); }
static int CompareStringOrdinal( const WCHAR *a, int na, const WCHAR *b, int nb, BOOL ignore_case )
{
    return na == nb && !wcsncmp( a, b, na ) ? CSTR_EQUAL : 1;
}
static BOOL GetVolumePathNameW( const WCHAR *path, WCHAR *volume, DWORD size )
{
    if (w_len( path ) < 3 || path[1] != ':') return FALSE;
    w_from( volume, "?:\\" );
    volume[0] = path[0];
    return TRUE;
}
static BOOL GetVolumeNameForVolumeMountPointW( const WCHAR *mount, WCHAR *volume, DWORD size )
{
    w_from( volume, "\\\\?\\Volume{?}\\" );
    volume[12] = mount[0];
    return TRUE;
}
static DWORD QueryDosDeviceW( const WCHAR *device, WCHAR *target, DWORD size )
{
    w_from( target, "\\Device\\Harddisk?" );
    target[16] = device[0];
    return w_len( target ) + 2;
}

@FINALPATH@
'''

tests = r'''
void wine_nx_runtime_trace( const char *msg )
{
    if (log_count < 16) snprintf( log_lines[log_count], sizeof(log_lines[0]), "%s", msg );
    log_count++;
}

#define APPDATA  ((HANDLE)1)
#define INI      ((HANDLE)2)
#define CASED    ((HANDLE)3)
#define SLASHES  ((HANDLE)4)
#define CARD     ((HANDLE)5)
#define DRIVE_C  ((HANDLE)6)
#define USB1     ((HANDLE)7)
#define USB0     ((HANDLE)8)
#define DISC     ((HANDLE)9)
#define ROMFS    ((HANDLE)10)
#define LONG_NAME ((HANDLE)11)
#define CYRILLIC ((HANDLE)12)
#define EVENT    ((HANDLE)13)
#define DEVNULL  ((HANDLE)14)

static char long_name[700];

static void name_handles(void)
{
    int i, n;

    handle_names[1] = "sdmc:/switch/wine/drive_c/users/steamuser/AppData/Roaming";
    handle_names[2] = "sdmc:/PC Games/PUKEY GODDESS SHOT TRICK/USNA/usna.ini";
    handle_names[3] = "sdmc:/Switch/Wine/Drive_C/users/Public";
    handle_names[4] = "sdmc://PC Games//saves/";
    handle_names[5] = "sdmc:";
    handle_names[6] = "sdmc:/switch/wine/drive_c";
    handle_names[7] = "ums1:/Wine/game.exe";
    handle_names[8] = "ums0:/Wine/setup.exe";
    handle_names[9] = "sdmc:/switch/wine/drive_d/Data/music.big";
    handle_names[10] = "romfs:/data/a.bin";
    n = snprintf( long_name, sizeof(long_name), "sdmc:/switch/wine/drive_c" );
    for (i = 0; i < 40; i++) n += snprintf( long_name + n, sizeof(long_name) - n, "/folder%02d", i );
    handle_names[11] = long_name;
    handle_names[12] = "sdmc:/\xd0\x98\xd0\xb3\xd1\x80\xd1\x8b/a";  /* "Igry" in Cyrillic */
    handle_names[13] = NULL;
    handle_names[14] = "/dev/null";
}

static const WCHAR *final_path( HANDLE handle, DWORD flags )
{
    static WCHAR buffer[1024];
    DWORD ret;

    last_error = 0;
    for (ret = 0; ret < ARRAY_SIZE(buffer); ret++) buffer[ret] = 0xcccc;
    ret = GetFinalPathNameByHandleW( handle, buffer, ARRAY_SIZE(buffer), flags );
    if (!ret) return NULL;
    assert( ret == wcslen( buffer ) );
    return buffer;
}

static int file_name_is( const FILE_NAME_INFORMATION *info, LONG len, const WCHAR *want )
{
    size_t n = w_len( want );

    return info->FileNameLength == 2 * n && len == (LONG)(2 * n) && !w_ncmp( info->FileName, want, n );
}

static int same( const WCHAR *got, const WCHAR *want )
{
    if (got && !wcscmp( got, want )) return 1;
    fprintf( stderr, "got %s, ", got ? w_str( got ) : "(null)" );
    fprintf( stderr, "wanted %s (error %u)\n", w_str( want ), last_error );
    return 0;
}

/* Before: GetFinalPathNameByHandleW fails with 1 for every handle. */
static void test_old(void)
{
    wine_nx_file_object_names = 0;
    name_handles();
    assert( !final_path( APPDATA, VOLUME_NAME_DOS ) && last_error == ERROR_INVALID_FUNCTION );
    assert( !final_path( INI, VOLUME_NAME_DOS ) && last_error == ERROR_INVALID_FUNCTION );
    assert( server_object_name_calls == 2 && !log_count && !heap_blocks );
    printf( "switch off: GetFinalPathNameByHandleW fails with %u, ERROR_INVALID_FUNCTION, as USNA said\n",
            ERROR_INVALID_FUNCTION );
}

static void test_names(void)
{
    union { OBJECT_NAME_INFORMATION info; char bytes[4096]; } u;
    union { FILE_NAME_INFORMATION info; char bytes[4096]; } f;
    ULONG used, need;
    LONG name_len;
    unsigned int status;
    const WCHAR *path;

    wine_nx_file_object_names = 1;
    name_handles();
    server_object_name_calls = 0;

    /* What canonical asks: VOLUME_NAME_DOS | FILE_NAME_NORMALIZED (0). */
    assert( same( final_path( APPDATA, VOLUME_NAME_DOS ), L"\\\\?\\C:\\users\\steamuser\\AppData\\Roaming" ) );
    assert( same( final_path( INI, VOLUME_NAME_DOS ), L"\\\\?\\Z:\\PC Games\\PUKEY GODDESS SHOT TRICK\\USNA\\usna.ini" ) );
    assert( same( final_path( CASED, VOLUME_NAME_DOS ), L"\\\\?\\C:\\users\\Public" ) );
    assert( same( final_path( SLASHES, VOLUME_NAME_DOS ), L"\\\\?\\Z:\\PC Games\\saves" ) );
    assert( same( final_path( CARD, VOLUME_NAME_DOS ), L"\\\\?\\Z:\\" ) );
    assert( same( final_path( DRIVE_C, VOLUME_NAME_DOS ), L"\\\\?\\C:\\" ) );
    assert( same( final_path( USB1, VOLUME_NAME_DOS ), L"\\\\?\\E:\\Wine\\game.exe" ) );
    assert( same( final_path( USB0, VOLUME_NAME_DOS ), L"\\\\?\\D:\\Wine\\setup.exe" ) );
    assert( same( final_path( DISC, VOLUME_NAME_DOS ), L"\\\\?\\Z:\\switch\\wine\\drive_d\\Data\\music.big" ) );
    assert( same( final_path( CYRILLIC, VOLUME_NAME_DOS ), L"\\\\?\\Z:\\\x0418\x0433\x0440\x044b\\a" ) );
    /* Off the drives: \??\unix, as Wine gives a unix path. */
    assert( same( final_path( ROMFS, VOLUME_NAME_DOS ), L"\\\\?\\unix\\romfs:\\data\\a.bin" ) );
    assert( same( final_path( DEVNULL, VOLUME_NAME_DOS ), L"\\\\?\\unix\\dev\\null" ) );
    /* The volume's part, through GetVolumePathNameW. */
    assert( same( final_path( APPDATA, VOLUME_NAME_NONE ), L"\\users\\steamuser\\AppData\\Roaming" ) );
    assert( same( final_path( INI, VOLUME_NAME_NT ), L"\\Device\\HarddiskZ\\PC Games\\PUKEY GODDESS SHOT TRICK\\USNA\\usna.ini" ) );
    /* Longer than kernelbase's own buffer: STATUS_BUFFER_OVERFLOW, the size, and again. */
    path = final_path( LONG_NAME, VOLUME_NAME_DOS );
    assert( path && wcslen( path ) == 4 + 3 + 40 * 9 - 1 && !wcsncmp( path, L"\\\\?\\C:\\folder00\\folder01", 23 ) );
    assert( !heap_blocks );
    /* A handle without a unix name goes to the server, as before. */
    assert( !server_object_name_calls );
    assert( !final_path( EVENT, VOLUME_NAME_DOS ) && last_error == ERROR_INVALID_FUNCTION );
    assert( server_object_name_calls == 1 );

    /* The size questions, as Wine answers them. */
    status = NtQueryObject( APPDATA, ObjectNameInformation, NULL, 0, &used );
    need = sizeof(OBJECT_NAME_INFORMATION) + 2 * wcslen( L"\\??\\C:\\users\\steamuser\\AppData\\Roaming" ) + 2;
    assert( status == STATUS_INFO_LENGTH_MISMATCH && used == need );
    status = NtQueryObject( APPDATA, ObjectNameInformation, &u, sizeof(OBJECT_NAME_INFORMATION) + 8, &used );
    assert( status == STATUS_BUFFER_OVERFLOW && used == need );
    status = NtQueryObject( APPDATA, ObjectNameInformation, &u, need - 1, &used );
    assert( status == STATUS_BUFFER_OVERFLOW && used == need );
    memset( &u, 0xcc, sizeof(u) );
    status = NtQueryObject( APPDATA, ObjectNameInformation, &u, need, &used );
    assert( status == STATUS_SUCCESS && used == need );
    assert( u.info.Name.Buffer == (WCHAR *)(&u.info + 1) && u.info.Name.MaximumLength == u.info.Name.Length + 2 );
    assert( !wcscmp( u.info.Name.Buffer, L"\\??\\C:\\users\\steamuser\\AppData\\Roaming" ) );
    assert( u.info.Name.Length == 2 * wcslen( u.info.Name.Buffer ) );
    assert( NtQueryObject( APPDATA, ObjectNameInformation, &u, need, NULL ) == STATUS_SUCCESS );

    /* FileNameInformation: the path on its volume, with its leading backslash. */
    name_len = sizeof(f) - sizeof(ULONG);
    assert( server_get_name_info( APPDATA, &f.info, &name_len ) == STATUS_SUCCESS );
    assert( file_name_is( &f.info, name_len, L"\\users\\steamuser\\AppData\\Roaming" ) );
    name_len = sizeof(f) - sizeof(ULONG);
    assert( server_get_name_info( INI, &f.info, &name_len ) == STATUS_SUCCESS );
    assert( file_name_is( &f.info, name_len, L"\\PC Games\\PUKEY GODDESS SHOT TRICK\\USNA\\usna.ini" ) );
    name_len = sizeof(f) - sizeof(ULONG);
    assert( server_get_name_info( DRIVE_C, &f.info, &name_len ) == STATUS_SUCCESS );
    assert( file_name_is( &f.info, name_len, L"\\" ) );
    name_len = sizeof(f) - sizeof(ULONG);
    assert( server_get_name_info( ROMFS, &f.info, &name_len ) == STATUS_SUCCESS );
    assert( file_name_is( &f.info, name_len, L"\\data\\a.bin" ) );
    name_len = sizeof(f) - sizeof(ULONG);
    assert( server_get_name_info( DEVNULL, &f.info, &name_len ) == STATUS_SUCCESS );
    assert( file_name_is( &f.info, name_len, L"\\dev\\null" ) );
    name_len = 10;
    assert( server_get_name_info( APPDATA, &f.info, &name_len ) == STATUS_BUFFER_OVERFLOW );
    assert( name_len == 10 && f.info.FileNameLength == 2 * 32 && !wcsncmp( f.info.FileName, L"\\user", 5 ) );
    name_len = sizeof(f) - sizeof(ULONG);
    assert( server_get_name_info( EVENT, &f.info, &name_len ) == STATUS_OBJECT_TYPE_MISMATCH );

    /* The first eight names asked for are in the log. */
    assert( log_count == 8 );
    assert( !strcmp( log_lines[0], "[OBJNAME] sdmc:/switch/wine/drive_c/users/steamuser/AppData/Roaming is "
                                   "\\??\\C:\\users\\steamuser\\AppData\\Roaming" ) );
    printf( "names: \\\\?\\C:\\users\\steamuser\\AppData\\Roaming and the rest\n" );
}

/* With the disc's folder there, it is D:, ums0: has no letter, ums1: is E:. */
static void test_disc(void)
{
    wine_nx_file_object_names = 1;
    cdrom = "sdmc:/switch/wine/drive_d";
    name_handles();
    assert( same( final_path( DISC, VOLUME_NAME_DOS ), L"\\\\?\\D:\\Data\\music.big" ) );
    assert( same( final_path( USB0, VOLUME_NAME_DOS ), L"\\\\?\\unix\\ums0:\\Wine\\setup.exe" ) );
    assert( same( final_path( USB1, VOLUME_NAME_DOS ), L"\\\\?\\E:\\Wine\\game.exe" ) );
    assert( same( final_path( APPDATA, VOLUME_NAME_DOS ), L"\\\\?\\C:\\users\\steamuser\\AppData\\Roaming" ) );
    cdrom = NULL;
    printf( "disc folder: D:, as nt_to_unix_file_name_no_root maps it\n" );
}

int main( int argc, char **argv )
{
    test_old();
    test_names();
    test_disc();
    return 0;
}
'''


def source(pieces):
    body = query_wrapper.replace('@CASE@', pieces['case']).replace('@NAMEINFO@', pieces['name_info']) \
                        .replace('@FINALPATH@', pieces['final_path'])
    return fixture + pieces['helpers'] + '\n' + body + tests


def run(text, tmp, name):
    c_file = Path(tmp) / f'{name}.c'
    exe = Path(tmp) / name
    c_file.write_text(text)
    subprocess.run(['cc', '-std=gnu99', '-D__SWITCH__', '-fshort-wchar', '-Wall', '-Wextra', '-Wno-unused-parameter',
                    '-Wno-unused-function', '-Wno-sign-compare', '-Werror', '-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer', '-o', str(exe), str(c_file)], check=True)
    quiet = name != 'object_name'
    out = subprocess.DEVNULL if quiet else None
    return subprocess.run([str(exe)], stdout=out, stderr=out).returncode == 0


pieces = dict(helpers=helpers, case=name_case, name_info=name_info_switch, final_path=final_path)

mutants = [
    ('case', 'if (horizon_file_object_name( handle, p, len, used_len, &status )) break;', '',
     'NtQueryObject asks the server, as before'),
    ('helpers', "if ((*rest = horizon_path_below( WINE_NX_RUNTIME_DRIVE_C, unix_name ))) return 'C';", '',
     'drive_c is Z:\\switch\\wine\\drive_c'),
    ('helpers', "if (c == '\\\\' && q[-1] == '\\\\') continue;", '', 'doubled backslashes kept'),
    ('helpers', "if (q > start && q[-1] == '\\\\') q--;", '', 'a trailing backslash kept'),
    ('helpers', 'if (used_len) *used_len = need;', '', 'no size for a name that does not fit'),
    ('helpers', '*status = len < sizeof(*info) ? STATUS_INFO_LENGTH_MISMATCH : STATUS_BUFFER_OVERFLOW;',
     '*status = STATUS_INFO_LENGTH_MISMATCH;', 'a short buffer is a length mismatch'),
    ('helpers', "(unix_name[3] != '0' || !cdrom)", '1', 'ums0: is D: with a disc'),
    ('helpers', 'if (a >= \'A\' && a <= \'Z\') a += \'a\' - \'A\';\n        if (b >= \'A\' && b <= \'Z\') b += \'a\' - \'A\';',
     '', 'drive_c told apart by case'),
    ('helpers', "*path = (p[-1] == ':' ? p : start - 1) - name;", '*path = 6;', 'FileNameInformation from a fixed place'),
    ('name_info', 'start = name + nt_path;', 'start = name;', 'FileNameInformation with the drive'),
]

with tempfile.TemporaryDirectory() as tmp:
    if not run(source(pieces), tmp, 'object_name'):
        sys.exit('FAIL: file object names')
    for i, (piece, old, new, what) in enumerate(mutants):
        assert pieces[piece].count(old) == 1, (piece, old)
        mutated = dict(pieces)
        mutated[piece] = pieces[piece].replace(old, new)
        if run(source(mutated), tmp, f'mutant{i}'):
            sys.exit(f'FAIL: mutant "{what}" passed the test')
        print(f'mutant caught: {what}')
print('PASS: file object names')
