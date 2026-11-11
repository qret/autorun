/* Host test of source/games/deus_ex_hr.h, which runtime_dxhr_settings uses
 * to give Deus Ex: Human Revolution display settings that show its whole
 * picture on the Switch (check_dxhr.py builds it and its mutants). */
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../source/games/deus_ex_hr.h"

#define CHECK(x) do { if (!(x)) { fprintf( stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x ); exit( 1 ); } } while (0)

static const struct dxhr_value *find( const struct dxhr_value *values, size_t count, const char *name )
{
    for (size_t i = 0; i < count; i++) if (!strcmp( values[i].name, name )) return &values[i];
    return NULL;
}

#define GRAPHICS(name) find( dxhr_graphics_values, sizeof(dxhr_graphics_values) / sizeof(dxhr_graphics_values[0]), name )
#define GENERAL(name) find( dxhr_general_values, sizeof(dxhr_general_values) / sizeof(dxhr_general_values[0]), name )

static uint32_t graphics_dword( const char *name )
{
    const struct dxhr_value *value = GRAPHICS( name );

    CHECK( value && !value->string );
    return value->dword;
}

static void touch( const char *dir, const char *name )
{
    char path[512];
    FILE *file;

    snprintf( path, sizeof(path), "%s/%s", dir, name );
    CHECK( (file = fopen( path, "w" )) );
    fclose( file );
}

static void test_target(void)
{
    CHECK( dxhr_target( "sdmc:/Games/Deus Ex HR/DXHR.exe" ) );
    CHECK( dxhr_target( "sdmc:/Games/Deus Ex HR/dxhr.EXE" ) );
    CHECK( dxhr_target( "C:\\Games\\DXHR\\DXHR.exe" ) );
    CHECK( dxhr_target( "DXHR.exe" ) );
    CHECK( !dxhr_target( "sdmc:/Games/DXHR DC/DXHRDC.exe" ) );
    CHECK( !dxhr_target( "sdmc:/Games/x/DXHR.exe.bak" ) );
    CHECK( !dxhr_target( "sdmc:/Games/x/oldDXHR.exe" ) );
    CHECK( !dxhr_target( "sdmc:/Games/DXHR.exe/game.exe" ) );
}

static void test_folder(void)
{
    char base[512], game[600], other[600], none[600];

    snprintf( base, sizeof(base), "%s/dxhr-XXXXXX", getenv( "TMPDIR" ) ? getenv( "TMPDIR" ) : "/tmp" );
    CHECK( mkdtemp( base ) );
    snprintf( game, sizeof(game), "%s/game", base );
    snprintf( other, sizeof(other), "%s/other", base );
    snprintf( none, sizeof(none), "%s/none", base );
    CHECK( !mkdir( game, 0755 ) && !mkdir( other, 0755 ) );
    CHECK( !dxhr_folder( game ) );
    touch( game, "DXHR.exe" );
    CHECK( !dxhr_folder( game ) );
    touch( game, "bigfile.000" );
    CHECK( dxhr_folder( game ) );
    /* A Mac's ._ file and the next archive are not the first one. */
    touch( other, "._BIGFILE.000" );
    touch( other, "BIGFILE.001" );
    touch( other, "BIGFILE.0000" );
    CHECK( !dxhr_folder( other ) );
    touch( other, "BIGFILE.000" );
    CHECK( dxhr_folder( other ) );
    CHECK( !dxhr_folder( none ) );
}

static void test_aspect(void)
{
    /* 5:4, 4:3, 16:10, 16:9, 2560x1080, 3440x1440, 32:9 */
    static const uint32_t screens[] = { 12500, 13333, 16000, 17777, 23703, 23888, 35555, 12000, 40000 };
    static const uint32_t none[] = { 0, 1, 5625, 7500, 10000, 11999, 40001, 177777, 0xffffffffu };

    for (size_t i = 0; i < sizeof(screens) / sizeof(screens[0]); i++) CHECK( dxhr_aspect_fits( screens[i] ) );
    for (size_t i = 0; i < sizeof(none) / sizeof(none[0]); i++) CHECK( !dxhr_aspect_fits( none[i] ) );
    CHECK( DXHR_ASPECT_16_9 == 16 * 10000 / 9 );
}

