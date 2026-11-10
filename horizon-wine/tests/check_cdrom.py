#!/usr/bin/env python3
"""Run the disc drive of dlls/ntdll/unix/file.c as built for Horizon: the folder
sdmc:/switch/wine/drive_d is D:, a CD-ROM drive (FileFsDeviceInformation, which
kernelbase's GetDriveType reads), CDFS and read only, with the label and serial
number of .windows-label and .windows-serial; opens that write, and renames
onto or off it, are refused; without the folder nothing is asked or changed.
Command & Conquer: Generals Zero Hour looks for its disc this way
(Win32CDManager::init: GetDriveType == DRIVE_CDROM on A: to Z:, then
genseczh.big and Music.big there).

Then each of a few mutants of that code -- the device type, the serial, the
folder check, the write check, the path match -- must fail the same test."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
file_c = (root / 'dlls/ntdll/unix/file.c').read_text()
header = (root / 'dlls/ntdll/unix/horizon_cdrom.h').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
paths = (root / 'dlls/ntdll/unix/horizon_runtime_paths.h').read_text()
volume = (root / 'dlls/kernelbase/volume.c').read_text()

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

# Where the code sits: each check comes before what it guards.
assert '#define WINE_NX_RUNTIME_DRIVE_D WINE_NX_RUNTIME_ROOT "/drive_d"' in paths
lookup = function(file_c, 'static NTSTATUS nt_to_unix_file_name_no_root')
cd_drive = lookup.index('drive_root = horizon_cdrom_root();')
assert lookup.index('drive_root = WINE_NX_RUNTIME_DRIVE_C;') < cd_drive < lookup.index("prefix[0] >= 'd' && prefix[0] <= 'h'")
create = function(file_c, 'NTSTATUS WINAPI NtCreateFile')
create_check = create.index('horizon_cdrom_holds( unix_name )')
assert create.index('get_nt_and_unix_names(') < create_check < create.index('open_unix_file(')
query = function(file_c, 'NTSTATUS WINAPI NtQueryVolumeInformationFile')
assert query.index('fd_type = FD_TYPE_DIR;') < query.index('horizon_cdrom_handle( handle )') < query.index('switch( info_class )')
rename = between(file_c, '    case FileRenameInformation:\n', '    case FileLinkInformation:\n')
assert rename.index('horizon_cdrom_holds( unix_name )') < rename.index('SERVER_START_REQ( set_fd_name_info )')
entries = function(horizon, 'static int horizon_server_handle_get_directory_entries')
assert 'if (horizon_cdrom_root()) drive_mask |= 1u << (HORIZON_CDROM_LETTER - \'A\');' in entries
assert runtime.index('"[CDROM] %c: = %s, label \\"%s\\", serial %04X-%04X"') < runtime.index('log_line( "[TARGET] %s", target );')
# kernelbase: a CD-ROM file system is DRIVE_CDROM.
assert re.search(r'case FILE_DEVICE_CD_ROM_FILE_SYSTEM:\s*ret = DRIVE_CDROM;', function(volume, 'UINT WINAPI DECLSPEC_HOTPATCH GetDriveTypeW'))

state = between(file_c, '/* The disc drive (horizon_cdrom.h), looked at once', '#endif\n\nstatic NTSTATUS server_get_name_info')
create_snippet = between(create, '    if (status == STATUS_NO_SUCH_FILE && disposition != FILE_OPEN', '#endif')
rename_snippet = between(rename, '                /* Nothing moves onto the disc or off it. */', '#endif')
query_snippet = between(query, '    if ((info_class == FileFsDeviceInformation', '#endif')

fixture = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef void *HANDLE;
typedef int BOOL;
typedef unsigned char BOOLEAN;
typedef unsigned int NTSTATUS;
typedef unsigned int ULONG;
typedef long LONG;
typedef unsigned long ULONG_PTR;
typedef unsigned short WCHAR;
typedef unsigned int DWORD;
typedef union { struct { unsigned int LowPart; int HighPart; } u; long long QuadPart; } LARGE_INTEGER;
typedef enum { FileFsVolumeInformation = 1, FileFsLabelInformation, FileFsSizeInformation,
               FileFsDeviceInformation, FileFsAttributeInformation } FS_INFORMATION_CLASS;
typedef struct { ULONG DeviceType; ULONG Characteristics; } FILE_FS_DEVICE_INFORMATION;
typedef struct { ULONG FileSystemAttributes; LONG MaximumComponentNameLength; ULONG FileSystemNameLength;
                 WCHAR FileSystemName[1]; } FILE_FS_ATTRIBUTE_INFORMATION;
typedef struct { LARGE_INTEGER VolumeCreationTime; ULONG VolumeSerialNumber; ULONG VolumeLabelLength;
                 BOOLEAN SupportsObjects; WCHAR VolumeLabel[1]; } FILE_FS_VOLUME_INFORMATION;
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
enum server_fd_type { FD_TYPE_INVALID, FD_TYPE_FILE, FD_TYPE_DIR, FD_TYPE_SOCKET };

#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS               0x00000000u
#define STATUS_NO_SUCH_FILE          0xc000000fu
#define STATUS_ACCESS_DENIED         0xc0000022u
#define STATUS_BUFFER_TOO_SMALL      0xc0000023u
#define STATUS_INFO_LENGTH_MISMATCH  0xc0000004u
#define STATUS_NOT_SUPPORTED         0xc00000bbu
#define STATUS_OBJECT_NAME_NOT_FOUND 0xc0000034u
#define FILE_OPEN      1
#define FILE_OVERWRITE 4
#define FILE_DEVICE_CD_ROM_FILE_SYSTEM 0x00000003
#define FILE_DEVICE_DISK_FILE_SYSTEM   0x00000008
#define FILE_REMOVABLE_MEDIA   0x00000001
#define FILE_READ_ONLY_DEVICE  0x00000002
#define FILE_DEVICE_IS_MOUNTED 0x00000020
#define FILE_READ_ONLY_VOLUME  0x00080000
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#define WINE_NX_RUNTIME_DRIVE_D "sdmc:/switch/wine/drive_d"

/* The card: whether the folder is there, and its two files. */
static struct { int folder; const char *label, *serial; } card;
/* The server: which name a handle has, and how often it was asked. */
static const char *handle_names[16];
static int names_asked, names_out, files_out;

static unsigned int server_get_unix_name( HANDLE handle, char **unix_name )
{
    unsigned long h = (unsigned long)handle;

    names_asked++;
    if (h >= 16 || !handle_names[h]) return 0xc0000008u; /* STATUS_INVALID_HANDLE */
    *unix_name = strdup( handle_names[h] );
    names_out++;
    return 0;
}

static int fake_stat( const char *path, struct stat *st )
{
    assert( !strcmp( path, WINE_NX_RUNTIME_DRIVE_D ) );
    if (!card.folder)
    {
        errno = ENOENT;
        return -1;
    }
    memset( st, 0, sizeof(*st) );
    st->st_mode = S_IFDIR | 0777;
    return 0;
}

static const char *open_data;
static size_t open_pos;

static int fake_open( const char *path, int flags )
{
    assert( flags == O_RDONLY );
    if (!strcmp( path, WINE_NX_RUNTIME_DRIVE_D "/.windows-label" )) open_data = card.label;
    else if (!strcmp( path, WINE_NX_RUNTIME_DRIVE_D "/.windows-serial" )) open_data = card.serial;
    else assert( 0 );
    if (!open_data)
    {
        errno = ENOENT;
        return -1;
    }
    open_pos = 0;
    files_out++;
    return 100;
}

static long fake_read( int fd, void *buf, size_t size )
{
    size_t left = strlen( open_data ) - open_pos;

    assert( fd == 100 );
    if (size > left) size = left;
    memcpy( buf, open_data + open_pos, size );
    open_pos += size;
    return size;
}

static int fake_close( int fd )
{
    assert( fd == 100 );
    files_out--;
    return 0;
}

/* UTF-8 to UTF-16 for the Basic Multilingual Plane, as ntdll does it. */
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

#define stat(path, st) fake_stat( path, st )
#define open(path, flags) fake_open( path, flags )
#define read(fd, buf, size) fake_read( fd, buf, size )
#define close(fd) fake_close( fd )
#define free(ptr) (names_out--, free( ptr ))
'''

tests = r'''
#undef free
#undef close

#define CONTINUES 0x12345678u
#define SENT      0x23456789u /* set_fd_name_info went to the server */

/* NtCreateFile after the names: refused, or on to the server. */
static unsigned int create_file( const char *name, unsigned int status, unsigned int access,
                                 unsigned int disposition, unsigned int options, unsigned int ea_length )
{
    char *unix_name = (char *)name;
    BOOL created = FALSE;
@CREATE@
#endif
    if (status) return status;
    return CONTINUES;
 done:
    return status;
}

/* NtSetInformationFile(FileRenameInformation) after the target's name. */
static unsigned int rename_file( HANDLE handle, const char *target, unsigned int status )
{
    char *unix_name = (char *)target;

    if (status == STATUS_SUCCESS || status == STATUS_NO_SUCH_FILE)
    {
@RENAME@
        status = SENT;
    }
    return status;
}

/* NtQueryVolumeInformationFile after the descriptor: answered for the disc, or not. */
static unsigned int query_volume( HANDLE handle, enum server_fd_type fd_type, FS_INFORMATION_CLASS info_class,
                                  void *buffer, ULONG length, IO_STATUS_BLOCK *io )
{
    int fd = -1, needs_close = 0;
    unsigned int status;

    io->Information = 0;
@QUERY@
    return CONTINUES;
}

#define DISC_DIR  ((HANDLE)1)
#define DISC_FILE ((HANDLE)2)
#define C_FILE    ((HANDLE)3)
#define PIPE      ((HANDLE)4)

static void name_handles(void)
{
    handle_names[1] = "sdmc:/switch/wine/drive_d";
    handle_names[2] = "sdmc:/switch/wine/drive_d/genseczh.big";
    handle_names[3] = "sdmc:/switch/wine/drive_c/Command and Conquer - Generals/generals.exe";
    handle_names[4] = NULL; /* a pipe: no unix name */
}

static int wide_is( const WCHAR *w, ULONG bytes, const char *ascii )
{
    ULONG i;

    if (bytes != 2 * strlen( ascii )) return 0;
    for (i = 0; i < bytes / 2; i++) if (w[i] != (unsigned char)ascii[i]) return 0;
    return 1;
}

static void test_no_disc(void)
{
    IO_STATUS_BLOCK io;
    char buffer[256];

    card.folder = 0;
    name_handles();
    assert( !horizon_cdrom_root() );
    assert( !horizon_cdrom_holds( "sdmc:/switch/wine/drive_d/genseczh.big" ) );
    /* Nothing more is asked of the server than before, and nothing refused. */
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsDeviceInformation, buffer, sizeof(buffer), &io ) == CONTINUES );
    assert( query_volume( C_FILE, FD_TYPE_FILE, FileFsVolumeInformation, buffer, sizeof(buffer), &io ) == CONTINUES );
    assert( !names_asked );
    assert( create_file( "sdmc:/switch/wine/drive_d/new.txt", STATUS_NO_SUCH_FILE, 0x40000000u, 2, 0, 0 ) == CONTINUES );
    assert( rename_file( C_FILE, "sdmc:/switch/wine/drive_d/x", STATUS_SUCCESS ) == SENT );
    assert( !names_asked );
    printf( "no disc folder: no drive, nothing asked, nothing refused\n" );
}

static void test_disc(void)
{
    IO_STATUS_BLOCK io;
    union { char bytes[512]; FILE_FS_DEVICE_INFORMATION device; FILE_FS_ATTRIBUTE_INFORMATION attr;
            FILE_FS_VOLUME_INFORMATION vol; } u;
    unsigned int serial;

    card.folder = 1;
    card.label = "\xef\xbb\xbfGENERALS_ZH\r\n";
    card.serial = "1A2B-3C4D\r\n";
    name_handles();
    assert( !strcmp( horizon_cdrom_root(), "sdmc:/switch/wine/drive_d" ) );
    assert( !strcmp( horizon_cdrom_label( &serial ), "GENERALS_ZH" ) && serial == 0x1a2b3c4du );
    assert( !files_out );

    /* GetDriveType("D:\\"): the root directory is a CD-ROM file system. */
    memset( &u, 0xcc, sizeof(u) );
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsDeviceInformation, &u, sizeof(u), &io ) == STATUS_SUCCESS );
    assert( io.Status == STATUS_SUCCESS && io.Information == sizeof(FILE_FS_DEVICE_INFORMATION) );
    assert( u.device.DeviceType == FILE_DEVICE_CD_ROM_FILE_SYSTEM );
    assert( u.device.Characteristics == (FILE_REMOVABLE_MEDIA | FILE_READ_ONLY_DEVICE | FILE_DEVICE_IS_MOUNTED) );
    /* A file on the disc too (GetFileType, and a handle's volume). */
    assert( query_volume( DISC_FILE, FD_TYPE_FILE, FileFsDeviceInformation, &u, sizeof(u), &io ) == STATUS_SUCCESS );
    assert( u.device.DeviceType == FILE_DEVICE_CD_ROM_FILE_SYSTEM );
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsDeviceInformation, &u, 4, &io ) == STATUS_BUFFER_TOO_SMALL );

    /* GetVolumeInformation: label, serial number, CDFS. */
    memset( &u, 0xcc, sizeof(u) );
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsVolumeInformation, &u, sizeof(u), &io ) == STATUS_SUCCESS );
    assert( u.vol.VolumeSerialNumber == 0x1a2b3c4du && !u.vol.SupportsObjects );
    assert( wide_is( u.vol.VolumeLabel, u.vol.VolumeLabelLength, "GENERALS_ZH" ) );
    assert( io.Information == offsetof( FILE_FS_VOLUME_INFORMATION, VolumeLabel ) + 22 );
    memset( &u, 0xcc, sizeof(u) );
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsAttributeInformation, &u, sizeof(u), &io ) == STATUS_SUCCESS );
    assert( u.attr.FileSystemAttributes == FILE_READ_ONLY_VOLUME && u.attr.MaximumComponentNameLength == 221 );
    assert( wide_is( u.attr.FileSystemName, u.attr.FileSystemNameLength, "CDFS" ) );
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsAttributeInformation, &u, 8, &io ) == STATUS_INFO_LENGTH_MISMATCH );

    /* Other volumes and other questions as before. */
    assert( query_volume( C_FILE, FD_TYPE_FILE, FileFsDeviceInformation, &u, sizeof(u), &io ) == CONTINUES );
    assert( query_volume( PIPE, FD_TYPE_FILE, FileFsDeviceInformation, &u, sizeof(u), &io ) == CONTINUES );
    assert( query_volume( DISC_DIR, FD_TYPE_SOCKET, FileFsDeviceInformation, &u, sizeof(u), &io ) == CONTINUES );
    assert( query_volume( DISC_DIR, FD_TYPE_DIR, FileFsSizeInformation, &u, sizeof(u), &io ) == CONTINUES );
    assert( !names_out );

    /* Reading the disc goes on; writing is refused, by D: or Z:. */
    assert( create_file( "sdmc:/switch/wine/drive_d/genseczh.big", STATUS_SUCCESS, 0x80000000u, 1, 0x40, 0 ) == CONTINUES );
    assert( create_file( "sdmc:/switch/wine/drive_d", STATUS_SUCCESS, 0x00100001u, 1, 0x21, 0 ) == CONTINUES );
    assert( create_file( "sdmc:/switch/wine/drive_d/Music.big", STATUS_SUCCESS, 0xc0000000u, 3, 0, 0 ) == STATUS_ACCESS_DENIED );
    assert( create_file( "sdmc:/Switch/Wine/Drive_D/save.dat", STATUS_NO_SUCH_FILE, 0x40000000u, 2, 0, 0 ) == STATUS_ACCESS_DENIED );
    assert( create_file( "sdmc:/switch/wine/drive_d/Data", STATUS_NO_SUCH_FILE, 0x00100001u, 2, 1, 0 ) == STATUS_ACCESS_DENIED );
    assert( create_file( "sdmc:/switch/wine/drive_d/genseczh.big", STATUS_SUCCESS, 0x00010000u, 1, 0, 0 ) == STATUS_ACCESS_DENIED );
    /* C: and its neighbour are not the disc. */
    assert( create_file( "sdmc:/switch/wine/drive_c/save.dat", STATUS_NO_SUCH_FILE, 0x40000000u, 2, 0, 0 ) == CONTINUES );
    assert( create_file( "sdmc:/switch/wine/drive_dx/save.dat", STATUS_NO_SUCH_FILE, 0x40000000u, 2, 0, 0 ) == CONTINUES );
    /* A name that was not found stays so: no path to it, or nothing to overwrite. */
    assert( create_file( "sdmc:/switch/wine/drive_d/x/y", STATUS_OBJECT_NAME_NOT_FOUND, 0x40000000u, 2, 0, 0 ) ==
            STATUS_OBJECT_NAME_NOT_FOUND );
    assert( create_file( "sdmc:/switch/wine/drive_d/x", STATUS_NO_SUCH_FILE, 0x40000000u, 4, 0, 0 ) == STATUS_NO_SUCH_FILE );

    /* Nothing moves onto the disc or off it; elsewhere as before. */
    assert( rename_file( C_FILE, "sdmc:/switch/wine/drive_d/generals.exe", STATUS_NO_SUCH_FILE ) == STATUS_ACCESS_DENIED );
    assert( rename_file( DISC_FILE, "sdmc:/switch/wine/drive_c/genseczh.big", STATUS_NO_SUCH_FILE ) == STATUS_ACCESS_DENIED );
    assert( rename_file( C_FILE, "sdmc:/switch/wine/drive_c/renamed.exe", STATUS_NO_SUCH_FILE ) == SENT );
    assert( rename_file( C_FILE, "sdmc:/switch/wine/drive_c/x", STATUS_OBJECT_NAME_NOT_FOUND ) == STATUS_OBJECT_NAME_NOT_FOUND );
    assert( !names_out );
    printf( "disc folder: D: is a CD-ROM, CDFS, \"GENERALS_ZH\" 1A2B-3C4D, read only\n" );
}

int main( int argc, char **argv )
{
    if (argc > 1) test_disc();
    else test_no_disc();
    return 0;
}
'''

def source(state_text, header_text, create_text, rename_text, query_text):
    body = tests.replace('@CREATE@', create_text).replace('@RENAME@', rename_text).replace('@QUERY@', query_text)
    return fixture + header_text + '\n' + state_text + '\n' + body

def run(text, tmp, name):
    """Builds and runs both halves (no disc, then a disc: once a process, as
    the runtime looks). Returns whether both passed."""
    c_file = Path(tmp) / f'{name}.c'
    exe = Path(tmp) / name
    c_file.write_text(text)
    subprocess.run(['cc', '-std=gnu99', '-D__SWITCH__', '-Wall', '-Wextra', '-Wno-unused-parameter',
                    '-Wno-unused-function', '-Werror', '-pthread', '-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer', '-o', str(exe), str(c_file)], check=True)
    quiet = name != 'cdrom'
    out = subprocess.DEVNULL if quiet else None
    return all(subprocess.run([str(exe)] + extra, stdout=out, stderr=out).returncode == 0 for extra in ([], ['disc']))

pieces = dict(state_text=state, header_text=header, create_text=create_snippet,
              rename_text=rename_snippet, query_text=query_snippet)

mutants = [
    ('state_text', 'info->DeviceType = FILE_DEVICE_CD_ROM_FILE_SYSTEM;',
     'info->DeviceType = FILE_DEVICE_DISK_FILE_SYSTEM;', 'a disc that is a hard disk'),
    ('state_text', 'info->VolumeSerialNumber = serial;', 'info->VolumeSerialNumber = 0;', 'no serial number'),
    ('state_text', 'if (stat( WINE_NX_RUNTIME_DRIVE_D, &st ) || !S_ISDIR( st.st_mode )) return;',
     'stat( WINE_NX_RUNTIME_DRIVE_D, &st );', 'a disc without its folder'),
    ('create_text', '(status = horizon_cdrom_open_status(', '(horizon_cdrom_open_status(', 'writes reach the disc'),
    ('header_text', '| 0x40000000u   /* GENERIC_WRITE */', '', 'GENERIC_WRITE reaches the disc'),
    ('header_text', "return !path[j] || path[j] == '/';", 'return 1;', 'drive_dx counts as the disc'),
    ('rename_text', 'if (horizon_cdrom_holds( unix_name ) || horizon_cdrom_handle( handle ))',
     'if (horizon_cdrom_holds( unix_name ))', 'a file moves off the disc'),
]

with tempfile.TemporaryDirectory() as tmp:
    if not run(source(**pieces), tmp, 'cdrom'):
        sys.exit('FAIL: the disc drive')
    for i, (piece, old, new, what) in enumerate(mutants):
        assert pieces[piece].count(old) == 1, (piece, old)
        mutated = dict(pieces)
        mutated[piece] = pieces[piece].replace(old, new)
        if run(source(**mutated), tmp, f'mutant{i}'):
            sys.exit(f'FAIL: mutant "{what}" passed the test')
        print(f'mutant caught: {what}')
print('PASS: disc drive in ntdll')
