/* Host test of source/games/mewgenics.h, which runtime_mewgenics_settings
 * uses to set smaller textures and caches in Mewgenics' settings.txt before
 * the game starts, each key once (check_mewgenics.py builds it and its
 * mutants). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../source/games/mewgenics.h"

#define CHECK(x) do { if (!(x)) { fprintf( stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x ); exit( 1 ); } } while (0)
#define COUNT GLAIEL_VALUE_COUNT

/* The start and the end of a settings.txt the game wrote on a PC with its
 * defaults, CRLF, keys sorted. */
static const char sample[] =
    "MasterVolume 80\r\n"
    "MeowVolume 100\r\n"
    "antialias 4\r\n"
    "autoselect_basic_actions false\r\n"
    "current_language en\r\n"
    "curve_resolution 5\r\n"
    "render_scale 1\r\n"
    "screen_mode borderless\r\n"
    "soundeffect_cache_size_mb 200\r\n"
    "texture_atlas_size 4096\r\n"
    "texture_compression true\r\n"
    "texture_scale_big 1\r\n"
    "texture_scale_small 1\r\n"
    "ui_statusbar_scale 1\r\n"
    "window__width -1\r\n"
    "zcontrolbinding_cancel_0_buttonid 4\r\n"
    "zcontrolbinding_hspell1_numbindings 1\r\n";
static const char sample_set[] =
    "MasterVolume 80\r\n"
    "MeowVolume 100\r\n"
    "antialias 0\r\n"
    "autoselect_basic_actions false\r\n"
    "current_language en\r\n"
    "curve_resolution 2\r\n"
    "render_scale 1\r\n"
    "screen_mode borderless\r\n"
    "soundeffect_cache_size_mb 64\r\n"
    "texture_atlas_size 2048\r\n"
    "texture_compression true\r\n"
    "texture_scale_big 0.5\r\n"
    "texture_scale_small 0.5\r\n"
    "ui_statusbar_scale 1\r\n"
    "window__width -1\r\n"
    "zcontrolbinding_cancel_0_buttonid 4\r\n"
    "zcontrolbinding_hspell1_numbindings 1\r\n"
    "supress_errors true\r\n";
/* A new settings.txt, and autorun-defaults.txt with every key, in the table's order. */
static const char all_crlf[] =
    "antialias 0\r\n"
    "curve_resolution 2\r\n"
    "soundeffect_cache_size_mb 64\r\n"
    "supress_errors true\r\n"
    "texture_atlas_size 2048\r\n"
    "texture_scale_big 0.5\r\n"
    "texture_scale_small 0.5\r\n";

static char out[GLAIEL_LIMIT + 1];
static int none[COUNT], set[COUNT];

static int edit( const char *text, int create, const int *done, size_t limit )
{
    size_t size;
    int changed = glaiel_settings_edit( text, strlen( text ), create, done, set, out, &size, limit );

    if (changed >= 0) out[size] = 0;
    return changed;
}

static int set_count(void)
{
    int n = 0;

    for (size_t i = 0; i < COUNT; i++) n += set[i];
    return n;
}

static size_t index_of( const char *key )
{
    for (size_t i = 0; i < COUNT; i++) if (!strcmp( glaiel_values[i].key, key )) return i;
    CHECK( 0 );
    return 0;
}

static int starts( const char *text, const char *start )
{
    return !strncmp( text, start, strlen( start ) );
}

static void test_values(void)
{
    static const char *const wanted[][2] = {
        { "antialias", "0" }, { "curve_resolution", "2" }, { "soundeffect_cache_size_mb", "64" },
        { "supress_errors", "true" }, { "texture_atlas_size", "2048" }, { "texture_scale_big", "0.5" }, { "texture_scale_small", "0.5" },
    };

    CHECK( COUNT == sizeof(wanted) / sizeof(wanted[0]) );
    for (size_t i = 0; i < COUNT; i++)
        CHECK( !strcmp( glaiel_values[i].key, wanted[i][0] ) && !strcmp( glaiel_values[i].value, wanted[i][1] ) );
}

