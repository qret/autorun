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

static const struct game_profile *named( const char *name )
{
    for (size_t i = 0; i < sizeof(game_profiles) / sizeof(game_profiles[0]); i++)
        if (!strcmp( game_profiles[i].name, name )) return game_profiles + i;
    abort();
}

int main(void)
{
    const struct game_profile *witcher = named( "The Witcher" );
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
    assert( game_profile_fex( NULL, 0, 0 ) );
    assert( !game_profile_fex( NULL, 1, 0 ) );

    /* Every profile names its game, its folders and its reason. */
    for (size_t i = 0; i < sizeof(game_profiles) / sizeof(game_profiles[0]); i++)
    {
        const struct game_profile *profile = game_profiles + i;

        assert( profile->name[0] && profile->why[0] && profile->beside[0] && profile->folders[0] );
    }
    puts( "game profiles: The Witcher told by its folders, translator defaults passed" );
    return 0;
}
