/* Host test for the launcher's settings files (source/launcher_settings.h). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../source/launcher_settings.h"

static void load_text( struct launcher_kv *kv, const char *text )
{
    kv->size = strlen( text );
    memcpy( kv->text, text, kv->size + 1 );
}

static void test_get(void)
{
    struct launcher_kv kv;
    char value[16];

    load_text( &kv, "# comment=1\r\n  Theme = glow \r\ncolumns=6\nbad=6x\nempty=\ntitle=a=b" );
    assert( launcher_kv_get( &kv, "theme", value, sizeof(value) ) && !strcmp( value, "glow" ) );
    assert( launcher_kv_get_int( &kv, "columns", 5 ) == 6 );
    assert( launcher_kv_get_int( &kv, "bad", 5 ) == 5 && launcher_kv_get_int( &kv, "empty", 5 ) == 5 );
    assert( launcher_kv_get_int( &kv, "rows", 2 ) == 2 );
    assert( !launcher_kv_get( &kv, "comment", value, sizeof(value) ) );  /* "# comment" is not the key */
    assert( launcher_kv_get( &kv, "title", value, sizeof(value) ) && !strcmp( value, "a=b" ) );  /* no newline at the end */
    assert( launcher_kv_get( &kv, "title", value, 2 ) && !strcmp( value, "a" ) );
    assert( !launcher_kv_get( &kv, "them", value, sizeof(value) ) && !launcher_kv_get( &kv, "theme2", value, sizeof(value) ) );
}

static void test_set(void)
{
    struct launcher_kv kv;
    char big[1100];

    load_text( &kv, "# keep me\nverbose=1\r\nfuture=x" );
    assert( launcher_kv_set( &kv, "verbose", "0" ) );
    assert( !strcmp( kv.text, "# keep me\nverbose=0\nfuture=x" ) );
    assert( launcher_kv_set( &kv, "profile", "1" ) );
    assert( !strcmp( kv.text, "# keep me\nverbose=0\nfuture=x\nprofile=1\n" ) );
    assert( launcher_kv_set( &kv, "verbose", NULL ) );
    assert( !strcmp( kv.text, "# keep me\nfuture=x\nprofile=1\n" ) );
    assert( launcher_kv_set( &kv, "missing", NULL ) && kv.size == strlen( "# keep me\nfuture=x\nprofile=1\n" ) );
    assert( launcher_kv_set( &kv, "profile", NULL ) && !strcmp( kv.text, "# keep me\nfuture=x\n" ) );
    assert( !launcher_kv_set( &kv, "title", "two\nlines" ) );
    memset( big, 'a', sizeof(big) - 1 );
    big[sizeof(big) - 1] = 0;
    assert( !launcher_kv_set( &kv, "title", big ) );
    assert( !strcmp( kv.text, "# keep me\nfuture=x\n" ) );

    /* The file never grows past its buffer. */
    load_text( &kv, "" );
    {
        char key[128];
        int i = 0;

        do snprintf( key, sizeof(key), "%.90s%d", big, i++ );
        while (launcher_kv_set( &kv, key, "v" ));
        assert( i > 50 && kv.size < LAUNCHER_KV_MAX && strlen( kv.text ) == kv.size );
        assert( launcher_kv_set( &kv, key, NULL ) );  /* removing still works when full */
    }
}

