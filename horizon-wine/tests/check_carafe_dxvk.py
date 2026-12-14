#!/usr/bin/env python3
"""Our DXVK with Carafe's patches (source/carafe_dxvk.h; tools/build-dxvk.sh,
patches/dxvk-3.1.1-carafe; runtime.c, runtime_carafe_dxvk; launcher.c,
dxvk_taken_over; games/profiles.h, DmC).

3.1.1-carafe-autorun is DXVK 3.1.1 with Carafe's 23 patches, our 0023 for
i686 GCC and then our own 3.1.1-autorun patch, a version of its own beside
3.1.1-autorun. DmC's profile takes it over the game's choice, carafe-dxvk=1
takes it for any game, carafe-dxvk=0 or no-carafe-dxvk.txt beside the game
leaves it out, game-fix=0 leaves out the profile's; each said in a
[PROFILE] or [DXVK] line, and a run on it, whoever chose it, says what it
changes. A variant of our builds never stands in for another.

Runs tests/carafe_dxvk.c on the header and launcher_settings.h as they are
and on mutants of them; builds the runtime's two DXVK steps out of runtime.c
with stubs and runs them over a scratch game folder, with mutants; reads the
order in main, the launcher, the build script and the patches from their
text, with mutants of each.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
source = hw / 'source'
header = (source / 'carafe_dxvk.h').read_text()
settings = (source / 'launcher_settings.h').read_text()
test = (hw / 'tests/carafe_dxvk.c').read_text()
runtime = (source / 'runtime.c').read_text(encoding='utf-8')
launcher = (source / 'launcher.c').read_text(encoding='utf-8')
profiles = (source / 'games/profiles.h').read_text()
build_tool = (hw / 'tools/build-dxvk.sh').read_text()
releases = (source / 'dxvk_releases.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-g']
work = Path(tempfile.mkdtemp(prefix='carafe-dxvk-'))
failed = []


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def copy_sources(tree, header_text, settings_text):
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    for name in ('dxvk_releases.h', 'fex_options.h'):
        shutil.copy(source / name, tree / 'source' / name)
    (tree / 'source/games/profiles.h').write_text(profiles)
    (tree / 'source/carafe_dxvk.h').write_text(header_text)
    (tree / 'source/launcher_settings.h').write_text(settings_text)


def compile_run(tree, c_file, exe):
    built = subprocess.run([cc, *flags, '-I', str(hw / 'tests/graphics-shims'), str(c_file), '-o', str(exe)],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{tree.name} does not build:\n{built.stderr}'
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0',
               UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=60, cwd=tree / 'scratch')


# ---- 1. The header and the variants of our builds (tests/carafe_dxvk.c).
def run_header(name, header_text, settings_text):
    tree = work / name
    copy_sources(tree, header_text, settings_text)
    (tree / 'tests/carafe_dxvk.c').write_text(test)
    return compile_run(tree, tree / 'tests/carafe_dxvk.c', tree / 'carafe_dxvk')


# ---- 2. The runtime's steps, out of runtime.c, over a scratch game folder.
FIXTURE = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../source/launcher_settings.h"
#include "../source/games/profiles.h"
#include "../source/carafe_dxvk.h"

typedef unsigned short USHORT;
#define RUNTIME_DIR "card"
static char logged[8192];
static int installed = 1;
static unsigned short installed_machine;
static char installed_version[64];
static enum launcher_d3d_renderer runtime_d3d = LAUNCHER_D3D_DXVK;
static enum dxvk_source runtime_dxvk_source;
static char runtime_dxvk_version[32];
static int runtime_game_fix = 1, runtime_profile_dxvk_taken;
static int runtime_carafe_dxvk_setting = CARAFE_DXVK_SETTING_PROFILE;
static const char *runtime_carafe_dxvk_from = "default";

static void log_line( const char *fmt, ... )
{
    va_list args;
    size_t used = strlen( logged );

    va_start( args, fmt );
    vsnprintf( logged + used, sizeof(logged) - used, fmt, args );
    va_end( args );
    used = strlen( logged );
    if (used + 1 < sizeof(logged)) strcpy( logged + used, "\n" );
}

int dxvk_release_installed( enum dxvk_source source, const char *runtime_dir, unsigned short machine,
                            const char *version )
{
    assert( source == DXVK_SOURCE_OFFICIAL && !strcmp( runtime_dir, RUNTIME_DIR ) );
    installed_machine = machine;
    snprintf( installed_version, sizeof(installed_version), "%s", version );
    return installed;
}

STEPS

static char game[512], program[600];

/* One run: the game's choice, the switches, then the profile's step and Carafe's. */
static void start( const char *source_name, int setting, int off_file, int game_fix )
{
    char path[700];

    logged[0] = 0;
    installed_version[0] = 0;
    runtime_dxvk_source = !strcmp( source_name, "Sarek" ) ? DXVK_SOURCE_SAREK : DXVK_SOURCE_OFFICIAL;
    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s",
              !strcmp( source_name, "Sarek" ) ? "1.14.1" : source_name );
    runtime_carafe_dxvk_setting = setting;
    runtime_carafe_dxvk_from = setting == CARAFE_DXVK_SETTING_OFF ? "carafe-dxvk=0 in the game's settings"
                                                                  : "default";
    runtime_game_fix = game_fix;
    runtime_profile_dxvk_taken = 0;
    snprintf( path, sizeof(path), "%s/no-carafe-dxvk.txt", game );
    if (off_file) { FILE *f = fopen( path, "w" ); assert( f ); fclose( f ); }
    else unlink( path );
    {
        char conf[256] = "";
        const struct game_profile *profile = game_profile_find( program );

        assert( runtime_profile_dxvk( profile, 0x014c, conf, sizeof(conf) ) );
        runtime_carafe_dxvk( program, profile, 0x014c );
    }
}

static int has( const char *text ) { return strstr( logged, text ) != NULL; }

int main( void )
{
    const char *tmp = getenv( "TMPDIR" );
    char path[700];

    assert( tmp );
    snprintf( game, sizeof(game), "%s/DmC", tmp );
    assert( !mkdir( game, 0700 ) );
    snprintf( path, sizeof(path), "%s/DevilGame", game );
    assert( !mkdir( path, 0700 ) );
    snprintf( path, sizeof(path), "%s/Binaries", game );
    assert( !mkdir( path, 0700 ) );
    snprintf( game, sizeof(game), "%s/DmC/Binaries/Win32", tmp );
    assert( !mkdir( game, 0700 ) );
    snprintf( program, sizeof(program), "%s/DMC-DevilMayCry.exe", game );

    /* DmC as users have it, the bundled DXVK: the profile's step leaves
     * it to Carafe's, which takes it, said with its reason and its switch. */
    start( "", CARAFE_DXVK_SETTING_PROFILE, 0, 1 );
    assert( runtime_dxvk_source == DXVK_SOURCE_OFFICIAL && !strcmp( runtime_dxvk_version, CARAFE_DXVK_VERSION ) );
    assert( installed_machine == 0x014c && !strcmp( installed_version, CARAFE_DXVK_VERSION ) );
    assert( has( "[PROFILE] DmC: Devil May Cry: DXVK 3.1.1-carafe-autorun over the game's choice, DXVK newest "
                 "(its Direct3D 9 calls took a core" ) );
    assert( has( "carafe-dxvk=0 in the game's settings or no-carafe-dxvk.txt beside it turns it off" ) );
    assert( !runtime_profile_dxvk_taken );
    puts( "DmC's profile takes our DXVK with Carafe's patches over the game's choice, said with its switch" );
    /* Over Sarek, said as Sarek's. */
    start( "Sarek", CARAFE_DXVK_SETTING_PROFILE, 0, 1 );
    assert( runtime_dxvk_source == DXVK_SOURCE_OFFICIAL && !strcmp( runtime_dxvk_version, CARAFE_DXVK_VERSION ) &&
            has( "over the game's choice, Sarek 1.14.1 (" ) );
    /* Chosen by the game's settings already. */
    start( CARAFE_DXVK_VERSION, CARAFE_DXVK_SETTING_PROFILE, 0, 1 );
    assert( has( "DXVK 3.1.1-carafe-autorun, as the game's settings choose" ) && !has( "over the game's choice" ) );
    /* carafe-dxvk=1 on top of the profile: the player's choice. */
    start( "", CARAFE_DXVK_SETTING_ON, 0, 1 );
    assert( !strcmp( runtime_dxvk_version, CARAFE_DXVK_VERSION ) && has( "(the player's choice)" ) );

    /* Switched off: the setting, the file beside the game (over a 1). */
    start( "", CARAFE_DXVK_SETTING_OFF, 0, 1 );
    assert( !runtime_dxvk_version[0] && runtime_dxvk_source == DXVK_SOURCE_OFFICIAL );
    assert( has( "[PROFILE] DmC: Devil May Cry: DXVK 3.1.1-carafe-autorun (Carafe's patches) off by carafe-dxvk=0 "
                 "in the game's settings; the game's DXVK and settings stay as they are" ) );
    start( "Sarek", CARAFE_DXVK_SETTING_PROFILE, 1, 1 );
    assert( runtime_dxvk_source == DXVK_SOURCE_SAREK && !strcmp( runtime_dxvk_version, "1.14.1" ) );
    assert( has( "off by no-carafe-dxvk.txt beside the game" ) );
    start( "", CARAFE_DXVK_SETTING_ON, 1, 1 );
    assert( !runtime_dxvk_version[0] && has( "off by no-carafe-dxvk.txt" ) );
    /* game-fix=0: the profile's left out. */
    start( "", CARAFE_DXVK_SETTING_PROFILE, 0, 0 );
    assert( !runtime_dxvk_version[0] && has( "game-fix=0 in the game's settings; DXVK 3.1.1-carafe-autorun left out" ) );
    /* Not on the card. */
    installed = 0;
    start( "", CARAFE_DXVK_SETTING_PROFILE, 0, 1 );
    assert( !runtime_dxvk_version[0] && has( "DXVK 3.1.1-carafe-autorun is not on the card for this program" ) );
    installed = 1;
    /* DXVK + VKD3D: the paired DXVK stays. */
    runtime_d3d = LAUNCHER_D3D_DXVK_VKD3D;
    start( "", CARAFE_DXVK_SETTING_PROFILE, 0, 1 );
    assert( !runtime_dxvk_version[0] && has( "DXVK 3.1.1-carafe-autorun left out, the DXVK paired with VKD3D stays" ) );
    runtime_d3d = LAUNCHER_D3D_DXVK;
    puts( "carafe-dxvk=0, no-carafe-dxvk.txt, game-fix=0, VKD3D and a card without it leave the game's DXVK, said" );

    /* Another program: nothing, unless carafe-dxvk=1. */
    snprintf( program, sizeof(program), "%s/Other.exe", game );
    start( "2.7.1", CARAFE_DXVK_SETTING_PROFILE, 0, 1 );
    assert( !strcmp( runtime_dxvk_version, "2.7.1" ) && !logged[0] );
    start( "2.7.1", CARAFE_DXVK_SETTING_OFF, 0, 1 );
    assert( !strcmp( runtime_dxvk_version, "2.7.1" ) && !logged[0] );
    start( "2.7.1", CARAFE_DXVK_SETTING_ON, 0, 0 );
    assert( !strcmp( runtime_dxvk_version, CARAFE_DXVK_VERSION ) );
    assert( has( "[DXVK] carafe-dxvk=1 in the game's settings: DXVK 3.1.1-carafe-autorun over the game's choice, "
                 "DXVK 2.7.1 (the player's choice)" ) );
    puts( "carafe-dxvk=1 takes it for any game, game-fix=0 or not" );
    puts( "runtime steps passed" );
    return 0;
}
'''


def runtime_steps(text):
    return (block(text, 'static const char *runtime_dxvk_source_name( enum dxvk_source source )') +
            block(text, 'static int runtime_profile_dxvk( const struct game_profile *profile, USHORT machine, '
                        'char *conf, size_t size )') +
            block(text, 'static void runtime_carafe_dxvk( const char *target, const struct game_profile *profile, '
                        'USHORT machine )'))


def run_runtime(name, text):
    tree = work / name
    copy_sources(tree, header, settings)
    (tree / 'tests/runtime_carafe.c').write_text(FIXTURE.replace('STEPS', runtime_steps(text)))
    return compile_run(tree, tree / 'tests/runtime_carafe.c', tree / 'runtime_carafe')


# ---- 3. The rest from the text: main's order, the launcher, the build, the patches.
CARAFE_PATCHES = [
    '0001-dxvk-thread-creation-retries-before-it-gives-up.patch',
    '0002-dxvk-thread-takes-how-long-to-retry.patch',
    '0003-dxvk-goes-on-with-the-compiler-threads-it-got.patch',
    '0004-dxvk-unchanged-states-return-before-the-device-lock.patch',
    '0005-dxvk-d3d9-counts-calls-per-frame.patch',
    '0006-dxvk-d3d9-counts-sync-points-per-frame.patch',
    '0007-dxvk-d3d9-front-end-runs-on-its-own-thread.patch',
    '0008-dxvk-d3d9-counts-calls-into-a-linked-effect-library.patch',
    '0009-dxvk-d3d9-linked-effect-library-runs-on-its-own-thread.patch',
    '0010-dxvk-d3d9-bigger-queue-and-counts-locks-that-wait.patch',
    '0011-dxvk-d3d9-effect-worker-joins-repeated-passes.patch',
    '0012-dxvk-d3d9-managed-buffer-locks-use-a-copy.patch',
    '0013-dxvk-d3d9-effect-thread-for-wines-d3dx.patch',
    '0014-dxvk-d3d9-fewer-waits-of-the-game-thread.patch',
    '0015-dxvk-d3d9-front-end-and-effect-threads-on.patch',
    '0015-dxvk-reject-processvertices-without-output-format.patch',
    '0016-dxvk-counts-pipelines-built-while-drawing.patch',
    '0017-dxvk-pipelines-can-be-built-without-holding-the-frame.patch',
    '0018-dxvk-a-bound-pipeline-is-not-bound-again.patch',
    '0019-dxvk-frame-rate-limiter-methods-and-pacing.patch',
    '0020-dxvk-every-compiler-worker-takes-every-job.patch',
    '0021-dxvk-counts-linked-pipelines-and-waiting-compiles.patch',
    '0022-dxvk-background-pipelines-and-all-workers-on.patch',
]
OURS = '0023-autorun-front-end-pause-from-emmintrin.patch'
patch_dir = hw / 'patches/dxvk-3.1.1-carafe'
patches = {p.name: p.read_text(encoding='utf-8') for p in sorted(patch_dir.glob('*.patch'))}


def text_checks(t):
    rt, la, bt, pt = t['runtime'], t['launcher'], t['build'], t['patches']
    # The build: ours first, then the variant -- Carafe's patches, our fix, ours on top -- the same release.
    lines = re.findall(r"^(?:builds=')?(\S+) ([0-9a-f]{40}) ([^'\n]+)'?$", bt, re.M)
    assert ('3.1.1-autorun', 'b1a1c99ab52b687cf950d62c88bc2fa316b41663', 'dxvk-3.1.1') in lines, lines
    assert ('3.1.1-carafe-autorun', 'b1a1c99ab52b687cf950d62c88bc2fa316b41663', 'dxvk-3.1.1-carafe dxvk-3.1.1') \
        in lines, lines
    assert 'version="${label%%-*}"' in bt and 'for folder in $folders; do' in bt
    apply = bt.index('        for p in "$horizon_wine/patches/$folder"/*.patch; do\n'
                     '            git -C "$src" apply --index --whitespace=nowarn "$p"\n')
    assert bt.index('    for folder in $folders; do\n', apply - 60) < apply
    assert 'echo "patch $folder/$p $(sha256sum < "$p" | cut -d\' \' -f1)"' in bt
    # The patches: Carafe's 23, each zlib by its own word, then ours, in the order applied.
    assert sorted(pt) == sorted(CARAFE_PATCHES + [OURS]) and sorted(pt)[-1] == OURS, sorted(pt)
    for name, body in pt.items():
        head = re.split(r'(?m)^(?:diff |--- )', body, maxsplit=1)[0]
        assert re.search(r'^zlib, as the files? it changes\.$', head, re.M | re.I), f'{name}: no zlib line'
        assert 'GPL' not in head, f'{name}: GPL in its header'
    # ProcessVertices without an output declaration or FVF refused (0015).
    pv = pt['0015-dxvk-reject-processvertices-without-output-format.patch']
    assert '+    if (unlikely(!pVertexDecl && !dst->Desc()->FVF))\n+      return D3DERR_INVALIDCALL;\n' in pv
    # The front end and effects on, background pipelines on: what the [DXVK] line says.
    on = pt['0015-dxvk-d3d9-front-end-and-effect-threads-on.patch']
    for option in ('frontEndThread', 'effectThread', 'effectPassMerge', 'managedBufferCopies'):
        assert re.search(rf'^\+.*"d3d9\.{option}",\s+true\);$', on, re.M), option
    assert '+      method = config.getOption<std::string>("dxvk.shaderCompilationMethod", "async");' in \
        pt['0022-dxvk-background-pipelines-and-all-workers-on.patch']
    # Ours: <intrin.h> out of the front end for <emmintrin.h>, the line 0007 adds.
    assert '+#include <intrin.h>\n' in pt['0007-dxvk-d3d9-front-end-runs-on-its-own-thread.patch']
    fix = pt[OURS]
    assert '--- a/src/d3d9/d3d9_front_end.h\n' in fix and '-#include <intrin.h>\n+#include <emmintrin.h>\n' in fix
    # The runtime: the switch read with the game's settings and reset for each game, the step after the
    # profile's and before the memory mark's, the line of what it changes after the version is resolved.
    assert '#include "carafe_dxvk.h"' in rt
    reset = rt.index('        runtime_carafe_dxvk_setting = CARAFE_DXVK_SETTING_PROFILE;\n'
                     '        runtime_carafe_dxvk_from = "default";\n')
    read = rt.index('                if (launcher_kv_get( &kv, CARAFE_DXVK_SETTING, carafe, sizeof(carafe) ))\n', reset)
    assert rt.index('                    runtime_carafe_dxvk_setting = carafe_dxvk_setting( carafe );\n', read) - read < 200
    profile = rt.index('                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,\n', read)
    carafe = rt.index('                    runtime_carafe_dxvk( target, game_profile_find( target ), machine );\n', profile)
    low = rt.index('                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))\n',
                   carafe)
    resolve = rt.index('                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, '
                       'runtime_dxvk_version, &selected );\n', low)
    says = rt.index('                    if (selected.installed && runtime_dxvk_source == DXVK_SOURCE_OFFICIAL &&\n'
                    '                        carafe_dxvk_build( selected.version ))\n'
                    '                        log_line( "[DXVK] %s: " CARAFE_DXVK_SAYS, selected.version );\n', resolve)
    chunk = rt.index('runtime_dxvk_chunk_default( selected.version, graphics.text, sizeof(graphics.text) )', says)
    assert profile < carafe < low < resolve < says < chunk
    # The launcher shows the DXVK the game gets: the profile's own, Carafe's over it, the memory mark's.
    over = block(la, 'static int dxvk_taken_over(')
    assert 'if (launcher_kv_get( &kv, CARAFE_DXVK_SETTING, value, sizeof(value) )) carafe = carafe_dxvk_setting( value );' \
        in over
    assert '"%s" CARAFE_DXVK_OFF_FILE' in over
    assert 'carafe_off = n > 0 && (size_t)n < sizeof(path) - length && file_exists( path );' in over
    own = over.index('    if (game_fix && profile && profile->dxvk_version && !carafe_dxvk_build( profile->dxvk_version ) &&')
    step = over.index('    switch (carafe_dxvk_step( profile && profile->dxvk_version && '
                      'carafe_dxvk_build( profile->dxvk_version ),\n'
                      '                              carafe, carafe_off, game_fix, 0,', own)
    assert over.index('    case CARAFE_DXVK_PROFILE:\n        *version = CARAFE_DXVK_VERSION;\n'
                      '        over = DXVK_OVER_PROFILE;\n', step)
    assert over.index('    case CARAFE_DXVK_ASKED:\n        *version = CARAFE_DXVK_VERSION;\n'
                      '        over = DXVK_OVER_CARAFE;\n', step)
    mark = over.index('    if (!game_fix || own) return over;\n', step)
    assert over.index('    *version = LOW_MEMORY_DXVK_VERSION;\n    return DXVK_OVER_LOW_MEMORY;', mark)
    row = la.index('                int over = dxvk_taken_over( l, p, &over_version );\n')
    assert la.index('over == DXVK_OVER_PROFILE && carafe_dxvk_build( over_version ) ?\n'
                    '                         "This game\'s profile starts it on Autorun\'s DXVK with Carafe\'s', row) - row < 1500
    assert la.index('over == DXVK_OVER_CARAFE ? "carafe-dxvk" : "game profile", chosen );', row) - row < 3500
    # A variant never stands in for another of ours.
    assert '        if (!launcher_dxvk_own_build( versions[i] ) || launcher_dxvk_own_variant( versions[i] )) continue;\n' \
        in t['releases']


def expect_fail(what, ok):
    if ok:
        failed.append(what)
        print(f'MISSED: mutant survived: {what}')
    else:
        print(f'mutant fails as it should: {what}')


texts = {'runtime': runtime, 'launcher': launcher, 'build': build_tool, 'patches': patches, 'releases': releases}

result = run_header('original', header, settings)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stdout + result.stderr
result = run_runtime('runtime', runtime)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stdout + result.stderr
text_checks(texts)
print('build, patches, runtime order and launcher read as they should')

header_mutants = {
    'the file does not win over a 1': ('    if (off_file || setting == CARAFE_DXVK_SETTING_OFF)',
                                       '    if (!asked && (off_file || setting == CARAFE_DXVK_SETTING_OFF))'),
    'off said where nothing asks': ('return profile_asks || asked ? CARAFE_DXVK_OFF : CARAFE_DXVK_NONE;',
                                    'return CARAFE_DXVK_OFF;'),
    'game-fix=0 over the player\'s 1': ('    if (!asked && !game_fix) return CARAFE_DXVK_GAME_FIX;\n',
                                       '    if (!game_fix) return CARAFE_DXVK_GAME_FIX;\n'),
    'game-fix=0 ignored': ('    if (!asked && !game_fix) return CARAFE_DXVK_GAME_FIX;\n', '    (void)game_fix;\n'),
    'VKD3D ignored': ('    if (vkd3d) return CARAFE_DXVK_VKD3D;\n', '    (void)vkd3d;\n'),
    'taken when not on the card': ('    if (!installed) return CARAFE_DXVK_NOT_ON_CARD;\n', '    (void)installed;\n'),
    'the setting\'s 1 taken as the profile': ('    return asked ? CARAFE_DXVK_ASKED : CARAFE_DXVK_PROFILE;',
                                              '    return CARAFE_DXVK_PROFILE;'),
    'any value turns it on': ('    if (!strcmp( value, "1" ) || !strcasecmp( value, "on" )) return CARAFE_DXVK_SETTING_ON;\n'
                              '    return CARAFE_DXVK_SETTING_PROFILE;',
                              '    return CARAFE_DXVK_SETTING_ON;'),
    'off in one case only': ('!strcasecmp( value, "off" )', '!strcmp( value, "off" )'),
    'another version taken as the build': ('    return length > suffix && !strcmp( version + length - suffix, CARAFE_DXVK_SUFFIX );',
                                           '    return length > suffix && strstr( version, "carafe" ) != NULL;'),
    'the line without its options': ('(d3d9.frontEndThread, d3d9.effectThread, ', '('),
}
settings_mutants = {
    'a variant\'s release with its name': (
        '        (length = strlen( version ) - (sizeof(LAUNCHER_DXVK_OWN_SUFFIX) - 1) -\n'
        '                  launcher_dxvk_own_variant( version )) >= size) return 0;',
        '        (length = strlen( version ) - (sizeof(LAUNCHER_DXVK_OWN_SUFFIX) - 1)) >= size) return 0;'),
    'a release number taken as a variant': ("version[i - 1] != '-' || !isdigit( (unsigned char)version[i - 2] )",
                                            "version[i - 1] != '-'"),
    'capitals taken as a variant': ('islower( (unsigned char)version[i - 1] )', 'isalpha( (unsigned char)version[i - 1] )'),
}
for what, (old, new) in header_mutants.items():
    assert header.count(old) == 1, what
    result = run_header('h-' + re.sub(r'\W+', '-', what), header.replace(old, new), settings)
    expect_fail(what, result.returncode == 0)
for what, (old, new) in settings_mutants.items():
    assert settings.count(old) == 1, what
    result = run_header('s-' + re.sub(r'\W+', '-', what), header, settings.replace(old, new))
    expect_fail(what, result.returncode == 0)

steps = runtime_steps(runtime)
runtime_mutants = {
    'the profile takes the build past its switch': (
        '    if (!profile || !profile->dxvk_version || carafe_dxvk_build( profile->dxvk_version )) return 1;',
        '    if (!profile || !profile->dxvk_version) return 1;'),
    'the file beside the game not read': ('    off_file = length > 0 && (size_t)length < sizeof(path) && !access( path, F_OK );',
                                          '    off_file = 0 && length;'),
    'the switch\'s source not said': ('    if (off_file) runtime_carafe_dxvk_from = CARAFE_DXVK_OFF_FILE " beside the game";\n', ''),
    'game-fix not passed': ('runtime_carafe_dxvk_setting, off_file, runtime_game_fix,',
                            'runtime_carafe_dxvk_setting, off_file, 1,'),
    'VKD3D not passed': ('                             runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D,\n',
                         '                             0,\n'),
    'the card asked for another version': (
        'dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine, CARAFE_DXVK_VERSION ) );\n    switch (step)',
        'dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine, "3.1.1-autorun" ) );\n    switch (step)'),
    'the source kept': ('    runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;\n    snprintf( runtime_dxvk_version, '
                        'sizeof(runtime_dxvk_version), "%s", CARAFE_DXVK_VERSION );\n}',
                        '    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", CARAFE_DXVK_VERSION );\n}'),
    'the game\'s choice not said': ('        log_line( "%s DXVK " CARAFE_DXVK_VERSION " over the game\'s choice, %s %s (%s); carafe-dxvk=0',
                                    '        log_line( "%s DXVK " CARAFE_DXVK_VERSION " (%s %s, %s); carafe-dxvk=0'),
    'the switch not said': ('(%s); carafe-dxvk=0 in the game\'s "\n                  "settings or " CARAFE_DXVK_OFF_FILE " beside it turns it off"',
                            '(%s)"'),
    'the profile\'s reason not its DXVK\'s': ('profile->dxvk_why ? profile->dxvk_why : profile->why', 'profile->why'),
    'the memory mark kept out': ('    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", CARAFE_DXVK_VERSION );\n}',
                                 '    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", CARAFE_DXVK_VERSION );\n'
                                 '    runtime_profile_dxvk_taken = 1;\n}'),
    'off not said': ('    case CARAFE_DXVK_OFF:\n        log_line(', '    case CARAFE_DXVK_OFF:\n        if (0) log_line('),
}
for what, (old, new) in runtime_mutants.items():
    assert steps.count(old) == 1, what
    result = run_runtime('r-' + re.sub(r'\W+', '-', what), runtime.replace(old, new))
    expect_fail(what, result.returncode == 0)


def text_mutant(what, key, old, new, name=None):
    mutated = dict(texts)
    if key == 'patches':
        mutated['patches'] = dict(patches)
        if new is None:
            del mutated['patches'][name]
        else:
            assert patches[name].count(old) == 1, what
            mutated['patches'][name] = patches[name].replace(old, new)
    else:
        assert texts[key].count(old) == 1, what
        mutated[key] = texts[key].replace(old, new)
    try:
        text_checks(mutated)
    except (AssertionError, ValueError):
        expect_fail(what, False)
    else:
        expect_fail(what, True)


text_mutant('our patch not over Carafe\'s', 'build', 'dxvk-3.1.1-carafe dxvk-3.1.1\'', 'dxvk-3.1.1-carafe\'')
text_mutant('ours under Carafe\'s', 'build', 'dxvk-3.1.1-carafe dxvk-3.1.1\'', 'dxvk-3.1.1 dxvk-3.1.1-carafe\'')
text_mutant('the variant not built', 'build', "\n3.1.1-carafe-autorun b1a1c99ab52b687cf950d62c88bc2fa316b41663 "
            "dxvk-3.1.1-carafe dxvk-3.1.1'", "'")
text_mutant('one folder of patches only', 'build', '    for folder in $folders; do\n        for p in',
            '    for folder in dxvk-$version; do\n        for p in')
text_mutant('ProcessVertices patch left out', 'patches', None, None,
            '0015-dxvk-reject-processvertices-without-output-format.patch')
text_mutant('ProcessVertices accepted', 'patches', '+      return D3DERR_INVALIDCALL;\n', '+      return D3D_OK;\n',
            '0015-dxvk-reject-processvertices-without-output-format.patch')
text_mutant('the 32-bit fix left out', 'patches', None, None, OURS)
text_mutant('a patch of another licence', 'patches', 'Zlib, as the files it changes.', 'GPL-3.0, as Carafe is.',
            '0009-dxvk-d3d9-linked-effect-library-runs-on-its-own-thread.patch')
text_mutant('the front end off by default', 'patches',
            '"d3d9.frontEndThread",                true);', '"d3d9.frontEndThread",                false);',
            '0015-dxvk-d3d9-front-end-and-effect-threads-on.patch')
text_mutant('the setting not read', 'runtime',
            '                    runtime_carafe_dxvk_setting = carafe_dxvk_setting( carafe );\n', '')
text_mutant('the setting kept from the last game', 'runtime',
            '        runtime_carafe_dxvk_setting = CARAFE_DXVK_SETTING_PROFILE;\n        runtime_carafe_dxvk_from = "default";\n', '')
text_mutant('Carafe\'s step not taken', 'runtime',
            '                    runtime_carafe_dxvk( target, game_profile_find( target ), machine );\n', '')
text_mutant('a run on it not said', 'runtime', '                        log_line( "[DXVK] %s: " CARAFE_DXVK_SAYS, selected.version );\n',
            '                        (void)0;\n')
text_mutant('the launcher without the switch', 'launcher',
            '        if (launcher_kv_get( &kv, CARAFE_DXVK_SETTING, value, sizeof(value) )) carafe = carafe_dxvk_setting( value );\n', '')
text_mutant('the launcher\'s memory mark over the profile\'s own', 'launcher',
            '    if (!game_fix || own) return over;\n', '    if (!game_fix) return over;\n')
text_mutant('the launcher\'s carafe-dxvk=1 not shown', 'launcher',
            '        *version = CARAFE_DXVK_VERSION;\n        over = DXVK_OVER_CARAFE;\n',
            '        *version = CARAFE_DXVK_VERSION;\n        over = DXVK_OVER_PROFILE;\n')
text_mutant('a variant stands in', 'releases', ' || launcher_dxvk_own_variant( versions[i] )) continue;', ') continue;')

if failed:
    sys.exit(f'FAIL: {len(failed)} mutants survived: {failed}')
print(f'PASS Carafe DXVK; scratch in {work}')
