#!/usr/bin/env python3
"""The runtime says whether DXVK will find this game's cache and, when it will
not, why: a fresh install, a game that never ran with DXVK, a folder emptied by
hand (runtime_report_dxvk_state_cache, runtime.c). DXVK before 2.7 and Sarek
keep <exe>.dxvk-cache, DXVK 3 <FNV-1a of "\\<exe>">.dxvk.bin, both in the
folder shader_cache.h names, on the card outside switch/wine or, with
shader-cache-outside-wine off, in its AppData/Local. Builds the
functions with shader_cache.h on the host against scratch folders, both
settings, then mutants of them, each of which must fail. Then where Mesa's
error output is turned on."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source_dir = root / 'source'
runtime = (source_dir / 'runtime.c').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')
work = Path(tempfile.mkdtemp(prefix='dxvk-cache.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def fnv1a64(text):
    """DXVK's bit::fnv1a_hash over bytes, a second way to the file's name."""
    value = 0xcbf29ce484222325
    for byte in text.encode():
        value = ((value ^ byte) * 0x100000001b3) & 0xffffffffffffffff
    return f'{value:016x}'


# DmC's cache in a console log of DXVK 3, and
# the name the cases below expect.
assert fnv1a64('\\DMC-DevilMayCry.exe') == 'a98ae0a23d3ffd8b'
assert fnv1a64('\\mafia2.exe') == 'f9127a9f61d9f921'

entries = function(runtime, 'static int runtime_folder_entries(')
report = function(runtime, 'static void runtime_report_dxvk_state_cache(')
# The report runs where DXVK is chosen, with the game's path.
payload = runtime[runtime.index('/* Keep native DXVK DLLs separate for each guest architecture. */'):]
payload = payload[:payload.index('else if (runtime_d3d != LAUNCHER_D3D_WINE)')]
assert 'runtime_report_dxvk_state_cache( target );' in payload, 'the report is not where DXVK is chosen'

CASES = r'''
static void make( const char *path, const char *data )
{
    FILE *f = fopen( path, "w" );
    if (data) fputs( data, f );
    fclose( f );
}

static void expect( const char *case_name, const char *word )
{
    if (!strstr( lines, word )) { printf( "FAIL %s: %s\n", case_name, lines ); exit( 1 ); }
}

static void report( const char *target )
{
    lines[0] = 0;
    runtime_report_dxvk_state_cache( target );
}

int main( void )
{
    char big[4096];
    memset( big, 'x', sizeof(big) - 1 ); big[sizeof(big) - 1] = 0;
    /* In switch/wine (shader-cache-outside-wine off), as before. */
    shader_cache_on_card = 0;
    /* A fresh install: nothing under AppData/Local. */
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "fresh", "mafia2.dxvk-cache, shader cache f9127a9f61d9f921.dxvk.bin: none" );
    expect( "fresh", "installed afresh" );
    /* Mesa has a cache, DXVK none: no game ran with DXVK yet. */
    mkdir( WINE, 0777 );
    mkdir( WINE "/mesa-shader-cache", 0777 );
    make( WINE "/mesa-shader-cache/index", "1" );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "no folder", "no DXVK cache folder yet" );
    /* The folder there but empty: removed by hand. */
    mkdir( WINE "/dxvk", 0777 );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "empty folder", "the cache folder " WINE "/dxvk is empty" );
    /* Another game's cache: this one never ran with DXVK. */
    make( WINE "/dxvk/Vampire.dxvk-cache", big );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "other game", "other games have theirs" );
    /* Its own cache, named after the exe without the extension. */
    make( WINE "/dxvk/mafia2.dxvk-cache", big );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "found", "[DXVK] state cache mafia2.dxvk-cache: 3 KB from earlier runs" );
    if (strstr( lines, "none" )) { printf( "FAIL found and none: %s\n", lines ); exit( 1 ); }
    /* An empty file. */
    make( WINE "/dxvk/Mewgenics.dxvk-cache", NULL );
    report( "sdmc:/PC Games/Mewgenics/Mewgenics.exe" );
    expect( "empty file", "an empty file" );

    /* On the card outside switch/wine: switch/wine's caches are not looked at. */
    shader_cache_on_card = 1;
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "card fresh", "the first runs with the caches in " CARD );
    mkdir( CARD, 0777 ); mkdir( CARD "/dxvk", 0777 ); mkdir( CARD "/" SHADER_CACHE_MESA_NAME, 0777 );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "card made, empty", "the first runs with the caches in " CARD );
    /* DXVK 3's shader cache: FNV-1a 64 of "\\mafia2.exe", as DXVK's own code
     * names it (DxvkShaderCache::getDefaultFilePaths, run on the host). */
    make( CARD "/dxvk/f9127a9f61d9f921.dxvk.lut", "1" );
    make( CARD "/dxvk/f9127a9f61d9f921.dxvk.bin", big );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "dxvk 3", "[DXVK] shader cache f9127a9f61d9f921.dxvk.bin (DXVK 3, mafia2.exe): 3 KB from earlier runs" );
    if (strstr( lines, "state cache" )) { printf( "FAIL dxvk 3 and state cache: %s\n", lines ); exit( 1 ); }
    /* A Windows path names it the same; its folder is not in the hash. */
    report( "C:\\Games\\Other\\mafia2.exe" );
    expect( "windows path", "f9127a9f61d9f921.dxvk.bin (DXVK 3, mafia2.exe): 3 KB" );
    /* Both kinds: both told. */
    make( CARD "/dxvk/mafia2.dxvk-cache", "12" );
    report( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "both", "[DXVK] state cache mafia2.dxvk-cache: 0 KB" ); expect( "both", "f9127a9f61d9f921.dxvk.bin" );
    /* Another game on the card. */
    report( "sdmc:/PC Games/Mewgenics/Mewgenics.exe" );
    expect( "card other game", "other games have theirs" );
    printf( "dxvk caches: found (state and DXVK 3), empty file, fresh install, first game, folder emptied, another game's; "
            "in switch/wine and on the card\n" );
    return 0;
}
'''


def run(name, entries_text, report_text):
    tree = work / name
    tree.mkdir()
    prefix = tree / 'prefix'
    prefix.mkdir()
    source = ('#include <dirent.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
              '#include <stdarg.h>\n#include <sys/stat.h>\n'
              f'#define CARD "{prefix}/autorun-cache"\n#define WINE "{prefix}/Local"\n'
              '#define SHADER_CACHE_CARD CARD\n#define SHADER_CACHE_WINE WINE\n'
              f'#include "{source_dir}/shader_cache.h"\n'
              'static char lines[4096];\n'
              'static void log_line( const char *fmt, ... ) { size_t n = strlen( lines ); va_list a; va_start( a, fmt ); '
              'vsnprintf( lines + n, sizeof(lines) - n - 1, fmt, a ); va_end( a ); strcat( lines, "\\n" ); }\n'
              + entries_text + '\n' + report_text + '\n' + CASES)
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-but-set-variable',
                            '-Wno-unused-function', '-fsanitize=address,undefined',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run('original', entries, report)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
mutants = {
    'exe extension kept': (entries, report.replace("dot = strrchr( base, '.' );", 'dot = NULL;', 1)),
    'fresh install not told': (entries, report.replace('if (entries <= 0 && mesa <= 0)', 'if (0)', 1)),
    'empty file taken as found': (entries, report.replace('if (st.st_size) log_line', 'if (1) log_line', 1)),
    'DXVK 3 name without the backslash': (entries, report.replace(
        "(0xcbf29ce484222325ull ^ '\\\\') * 0x100000001b3ull", '0xcbf29ce484222325ull', 1)),
    'DXVK 3 name with the folder': (entries, report.replace(
        "for (p = base; *p; p++) hash", "for (p = target; *p; p++) hash", 1)),
    'DXVK 3 cache not looked for': (entries, report.replace('snprintf( path, sizeof(path), "%s/%s", dir, bin );',
                                                            'snprintf( path, sizeof(path), "%s/-", dir );', 1)),
    'Windows path taken whole': (entries, report.replace("if (*p == '/' || *p == '\\\\')", "if (*p == '/')", 1)),
    'switch/wine looked at on the card': (entries, report.replace(
        'const char *dir = shader_cache_dir( SHADER_CACHE_DXVK )',
        'const char *dir = shader_cache_places[SHADER_CACHE_DXVK].wine', 1)),
    'fresh card said to be a fresh switch/wine': (entries, report.replace('shader_cache_on_card ? "the first', '0 ? "the first', 1)),
    'dot entries counted': (entries.replace('if (strcmp( entry->d_name, "." ) && strcmp( entry->d_name, ".." ))',
                                            'if (1)', 1), report),
    'missing folder taken as empty': (entries.replace('if (!dir) return -1;', 'if (!dir) return 0;', 1), report),
}
for name, (e, r) in mutants.items():
    assert (e, r) != (entries, report), f'mutant did not apply: {name}'
    result = run(name.replace(' ', '-').replace('/', '-'), e, r)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- Mesa's errors, for a game on OpenGL; Mesa's cache line is
# check_shader_cache.py's ----

diagnostics = function(runtime, 'static void runtime_opengl_diagnostics(')
# Before the game starts, for the OpenGL engine only, the player's values kept,
# the log file where the runtime keeps its own; the cache's line for every game.
assert runtime.index('        runtime_mewgenics_settings( target );\n        runtime_report_mesa_shader_cache();\n'
                     '        runtime_opengl_diagnostics( target );\n') < \
    runtime.index('#ifdef WINE_NX_AMD64\n        if (target_machine == IMAGE_FILE_MACHINE_AMD64)')
assert diagnostics.index('    if (!glaiel_target( target )) return;') < diagnostics.index('setenv(')
for line in ('    setenv( "MESA_GLSL", "errors", 0 );', '    setenv( "MESA_DEBUG", "1", 0 );',
             '    setenv( "MESA_LOG_FILE", RUNTIME_LOGS "/mesa.txt", 0 );'):
    assert line in diagnostics, line
assert 'runtime_report_mesa_shader_cache' not in diagnostics
print(f'DXVK state cache check passed; scratch in {work}')
sys.exit(0)
