/* Host test of source/fex_window_tally.h: the old kernel's FPU windows by
 * thread, one line every 10 s when there were any. */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "../source/fex_window_tally.h"

#define S(n) ((uint64_t)(n) * FEX_TALLY_TICKS)

static struct fex_window_tally tally;

static void *hits( void *arg )
{
    unsigned int tid = (unsigned int)(size_t)arg, i;

    for (i = 0; i < 10000; i++) fex_tally_add( &tally, tid, i & 1, 1 );
    return NULL;
}

int main( void )
{
    static struct fex_window_tally empty;
    char line[512];
    pthread_t threads[4];
    unsigned int i;

    /* The first look starts the period and says nothing; what came before
     * goes in the first line. */
    fex_tally_add( &tally, 0x04, 0, 1 );
    assert( !fex_tally_summary( &tally, S(1000), line, sizeof(line) ) );
    assert( !fex_tally_summary( &tally, S(1005), line, sizeof(line) ) );
    assert( fex_tally_summary( &tally, S(1010), line, sizeof(line) ) && strstr( line, "n=1 by tid: 0004 x1;" ) );

    /* Queen's Domain: the main thread and the descriptor thread hit; a resume
     * of the main thread reloaded once. */
    tally = empty;
    assert( !fex_tally_summary( &tally, S(1000), line, sizeof(line) ) );
    fex_tally_add( &tally, 0x04, 0, 1 );
    fex_tally_add( &tally, 0x04, 0, 1 );
    fex_tally_add( &tally, 0xc4, 0, 1 );
    fex_tally_resume( &tally, 0x04, 0 );
    fex_tally_reloads( &tally, 1 );
    fex_tally_resume( &tally, 0xc4, 1 );
    fex_tally_reloads( &tally, 1 );
    assert( !fex_tally_summary( &tally, S(1009), line, sizeof(line) ) );
    assert( fex_tally_summary( &tally, S(1010), line, sizeof(line) ) );
    puts( line );
    assert( !strcmp( line, "[EXC] FPU windows in the last 10 s: A (a fault's entry) n=3 by tid: 0004 x2 00c4 x1; "
                           "B (a resume's reload) n=1 by tid: 0004 x1" ) );
    /* Once a period, only with windows. */
    assert( !fex_tally_summary( &tally, S(1011), line, sizeof(line) ) );
    assert( !fex_tally_summary( &tally, S(1025), line, sizeof(line) ) );
    fex_tally_add( &tally, 0x28, 0, 1 );
    assert( !fex_tally_summary( &tally, S(1030), line, sizeof(line) ) );
    assert( fex_tally_summary( &tally, S(1035), line, sizeof(line) ) );
    assert( !strcmp( line, "[EXC] FPU windows in the last 10 s: A (a fault's entry) n=1 by tid: 0028 x1; "
                           "B (a resume's reload) n=0 by tid:" ) );
    puts( "the windows said by thread once in 10 s, and only when there were any" );

    /* A reload before any resume is nobody's; more threads than the table are others. */
    tally = empty;
    assert( !fex_tally_summary( &tally, S(1), line, sizeof(line) ) );
    fex_tally_reloads( &tally, 2 );
    for (i = 0; i < FEX_TALLY_THREADS + 2; i++) fex_tally_add( &tally, 0x100 + i, 0, 1 );
    assert( fex_tally_summary( &tally, S(11), line, sizeof(line) ) );
    assert( strstr( line, " A (a fault's entry) n=18 by tid: 0100 x1 " ) && strstr( line, " 010f x1 others x2;" ) );
    assert( strstr( line, "B (a resume's reload) n=2 by tid: others x2" ) && strlen( line ) < sizeof(line) - 1 );
    /* The table is free again for the next threads. */
    fex_tally_add( &tally, 0x200, 0, 1 );
    assert( fex_tally_summary( &tally, S(21), line, sizeof(line) ) && strstr( line, "by tid: 0200 x1;" ) );
    puts( "a reload before any resume and threads past the table counted as others" );

    /* A short line is cut, not overrun. */
    tally = empty;
    assert( !fex_tally_summary( &tally, S(1), line, 40 ) );
    fex_tally_add( &tally, 0x04, 0, 1 );
    memset( line, 'z', sizeof(line) );
    assert( fex_tally_summary( &tally, S(11), line, 40 ) && strlen( line ) == 39 && line[41] == 'z' );

    /* Threads at once: every hit counted. */
    tally = empty;
    assert( !fex_tally_summary( &tally, S(1), line, sizeof(line) ) );
    for (i = 0; i < 4; i++) pthread_create( &threads[i], NULL, hits, (void *)(size_t)(0x10 + i) );
    for (i = 0; i < 4; i++) pthread_join( threads[i], NULL );
    assert( tally.a_total == 20000 && tally.b_total == 20000 );
    assert( fex_tally_summary( &tally, S(11), line, sizeof(line) ) );
    assert( strstr( line, "0010 x5000" ) && strstr( line, "0013 x5000" ) && strstr( line, "n=20000" ) );
    puts( "four threads at once: every window counted" );
    puts( "FPU window tally passed" );
    return 0;
}
