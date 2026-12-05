/* Host test for the lines logged before a program's own log opens
 * (horizon-wine/source/early_log.h). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/early_log.h"

static struct early_log early;

static void keep( const char *line )
{
    early_log_keep( &early, line, strlen( line ) );
}

/* What early_log_write puts into a file, NUL-terminated in out. */
static size_t written( char *out, size_t size, FILE *file )
{
    size_t got;

    fflush( file );
    rewind( file );
    got = fread( out, 1, size - 1, file );
    out[got] = 0;
    return got;
}

int main( void )
{
    static char out[EARLY_LOG_SIZE * 2], line[64];
    FILE *file = tmpfile();
    unsigned int i, first;

    assert( file );
    /* What main says before the game's log: there, in order, first. */
    keep( "[BUILD] V71 from main\n" );
    keep( "[NVK] freed GPU buffers kept for reuse: 32 MB (NOUVEAU_HORIZON_BO_CACHE_MB)\n" );
    keep( "[NXINPUT] screen-fit: off (default)\n" );
    early_log_write( &early, file );
    fputs( "[LOG] this run is kept in Mewgenics.log\n", file );
    written( out, sizeof(out), file );
    assert( !strcmp( out, "[BUILD] V71 from main\n"
                          "[NVK] freed GPU buffers kept for reuse: 32 MB (NOUVEAU_HORIZON_BO_CACHE_MB)\n"
                          "[NXINPUT] screen-fit: off (default)\n"
                          "[LOG] this run is kept in Mewgenics.log\n" ) );
    /* Once written, nothing more is kept or written again. */
    keep( "[LATE] after the game's log\n" );
    assert( !early.used );
    early_log_write( &early, file );
    written( out, sizeof(out), file );
    assert( !strstr( out, "[LATE]" ) && strstr( out, "[BUILD]" ) == out && !strstr( out + 1, "[BUILD]" ) );
    fclose( file );
    puts( "early log: kept in order, written once at the top of the program's log passed" );

    /* More than fits: the oldest whole lines go, counted, the newest stay. */
    memset( &early, 0, sizeof(early) );
    file = tmpfile();
    assert( file );
    for (i = 0; i < 4000; i++)
    {
        snprintf( line, sizeof(line), "[LINE] %05u of the launcher and main\n", i );
        keep( line );
        assert( early.used <= EARLY_LOG_SIZE );
    }
    early_log_write( &early, file );
    written( out, sizeof(out), file );
    assert( sscanf( out, "[LOG] %u lines before these are only in autorun_runtime.log\n", &first ) == 1 );
    assert( first > 0 && first < 4000 );
    snprintf( line, sizeof(line), "\n[LINE] %05u of the launcher and main\n", first );
    assert( strstr( out, line ) && strstr( out, line ) == strchr( out, '\n' ) );
    assert( strstr( out, "[LINE] 03999 of the launcher and main\n" ) );
    assert( out[strlen( out ) - 1] == '\n' );
    fclose( file );
    /* A log that did not open: nothing kept from then on either. */
    memset( &early, 0, sizeof(early) );
    keep( "[BUILD] V71\n" );
    early_log_write( &early, NULL );
    keep( "[LATE]\n" );
    assert( !early.used && early.written );
    puts( "early log: oldest lines given up for the newest and counted, none kept after passed" );
    return 0;
}