static void test_settings( const char *dir )
{
    struct launcher_settings settings, back;
    struct launcher_kv kv;
    char path[768], other[768], config[512];

    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.sync == LAUNCHER_SYNC_AUTO && !settings.sync_auto_horizon && settings.fex && settings.four_cores &&
            settings.d3d == LAUNCHER_D3D_DXVK );
    load_text( &kv, "four-cores=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.four_cores && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.four_cores );
    settings.four_cores = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "four-cores=" ) );
    load_text( &kv, "four-cores=unknown\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.four_cores );
    /* NVK's command memory is cached unless a game turns it off; on is left
     * out of the file, off is written as 0 and read back. */
    assert( settings.nvk_cached_commands );
    load_text( &kv, "nvk-cached-commands=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.nvk_cached_commands && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.nvk_cached_commands && strstr( kv.text, "nvk-cached-commands=0" ) );
    settings.nvk_cached_commands = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "nvk-cached-commands=" ) );
    load_text( &kv, "nvk-cached-commands=off\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.nvk_cached_commands );
    load_text( &kv, "nvk-cached-commands=maybe\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.nvk_cached_commands );
    /* Thread spreading is on unless a game turns it off; on is left out of
     * the file, off is written as 0 and read back. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.thread_spread && launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "thread-spread" ) );
    load_text( &kv, "thread-spread=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.thread_spread && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.thread_spread && strstr( kv.text, "thread-spread=0" ) );
    settings.thread_spread = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "thread-spread=" ) );
    load_text( &kv, "thread-spread=off\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.thread_spread );
    load_text( &kv, "thread-spread=maybe\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.thread_spread );
    /* Shared cores the same way, on their own key: on unless shared-cores=0,
     * which is kept and leaves thread spreading on. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.shared_cores && launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "shared-cores" ) );
    load_text( &kv, "shared-cores=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.shared_cores && settings.thread_spread && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.shared_cores && strstr( kv.text, "shared-cores=0" ) && !strstr( kv.text, "thread-spread" ) );
    settings.shared_cores = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "shared-cores=" ) );
    load_text( &kv, "shared-cores=off\nthread-spread=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.shared_cores && !settings.thread_spread );
    /* The lock boost the same way: on unless lock-boost=0, which is kept. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.lock_boost && launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "lock-boost" ) );
    load_text( &kv, "lock-boost=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.lock_boost && settings.thread_spread && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.lock_boost && strstr( kv.text, "lock-boost=0" ) && !strstr( kv.text, "thread-spread" ) );
    settings.lock_boost = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "lock-boost=" ) );
    load_text( &kv, "lock-boost=off\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.lock_boost );
    load_text( &kv, "lock-boost=maybe\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.lock_boost );
    /* Targeted wakes the same way: on unless targeted-wakes=0, which is kept. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.targeted_wakes && launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "targeted-wakes" ) );
    load_text( &kv, "targeted-wakes=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.targeted_wakes && settings.lock_boost && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.targeted_wakes && strstr( kv.text, "targeted-wakes=0" ) && !strstr( kv.text, "lock-boost" ) );
    settings.targeted_wakes = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "targeted-wakes=" ) );
    load_text( &kv, "targeted-wakes=off\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.targeted_wakes );
    /* Turning it over saves the game's settings, and leaves FEX's options,
     * which only the FEX options menu writes, as they were: set or not. DmC's
     * a log had FEX_MAXINST=2500 its user says he never chose. */
    load_text( &kv, "FEX_TSOENABLED=0\nfour-cores=0\n" );
    launcher_settings_read( &kv, &settings );
    settings.thread_spread = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    settings.thread_spread = 1;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "FEX_TSOENABLED=0" ) && !strstr( kv.text, "FEX_MAXINST" ) &&
            strstr( kv.text, "four-cores=0" ) && !strstr( kv.text, "thread-spread" ) );
    /* Address space: Auto by default and left out of the file; 32-bit and any
     * are written as upstream wrote them, and read back. */
    assert( settings.address_space == -1 );
    load_text( &kv, "address-space=32-bit\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.address_space == 1 && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( back.address_space == 1 && strstr( kv.text, "address-space=32-bit" ) );
    load_text( &kv, "address-space=any\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.address_space == 0 );
    settings.address_space = -1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "address-space=" ) );
    load_text( &kv, "address-space=bogus\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.address_space == -1 );
    /* Window is no choice any more: Auto takes the window itself, so a game
     * still set to it reads as Auto and loses the key when saved. */
    load_text( &kv, "address-space=window\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.address_space == -1 && launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "address-space=" ) );
    settings.address_space = 2;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.address_space = -1;
    load_text( &kv, "cpu=box64\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.fex );
    assert( launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.fex && back.cpu_chosen );
    /* FEX chosen is written, so a game's profile (games/profiles.h) cannot
     * take it back; no choice is no cpu= at all. */
    settings.fex = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "cpu=fex\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.fex && back.cpu_chosen );
    settings.cpu_chosen = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "cpu=" ) );
    launcher_settings_read( &kv, &back );
    assert( back.fex && !back.cpu_chosen );
    settings.fex = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "cpu=" ) );
    load_text( &kv, "cpu=unknown\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fex && settings.cpu_chosen );
    load_text( &kv, "sync=horizon\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.sync == LAUNCHER_SYNC_HORIZON && launcher_sync_horizon( &settings ) );
    assert( launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( back.sync == LAUNCHER_SYNC_HORIZON );
    settings.sync = LAUNCHER_SYNC_STANDARD;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "sync=standard\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.sync == LAUNCHER_SYNC_STANDARD && !launcher_sync_horizon( &back ) );
    settings.sync = LAUNCHER_SYNC_AUTO;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "sync=" ) );
    settings.sync = 3;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.sync = -1;
    assert( !launcher_settings_write( &kv, &settings ) );
    load_text( &kv, "sync=fsync\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.sync == LAUNCHER_SYNC_AUTO && !launcher_sync_horizon( &settings ) );
    load_text( &kv, "SYNC=Standard\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.sync == LAUNCHER_SYNC_STANDARD );

    /* Auto's mark: the runtime's alone, kept by the launcher, taken only by Auto. */
    load_text( &kv, "verbose=1\nsync-auto=horizon\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.sync == LAUNCHER_SYNC_AUTO && settings.sync_auto_horizon && launcher_sync_horizon( &settings ) );
    settings.verbose = 0;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "sync-auto=horizon" ) );
    settings.sync = LAUNCHER_SYNC_STANDARD;
    assert( !launcher_sync_horizon( &settings ) );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "sync-auto=horizon" ) );
    launcher_settings_read( &kv, &back );
    assert( back.sync == LAUNCHER_SYNC_STANDARD && back.sync_auto_horizon && !launcher_sync_horizon( &back ) );
    load_text( &kv, "sync-auto=standard\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.sync_auto_horizon );
    load_text( &kv, "sync=horizon\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.sync_auto_horizon );
    load_text( &kv, "# kept\nverbose=1\n" );
    assert( launcher_sync_auto_store( &kv, 1 ) && !strcmp( kv.text, "# kept\nverbose=1\nsync-auto=horizon\n" ) );
    launcher_settings_read( &kv, &settings );
    assert( settings.sync_auto_horizon && settings.verbose == 1 );
    assert( launcher_sync_auto_store( &kv, 0 ) && !strcmp( kv.text, "# kept\nverbose=1\nsync-auto=standard\n" ) );
    launcher_settings_read( &kv, &settings );
    assert( !settings.sync_auto_horizon && settings.sync_auto_set );
    load_text( &kv, "verbose=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.sync_auto_horizon && !settings.sync_auto_set );
    /* Standard that reached the limit goes to Horizon, Horizon whose pool was
     * refused a worker back; otherwise each stays. */
    assert( !launcher_sync_auto_next( 0, 0, 0 ) && !launcher_sync_auto_next( 0, 0, 5 ) );
    assert( launcher_sync_auto_next( 0, 1, 0 ) && launcher_sync_auto_next( 0, 40, 3 ) );
    assert( launcher_sync_auto_next( 1, 0, 0 ) && launcher_sync_auto_next( 1, 40, 0 ) );
    assert( !launcher_sync_auto_next( 1, 0, 1 ) && !launcher_sync_auto_next( 1, 40, 2 ) );

    assert( launcher_settings_path( "sdmc:/switch/wine/drive_c/nfsu2/SPEED2.EXE", path, sizeof(path) ) );
    assert( !strcmp( path, "sdmc:/switch/wine/drive_c/nfsu2/SPEED2.wine-nx.txt" ) );
    assert( !launcher_settings_path( "sdmc:/readme.txt", path, sizeof(path) ) );
    assert( !launcher_settings_path( "sdmc:/a.exe", path, 19 ) && launcher_settings_path( "sdmc:/a.exe", path, 20 ) );

    load_text( &kv, "verbose=on\nprofile=off\nwindows=framebuffer\nd3d9=DXVK\nhidden=yes\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.verbose == 1 && settings.profile == 0 && settings.framebuffer == 1 &&
            settings.d3d == LAUNCHER_D3D_DXVK_VKD3D );
    assert( settings.hidden == 0 && !settings.title[0] );  /* only 1 or on hides */

    load_text( &kv, "d3d=wine\nd3d9=dxvk\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_WINE );
    load_text( &kv, "d3d=DXVK\ndxvk-version=2.7.1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && settings.dxvk_source == DXVK_SOURCE_OFFICIAL &&
            !strcmp( settings.dxvk_version, "2.7.1" ) );
    load_text( &kv, "d3d=dxvk\ndxvk-source=gplasync\ndxvk-version=3.1.1-1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dxvk_source == DXVK_SOURCE_GPLASYNC && !strcmp( settings.dxvk_version, "3.1.1-1" ) );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "dxvk-source=gplasync\n" ) );
    load_text( &kv, "dxvk-source=sarek\ndxvk-version=1.13.0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK && settings.dxvk_source == DXVK_SOURCE_SAREK &&
            !strcmp( settings.dxvk_version, "1.13.0" ) );
    load_text( &kv, "d3d=dxvk+vkd3d\ndxvk-source=sarek\ndxvk-version=1.13.0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && settings.dxvk_source == DXVK_SOURCE_OFFICIAL &&
            !settings.dxvk_version[0] );
    load_text( &kv, "d3d=DXVK\ndxvk-version=../../bad\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && !settings.dxvk_version[0] );
    assert( launcher_dxvk_version_valid( "3.1.1" ) && launcher_dxvk_version_valid( "2.0-rc1" ) );
    assert( !launcher_dxvk_version_valid( "" ) && !launcher_dxvk_version_valid( "../3.1" ) &&
            !launcher_dxvk_version_valid( "3.1/other" ) );
    assert( launcher_dxvk_version_selectable( "1.0" ) && launcher_dxvk_version_selectable( "3.1.1" ) );
    assert( !launcher_dxvk_version_selectable( "0.96" ) && !launcher_dxvk_version_selectable( "bad" ) );
    assert( !launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_OFFICIAL, "2.0" ) &&
            launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_OFFICIAL, "2.1" ) &&
            launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_GPLASYNC, "3.0-1" ) &&
            !launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_SAREK, "3.0" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x014c, DXVK_SOURCE_OFFICIAL ), "dxvk" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x8664, DXVK_SOURCE_OFFICIAL ), "dxvk64" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x014c, DXVK_SOURCE_SAREK ), "dxvk-sarek" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x8664, DXVK_SOURCE_GPLASYNC ), "dxvk-gplasync64" ) );
    assert( !launcher_dxvk_directory( 0xaa64, DXVK_SOURCE_OFFICIAL ) &&
            !launcher_dxvk_directory( 0, DXVK_SOURCE_OFFICIAL ) );
    assert( LAUNCHER_HUD_COUNT == 4 );
    assert( !strcmp( launcher_hud_values[2], "api,fps,frametimes" ) );
    assert( !strcmp( launcher_hud_values[3],
                     "version,api,devinfo,fps,memory,frametimes,compiler" ) );
    load_text( &kv, "dxvk-hud=api,fps,frametimes\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dxvk_hud == 2 );
    load_text( &kv, "dxvk-hud=version,api,devinfo,fps,memory,frametimes,compiler\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dxvk_hud == 3 );
    settings.dxvk_hud = LAUNCHER_HUD_COUNT;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.dxvk_hud = 0;
    assert( LAUNCHER_FRAME_LIMIT_COUNT == 8 );
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) );
    /* A game's own dxvk.conf follows, so its lines win; one without a final
     * newline gets one, and one that does not fit is refused whole. */
    {
        char with_game[256];
        static const char game[] = "d3d9.maxAvailableMemory = 512";

        assert( launcher_dxvk_config( &settings, with_game, sizeof(with_game) ) );
        assert( launcher_dxvk_config_add( with_game, sizeof(with_game), game, sizeof(game) - 1 ) );
        assert( strstr( with_game, "d3d9.presentInterval" ) < strstr( with_game, "d3d9.maxAvailableMemory = 512\n" ) );
        assert( with_game[strlen( with_game ) - 1] == '\n' );
        assert( launcher_dxvk_config_add( with_game, sizeof(with_game), "", 0 ) );
        assert( !launcher_dxvk_config_add( with_game, strlen( with_game ) + 8, game, sizeof(game) - 1 ) );
    }
    assert( strstr( config, "dxgi.syncInterval = 1" ) );
    assert( !strstr( config, "dxvk.enableDescriptorBuffer" ) );
    settings.dxvk_hud = 1;
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) );
    assert( strstr( config, "dxvk.enableDescriptorBuffer = False" ) );
    settings.dxvk_hud = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "frame-limit=" ) );
    assert( launcher_dxvk_version_directory( 0x8664, DXVK_SOURCE_OFFICIAL, "2.7.1", path, sizeof(path) ) &&
            !strcmp( path, "dxvk64\\versions\\2.7.1" ) );
    assert( launcher_dxvk_version_directory( 0x014c, DXVK_SOURCE_OFFICIAL, "", path, sizeof(path) ) &&
            !strcmp( path, "dxvk" ) );
    assert( launcher_dxvk_version_directory( 0x8664, DXVK_SOURCE_GPLASYNC, "3.1.1-1", path, sizeof(path) ) &&
            !strcmp( path, "dxvk-gplasync64\\versions\\3.1.1-1" ) );
    assert( !launcher_dxvk_version_directory( 0x8664, DXVK_SOURCE_OFFICIAL, "../bad", path, sizeof(path) ) );

    load_text( &kv, "upscaling=fsr\nupscaling-sharpness=80%\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.upscaling == 1 && settings.upscaling_sharpness == 4 );

    load_text( &kv, "upscaling=integer\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.upscaling == 2 && settings.upscaling_sharpness == 2 );

    settings.upscaling = 1;
    settings.upscaling_sharpness = 3;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "upscaling=fsr" ) && strstr( kv.text, "upscaling-sharpness=60%" ) );

    settings.upscaling = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "upscaling=" ) && !strstr( kv.text, "upscaling-sharpness=" ) );

    /* The fork's modules: on unless fork-dlls=0, which is kept when written back. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fork_dlls == 1 );
    load_text( &kv, "fork-dlls=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fork_dlls == 0 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "fork-dlls=0" ) );
    settings.fork_dlls = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "fork-dlls" ) );

    /* The fork's 64-bit kernelbase.dll alone: on unless fork-kernelbase64=0, kept when written back. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fork_kernelbase64 == 1 );
    load_text( &kv, "fork-kernelbase64=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fork_kernelbase64 == 0 && settings.fork_dlls == 1 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "fork-kernelbase64=0" ) );
    settings.fork_kernelbase64 = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "fork-kernelbase64" ) );

    /* File pages: on unless file-pages=0, which is kept when written back. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.file_pages == 1 );
    load_text( &kv, "file-pages=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.file_pages == 0 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "file-pages=0" ) );
    settings.file_pages = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "file-pages" ) );

    /* Compressed memory the same way: on unless compress-memory=0, which is kept. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.compress_memory == 1 );
    load_text( &kv, "compress-memory=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.compress_memory == 0 && settings.file_pages == 1 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "compress-memory=0" ) );
    assert( !strstr( kv.text, "file-pages" ) );
    settings.compress_memory = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "compress-memory" ) );

    /* The registry's filling-in: on unless registry-fill=0, which is kept. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.registry_fill == 1 );
    load_text( &kv, "registry-fill=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.registry_fill == 0 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "registry-fill=0" ) );
    settings.registry_fill = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "registry-fill" ) );

    /* Hidden boxes with one button answered: on unless dialog-ok=0, which is kept. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dialog_ok == 1 );
    load_text( &kv, "dialog-ok=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dialog_ok == 0 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "dialog-ok=0" ) );
    settings.dialog_ok = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "dialog-ok" ) );

    /* The game's own settings file set: on unless game-config=0, which is kept. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.game_config == 1 );
    load_text( &kv, "game-config=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.game_config == 0 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "game-config=0" ) );
    settings.game_config = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "game-config" ) );

    snprintf( path, sizeof(path), "%s/game.wine-nx.txt", dir );
    load_text( &kv, "# written by hand\n" );
    memset( &settings, 0, sizeof(settings) );
    settings.fex = settings.four_cores = settings.fork_dlls = settings.registry_fill = settings.dialog_ok = 1;
    settings.fork_kernelbase64 = 1;
    settings.game_config = 1;
    settings.thread_spread = settings.lock_boost = settings.targeted_wakes = settings.file_pages = 1;
    settings.shared_cores = 1;
    settings.compress_memory = 1;
    settings.address_space = -1;
    settings.vsync = settings.lsfg_performance = settings.lsfg_flow = 1;
    settings.nvk_cached_commands = 1;
    strcpy( settings.title, "Need for Speed" );
    settings.hidden = 1;
    settings.log = -1;
    settings.verbose = -1;
    settings.profile = 1;
    settings.framebuffer = 0;
    settings.d3d = LAUNCHER_D3D_DXVK;
    strcpy( settings.dxvk_version, "2.7.1" );
    assert( launcher_settings_write( &kv, &settings ) && launcher_kv_save( &kv, path ) );
    assert( launcher_kv_load( &kv, path ) );
    assert( !strcmp( kv.text, "# written by hand\ntitle=Need for Speed\nhidden=1\nprofile=1\nwindows=compositor\ndxvk-version=2.7.1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( !strcmp( back.title, settings.title ) && back.hidden == 1 && back.verbose == -1 && back.profile == 1 );
    assert( back.log == -1 );
    /* The log on the card: global unless the game says, and what it says kept. */
    settings.log = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "log=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.log == 1 );
    settings.log = 0;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "log=0\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.log == 0 );
    settings.log = -1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "\nlog=" ) );
    assert( back.framebuffer == 0 && back.d3d == LAUNCHER_D3D_DXVK && !strcmp( back.dxvk_version, "2.7.1" ) );

    /* Back to the global settings: only the comment stays; without it the file goes. */
    memset( &settings, 0, sizeof(settings) );
    settings.fex = settings.four_cores = settings.fork_dlls = settings.registry_fill = settings.dialog_ok = 1;
    settings.fork_kernelbase64 = 1;
    settings.game_config = 1;
    settings.thread_spread = settings.lock_boost = settings.targeted_wakes = settings.file_pages = 1;
    settings.shared_cores = 1;
    settings.compress_memory = 1;
    settings.address_space = -1;
    settings.d3d = LAUNCHER_D3D_DXVK;
    settings.log = settings.verbose = settings.profile = settings.framebuffer = -1;
    settings.vsync = settings.lsfg_performance = settings.lsfg_flow = 1;
    settings.nvk_cached_commands = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strcmp( kv.text, "# written by hand\n" ) );
    assert( launcher_kv_save( &kv, path ) && !access( path, F_OK ) );
    load_text( &kv, "" );
    assert( launcher_kv_save( &kv, path ) && access( path, F_OK ) );
    assert( launcher_kv_save( &kv, path ) );  /* already gone */
    snprintf( path, sizeof(path), "%s/game.wine-nx.txt.new", dir );
    assert( access( path, F_OK ) );

    snprintf( path, sizeof(path), "%s/missing.txt", dir );
    assert( launcher_kv_load( &kv, path ) && kv.size == 0 );

    assert( launcher_settings_on_usb( "ums0:/Games/Test/Game.EXE" ) );
    assert( !launcher_settings_on_usb( "sdmc:/switch/wine/drive_c/Game.EXE" ) );
    assert( launcher_program_settings_path( dir, "ums0:/Games/Test/Game.EXE", path, sizeof(path) ) );
    assert( launcher_program_settings_path( dir, "UMS0:\\games\\test\\game.exe", other, sizeof(other) ) );
    assert( !strcmp( path, other ) );
    assert( strstr( path, "/program-settings/" ) );
    assert( launcher_program_settings_path( dir, "sdmc:/Games/Test/Game.EXE", path, sizeof(path) ) );
    assert( !strcmp( path, "sdmc:/Games/Test/Game.wine-nx.txt" ) );
}

int main(void)
{
    char dir[] = "/tmp/launcher-settings.XXXXXX", command[64];

    assert( mkdtemp( dir ) );
    test_get();
    test_set();
    test_settings( dir );
    snprintf( command, sizeof(command), "rm -rf '%s'", dir );
    system( command );
    printf( "launcher_settings: all tests passed\n" );
    return 0;
}
