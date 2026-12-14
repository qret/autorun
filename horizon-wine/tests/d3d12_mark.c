/* Host test of source/d3d12_mark.h: when a run leaves the Direct3D 12 mark,
 * what the next run does with it, the mark beside the game's settings, its
 * line and the launcher's note. Runs in a scratch folder of TMPDIR. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/d3d12_mark.h"

int main( void )
{
    const char *tmp = getenv( "TMPDIR" );
    char out[1200], path[1024], text[400];
    FILE *file;

    /* Left: Resident Evil 2 under DXVK closed with 1 after the refusal. */
    assert( d3d12_mark_wanted( 1, 1, 1, 1, 0 ) );
    assert( d3d12_mark_wanted( 0xbfffffff, 1, 1, 1, 0 ) );
    assert( !d3d12_mark_wanted( 0, 1, 1, 1, 0 ) );   /* fell back to Direct3D 11 and was quit with 0 */
    assert( !d3d12_mark_wanted( 1, 0, 1, 1, 0 ) );   /* closed for something else */
    assert( !d3d12_mark_wanted( 1, 1, 0, 1, 0 ) );   /* not under Direct3D DXVK */
    assert( !d3d12_mark_wanted( 1, 1, 1, 0, 0 ) );   /* switched off */
    /* Fell back to Direct3D 11 and drew: whatever closed it, not Direct3D 12. */
    assert( !d3d12_mark_wanted( 1, 1, 1, 1, 1 ) );
    /* An exception's code: a crash, not a game that gave up on Direct3D 12. */
    assert( !d3d12_mark_wanted( 0xc0000005, 1, 1, 1, 0 ) );
    assert( !d3d12_mark_wanted( 0xc0000000, 1, 1, 1, 0 ) );
    puts( "a run closed after Direct3D 12 met DXVK's dxgi.dll under DXVK leaves the mark" );

    /* The next run: the mark, the switch, what the settings chose. */
    assert( d3d12_mark_step( 0, 1, 1 ) == D3D12_MARK_NONE );
    assert( d3d12_mark_step( 0, 0, 0 ) == D3D12_MARK_NONE );
    assert( d3d12_mark_step( 1, 1, 1 ) == D3D12_MARK_GO );
    assert( d3d12_mark_step( 1, 0, 1 ) == D3D12_MARK_OFF );
    assert( d3d12_mark_step( 1, 0, 0 ) == D3D12_MARK_OFF );
    assert( d3d12_mark_step( 1, 1, 0 ) == D3D12_MARK_CHOSEN );
    assert( d3d12_mark_setting( NULL ) && d3d12_mark_setting( "1" ) && d3d12_mark_setting( "on" ) );
    assert( !d3d12_mark_setting( "0" ) && !d3d12_mark_setting( "off" ) && !d3d12_mark_setting( "OFF" ) );
    puts( "the mark takes DXVK + VKD3D unless switched off or another renderer is chosen" );

    /* Beside the settings file. */
    assert( d3d12_mark_path( "sdmc:/switch/wine/drive_c/RE2/re2.exe.wine-nx.txt", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/switch/wine/drive_c/RE2/re2.exe.wine-nx-d3d12.txt" ) );
    assert( d3d12_mark_path( "sdmc:/switch/wine/program-settings/0123456789abcdef.wine-nx.txt", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/switch/wine/program-settings/0123456789abcdef.wine-nx-d3d12.txt" ) );
    assert( !d3d12_mark_path( "sdmc:/g/re2.exe", out, sizeof(out) ) && !out[0] );
    assert( !d3d12_mark_path( ".wine-nx.txt", out, sizeof(out) ) && !out[0] );
    assert( !d3d12_mark_path( "sdmc:/g/re2.exe.wine-nx.txt", out, 20 ) && !out[0] );
    puts( "the mark is <base>.wine-nx-d3d12.txt beside the settings file" );

    /* Its line, written and read back. */
    assert( d3d12_mark_text( text, sizeof(text), "re2.exe", 1 ) );
    assert( !strcmp( text, "re2.exe closed with code 0x1 after Wine's d3d12.dll found DXVK's dxgi.dll: Direct3D 12 "
                           "does not start under Direct3D DXVK" ) );
    assert( d3d12_mark_text( text, sizeof(text), NULL, 3 ) && !strncmp( text, "the game closed with code 0x3", 29 ) );
    assert( !d3d12_mark_text( text, 30, "re2.exe", 1 ) );
    assert( tmp && snprintf( path, sizeof(path), "%s/re2.exe.wine-nx-d3d12.txt", tmp ) < (int)sizeof(path) );
    assert( !d3d12_mark_read( path, out, sizeof(out) ) && !out[0] );
    assert( d3d12_mark_text( text, sizeof(text), "re2.exe", 1 ) );
    assert( (file = fopen( path, "w" )) && fprintf( file, "%s\r\n", text ) > 0 && !fclose( file ) );
    assert( d3d12_mark_read( path, out, sizeof(out) ) && !strcmp( out, text ) );
    assert( (file = fopen( path, "w" )) && !fclose( file ) );
    assert( d3d12_mark_read( path, out, sizeof(out) ) && !out[0] );
    puts( "the mark's line says why and is read back without its line end" );

    /* The launcher's note. */
    assert( d3d12_mark_note( out, sizeof(out), "re2.exe" ) );
    assert( !strncmp( out, "re2.exe needs Direct3D 12, which Direct3D DXVK does not give.", 61 ) );
    assert( strstr( out, "runs it with DXVK + VKD3D" ) && strstr( out, "decides again" ) );
    assert( !d3d12_mark_note( out, 40, "re2.exe" ) );
    puts( "the note says the next start takes DXVK + VKD3D" );
    puts( "Direct3D 12 mark test passed" );
    return 0;
}
