/* Host side of source/wine_mono.c, run by tests/check_wine_mono_install.py:
 *   wine_mono_install unit DIR            the path rules and the wanted note
 *   wine_mono_install archive DIR FILE SHA  installs FILE into DIR
 *   wine_mono_install card DIR SHA          installs what was copied to DIR's card
 * and prints "result=N installed=N version=V". */
#include <assert.h>

#include "wine_mono.c"

void wine_nx_runtime_trace( const char *message )
{
    fprintf( stderr, "%s\n", message );
}

static void check_paths( void )
{
    static const struct { const char *path; int kept; } files[] =
    {
        { "bin/libmono-2.0-x86.dll", 1 }, { "bin/libmono-2.0-x86_64.dll", 1 },
        { "bin/libmono-2.0-arm64.dll", 0 }, { "bin/sub/libmono-2.0-x86.dll", 0 },
        { "etc/mono/config", 1 }, { "etc/mono/4.5/machine.config", 1 }, { "etc/mono/mconfig/config.xml", 0 },
        { "etc/mono", 0 }, { "lib/x86/MonoPosixHelper.dll", 1 }, { "lib/x86_64/wpfgfx_cor3.dll", 1 },
        { "lib/arm64/MonoPosixHelper.dll", 0 }, { "lib/x86/SDL3.dll", 0 }, { "lib/x86/sub/MonoPosixHelper.dll", 0 },
        { "lib/mono/4.5/mscorlib.dll", 1 }, { "lib/mono/4.5/System.dll.config", 1 },
        { "lib/mono/4.5/mcs.exe", 0 }, { "lib/mono/4.5/Facades/netstandard.dll", 1 },
        { "lib/mono/4.5/Other/netstandard.dll", 0 }, { "lib/mono/4.5-api/mscorlib.dll", 0 },
        { "lib/mono/4.5/Microsoft.CodeAnalysis.dll", 0 }, { "lib/mono/xbuild/tasks.dll", 0 },
        { "lib/mono/gac/System/4.0.0.0__key/System.dll", 1 },
        { "lib/mono/gac/Microsoft.Xna.Framework/4.0.0.0__key/Microsoft.Xna.Framework.dll", 0 },
        { "lib/mono/gac/WineMono.FNA/1.0__key/WineMono.FNA.dll", 0 },
        { "lib/mono/gac/System/4.0.0.0__key/System.pdb", 0 }, { "lib/mono/gac//x.dll", 0 }, { "", 0 },
        { "lib/mono/4.5/MSCORLIB.DLL", 0 },
    };
    static const struct { const char *link, *target, *expected; } links[] =
    {
        { MONO_ROOT "/lib/mono/4.5/System.dll", "../gac/System/4.0.0.0__key/System.dll",
          "lib/mono/gac/System/4.0.0.0__key/System.dll" },
        { MONO_ROOT "/lib/a.dll", "./b/../c.dll", "lib/c.dll" },
        { MONO_ROOT "/lib/a.dll", "../../outside.dll", NULL },
        { MONO_ROOT "/lib/a.dll", "../..", NULL },
        { MONO_ROOT "/lib/a.dll", "/etc/passwd", NULL },
        { MONO_ROOT "/lib/a.dll", "c:\\x.dll", NULL },
        { MONO_ROOT "/lib/a.dll", "", NULL },
    };
    char out[256];
    size_t i;

    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (runtime_file( files[i].path ) != files[i].kept)
        {
            fprintf( stderr, "runtime_file(%s) != %d\n", files[i].path, files[i].kept );
            exit( 1 );
        }
    for (i = 0; i < sizeof(links) / sizeof(links[0]); i++)
    {
        int ok = link_target( links[i].link, links[i].target, out, sizeof(out) );

        if (ok != !!links[i].expected || (ok && strcmp( out, links[i].expected )))
        {
            fprintf( stderr, "link_target(%s -> %s) = %d %s\n", links[i].link, links[i].target, ok, ok ? out : "" );
            exit( 1 );
        }
    }
    assert( valid_name( MONO_ROOT ) && valid_name( MONO_ROOT "/bin/x.dll" ) );
    assert( !valid_name( MONO_ROOT "/../x.dll" ) && !valid_name( MONO_ROOT "/lib/../../x" ) );
    assert( !valid_name( MONO_ROOT "x/bin" ) && !valid_name( "other/bin" ) && !valid_name( "/" MONO_ROOT "/bin" ) );
    assert( !valid_name( MONO_ROOT "/lib\\x.dll" ) && !valid_name( MONO_ROOT "/c:x.dll" ) );
    assert( valid_name( MONO_ROOT "/lib/..x.dll" ) );
}