static void test_target(void)
{
    const struct glaiel_game *game = glaiel_target( "sdmc:/Games/Mewgenics/Mewgenics.exe" );

    CHECK( game && !strcmp( game->folder, "Mewgenics" ) && !strcmp( game->data, "resources.gpak" ) );
    CHECK( !strcmp( game->steam_id, "76561197960271872" ) );
    CHECK( glaiel_target( "sdmc:/Games/Mewgenics/mewgenics.EXE" ) == game );
    CHECK( glaiel_target( "C:\\Games\\Mewgenics\\Mewgenics.exe" ) == game );
    CHECK( !glaiel_target( "sdmc:/Games/Mewgenics/Mewgenics.exe.bak" ) );
    CHECK( !glaiel_target( "sdmc:/Games/Mewgenics/MewgenicsLauncher.exe" ) );
    CHECK( !glaiel_target( "sdmc:/Games/Mewgenics.exe/game.exe" ) );
}

static void make_dir( const char *path )
{
    CHECK( !mkdir( path, 0777 ) || errno == EEXIST );
}

static void write_file( const char *path, const char *text, size_t size )
{
    FILE *file = fopen( path, "wb" );

    CHECK( file );
    CHECK( fwrite( text, 1, size, file ) == size );
    CHECK( !fclose( file ) );
}

static void write_text( const char *path, const char *text )
{
    write_file( path, text, strlen( text ) );
}

static size_t read_file( const char *path, char *text, size_t size )
{
    FILE *file = fopen( path, "rb" );
    size_t got;

    CHECK( file );
    got = fread( text, 1, size - 1, file );
    text[got] = 0;
    fclose( file );
    return got;
}

static int exists( const char *path )
{
    return !access( path, F_OK );
}

static void test_folder( const char *base )
{
    const struct glaiel_game *game = &glaiel_games[0];
    char dir[600], other[600], path[700];

    snprintf( dir, sizeof(dir), "%s/game", base );
    snprintf( other, sizeof(other), "%s/other", base );
    make_dir( dir );
    make_dir( other );
    snprintf( path, sizeof(path), "%s/Resources.GPAK", dir );
    write_file( path, "", 0 );
    snprintf( path, sizeof(path), "%s/resources.gpak.part", other );
    write_file( path, "", 0 );
    CHECK( glaiel_folder( dir, game ) );
    CHECK( !glaiel_folder( other, game ) );
    CHECK( !glaiel_folder( "/nonexistent-mewgenics", game ) );
}

