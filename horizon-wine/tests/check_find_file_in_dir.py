#!/usr/bin/env python3
"""find_file_in_dir (dlls/ntdll/unix/file.c) on Horizon: a name that is not
there no longer costs a read of its directory on the SD card.

Wine looks for a missing Windows name in every case by reading the directory
(get_dir_case_sensitivity knows no Horizon file system, so every directory kept
case), and for the name with '?' after it again. Mewgenics checks 4,000-6,000
missing mod patches a second in a fight. FAT and exFAT ignore ASCII case, so for
a name of ASCII letters on sdmc: the stat before the search has looked in every
case already; the runtime's drive C:, opened once with its name in capitals,
says whether the card really does.

The function and its helpers are taken from file.c as they are and run over a
card in memory, three ways: a card that ignores ASCII case (as FAT), one that
keeps it, and one without drive C: to probe. Checked: a missing ASCII name on
the card reads no directory, a name there in another case is still found, a
name with other letters, a hashed short name, a USB volume and a lookup
relative to a directory handle are still searched for as before, the probe runs
once, and the [FILES] counters say what happened. Then mutants of the code must
fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/file.c').read_text()


def function(name, text=source):
    start = text.index(name)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


# The Horizon block before find_file_in_dir, and the function itself.
block_start = source.index('#ifdef __SWITCH__\n/* A Windows path that is not there cost a read')
block_end = source.index('#endif\n', source.index('void wine_nx_files_report(', block_start)) + len('#endif\n')
horizon_block = source[block_start:block_end]
find = function('static NTSTATUS find_file_in_dir(')
legal = function('static BOOLEAN is_legal_8dot3_name(')
chars = '\n'.join(re.findall(r'^#define INVALID_(?:NT|DOS)_CHARS .*$', source, re.M))
assert 'horizon_sd_ignores_case( unix_name, name, length )' in find
assert find.index('wine_nx_name_skips') < find.index('get_dir_case_sensitivity( root_fd, unix_name )')
# The runtime prints the counters as [FILES] beside [PROGRESS], when they move.
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
report = function('static void runtime_report_interpreter(void)\n{', runtime)
assert report.index('log_line( "[PROGRESS]') < report.index('wine_nx_files_report( files, sizeof(files) );')
assert 'if (strcmp( files, last_files ))' in report and 'log_line( "[FILES] %s", files );' in report

HARNESS = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define __SWITCH__ 1
typedef uint16_t WCHAR;
typedef WCHAR *LPWSTR;
typedef unsigned char BOOLEAN;
typedef int BOOL;
typedef unsigned int NTSTATUS;
typedef unsigned int ULONG;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_OBJECT_NAME_NOT_FOUND 0xc0000034u
#define MAX_DIR_ENTRY_LEN 255
#define WINE_NX_RUNTIME_DRIVE_C "sdmc:/switch/wine/drive_c"
@CHARS@

/* The card: whole paths, and whether it ignores ASCII case. USB is exact always. */
#define DRIVE_C_FD 100
static int card_folds;
static const char *card[32];
static int card_dirs[32];
static unsigned int card_count, dir_reads, probes, clock_ticks;
static char probed[256];
/* A file the card will not stat (EIO: held open for writing elsewhere). */
static const char *card_busy;

static int ascii_fold_equal( const char *a, const char *b, int fold )
{
    for (;; a++, b++)
    {
        char ca = *a, cb = *b;
        if (fold && ca >= 'A' && ca <= 'Z') ca += 32;
        if (fold && cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}

static void full_path( int fd, const char *path, char *out )
{
    if (fd == AT_FDCWD) snprintf( out, 512, "%s", path );
    else snprintf( out, 512, "%s/%s", WINE_NX_RUNTIME_DRIVE_C, path );
}

static int card_find( const char *path )
{
    unsigned int i;
    int fold = card_folds && !strncmp( path, "sdmc:", 5 );
    for (i = 0; i < card_count; i++) if (ascii_fold_equal( card[i], path, fold )) return i;
    return -1;
}

static int test_fstatat( int fd, const char *path, struct stat *st, int flags )
{
    char full[512];
    int i;
    (void)flags;
    full_path( fd, path, full );
    if ((i = card_find( full )) < 0) { errno = ENOENT; return -1; }
    if (card_busy && card[i] == card_busy) { errno = EIO; return -1; }
    memset( st, 0, sizeof(*st) );
    st->st_mode = card_dirs[i] ? S_IFDIR : S_IFREG;
    return 0;
}

struct test_dir { int index; unsigned int next; struct dirent de; };
static struct test_dir open_dirs[8];

static int test_openat( int fd, const char *path, int flags )
{
    char full[512];
    int i, slot;
    (void)flags;
    full_path( fd, path, full );
    if ((i = card_find( full )) < 0 || !card_dirs[i]) { errno = ENOENT; return -1; }
    for (slot = 0; slot < 8; slot++) if (!open_dirs[slot].index) break;
    assert( slot < 8 );
    open_dirs[slot].index = i + 1;
    open_dirs[slot].next = 0;
    return 200 + slot;
}

static DIR *test_fdopendir( int fd )
{
    dir_reads++;
    return (DIR *)&open_dirs[fd - 200];
}

static struct dirent *test_readdir( DIR *handle )
{
    struct test_dir *dir = (struct test_dir *)handle;
    const char *parent = card[dir->index - 1];
    size_t len = strlen( parent );

    while (dir->next < card_count)
    {
        const char *path = card[dir->next++];
        if (strncmp( path, parent, len ) || path[len] != '/' || strchr( path + len + 1, '/' )) continue;
        snprintf( dir->de.d_name, sizeof(dir->de.d_name), "%s", path + len + 1 );
        return &dir->de;
    }
    return NULL;
}

static int test_closedir( DIR *handle )
{
    ((struct test_dir *)handle)->index = 0;
    return 0;
}

static int test_close( int fd ) { open_dirs[fd - 200].index = 0; return 0; }

static DIR *test_opendir( const char *path )
{
    probes++;
    snprintf( probed, sizeof(probed), "%s", path );
    int fd = test_openat( AT_FDCWD, path, 0 );
    return fd < 0 ? NULL : test_fdopendir( fd );
}

static int test_probe_closedir( DIR *handle ) { dir_reads--; return test_closedir( handle ); }

unsigned long long horizon_interrupt_time(void) { return clock_ticks += 10000; }
static NTSTATUS errno_to_status( int err ) { (void)err; return 0xc000003au; }
static BOOLEAN get_dir_case_sensitivity( int root_fd, const char *dir ) { (void)root_fd; (void)dir; return TRUE; }

static WCHAR fold_char( WCHAR c )
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7)) return c + 32;
    return c;
}

static int wcsnicmp( const WCHAR *a, const WCHAR *b, int n )
{
    for (; n > 0; n--, a++, b++) if (fold_char( *a ) != fold_char( *b )) return fold_char( *a ) - fold_char( *b );
    return 0;
}

static const WCHAR *wcschr( const WCHAR *s, WCHAR c )
{
    for (; *s; s++) if (*s == c) return s;
    return NULL;
}

/* UTF-8, as Horizon's ntdll writes names. */
static int ntdll_wcstoumbs( const WCHAR *src, int len, char *dst, int size, BOOL strict )
{
    int i, out = 0;
    (void)strict;
    for (i = 0; i < len; i++)
    {
        if (src[i] < 0x80) { if (out + 1 > size) return -1; dst[out++] = (char)src[i]; }
        else { if (out + 2 > size) return -1; dst[out++] = 0xc0 | (src[i] >> 6); dst[out++] = 0x80 | (src[i] & 0x3f); }
    }
    return out;
}

static int ntdll_umbstowcs( const char *src, int len, WCHAR *dst, int size )
{
    int i, out = 0;
    for (i = 0; i < len && out < size; i++)
    {
        unsigned char c = src[i];
        if (c < 0x80) dst[out++] = c;
        else { dst[out++] = ((c & 0x1f) << 6) | (src[i + 1] & 0x3f); i++; }
    }
    return out;
}

/* Wine's hash is long; its shape (four letters, '~', three more) is what matters. */
static ULONG hash_short_file_name( const WCHAR *name, int length, LPWSTR buffer )
{
    int i;
    for (i = 0; i < 4; i++) buffer[i] = i < length && name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : (i < length ? name[i] : '_');
    buffer[4] = '~'; buffer[5] = 'A'; buffer[6] = 'B'; buffer[7] = 'C';
    return 8;
}

#define fstatat test_fstatat
#define openat test_openat
#define fdopendir test_fdopendir
#define readdir test_readdir
#define close test_close
#define opendir test_opendir
#define closedir test_probe_closedir
@HORIZON@
#undef closedir
#define closedir test_closedir

@LEGAL@

@FIND@

static NTSTATUS lookup( int root_fd, const char *dir, const char *name, char *out )
{
    WCHAR wname[64];
    int len = ntdll_umbstowcs( name, strlen( name ), wname, 64 );
    snprintf( out, 1024, "%s", dir );
    return find_file_in_dir( root_fd, out, strlen( dir ), wname, len, FALSE );
}

static void add( const char *path, int is_dir ) { card_dirs[card_count] = is_dir; card[card_count++] = path; }

#define DATA "sdmc:/switch/wine/drive_c/games/Mewgenics/data"

static const char *ends( const char *s, const char *tail )
{
    size_t a = strlen( s ), b = strlen( tail );
    return a >= b && !strcmp( s + a - b, tail ) ? s + a - b : NULL;
}

int main( int argc, char **argv )
{
    char path[1024], report[256];
    unsigned int i, before;
    const char *mode = argv[1];

    (void)argc;
    if (strcmp( mode, "nodrive" ))
    {
        add( "sdmc:/switch", 1 ); add( "sdmc:/switch/wine", 1 ); add( WINE_NX_RUNTIME_DRIVE_C, 1 );
    }
    add( "sdmc:/switch/wine/drive_c/games", 1 ); add( "sdmc:/switch/wine/drive_c/games/Mewgenics", 1 );
    add( DATA, 1 ); add( DATA "/body.gon", 0 ); add( DATA "/\xc3\x84RGER.txt", 0 ); add( DATA "/longfilename.data", 0 );
    add( "ums0:", 1 ); add( "ums0:/data", 1 ); add( "ums0:/data/foo.pak", 0 );
    card_folds = !strcmp( mode, "folds" );

    if (!strcmp( mode, "folds" ))
    {
        /* Mewgenics' mod patches, and the reparse point after each: no directory read, one probe. */
        for (i = 0; i < 1000; i++)
        {
            assert( lookup( AT_FDCWD, DATA, "body.gon.patch", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
            assert( !strcmp( path, DATA ) );
            assert( lookup( AT_FDCWD, DATA, "body.gon.patch?", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
        }
        assert( dir_reads == 0 );
        assert( probes == 1 && !strcmp( probed, "sdmc:/SWITCH/WINE/DRIVE_C" ) );
        printf( "2000 missing names on a card that ignores case: %u directory reads, %u probe\n", dir_reads, probes );
        /* Data\BODY.GON for data/body.gon: the stat finds it. */
        assert( lookup( AT_FDCWD, DATA, "BODY.GON", path ) == STATUS_SUCCESS && ends( path, "/data/BODY.GON" ) );
        assert( dir_reads == 0 );
        /* Other letters: still searched for, and found in another case. */
        assert( lookup( AT_FDCWD, DATA, "\xc3\xa4rger.txt", path ) == STATUS_SUCCESS );
        assert( ends( path, "/data/\xc3\x84RGER.txt" ) && dir_reads == 1 );
        assert( lookup( AT_FDCWD, DATA, "\xc3\xbcnknown", path ) == STATUS_OBJECT_NAME_NOT_FOUND && dir_reads == 2 );
        /* A hashed short name is only in the directory. */
        assert( lookup( AT_FDCWD, DATA, "LONG~ABC", path ) == STATUS_SUCCESS && ends( path, "/longfilename.data" ) );
        assert( dir_reads == 3 );
        /* USB keeps case (ext4 may): FOO.PAK is foo.pak only through the directory. */
        assert( lookup( AT_FDCWD, "ums0:/data", "FOO.PAK", path ) == STATUS_SUCCESS && ends( path, "/foo.pak" ) );
        assert( dir_reads == 4 );
        /* A device that only starts like the card's. */
        assert( lookup( AT_FDCWD, "sdmcx:", "nothing", path ) != STATUS_SUCCESS );
        /* Relative to a directory handle: as before. */
        before = dir_reads;
        assert( lookup( DRIVE_C_FD, "games/Mewgenics/data", "x.patch", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
        assert( dir_reads == before + 1 );
        wine_nx_files_report( report, sizeof(report) );
        printf( "%s\n", report );
        assert( strstr( report, "case=ignored name_misses=2006 name_skips=2000 dir_scans=5 " ) );
        assert( strstr( report, " scan_found=3" ) && strstr( report, " scan_ms=5 " ) );
        /* A name the card would not stat for another reason than "not there"
         * is still looked for through the directory, and found. */
        card_busy = DATA "/save.dat";
        add( card_busy, 0 );
        before = dir_reads;
        assert( lookup( AT_FDCWD, DATA, "save.dat", path ) == STATUS_SUCCESS && ends( path, "/data/save.dat" ) );
        assert( dir_reads == before + 1 );
        card_busy = NULL;
    }
    else if (!strcmp( mode, "keeps" ))
    {
        /* A card that kept case: every directory is read, as before. */
        for (i = 0; i < 10; i++) assert( lookup( AT_FDCWD, DATA, "body.gon.patch", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
        assert( dir_reads == 10 && probes == 2 );
        assert( lookup( AT_FDCWD, DATA, "BODY.GON", path ) == STATUS_SUCCESS && ends( path, "/data/body.gon" ) );
        wine_nx_files_report( report, sizeof(report) );
        printf( "%s\n", report );
        assert( strstr( report, "case=kept name_misses=11 name_skips=0 dir_scans=11 " ) && strstr( report, " scan_found=1" ) );
    }
    else
    {
        /* No drive C: to look at: nothing is assumed. */
        assert( lookup( AT_FDCWD, DATA, "body.gon.patch", path ) == STATUS_OBJECT_NAME_NOT_FOUND && dir_reads == 1 );
        wine_nx_files_report( report, sizeof(report) );
        printf( "%s\n", report );
        assert( strstr( report, "case=unknown " ) );
    }
    return 0;
}
'''


def build(name, horizon_text, find_text, extra=()):
    code = (HARNESS.replace('@CHARS@', chars).replace('@HORIZON@', horizon_text)
            .replace('@LEGAL@', legal).replace('@FIND@', find_text))
    (work / f'{name}.c').write_text(code)
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-parameter', '-Wno-sign-compare', '-pthread', *extra, str(work / f'{name}.c'),
                            '-o', str(work / name)], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return work / name


def run(binary):
    results = [subprocess.run([str(binary), mode], capture_output=True, text=True, timeout=60)
               for mode in ('folds', 'keeps', 'nodrive')]
    return results


work = Path(tempfile.mkdtemp(prefix='find-file-in-dir-'))
try:
    for result in run(build('find_file', horizon_block, find)):
        print(result.stdout, end='')
        assert result.returncode == 0, result.stdout + result.stderr

    def swap(text, old, new):
        assert text.count(old) == 1, old
        return text.replace(old, new)

    ascii_check = '    for (i = 0; i < length; i++) if (name[i] >= 0x80) return FALSE;\n'
    mutants = {
        'names with other letters skipped too': (swap(horizon_block, ascii_check, ''), find),
        'any device taken for the card': (swap(horizon_block, 'strncmp( dir, "sdmc:", 5 ) || (dir[5] && dir[5] != \'/\')',
                                               '0'), find),
        'the probe not believed': (swap(horizon_block, '== HORIZON_SD_CASE_IGNORED;', '!= HORIZON_SD_CASE_UNTRIED;'),
                                   find),
        'probed on every lookup': (swap(horizon_block, 'pthread_once( &horizon_sd_case_once, horizon_sd_case_probe );',
                                        'horizon_sd_case_probe();'), find),
        'hashed short names skipped': (horizon_block, swap(find, 'if (!is_name_8_dot_3 && stat_errno == ENOENT && horizon_sd_ignores_case(',
                                                           'if (stat_errno == ENOENT && horizon_sd_ignores_case(')),
        'any failed stat taken for a missing name': (horizon_block, swap(find, 'stat_errno == ENOENT && horizon_sd_ignores_case(',
                                                                         '(stat_errno || 1) && horizon_sd_ignores_case(')),
        'skips not counted': (horizon_block, swap(find, '        __atomic_add_fetch( &wine_nx_name_skips, 1, __ATOMIC_RELAXED );\n', '')),
        'a search that found nothing not counted': (horizon_block, swap(find, '    horizon_dir_scan_done( scan_start, scan_entries, FALSE );\n', '')),
        'the directory read for every missing name': (swap(horizon_block, 'return __atomic_load_n( &wine_nx_sd_case, __ATOMIC_ACQUIRE ) == HORIZON_SD_CASE_IGNORED;',
                                                           'return FALSE;'), find),
    }
    for name, (horizon_text, find_text) in mutants.items():
        # A mutant may leave a variable it no longer uses.
        binary = build('mutant', horizon_text, find_text, ('-Wno-unused-variable',))
        results = run(binary)
        assert any(result.returncode for result in results), f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('check_find_file_in_dir: ok')
