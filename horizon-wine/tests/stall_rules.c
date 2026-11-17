/* Host test for the stall watch's rules (source/stall_rules.h): frames drawn
 * while nothing is read, and the end of a run after a crash in native code. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "stall_rules.h"

/* Runs a program for `seconds`, looking every 5 as the watch does: frames go
 * up by `fps` a second throughout, reads stop at `reads_until`. Returns the
 * number of reports and keeps the quiet seconds of each. */
static unsigned int run( struct stall_reads *s, unsigned int start, unsigned int seconds, unsigned int fps,
                         unsigned int reads_until, unsigned int *at, unsigned int *quiet, unsigned int max )
{
    unsigned int t, n = 0, frames = 0, io = 0, still;

    for (t = start; t < start + seconds; t += 5)
    {
        frames += fps * 5;
        if (t < reads_until) io += 7;
        if ((still = stall_reads_step( s, t, 5, frames, io )) && n < max)
        {
            at[n] = t;
            quiet[n++] = still;
        }
    }
    return n;
}

int main(void)
{
    struct stall_reads s;
    struct stall_crash c;
    unsigned int at[16], quiet[16], n;
    char note[400];

    /* Mafia II: the loading screen at 60 frames a second, nothing read after
     * 239 s (its log ends at 611 s; here it runs on). Said at 30 s of quiet,
     * then 120, then 480: three times, with the gaps growing, then no more. */
    memset( &s, 0, sizeof(s) );
    n = run( &s, 0, 3600, 60, 240, at, quiet, 16 );
    assert( n == 3 );
    assert( quiet[0] == 30 && quiet[1] == 120 && quiet[2] == 480 );
    assert( at[0] == 265 && at[1] == 355 && at[2] == 715 );

    /* Reads coming back start a new stretch, which may speak again. */
    memset( &s, 0, sizeof(s) );
    n = run( &s, 0, 200, 60, 100, at, quiet, 16 );
    assert( n == 1 && quiet[0] == 30 );
    {
        unsigned int frames = 99999, io = 5, t;

        for (t = 200; t < 205; t += 5) stall_reads_step( &s, t, 5, frames += 300, ++io );
        for (n = 0; t < 260; t += 5) if (stall_reads_step( &s, t, 5, frames += 300, io )) n++;
        assert( n == 1 );
    }

    /* Frames that stop are the other watch's: no report, and the count
     * starts again when they come back. */
    memset( &s, 0, sizeof(s) );
    {
        unsigned int t, io = 0, frames = 0, said = 0;

        for (t = 0; t < 100; t += 5) stall_reads_step( &s, t, 5, frames += 300, io += 3 );
        for (; t < 200; t += 5) said += !!stall_reads_step( &s, t, 5, frames, io );
        assert( !said );
        for (; t < 225; t += 5) said += !!stall_reads_step( &s, t, 5, frames += 300, io );
        assert( !said );
        for (; t < 235; t += 5) said += !!stall_reads_step( &s, t, 5, frames += 300, io );
        assert( said == 1 );
    }

    /* Not in the first minute of a program, even quiet from the start. */
    memset( &s, 0, sizeof(s) );
    {
        unsigned int t, io = 0, frames = 0, first = 0;

        stall_reads_step( &s, 0, 5, 0, 0 );
        stall_reads_step( &s, 5, 5, 10, 4 );
        for (t = 10; t < 200 && !first; t += 5)
            if (stall_reads_step( &s, t, 5, frames += 300, 4 )) first = t;
        (void)io;
        assert( first >= STALL_READS_START );
    }

    /* A program that has read nothing yet (frames from the launcher's last
     * screen, or a game drawing before its first file) says nothing. */
    memset( &s, 0, sizeof(s) );
    n = run( &s, 0, 600, 60, 0, at, quiet, 16 );
    assert( n == 0 );

    /* A menu left standing, with reads starting and stopping all evening:
     * the run as a whole says no more than STALL_READS_MAX_RUN times. */
    memset( &s, 0, sizeof(s) );
    {
        unsigned int t, io = 0, frames = 0, said = 0;

        for (t = 0; t < 4 * 3600; t += 5)
        {
            if (t % 600 < 5) io++;
            said += !!stall_reads_step( &s, t, 5, frames += 300, io );
        }
        assert( said == STALL_READS_MAX_RUN );
    }

    /* A crash: the note and the quit are asked for once; while the threads are
     * on their way out nothing more, unless they do not get there. */
    memset( &c, 0, sizeof(c) );
    assert( stall_crash_step( &c, 1, 0, 0, 0 ) == STALL_CRASH_WAIT );
    assert( stall_crash_step( &c, 1, 1, 0, 0 ) == STALL_CRASH_ASK_QUIT );
    assert( stall_crash_step( &c, 1, 1, 1, 0 ) == STALL_CRASH_WAIT );
    {
        unsigned int t;

        for (t = 2; t < STALL_CRASH_STOP; t++) assert( stall_crash_step( &c, 1, 1, 1, 0 ) == STALL_CRASH_WAIT );
        assert( stall_crash_step( &c, 1, 1, 1, 0 ) == STALL_CRASH_CLOSE );
        assert( stall_crash_step( &c, 1, 1, 1, 0 ) == STALL_CRASH_WAIT );
    }
    /* They stopped and are being let go: the way back gets its minute. */
    memset( &c, 0, sizeof(c) );
    assert( stall_crash_step( &c, 1, 1, 0, 0 ) == STALL_CRASH_ASK_QUIT );
    {
        unsigned int t;

        for (t = 1; t < STALL_CRASH_GONE; t++) assert( stall_crash_step( &c, 1, 1, 1, 1 ) == STALL_CRASH_WAIT );
        assert( stall_crash_step( &c, 1, 1, 1, 1 ) == STALL_CRASH_CLOSE );
    }
    /* Not every thread stopped and the quit was taken back: close at once. */
    memset( &c, 0, sizeof(c) );
    assert( stall_crash_step( &c, 1, 1, 0, 0 ) == STALL_CRASH_ASK_QUIT );
    assert( stall_crash_step( &c, 1, 1, 1, 0 ) == STALL_CRASH_WAIT );
    assert( stall_crash_step( &c, 1, 1, 0, 0 ) == STALL_CRASH_CLOSE );

    /* Styx's [MEMUSE] before its shader compiler crashed: the reserve had been
     * given back, 317 MB free in pieces. Mafia II's 493 MB with nothing
     * refused is not "out of memory". */
    assert( stall_crash_memory_low( 0, 1, 317, 160, 1 ) == STALL_CRASH_MEMORY_OUT );
    assert( stall_crash_memory_low( 3, 0, 900, 500, 1 ) == STALL_CRASH_MEMORY_OUT );
    assert( stall_crash_memory_low( 0, 1, 900, 500, 1 ) == STALL_CRASH_MEMORY_OUT );
    assert( stall_crash_memory_low( 15631, 0, 135, 67, 1 ) == STALL_CRASH_MEMORY_OUT );
    assert( stall_crash_memory_low( 0, 0, 900, 500, 0 ) == STALL_CRASH_MEMORY_SUFFICIENT );
    assert( stall_crash_memory_low( 2, 0, 0, 0, 0 ) == STALL_CRASH_MEMORY_OUT );
    /* Little free with nothing refused is low, not out: No I'm Not A Human's
     * 381 MB, 136 in one piece, when DXVK had kept to its own 1024 MB limit
     * and a piece under 64 MB. */
    assert( stall_crash_memory_low( 0, 0, 381, 136, 1 ) == STALL_CRASH_MEMORY_LOW );
    assert( stall_crash_memory_low( 0, 0, 317, 160, 1 ) == STALL_CRASH_MEMORY_LOW );
    assert( stall_crash_memory_low( 0, 0, 900, 40, 1 ) == STALL_CRASH_MEMORY_LOW );
    assert( stall_crash_memory_low( 0, 0, 384, 64, 1 ) == STALL_CRASH_MEMORY_SUFFICIENT );
    assert( stall_crash_memory_low( 0, 0, 493, 454, 1 ) == STALL_CRASH_MEMORY_SUFFICIENT );
    assert( stall_crash_memory_low( 0, 0, 0, 0, 0 ) == STALL_CRASH_MEMORY_SUFFICIENT );

    stall_crash_note( note, sizeof(note), "StyxGame.exe", 0xc0000005, STALL_CRASH_MEMORY_OUT, 317, 160 );
    assert( strstr( note, "StyxGame.exe stopped" ) && strstr( note, "c0000005" ) &&
            strstr( note, "memory ran out (317 MB free, largest piece 160 MB)" ) );
    stall_crash_note( note, sizeof(note), "NoImNotAHuman.exe", 0xc00000e8, STALL_CRASH_MEMORY_LOW, 381, 136 );
    assert( strstr( note, "NoImNotAHuman.exe stopped" ) && strstr( note, "c00000e8" ) &&
            strstr( note, "Memory was low (381 MB free, largest piece 136 MB), but none was refused" ) &&
            !strstr( note, "ran out" ) && !strstr( note, "Lower the game's" ) );
    stall_crash_note( note, sizeof(note), "Mafia2.exe", 0xc0000005, STALL_CRASH_MEMORY_SUFFICIENT, 493, 454 );
    assert( strstr( note, "Mafia2.exe stopped" ) && !strstr( note, "emory" ) );
    puts( "Stall watch: frames without reads said 3 times with growing gaps, not in a menu for ever; "
          "a crash ends the run or closes it; memory verdicts passed" );
    return 0;
}