static void test_edit(void)
{
    int done[COUNT] = { 0 };

    /* The six values set in place, every other line and every CRLF kept;
     * supress_errors, which the game's file has not, added at the end. */
    CHECK( edit( sample, 0, none, GLAIEL_LIMIT ) == 7 && set_count() == 7 );
    CHECK( !strcmp( out, sample_set ) );
    /* Already as wanted: no line changes, yet each key counts as set. */
    CHECK( edit( sample_set, 0, none, GLAIEL_LIMIT ) == 0 && set_count() == 7 );
    CHECK( !strcmp( out, sample_set ) );
    /* A key set before stays as the player left it, factory value or not. */
    done[index_of( "texture_scale_big" )] = done[index_of( "antialias" )] = 1;
    CHECK( edit( sample, 0, done, GLAIEL_LIMIT ) == 5 && set_count() == 5 );
    CHECK( !set[index_of( "texture_scale_big" )] && !set[index_of( "antialias" )] );
    CHECK( strstr( out, "\r\ntexture_scale_big 1\r\n" ) && strstr( out, "\r\nantialias 4\r\n" ) );
    CHECK( strstr( out, "\r\ntexture_scale_small 0.5\r\n" ) && strstr( out, "\r\ncurve_resolution 2\r\n" ) );
    /* A file without some keys: only those it has, and the one to add. */
    CHECK( edit( "vsync true\r\ntexture_scale_big 1\r\nMasterVolume 80\r\n", 0, none, GLAIEL_LIMIT ) == 2 );
    CHECK( set_count() == 2 && set[index_of( "texture_scale_big" )] && set[index_of( "supress_errors" )] );
    CHECK( !strcmp( out, "vsync true\r\ntexture_scale_big 0.5\r\nMasterVolume 80\r\nsupress_errors true\r\n" ) );
    CHECK( edit( "", 0, none, GLAIEL_LIMIT ) == 1 && set_count() == 1 && !strcmp( out, "supress_errors true\r\n" ) );
    done[index_of( "supress_errors" )] = 1;
    CHECK( edit( "", 0, done, GLAIEL_LIMIT ) == 0 && set_count() == 0 && !*out );
    done[index_of( "supress_errors" )] = 0;
    /* A file being made: a CRLF line for each key not set before. */
    CHECK( edit( "", 1, none, GLAIEL_LIMIT ) == 7 && set_count() == 7 );
    CHECK( !strcmp( out, all_crlf ) );
    CHECK( edit( "", 1, done, GLAIEL_LIMIT ) == 5 && set_count() == 5 );
    CHECK( !strstr( out, "antialias" ) && !strstr( out, "texture_scale_big" ) && strstr( out, "texture_scale_small" ) );
    /* LF lines keep LF; a last line with no ending gets one before the key added. */
    CHECK( edit( "vsync true\nantialias 4\ntexture_scale_small 1", 0, none, GLAIEL_LIMIT ) == 3 );
    CHECK( !strcmp( out, "vsync true\nantialias 0\ntexture_scale_small 0.5\r\nsupress_errors true\r\n" ) );
    /* Keys that only begin like ours, or end like them, are not ours. */
    CHECK( edit( "antialias_mode 4\r\nxantialias 4\r\ntexture_scale_big2 1\r\ntexture_scale 1\r\n", 0, none,
                 GLAIEL_LIMIT ) == 1 && set_count() == 1 );
    CHECK( !strcmp( out, "antialias_mode 4\r\nxantialias 4\r\ntexture_scale_big2 1\r\ntexture_scale 1\r\n"
                         "supress_errors true\r\n" ) );
    /* Spaces before the key, another value after it, a key twice, a key alone: each set. */
    CHECK( edit( " antialias 4\r\nantialias\t4 extra\r\nantialias 0\r\ntexture_atlas_size\r\n", 0, none,
                 GLAIEL_LIMIT ) == 4 );
    CHECK( !strcmp( out, "antialias 0\r\nantialias 0\r\nantialias 0\r\ntexture_atlas_size 2048\r\n"
                         "supress_errors true\r\n" ) );
    /* No room: refused, not cut short. */
    CHECK( edit( sample, 0, none, strlen( sample ) ) == -1 );
    CHECK( edit( "", 1, none, strlen( all_crlf ) - 1 ) == -1 );
    CHECK( edit( "", 1, none, strlen( all_crlf ) ) == 7 );
}

