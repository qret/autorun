#!/usr/bin/env python3
"""What runs a game whose settings name one of our DXVK builds the card does
not have (Sarek's 1.13.0-autorun and 1.14.1-autorun left the package,
and games kept the name): in this order, the build itself when it is there;
the release it was built from (the same DLLs), downloaded or bundled; for a
Sarek or GPLAsync build, our own Official build the package brings, the
newest on the card; and only then Wine's Direct3D
(dxvk_releases.c, dxvk_own_build_stand_in). The runtime says which once, and
takes it for the game (runtime.c, runtime_dxvk_stand_in), after the game's
profile and before the DXVK is resolved. The launcher shows the release in
place of the build, offers to download it, falls back to our build, and
writes the release into the game's settings once it is there
(launcher_graphics.c, own_build_gone; launcher.c).

A build of ours the package no longer brings (3.1.1-carafe-autorun)
is no build of ours: <release>-autorun only
(launcher_settings.h, launcher_dxvk_own_build), so it is neither listed,
nor the newest of ours, nor stood in; its folders are removed at the start
(dxvk_releases.c, dxvk_remove_retired; runtime.c), and a game's settings
that name it take 3.1.1-autorun (launcher_settings_read).

Then each of a few mutants of that code must fail the same test."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
releases = (source / 'dxvk_releases.c').read_text()
runtime = (source / 'runtime.c').read_text(encoding='utf-8')
graphics = (source / 'launcher_graphics.c').read_text()
settings_h = (source / 'launcher_settings.h').read_text()
launcher = (source / 'launcher.c').read_text()


def function(text, name):
    start = text.index(name)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


# Where the code sits.
create = function(runtime, 'static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params')
assert create.index('runtime_dxvk_stand_in( main_image_info.Machine );') < \
    create.index('dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, main_image_info.Machine')
settings = runtime[runtime.index('if (!runtime_profile_dxvk( game_profile_find( target ), machine,'):]
assert settings.index('runtime_dxvk_stand_in( machine );') < \
    settings.index('dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );') < \
    settings.index('dxvk_options_apply(')
ensure = function(graphics, 'static int ensure_backend')
assert ensure.index('own_build_gone( g, machine, combined, source_ptr, version )') < \
    ensure.index('use_installed( g, machine, vkd3d, combined, source_ptr, version )'), \
    'another DXVK on the card is taken before the release of our build'
gone = function(graphics, 'static int own_build_gone')
assert gone.index('dxvk_resolve_version( *source, g->root, machine, release, &selected );') < \
    gone.index('ui_confirm( g->ui, title, text, "Download" )') < \
    gone.index('download_release( g, machine, 0, combined, *source, release, release )') < \
    gone.index('dxvk_newest_own_build( DXVK_SOURCE_OFFICIAL, g->root, machine, own )')
assert '*source == DXVK_SOURCE_OFFICIAL ||' in gone
select = function(graphics, 'int launcher_graphics_select')
assert select.index('dxvk_own_build_gone( m->source, g->root, machine, current, release )') < \
    select.index('resolve_version( g, machine, vkd3d, m->source, current, &m->selected );')
prepare = function(launcher, 'static int prepare_program_graphics')
assert prepare.index('int gone = dxvk_own_build_gone(') < prepare.index('launcher_graphics_ensure(') < \
    prepare.index('strcpy( p->settings.dxvk_version, release );') < prepare.index('save_program_settings( l, p );')
assert 'if (dxvk_own_build_gone( p->settings.dxvk_source, l->options->runtime_dir, p->machine, version, release ))' \
    in launcher, 'the game\'s page shows our missing build, not the release to download'

stand_in = function(releases, 'int dxvk_newest_own_build') + '\n\n' + \
    function(releases, 'int dxvk_own_build_gone') + '\n\n' + \
    function(releases, 'enum dxvk_stand_in dxvk_own_build_stand_in')
said = function(runtime, 'static const char *runtime_dxvk_source_name') + '\n\n' + \
    function(runtime, 'static void runtime_dxvk_stand_in')
assert stand_in in releases
assert 'int gone = dxvk_remove_retired( RUNTIME_DIR, removed, sizeof(removed) );' in \
    runtime[runtime.index('    runtime_shader_cache_setup( wine_nx_config_bool('):][:900], \
    'the retired builds are not removed at the start'

fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <unistd.h>

#include "dxvk_releases.c"

void wine_nx_runtime_trace( const char *message ) { (void)message; }
void sha256CalculateHash( void *dst, const void *src, size_t size )
{
    (void)dst; (void)src; (void)size;
    abort();
}

typedef unsigned short USHORT;
static char logged[4096], card[64] = "stand-in-XXXXXX";
static int lines;
#define RUNTIME_DIR card
static void log_line( const char *fmt, ... )
{
    va_list args;
    size_t used = strlen( logged );

    va_start( args, fmt );
    vsnprintf( logged + used, sizeof(logged) - used, fmt, args );
    va_end( args );
    lines++;
}
static enum dxvk_source runtime_dxvk_source;
static char runtime_dxvk_version[32];

SAID

static void dll( const char *directory, unsigned short machine )
{
    char path[1024];
    unsigned char pe[128] = {0};
    FILE *file;

    snprintf( path, sizeof(path), "%s/drive_c/%s", card, directory );
    assert( make_directories( path ) );
    snprintf( path, sizeof(path), "%s/drive_c/%s/d3d9.dll", card, directory );
    pe[0] = 'M'; pe[1] = 'Z'; pe[0x3c] = 64;
    pe[64] = 'P'; pe[65] = 'E'; pe[68] = machine; pe[69] = machine >> 8;
    pe[87] = 0x20; pe[88] = 0x0b; pe[89] = machine == 0x8664 ? 2 : 1;
    assert( (file = fopen( path, "wb" )) );
    assert( fwrite( pe, 1, sizeof(pe), file ) == sizeof(pe) );
    assert( !fclose( file ) );
}

static void gone( const char *directory )
{
    char command[1100];

    snprintf( command, sizeof(command), "rm -rf '%s/drive_c/%s'", card, directory );
    assert( !system( command ) );
}

/* What stands in for source and version, and what they become. */
static void expect( enum dxvk_source source, unsigned short machine, const char *version, enum dxvk_stand_in result,
                    enum dxvk_source to_source, const char *to_version )
{
    char asked[32];

    snprintf( asked, sizeof(asked), "%s", version );
    assert( dxvk_own_build_stand_in( &source, card, machine, asked ) == result );
    assert( source == to_source && !strcmp( asked, to_version ) );
}

int main(void)
{
    char release[32], own[32];

    assert( mkdtemp( card ) );
    /* Sarek's build on the card (a user's card from earlier builds): itself. */
    dll( "dxvk-sarek64/versions/1.14.1-autorun", 0x8664 );
    dll( "dxvk-sarek64/versions/1.14.1", 0x8664 );
    dll( "dxvk64/versions/3.1.1-autorun", 0x8664 );
    expect( DXVK_SOURCE_SAREK, 0x8664, "1.14.1-autorun", DXVK_STAND_IN_NONE, DXVK_SOURCE_SAREK, "1.14.1-autorun" );
    assert( !dxvk_own_build_gone( DXVK_SOURCE_SAREK, card, 0x8664, "1.14.1-autorun", release ) );
    /* A release, not our build: never stood in for, whether there or not. */
    expect( DXVK_SOURCE_SAREK, 0x8664, "1.13.0", DXVK_STAND_IN_NONE, DXVK_SOURCE_SAREK, "1.13.0" );
    expect( DXVK_SOURCE_SAREK, 0x8664, "", DXVK_STAND_IN_NONE, DXVK_SOURCE_SAREK, "" );
    /* The build gone, the release downloaded: the release, before our own DXVK. */
    gone( "dxvk-sarek64/versions/1.14.1-autorun" );
    assert( dxvk_own_build_gone( DXVK_SOURCE_SAREK, card, 0x8664, "1.14.1-autorun", release ) &&
            !strcmp( release, "1.14.1" ) );
    expect( DXVK_SOURCE_SAREK, 0x8664, "1.14.1-autorun", DXVK_STAND_IN_RELEASE, DXVK_SOURCE_SAREK, "1.14.1" );
    /* The release for the other machine only does not count. */
    gone( "dxvk-sarek64/versions/1.14.1" );
    dll( "dxvk-sarek/versions/1.14.1", 0x014c );
    dll( "dxvk-sarek64/versions/1.14.1", 0x014c );
    /* Neither: our Official build the package brings, the newest of ours, a
     * release of DXVK beside it not taken. */
    dll( "dxvk64/versions/3.0-autorun", 0x8664 );
    dll( "dxvk64/versions/9.0", 0x8664 );
    expect( DXVK_SOURCE_SAREK, 0x8664, "1.14.1-autorun", DXVK_STAND_IN_AUTORUN, DXVK_SOURCE_OFFICIAL, "3.1.1-autorun" );
    assert( dxvk_newest_own_build( DXVK_SOURCE_OFFICIAL, card, 0x8664, own ) && !strcmp( own, "3.1.1-autorun" ) );
    /* A 32-bit game: its own folders. */
    expect( DXVK_SOURCE_SAREK, 0x014c, "1.14.1-autorun", DXVK_STAND_IN_RELEASE, DXVK_SOURCE_SAREK, "1.14.1" );
    gone( "dxvk-sarek" );
    expect( DXVK_SOURCE_SAREK, 0x014c, "1.13.0-autorun", DXVK_STAND_IN_MISSING, DXVK_SOURCE_SAREK, "1.13.0-autorun" );
    dll( "dxvk/versions/3.1.1-autorun", 0x014c );
    /* A 32-bit game keeps the release it chose, missing: our DXVK is not
     * tested on 32-bit games. */
    expect( DXVK_SOURCE_SAREK, 0x014c, "1.13.0-autorun", DXVK_STAND_IN_MISSING, DXVK_SOURCE_SAREK, "1.13.0-autorun" );
    /* Our Official build gone: its release, never another build of ours. */
    gone( "dxvk64/versions/3.1.1-autorun" );
    expect( DXVK_SOURCE_OFFICIAL, 0x8664, "3.1.1-autorun", DXVK_STAND_IN_MISSING, DXVK_SOURCE_OFFICIAL, "3.1.1-autorun" );
    {
        /* ... also when the release is the folder's bundled one. */
        char path[1024];

        dll( "dxvk64", 0x8664 );
        snprintf( path, sizeof(path), "%s/drive_c/dxvk64/dxvk-manifest.json", card );
        assert( write_atomic( path, "{\"version\":\"3.1.1\"}", 19 ) );
        expect( DXVK_SOURCE_OFFICIAL, 0x8664, "3.1.1-autorun", DXVK_STAND_IN_RELEASE, DXVK_SOURCE_OFFICIAL, "3.1.1" );
    }
    dll( "dxvk64/versions/3.1.1-autorun", 0x8664 );

    /* The runtime: says it once and runs the game with it. */
    runtime_dxvk_source = DXVK_SOURCE_SAREK;
    strcpy( runtime_dxvk_version, "1.14.1-autorun" );
    runtime_dxvk_stand_in( 0x8664 );
    assert( lines == 1 && runtime_dxvk_source == DXVK_SOURCE_OFFICIAL &&
            !strcmp( runtime_dxvk_version, "3.1.1-autorun" ) );
    assert( strstr( logged, "[DXVK] Sarek 1.14.1-autorun is not on the card (Autorun no longer brings it), nor the "
                            "release Sarek 1.14.1; Autorun's DXVK 3.1.1-autorun runs the game instead" ) );
    runtime_dxvk_source = DXVK_SOURCE_SAREK;
    strcpy( runtime_dxvk_version, "1.14.1-autorun" );
    runtime_dxvk_stand_in( 0x8664 );
    assert( lines == 1 && runtime_dxvk_source == DXVK_SOURCE_SAREK );

    /* Only <release>-autorun is ours. */
    assert( launcher_dxvk_own_build( "3.1.1-autorun" ) && launcher_dxvk_own_build( "1.10-autorun" ) );
    assert( !launcher_dxvk_own_build( "3.1.1-carafe-autorun" ) && !launcher_dxvk_own_build( "3-autorun" ) &&
            !launcher_dxvk_own_build( "3.1.1.1-autorun" ) && !launcher_dxvk_own_build( "3.1.1" ) &&
            !launcher_dxvk_own_build( "3.1.1-autorunx" ) && !launcher_dxvk_own_build( "a.1-autorun" ) );
    /* A previous variant left on the card beside ours, sorted before it: not
     * ours, not the newest of ours, not what stands in. */
    dll( "dxvk64/versions/3.1.1-carafe-autorun", 0x8664 );
    dll( "dxvk/versions/3.1.1-carafe-autorun", 0x014c );
    assert( dxvk_newest_own_build( DXVK_SOURCE_OFFICIAL, card, 0x8664, own ) && !strcmp( own, "3.1.1-autorun" ) );
    expect( DXVK_SOURCE_SAREK, 0x8664, "1.13.0-autorun", DXVK_STAND_IN_AUTORUN, DXVK_SOURCE_OFFICIAL, "3.1.1-autorun" );
    {
        /* Removed from the card at the start, both machines; ours stays. */
        char removed[256], path[1024];
        struct stat st;

        assert( dxvk_remove_retired( card, removed, sizeof(removed) ) == 2 );
        assert( !strcmp( removed, "dxvk/versions/3.1.1-carafe-autorun, dxvk64/versions/3.1.1-carafe-autorun" ) );
        snprintf( path, sizeof(path), "%s/drive_c/dxvk64/versions/3.1.1-carafe-autorun", card );
        assert( stat( path, &st ) );
        snprintf( path, sizeof(path), "%s/drive_c/dxvk/versions/3.1.1-carafe-autorun", card );
        assert( stat( path, &st ) );
        assert( dxvk_release_installed( DXVK_SOURCE_OFFICIAL, card, 0x8664, "3.1.1-autorun" ) );
        assert( dxvk_remove_retired( card, removed, sizeof(removed) ) == 0 && !removed[0] );
    }
    {
        /* A game's settings that name it: our build of the release. */
        struct launcher_kv kv = {0};
        struct launcher_settings settings;

        assert( launcher_kv_set( &kv, "dxvk-version", "3.1.1-carafe-autorun" ) );
        launcher_settings_read( &kv, &settings );
        assert( !strcmp( settings.dxvk_version, "3.1.1-autorun" ) );
        assert( launcher_kv_set( &kv, "dxvk-version", "2.7.1" ) );
        launcher_settings_read( &kv, &settings );
        assert( !strcmp( settings.dxvk_version, "2.7.1" ) );
    }
    puts( "DXVK stand-in for our builds gone from the card: order, machines and the runtime's line passed; "
          "a retired build neither ours nor kept" );
    return 0;
}
'''

def build_source(parts):
    return fixture.replace('SAID', parts['SAID'])


mutants = [
    ('the release not taken', 'STAND', '    if (selected.installed)\n    {\n        strcpy( version, release );',
     '    if (0)\n    {\n        strcpy( version, release );'),
    ('our build before the release', 'STAND',
     '    dxvk_resolve_version( *source, runtime_dir, machine, release, &selected );\n',
     '    dxvk_resolve_version( *source, runtime_dir, machine, release, &selected );\n'
     '    if (*source != DXVK_SOURCE_OFFICIAL) selected.installed = 0;\n'),
    ('another build of ours for our Official one', 'STAND', '*source != DXVK_SOURCE_OFFICIAL && ', ''),
    ('a build on the card taken as gone', 'STAND', '    return !selected.installed;', '    return 1;'),
    ('the bundled release missed', 'STAND',
     '    dxvk_resolve_version( *source, runtime_dir, machine, release, &selected );\n    if (selected.installed)',
     '    if (dxvk_release_installed( *source, runtime_dir, machine, release ))'),
    ('a release of DXVK taken as ours', 'STAND', '        if (!launcher_dxvk_own_build( versions[i] )) continue;\n', ''),
    ('the runtime keeps the gone build', 'SAID',
     '    memcpy( runtime_dxvk_version, version, sizeof(runtime_dxvk_version) );\n', ''),
    ('the runtime keeps Sarek', 'SAID', '    runtime_dxvk_source = source;\n', ''),
    ('the runtime says it on every call', 'SAID', '    if (done) return;\n', ''),
    # At first any name ending in -autorun was ours.
    ('a variant taken as ours', 'SETTINGS',
     "    return parts >= 2 && parts <= 3 && !strcmp( (const char *)p, LAUNCHER_DXVK_OWN_SUFFIX );",
     "    return parts && !!strstr( (const char *)p, LAUNCHER_DXVK_OWN_SUFFIX );"),
    ('a fourth part taken as ours', 'SETTINGS', 'parts >= 2 && parts <= 3 &&', 'parts >= 2 &&'),
    ('the retired build kept in settings', 'SETTINGS',
     '        if (instead) snprintf( value, sizeof(value), "%s", instead );\n', ''),
    ('the retired build not removed', 'STAND', '            if (remove_tree( path )) gone++;\n', '            gone++;\n'),
    ('one machine only removed', 'STAND',
     '        for (m = 0; m < sizeof(machines) / sizeof(machines[0]); m++)', '        for (m = 1; m < 2; m++)'),
]

compiler = os.environ.get('CC', 'cc')
with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)

    def run(text, name):
        folder = temp / name
        folder.mkdir()
        (folder / 'dxvk_releases.c').write_text(text['STAND'])
        (folder / 'launcher_settings.h').write_text(text['SETTINGS'])
        (folder / 'test.c').write_text(build_source(text))
        exe = folder / 'test'
        built = subprocess.run([compiler, '-std=gnu11', '-Wall', '-O1', '-g', '-fsanitize=address,undefined',
                                '-fno-sanitize-recover=all', '-I', str(folder), '-I', str(source),
                                '-I', str(root / 'horizon-wine/tests/graphics-shims'), str(folder / 'test.c'),
                                '-lcurl', '-lz', '-lzstd', '-o', str(exe)], capture_output=True, text=True)
        if built.returncode:
            return 'build', built.stderr
        ran = subprocess.run([str(exe)], capture_output=True, text=True, cwd=folder)
        return ran.returncode, ran.stdout + ran.stderr

    parts = {'STAND': releases, 'SAID': said, 'SETTINGS': settings_h}
    rc, out = run(parts, 'stand_in')
    print(out.strip())
    if rc != 0:
        sys.exit(f'FAIL: the stand-in test does not pass ({rc})')
    caught = 0
    for i, (what, part, old, new) in enumerate(mutants):
        assert parts[part].count(old) == 1, f'mutant "{what}": {old!r} is not in {part} once'
        mutated = dict(parts)
        mutated[part] = parts[part].replace(old, new)
        rc, out = run(mutated, f'mutant{i}')
        if rc == 'build':
            sys.exit(f'FAIL: mutant "{what}" does not build:\n{out}')
        if rc == 0:
            print(f'MISSED: mutant "{what}" passes the test')
        else:
            caught += 1
            print(f'caught: {what}')
    print(f'mutants caught: {caught} of {len(mutants)}')
    if caught != len(mutants):
        sys.exit('FAIL: a mutant passed')
print('PASS DXVK stand-in')
