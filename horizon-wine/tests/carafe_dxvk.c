/* Host test of source/carafe_dxvk.h: the switch of our DXVK with Carafe's
 * patches, what a run does with a profile, the setting, the file beside the
 * game, game-fix, the renderer and the card; which versions are that build;
 * and the variants of our builds in launcher_settings.h, whose release is the
 * one they were built from and which never stand in for another. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../source/launcher_settings.h"
#include "../source/carafe_dxvk.h"

int main( void )
{
    char release[32];

    /* The setting: 1 or on takes it, 0 or off leaves it out, else the profile decides. */
    assert( carafe_dxvk_setting( "1" ) == CARAFE_DXVK_SETTING_ON );
    assert( carafe_dxvk_setting( "ON" ) == CARAFE_DXVK_SETTING_ON );
    assert( carafe_dxvk_setting( "0" ) == CARAFE_DXVK_SETTING_OFF );
    assert( carafe_dxvk_setting( "Off" ) == CARAFE_DXVK_SETTING_OFF );
    assert( carafe_dxvk_setting( NULL ) == CARAFE_DXVK_SETTING_PROFILE );
    assert( carafe_dxvk_setting( "" ) == CARAFE_DXVK_SETTING_PROFILE );
    assert( carafe_dxvk_setting( "2" ) == CARAFE_DXVK_SETTING_PROFILE );
    puts( "carafe-dxvk: 1/on takes it, 0/off leaves it out, anything else leaves it to the profile" );

    /* profile_asks, setting, off_file, game_fix, vkd3d, installed */
    /* DmC's profile, nothing set: taken, the default of the test builds. */
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_PROFILE, 0, 1, 0, 1 ) == CARAFE_DXVK_PROFILE );
    /* The switch turns it off, the setting or the file; the file wins over a 1. */
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_OFF, 0, 1, 0, 1 ) == CARAFE_DXVK_OFF );
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_PROFILE, 1, 1, 0, 1 ) == CARAFE_DXVK_OFF );
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_ON, 1, 1, 0, 1 ) == CARAFE_DXVK_OFF );
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_ON, 1, 1, 0, 1 ) == CARAFE_DXVK_OFF );
    /* Off where nothing asks is nothing to say. */
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_OFF, 0, 1, 0, 1 ) == CARAFE_DXVK_NONE );
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_PROFILE, 1, 1, 0, 1 ) == CARAFE_DXVK_NONE );
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_PROFILE, 0, 1, 0, 1 ) == CARAFE_DXVK_NONE );
    /* carafe-dxvk=1 for any game. */
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_ON, 0, 1, 0, 1 ) == CARAFE_DXVK_ASKED );
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_ON, 0, 1, 0, 1 ) == CARAFE_DXVK_ASKED );
    /* game-fix=0 leaves out a profile's, not the player's own 1. */
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_PROFILE, 0, 0, 0, 1 ) == CARAFE_DXVK_GAME_FIX );
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_ON, 0, 0, 0, 1 ) == CARAFE_DXVK_ASKED );
    /* Direct3D 12 through VKD3D: DXVK gives it dxgi only. */
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_PROFILE, 0, 1, 1, 1 ) == CARAFE_DXVK_VKD3D );
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_ON, 0, 1, 1, 1 ) == CARAFE_DXVK_VKD3D );
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_PROFILE, 0, 0, 1, 1 ) == CARAFE_DXVK_VKD3D );
    /* Not on the card for the program's machine: the game keeps its own. */
    assert( carafe_dxvk_step( 1, CARAFE_DXVK_SETTING_PROFILE, 0, 1, 0, 0 ) == CARAFE_DXVK_NOT_ON_CARD );
    assert( carafe_dxvk_step( 0, CARAFE_DXVK_SETTING_ON, 0, 1, 0, 0 ) == CARAFE_DXVK_NOT_ON_CARD );
    puts( "a profile's or carafe-dxvk=1's Carafe DXVK: switched off, game-fix, VKD3D, the card, then taken" );

    /* The build, whoever chose it. */
    assert( !strcmp( CARAFE_DXVK_VERSION, "3.1.1-carafe-autorun" ) );
    assert( carafe_dxvk_build( CARAFE_DXVK_VERSION ) );
    assert( carafe_dxvk_build( "3.2-carafe-autorun" ) );
    assert( !carafe_dxvk_build( "3.1.1-autorun" ) && !carafe_dxvk_build( "3.1.1" ) );
    assert( !carafe_dxvk_build( "-carafe-autorun" ) && !carafe_dxvk_build( NULL ) && !carafe_dxvk_build( "" ) );
    assert( !carafe_dxvk_build( "3.1.1-carafe-autorun2" ) );
    assert( strstr( CARAFE_DXVK_SAYS, "d3d9.frontEndThread" ) && strstr( CARAFE_DXVK_SAYS, "d3d9.effectThread" ) &&
            strstr( CARAFE_DXVK_SAYS, "dxvk.shaderCompilationMethod = async" ) &&
            strstr( CARAFE_DXVK_SAYS, "turns one off" ) );
    puts( "3.1.1-carafe-autorun is the build, and its line says what it changes and how to turn it off" );

    /* A variant of our builds: one of ours, with the release it was built from. */
    assert( launcher_dxvk_own_build( CARAFE_DXVK_VERSION ) && launcher_dxvk_version_selectable( CARAFE_DXVK_VERSION ) );
    assert( launcher_dxvk_own_variant( "3.1.1-carafe-autorun" ) == strlen( "-carafe" ) );
    assert( launcher_dxvk_own_variant( "1.14.1-x-autorun" ) == 2 );
    assert( !launcher_dxvk_own_variant( "3.1.1-autorun" ) && !launcher_dxvk_own_variant( "3.1.1" ) );
    assert( !launcher_dxvk_own_variant( "carafe-autorun" ) && !launcher_dxvk_own_variant( "3.1.1--autorun" ) );
    assert( !launcher_dxvk_own_variant( "3.1.1-Carafe-autorun" ) && !launcher_dxvk_own_variant( "2.6-1-autorun" ) );
    assert( !launcher_dxvk_own_variant( "1.10a-carafe-autorun" ) );
    assert( launcher_dxvk_own_release( "3.1.1-carafe-autorun", release, sizeof(release) ) && !strcmp( release, "3.1.1" ) );
    assert( launcher_dxvk_own_release( "1.14.1-autorun", release, sizeof(release) ) && !strcmp( release, "1.14.1" ) );
    assert( launcher_dxvk_own_release( "2.6-1-autorun", release, sizeof(release) ) && !strcmp( release, "2.6-1" ) );
    assert( !launcher_dxvk_own_release( "3.1.1-carafe-autorun", release, 5 ) );
    assert( launcher_dxvk_own_release( "3.1.1-carafe-autorun", release, 6 ) && !strcmp( release, "3.1.1" ) );
    assert( !launcher_dxvk_own_release( "3.1.1", release, sizeof(release) ) );
    puts( "a variant of our builds is ours, and its release is the one it was built from" );
    puts( "Carafe DXVK test passed" );
    return 0;
}
