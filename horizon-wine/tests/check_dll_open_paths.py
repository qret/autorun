#!/usr/bin/env python3
"""Where a module that was not found was looked for (dlls/ntdll/unix/file.c,
horizon_note_dll_open and wine_nx_report_dll_opens; process.c,
NtTerminateProcess).

POSTAL 2's log said only "Library Core.dll (which is needed by window.dll) not
found" from the i386 loader, and the 32-bit path had nothing like the 64-bit
loader's "[LDR] last dll open=". NtCreateFile now keeps the last 12 opens of
a module (.dll, .drv, .ocx, .asi, .cpl, any case) that failed, and a program
that ends with STATUS_DLL_NOT_FOUND or STATUS_ENTRYPOINT_NOT_FOUND writes
them, oldest first. Runs that code as it is in the source on POSTAL 2's
search, reads from the source that every NtCreateFile that reaches its end
is noted and that the report follows the [EXIT] line, and makes sure a few
mutants fail it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
file_c = (root / 'dlls/ntdll/unix/file.c').read_text()
process_c = (root / 'dlls/ntdll/unix/process.c').read_text()
work = Path(tempfile.mkdtemp(prefix='dll-open-paths-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef int BOOL;
typedef unsigned short WCHAR;
typedef struct { unsigned short Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
#define TRUE 1
#define FALSE 0
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define STATUS_DLL_NOT_FOUND ((int)0xc0000135)
#define STATUS_ENTRYPOINT_NOT_FOUND ((int)0xc0000139)
'''

test = r'''
static char lines[64][400];
static int count;
static void trace( const char *msg ) { snprintf( lines[count++], sizeof(lines[0]), "%s", msg ); }

static void open_name( const char *ascii, unsigned int status )
{
    WCHAR buffer[300];
    UNICODE_STRING name;
    unsigned int i;

    for (i = 0; ascii[i]; i++) buffer[i] = (unsigned char)ascii[i];
    name.Buffer = buffer;
    name.Length = name.MaximumLength = i * sizeof(WCHAR);
    horizon_note_dll_open( &name, status );
}

int main( void )
{
    char want[200];
    int i;

    /* POSTAL 2: window.dll and Engine.dll found, Core.dll looked for in the
     * game's folder, the system folder and the Windows folder, a settings file
     * missing on the way. */
    open_name( "\\??\\D:\\Games\\Postal2\\System\\window.dll", 0 );
    open_name( "\\??\\D:\\Games\\Postal2\\System\\Core.dll", 0xc0000034 );
    open_name( "\\??\\D:\\Games\\Postal2\\System\\Postal2.ini", 0xc0000034 );
    open_name( "\\??\\C:\\windows\\syswow64\\Core.dll", 0xc0000034 );
    open_name( "\\??\\C:\\windows\\Core.DLL", 0xc000003a );
    open_name( "\\??\\D:\\Games\\Postal2\\modloader\\modloader.ASI", 0xc000003a );
    open_name( "dll", 0xc0000034 );
    wine_nx_report_dll_opens( 0, trace );
    assert( count == 0 );
    wine_nx_report_dll_opens( 0xc0000135, trace );
    assert( count == 5 );
    assert( !strcmp( lines[0], "[LDR] the program ended with c0000135; the last 4 opens of a module that failed, oldest first:" ) );
    assert( !strcmp( lines[1], "[LDR] dll open=\\??\\D:\\Games\\Postal2\\System\\Core.dll status=c0000034" ) );
    assert( !strcmp( lines[2], "[LDR] dll open=\\??\\C:\\windows\\syswow64\\Core.dll status=c0000034" ) );
    assert( !strcmp( lines[3], "[LDR] dll open=\\??\\C:\\windows\\Core.DLL status=c000003a" ) );
    assert( !strcmp( lines[4], "[LDR] dll open=\\??\\D:\\Games\\Postal2\\modloader\\modloader.ASI status=c000003a" ) );
    printf( "POSTAL 2's search for Core.dll: the failed opens of modules, oldest first, others left out\n" );

    /* The last 12, oldest first, and only for a module not found. */
    for (i = 0; i < 20; i++)
    {
        snprintf( want, sizeof(want), "\\??\\C:\\windows\\system32\\m%02d.drv", i );
        open_name( want, 0xc0000034 );
    }
    count = 0;
    wine_nx_report_dll_opens( 0xc0000139, trace );
    assert( count == 13 && strstr( lines[0], "with c0000139; the last 12 opens" ) );
    for (i = 0; i < 12; i++)
    {
        snprintf( want, sizeof(want), "[LDR] dll open=\\??\\C:\\windows\\system32\\m%02d.drv status=c0000034", i + 8 );
        assert( !strcmp( lines[i + 1], want ) );
    }
    count = 0;
    wine_nx_report_dll_opens( 0xc0000005, trace );
    wine_nx_report_dll_opens( 1, trace );
    assert( count == 0 );
    printf( "the last 12 kept in order; nothing for other exit codes\n" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    part = text[text.index('#define HORIZON_DLL_OPENS'):text.index("/* The fork's own Windows modules")]
    (tree / 'test.c').write_text(fixture + part + test)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined', '-g',
                    str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def source_checks(file_text, process_text):
    create = function(file_text, 'NTSTATUS WINAPI NtCreateFile(')
    done = create.index('\n done:\n')
    assert create.index('    horizon_note_dll_open( attr->ObjectName, status );', done) < create.index('    return io->Status = status;', done)
    # What leaves before the end is a call made wrong, not a file looked for.
    assert set(re.findall(r'\breturn [^;]*;', create[:done])) == {'return STATUS_INVALID_PARAMETER;'}
    terminate = function(process_text, 'NTSTATUS WINAPI NtTerminateProcess(')
    exit_line = terminate.index('"[EXIT] NtTerminateProcess(self) exit_code=0x%08x"')
    assert exit_line < terminate.index('wine_nx_report_dll_opens( exit_code, wine_nx_runtime_trace );', exit_line)


result = run('original', file_c)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
source_checks(file_c, process_c)
print('NtCreateFile notes every open that reaches its end; the report follows the [EXIT] line')

mutants = {
    'any file noted': ('    if (!status || !horizon_is_module_name( name )) return;', '    if (!status) return;'),
    'opens that worked noted': ('    if (!status || !horizon_is_module_name( name )) return;',
                                '    if (!horizon_is_module_name( name )) return;'),
    'the case counted': ("            if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';\n", ''),
    'newest first': ('    for (i = first; i < count; i++)\n', '    for (i = count; i-- > first;)\n'),
    'more than the ring': ('    unsigned int first = count > HORIZON_DLL_OPENS ? count - HORIZON_DLL_OPENS : 0;',
                           '    unsigned int first = 0;'),
    'every exit code': ('    if (exit_code != (unsigned int)STATUS_DLL_NOT_FOUND && exit_code != (unsigned int)STATUS_ENTRYPOINT_NOT_FOUND)\n        return;\n', ''),
}
for name, (old, new) in mutants.items():
    assert file_c.count(old) == 1, name
    result = run('mutant-' + re.sub(r'\W+', '-', name), file_c.replace(old, new))
    assert result.returncode != 0, f'mutant passed: {name}\n{result.stdout}'
    print(f'mutant fails: {name}')
source_mutants = {
    'NtCreateFile not noted': (file_c, '#ifdef __SWITCH__\n    horizon_note_dll_open( attr->ObjectName, status );\n#endif\n', ''),
    'no report at the exit': (process_c, '            wine_nx_report_dll_opens( exit_code, wine_nx_runtime_trace );\n', ''),
}
for name, (text, old, new) in source_mutants.items():
    assert text.count(old) == 1, name
    try:
        if text is file_c:
            source_checks(text.replace(old, new), process_c)
        else:
            source_checks(file_c, text.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails: {name}')
    else:
        raise AssertionError(f'mutant passed: {name}')
print(f'PASS check_dll_open_paths ({work})')
