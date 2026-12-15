#!/usr/bin/env python3
"""A program another asks to start, started next in its place (from CorkDeck,
plv890/CorkDeck, LGPL-2.1): dlls/ntdll/unix/horizon_launch_chain.h and
process.c, horizon-wine/source/runtime.c (wine_nx_note_child_program,
runtime_chain_*).

The header runs on the host: helpers, crash reporters, installers, Steam and
Wine's own programs are never taken (UnityCrashHandler64.exe, crashpad by name
or as Game.exe --type=crashpad-handler, winedbg, vc_redist), a game's launcher
is (Kane & Lynch's launcher.exe, SteamWorld, Crash Bandicoot), and the
arguments after the program's own name come over as UTF-8 or not at all.

The runtime's part runs on the host too, with run-next.txt and
launch-chain.txt in a scratch folder: a request is taken while the program
has drawn nothing of its own, is not itself, is not the third step and has
asked for nothing before (the first request is kept, a later one refused, a
program started has none); at the end the one asked for is written to
run-next.txt with who asked and its arguments, only when the program ended by
itself with exit code 0 (1 or -1 is a failure too) and without drawing, Autorun can start again and no other program waits; the runtime
started again takes the asker's settings and the arguments, and a file left
for another program is not used. process.c answers a taken request with two
events and the output attributes, and asks only after the image was found.
Each of a few mutants must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'dlls/ntdll/unix/horizon_launch_chain.h').read_text()
process = (root / 'dlls/ntdll/unix/process.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='launch-chain-'))
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
         '-Wno-unused-variable', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-pthread']


def block(text, marker):
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


header_test = r'''
#include <assert.h>
#include <stdio.h>
HEADER
static unsigned int wide( unsigned short *out, const char *in )
{
    unsigned int n = 0;
    while (*in) out[n++] = (unsigned char)*in++;
    return n;
}
static const char *skip( const char *image, const char *cmdline )
{
    static unsigned short i[300], c[300];
    unsigned int il = wide( i, image ), cl = wide( c, cmdline );
    return horizon_launch_chain_skip( i, il, c, cl );
}
static int args( const char *cmdline, char *out, size_t size )
{
    static unsigned short c[1300];
    return horizon_launch_chain_args( c, wide( c, cmdline ), out, size );
}
int main(void)
{
    unsigned short c[16];
    char out[64], small[8];

    assert( skip( "Z:\\PC Games\\CloverPit\\UnityCrashHandler64.exe",
                  "\"Z:\\PC Games\\CloverPit\\UnityCrashHandler64.exe\" --attach 1 2165116928" ) );
    assert( skip( "C:\\windows\\system32\\winedbg.exe", "winedbg --auto 1 2668" ) );
    assert( skip( "\\??\\C:\\Windows\\System32\\cmd.exe", "cmd /c start x" ) );
    assert( skip( "C:\\Elderfield\\Game.exe", "\"C:\\Elderfield\\Game.exe\" --type=crashpad-handler --x" ) );
    assert( skip( "Z:\\G\\crashpad_handler.exe", "" ) );
    assert( skip( "Z:\\G\\Engine\\Extras\\Redist\\en-us\\vc_redist.arm64.exe", "x /passive" ) );
    assert( skip( "Z:\\G\\DXSETUP.exe", "" ) && skip( "Z:\\G\\CrashReportClient.exe", "" ) );
    assert( skip( "Z:\\G\\unins000.exe", "" ) && skip( "Z:\\Steam\\steam.exe", "steam -applaunch 1" ) );
    assert( skip( "", "" ) );
    assert( !skip( "Z:\\PC Games\\Kane & Lynch - Dead Men (ReBuild)\\launcher.exe",
                   "\"Z:\\PC Games\\Kane & Lynch - Dead Men (ReBuild)\\launcher.exe\"" ) );
    assert( !skip( "Z:\\G\\SteamWorld Dig.exe", "" ) && !skip( "Z:\\G\\Crash Bandicoot.exe", "" ) );
    assert( !skip( "D:\\windows games\\game.exe", "" ) && !skip( "Z:\\windows\\game.exe", "" ) );
    assert( !skip( "Z:\\Setup Files\\Crash Reports\\game.exe", "" ) && !skip( "Z:\\G\\NoSteam.exe", "" ) );

    assert( args( "\"Z:\\Kane & Lynch\\KANE.EXE\" -launcher  \"a b\"  ", out, sizeof(out) ) );
    assert( !strcmp( out, "-launcher  \"a b\"" ) );
    assert( args( "launcher.exe\t-x\t-y", out, sizeof(out) ) && !strcmp( out, "-x -y" ) );
    assert( args( "\"Z:\\G\\game.exe\"", out, sizeof(out) ) && !out[0] );
    assert( args( "game.exe -a\r\n-b", out, sizeof(out) ) == 0 && !out[0] );
    assert( args( "game.exe -123456789", small, sizeof(small) ) == 0 && !small[0] );
    c[0] = 'g'; c[1] = ' '; c[2] = 0x0418; c[3] = 0xd83d; c[4] = 0xde00; c[5] = 0xdc00;
    assert( horizon_launch_chain_args( c, 6, out, sizeof(out) ) );
    assert( !strcmp( out, "\xd0\x98\xf0\x9f\x98\x80\xef\xbf\xbd" ) );
    assert( horizon_launch_chain_args( NULL, 0, out, sizeof(out) ) && !out[0] );
    puts( "Launch chain: helpers, Wine's programs and Steam skipped, launchers taken, arguments carried whole" );
    return 0;
}
'''

runtime_test = r'''
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#define WINE_NX_RUNTIME_ROOT ROOTDIR
static char logged[16][1024];
static int logs;
static void log_line( const char *fmt, ... ) __attribute__((format(printf,1,2)));
static void log_line( const char *fmt, ... )
{
    va_list args;
    va_start( args, fmt );
    vsnprintf( logged[logs % 16], sizeof(logged[0]), fmt, args );
    va_end( args );
    logs++;
}
static const char *last_log( void ) { return logs ? logged[(logs - 1) % 16] : ""; }
unsigned int wine_nx_gl_swaps, wine_nx_vk_presents;
unsigned int wine_nx_program_exit_code = ~0u;
static int next_load = 1;
static int envHasNextLoad( void ) { return next_load; }
static char own_nro[512] = "sdmc:/switch/wine/wine-nx-runtime.nro";
PARTS
static void reset( void )
{
    chain_child[0] = chain_child_args[0] = chain_running[0] = chain_for[0] = chain_owner[0] = chain_args[0] = 0;
    chain_depth = 0;
    wine_nx_gl_swaps = wine_nx_vk_presents = 0;
    wine_nx_program_exit_code = ~0u;
    runtime_launch_chain = 1;
}
static void program( const char *path )
{
    FILE *f = fopen( path, "w" );
    assert( f && fputs( "MZ", f ) >= 0 && !fclose( f ) );
}
static void start( const char *target )
{
    runtime_chain_start( target );
    runtime_chain_running( target );
}
static int file_is( const char *path, const char *text )
{
    char line[2048];
    return read_first_line( path, line, sizeof(line) ) && !strcmp( line, text );
}
int main(void)
{
    const char *kane = ROOTDIR "/KANE.EXE", *launcher = ROOTDIR "/launcher.exe", *game = ROOTDIR "/game.exe";
    const char *next = ROOTDIR "/run-next.txt";

    program( kane ); program( launcher ); program( game );
    /* Kane & Lynch: the game asks for its launcher and ends, 0, nothing drawn. */
    reset();
    start( kane );
    assert( wine_nx_note_child_program( launcher, "-x \"a b\"", 1 ) );
    assert( strstr( last_log(), "[CHAIN] KANE.EXE asks to start " ) && strstr( last_log(), ": taken;" ) );
    /* A second request is refused, the first kept. */
    assert( !wine_nx_note_child_program( game, "", 1 ) && strstr( last_log(), "refused, this program asked for another" ) );
    assert( !strcmp( chain_child, launcher ) && !strcmp( chain_child_args, "-x \"a b\"" ) );
    wine_nx_program_exit_code = 0;
    runtime_chain_next( 0 );
    assert( strstr( last_log(), "starting " ) && strstr( last_log(), "step 1 (launch-chain)" ) );
    assert( file_is( next, launcher ) );
    {
        char want[1024];
        snprintf( want, sizeof(want), "1\t%s\t%s\t-x \"a b\"", kane, launcher );
        assert( file_is( CHAIN_FILE, want ) );
    }
    /* Started again: the launcher, with the game's settings and the arguments. */
    reset();
    remove( next );
    runtime_chain_resume( launcher );
    assert( chain_depth == 1 && !strcmp( chain_owner, kane ) && !strcmp( chain_args, "-x \"a b\"" ) );
    assert( strstr( last_log(), "[CHAIN] step 1: launcher.exe, started by KANE.EXE" ) );
    start( launcher );
    assert( !access( CHAIN_FILE, F_OK ) && !strcmp( runtime_chain_owner_or( launcher ), kane ) );
    /* Started again before it ran (a new process for its layout, Autorun 32-bit): still a step. */
    runtime_chain_next( 0 );
    assert( !access( CHAIN_FILE, F_OK ) );
    chain_owner[0] = chain_args[0] = 0;
    runtime_chain_resume( launcher );
    start( launcher );
    assert( chain_depth == 1 && !strcmp( runtime_chain_owner_or( launcher ), kane ) );
    /* It asks for the game back: step 2, still the game's settings. */
    assert( wine_nx_note_child_program( game, "", 1 ) );
    wine_nx_program_exit_code = 0;
    runtime_chain_next( 0 );
    {
        char want[1024];
        snprintf( want, sizeof(want), "2\t%s\t%s", kane, game );
        assert( file_is( CHAIN_FILE, want ) && file_is( next, game ) );
    }
    remove( next );
    /* The game, step 2, draws and ends: the chain is used up. */
    reset();
    runtime_chain_resume( game );
    start( game );
    assert( chain_depth == 2 && !strcmp( runtime_chain_owner_or( game ), kane ) );
    wine_nx_gl_swaps = 100;
    wine_nx_program_exit_code = 0;
    runtime_chain_next( 0 );
    assert( access( CHAIN_FILE, F_OK ) && access( next, F_OK ) );

    /* Refused: itself, drawing, the third step, the switch off. */
    reset();
    start( kane );
    assert( !wine_nx_note_child_program( kane, "", 1 ) && strstr( last_log(), "refused, it is this program" ) );
    wine_nx_vk_presents = 1;
    assert( !wine_nx_note_child_program( launcher, "", 1 ) && strstr( last_log(), "already draws" ) );
    wine_nx_vk_presents = 0;
    wine_nx_gl_swaps = 3;
    assert( !wine_nx_note_child_program( launcher, "", 1 ) );
    wine_nx_gl_swaps = 0;
    chain_depth = 3;
    assert( !wine_nx_note_child_program( launcher, "", 1 ) && strstr( last_log(), "last step" ) );
    chain_depth = 0;
    runtime_launch_chain = 0;
    assert( !wine_nx_note_child_program( launcher, "", 1 ) );
    runtime_launch_chain = 1;
    assert( !chain_child[0] );
    /* A program started has asked for nothing yet. */
    assert( wine_nx_note_child_program( launcher, "", 1 ) );
    start( kane );
    assert( !chain_child[0] && wine_nx_note_child_program( game, "", 1 ) && !strcmp( chain_child, game ) );
    chain_child[0] = 0;
    wine_nx_program_exit_code = 0;
    runtime_chain_next( 0 );
    assert( access( next, F_OK ) && access( CHAIN_FILE, F_OK ) );

    /* Not followed: still running, an error, drawn later, no restart, another waiting, gone. */
    {
        static const struct { unsigned int code, frames; int lent, load, waiting; const char *child, *why; } ends[] =
        {
            { ~0u, 0, 0, 1, 0, NULL, "did not end by itself" },
            { 0xc0000005, 0, 0, 1, 0, NULL, "did not end with exit code 0" },
            { 1, 0, 0, 1, 0, NULL, "did not end with exit code 0" },
            { 0x7fffffff, 0, 0, 1, 0, NULL, "did not end with exit code 0" },
            { 0, 5, 0, 1, 0, NULL, "the program drew" },
            { 0, 0, 1, 1, 0, NULL, "cannot start again" },
            { 0, 0, 0, 0, 0, NULL, "cannot start again" },
            { 0, 0, 0, 1, 1, NULL, "another program waits" },
            { 0, 0, 0, 1, 0, ROOTDIR "/gone.exe", "it is not there" },
        };
        unsigned int i;

        for (i = 0; i < sizeof(ends) / sizeof(ends[0]); i++)
        {
            reset();
            start( kane );
            assert( wine_nx_note_child_program( ends[i].child ? ends[i].child : launcher, "", 1 ) );
            wine_nx_program_exit_code = ends[i].code;
            wine_nx_gl_swaps = ends[i].frames;
            next_load = ends[i].load;
            if (ends[i].waiting) assert( write_line( next, game ) );
            runtime_chain_next( ends[i].lent );
            assert( strstr( last_log(), ends[i].why ) );
            assert( access( CHAIN_FILE, F_OK ) );
            assert( ends[i].waiting ? file_is( next, game ) : access( next, F_OK ) != 0 );
            remove( next );
            next_load = 1;
        }
    }

    /* A file left for another program is not this one's, and goes. */
    reset();
    {
        char line[1024];
        snprintf( line, sizeof(line), "1\t%s\t%s\t-x", kane, game );
        assert( write_line( CHAIN_FILE, line ) );
    }
    runtime_chain_resume( launcher );
    assert( !chain_owner[0] && !chain_args[0] && access( CHAIN_FILE, F_OK ) );
    start( launcher );
    assert( !strcmp( runtime_chain_owner_or( launcher ), launcher ) );
    /* Read for the game, but the components setup goes first: it waits. */
    reset();
    {
        char line[1024];
        snprintf( line, sizeof(line), "1\t%s\t%s\t-x", kane, game );
        assert( write_line( CHAIN_FILE, line ) );
    }
    runtime_chain_resume( game );
    start( ROOTDIR "/autorun-setup.exe" );
    assert( !chain_owner[0] && !access( CHAIN_FILE, F_OK ) );
    remove( CHAIN_FILE );
    puts( "Launch chain in the runtime: taken, written, resumed with the asker's settings; refusals and ends kept" );
    return 0;
}
'''


def run(name, header_text, runtime_text):
    tree = work / name
    tree.mkdir()
    (tree / 'header.c').write_text(header_test.replace('HEADER', header_text))
    start = runtime_text.index('/* Horizon gives the game one process, so a Windows program cannot be given a\n * child.')
    parts = (block(runtime_text, 'static void trim_line(') + block(runtime_text, 'static int write_line(') +
             block(runtime_text, 'static int read_first_line(') + block(runtime_text, 'static const char *path_basename(') +
             runtime_text[start:runtime_text.index('static int target_to_dos_path(', start)] +
             block(runtime_text, 'static void runtime_chain_next('))
    scratch = tree / 'card'
    scratch.mkdir()
    (tree / 'runtime.c').write_text(runtime_test.replace('PARTS', parts).replace('ROOTDIR', f'"{scratch}"'))
    results = []
    for source in ('header', 'runtime'):
        built = subprocess.run([cc, *flags, str(tree / f'{source}.c'), '-o', str(tree / source)],
                               capture_output=True, text=True)
        assert not built.returncode, f'{name} ({source}) does not build:\n{built.stderr}'
        results.append(subprocess.run([str(tree / source)], capture_output=True, text=True, timeout=60))
    return results


def wired(text):
    """process.c: after the image is found, two events and the output attributes for a taken request."""
    body = block(text, 'NTSTATUS WINAPI NtCreateUserProcess(')
    found = body.index('if ((status = get_pe_file_info( &attr, &nt_name, &unix_name, &file_handle, &pe_info )))')
    ask = body.find('horizon_launch_chain_ask( params, &path, unix_name )')
    output = body.find('\noutput:\n')
    fill = body.index('    for (i = 0; i < attr_count; i++)\n    {\n        switch (ps_attr->Attributes[i].Attribute)\n        {\n        case PS_ATTRIBUTE_CLIENT_ID:')
    helper = block(text, 'static int horizon_launch_chain_ask(')
    return (found < ask < body.index('if (!(startup_info = create_startup_info(') and 0 < output < fill and
            body.count('NtCreateEvent( &process_handle, EVENT_ALL_ACCESS, NULL, NotificationEvent, TRUE )') == 1 and
            body.count('NtCreateEvent( &thread_handle, EVENT_ALL_ACCESS, NULL, NotificationEvent, TRUE )') == 1 and
            'process_id = thread_id = 0;\n            goto output;' in body and
            'if (horizon_launch_chain_skip(' in helper and 'horizon_launch_chain_args( cmdline' in helper)


def wired_runtime(text):
    """The runtime reads the switch, the chain at a resume, and uses the asker's settings and arguments."""
    return ('runtime_launch_chain = wine_nx_config_bool( &runtime_config, "launch-chain", 1 );' in text and
            '        log_line( "[SETUP] resuming %s", target );\n        runtime_chain_resume( target );\n' in text and
            'runtime_chain_start( target );\n        snprintf( runtime_settings_target, sizeof(runtime_settings_target), '
            '"%s", runtime_chain_owner_or( target ) );' in text and
            'input_profile_program( RUNTIME_DIR, runtime_chain_owner_or( target )' in text and
            'else if (chain_args[0] && launcher_command_line( dos_path, chain_args, cmdline, sizeof(cmdline) ))' in text and
            text.count('    runtime_chain_next( still_lent );\n') == 1)


