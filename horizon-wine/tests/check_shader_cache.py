#!/usr/bin/env python3
"""Where the shader caches live (source/shader_cache.h) and what
the runtime says of Mesa's.

Mesa's, DXVK's and VKD3D-Proton's caches go to switch/autorun-cache, outside
switch/wine, which a fresh install of the runtime replaces; Mesa's in a folder
named after its revision, a folder of another revision removed (NVK names its
shaders by Mesa's version only). A cache already in switch/wine is moved, not
copied, on the first start, and back with shader-cache-outside-wine off.
The program's environment names DXVK's and VKD3D's folders as Windows paths.
Mesa's line counts its files three folders down, NVK's and OpenGL's apart --
before this change the walk stopped a folder short and always said none.

Builds shader_cache.h with runtime_shader_cache_setup and
runtime_report_mesa_shader_cache taken from runtime.c on the host against
scratch folders, then mutants of them, each of which must fail."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source_dir = root / 'source'
runtime = (source_dir / 'runtime.c').read_text(encoding='utf-8')
header = (source_dir / 'shader_cache.h').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')
work = Path(tempfile.mkdtemp(prefix='shader-cache.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


setup = function(runtime, 'static void runtime_shader_cache_setup(')
report = function(runtime, 'static void runtime_report_mesa_shader_cache(')

# Where the runtime calls them: the setup after settings.json is read and
# before Mesa starts (the Vulkan probe); the line for every game, before
# it starts.
main = runtime[runtime.index('int main( int argc, char **argv )'):]
setup_call = '    runtime_shader_cache_setup( wine_nx_config_bool( &runtime_config, "shader-cache-outside-wine", 1 ) );\n'
assert main.index('    wine_nx_config_load( &runtime_config, CONFIG_FILE );') < main.index(setup_call) < \
    main.index('            wine_nx_vulkan_probe();'), 'the folders are not set between the settings and Mesa'
assert 'MESA_SHADER_CACHE_DIR' not in main, 'Mesa\'s folder is set elsewhere in main as well'
assert '        runtime_report_mesa_shader_cache();\n        runtime_opengl_diagnostics( target );\n' in runtime
assert 'mesa-shader-cache' not in runtime, 'a path of switch/wine\'s cache left in runtime.c'
# Mesa's folder carries the revision of [VERSIONS], which autorun_version.h gives.
assert runtime.index('#include "autorun_version.h"') < runtime.index('#include "shader_cache.h"')
# The environment: the entries with no value, filled by runtime_put_environment
# (check_sdl_hints.py builds that), sorted as the block is.
for entry in ('    "DXVK_SHADER_CACHE_PATH=\\0"\n', '    "DXVK_STATE_CACHE_PATH=\\0"\n',
              '    "VKD3D_SHADER_CACHE_PATH=\\0"\n'):
    assert entry in runtime, entry

CASES = r'''
static char lines[8192];
static void log_line( const char *fmt, ... )
{
    size_t n = strlen( lines );
    va_list a;
    va_start( a, fmt );
    vsnprintf( lines + n, sizeof(lines) - n - 1, fmt, a );
    va_end( a );
    strcat( lines, "\n" );
}

static void fail( const char *what )
{
    printf( "FAIL %s\n--- log:\n%s", what, lines );
    exit( 1 );
}

#define CHECK( what, cond ) do { if (!(cond)) fail( what ); } while (0)

static void make( const char *path, size_t size, time_t mtime )
{
    FILE *f = fopen( path, "w" );
    struct utimbuf times;

    if (!f) { printf( "cannot make %s\n", path ); exit( 2 ); }
    while (size--) fputc( 'x', f );
    fclose( f );
    if (mtime) { times.actime = times.modtime = mtime; utime( path, &times ); }
}

static long size_of( const char *path )
{
    struct stat st;
    return stat( path, &st ) ? -1 : (long)st.st_size;
}

static int there( const char *path )
{
    return !access( path, F_OK );
}

static void tree( const char *dir )
{
    char path[512];
    mkdir( dir, 0777 );
    snprintf( path, sizeof(path), "%s/mesa_shader_cache_sf", dir ); mkdir( path, 0777 );
    snprintf( path, sizeof(path), "%s/mesa_shader_cache_sf/6e766b2d32362e322e33", dir ); mkdir( path, 0777 );
    snprintf( path, sizeof(path), "%s/mesa_shader_cache_sf/6e766b2d32362e322e33/nvk_012b", dir ); mkdir( path, 0777 );
    snprintf( path, sizeof(path), "%s/mesa_shader_cache_sf/6831d9e7", dir ); mkdir( path, 0777 );
    snprintf( path, sizeof(path), "%s/mesa_shader_cache_sf/6831d9e7/NV12B", dir ); mkdir( path, 0777 );
}

#define NVK "/mesa_shader_cache_sf/6e766b2d32362e322e33/nvk_012b"
#define GL "/mesa_shader_cache_sf/6831d9e7/NV12B"
#define MESA_CARD CARD "/mesa-" REVISION

static void report( void )
{
    lines[0] = 0;
    runtime_report_mesa_shader_cache();
}

int main( void )
{
    const char *value;
    char path[512];
    unsigned int i;

    /* The program's environment: Windows paths on the card, none (the
     * program's default) or VKD3D's old folder in switch/wine. */
    shader_cache_on_card = 1;
    CHECK( "DXVK 3's folder", shader_cache_environment( "DXVK_SHADER_CACHE_PATH=", &value ) &&
           !strcmp( value, "Z:\\switch\\autorun-cache\\dxvk" ) );
    CHECK( "DXVK state cache's folder", shader_cache_environment( "DXVK_STATE_CACHE_PATH=", &value ) &&
           !strcmp( value, "Z:\\switch\\autorun-cache\\dxvk" ) );
    CHECK( "VKD3D's folder", shader_cache_environment( "VKD3D_SHADER_CACHE_PATH=", &value ) &&
           !strcmp( value, "Z:\\switch\\autorun-cache\\vkd3d" ) );
    CHECK( "another entry taken", !shader_cache_environment( "DXVK_HUD=", &value ) );
    CHECK( "room on the card", shader_cache_environment_chars() == 2 * strlen( "Z:\\switch\\autorun-cache\\dxvk" ) +
           strlen( "Z:\\switch\\autorun-cache\\vkd3d" ) );
    shader_cache_on_card = 0;
    CHECK( "DXVK's default in switch/wine", shader_cache_environment( "DXVK_SHADER_CACHE_PATH=", &value ) && !value );
    CHECK( "VKD3D's in switch/wine", shader_cache_environment( "VKD3D_SHADER_CACHE_PATH=", &value ) &&
           !strcmp( value, "C:\\users\\steamuser\\AppData\\Local\\Autorun" ) );
    CHECK( "room in switch/wine",
           shader_cache_environment_chars() == strlen( "C:\\users\\steamuser\\AppData\\Local\\Autorun" ) );

    /* A first start with the caches on the card: switch/wine's, as an earlier build left
     * them, moved -- Mesa's and DXVK's folders whole, VKD3D's files only. */
    mkdir( WINE, 0777 );
    tree( WINE "/mesa-shader-cache" );
    make( WINE "/mesa-shader-cache" NVK "/foz_cache.foz", 3000, 0 );
    make( WINE "/mesa-shader-cache" NVK "/foz_cache_idx.foz", 100, 0 );
    make( WINE "/mesa-shader-cache" GL "/foz_cache.foz", 2048, 0 );
    mkdir( WINE "/dxvk", 0777 );
    make( WINE "/dxvk/a98ae0a23d3ffd8b.dxvk.bin", 5000, 0 );
    make( WINE "/dxvk/a98ae0a23d3ffd8b.dxvk.lut", 50, 0 );
    mkdir( WINE "/Autorun", 0777 );
    make( WINE "/Autorun/dxvk.conf", 10, 0 );
    make( WINE "/Autorun/vkd3d-proton.re2.exe.cache", 700, 0 );
    make( WINE "/Autorun/vkd3d-proton.re2.exe.cache.write", 70, 0 );
    /* An older Mesa's folder, and things that are not one. */
    mkdir( CARD, 0777 );
    tree( CARD "/mesa-0123456789ab" );
    make( CARD "/mesa-0123456789ab" NVK "/foz_cache.foz", 10, 0 );
    make( CARD "/mesa-0123456789ab" NVK "/foz_cache_idx.foz", 10, 0 );
    make( CARD "/mesa-0123456789ab" GL "/foz_cache.foz", 10, 0 );
    make( CARD "/mesa-note.txt", 5, 0 );
    mkdir( CARD "/other", 0777 );
    make( CARD "/other/keep", 5, 0 );
    lines[0] = 0;
    runtime_shader_cache_setup( 1 );
    CHECK( "Mesa's folder", !strcmp( getenv( "MESA_SHADER_CACHE_DIR" ), MESA_CARD ) );
    CHECK( "Mesa moved", size_of( MESA_CARD NVK "/foz_cache.foz" ) == 3000 &&
           size_of( MESA_CARD NVK "/foz_cache_idx.foz" ) == 100 && size_of( MESA_CARD GL "/foz_cache.foz" ) == 2048 );
    CHECK( "Mesa not copied", !there( WINE "/mesa-shader-cache" ) );
    CHECK( "DXVK moved", size_of( CARD "/dxvk/a98ae0a23d3ffd8b.dxvk.bin" ) == 5000 &&
           size_of( CARD "/dxvk/a98ae0a23d3ffd8b.dxvk.lut" ) == 50 && !there( WINE "/dxvk" ) );
    CHECK( "VKD3D moved", size_of( CARD "/vkd3d/vkd3d-proton.re2.exe.cache" ) == 700 &&
           size_of( CARD "/vkd3d/vkd3d-proton.re2.exe.cache.write" ) == 70 &&
           !there( WINE "/Autorun/vkd3d-proton.re2.exe.cache" ) );
    CHECK( "VKD3D's neighbours kept", size_of( WINE "/Autorun/dxvk.conf" ) == 10 &&
           !there( CARD "/vkd3d/dxvk.conf" ) );
    CHECK( "the older Mesa removed", !there( CARD "/mesa-0123456789ab" ) );
    CHECK( "what is not a Mesa folder kept", there( CARD "/mesa-note.txt" ) && there( CARD "/other/keep" ) );
    CHECK( "said: moved", strstr( lines, "Mesa's folder moved to " MESA_CARD ) &&
           strstr( lines, "DXVK's folder moved to " CARD "/dxvk" ) && strstr( lines, "VKD3D's -- 2 moved to" ) );
    CHECK( "said: older removed", strstr( lines, "1 folder(s) of another Mesa removed from " CARD " (3 file(s)) -- NVK" ) );
    CHECK( "said: on the card", strstr( lines, "in " CARD ", kept when switch/wine is installed afresh; Mesa's in "
                                               "mesa-" REVISION ) );
    CHECK( "all moved: none said missing", !strstr( lines, "nothing of" ) );

    /* The next start: nothing to move, and that it looked and found none. */
    lines[0] = 0;
    runtime_shader_cache_setup( 1 );
    CHECK( "a quiet start", !strstr( lines, "moved" ) && !strstr( lines, "removed" ) );
    CHECK( "said: nothing to move", strstr( lines, "[INIT] shader caches: nothing of Mesa's, DXVK's, VKD3D's to move "
                                                   "from switch/wine's AppData/Local\n" ) );

    /* Mesa's line: NVK's and OpenGL's files three folders down, apart. */
    report();
    CHECK( "line", strstr( lines, "[MESA] shader cache: Vulkan (NVK) 2 file(s), 3 KB, OpenGL (nvc0) 1 file(s), 2 KB "
                                  "from earlier runs (" MESA_CARD ")" ) );
    CHECK( "no other", !strstr( lines, "other" ) && !strstr( lines, "counted up to" ) );
    make( MESA_CARD "/mesa_shader_cache_sf/marker", 1024, 0 );
    report();
    CHECK( "other files", strstr( lines, "OpenGL (nvc0) 1 file(s), 2 KB, other 1 file(s), 1 KB from earlier runs" ) );
    unlink( MESA_CARD "/mesa_shader_cache_sf/marker" );
    unlink( MESA_CARD GL "/foz_cache.foz" );
    report();
    CHECK( "OpenGL none", strstr( lines, "Vulkan (NVK) 2 file(s), 3 KB, OpenGL (nvc0) none from earlier runs" ) );

    /* Back to switch/wine (shader-cache-outside-wine off), and a cache on
     * both sides: the one written last kept, the older one removed. */
    tree( WINE "/mesa-shader-cache" );
    make( WINE "/mesa-shader-cache" NVK "/foz_cache.foz", 1, 1000000 );
    make( MESA_CARD GL "/foz_cache.foz", 4096, 2000000 );
    make( WINE "/mesa-shader-cache" GL "/foz_cache.foz", 7, 3000000 );
    utime( MESA_CARD NVK "/foz_cache.foz", &(struct utimbuf){ 2000000, 2000000 } );
    lines[0] = 0;
    runtime_shader_cache_setup( 0 );
    CHECK( "Mesa's folder in switch/wine", !strcmp( getenv( "MESA_SHADER_CACHE_DIR" ), WINE "/mesa-shader-cache" ) );
    CHECK( "newer kept", size_of( WINE "/mesa-shader-cache" NVK "/foz_cache.foz" ) == 3000 );
    CHECK( "newer stays", size_of( WINE "/mesa-shader-cache" GL "/foz_cache.foz" ) == 7 );
    CHECK( "the rest moved", size_of( WINE "/mesa-shader-cache" NVK "/foz_cache_idx.foz" ) == 100 );
    CHECK( "card's Mesa folder gone", !there( MESA_CARD ) );
    CHECK( "VKD3D back", size_of( WINE "/Autorun/vkd3d-proton.re2.exe.cache" ) == 700 && !there( CARD "/vkd3d" ) );
    CHECK( "DXVK back", size_of( WINE "/dxvk/a98ae0a23d3ffd8b.dxvk.bin" ) == 5000 );
    CHECK( "said: merged", strstr( lines, "Mesa's -- 2 moved to " WINE "/mesa-shader-cache, 2 older removed, "
                                          "0 left where they were" ) );
    CHECK( "said: in switch/wine", strstr( lines, "in switch/wine's AppData/Local, as before" ) );
    CHECK( "all back: none said missing", !strstr( lines, "nothing of" ) );
    CHECK( "older Mesa not looked for off the card", there( CARD "/mesa-note.txt" ) );

    /* A card that cannot have the folder: the caches stay in switch/wine. */
    lines[0] = 0;
    shader_cache_on_card = 1;
    if (rename( CARD, CARD ".away" )) exit( 2 );
    make( CARD, 1, 0 );
    runtime_shader_cache_setup( 1 );
    CHECK( "no folder: switch/wine", !shader_cache_on_card && strstr( lines, "could not make" ) &&
           !strcmp( getenv( "MESA_SHADER_CACHE_DIR" ), WINE "/mesa-shader-cache" ) );
    CHECK( "no folder: nothing from the card", strstr( lines, "nothing of Mesa's, DXVK's, VKD3D's to move from " CARD "\n" ) );
    unlink( CARD );
    if (rename( CARD ".away", CARD )) exit( 2 );

    /* Mesa's walk stops at its cap and says so. */
    shader_cache_on_card = 1;
    runtime_shader_cache_setup( 1 );
    for (i = 0; i < 1100; i++)
    {
        snprintf( path, sizeof(path), MESA_CARD NVK "/f%04u", i );
        make( path, 0, 0 );
    }
    report();
    CHECK( "capped", strstr( lines, "(counted up to the first 1024 entries)" ) );
    {
        struct shader_cache_mesa_files count;
        shader_cache_mesa_count( MESA_CARD, &count );
        CHECK( "walked past the cap", count.files[SHADER_CACHE_NVK] < SHADER_CACHE_MESA_MAX );
    }
    /* None at all. */
    if (system( "rm -rf '" MESA_CARD "'" )) exit( 2 );
    report();
    CHECK( "none", strstr( lines, "[MESA] shader cache: none -- this run compiles every shader and keeps them for "
                                  "the next (" MESA_CARD ")" ) );
    printf( "shader caches: environment, moved to the card and back, newer kept, older Mesa removed, "
            "no folder; Mesa's line NVK and OpenGL apart, other, none, capped\n" );
    return 0;
}
'''


def run(name, header_text, setup_text, report_text):
    tree = work / name
    tree.mkdir()
    prefix = tree / 'prefix'
    prefix.mkdir()
    (tree / 'shader_cache.h').write_text(header_text)
    source = ('#define _GNU_SOURCE\n#include <dirent.h>\n#include <stdio.h>\n#include <stdlib.h>\n'
              '#include <string.h>\n#include <stdarg.h>\n#include <sys/stat.h>\n#include <utime.h>\n'
              f'#define CARD "{prefix}/autorun-cache"\n#define WINE "{prefix}/Local"\n'
              '#define REVISION "d4a00ea0ab3f"\n#define AUTORUN_MESA_REVISION REVISION\n'
              '#define SHADER_CACHE_CARD CARD\n#define SHADER_CACHE_WINE WINE\n'
              '#include "shader_cache.h"\n'
              'static void log_line( const char *fmt, ... );\n'
              '/* sd_cache.c (check_sd_shader_chunks.py). */\n'
              'static int wine_nx_sd_cache_shader_folder( const char *folder ) { (void)folder; return 1; }\n'
              + setup_text + '\n' + report_text + '\n' + CASES)
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=120,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run('original', header, setup, report)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

H, S, R = 'header', 'setup', 'report'
mutants = [
    ('Mesa without its revision', H, 'SHADER_CACHE_CARD "/" SHADER_CACHE_MESA_NAME,', 'SHADER_CACHE_CARD "/mesa",'),
    ('copied, not moved', H, 'if (errno == ENOENT && !rename( a, b ))', 'if (errno == ENOENT && !link( a, b ))'),
    ('whole folder not renamed', H, 'if (!only && stat( to, &st ) && errno == ENOENT && !rename( from, to ))',
     'if (0)'),
    ('VKD3D neighbours taken', H, '"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\\\\Autorun", "vkd3d-proton." },',
     '"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\\\\Autorun", NULL },'),
    ('older kept over newer', H, 'if (sa.st_mtime > sb.st_mtime)', 'if (sa.st_mtime < sb.st_mtime)'),
    ('merge a folder short', H, '#define SHADER_CACHE_DEPTH 3', '#define SHADER_CACHE_DEPTH 2'),
    ('this Mesa removed', H, '!strcmp( entry->d_name, SHADER_CACHE_MESA_NAME ) ||', ''),
    ('a file taken for a Mesa folder', H, 'stat( path, &st ) || !S_ISDIR( st.st_mode ))\n            continue;\n'
     '        if (shader_cache_remove_tree', 'stat( path, &st ))\n            continue;\n'
     '        if (shader_cache_remove_tree'),
    ('other folders removed', H, 'if (strncmp( entry->d_name, SHADER_CACHE_MESA_PREFIX, sizeof(SHADER_CACHE_MESA_PREFIX) - 1 ) ||',
     'if ('),
    ('DXVK state cache in its default', H, '{ "DXVK_STATE_CACHE_PATH=", SHADER_CACHE_DXVK },', ''),
    ('Mesa walk a folder short (as before)', H, 'if (depth < SHADER_CACHE_DEPTH)\n                shader_cache_mesa_walk',
     'if (depth < 2)\n                shader_cache_mesa_walk'),
    ('GPU folder not told', H, 'depth == 2 ? shader_cache_mesa_kind( entry->d_name ) : kind', 'kind'),
    ('NVK taken for OpenGL', H, 'if (!strncasecmp( gpu, "nvk", 3 )) return SHADER_CACHE_NVK;', ''),
    ('walk without its cap', H, 'while (count->seen < SHADER_CACHE_MESA_MAX && ', 'while ('),
    ('older Mesa not removed', S, 'if (on_card && ((older = shader_cache_remove_older_mesa( &files, &kept )) || kept))',
     'if (0)'),
    ('no folder not caught', S, 'on_card = 0;\n', ''),
    ('Mesa told the other folder', S, 'setenv( "MESA_SHADER_CACHE_DIR", shader_cache_dir( SHADER_CACHE_MESA ), 1 );',
     'setenv( "MESA_SHADER_CACHE_DIR", shader_cache_places[SHADER_CACHE_MESA].card, 1 );'),
    ('the move not said', S, 'if (moved.whole) log_line', 'if (0) log_line'),
    ('nothing to move not said', S, '    if (none[0])\n', '    if (0)\n'),
    ('a moved cache said as none', S, '        else snprintf( none + strlen( none )', '        snprintf( none + strlen( none )'),
    ('switch/wine walked', R, 'shader_cache_mesa_count( shader_cache_dir( SHADER_CACHE_MESA ), &count );',
     'shader_cache_mesa_count( shader_cache_places[SHADER_CACHE_MESA].wine, &count );'),
    ('cap not said', R, 'count.seen >= SHADER_CACHE_MESA_MAX ?', '0 ?'),
    ('OpenGL as NVK', R, 'parts[SHADER_CACHE_NVK], parts[SHADER_CACHE_OPENGL],', 'parts[SHADER_CACHE_NVK], parts[SHADER_CACHE_NVK],'),
]
for name, where, old, new in mutants:
    texts = {H: header, S: setup, R: report}
    assert texts[where].count(old) == 1, f'mutant does not apply once: {name}'
    texts[where] = texts[where].replace(old, new, 1)
    result = run(name.replace(' ', '-').replace('/', '-').replace('(', '').replace(')', ''),
                 texts[H], texts[S], texts[R])
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    print(f'mutant fails as it should: {name}')
print(f'shader cache check passed; scratch in {work}')
sys.exit(0)
