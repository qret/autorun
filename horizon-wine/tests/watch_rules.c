/* Host test for the watch file's rules (source/watch_rules.h): the ring of
 * records, the record's line, who holds a lock and since when, the flusher's
 * bounded hold on log_mutex and when the watch says more than its record. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "watch_rules.h"

#define S 19200000ull   /* the console's ticks a second */

static int is_record( const char *r, size_t size )
{
    size_t i;

    if (r[size - 1] != '\n') return 0;
    for (i = 0; i < size - 1; i++) if (r[i] == '\n' || !r[i]) return 0;
    return 1;
}

int main(void)
{
    char record[WATCH_RECORD_SIZE + 8], big[WATCH_RECORD_SIZE * 2];
    unsigned long long seq;
    unsigned int seen[WATCH_RECORDS] = { 0 }, i;

    /* The ring: 64 records of 256 bytes, the 65th over the first, all inside
     * the records' part of the file, before the report's. */
    assert( WATCH_FILE_SIZE == WATCH_RING_SIZE + WATCH_DUMP_SIZE && WATCH_RING_SIZE == 64 * 256 );
    for (seq = 0; seq < 3 * WATCH_RECORDS; seq++)
    {
        unsigned int at = watch_record_offset( seq );

        assert( at % WATCH_RECORD_SIZE == 0 && at + WATCH_RECORD_SIZE <= WATCH_RING_SIZE );
        seen[at / WATCH_RECORD_SIZE]++;
    }
    for (i = 0; i < WATCH_RECORDS; i++) assert( seen[i] == 3 );
    assert( watch_record_offset( 64 ) == 0 && watch_record_offset( 65 ) == 256 && watch_record_offset( 63 ) == 63 * 256 );
    assert( watch_record_offset( 4000000000ull * 64 + 5 ) == 5 * 256 );

    /* A record: padded, one line, a longer text cut; over a longer one it
     * leaves nothing of it. */
    memset( record, 'x', sizeof(record) );
    watch_pad( record, WATCH_RECORD_SIZE, "#000001 t=5 W" );
    assert( is_record( record, WATCH_RECORD_SIZE ) && record[WATCH_RECORD_SIZE] == 'x' );
    assert( !memcmp( record, "#000001 t=5 W ", 14 ) && record[WATCH_RECORD_SIZE - 2] == ' ' );
    memset( big, 'y', sizeof(big) );
    big[sizeof(big) - 1] = 0;
    watch_pad( record, WATCH_RECORD_SIZE, big );
    assert( is_record( record, WATCH_RECORD_SIZE ) && record[WATCH_RECORD_SIZE - 2] == 'y' );
    strcpy( record, "in place" );
    watch_pad( record, WATCH_RECORD_SIZE, record );
    assert( is_record( record, WATCH_RECORD_SIZE ) && !memcmp( record, "in place ", 9 ) );

    /* The mutex word: the owner's handle, the waiters' bit apart. */
    assert( watch_mutex_owner( 0 ) == 0 && watch_mutex_owner( 0x1a3 ) == 0x1a3 );
    assert( watch_mutex_owner( 0x1a3 | WATCH_MUTEX_WAITERS ) == 0x1a3 );

    /* Since when. Free: nothing. The flusher (0x10) takes it at 99 s and
     * notes so; looks at 100, 105, 110 s say since 99, exactly. */
    {
        struct watch_held h;
        int exact;

        memset( &h, 0, sizeof(h) );
        assert( watch_held_since( &h, 0, 0, 0, 95 * S, &exact ) == 95 * S && !exact );
        assert( watch_held_since( &h, 0x10, 0x10, 99 * S, 100 * S, &exact ) == 99 * S && exact );
        assert( watch_held_since( &h, 0x10 | WATCH_MUTEX_WAITERS, 0x10, 99 * S, 110 * S, &exact ) == 99 * S && exact );
        /* Another (0x20) takes it without noting: at least since this look. */
        assert( watch_held_since( &h, 0x20, 0x10, 99 * S, 115 * S, &exact ) == 115 * S && !exact );
        assert( watch_held_since( &h, 0x20, 0x10, 99 * S, 120 * S, &exact ) == 115 * S && !exact );
        /* The flusher has it again, without a new note: its old note (99 s)
         * is from before the last look that saw 0x20, not this hold. */
        assert( watch_held_since( &h, 0x10, 0x10, 99 * S, 125 * S, &exact ) == 125 * S && !exact );
        assert( watch_held_since( &h, 0x10, 0x10, 99 * S, 130 * S, &exact ) == 125 * S && !exact );
        /* ... and with one, newer than that look: exact again. */
        assert( watch_held_since( &h, 0x10, 0x10, 122 * S, 135 * S, &exact ) == 122 * S && exact );
        /* A note from the future (a torn read) is not believed. */
        memset( &h, 0, sizeof(h) );
        assert( watch_held_since( &h, 0x30, 0x30, 200 * S, 140 * S, &exact ) == 140 * S && !exact );
    }

    /* The flusher's hold on log_mutex: a miss starts the wait, more misses
     * count without moving its start, a hold ends it; the count stays. */
    {
        struct watch_flush f;

        memset( &f, 0, sizeof(f) );
        watch_flush_result( &f, 1, 10 * S );
        assert( !f.waiting_since && !f.skipped );
        watch_flush_result( &f, 0, 11 * S );
        watch_flush_result( &f, 0, 12 * S );
        assert( f.waiting_since == 11 * S && f.skipped == 2 );
        watch_flush_result( &f, 1, 13 * S );
        assert( !f.waiting_since && f.skipped == 2 );
        watch_flush_result( &f, 0, 0 );   /* a tick of 0 still marks a wait */
        assert( f.waiting_since && f.skipped == 3 );
    }

    /* When the watch says more. All well: nothing. */
    {
        struct watch_state w;
        unsigned int t, reports = 0, lates = 0;

        memset( &w, 0, sizeof(w) );
        for (t = 5; t <= 60; t += 5) assert( !watch_step( &w, t, 0, 0, 0 ) );
        /* The flusher without log_mutex: 5 s is not over 5 s; 10 s is, said
         * once while it lasts; again when it comes back after a hold. */
        assert( !watch_step( &w, 65, 0, 0, 5 ) );
        assert( watch_step( &w, 70, 0, 0, 10 ) == WATCH_SAY_FLUSH_LATE );
        assert( !watch_step( &w, 75, 0, 0, 15 ) );
        assert( !watch_step( &w, 80, 0, 0, 0 ) );
        assert( watch_step( &w, 85, 0, 0, 6 ) == WATCH_SAY_FLUSH_LATE );
        assert( !watch_step( &w, 90, 0, 0, 0 ) );
        /* The flusher silent 10 s: not over; 11 s: the report. log_mutex held
         * 11 s: the report too. Fallout 4's runs end so. */
        assert( !watch_step( &w, 95, 10, 10, 0 ) );
        assert( watch_step( &w, 100, 11, 0, 0 ) == WATCH_SAY_REPORT );
        assert( !watch_step( &w, 105, 0, 0, 0 ) );
        assert( watch_step( &w, 110, 0, 11, 0 ) == WATCH_SAY_REPORT );
        /* While it lasts, once a minute -- for an hour, 60 of them, not 720. */
        for (t = 115; t <= 110 + 3600; t += 5)
        {
            unsigned int say = watch_step( &w, t, t - 99, t - 99, t - 99 );

            reports += !!(say & WATCH_SAY_REPORT);
            lates += !!(say & WATCH_SAY_FLUSH_LATE);
        }
        assert( reports == 60 && lates == 1 );
        /* Over: no more, and it comes back as new. */
        assert( !watch_step( &w, 4000, 0, 0, 0 ) );
        assert( watch_step( &w, 4005, 30, 0, 0 ) == WATCH_SAY_REPORT );
    }

    /* The record's line: what it says, and a full one fits. */
    {
        struct watch_sample s;
        char line[WATCH_RECORD_SIZE];
        int len;

        memset( &s, 0, sizeof(s) );
        s.seq = 42;
        s.t_s = 210;
        s.kind = 'W';
        s.frames = 12345;
        s.flusher = 1;
        s.flusher_ms = 11800;
        s.phase = WATCH_PHASE_SD_FLUSH;
        s.flush_wait_s = 6;
        s.flush_skipped = 30;
        s.dropped = 17;
        s.locks[0].name = "log";
        strcpy( s.locks[0].who, "48w" );
        s.locks[0].held_s = 12;
        s.locks[0].waiters = 1;
        s.locks[1].name = "sd";
        strcpy( s.locks[1].who, "flusher" );
        s.locks[1].held_s = 11;
        s.locks[1].exact = 1;
        s.locks[2].name = "map";
        len = watch_format( line, sizeof(line), &s );
        printf( "%s\n", line );
        assert( len == (int)strlen( line ) );
        assert( !strcmp( line, "#000042 t=210 W frames=12345 noframe=0 flusher=11800ms/sd-flush logwait=6 skips=30 "
                               "dropped=17 log=48w/12s+! sd=flusher/11s map=free" ) );
        s.flusher = 0;
        s.note = "the watch ends";
        s.kind = 'E';
        watch_format( line, sizeof(line), &s );
        assert( strstr( line, " E " ) && strstr( line, " flusher=none " ) && strstr( line, " map=free the watch ends" ) );
        /* An hour of a busy game, every lock held by a thread the registry
         * does not know: the line still ends in its last lock. */
        s.seq = 999999;
        s.t_s = 86400;
        s.frames = 4000000000u;
        s.noframe_s = 86400;
        s.flusher = 1;
        s.flusher_ms = 4000000000u;
        s.phase = WATCH_PHASE_LOG_FLUSH;
        s.flush_wait_s = s.flush_skipped = s.dropped = 4000000000u;
        for (i = 0; i < 3; i++)
        {
            strcpy( s.locks[i].who, "h0x12345678" );
            s.locks[i].held_s = 86400;
            s.locks[i].waiters = 1;
        }
        s.note = NULL;
        len = watch_format( line, sizeof(line), &s );
        printf( "%s (%d)\n", line, len );
        assert( len < (int)sizeof(line) - 1 );
        assert( len > 25 && !strcmp( line + len - 25, " map=h0x12345678/86400s+!" ) );
        /* All six locks held, as in an RE2 hang: the line
         * ends in the last of them, within a record. */
        s.locks[3].name = "heap";
        s.locks[4].name = "vm";
        s.locks[5].name = "obj";
        s.seq = 79;
        s.t_s = 362;
        s.frames = 4734;
        s.noframe_s = 190;
        s.flusher_ms = 192475;
        s.flush_wait_s = s.flush_skipped = s.dropped = 0;
        for (i = 0; i < WATCH_LOCKS; i++)
        {
            strcpy( s.locks[i].who, "h0x3681e1" );
            s.locks[i].held_s = 191;
            s.locks[i].waiters = 1;
        }
        len = watch_format( line, sizeof(line), &s );
        printf( "%s (%d)\n", line, len );
        assert( len < (int)sizeof(line) - 1 && strstr( line, " heap=h0x3681e1/191s+! vm=h0x3681e1/191s+! "
                                                             "obj=h0x3681e1/191s+!" ) );
        /* Too long for any reason: cut, never past the buffer. */
        s.note = big;
        len = watch_format( line, sizeof(line), &s );
        assert( len == (int)sizeof(line) - 1 && strlen( line ) == sizeof(line) - 1 );
        watch_pad( line, sizeof(line), line );
        assert( is_record( line, sizeof(line) ) );
    }

    /* The lock of newlib's __malloc_lock and libnx's virtmemLock, read from
     * their code as the binary has it; anything else is not taken for one. */
    assert( watch_adrp_add_x0( 0x1a2d820, 0xd001bb60, 0x91040000 ) == 0x519b100 );   /* __malloc_recursive_mutex */
    assert( watch_adrp_add_x0( 0x19b4870, 0xd001bf00, 0x91368000 ) == 0x5196da0 );   /* g_VirtmemMutex */
    assert( watch_adrp_add_x0( 0x5196da0, 0xf0fe44a0, 0x91084000 ) == 0x1a2d210 );   /* a page back */
    assert( !watch_adrp_add_x0( 0x1a2d820, 0xd001bb61, 0x91040000 ) );                 /* adrp x1 */
    assert( !watch_adrp_add_x0( 0x1a2d820, 0xd001bb60, 0x91040020 ) );                 /* add x0, x1 */
    assert( !watch_adrp_add_x0( 0x1a2d820, 0xa9bf7bfd, 0x910003fd ) );                 /* stp; mov x29, sp */

    /* The report before [STALL]'s (QueensDomain): mapping_mutex
     * held by the main thread with others waiting at two looks in a row, or
     * the flusher in one step for 5 s. */
    {
        struct watch_state w;
        unsigned int waited[WATCH_LOCKS] = { 0 };

        memset( &w, 0, sizeof(w) );
        assert( !watch_standing( &w, waited, 1, 0 ) );          /* t=8: all free */
        waited[2] = 0x4c;                                       /* t=13: map=4w/0s+! */
        assert( !watch_standing( &w, waited, 1, 4 ) );          /* the flusher 4.7 s in its 10 s work */
        assert( watch_standing( &w, waited, 1, 4 ) );           /* t=18: the same holder, still waited for */
        waited[2] = 0x58;                                       /* another holder: a lock that moves */
        assert( !watch_standing( &w, waited, 1, 0 ) );
        waited[2] = 0;
        waited[3] = 0x58;                                       /* the same thread, another lock */
        assert( !watch_standing( &w, waited, 1, 0 ) );
        waited[3] = 0;
        assert( !watch_standing( &w, waited, 1, 0 ) );
        assert( watch_standing( &w, waited, 1, WATCH_PHASE_STUCK_S ) );   /* 5 s in one step */
        assert( !watch_standing( &w, waited, 1, WATCH_PHASE_STUCK_S - 1 ) );
        assert( !watch_standing( &w, waited, 0, 100 ) );        /* no flusher, no step */
        waited[5] = 0x4c;
        assert( !watch_standing( &w, waited, 0, 0 ) );
        assert( watch_standing( &w, waited, 0, 0 ) );           /* the server's lock, as any other */
    }

    /* Every phase has a name; one out of range does not read past them. */
    for (i = 0; i < WATCH_PHASES; i++) assert( strcmp( watch_phase_name( (int)i ), "?" ) );
    assert( !strcmp( watch_phase_name( WATCH_PHASES ), "?" ) && !strcmp( watch_phase_name( -1 ), "?" ) );
    puts( "watch rules: ring of 64 records, lines padded, holders and their time, the flusher's wait, "
          "said once, reported once a minute" );
    return 0;
}
