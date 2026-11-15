#!/usr/bin/env python3
"""Which check refused a game's image (dlls/ntdll/unix/horizon.c,
horizon_server_read_pe_image_info, horizon_server_build_shared_image,
horizon_image_refused, horizon_image_refusal_report), and what the runtime
does then (horizon-wine/source/runtime.c, main).

LEGO Batman's log said only "[FAIL] map target status=c000007b", and the game
then stood until HOME closed it. Runs the server's image reader as it is in
the source on images each refused by one check -- a short file, no MZ, the PE
header past the end, no PE signature, another machine, no sections, the
wrong optional header, no SizeOfImage, a SizeOfImage that wraps, a shared
writable section whose data is past the end of the file -- and makes sure
the [IMAGE] line names the check, a good image after them leaves none, a
read that fails is told apart, and only the first 32 are written. Then reads
from the source that the view (virtual.c, map_image_into_view) names its
refusals too, and that the runtime leaves a note for the launcher and goes
back to it instead of standing. Mutants of each part fail it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
virtual = (root / 'dlls/ntdll/unix/virtual.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
work = Path(tempfile.mkdtemp(prefix='image-refusals-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def block(marker, text):
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def program(text):
    struct_start = text.index('struct horizon_pe_image_info\n{')
    struct_text = text[struct_start:text.index('};', struct_start) + 2]
    defines = '\n'.join(line for line in text.splitlines()
                        if re.match(r'#define HORIZON_(IMAGE_|COMIMAGE_|STATUS_)', line))
    refusal = text[text.index('static __thread char horizon_image_refusal['):
                   text.index('static unsigned int horizon_server_build_shared_image(')]
    return f'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#define max(a,b) ((a) > (b) ? (a) : (b))
#define min(a,b) ((a) < (b) ? (a) : (b))
typedef int BOOL;
#define FILE_READ_DATA 1
#define FILE_WRITE_DATA 2
#define HORIZON_SERVER_OBJECT_FILE 3
{defines}
{struct_text}
{block('struct horizon_pe_version', text)};
struct horizon_server_object {{ unsigned int type, refs, file_access; int file_fd, file_peer_fd; }};
struct horizon_memfile {{ int fd; }};
static struct horizon_memfile test_memfile;
static int horizon_memfile_create( unsigned long long size, int reserve )
{{ (void)size; (void)reserve; return open( "/dev/null", O_RDWR ); }}
static struct horizon_memfile *horizon_memfile_from_fd( int fd ) {{ test_memfile.fd = fd; return &test_memfile; }}
static ssize_t horizon_memfile_pwrite( struct horizon_memfile *file, const char *ptr, size_t len, off_t offset )
{{ (void)file; (void)ptr; (void)offset; return len; }}
static unsigned short horizon_process_machine = HORIZON_IMAGE_FILE_MACHINE_I386;
static unsigned int horizon_server_errno_status( int error ) {{ return 0xc0000000u | (unsigned int)error; }}
static int lines;
static char last[512];
void wine_nx_runtime_trace( const char *msg )
{{
    lines++;
    snprintf( last, sizeof(last), "%s", msg );
}}
{block('static unsigned int horizon_server_read_exact_at(', text)}
{block('static unsigned short horizon_get_le16(', text)}
{block('static unsigned int horizon_get_le32(', text)}
{block('static unsigned long long horizon_get_le64(', text)}
{block('static int horizon_pe_data_dir(', text)}
{block('static size_t horizon_server_read_pe_dir(', text)}
static unsigned int horizon_server_read_pe_version( int fd, unsigned int va, unsigned int size,
                                                    unsigned int align_mask, const unsigned char *sections,
                                                    unsigned int section_count, unsigned long long file_size,
                                                    struct horizon_pe_version **version )
{{ *version = NULL; return 0; }}
{refusal}
{block('static unsigned int horizon_server_build_shared_image(', text)}
{block('static unsigned int horizon_server_read_pe_image_info(', text)}

int main( int argc, char **argv )
{{
    int i;

    for (i = 2; i < argc; i++)
    {{
        struct horizon_pe_image_info info;
        struct horizon_server_object *shared_file;
        struct horizon_pe_version *version;
        int fd = open( argv[i], O_RDONLY ), before = lines;
        unsigned int status;

        horizon_process_machine = strtoul( argv[1], NULL, 16 );
        status = horizon_server_read_pe_image_info( fd, &info, &shared_file, &version );
        if (status) horizon_image_refusal_report( argv[i], status );
        printf( "%08x|%s\\n", status, lines > before ? last : "" );
        if (shared_file) {{ close( shared_file->file_fd ); free( shared_file ); }}
        close( fd );
    }}
    return 0;
}}
'''


def pe32(path, machine=0x14c, sections=1, magic=0x10b, size_of_image=0x3000, shared_raw=None,
         lfanew=0x40, signature=b'PE\0\0'):
    opt = bytearray(224)
    struct.pack_into('<H', opt, 0, magic)
    struct.pack_into('<I', opt, 16, 0x1000)
    struct.pack_into('<I', opt, 28, 0x400000)
    struct.pack_into('<II', opt, 32, 0x1000, 0x200)
    struct.pack_into('<III', opt, 56, size_of_image, 0x400, 0)
    struct.pack_into('<I', opt, 92, 16)
    image = bytearray(lfanew)
    image[0:2] = b'MZ'
    struct.pack_into('<I', image, 0x3c, lfanew)
    count = sections + (shared_raw is not None)
    image += signature + struct.pack('<HHIIIHH', machine, count, 0, 0, 0, len(opt), 0x10f) + opt
    for i in range(sections):
        image += struct.pack('<8sIIIIIIHHI', b'.text', 0x1000, 0x1000, 0x200, 0x400, 0, 0, 0, 0, 0x60000020)
    if shared_raw is not None:
        image += struct.pack('<8sIIIIIIHHI', b'.shr', 0x1000, 0x2000, 0x1000, shared_raw, 0, 0, 0, 0, 0xd0000040)
    image += bytes(0x600 - len(image))
    path.write_bytes(bytes(image))


cases = {
    'short': (lambda p: p.write_bytes(b'MZ' + bytes(30)), 'the file has 32 bytes, too few for a PE header'),
    'no-mz': (lambda p: pe32(p) or p.write_bytes(b'ZM' + p.read_bytes()[2:]), 'no MZ signature (0x4d5a)'),
    'header-past-end': (lambda p: pe32(p, lfanew=0x40) or p.write_bytes(p.read_bytes()[:0x3c] + struct.pack('<I', 0x5f0)
                                                                         + p.read_bytes()[0x40:]),
                        'the PE header at 0x5f0 is past the end of the file (1536 bytes)'),
    'dos': (lambda p: pe32(p, signature=b'NE\0\0'), 'no PE signature at 0x40 (an MS-DOS, 16-bit or other program)'),
    'amd64': (lambda p: pe32(p, machine=0x8664), 'machine 0x8664 does not run in a process for machine 0x14c'),
    'no-sections': (lambda p: pe32(p, sections=0), '0 sections (1 to 128 taken) and an optional header of 224 bytes'),
    'magic': (lambda p: pe32(p, magic=0x20b), 'optional header magic 0x20b for machine 0x14c'),
    'no-size': (lambda p: pe32(p, size_of_image=0), 'SectionAlignment 0x1000, SizeOfImage 0, SizeOfHeaders 0x400'),
    'wraps': (lambda p: pe32(p, size_of_image=0xfffff001),
              'SizeOfImage 0xfffff001 does not fit once rounded to SectionAlignment 0x1000'),
    'shared-past-end': (lambda p: pe32(p, shared_raw=0x4000),
                        "shared writable section 1 '.shr' (flags 0xd0000040): raw data at 0x4000, 0x1000 bytes, "
                        "is past the end of the file (0x600 bytes)"),
}


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(program(text))
    subprocess.run([cc, '-std=gnu11', '-g', '-Wall', '-Werror', '-Wno-unused-function',
                    '-fsanitize=address,undefined', str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    paths = []
    for case, (make, _) in cases.items():
        make(tree / (case + '.exe'))
        paths.append(tree / (case + '.exe'))
    pe32(tree / 'good.exe')
    order = list(cases) + ['good', 'missing']
    paths += [tree / 'good.exe', tree / 'missing.exe']
    paths += [tree / 'amd64.exe'] * 40
    out = subprocess.run([str(tree / 'test'), '14c'] + [str(p) for p in paths], capture_output=True, text=True,
                         timeout=60)
    if out.returncode:
        return False, out.stdout + out.stderr
    rows = out.stdout.splitlines()
    try:
        for i, case in enumerate(order):
            status, line = rows[i].split('|', 1)
            if case in cases:
                want = f'[IMAGE] {paths[i]} not loaded, status=c000007b: {cases[case][1]}'
                assert status == 'c000007b' and line == want, (case, line, want)
            elif case == 'good':
                assert status == '00000000' and not line, (case, line)
            else:
                assert status != '00000000' and status != 'c000007b', (case, status)
                assert line.endswith(': the file could not be read'), (case, line)
        written = sum(1 for row in rows[len(order):] if row.split('|', 1)[1])
        assert written == 32 - len(order) + 1, written
    except AssertionError as error:
        return False, repr(error)
    return True, ''


def runtime_checks(text, virtual_text):
    main = block('int main( int argc, char **argv )', text)
    failure = main[main.index('    status = map_pe_image( target, &module, &view_size );'):]
    failure = failure[:failure.index('    main_module = module;')]
    assert 'park_forever' not in failure
    assert 'write_line( LAUNCH_NOTE, note )' in failure
    assert failure.index('write_line( LAUNCH_NOTE, note )') < failure.index('wine_nx_leave_process(')
    shown = main.index('read_first_line( LAUNCH_NOTE, launch_note, sizeof(launch_note) )')
    assert shown < main.index('.launch_error = launch_error,')
    assert 'launch_error = launch_note;' in main[shown:shown + 200]
    # A program that starts drops the note: after [TARGET] (other lines may
    # follow it, as Address space Auto's header check does) and before its image.
    target = main.index('    log_line( "[TARGET] %s", target );\n')
    started = main.index('    remove( LAUNCH_NOTE );\n', target)
    assert started < main.index('    status = map_pe_image( target, &module, &view_size );')
    assert started - target < 1200, started - target
    mapper = block('static unsigned int map_pe_image(', text)
    assert 'no image section of it' in mapper and 'no view of its image' in mapper
    view = block('static NTSTATUS map_image_into_view(', virtual_text)
    # The refusals before the machine check; the flat image's success leaves the same way.
    gotos = [m.start() for m in re.finditer(r'goto done;', view[:view.index('if (machine && machine != nt->')])
             if 'status = STATUS_SUCCESS;' not in view[m.start() - 60:m.start()]]
    assert len(gotos) == 6, len(gotos)
    refused = [m.start() for m in re.finditer(r'wine_nx_log_image_refused\( nt_name,', view)]
    assert len(refused) == 8, len(refused)
    # Each refusal of the image in the view is named just before it leaves.
    for at in gotos:
        assert any(0 < at - r < 700 for r in refused), view[at - 300:at]


ok, why = run('original', source)
assert ok, why
runtime_checks(runtime, virtual)
print('image refusals: each check named, a good image after them clean, a failed read told apart, '
      '32 lines at most; the view names its refusals; the runtime leaves a note and goes back')

mutants = {
    'the refusal not cleared': ('    horizon_image_refusal[0] = 0;\n\n    if (fstat(', '\n    if (fstat('),
    'the machine not named': ('        return horizon_image_refused( "machine %#x does not run in a process for machine %#x",\n'
                              '                                      machine, horizon_process_machine );',
                              '        return HORIZON_STATUS_INVALID_IMAGE_FORMAT;'),
    'the shared section not named': (
        '            status = horizon_image_refused( "shared writable section %u \'%.8s\' (flags %#x): raw data at %#x, "\n'
        '                                            "%#llx bytes, is past the end of the file (%#llx bytes)",\n'
        '                                            i, (const char *)section, characteristics, raw_offset,\n'
        '                                            read_size, file_size );',
        '            status = HORIZON_STATUS_INVALID_IMAGE_FORMAT;'),
    'no limit': ('if (__atomic_add_fetch( &reported, 1, __ATOMIC_RELAXED ) > 32) return;', '(void)reported;'),
    'a failed read called a refusal': ('              status == HORIZON_STATUS_INVALID_IMAGE_FORMAT ? "the file ends before what its headers describe" :\n',
                                       '              1 ? "the file ends before what its headers describe" :\n'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    ok, why = run('mutant-' + re.sub(r'\W+', '-', name), source.replace(old, new))
    assert not ok, f'mutant passed: {name}'
    print(f'mutant fails: {name}')

runtime_mutants = {
    'the game parked': ('        wine_nx_leave_process( "the game\'s executable could not be loaded" );',
                        '        park_forever();'),
    'no note': ('        if (!write_line( LAUNCH_NOTE, note )) log_line', '        if (!note[0]) log_line'),
    'the note not shown': ('        launch_error = launch_note;\n', ''),
    'the note kept when a game starts': ('    log_line( "[TARGET] %s", target );\n    remove( LAUNCH_NOTE );\n',
                                         '    log_line( "[TARGET] %s", target );\n'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new), virtual)
    except (AssertionError, ValueError):
        print(f'mutant fails: {name}')
    else:
        raise AssertionError(f'mutant passed: {name}')
view_old = '                goto done;  /* Windows refuses to load in that case too */'
assert virtual.count(view_old) == 1
mutated = re.sub(r'#ifdef __SWITCH__\n\s*wine_nx_log_image_refused\( nt_name, "sections not page-aligned, and section'
                 r'.*?#endif\n', '', virtual, count=1, flags=re.S)
assert mutated != virtual
try:
    runtime_checks(runtime, mutated)
except (AssertionError, ValueError):
    print('mutant fails: a refusal of the view not named')
else:
    raise AssertionError('mutant passed: a refusal of the view not named')
print(f'PASS check_image_refusals ({work})')