static void test_action(void)
{
    const struct dxhr_value *aspect = GRAPHICS( "AspectRatio" ), *fullscreen = GRAPHICS( "Fullscreen" );
    const struct dxhr_value *adapter = GRAPHICS( "AdapterIdentifier" ), *threads = GENERAL( "ForceJobThreadCount" );

    CHECK( aspect && fullscreen && adapter && threads );
    /* Not there: the user's value. */
    CHECK( dxhr_value_action( aspect, 0, 0, 0 ) == DXHR_WRITE );
    CHECK( dxhr_value_action( fullscreen, 0, 0, 0 ) == DXHR_WRITE );
    CHECK( dxhr_value_action( adapter, 0, 0, 0 ) == DXHR_WRITE );
    CHECK( dxhr_value_action( threads, 0, 0, 0 ) == DXHR_WRITE );
    /* There: the player's, whatever it is... */
    CHECK( dxhr_value_action( fullscreen, 1, DXHR_REG_DWORD, 0 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( fullscreen, 1, DXHR_REG_DWORD, 1 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( fullscreen, 1, 0, 0 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( adapter, 1, DXHR_REG_SZ, 0 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( threads, 1, DXHR_REG_DWORD, 4 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( GRAPHICS( "FullscreenWidth" ), 1, DXHR_REG_DWORD, 5000 ) == DXHR_KEEP );
    /* ...but an AspectRatio of a screen only. */
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_DWORD, 13333 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_DWORD, 17777 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_DWORD, 23703 ) == DXHR_KEEP );
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_DWORD, 0 ) == DXHR_REPAIR );
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_DWORD, 5625 ) == DXHR_REPAIR );
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_DWORD, 0xffffffffu ) == DXHR_REPAIR );
    CHECK( dxhr_value_action( aspect, 1, 0, 17777 ) == DXHR_REPAIR );
    CHECK( dxhr_value_action( aspect, 1, DXHR_REG_SZ, 0 ) == DXHR_REPAIR );
}

static void test_values(void)
{
    static const char *const controls[] = { "Action1", "Jump1", "WeaponFire1", "Version" };
    const struct dxhr_value *all[2] = { dxhr_graphics_values, dxhr_general_values };
    size_t counts[2] = { sizeof(dxhr_graphics_values) / sizeof(dxhr_graphics_values[0]),
                         sizeof(dxhr_general_values) / sizeof(dxhr_general_values[0]) };

    CHECK( counts[0] == 44 && counts[1] == 7 );
    /* The whole picture: 16:9 at 960x540, fullscreen, windowed locked to it. */
    CHECK( graphics_dword( "AspectRatio" ) == DXHR_ASPECT_16_9 );
    CHECK( graphics_dword( "FullscreenWidth" ) == 960 && graphics_dword( "FullscreenHeight" ) == 540 );
    CHECK( graphics_dword( "FullscreenWidth" ) * 10000 / graphics_dword( "FullscreenHeight" ) ==
           graphics_dword( "AspectRatio" ) );
    CHECK( graphics_dword( "LockedWindowWidth" ) == 960 && graphics_dword( "LockedWindowHeight" ) == 540 );
    CHECK( graphics_dword( "Fullscreen" ) == 1 );
    CHECK( graphics_dword( "LockWindowAspect" ) == 1 && graphics_dword( "LockWindowResolution" ) == 1 &&
           graphics_dword( "LockWindowSize" ) == 1 );
    CHECK( graphics_dword( "EnableDirectX11" ) == 0 );
    CHECK( graphics_dword( "FullscreenRefreshRate" ) == 60 );
    CHECK( GRAPHICS( "AdapterIdentifier" )->string &&
           strlen( GRAPHICS( "AdapterIdentifier" )->string ) == 38 );
    CHECK( GENERAL( "ForceJobThreadCount" )->dword == 2 );

    for (size_t t = 0; t < 2; t++)
        for (size_t i = 0; i < counts[t]; i++)
        {
            const char *name = all[t][i].name;

            /* runtime_dxhr_settings copies names into 96 WCHARs, strings into 64. */
            CHECK( strlen( name ) < 96 );
            CHECK( !all[t][i].string || strlen( all[t][i].string ) < 64 );
            CHECK( strncmp( name, "g_", 2 ) );
            for (size_t c = 0; c < sizeof(controls) / sizeof(controls[0]); c++) CHECK( strcasecmp( name, controls[c] ) );
            for (size_t j = 0; j < i; j++) CHECK( strcasecmp( name, all[t][j].name ) );
        }
}

int main(void)
{
    test_target();
    test_folder();
    test_aspect();
    test_action();
    test_values();
    printf( "Deus Ex: Human Revolution settings test passed\n" );
    return 0;
}
