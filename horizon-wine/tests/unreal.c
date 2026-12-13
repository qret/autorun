/* Host test of source/games/unreal.h: the game beside Unreal's bootstrapper,
 * and the bootstrapper known by its version resource. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../source/games/unreal.h"

int main( void )
{
    char out[512];

    /* Queen's Domain, on the card and as Windows names it. */
    assert( unreal_shipping_beside( "sdmc:/switch/wine/drive_c/Games/Queens.Domain.v1.01.07/QueensDomain.exe",
                                    out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/switch/wine/drive_c/Games/Queens.Domain.v1.01.07/QueensDomain/Binaries/Win64/"
                          "QueensDomain-Win64-Shipping.exe" ) );
    assert( unreal_shipping_beside( "C:\\Games\\QD\\QueensDomain.EXE", out, sizeof(out) ) );
    assert( !strcmp( out, "C:\\Games\\QD\\QueensDomain\\Binaries\\Win64\\QueensDomain-Win64-Shipping.exe" ) );
    assert( unreal_shipping_beside( "Game.exe", out, sizeof(out) ) && !strcmp( out, "Game/Binaries/Win64/Game-Win64-Shipping.exe" ) );
    /* Not a program, no name, or no room. */
    assert( !unreal_shipping_beside( "sdmc:/g/QueensDomain.pak", out, sizeof(out) ) );
    assert( !unreal_shipping_beside( "sdmc:/g/QueensDomain", out, sizeof(out) ) );
    assert( !unreal_shipping_beside( "sdmc:/g/.exe", out, sizeof(out) ) );
    assert( !unreal_shipping_beside( "sdmc:/g/QueensDomain.exe", out, 40 ) );
    puts( "the game beside the bootstrapper: <Name>/Binaries/Win64/<Name>-Win64-Shipping.exe, either separator" );

    /* Its version resource (4.27): ProductName and OriginalFilename. */
    assert( unreal_bootstrapper_named( "BootstrapPackagedGame", "BootstrapPackagedGame-Win64-Shipping.exe" ) );
    assert( unreal_bootstrapper_named( "", "BootstrapPackagedGame-Win64-Shipping.exe" ) );
    assert( unreal_bootstrapper_named( "bootstrappackagedgame", NULL ) );
    assert( !unreal_bootstrapper_named( "Queen's Domain", "QueensDomain.exe" ) );
    assert( !unreal_bootstrapper_named( "", "" ) );
    assert( !unreal_bootstrapper_named( NULL, NULL ) );
    puts( "the bootstrapper known by its version resource, a game's own launcher not" );
    puts( "Unreal bootstrapper passed" );
    return 0;
}
