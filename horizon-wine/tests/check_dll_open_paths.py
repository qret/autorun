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

DmC without steam_api.dll: the loader goes on with the other imports, and
the system DLLs it then looked for in the game's and DXVK's folders filled
the 12 places, so the report did not name the one missing. The first
"err:module:import_dll Library X (which is needed by Y) not found" the debug
output carries (debug.c, wine_nx_dbg_write; horizon_exit_notes.h) now keeps
X, Y and the opens that looked for X, the report names them, and the runtime
leaves the launcher a note with them when the program ends with
STATUS_DLL_NOT_FOUND (runtime.c, runtime_exit_note).

RE2 under Direct3D DXVK: Wine's d3d12.dll asks DXVK's dxgi.dll for Wine's own
adapter, DXVK says it does not know the interface, and the game says only
"D3D12CreateDeviceFailed". That line now gives a [D3D12] line in the log, and
a game that then ends with an error code, under Direct3D DXVK only, leaves
the note to choose DXVK + VKD3D.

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
notes_h = (root / 'dlls/ntdll/unix/horizon_exit_notes.h').read_text()
debug_c = (root / 'dlls/ntdll/unix/debug.c').read_text()
runtime_c = (root / 'horizon-wine/source/runtime.c').read_text()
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

    /* DmC: steam_api.dll looked for in the game's folder and DXVK's, the
     * loader's line, then a dozen system DLLs looked for in both first. */
    {
        static const char *later[] = { "ncrypt.dll", "PSAPI.DLL", "POWRPROF.dll", "IMM32.dll", "faultrep.dll",
                                       "mscoree.dll" };
        char dll[64], by[96], note[400];

        assert( !wine_nx_dll_missing( dll, sizeof(dll), by, sizeof(by) ) );
        open_name( "\\??\\C:\\DMC - Devil May Cry\\Binaries\\Win32\\steam_api.dll", 0xc0000034 );
        open_name( "\\??\\C:\\dxvk\\versions\\3.2.1\\steam_api.dll", 0xc0000034 );
        open_name( "\\??\\C:\\windows\\syswow64\\Steam_API.DLL", 0xc0000034 );
        open_name( "\\??\\C:\\windows\\syswow64\\steam_api.dll.dll", 0xc0000034 );
        assert( horizon_exit_import_missing( "0004:err:module:import_dll Library steam_api.dll (which is needed by "
                                             "L\"C:\\\\DMC - Devil May Cry\\\\Binaries\\\\Win32\\\\DMC-DevilMayCry.exe\") "
                                             "not found", dll, sizeof(dll), by, sizeof(by) ) );
        assert( !strcmp( dll, "steam_api.dll" ) && !strcmp( by, "DMC-DevilMayCry.exe" ) );
        horizon_note_dll_missing( dll, by );
        /* Only the first: what needs the missing one is missing next. */
        horizon_note_dll_missing( "other.dll", "x.exe" );
        for (i = 0; i < 12; i++)
        {
            snprintf( want, sizeof(want), "\\??\\C:\\DMC - Devil May Cry\\Binaries\\Win32\\%s", later[i % 6] );
            open_name( want, 0xc0000034 );
        }
        count = 0;
        wine_nx_report_dll_opens( 0xc0000135, trace );
        assert( count == 4 );
        assert( !strcmp( lines[0], "[LDR] the program ended with c0000135; the first import not found was "
                                   "steam_api.dll, needed by DMC-DevilMayCry.exe; it was looked for at:" ) );
        assert( !strcmp( lines[1], "[LDR] dll open=\\??\\C:\\DMC - Devil May Cry\\Binaries\\Win32\\steam_api.dll status=c0000034" ) );
        assert( !strcmp( lines[2], "[LDR] dll open=\\??\\C:\\dxvk\\versions\\3.2.1\\steam_api.dll status=c0000034" ) );
        assert( !strcmp( lines[3], "[LDR] dll open=\\??\\C:\\windows\\syswow64\\Steam_API.DLL status=c0000034" ) );
        /* A missing entry point is another story: the last opens, as before. */
        count = 0;
        wine_nx_report_dll_opens( 0xc0000139, trace );
        assert( count == 13 && strstr( lines[0], "the last 12 opens" ) );
        assert( wine_nx_dll_missing( dll, sizeof(dll), by, sizeof(by) ) );
        assert( !strcmp( dll, "steam_api.dll" ) && !strcmp( by, "DMC-DevilMayCry.exe" ) );
        assert( horizon_exit_note( note, sizeof(note), "DMC-DevilMayCry.exe", 0xc0000135, dll, by, 1, 1 ) > 0 );
        assert( !strcmp( note, "DMC-DevilMayCry.exe could not start: steam_api.dll, which DMC-DevilMayCry.exe "
                               "needs, was not found. Check that the game's copy is complete (an antivirus may "
                               "have removed the file). The log in switch/wine/logs says where it was looked for." ) );
        assert( strlen( note ) < 400 );
        assert( horizon_exit_note( note, sizeof(note), "a.exe", 0xc0000135, "", "", 0, 0 ) > 0 &&
                strstr( note, "a library it needs was not found" ) );
        assert( !horizon_exit_note( note, sizeof(note), "a.exe", 0, dll, by, 0, 0 ) );
        assert( !horizon_exit_note( note, sizeof(note), "a.exe", 1, dll, by, 0, 1 ) );
        assert( !horizon_exit_note( note, sizeof(note), "a.exe", 0xc0000139, dll, by, 0, 0 ) );
        printf( "DmC: steam_api.dll named, with where it was looked for, past the probes after it; the note\n" );
    }
    /* The loader's line as the 64-bit one gives it, cut short, and others. */
    {
        char dll[64], by[96];

        assert( horizon_exit_import_missing( "0004:err:module:import_dll Library steam_api.dll (which is needed by "
                                             "L\"Z:\\\\PC Games\\\\State of Decay\\\\StateOfDecay.exe\") not found",
                                             dll, sizeof(dll), by, sizeof(by) ) );
        assert( !strcmp( dll, "steam_api.dll" ) && !strcmp( by, "StateOfDecay.exe" ) );
        assert( horizon_exit_import_missing( "0004:err:module:import_dll Library Core.dll (which is needed by "
                                             "L\"C:\\\\a\\\\very long folder\\\\Eng\"...) not found",
                                             dll, sizeof(dll), by, sizeof(by) ) );
        assert( !strcmp( dll, "Core.dll" ) && !strcmp( by, "Eng\"..." ) );
        assert( !horizon_exit_import_missing( "0004:err:module:import_dll Loading library d3d9.dll (which is needed "
                                              "by L\"C:\\\\x.exe\") failed (error c000007b).", dll, sizeof(dll),
                                              by, sizeof(by) ) );
        assert( !horizon_exit_import_missing( "0004:err:module:import_dll Library x.dll (which is needed by y) failed",
                                              dll, sizeof(dll), by, sizeof(by) ) );
        assert( !horizon_exit_import_missing( "warn:  Library x.dll (which is needed by y) not found", dll, sizeof(dll),
                                              by, sizeof(by) ) );
        printf( "the loader's line read for the library and who needed it, and nothing else\n" );
    }
    /* RE2 under Direct3D DXVK: DXVK's dxgi.dll does not know Wine's adapter. */
    {
        char note[400];

        assert( horizon_exit_wine_adapter_refused( "warn:  17399d75-964e-4c03-99f8-9d4fd196dd62" ) );
        assert( horizon_exit_wine_adapter_refused( "warn:  DxgiAdapter::QueryInterface: Unknown interface query\n"
                                                   "warn:  17399d75-964e-4c03-99f8-9d4fd196dd62\n" ) );
        assert( !horizon_exit_wine_adapter_refused( "warn:  f0db4c7f-fe5a-42a2-bd62-f2a6cf6fc83e" ) );
        assert( !horizon_exit_wine_adapter_refused( "warn:  DxgiAdapter::QueryInterface: Unknown interface query" ) );
        assert( !horizon_exit_wine_adapter_refused( "info:  17399d75-964e-4c03-99f8-9d4fd196dd62" ) );
        assert( horizon_exit_note( note, sizeof(note), "re2.exe", 1, "", "", 1, 1 ) > 0 );
        assert( !strcmp( note, "re2.exe needs Direct3D 12, which Direct3D DXVK does not give. Choose Direct3D "
                               "renderer > DXVK + VKD3D in the game's settings." ) );
        /* Quit normally, after Direct3D 11 took over. */
        assert( !horizon_exit_note( note, sizeof(note), "re2.exe", 0, "", "", 1, 1 ) );
        /* DXVK + VKD3D chosen already, or Wine's renderer. */
        assert( !horizon_exit_note( note, sizeof(note), "re2.exe", 1, "", "", 1, 0 ) );
        assert( !horizon_exit_note( note, sizeof(note), "re2.exe", 1, "", "", 0, 1 ) );
        /* A missing library says so first. */
        assert( horizon_exit_note( note, sizeof(note), "re2.exe", 0xc0000135, "x.dll", "re2.exe", 1, 1 ) > 0 &&
                strstr( note, "x.dll" ) );
        printf( "RE2: Direct3D 12 asked of DXVK's dxgi.dll; the note under Direct3D DXVK when the game failed\n" );
    }
    return 0;
}
'''


def run(name, text, notes=notes_h):
    tree = work / name
    tree.mkdir()
    part = text[text.index('#define HORIZON_DLL_OPENS'):text.index("/* The fork's own Windows modules")]
    notes = notes[notes.index('#define HORIZON_EXIT_DLL_NOT_FOUND'):notes.rindex('#endif')]
    (tree / 'test.c').write_text(fixture + notes + part + test)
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
    # The exit code is kept before the runtime is asked to leave.
    assert terminate.index('wine_nx_program_exit_code = exit_code;') < terminate.index('wine_nx_leave_process( "the program terminated itself" );')


def hooks(debug_text, runtime_text):
    """Every line of Wine's debug output is read for the loader's, after it is
    logged; the runtime writes the note before it leaves for the launcher."""
    write = function(debug_text, 'static int wine_nx_dbg_write(')
    assert write.index('wine_nx_runtime_trace( buf );') < write.index(
        'if (horizon_exit_import_missing( buf, dll, sizeof(dll), by, sizeof(by) ))\n            horizon_note_dll_missing( dll, by );')
    note = function(runtime_text, 'static void runtime_exit_note( void )')
    assert 'if (code == ~0u) return;' in note
    assert 'if (!write_line( LAUNCH_NOTE, note ))' in note
    assert 'int refused = wine_nx_d3d12_wine_adapter_refused();' in note
    assert 'code, dll, by, refused, runtime_d3d == LAUNCHER_D3D_DXVK ))' in note
    assert write.index('horizon_note_dll_missing( dll, by );') < write.index(
        'else if (horizon_exit_wine_adapter_refused( buf ) &&\n'
        '                 !__atomic_exchange_n( &wine_nx_d3d12_refused, 1, __ATOMIC_RELAXED ))\n'
        '            wine_nx_runtime_trace( "[D3D12] ')
    assert 'return __atomic_load_n( &wine_nx_d3d12_refused, __ATOMIC_RELAXED );' in debug_text
    leave = function(runtime_text, 'void wine_nx_leave_process( const char *why )\n{')
    assert leave.index('runtime_exit_note();') < leave.index('wine_nx_request_quit( why );')


result = run('original', file_c)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
source_checks(file_c, process_c)
hooks(debug_c, runtime_c)
print('NtCreateFile notes every open that reaches its end; the report follows the [EXIT] line; '
      'the debug output is read for the missing import and the note is left before the launcher')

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
mutants.update({
    'the last missing import kept': ('    if (__atomic_exchange_n( &horizon_dll_missing_taken, 1, __ATOMIC_ACQ_REL )) return;\n', ''),
    'every failed open kept for it': ('        if (!horizon_dll_open_is( horizon_dll_opens[i % HORIZON_DLL_OPENS].name, dll )) continue;\n', ''),
    'the case of its name counted': ("        char a = *base >= 'A' && *base <= 'Z' ? *base + 'a' - 'A' : *base;",
                                     "        char a = *base;"),
    'a longer name taken for it': ('    return !*base && !*dll;', '    return !*dll;'),
    'the ring for a missing import': ('    if (exit_code == (unsigned int)STATUS_DLL_NOT_FOUND && horizon_dll_missing_name[0])',
                                      '    if (0)'),
})
for name, (old, new) in mutants.items():
    assert file_c.count(old) == 1, name
    result = run('mutant-' + re.sub(r'\W+', '-', name), file_c.replace(old, new))
    assert result.returncode != 0, f'mutant passed: {name}\n{result.stdout}'
    print(f'mutant fails: {name}')
note_mutants = {
    'the requester\'s whole path': ("    for (base = p = path; p < path_end; p++) if (*p == '\\\\' || *p == '/') base = p + 1;\n",
                                    "    base = p = path;\n"),
    'a failed load taken for a missing one': ('    if (!(path_end = strstr( path, tail ))) return 0;\n', '    if (!(path_end = strstr( path, tail ))) path_end = path + strlen( path );\n'),
    'any line naming a library': ('":err:module:import_dll Library "', '"Library "'),
    'no note without a name': ('    if (exit_code == HORIZON_EXIT_DLL_NOT_FOUND)\n        return', '    if (0)\n        return'),
    'Direct3D 12 for any GUID': ('strstr( line, "17399d75-964e-4c03-99f8-9d4fd196dd62" )', 'strstr( line, "-" )'),
    'Direct3D 12 for any program': ('    if (exit_code && wine_adapter_refused && dxvk_only)', '    if (wine_adapter_refused && dxvk_only)'),
    'Direct3D 12 under any renderer': ('    if (exit_code && wine_adapter_refused && dxvk_only)', '    if ((void)dxvk_only, exit_code && wine_adapter_refused)'),
    'a note for any exit': ('    if (exit_code == HORIZON_EXIT_DLL_NOT_FOUND && dll && dll[0])', '    if (dll && dll[0])'),
}
for name, (old, new) in note_mutants.items():
    assert notes_h.count(old) == 1, name
    result = run('mutant-' + re.sub(r'\W+', '-', name), file_c, notes_h.replace(old, new))
    assert result.returncode != 0, f'mutant passed: {name}\n{result.stdout}'
    print(f'mutant fails: {name}')
for name, (text, old, new) in {
    'the debug output not read': (debug_c, '            horizon_note_dll_missing( dll, by );\n', '            (void)0;\n'),
    'no note before leaving': (runtime_c, '    runtime_exit_note();\n', ''),
    'Direct3D 12 under DXVK + VKD3D too': (runtime_c, 'by, refused, runtime_d3d == LAUNCHER_D3D_DXVK ))',
                                           'by, refused, runtime_d3d != LAUNCHER_D3D_WINE ))'),
    'no [D3D12] line': (debug_c, '            wine_nx_runtime_trace( "[D3D12] ', '            (void)( "[D3D12] '),
    'a note while the program runs': (runtime_c, '    if (code == ~0u) return;\n', ''),
}.items():
    assert text.count(old) == 1, name
    try:
        hooks(debug_c.replace(old, new) if text is debug_c else debug_c,
              runtime_c.replace(old, new) if text is runtime_c else runtime_c)
    except (AssertionError, ValueError):
        print(f'mutant fails: {name}')
    else:
        raise AssertionError(f'mutant passed: {name}')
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
