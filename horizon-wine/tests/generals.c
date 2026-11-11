/* Where Command & Conquer: Generals Zero Hour finds the base game, as
 * runtime_generals_install_path asks source/games/generals.h: folders made
 * here in a scratch directory, laid out as the two installers and copies on
 * the card leave them. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../source/games/generals.h"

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

static const char *at( const char *name )
{
    static char path[1024];

    snprintf( path, sizeof(path), "%s/%s", root, name );
    return path;
}

static int find( const char *zero_hour, char *base, unsigned int *checked )
{
    char parent[1024];

    return generals_find_base( at( zero_hour ), parent, sizeof(parent), base, 1024, checked );
}

int main(void)
{
    char base[1024], parent[1024], out[1024], text[128];
    uint16_t wide[64];
    unsigned int checked;
    static const uint16_t russian[] = { 0x0418, 0x0433, 0x0440, 0x044b, '\\', 0xd83d, 0xde00, 0 };

    assert( generals_target( "sdmc:/switch/wine/drive_c/ZH/generals.exe" ) );
    assert( generals_target( "C:\\ZH\\GENERALS.EXE" ) );
    assert( generals_target( "ums0:/Wine/ZH/game.dat" ) );
    assert( generals_target( "sdmc:/ZH/WorldBuilder.exe" ) );
    assert( !generals_target( "sdmc:/ZH/generals.exe.bak" ) );
    assert( !generals_target( "sdmc:/ZH/launcher.exe" ) );
    assert( generals_file_kind( "INIZH.big" ) == GENERALS_FOLDER_ZH );
    assert( generals_file_kind( "musiczh.BIG" ) == GENERALS_FOLDER_ZH );
    assert( generals_file_kind( "gensecZH.big" ) == GENERALS_FOLDER_ZH );
    assert( generals_file_kind( "Music.big" ) == (GENERALS_FOLDER_BASE | GENERALS_FOLDER_MUSIC) );
    assert( generals_file_kind( "music.BIG" ) == (GENERALS_FOLDER_BASE | GENERALS_FOLDER_MUSIC) );
    assert( generals_file_kind( "w3d.big" ) == GENERALS_FOLDER_BASE );
    assert( generals_file_kind( "INI.big" ) == GENERALS_FOLDER_BASE );
    assert( generals_file_kind( "Generals.exe" ) == GENERALS_FOLDER_EXE );
    assert( !generals_file_kind( "W3DZH.big.bak" ) && !generals_file_kind( "INI" ) );

    snprintf( root, sizeof(root), "%s/generals.XXXXXX", getenv( "TMPDIR" ) ? getenv( "TMPDIR" ) : "/tmp" );
    assert( mkdtemp( root ) );

    /* R.G. Mechanics: both games in one folder, side by side, with a Mac's
     * ._ files and another game's program beside them. */
    folder( "Pack" );
    folder( "Pack/Command and Conquer Generals Zero Hour" );
    file( "Pack/Command and Conquer Generals Zero Hour/generals.exe" );
    file( "Pack/Command and Conquer Generals Zero Hour/INIZH.big" );
    file( "Pack/Command and Conquer Generals Zero Hour/MusicZH.big" );
    file( "Pack/Command and Conquer Generals Zero Hour/._Music.big" );
    folder( "Pack/Command and Conquer Generals" );
    file( "Pack/Command and Conquer Generals/GENERALS.EXE" );
    file( "Pack/Command and Conquer Generals/ini.big" );
    file( "Pack/Command and Conquer Generals/Music.big" );
    folder( "Pack/Redist" );
    file( "Pack/Redist/generals.exe" );
    folder( "Pack/._Command and Conquer Generals" );
    file( "Pack/._Command and Conquer Generals/generals.exe" );
    file( "Pack/._Command and Conquer Generals/INI.big" );
    file( "Pack/W3D.big" );
    assert( generals_folder_kind( at( "Pack/Command and Conquer Generals Zero Hour" ) ) ==
            (GENERALS_FOLDER_EXE | GENERALS_FOLDER_ZH) );
    assert( generals_is_base( generals_folder_kind( at( "Pack/Command and Conquer Generals" ) ) ) );
    assert( !generals_is_base( generals_folder_kind( at( "Pack/Redist" ) ) ) );
    assert( generals_find_base( at( "Pack/Command and Conquer Generals Zero Hour" ), parent, sizeof(parent),
                                base, sizeof(base), &checked ) );
    assert( !strcmp( parent, at( "Pack" ) ) );
    assert( !strcmp( base, at( "Pack/Command and Conquer Generals" ) ) );
    assert( checked == 2 );

    /* Of two, the first by name; a folder with Zero Hour's archives is not the base game. */
    folder( "Pack/A Generals" );
    file( "Pack/A Generals/generals.exe" );
    file( "Pack/A Generals/W3D.big" );
    file( "Pack/A Generals/gensecZH.big" );
    folder( "Pack/B Generals" );
    file( "Pack/B Generals/generals.exe" );
    file( "Pack/B Generals/W3D.big" );
    assert( find( "Pack/Command and Conquer Generals Zero Hour", base, &checked ) );
    assert( !strcmp( base, at( "Pack/B Generals" ) ) && checked == 4 );

    /* Zero Hour put inside the base game. */
    folder( "Base" );
    file( "Base/generals.exe" );
    file( "Base/Music.big" );
    folder( "Base/Zero Hour" );
    file( "Base/Zero Hour/generals.exe" );
    file( "Base/Zero Hour/INIZH.big" );
    folder( "Base/Zero Hour 2" );
    assert( find( "Base/Zero Hour", base, &checked ) );
    assert( !strcmp( base, at( "Base" ) ) && !checked );

    /* Zero Hour alone. */
    folder( "Alone" );
    folder( "Alone/Zero Hour" );
    file( "Alone/Zero Hour/generals.exe" );
    file( "Alone/Zero Hour/INIZH.big" );
    folder( "Alone/Generals" );
    file( "Alone/Generals/INI.big" );
    assert( generals_find_base( at( "Alone/Zero Hour" ), parent, sizeof(parent), base, sizeof(base), &checked ) == 0 );
    assert( !strcmp( parent, at( "Alone" ) ) && !base[0] && checked == 1 );
    assert( !generals_find_base( "Zero Hour", parent, sizeof(parent), base, sizeof(base), &checked ) );
    assert( !generals_find_base( "/Zero Hour", parent, sizeof(parent), base, sizeof(base), &checked ) );
    assert( !generals_find_base( at( "Pack/Command and Conquer Generals Zero Hour" ), parent, 8, base, sizeof(base), &checked ) );

    /* The installer's form: a trailing backslash, which the game's search needs. */
    assert( generals_install_path( "C:\\Command and Conquer - Generals\\Command and Conquer Generals", out, sizeof(out) ) );
    assert( !strcmp( out, "C:\\Command and Conquer - Generals\\Command and Conquer Generals\\" ) );
    assert( generals_install_path( "C:\\Games\\", out, sizeof(out) ) && !strcmp( out, "C:\\Games\\" ) );
    assert( generals_install_path( "C:\\G", out, 6 ) && !strcmp( out, "C:\\G\\" ) );
    assert( !generals_install_path( "C:\\G", out, 5 ) && !generals_install_path( "", out, sizeof(out) ) );
    assert( generals_install_path( "C:\\G\\", out, 6 ) && !generals_install_path( "C:\\G\\", out, 5 ) );
    assert( launcher_dos_path( "sdmc:/switch/wine/drive_c/Command and Conquer - Generals/Command and Conquer Generals",
                               text, sizeof(text) ) );
    assert( generals_install_path( text, out, sizeof(out) ) );
    assert( !strcmp( out, "C:\\Command and Conquer - Generals\\Command and Conquer Generals\\" ) );

    /* Back to the card, to see whether a path in the registry is still there. */
    assert( generals_card_path( out, base, sizeof(base) ) );
    assert( !strcmp( base, "sdmc:/switch/wine/drive_c/Command and Conquer - Generals/Command and Conquer Generals" ) );
    assert( generals_card_path( "z:\\PC Games\\Generals", base, sizeof(base) ) && !strcmp( base, "sdmc:/PC Games/Generals" ) );
    assert( generals_card_path( "C:\\", base, sizeof(base) ) && !strcmp( base, "sdmc:/switch/wine/drive_c" ) );
    assert( generals_card_path( "Z:\\", base, sizeof(base) ) && !strcmp( base, "sdmc:/" ) );
    assert( !generals_card_path( "D:\\Generals\\", base, sizeof(base) ) );
    assert( !generals_card_path( "C:Generals", base, sizeof(base) ) );
    assert( !generals_card_path( "C:\\Generals", base, 20 ) );

    /* A folder with Cyrillic in its name reaches the registry as UTF-16. */
    assert( generals_utf8_to_utf16( "C:\\\xd0\x98\xd0\xb3\xd1\x80\xd1\x8b\\\xf0\x9f\x98\x80", wide, 64 ) == 10 );
    assert( wide[0] == 'C' && !memcmp( wide + 3, russian, sizeof(russian) ) );
    assert( generals_utf16_to_utf8( wide, 64, text, sizeof(text) ) == 16 );
    assert( !strcmp( text, "C:\\\xd0\x98\xd0\xb3\xd1\x80\xd1\x8b\\\xf0\x9f\x98\x80" ) );
    assert( generals_utf16_to_utf8( wide, 2, text, sizeof(text) ) == 2 && !strcmp( text, "C:" ) );
    assert( generals_utf8_to_utf16( "abc", wide, 4 ) == 3 && generals_utf8_to_utf16( "abc", wide, 3 ) < 0 );
    assert( generals_utf8_to_utf16( "\xd0", wide, 64 ) < 0 && generals_utf8_to_utf16( "\x80", wide, 64 ) < 0 );
    assert( generals_utf16_to_utf8( wide, 64, text, 3 ) < 0 );

    printf( "Generals Zero Hour: base game beside, above, by name, alone; InstallPath form and card paths passed\n" );
    return 0;
}