static void test_player_folder( const char *base )
{
    char folder[600], path[800], defaults[800], text[GLAIEL_LIMIT + 2], big[GLAIEL_LIMIT + 16];
    struct glaiel_result result;

    snprintf( folder, sizeof(folder), "%s/player", base );
    make_dir( folder );
    snprintf( path, sizeof(path), "%s/settings.txt", folder );
    snprintf( defaults, sizeof(defaults), "%s/autorun-defaults.txt", folder );

    /* First start: every key set and named in autorun-defaults.txt. */
    write_text( path, sample );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 7 && result.changed == 7 && result.kept == 0 && !result.made );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, sample_set ) );
    read_file( defaults, text, sizeof(text) );
    CHECK( !strcmp( text, all_crlf ) );
    snprintf( text, sizeof(text), "%s.autorun-new", path );
    CHECK( !exists( text ) );
    snprintf( text, sizeof(text), "%s.autorun-old", path );
    CHECK( !exists( text ) );

    /* The player puts two back, one to the factory value: left as they are. */
    write_text( path, "MasterVolume 80\r\nantialias 4\r\ncurve_resolution 2\r\nsoundeffect_cache_size_mb 64\r\n"
                      "texture_atlas_size 2048\r\ntexture_scale_big 0.75\r\ntexture_scale_small 0.5\r\n" );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 0 && result.changed == 0 && result.kept == 7 && !strstr( text, "supress" ) );
    read_file( path, text, sizeof(text) );
    CHECK( strstr( text, "\r\nantialias 4\r\n" ) && strstr( text, "\r\ntexture_scale_big 0.75\r\n" ) );
    read_file( defaults, text, sizeof(text) );
    CHECK( !strcmp( text, all_crlf ) );

    /* autorun-defaults.txt from before a key was added to the table, its
     * last line without an ending: only the new keys are set. */
    write_text( path, sample );
    write_text( defaults, "antialias 0\r\nsoundeffect_cache_size_mb 64\r\ntexture_atlas_size 2048\r\n"
                          "texture_scale_big 0.5\r\ntexture_scale_small 0.5" );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 2 && result.changed == 2 && result.kept == 5 );
    read_file( path, text, sizeof(text) );
    CHECK( strstr( text, "\r\ncurve_resolution 2\r\n" ) && strstr( text, "\r\nantialias 4\r\n" ) &&
           strstr( text, "\r\ntexture_scale_big 1\r\n" ) );
    read_file( defaults, text, sizeof(text) );
    CHECK( !strcmp( text, "antialias 0\r\nsoundeffect_cache_size_mb 64\r\ntexture_atlas_size 2048\r\n"
                          "texture_scale_big 0.5\r\ntexture_scale_small 0.5\r\ncurve_resolution 2\r\n"
                          "supress_errors true\r\n" ) );

    /* A key the file does not have yet waits for the game to write it; the one to add does not. */
    write_text( defaults, "" );
    write_text( path, "MasterVolume 80\r\nantialias 4\r\n" );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 2 );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, "MasterVolume 80\r\nantialias 0\r\nsupress_errors true\r\n" ) );
    read_file( defaults, text, sizeof(text) );
    CHECK( !strcmp( text, "antialias 0\r\nsupress_errors true\r\n" ) );
    write_text( path, sample );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 5 && result.kept == 2 );
    read_file( path, text, sizeof(text) );
    CHECK( strstr( text, "\r\nantialias 4\r\n" ) && strstr( text, "\r\ntexture_atlas_size 2048\r\n" ) );

    /* No settings.txt: made with the keys not set before; none left, none made. */
    CHECK( !rename( path, defaults ) );
    write_text( defaults, "texture_scale_big 0.5\r\n" );
    snprintf( text, sizeof(text), "%s/settings.txt", folder );
    CHECK( !exists( text ) );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 6 && result.made == 1 && result.kept == 1 );
    read_file( path, text, sizeof(text) );
    CHECK( !strstr( text, "texture_scale_big" ) && starts( text, "antialias 0\r\n" ) );
    CHECK( !rename( path, defaults ) );
    write_text( defaults, all_crlf );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 0 && !result.made && !exists( path ) );

    /* Stopped between the two renames last time: the old file taken back. */
    write_text( defaults, "" );
    snprintf( text, sizeof(text), "%s.autorun-old", path );
    write_text( text, sample );
    memset( &result, 0, sizeof(result) );
    CHECK( glaiel_settings_folder( folder, &result ) );
    CHECK( result.set == 7 && !result.made && !exists( text ) );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, sample_set ) );

    /* Larger than the game's file can be, or with a zero byte: not touched,
     * nothing named as set. */
    write_text( defaults, "" );
    memset( big, 'a', sizeof(big) );
    write_file( path, big, sizeof(big) );
    memset( &result, 0, sizeof(result) );
    CHECK( !glaiel_settings_folder( folder, &result ) );
    CHECK( read_file( path, text, sizeof(text) ) == GLAIEL_LIMIT + 1 );
    write_file( path, "antialias 4\r\n\0\r\n", 16 );
    memset( &result, 0, sizeof(result) );
    CHECK( !glaiel_settings_folder( folder, &result ) );
    CHECK( read_file( path, text, sizeof(text) ) == 16 && !strcmp( text, "antialias 4\r\n" ) );
    CHECK( read_file( defaults, text, sizeof(text) ) == 0 );
}

