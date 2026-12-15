/* Which game a program is and what its profile changes, as the launcher and
 * the runtime ask source/games/profiles.h: games laid out here in a scratch
 * directory as copies on the card leave them. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../source/games/profiles.h"

static char root[512];

static void folder( const char *name )
{
    char path[1024];

    snprintf( path, sizeof(path), "%s/%s", root, name );
    assert( !mkdir( path, 0700 ) );
}

static void file( const char *name )
{
    char path[1024];
    FILE *f;

    snprintf( path, sizeof(path), "%s/%s", root, name );
    assert( (f = fopen( path, "wb" )) );
    fclose( f );
}

static const struct game_profile *find( const char *name )
{
    char path[1024];

    snprintf( path, sizeof(path), "%s/%s", root, name );
    return game_profile_find( path );
}

static int unity_player( const char *name, char *data, size_t size )
{
    char path[1024];

    snprintf( path, sizeof(path), "%s/%s", root, name );
    return game_profile_unity_player( path, data, size );
}

static const struct game_profile *named( const char *name )
{
    for (size_t i = 0; i < sizeof(game_profiles) / sizeof(game_profiles[0]); i++)
        if (!strcmp( game_profiles[i].name, name )) return game_profiles + i;
    abort();
}

int main(void)
{
    const struct game_profile *witcher = named( "The Witcher" ), *dmc = named( "DmC: Devil May Cry" ),
                              *styx = named( "Styx: Master of Shadows" ), *unity = named( "Unity on Mono" ),
                              *replaced = named( "Replaced" ), *re2 = named( "Resident Evil 2" );
    char path[1024], *p;
    const char *tmp = getenv( "TMPDIR" );

    snprintf( root, sizeof(root), "%s/profiles-XXXXXX", tmp ? tmp : "/tmp" );
    assert( mkdtemp( root ) );

    /* The Witcher: System\witcher.exe beside Data. */
    folder( "Witcher" );
    folder( "Witcher/System" );
    file( "Witcher/System/witcher.exe" );
    assert( !find( "Witcher/System/witcher.exe" ) );
    folder( "Witcher/Data" );
    assert( find( "Witcher/System/witcher.exe" ) == witcher );
    assert( find( "Witcher/SYSTEM/Witcher.EXE" ) == witcher );
    snprintf( path, sizeof(path), "%s/Witcher\\System\\witcher.exe", root );
    assert( game_profile_find( path ) == witcher );
    /* Another witcher.exe: not in System, or no Data folder beside it. */
    folder( "Other" );
    folder( "Other/Bin" );
    folder( "Other/Data" );
    assert( !find( "Other/Bin/witcher.exe" ) );
    folder( "Other/xSystem" );
    assert( !find( "Other/xSystem/witcher.exe" ) );
    /* OddSystem is not System, though Odd has a Data folder. */
    folder( "Odd" );
    folder( "Odd/Data" );
    folder( "OddSystem" );
    assert( !find( "OddSystem/witcher.exe" ) );
    folder( "Lone" );
    folder( "Lone/System" );
    file( "Lone/Data" );
    assert( !find( "Lone/System/witcher.exe" ) );
    assert( !find( "Witcher/System/witcher.exe.bak" ) );
    assert( !game_profile_find( "System/witcher.exe" ) );

    /* DmC: Binaries\Win32\DMC-DevilMayCry.exe beside DevilGame, as on the
     * a user's card; Engine alone, which Styx asks for, is not enough. */
    folder( "DmC" );
    folder( "DmC/Binaries" );
    folder( "DmC/Binaries/Win32" );
    folder( "DmC/Engine" );
    assert( !find( "DmC/Binaries/Win32/DMC-DevilMayCry.exe" ) );
    folder( "DmC/DevilGame" );
    assert( find( "DmC/Binaries/Win32/DMC-DevilMayCry.exe" ) == dmc );
    assert( find( "DmC/binaries/win32/dmc-devilmaycry.exe" ) == dmc );
    snprintf( path, sizeof(path), "%s/DmC\\Binaries\\Win32\\DMC-DevilMayCry.exe", root );
    assert( game_profile_find( path ) == dmc );
    assert( !find( "DmC/Binaries/Win64/DMC-DevilMayCry.exe" ) );
    assert( !find( "DmC/Win32/DMC-DevilMayCry.exe" ) );
    assert( !find( "DmC/Binaries/Win32/witcher.exe" ) );
    assert( !find( "DmC/Binaries/Win32/StyxGame.exe" ) );
    /* Its Direct3D 9 on our DXVK with Carafe's patches, no lines of its own,
     * with a reason of its own for the log; no other profile has one. */
    assert( !strcmp( dmc->dxvk_version, CARAFE_DXVK_VERSION ) && carafe_dxvk_build( dmc->dxvk_version ) );
    assert( !dmc->dxvk_conf && dmc->dxvk_why && strstr( dmc->dxvk_why, "Direct3D 9" ) );
    for (size_t i = 0; i < sizeof(game_profiles) / sizeof(game_profiles[0]); i++)
        assert( game_profiles + i == dmc || (!game_profiles[i].dxvk_why &&
                (!game_profiles[i].dxvk_version || !carafe_dxvk_build( game_profiles[i].dxvk_version ))) );
    assert( game_profile_fex_choice( dmc, nx_fex_options + NX_FEX_TSO ) == 1 );

    /* Styx: Binaries\Win64\StyxGame.exe, its config read from ..\..\Engine. */
    folder( "Styx" );
    folder( "Styx/Binaries" );
    folder( "Styx/Binaries/Win64" );
    assert( !find( "Styx/Binaries/Win64/StyxGame.exe" ) );
    folder( "Styx/Engine" );
    assert( find( "Styx/Binaries/Win64/StyxGame.exe" ) == styx );
    assert( find( "Styx/binaries/win64/styxgame.exe" ) == styx );
    assert( !find( "Styx/Binaries/Win32/StyxGame.exe" ) );
    assert( !find( "Styx/Win64/StyxGame.exe" ) );
    assert( !find( "Styx/Binaries/Win64/witcher.exe" ) );
    assert( game_profile_fex_choice( styx, nx_fex_options + NX_FEX_TSO ) == 1 );

    /* Replaced: Replaced.exe in the game's folder itself, beside
     * Replaced_Data; an IL2CPP player, so not Unity on Mono either. */
    folder( "Replaced" );
    file( "Replaced/Replaced.exe" );
    file( "Replaced/GameAssembly.dll" );
    assert( !find( "Replaced/Replaced.exe" ) );
    folder( "Replaced/Replaced_Data" );
    assert( find( "Replaced/Replaced.exe" ) == replaced );
    assert( find( "Replaced/REPLACED.EXE" ) == replaced );
    snprintf( path, sizeof(path), "%s/Replaced\\Replaced.exe", root );
    assert( game_profile_find( path ) == replaced );
    assert( !find( "Replaced/Bin/Replaced.exe" ) );
    assert( !find( "Replaced/Other.exe" ) );
    assert( !find( "Replaced/xReplaced.exe" ) );
    folder( "Replaced/Bin" );
    assert( !find( "Replaced/Bin/Replaced.exe" ) );
    /* A name that only ends in Replaced.exe, though <name less it>/Replaced_Data is there. */
    folder( "Pre" );
    folder( "Pre/x" );
    folder( "Pre/x/Replaced_Data" );
    assert( !find( "Pre/xReplaced.exe" ) );
    /* Our DXVK 3.1.1 with the texture and chunk settings; FEX as Autorun has it. */
    assert( !strcmp( replaced->dxvk_version, "3.1.1-autorun" ) );
    assert( !strcmp( replaced->dxvk_conf, "d3d11.downscaleTextures = 512\nd3d11.downscaleLevels = 2\ndxvk.maxChunkSize = 32\n" ) );
    assert( !replaced->box64 && !replaced->fex_option );
    assert( game_profile_fex( replaced, 0, 1 ) );

    /* Resident Evil 2: re2.exe, any case, told by its name alone (no folder
     * of its own beside it); no other program of the folder. */
    folder( "RE2" );
    file( "RE2/re2.exe" );
    file( "RE2/re_chunk_000.pak" );
    assert( find( "RE2/re2.exe" ) == re2 );
    assert( find( "RE2/RE2.EXE" ) == re2 );
    file( "RE2/xre2.exe" );
    assert( !find( "RE2/xre2.exe" ) );
    assert( !find( "RE2/re3.exe" ) );
    assert( !strcmp( re2->dxvk_version, "3.1.1-autorun" ) );
    assert( !strcmp( re2->dxvk_conf, "d3d11.downscaleTextures = 512\nd3d11.downscaleLevels = 2\ndxvk.maxChunkSize = 32\n" ) );
    assert( !re2->box64 && !re2->fex_option );

    /* GTA San Andreas: gta_sa.exe or Steam's gta-sa.exe beside models, x87
     * at full precision by default (FEX issue 6180); not another program. */
    folder( "GTASA" );
    file( "GTASA/gta_sa.exe" );
    file( "GTASA/gta-sa.exe" );
    assert( !find( "GTASA/gta_sa.exe" ) );
    folder( "GTASA/models" );
    assert( find( "GTASA/gta_sa.exe" ) && !strcmp( find( "GTASA/gta_sa.exe" )->name, "GTA San Andreas" ) );
    assert( find( "GTASA/GTA-SA.EXE" ) && !strcmp( find( "GTASA/GTA-SA.EXE" )->name, "GTA San Andreas" ) );
    assert( !find( "GTASA/gta_vc.exe" ) );
    assert( game_profile_fex_choice( find( "GTASA/gta_sa.exe" ), nx_fex_options + NX_FEX_X87_REDUCED ) == 0 );
    assert( game_profile_fex_choice( find( "GTASA/gta-sa.exe" ), nx_fex_options + NX_FEX_X87_REDUCED ) == 0 );
    assert( game_profile_fex_choice( find( "GTASA/gta_sa.exe" ), nx_fex_options + NX_FEX_TSO ) == 0 );
    assert( game_profile_fex_choice( styx, nx_fex_options + NX_FEX_X87_REDUCED ) == 1 );
    assert( game_profile_fex( find( "GTASA/gta_sa.exe" ), 0, 1 ) );

    /* Unity on Mono: <game>.exe beside <game>_Data and Mono's runtime, as
     * BALDI and CloverPit are laid out; IL2CPP's players are left alone. */
    folder( "Baldi" );
    file( "Baldi/BALDI.exe" );
    folder( "Baldi/MonoBleedingEdge" );
    folder( "Baldi/MonoBleedingEdge/EmbedRuntime" );
    file( "Baldi/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll" );
    assert( !find( "Baldi/BALDI.exe" ) );
    folder( "Baldi/BALDI_Data" );
    assert( find( "Baldi/BALDI.exe" ) == unity );
    assert( find( "Baldi/BALDI.EXE" ) == unity );
    snprintf( path, sizeof(path), "%s/Baldi\\BALDI.exe", root );
    assert( game_profile_find( path ) == unity );
    assert( !find( "Baldi/Other.exe" ) );
    assert( !find( "Baldi/BALDI.dll" ) );
    assert( !find( "Baldi/BALDI" ) );
    folder( "Old" );
    folder( "Old/Game_Data" );
    folder( "Old/Game_Data/Mono" );
    assert( !find( "Old/Game.exe" ) );
    file( "Old/Game_Data/Mono/mono.dll" );
    assert( find( "Old/Game.exe" ) == unity );
    /* MonoBleedingEdge holds only Mono's settings in an IL2CPP player. */
    folder( "Il2cpp" );
    folder( "Il2cpp/Game_Data" );
    folder( "Il2cpp/MonoBleedingEdge" );
    folder( "Il2cpp/MonoBleedingEdge/etc" );
    assert( !find( "Il2cpp/Game.exe" ) );
    folder( "Il2cpp/MonoBleedingEdge/EmbedRuntime" );
    file( "Il2cpp/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll" );
    file( "Il2cpp/GameAssembly.dll" );
    assert( !find( "Il2cpp/Game.exe" ) );
    folder( "Dir" );
    folder( "Dir/Game_Data" );
    folder( "Dir/MonoBleedingEdge" );
    folder( "Dir/MonoBleedingEdge/EmbedRuntime" );
    folder( "Dir/MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll" );
    assert( !find( "Dir/Game.exe" ) );

    /* Any Unity player, for its quality level (runtime_unity_quality):
     * Mono's, IL2CPP's, one with UnityPlayer.dll; its <game>_Data back. */
    {
        char data[1024], small[8];
        size_t length;

        assert( unity_player( "Baldi/BALDI.exe", data, sizeof(data) ) );
        length = strlen( data );
        assert( length > 16 && !strcmp( data + length - 16, "Baldi/BALDI_Data" ) );
        snprintf( path, sizeof(path), "%s/Baldi\\BALDI.exe", root );
        assert( game_profile_unity_player( path, data, sizeof(data) ) && !strcmp( data + strlen( data ) - 16, "Baldi/BALDI_Data" ) );
        assert( !game_profile_unity_player( path, small, sizeof(small) ) );
        assert( unity_player( "Old/Game.exe", data, sizeof(data) ) );
        assert( unity_player( "Il2cpp/Game.exe", data, sizeof(data) ) );
        assert( !unity_player( "Baldi/Other.exe", data, sizeof(data) ) );
        assert( !unity_player( "Baldi/BALDI.dll", data, sizeof(data) ) );
        assert( !unity_player( "Dir/Game.exe", data, sizeof(data) ) );
        folder( "Player" );
        folder( "Player/Game_Data" );
        assert( !unity_player( "Player/Game.exe", data, sizeof(data) ) );
        folder( "Player/UnityPlayer.dll" );
        assert( !unity_player( "Player/Game.exe", data, sizeof(data) ) );
        folder( "Player2" );
        file( "Player2/UnityPlayer.dll" );
        file( "Player2/Game_Data" );
        assert( !unity_player( "Player2/Game.exe", data, sizeof(data) ) );
        folder( "Player3" );
        folder( "Player3/Game_Data" );
        file( "Player3/UnityPlayer.dll" );
        assert( unity_player( "Player3/Game.exe", data, sizeof(data) ) );
        /* Not a profile: IL2CPP and UnityPlayer.dll alone leave FEX as it is. */
        assert( !find( "Player3/Game.exe" ) );
    }

    /* A path longer than the helper's buffers is no game. */
    p = malloc( 4096 );
    memset( p, 'a', 4095 );
    p[4095] = 0;
    memcpy( p + 4095 - strlen( "/System/witcher.exe" ), "/System/witcher.exe", strlen( "/System/witcher.exe" ) );
    assert( !game_profile_find( p ) );
    free( p );

    /* The translator: the one chosen, else the profile's, else FEX. */
    assert( !game_profile_fex( witcher, 0, 1 ) );
    assert( !game_profile_fex( witcher, 0, 0 ) );
    assert( game_profile_fex( witcher, 1, 1 ) );
    assert( !game_profile_fex( witcher, 1, 0 ) );
    assert( game_profile_fex( dmc, 0, 1 ) );
    assert( game_profile_fex( styx, 0, 1 ) );
    assert( game_profile_fex( unity, 0, 1 ) );
    assert( game_profile_fex( NULL, 0, 0 ) );
    assert( !game_profile_fex( NULL, 1, 0 ) );

    /* FEX options: DmC's and Styx's TSO on, Unity's SMC checks tracking pages,
     * everything else as Autorun has it. */
    assert( !strcmp( nx_fex_options[NX_FEX_TSO].values[game_profile_fex_choice( dmc, nx_fex_options + NX_FEX_TSO )], "1" ) );
    assert( !strcmp( nx_fex_options[NX_FEX_TSO].values[game_profile_fex_choice( styx, nx_fex_options + NX_FEX_TSO )], "1" ) );
    assert( !strcmp( nx_fex_options[NX_FEX_SMC].values[game_profile_fex_choice( unity, nx_fex_options + NX_FEX_SMC )], "mtrack" ) );
    assert( strcmp( nx_fex_option_default( nx_fex_options + NX_FEX_SMC ), "mtrack" ) );
    assert( game_profile_fex_choice( unity, nx_fex_options + NX_FEX_TSO ) == nx_fex_options[NX_FEX_TSO].default_choice );
    for (int i = 0; i < NX_FEX_OPTION_COUNT; i++)
    {
        const struct nx_fex_option *option = nx_fex_options + i;

        assert( game_profile_fex_choice( NULL, option ) == option->default_choice );
        assert( game_profile_fex_choice( witcher, option ) == option->default_choice );
        if (option->id != NX_FEX_TSO) assert( game_profile_fex_choice( dmc, option ) == option->default_choice );
        if (option->id != NX_FEX_TSO) assert( game_profile_fex_choice( styx, option ) == option->default_choice );
    }
    /* Every profile names its game and its reason, and a FEX option that exists. */
    for (size_t i = 0; i < sizeof(game_profiles) / sizeof(game_profiles[0]); i++)
    {
        const struct game_profile *profile = game_profiles + i;
        int found = !profile->fex_option;

        if (profile == replaced || profile == re2 || !strcmp( profile->name, "GTA San Andreas" ))
            assert( !profile->folders[0] );
        else if (profile->program) assert( profile->folders[0] );

        assert( profile->name[0] && profile->why[0] );
        /* A folder of the game's beside its program, so another program of
         * that name is left alone; Resident Evil 2 has none to tell it by,
         * its program's name is its own (profiles.h). */
        assert( !profile->program || ((profile->beside[0] || profile == re2) && profile->folders) );
        /* A DXVK of ours only, and its lines whole. */
        assert( !profile->dxvk_version || (strlen( profile->dxvk_version ) > 8 &&
                !strcmp( profile->dxvk_version + strlen( profile->dxvk_version ) - 8, "-autorun" )) );
        assert( !profile->dxvk_conf || (profile->dxvk_version && profile->dxvk_conf[0] &&
                profile->dxvk_conf[strlen( profile->dxvk_conf ) - 1] == '\n') );
        assert( profile->program || i == sizeof(game_profiles) / sizeof(game_profiles[0]) - 1 );
        for (int k = 0; k < NX_FEX_OPTION_COUNT && !found; k++)
            found = !strcmp( nx_fex_options[k].name, profile->fex_option ) &&
                    nx_fex_option_choice( nx_fex_options + k, profile->fex_value ) >= 0;
        assert( found );
    }
    puts( "game profiles: The Witcher, DmC, Styx, Replaced and Resident Evil 2 told by their folders, Unity on Mono by its runtime, "
          "translator, FEX and DXVK defaults passed" );
    return 0;
}