results = run('original', header, runtime)
for result in results:
    print(result.stdout, end='')
    assert result.returncode == 0, result.stdout + result.stderr
assert wired(process) and wired_runtime(runtime)

header_mutants = {
    "Wine's programs taken": ('        if (i == sizeof(windows) / sizeof(windows[0])) return "a program of Wine\'s Windows folder";\n', ''),
    'crashpad by its command line taken': ('    if (cmdline && horizon_launch_chain_has( cmdline, cmdline_len, "crashpad" ))\n',
                                           '    if (0)\n'),
    'any crash': ('"crashhandler", "crash_handler",', '"crash", "crash_handler",'),
    'steam anywhere in the name': ('        if (image_len - base == strlen( steam[i] ) && ', '        if ('),
    'the path searched for names': ('horizon_launch_chain_has( image + base, image_len - base, helpers[i] )',
                                    'horizon_launch_chain_has( image, image_len, helpers[i] )'),
    'quotes not followed': ("        if (cmdline[i] == '\"') quoted = !quoted;\n", ''),
    'a control character carried': ("        if (c < 0x20 || c == 0x7f) break;\n", ''),
    'cut arguments carried': ("        if (pos + n >= size) break;\n", "        if (pos + n >= size) { i = len; break; }\n"),
}
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, name
    results = run(name.replace(' ', '-').replace("'", ''), header.replace(old, new), runtime)
    assert results[0].returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'a drawing program replaced': ('    else if (runtime_chain_own_frames()) why = "this program already draws";\n', ''),
    'no last step': ('    else if (chain_depth >= CHAIN_DEPTH_MAX) why = "this program is already the last step of a chain";\n', ''),
    'itself asked for': ('    else if (!strcasecmp( unix_name, chain_running )) why = "it is this program";\n', ''),
    'switch ignored': ('    if (!runtime_launch_chain) why = "launch-chain is off";\n    else ', '    '),
    'a crash followed': ('    else if (code) why = "the program did not end with exit code 0";\n', ''),
    'a failure followed': ('    else if (code) why =', '    else if ((code & 0xc0000000) == 0xc0000000) why ='),
    'the last request kept': ('    else if (chain_child[0]) why = "this program asked for another one before, which is kept";\n', ''),
    'a request outlives its program': ('    chain_child[0] = chain_child_args[0] = 0;\n    pthread_mutex_unlock', '    pthread_mutex_unlock'),
    'a drawing end followed': ('    else if (frames) why = "the program drew";\n', ''),
    'a waiting program pushed out': ('    else if (!access( WINE_NX_RUNTIME_ROOT "/run-next.txt", F_OK )) why = "another program waits in run-next.txt";\n', ''),
    'a file for another taken': ('    if (strcmp( child, target ) || strlen', '    if (strlen'),
    'the asker forgotten': ('    return chain_owner[0] ? chain_owner : target;', '    return target;'),
    'the chain file kept': ('    if (chain_owner[0] && code != ~0u) remove( CHAIN_FILE );\n', ''),
    'the chain file gone before the program ran': ('chain_owner[0] && code != ~0u) remove(', 'chain_owner[0]) remove('),
    'the setup takes the chain': ('    if (chain_owner[0] && strcmp( chain_for, target ))\n', '    if (0)\n'),
    'the next step not counted': ('"%u\\t%s\\t%s\\t%s", chain_depth + 1,', '"%u\\t%s\\t%s\\t%s", chain_depth,'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    results = run(name.replace(' ', '-'), header, runtime.replace(old, new))
    assert results[1].returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

for name, (old, new) in {
    'asked before the image is found': ('        if (!NtCreateEvent( &thread_handle, EVENT_ALL_ACCESS, NULL, NotificationEvent, TRUE ) &&\n            horizon_launch_chain_ask( params, &path, unix_name ))',
                                        '        if (!NtCreateEvent( &thread_handle, EVENT_ALL_ACCESS, NULL, NotificationEvent, TRUE ))'),
    'no skip': ('    if (horizon_launch_chain_skip(', '    if (0 && horizon_launch_chain_skip('),
    'no output attributes': ('#ifdef __SWITCH__\noutput:\n#endif\n', ''),
}.items():
    assert process.count(old) == 1, name
    assert not wired(process.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'not resumed': ('        runtime_chain_resume( target );\n', ''),
    'own settings': ('"%s", runtime_chain_owner_or( target ) );', '"%s", target );'),
    'no arguments carried': ('    else if (chain_args[0] && launcher_command_line(', '    else if (0 && launcher_command_line('),
    'not followed at the end': ('    runtime_chain_next( still_lent );\n', ''),
    'off by default': ('"launch-chain", 1 );', '"launch-chain", 0 );'),
}.items():
    assert runtime.count(old) == 1, name
    assert not wired_runtime(runtime.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
shutil.rmtree(work)
print('Launch chain check passed')