static void test_players( const char *base )
{
    const struct glaiel_game *game = &glaiel_games[0];
    char appdata[600], dir[600], folder[700], path[800], text[GLAIEL_LIMIT + 2];
    struct glaiel_result result;

    /* Two players' folders, one without its file yet; others left alone. */
    snprintf( appdata, sizeof(appdata), "%s/players", base );
    snprintf( dir, sizeof(dir), "%s/game", base );
    snprintf( folder, sizeof(folder), "%s/Glaiel Games/Mewgenics/76561198000000001", appdata );
    CHECK( glaiel_make_dirs( folder ) );
    snprintf( path, sizeof(path), "%s/settings.txt", folder );
    write_text( path, sample );
    snprintf( folder, sizeof(folder), "%s/Glaiel Games/Mewgenics/76561198000000002", appdata );
    make_dir( folder );
    snprintf( folder, sizeof(folder), "%s/Glaiel Games/Mewgenics/logs", appdata );
    make_dir( folder );
    snprintf( path, sizeof(path), "%s/settings.txt", folder );
    write_text( path, sample );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/12345", appdata );
    write_text( path, "" );
    glaiel_settings( appdata, game, dir, &result );
    CHECK( result.files == 2 && result.set == 14 && result.made == 1 && !result.failed );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/76561198000000001/settings.txt", appdata );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, sample_set ) );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/76561198000000002/settings.txt", appdata );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, all_crlf ) );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/logs/settings.txt", appdata );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, sample ) );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/logs/autorun-defaults.txt", appdata );
    CHECK( !exists( path ) );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/76561197960271872", appdata );
    CHECK( !exists( path ) );
    glaiel_settings( appdata, game, dir, &result );
    CHECK( result.files == 2 && result.set == 0 && result.kept == 14 && !result.failed && !result.made );

    /* No player yet, steam_emu.ini with its AccountId commented out: this
     * copy's folder on a PC, made. */
    snprintf( appdata, sizeof(appdata), "%s/first", base );
    snprintf( path, sizeof(path), "%s/steam_emu.ini", dir );
    write_text( path, "[Settings]\r\nAppId=686060\r\n#AccountId=0\r\n;AccountId=7\r\n" );
    glaiel_settings( appdata, game, dir, &result );
    CHECK( result.files == 1 && result.set == 7 && result.made && !result.failed );
    CHECK( !strcmp( result.last, "76561197960271872" ) );
    snprintf( path, sizeof(path), "%s/Glaiel Games/Mewgenics/76561197960271872/settings.txt", appdata );
    read_file( path, text, sizeof(text) );
    CHECK( !strcmp( text, all_crlf ) );
    /* Started again: that folder is now the player's, nothing to set. */
    glaiel_settings( appdata, game, dir, &result );
    CHECK( result.files == 1 && result.set == 0 && result.kept == 7 && !result.made );

    /* An AccountId that is set gives the folder; one that is not a number does not. */
    snprintf( appdata, sizeof(appdata), "%s/account", base );
    snprintf( path, sizeof(path), "%s/steam_emu.ini", dir );
    write_text( path, "[Settings]\r\n  AccountId = 12345\r\n" );
    glaiel_settings( appdata, game, dir, &result );
    CHECK( result.made && !strcmp( result.last, "76561197960278073" ) );
    snprintf( appdata, sizeof(appdata), "%s/account-bad", base );
    write_text( path, "AccountId=12x\r\n" );
    glaiel_settings( appdata, game, dir, &result );
    CHECK( result.made && !strcmp( result.last, "76561197960271872" ) );
}

int main(void)
{
    char base[512];

    snprintf( base, sizeof(base), "%s/mewgenics-XXXXXX", getenv( "TMPDIR" ) ? getenv( "TMPDIR" ) : "/tmp" );
    CHECK( mkdtemp( base ) );
    test_values();
    test_target();
    test_folder( base );
    test_edit();
    test_player_folder( base );
    test_players( base );
    printf( "Mewgenics settings.txt: each key set once, the player's later choices, other lines and endings kept\n" );
    return 0;
}
