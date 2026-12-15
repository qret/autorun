/* Host test of source/low_memory.h: when a run has run out of memory, what
 * the next run does with the mark, the mark beside the game's settings, and
 * the 32 MB chunks of our DXVK. The counts are those of players' logs.
 * Runs in a scratch folder of TMPDIR. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/low_memory.h"

int main( void )
{
    const char *tmp = getenv( "TMPDIR" );
    char out[1200], path[1024], text[400];
    FILE *file;

    /* Ran out: lines of refusals ([MEMSHORT]), heap refusals, the reserve
     * given back, a crash said to be for memory. */
    assert( low_memory_ran_out( 5, 157625, 1, 1 ) );   /* Fallout 4 */
    assert( low_memory_ran_out( 4, 65897, 1, 0 ) );    /* Fallout 4: closed by itself */
    assert( low_memory_ran_out( 6, 88985, 0, 1 ) );    /* Resident Evil 2 */
    assert( low_memory_ran_out( 8, 22517, 1, 0 ) );    /* Replaced */
    assert( low_memory_ran_out( 3, 0, 1, 0 ) );        /* refused, and only the reserve saved the heap */
    assert( low_memory_ran_out( 0, 5, 0, 1 ) );        /* a crash the heap's refusals came before */
    assert( !low_memory_ran_out( 0, 0, 1, 0 ) );       /* Queen's Domain, 13.12: the reserve, nothing refused */
    assert( !low_memory_ran_out( 0, 2, 1, 0 ) );       /* Resident Evil 2 on its profile */
    assert( !low_memory_ran_out( 1, 0, 0, 0 ) );       /* a reservation refused, the heap fine (DmC) */
    assert( !low_memory_ran_out( 0, 0, 1, 1 ) );       /* a crash with the reserve given back only */
    assert( !low_memory_ran_out( 0, 0, 0, 0 ) );
    puts( "a run has run out when refusals came with the heap's own, or a crash with them" );

    /* The mark only when the graphics are a notable part of it: all of the
     * program's Vulkan memory at the moment, against its lowest of the last
     * minute (samples every 10 s). */
    {
        const unsigned int fallout4[] = { 505, 505, 505, 505, 505, 505 };    /* before the load */
        const unsigned int queens[] = { 521, 521, 529, 529, 529, 529 };      /* QueensDomain */
        const unsigned int re2[] = { 899, 1053, 1053, 1053, 1126, 1126 };    /* RE2 */
        const unsigned int late[] = { 900, 700, 600, 500, 400, 300, 10 };    /* the seventh is not kept */

        assert( low_memory_vulkan_lowest( fallout4, 6, 761 ) == 505 );
        assert( low_memory_graphics( 761, low_memory_vulkan_lowest( fallout4, 6, 761 ), 0 ) ==
                LOW_MEMORY_GRAPHICS_GROWING );                                /* a chunk of 256 MB as the load began */
        assert( low_memory_graphics( 1126, low_memory_vulkan_lowest( re2, 6, 1126 ), 0 ) == LOW_MEMORY_GRAPHICS_LARGE );
        assert( low_memory_graphics( 1510, 1510, 0 ) == LOW_MEMORY_GRAPHICS_LARGE );
        assert( low_memory_graphics( 768, 768, 0 ) == LOW_MEMORY_GRAPHICS_LARGE );
        assert( low_memory_graphics( 529, low_memory_vulkan_lowest( queens, 6, 529 ), 0 ) == LOW_MEMORY_GRAPHICS_SMALL );
        assert( low_memory_graphics( 529, low_memory_vulkan_lowest( queens, 6, 529 ), 1 ) == LOW_MEMORY_GRAPHICS_ALWAYS );
        assert( low_memory_graphics( 767, 640, 0 ) == LOW_MEMORY_GRAPHICS_SMALL );    /* 127 more */
        assert( low_memory_graphics( 767, 639, 0 ) == LOW_MEMORY_GRAPHICS_GROWING );  /* 128 more */
        assert( low_memory_graphics( 300, 700, 0 ) == LOW_MEMORY_GRAPHICS_SMALL );    /* it fell */
        assert( low_memory_graphics( 0, 0, 0 ) == LOW_MEMORY_GRAPHICS_SMALL );
        assert( low_memory_vulkan_lowest( fallout4, 0, 761 ) == 761 );                /* no sample yet */
        assert( low_memory_vulkan_lowest( late, 7, 800 ) == 300 );
        assert( low_memory_vulkan_lowest( queens, 6, 100 ) == 100 );
        assert( low_memory_setting_always( "always" ) && low_memory_setting_always( "ALWAYS" ) );
        assert( !low_memory_setting_always( "1" ) && !low_memory_setting_always( NULL ) );
        assert( low_memory_setting( "always" ) );
    }
    puts( "the mark when Vulkan holds 768 MB or grew 128 MB in a minute: Fallout 4 and RE2 yes, Queen's Domain no" );

    /* The step: the mark, the switches, the profile, the card. */
    assert( low_memory_step( 0, 1, 1, 0, 1 ) == LOW_MEMORY_NONE );
    assert( low_memory_step( 0, 0, 0, 1, 0 ) == LOW_MEMORY_NONE );
    assert( low_memory_step( 1, 1, 1, 0, 1 ) == LOW_MEMORY_GO );
    assert( low_memory_step( 1, 0, 1, 0, 1 ) == LOW_MEMORY_OFF );
    assert( low_memory_step( 1, 0, 0, 1, 0 ) == LOW_MEMORY_OFF );
    assert( low_memory_step( 1, 1, 0, 0, 1 ) == LOW_MEMORY_GAME_FIX );
    assert( low_memory_step( 1, 1, 0, 1, 1 ) == LOW_MEMORY_GAME_FIX );
    assert( low_memory_step( 1, 1, 1, 1, 1 ) == LOW_MEMORY_PROFILE );
    assert( low_memory_step( 1, 1, 1, 1, 0 ) == LOW_MEMORY_PROFILE );
    assert( low_memory_step( 1, 1, 1, 0, 0 ) == LOW_MEMORY_NOT_ON_CARD );
    /* A 64-bit game only (low_memory_machine_taken). */
    assert( low_memory_machine_taken( 0x8664 ) );
    assert( !low_memory_machine_taken( 0x14c ) );
    assert( !low_memory_machine_taken( 0 ) );
    puts( "a mark is taken unless switched off, a profile has it, or our DXVK is not on the card" );

    /* The DXVK over the game's choice, as the start takes it (runtime.c:
     * runtime_profile_dxvk, then runtime_low_memory_dxvk), which the
     * prebuild foresees: FlipWitch, 64-bit, marked, 3.1.1-autorun over 3.2.1
     * */
    assert( low_memory_dxvk_over( 0, 1, 0, 1, 1, 0x8664, 1 ) == LOW_MEMORY_OVER_MARK );
    assert( low_memory_dxvk_over( 0, 1, 1, 1, 1, 0x8664, 1 ) == LOW_MEMORY_OVER_PROFILE );   /* Replaced */
    assert( low_memory_dxvk_over( 0, 1, 1, 0, 1, 0x14c, 0 ) == LOW_MEMORY_OVER_PROFILE );
    assert( low_memory_dxvk_over( 1, 1, 1, 1, 1, 0x8664, 1 ) == LOW_MEMORY_OVER_NONE );      /* RE2 on VKD3D */
    assert( low_memory_dxvk_over( 0, 0, 1, 1, 1, 0x8664, 1 ) == LOW_MEMORY_OVER_NONE );      /* game-fix=0 */
    assert( low_memory_dxvk_over( 0, 1, 0, 1, 1, 0x14c, 1 ) == LOW_MEMORY_OVER_NONE );       /* DmC, 32-bit */
    assert( low_memory_dxvk_over( 0, 1, 0, 1, 0, 0x8664, 1 ) == LOW_MEMORY_OVER_NONE );      /* low-memory=0 */
    assert( low_memory_dxvk_over( 0, 1, 0, 1, 1, 0x8664, 0 ) == LOW_MEMORY_OVER_NONE );      /* not on the card */
    assert( low_memory_dxvk_over( 0, 1, 0, 0, 1, 0x8664, 1 ) == LOW_MEMORY_OVER_NONE );
    /* Every case against the start's two steps written out as runtime.c
     * takes them. */
    {
        unsigned bits;

        for (bits = 0; bits < 128; bits++)
        {
            int vkd3d = bits & 1, game_fix = !!(bits & 2), profile_on_card = !!(bits & 4), marked = !!(bits & 8);
            int enabled = !!(bits & 16), installed = !!(bits & 32);
            unsigned machine = bits & 64 ? 0x8664 : 0x14c;
            int taken = 0, want = LOW_MEMORY_OVER_NONE;

            /* runtime_profile_dxvk */
            if (!vkd3d && game_fix && profile_on_card)
            {
                taken = 1;
                want = LOW_MEMORY_OVER_PROFILE;
            }
            /* runtime_low_memory_dxvk */
            if (!(marked && vkd3d) &&
                !(marked && enabled && game_fix && !taken && !low_memory_machine_taken( machine )) &&
                low_memory_step( marked, enabled, game_fix, taken, installed ) == LOW_MEMORY_GO)
                want = LOW_MEMORY_OVER_MARK;
            assert( low_memory_dxvk_over( vkd3d, game_fix, profile_on_card, marked, enabled, machine, installed ) == want );
        }
    }
    puts( "the DXVK over the game's choice is the start's: a profile's, else the mark's for a 64-bit game" );

    /* The setting: on unless 0 or off. */
    assert( low_memory_setting( NULL ) );
    assert( low_memory_setting( "1" ) && low_memory_setting( "on" ) );
    assert( !low_memory_setting( "0" ) && !low_memory_setting( "off" ) && !low_memory_setting( "OFF" ) );

    /* The mark beside the settings file. */
    assert( low_memory_mark_path( "sdmc:/Games/Fallout 4/Fallout4.exe.wine-nx.txt", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/Games/Fallout 4/Fallout4.exe.wine-nx-lowmem.txt" ) );
    assert( low_memory_mark_path( "sdmc:/switch/wine/program-settings/0123456789abcdef.wine-nx.txt", out, sizeof(out) ) );
    assert( !strcmp( out, "sdmc:/switch/wine/program-settings/0123456789abcdef.wine-nx-lowmem.txt" ) );
    assert( !low_memory_mark_path( "sdmc:/Games/re2/re2.exe", out, sizeof(out) ) && !out[0] );
    assert( !low_memory_mark_path( ".wine-nx.txt", out, sizeof(out) ) && !out[0] );
    assert( !low_memory_mark_path( "sdmc:/Games/re2/re2.exe.wine-nx.txt", out, 20 ) && !out[0] );
    puts( "the mark is <base>.wine-nx-lowmem.txt beside the settings file" );

    /* Its line, written and read back as the runtime does. */
    assert( low_memory_mark_text( text, sizeof(text), 5, 157625, 1, 1, 0 ) );
    assert( !strcmp( text, "memory ran out: 5 refusal line(s), 157625 heap allocation(s) refused, "
                           "the 192 MB reserve given back 1 time(s), then a crash" ) );
    assert( low_memory_mark_text( text, sizeof(text), 4, 65897, 1, 0, 1 ) );
    assert( strstr( text, "already on DXVK 3.1.1-autorun with smaller textures" ) && !strstr( text, "crash" ) );
    assert( !low_memory_mark_text( text, 40, 4, 65897, 1, 0, 1 ) );
    assert( tmp && snprintf( path, sizeof(path), "%s/Fallout4.exe.wine-nx-lowmem.txt", tmp ) < (int)sizeof(path) );
    assert( !low_memory_mark_read( path, out, sizeof(out) ) && !out[0] );
    assert( (file = fopen( path, "w" )) && fprintf( file, "%s\r\n", text ) > 0 && !fclose( file ) );
    assert( low_memory_mark_read( path, out, sizeof(out) ) && !strcmp( out, text ) );
    assert( (file = fopen( path, "w" )) && !fclose( file ) );
    assert( low_memory_mark_read( path, out, sizeof(out) ) && !out[0] );
    puts( "the mark's line says what ran out and is read back without its line end" );

    /* Our builds: the official release's number and -autorun. */
    assert( low_memory_own_dxvk( 1, "3.1.1-autorun" ) );
    assert( low_memory_own_dxvk( 1, "3.2-autorun" ) );
    assert( !low_memory_own_dxvk( 0, "1.14.1-autorun" ) );   /* Sarek's rebuild: no memory options */
    assert( !low_memory_own_dxvk( 1, "3.1.1" ) );
    assert( !low_memory_own_dxvk( 1, "2.6.2-20250506" ) );
    assert( !low_memory_own_dxvk( 1, "3.1.1-autorunx" ) );
    assert( !low_memory_own_dxvk( 1, "-autorun" ) );
    assert( !low_memory_own_dxvk( 1, "" ) && !low_memory_own_dxvk( 1, NULL ) );

    /* A line that sets an option, at the start of a line. */
    assert( low_memory_conf_sets( "dxvk.maxChunkSize = 32\n", "dxvk.maxChunkSize" ) );
    assert( low_memory_conf_sets( "  dxvk.maxChunkSize=0", "dxvk.maxChunkSize" ) );
    assert( low_memory_conf_sets( "dxgi.maxFrameRate = 30\n\tdxvk.maxChunkSize = 8\n", "dxvk.maxChunkSize" ) );
    assert( !low_memory_conf_sets( "dxvk.maxChunkSizeLimit = 1\n", "dxvk.maxChunkSize" ) );
    assert( !low_memory_conf_sets( "# dxvk.maxChunkSize = 1\n", "dxvk.maxChunkSize" ) );
    assert( !low_memory_conf_sets( "d3d11.x = dxvk.maxChunkSize\n", "dxvk.maxChunkSize" ) );
    assert( !low_memory_conf_sets( "dxvk.maxChunkSize\n", "dxvk.maxChunkSize" ) );
    assert( !low_memory_conf_sets( "", "dxvk.maxChunkSize" ) );

    /* 32 MB chunks for every game on our build whose lines choose none. */
    assert( low_memory_chunk_wanted( 1, "3.1.1-autorun", "dxgi.maxFrameRate = 30\n" ) );
    assert( low_memory_chunk_wanted( 1, "3.1.1-autorun", "" ) );
    assert( !low_memory_chunk_wanted( 1, "3.1.1-autorun", LOW_MEMORY_DXVK_CONF ) );
    assert( !low_memory_chunk_wanted( 1, "3.1.1-autorun", "dxvk.maxChunkSize = 64\n" ) );
    assert( !low_memory_chunk_wanted( 0, "1.14.1-autorun", "" ) );
    assert( !low_memory_chunk_wanted( 1, "2.7.1", "" ) );
    assert( low_memory_conf_sets( LOW_MEMORY_CHUNK_LINE, LOW_MEMORY_CHUNK_OPTION ) );
    assert( strstr( LOW_MEMORY_DXVK_CONF, LOW_MEMORY_CHUNK_LINE ) );
    assert( !strcmp( LOW_MEMORY_CHUNK_LINE, "dxvk.maxChunkSize = 32\n" ) );
    puts( "our DXVK gets chunks of 32 MB unless a line before chose a size" );
    puts( "low memory test passed" );
    return 0;
}