static void check_wanted( const char *dir )
{
    /* As DmC and Styx wrote it. */
    assert( wine_mono_missing_line( "0004:err:mscoree:CLRRuntimeInfo_GetRuntimeHost Wine Mono is not installed" ) );
    assert( wine_mono_missing_line( "0128:err:mscoree:CLRRuntimeInfo_GetRuntimeHost Wine Mono is not installed" ) );
    assert( !wine_mono_missing_line( "0004:fixme:mscoree:something Wine Mono is not installed" ) );
    assert( !wine_mono_missing_line( "Wine Mono is not installed" ) );
    assert( !wine_mono_missing_line( "0004:err:mscoree:CLRRuntimeInfo_GetRuntimeHost other" ) );
    assert( !wine_mono_missing_line( NULL ) );
    assert( !wine_mono_wanted( dir, "sdmc:/games/DmC/DMC-DevilMayCry.exe" ) );
    wine_mono_note_wanted( dir, "sdmc:/games/DmC/DMC-DevilMayCry.exe" );
    assert( wine_mono_wanted( dir, "sdmc:/games/DmC/DMC-DevilMayCry.exe" ) );
    assert( wine_mono_wanted( dir, "sdmc:/games/dmc/dmc-devilmaycry.exe" ) );
    assert( !wine_mono_wanted( dir, "sdmc:/games/Styx/StyxGame.exe" ) );
    wine_mono_note_wanted( dir, "sdmc:/games/Styx/StyxGame.exe" );
    assert( wine_mono_wanted( dir, "sdmc:/games/Styx/StyxGame.exe" ) );
    assert( !wine_mono_wanted( dir, "sdmc:/games/DmC/DMC-DevilMayCry.exe" ) );
    wine_mono_forget_wanted( dir );
    assert( !wine_mono_wanted( dir, "sdmc:/games/Styx/StyxGame.exe" ) );
    /* Started without it once: each game is remembered, and only that game. */
    assert( !wine_mono_declined( dir, "sdmc:/games/Styx/StyxGame.exe" ) );
    wine_mono_decline( dir, "sdmc:/games/Styx/StyxGame.exe" );
    wine_mono_decline( dir, "sdmc:/games/DmC/DMC-DevilMayCry.exe" );
    wine_mono_decline( dir, "sdmc:/games/Styx/StyxGame.exe" );
    assert( wine_mono_declined( dir, "sdmc:/games/styx/styxgame.exe" ) );
    assert( wine_mono_declined( dir, "sdmc:/games/DmC/DMC-DevilMayCry.exe" ) );
    assert( !wine_mono_declined( dir, "sdmc:/games/Other/Game.exe" ) );
}

static int cancel_after = -1;

static int progress( void *opaque, enum wine_mono_stage stage, unsigned long long current, unsigned long long total )
{
    (void)opaque;
    if (current > total && total) { fprintf( stderr, "progress %llu of %llu\n", current, total ); exit( 1 ); }
    return stage == WINE_MONO_UNPACK && cancel_after >= 0 && !cancel_after--;
}

static int report( const char *dir, enum wine_mono_result result )
{
    char version[32];

    wine_mono_installed_version( dir, version, sizeof(version) );
    printf( "result=%d installed=%d version=%s\n", result, wine_mono_installed( dir ), version );
    return 0;
}

int main( int argc, char **argv )
{
    if (getenv( "WINE_MONO_CANCEL_AFTER" )) cancel_after = atoi( getenv( "WINE_MONO_CANCEL_AFTER" ) );
    if (argc == 3 && !strcmp( argv[1], "unit" ))
    {
        check_paths();
        check_wanted( argv[2] );
        printf( "unit ok\n" );
        return 0;
    }
    if (argc == 5 && !strcmp( argv[1], "archive" ))
    {
        mono_sha256 = argv[4];
        return report( argv[2], wine_mono_install_archive( argv[2], argv[3], progress, NULL ) );
    }
    if (argc == 4 && !strcmp( argv[1], "card" ))
    {
        mono_sha256 = argv[3];
        return report( argv[2], wine_mono_install( argv[2], progress, NULL ) );
    }
    fprintf( stderr, "usage: %s unit DIR | archive DIR FILE SHA | card DIR SHA\n", argv[0] );
    return 2;
}
