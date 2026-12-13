/* Host test of source/first_run.h: what a game's first run does, the mark
 * beside its settings, the Unreal project's folder, and GameUserSettings.ini
 * written only where the game has none. Runs in a scratch folder of TMPDIR. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../source/first_run.h"

static char scratch[512];

static int read_file( const char *path, char *out, size_t size )
{
    FILE *file = fopen( path, "rb" );
    size_t n;

    if (!file) return -1;
    n = fread( out, 1, size - 1, file );
    out[n] = 0;
    fclose( file );
    return (int)n;
}

static void write_file( const char *path, const char *text )
{
    FILE *file = fopen( path, "wb" );

    assert( file && fputs( text, file ) >= 0 && !fclose( file ) );
}

static int exists( const char *path )
{
    struct stat st;

    return !stat( path, &st );
}

int main( void )
{
    const char *tmp = getenv( "TMPDIR" ), *platforms[2];
    char out[1200], path[1024], text[4096], local[600];
    const char *ini = first_run_unreal_text();

    /* The step: the switch, then the engine, then the mark. */
    assert( first_run_step( 1, 0, FIRST_RUN_UNITY ) == FIRST_RUN_GO );
    assert( first_run_step( 1, 0, FIRST_RUN_UNREAL ) == FIRST_RUN_GO );
    assert( first_run_step( 1, 1, FIRST_RUN_UNITY ) == FIRST_RUN_SKIP_MARKED );
    assert( first_run_step( 1, 1, FIRST_RUN_UNREAL ) == FIRST_RUN_SKIP_MARKED );
    assert( first_run_step( 0, 0, FIRST_RUN_UNITY ) == FIRST_RUN_SKIP_OFF );
    assert( first_run_step( 0, 1, FIRST_RUN_UNREAL ) == FIRST_RUN_SKIP_OFF );
    assert( first_run_step( 0, 0, FIRST_RUN_OTHER ) == FIRST_RUN_SKIP_OFF );
    assert( first_run_step( 1, 0, FIRST_RUN_OTHER ) == FIRST_RUN_SKIP_ENGINE );
    assert( first_run_step( 1, 1, FIRST_RUN_OTHER ) == FIRST_RUN_SKIP_ENGINE );
    puts( "a first run applies once, for Unity and Unreal, unless switched off" );

    /* The mark beside the settings file, outside the game's files. */
    assert( first_run_mark_path( "sdmc:/Games/QD/QueensDomain-Win64-Shipping.exe.wine-nx.txt", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/Games/QD/QueensDomain-Win64-Shipping.exe.wine-nx-firstrun.txt" ) );
    assert( first_run_mark_path( "sdmc:/switch/wine/program-settings/0123abcd.wine-nx.txt", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/switch/wine/program-settings/0123abcd.wine-nx-firstrun.txt" ) );
    assert( !first_run_mark_path( "sdmc:/Games/QD/Game.ini", out, sizeof(out) ) && !out[0] );
    assert( !first_run_mark_path( ".wine-nx.txt", out, sizeof(out) ) && !out[0] );
    assert( !first_run_mark_path( "sdmc:/Games/QD/Game.exe.wine-nx.txt", out, 20 ) && !out[0] );
    puts( "the mark: <base>.wine-nx-firstrun.txt beside <base>.wine-nx.txt" );

    /* Unreal's version by its resource. */
    assert( first_run_unreal_major( "++UE4+Release-4.27-CL-0" ) == 4 );
    assert( first_run_unreal_major( "++UE5+Release-5.3-CL-27405482" ) == 5 );
    assert( first_run_unreal_major( "1.0.0.0" ) == 0 );
    assert( first_run_unreal_major( "" ) == 0 );
    assert( first_run_unreal_major( NULL ) == 0 );
    assert( first_run_unreal_platforms( 4, platforms ) == 1 && !strcmp( platforms[0], "WindowsNoEditor" ) );
    assert( first_run_unreal_platforms( 5, platforms ) == 1 && !strcmp( platforms[0], "Windows" ) );
    assert( first_run_unreal_platforms( 0, platforms ) == 2 && !strcmp( platforms[0], "WindowsNoEditor" ) &&
            !strcmp( platforms[1], "Windows" ) );
    puts( "UE4 reads Saved/Config/WindowsNoEditor, UE5 Saved/Config/Windows, an unknown one both" );

    /* The project: the folder above Binaries\Win64, not the program's name. */
    assert( first_run_unreal_project( "sdmc:/switch/wine/drive_c/Games/Queens.Domain.v1.01.07/QueensDomain/Binaries/"
                                      "Win64/QueensDomain-Win64-Shipping.exe", out, sizeof(out) ) );
    assert( !strcmp( out, "QueensDomain" ) );
    assert( first_run_unreal_project( "C:\\Games\\X\\Proj\\Binaries\\Win64\\ProjClient-Win64-Shipping.exe", out,
                                      sizeof(out) ) && !strcmp( out, "Proj" ) );
    assert( first_run_unreal_project( "sdmc:/g/Old/BINARIES/win32/Old-Win32-Shipping.exe", out, sizeof(out) ) &&
            !strcmp( out, "Old" ) );
    assert( first_run_unreal_project( "Proj/Binaries/Win64/Proj.exe", out, sizeof(out) ) && !strcmp( out, "Proj" ) );
    assert( !first_run_unreal_project( "sdmc:/g/QueensDomain/QueensDomain-Win64-Shipping.exe", out, sizeof(out) ) &&
            !out[0] );
    assert( !first_run_unreal_project( "sdmc:/g/Proj/Binaries/Linux/Proj.exe", out, sizeof(out) ) );
    assert( !first_run_unreal_project( "sdmc:/g/Proj/Bin/Win64/Proj.exe", out, sizeof(out) ) );
    assert( !first_run_unreal_project( "sdmc:/Binaries/Win64/Proj.exe", out, sizeof(out) ) );
    assert( !first_run_unreal_project( "Binaries/Win64/Proj.exe", out, sizeof(out) ) );
    assert( !first_run_unreal_project( "sdmc:/g/Proj/Binaries/Win64/", out, sizeof(out) ) );
    assert( !first_run_unreal_project( "sdmc:/g/LongProjectName/Binaries/Win64/x.exe", out, 8 ) && !out[0] );
    puts( "the project's name: the folder above Binaries/Win64 or Win32" );

    /* The file's text: the engine's sections, the first run's values. */
    assert( !strncmp( ini, "[ScalabilityGroups]\r\n", 21 ) );
    assert( strstr( ini, "\r\nsg.ResolutionQuality=100.000000\r\n" ) );
    {
        static const char *const groups[] =
        {
            "ViewDistance", "AntiAliasing", "Shadow", "GlobalIllumination", "Reflection", "PostProcess", "Texture",
            "Effects", "Foliage", "Shading",
        };
        size_t i;

        for (i = 0; i < sizeof(groups) / sizeof(groups[0]); i++)
        {
            snprintf( text, sizeof(text), "\r\nsg.%sQuality=0\r\n", groups[i] );
            assert( strstr( ini, text ) );
        }
    }
    assert( strstr( ini, "\r\n[/Script/Engine.GameUserSettings]\r\n" ) > strstr( ini, "sg.ShadingQuality=0" ) );
    {
        static const char *const lines[] =
        {
            "ResolutionSizeX=1280", "ResolutionSizeY=720", "LastUserConfirmedResolutionSizeX=1280",
            "LastUserConfirmedResolutionSizeY=720", "FullscreenMode=1", "LastConfirmedFullscreenMode=1",
            "PreferredFullscreenMode=1", "bUseVSync=False", "bUseDynamicResolution=False", "Version=5",
        };
        const char *section = strstr( ini, "[/Script/Engine.GameUserSettings]" );
        size_t i;

        for (i = 0; i < sizeof(lines) / sizeof(lines[0]); i++)
        {
            snprintf( text, sizeof(text), "\r\n%s\r\n", lines[i] );
            assert( strstr( section, text ) );
        }
    }
    {
        size_t i, crlf = 0, lf = 0;

        for (i = 0; ini[i]; i++)
        {
            if (ini[i] == '\n') lf++;
            if (ini[i] == '\n' && i && ini[i - 1] == '\r') crlf++;
        }
        assert( lf && lf == crlf && ini[i - 1] == '\n' );
    }
    puts( "GameUserSettings.ini: every scalability group 0, 1280x720 in a full-screen window, version 5, CRLF" );

    /* Written where there is none; UE4 in WindowsNoEditor. */
    snprintf( scratch, sizeof(scratch), "%s/first-run-XXXXXX", tmp && *tmp ? tmp : "/tmp" );
    assert( mkdtemp( scratch ) );
    snprintf( local, sizeof(local), "%s/AppData/Local", scratch );
    assert( first_run_unreal_seed( local, "QueensDomain", 4, out, sizeof(out) ) == FIRST_RUN_UNREAL_WRITTEN );
    assert( !strcmp( out, "QueensDomain\\Saved\\Config\\WindowsNoEditor\\GameUserSettings.ini" ) );
    snprintf( path, sizeof(path), "%s/QueensDomain/Saved/Config/WindowsNoEditor/GameUserSettings.ini", local );
    assert( read_file( path, text, sizeof(text) ) == (int)strlen( ini ) && !strcmp( text, ini ) );
    snprintf( path, sizeof(path), "%s/QueensDomain/Saved/Config/Windows/GameUserSettings.ini", local );
    assert( !exists( path ) );
    /* The next look finds it and keeps it, even with the player's values. */
    snprintf( path, sizeof(path), "%s/QueensDomain/Saved/Config/WindowsNoEditor/GameUserSettings.ini", local );
    write_file( path, "[/Script/Engine.GameUserSettings]\r\nResolutionSizeX=1920\r\nVersion=5\r\n" );
    assert( first_run_unreal_seed( local, "QueensDomain", 4, out, sizeof(out) ) == FIRST_RUN_UNREAL_KEPT );
    assert( !strcmp( out, "QueensDomain\\Saved\\Config\\WindowsNoEditor\\GameUserSettings.ini" ) );
    assert( read_file( path, text, sizeof(text) ) > 0 && strstr( text, "ResolutionSizeX=1920" ) &&
            !strstr( text, "ScalabilityGroups" ) );
    /* An empty file is the game's too. */
    write_file( path, "" );
    assert( first_run_unreal_seed( local, "QueensDomain", 4, out, sizeof(out) ) == FIRST_RUN_UNREAL_KEPT );
    assert( read_file( path, text, sizeof(text) ) == 0 );
    puts( "UE4: GameUserSettings.ini written where there is none, one there kept as it is" );

    /* UE5 in Windows. */
    assert( first_run_unreal_seed( local, "Neon", 5, out, sizeof(out) ) == FIRST_RUN_UNREAL_WRITTEN );
    assert( !strcmp( out, "Neon\\Saved\\Config\\Windows\\GameUserSettings.ini" ) );
    snprintf( path, sizeof(path), "%s/Neon/Saved/Config/Windows/GameUserSettings.ini", local );
    assert( read_file( path, text, sizeof(text) ) > 0 && !strcmp( text, ini ) );
    snprintf( path, sizeof(path), "%s/Neon/Saved/Config/WindowsNoEditor/GameUserSettings.ini", local );
    assert( !exists( path ) );
    /* Unknown: both, when neither is there. */
    assert( first_run_unreal_seed( local, "Both", 0, out, sizeof(out) ) == FIRST_RUN_UNREAL_WRITTEN );
    assert( !strcmp( out, "Both\\Saved\\Config\\WindowsNoEditor\\GameUserSettings.ini and "
                          "Both\\Saved\\Config\\Windows\\GameUserSettings.ini" ) );
    snprintf( path, sizeof(path), "%s/Both/Saved/Config/Windows/GameUserSettings.ini", local );
    assert( exists( path ) );
    /* Unknown, with UE5's there: neither written. */
    snprintf( path, sizeof(path), "%s/Five/Saved/Config/Windows", local );
    assert( first_run_make_folders( path ) );
    snprintf( path, sizeof(path), "%s/Five/Saved/Config/Windows/GameUserSettings.ini", local );
    write_file( path, "mine" );
    assert( first_run_unreal_seed( local, "Five", 0, out, sizeof(out) ) == FIRST_RUN_UNREAL_KEPT );
    assert( !strcmp( out, "Five\\Saved\\Config\\Windows\\GameUserSettings.ini" ) );
    assert( read_file( path, text, sizeof(text) ) == 4 && !strcmp( text, "mine" ) );
    snprintf( path, sizeof(path), "%s/Five/Saved/Config/WindowsNoEditor/GameUserSettings.ini", local );
    assert( !exists( path ) );
    puts( "UE5: Windows; a version not known: both, or neither when the game has one" );

    /* Something there that the look before did not see (here a link to
     * nothing, as a file made in between would be): not replaced, kept. */
    snprintf( path, sizeof(path), "%s/Between/Saved/Config/WindowsNoEditor", local );
    assert( first_run_make_folders( path ) );
    snprintf( path, sizeof(path), "%s/Between/Saved/Config/WindowsNoEditor/GameUserSettings.ini", local );
    assert( !symlink( "elsewhere.ini", path ) );
    assert( first_run_unreal_seed( local, "Between", 4, out, sizeof(out) ) == FIRST_RUN_UNREAL_KEPT );
    assert( !strcmp( out, "Between\\Saved\\Config\\WindowsNoEditor\\GameUserSettings.ini" ) );
    snprintf( path, sizeof(path), "%s/Between/Saved/Config/WindowsNoEditor/elsewhere.ini", local );
    assert( !exists( path ) );
    puts( "a file made between the look and the write: created only where nothing is, so kept" );

    /* A folder that cannot be made: nothing, said, tried again. */
    snprintf( path, sizeof(path), "%s/Blocked", local );
    write_file( path, "a file where the project's folder would go" );
    assert( first_run_unreal_seed( local, "Blocked", 4, out, sizeof(out) ) == FIRST_RUN_UNREAL_FAILED );
    assert( strstr( out, "Blocked\\Saved\\Config\\WindowsNoEditor" ) && strstr( out, "errno" ) );
    /* A folder the card refuses to make (here one without write access):
     * not applied, said with the card's answer. Root writes anywhere. */
    if (geteuid())
    {
        snprintf( path, sizeof(path), "%s/Locked", local );
        assert( !mkdir( path, 0555 ) );
        assert( first_run_unreal_seed( local, "Locked/Game", 4, out, sizeof(out) ) == FIRST_RUN_UNREAL_FAILED );
        assert( strstr( out, "Locked/Game\\Saved\\Config\\WindowsNoEditor not made (errno " ) == out );
        assert( !chmod( path, 0755 ) );
    }
    puts( "a folder that cannot be made: not applied, said why" );

    /* The mark: written, then found. */
    snprintf( path, sizeof(path), "%s/Game.exe.wine-nx-firstrun.txt", scratch );
    assert( !exists( path ) );
    assert( first_run_mark_write( path, "Unreal: QueensDomain written" ) );
    assert( read_file( path, text, sizeof(text) ) > 0 && !strcmp( text, "Unreal: QueensDomain written\n" ) );
    snprintf( path, sizeof(path), "%s/no-such-folder/Game.exe.wine-nx-firstrun.txt", scratch );
    assert( !first_run_mark_write( path, "x" ) );
    puts( "the mark written beside the settings, and said when it cannot be" );
    printf( "first run passed; scratch in %s\n", scratch );
    return 0;
}
