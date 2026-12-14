/* Host test of source/games/unreal.h: the game beside Unreal's bootstrapper,
 * and the bootstrapper known by its version resource. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

    /* An Unreal game, by its version or by its program's name. */
    assert( unreal_engine_game( "sdmc:/g/QueensDomain.exe", "++UE4+Release-4.27-CL-0" ) );
    assert( unreal_engine_game( "sdmc:/g/Game.exe", "++UE5+Release-5.3-CL-27405482" ) );
    assert( unreal_engine_game( "sdmc:/g/QueensDomain/Binaries/Win64/QueensDomain-Win64-Shipping.exe", NULL ) );
    assert( unreal_engine_game( "C:\\g\\Game-WIN64-SHIPPING.EXE", "1.0.0.0" ) );
    assert( unreal_engine_game( "Game-Win64-Shipping.exe", "" ) );
    assert( !unreal_engine_game( "sdmc:/g/Game.exe", "1.0.0.0" ) );
    assert( !unreal_engine_game( "sdmc:/g/Game.exe", "++UE3+" ) );
    assert( !unreal_engine_game( "sdmc:/g/-Win64-Shipping.exe", NULL ) );
    assert( !unreal_engine_game( "sdmc:/g/Game-Win64-Shipping.exe.bak", NULL ) );
    assert( !unreal_engine_game( NULL, NULL ) );
    puts( "an Unreal game known by ++UE4+ or ++UE5+ in its version, or by <Name>-Win64-Shipping.exe" );

    /* Unreal Engine 3: the root above Binaries, as users' copies are laid out. */
    assert( unreal3_root( "sdmc:/PC Games/DmC Devil May Cry/Binaries/Win32/DMC-DevilMayCry.exe", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/PC Games/DmC Devil May Cry" ) );
    assert( unreal3_root( "sdmc:/PC Games/Styx - Masters of Shadows/Binaries/Win64/StyxGame.exe", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/PC Games/Styx - Masters of Shadows" ) );
    assert( unreal3_root( "sdmc:/PC Games/Stranglehold/Binaries/Retail-Stranglehold.exe", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/PC Games/Stranglehold" ) );
    assert( unreal3_root( "C:\\Games\\Dishonored\\BINARIES\\win32\\Dishonored.exe", out, sizeof(out) ) );
    assert( !strcmp( out, "C:\\Games\\Dishonored" ) );
    /* Not under Binaries: Mafia II, Wolfenstein, Helldivers' binaries/x64, a drive alone. */
    assert( !unreal3_root( "sdmc:/PC Games/Mafia II/pc/mafia2.exe", out, sizeof(out) ) && !out[0] );
    assert( !unreal3_root( "sdmc:/PC Games/Wolfenstein The New Order/WolfNewOrder_x64.exe", out, sizeof(out) ) );
    assert( !unreal3_root( "sdmc:/PC Games/Helldivers/binaries/x64/helldivers.exe", out, sizeof(out) ) );
    assert( !unreal3_root( "sdmc:/Binaries/Win32/Game.exe", out, sizeof(out) ) );
    assert( !unreal3_root( "Binaries/Game.exe", out, sizeof(out) ) );
    assert( !unreal3_root( "sdmc:/g/Win32/Game.exe", out, sizeof(out) ) );
    assert( !unreal3_root( "sdmc:/g/Binaries/Win32/", out, sizeof(out) ) );
    assert( !unreal3_root( "sdmc:/PC Games/DmC/Binaries/Win32/DMC-DevilMayCry.exe", out, 10 ) && !out[0] );
    assert( !unreal3_root( NULL, out, sizeof(out) ) );
    assert( unreal3_cooked_name( "CookedPCConsole" ) && unreal3_cooked_name( "cookedpc" ) );
    assert( !unreal3_cooked_name( "Content" ) && !unreal3_cooked_name( "Cooke" ) && !unreal3_cooked_name( NULL ) );
    puts( "Unreal Engine 3's root is the folder above Binaries, Win32 or Win64 or not" );

    /* Folders on a scratch disk: DmC's layout, then a UE4 game's, then Mafia II's. */
    {
        const char *tmp = getenv( "TMPDIR" );
        char base[600], dir[900], where[200];

        assert( tmp && (size_t)snprintf( base, sizeof(base), "%s/unreal3-%d", tmp, (int)getpid() ) < sizeof(base) );
        assert( !mkdir( base, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC/Binaries", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC/Binaries/Win32", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC/Engine", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC/DevilGame", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC/Binaries/Win32/DMC-DevilMayCry.exe", base );
        assert( !unreal3_engine_game( dir, where, sizeof(where) ) && !where[0] );   /* no packages cooked yet */
        snprintf( dir, sizeof(dir), "%s/DmC/DevilGame/CookedPCConsole", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/DmC/Binaries/Win32/DMC-DevilMayCry.exe", base );
        assert( unreal3_engine_game( dir, where, sizeof(where) ) && !strcmp( where, "DevilGame/CookedPCConsole" ) );
        /* A file named so is no folder of packages. */
        snprintf( dir, sizeof(dir), "%s/UE4", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/UE4/Binaries", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/UE4/Binaries/Win64", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/UE4/Content", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/UE4/Content/Paks", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/UE4/Cooked.txt", base );
        {
            FILE *file = fopen( dir, "w" );
            assert( file && !fclose( file ) );
        }
        snprintf( dir, sizeof(dir), "%s/UE4/Binaries/Win64/Game-Win64-Shipping.exe", base );
        assert( !unreal3_engine_game( dir, where, sizeof(where) ) && !where[0] );
        snprintf( dir, sizeof(dir), "%s/Mafia II", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/Mafia II/pc", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/Mafia II/CookedPC", base );
        assert( !mkdir( dir, 0777 ) );
        snprintf( dir, sizeof(dir), "%s/Mafia II/pc/mafia2.exe", base );
        assert( !unreal3_engine_game( dir, where, sizeof(where) ) );
        snprintf( dir, sizeof(dir), "%s/Missing/Binaries/Win32/Game.exe", base );
        assert( !unreal3_engine_game( dir, where, sizeof(where) ) );
    }
    puts( "Unreal Engine 3 known by a Cooked folder beside Binaries, UE4 and Mafia II not" );
    puts( "Unreal bootstrapper passed" );
    return 0;
}
