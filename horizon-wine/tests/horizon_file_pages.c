/* Host test for file pages (dlls/ntdll/unix/horizon_file_pages.h): reads are
 * recorded and joined, only pages that still match their file are given up,
 * a write that lands while a page is being given up keeps it, a page read
 * back is checked, and a file that changed is seen rather than handed on.
 * The "guest" is ordinary memory here; detach copies it aside and fills it
 * with a pattern, as an unmapped page reads to nobody. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_file_pages.h"

#define GUEST_PAGES 512
static unsigned char *guest;            /* GUEST_PAGES pages, page aligned */
static unsigned char file_a[GUEST_PAGES * 4096], file_b[64 * 4096];
static struct fp_store store;
static struct fp_source *src_a, *src_b;
static uint64_t now = UINT64_C(100) * 1000000000;

/* The model of the caller's mappings: one per 64 KB unless split, as a game
 * heap commits; a mapping can be "whole" (a block the pool cannot free in
 * part) or refused by the "kernel" (lent to IPC). */
static unsigned char page_freed[GUEST_PAGES], page_busy[GUEST_PAGES], page_whole[GUEST_PAGES];
static unsigned char *detached[GUEST_PAGES];
static unsigned int detaches, releases, attaches;
static int write_during_detach = -1;    /* a page another thread writes as it is taken out */
static int fail_release;

static uintptr_t gaddr( size_t offset ) { return (uintptr_t)guest + offset; }
static unsigned int gpage( uintptr_t addr ) { return (unsigned int)((addr - (uintptr_t)guest) / 4096); }

static int piece( void *ctx, uintptr_t addr, uintptr_t limit, uintptr_t *start, size_t *size, int *whole,
                  uintptr_t *next )
{
    unsigned int p = gpage( addr ), unit = p & ~15u;
    uintptr_t unit_start = gaddr( (size_t)unit * 4096 ), unit_end = unit_start + 16 * 4096;
    (void)ctx;
    if (page_freed[p] || page_busy[p] == 2)
    {
        *next = addr + 4096;
        return 0;
    }
    *whole = page_whole[unit];
    if (*whole)
    {
        /* all of the unit or nothing, and only if it is inside the range */
        if (addr > unit_start || unit_end > limit)
        {
            *next = unit_end;
            return 0;
        }
        *start = unit_start;
        *size = 16 * 4096;
        return 1;
    }
    *start = addr;
    *size = (limit < unit_end ? limit : unit_end) - addr;
    return 1;
}

static int detach( void *ctx, uintptr_t addr, size_t size, const void **source )
{
    unsigned int p = gpage( addr ), n = (unsigned int)(size / 4096), i;
    unsigned char *copy;
    (void)ctx;
    for (i = 0; i < n; i++) if (page_busy[p + i]) return -1;
    if (write_during_detach >= 0 && (unsigned int)write_during_detach >= p &&
        (unsigned int)write_during_detach < p + n)
        guest[(size_t)write_during_detach * 4096 + 7] ^= 0x5a;  /* lands after the in-place check */
    copy = aligned_alloc( 4096, size );
    memcpy( copy, (void *)addr, size );
    memset( (void *)addr, 0xee, size );
    detached[p] = copy;
    detaches++;
    *source = copy;
    return 0;
}

static void attach( void *ctx, uintptr_t addr, size_t size, const void *source )
{
    unsigned int p = gpage( addr );
    (void)ctx;
    assert( source == detached[p] );
    memcpy( (void *)addr, source, size );
    free( detached[p] );
    detached[p] = NULL;
    attaches++;
}

static int release( void *ctx, uintptr_t addr, size_t size, const void *source )
{
    unsigned int p = gpage( addr ), i;
    (void)ctx;
    assert( source == detached[p] );
    if (fail_release) return -1;
    free( detached[p] );
    detached[p] = NULL;
    for (i = 0; i < size / 4096; i++) page_freed[p + i] = 1;
    releases++;
    return 0;
}

/* The time budget, spent after expire_after more looks when it is not -1. */
static int expire_after = -1;
static int expired( void *ctx ) { (void)ctx; return expire_after >= 0 && expire_after-- == 0; }

static int verify_calls, verify_differs;
static int verify( void *ctx, struct fp_source *source, uint64_t offset, const void *data, size_t size )
{
    const unsigned char *file = source == src_a ? file_a : file_b;
    (void)ctx;
    verify_calls++;
    if (memcmp( file + offset, data, size )) { verify_differs++; return -1; }
    return 0;
}

static int unusable_b;
static int usable( void *ctx, struct fp_source *source ) { (void)ctx; return !(unusable_b && source == src_b); }
static const struct fp_reclaim_ops ops = { piece, detach, attach, release, usable, NULL, expired };
static const struct fp_reclaim_ops verify_ops = { piece, detach, attach, release, NULL, verify, expired };

static int read_file( void *ctx, struct fp_source *source, uint64_t offset, void *dst, size_t size )
{
    const unsigned char *file = source == src_a ? file_a : file_b;
    size_t length = source == src_a ? sizeof(file_a) : sizeof(file_b);
    (void)ctx;
    if (offset > length || size > length - offset) return -1;
    memcpy( dst, file + offset, size );
    return 0;
}

/* What ReadFile does: the bytes land, then the read is recorded. */
static int game_read( struct fp_source *source, size_t guest_offset, uint64_t file_offset, size_t size )
{
    const unsigned char *file = source == src_a ? file_a : file_b;
    struct fp_note note;
    int ret;
    memcpy( guest + guest_offset, file + file_offset, size );
    assert( !fp_note_prepare( &note, gaddr( guest_offset ), size, file_offset ) );
    ret = fp_note_commit( &store, &note, source, now );
    fp_note_release( &note );
    return ret;
}

/* A fault on a given-up page: read back, then mapped again. */
static enum fp_fill_result refault( size_t guest_offset, size_t size )
{
    unsigned char *buffer = aligned_alloc( 4096, size );
    enum fp_fill_result result = fp_fill( &store, gaddr( guest_offset ), size, buffer, read_file, NULL );
    unsigned int i;
    if (result == FP_FILL_OK)
    {
        memcpy( guest + guest_offset, buffer, size );
        fp_set_freed( &store, gaddr( guest_offset ), size, 0 );
        for (i = 0; i < size / 4096; i++) page_freed[guest_offset / 4096 + i] = 0;
        fp_refaulted( &store, gaddr( guest_offset ), size, now );
    }
    free( buffer );
    return result;
}

static void reset(void)
{
    struct fp_extent *ext, *next;
    unsigned int i;
    LIST_FOR_EACH_ENTRY_SAFE( ext, next, &store.fifo, struct fp_extent, fifo ) fp_extent_free( &store, ext );
    while (!list_empty( &store.sources ))
        fp_source_free( &store, LIST_ENTRY( list_head( &store.sources ), struct fp_source, entry ) );
    fp_store_init( &store );
    src_a = fp_source_get( &store, "/switch/wine/games/a.dat" );
    src_b = fp_source_get( &store, "/switch/wine/games/b.dat" );
    memset( page_freed, 0, sizeof(page_freed) );
    memset( page_busy, 0, sizeof(page_busy) );
    memset( page_whole, 0, sizeof(page_whole) );
    for (i = 0; i < GUEST_PAGES; i++) assert( !detached[i] );
    memset( guest, 0, GUEST_PAGES * 4096 );
    write_during_detach = -1;
    fail_release = 0;
    expire_after = -1;
    detaches = releases = attaches = 0;
}

static unsigned int count_extents(void) { return store.extent_count; }

static void test_hash(void)
{
    /* XXH64 with seed 0: the published values for "" and "abc". */
    assert( fp_xxh64( "", 0 ) == UINT64_C(0xEF46DB3751D8E999) );
    assert( fp_xxh64( "abc", 3 ) == UINT64_C(0x44BC2CF5AD770999) );
    /* every length path */
    {
        unsigned char data[100];
        unsigned int i;
        uint64_t seen[100];
        for (i = 0; i < 100; i++) data[i] = (unsigned char)(i * 7 + 1);
        for (i = 0; i < 100; i++)
        {
            unsigned int j;
            seen[i] = fp_xxh64( data, i );
            for (j = 0; j < i; j++) assert( seen[j] != seen[i] );
        }
    }
    assert( fp_hash( "", 0 ) != FP_DIRTY );
}

static void test_coalesce(void)
{
    struct fp_extent *ext;
    reset();
    /* Small reads one after another, as Mewgenics' 5.7 KB on average: one extent. */
    assert( !game_read( src_a, 0x1000 + 100, 100, 3000 ) );
    assert( !game_read( src_a, 0x1000 + 3100, 3100, 3000 ) );
    assert( !game_read( src_a, 0x1000 + 6100, 6100, 9000 ) );
    assert( count_extents() == 1 );
    ext = fp_find( &store, gaddr( 0x1000 + 100 ) );
    assert( ext && ext->size == 15000 && ext->offset == 100 );
    /* [0x1064, 0x4b08): whole pages 0x2000 and 0x3000 only. */
    assert( ext->pages == 2 && fp_extent_page_addr( ext ) == gaddr( 0x2000 ) );
    assert( ext->hashes[0] == fp_hash( guest + 0x2000, 4096 ) );
    assert( store.st.coalesced == 2 );

    /* Next in memory, but not next in the file: an extent of its own. */
    assert( !game_read( src_a, 0x1000 + 15100, 40000, 8192 ) );
    assert( count_extents() == 2 );
    /* Next in the file, but another file: also apart. */
    assert( !game_read( src_b, 0x1000 + 15100 + 8192, 40000 + 8192, 4096 ) );
    assert( count_extents() == 3 );

    /* The part of a page an earlier read left changed before the next read
     * completes it: the page is not taken for the file's. */
    reset();
    assert( !game_read( src_a, 0x10000, 0, 6000 ) );
    guest[0x10000 + 5000] ^= 1;
    assert( !game_read( src_a, 0x10000 + 6000, 6000, 8000 ) );
    assert( count_extents() == 2 );
    ext = fp_find( &store, gaddr( 0x10000 ) );
    assert( ext->pages == 1 );   /* 0x10000 only; 0x11000 holds the change */
    ext = fp_find( &store, gaddr( 0x10000 + 6000 ) );
    assert( ext && ext->addr == gaddr( 0x10000 + 6000 ) && ext->pages == 1 );  /* 0x12000 */

    /* An extent that starts inside a page never takes that page whole. */
    reset();
    assert( !game_read( src_a, 0x20000 + 0x800, 0, 0x400 ) );
    assert( !game_read( src_a, 0x20000 + 0xc00, 0x400, 0x2000 ) );
    ext = fp_find( &store, gaddr( 0x20800 ) );
    assert( ext && count_extents() == 1 && ext->pages == 1 && fp_extent_page_addr( ext ) == gaddr( 0x21000 ) );
}

static void test_reclaim_and_refault(void)
{
    unsigned char before[64 * 4096];
    size_t freed;
    reset();
    /* 64 pages of the file at 0x40000, read in 4 KB pieces at odd offsets. */
    {
        size_t at;
        for (at = 0; at < 64 * 4096; at += 4096) assert( !game_read( src_a, 0x40000 + at, 0x10000 + at, 4096 ) );
    }
    assert( count_extents() == 1 && fp_find( &store, gaddr( 0x40000 ) )->pages == 64 );
    memcpy( before, guest + 0x40000, sizeof(before) );
    /* The game changes one page of the third 64 KB. */
    guest[0x40000 + 2 * 0x10000 + 3 * 4096 + 9] = 0x77;
    before[2 * 0x10000 + 3 * 4096 + 9] = 0x77;

    /* Too young: nothing goes. */
    assert( fp_reclaim( &store, SIZE_MAX, now + 1, &ops, NULL ) == 0 );
    now += FP_MIN_AGE_NS;
    freed = fp_reclaim( &store, SIZE_MAX, now, &ops, NULL );
    /* Units 0, 1, 3 go whole; unit 2 has 3 clean pages before the change
     * (too few) and 12 after it (too few for a run). */
    assert( freed == 3 * 0x10000 );
    assert( page_freed[0x40] && page_freed[0x50] && !page_freed[0x60] && page_freed[0x70] );
    assert( store.freed_pages == 48 && store.st.dirty_pages == 1 );
    assert( detaches == 3 && releases == 3 && attaches == 0 );

    /* Read back: the same bytes, and resident again. */
    assert( refault( 0x50000, 0x10000 ) == FP_FILL_OK );
    assert( !memcmp( guest + 0x50000, before + 0x10000, 0x10000 ) );
    assert( store.freed_pages == 32 && store.st.refaults == 1 );
    assert( refault( 0x40000, 0x10000 ) == FP_FILL_OK && refault( 0x70000, 0x10000 ) == FP_FILL_OK );
    assert( !memcmp( guest + 0x40000, before, sizeof(before) ) );
    assert( store.freed_pages == 0 );

    /* Read back twice within the window: hot, not given up again. */
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 );
    now += FP_HOT_NS + FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 3 * 0x10000 );

    /* The file changed under a given-up page: seen, not handed on. */
    file_a[0x10000 + 5] ^= 0xff;
    assert( refault( 0x40000, 0x10000 ) == FP_FILL_MISMATCH );
    assert( store.st.mismatch == 1 && page_freed[0x40] );
    file_a[0x10000 + 5] ^= 0xff;
    assert( refault( 0x40000, 0x10000 ) == FP_FILL_OK );
}

static void test_race_and_refusals(void)
{
    reset();
    assert( !game_read( src_a, 0x80000, 0, 0x20000 ) );
    now += FP_MIN_AGE_NS;
    /* Another thread writes a page after the in-place check and before the
     * kernel takes the range away: the check on the source keeps it. */
    write_during_detach = 0x80 + 5;
    assert( fp_reclaim( &store, 0x10000, now, &ops, NULL ) == 0x10000 );
    assert( !page_freed[0x80] && page_freed[0x90] );
    assert( store.st.raced == 1 && attaches == 1 );
    assert( guest[0x85000 + 7] == (file_a[0x5000 + 7] ^ 0x5a) );  /* the write kept */
    write_during_detach = -1;

    /* Pages the kernel will not unmap (IPC, device) stay. */
    reset();
    assert( !game_read( src_a, 0x80000, 0, 0x20000 ) );
    now += FP_MIN_AGE_NS;
    page_busy[0x83] = 1;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );
    assert( store.st.busy == 1 && !page_freed[0x80] && page_freed[0x90] );

    /* A failed release puts the range back. */
    reset();
    assert( !game_read( src_a, 0x80000, 0, 0x10000 ) );
    now += FP_MIN_AGE_NS;
    fail_release = 1;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 );
    assert( attaches == 1 && !page_freed[0x80] && !memcmp( guest + 0x80000, file_a, 0x10000 ) );
}

static void test_edges_and_whole(void)
{
    unsigned int i;
    reset();
    /* [0x100800, 0x1207ff + 1): the partial first and last pages never go. */
    assert( !game_read( src_a, 0xa0800, 0x800, 0x20000 ) );
    now += FP_MIN_AGE_NS;
    fp_reclaim( &store, SIZE_MAX, now, &ops, NULL );
    assert( !page_freed[0xa0] && !page_freed[0xc0] );
    for (i = 0xa1; i < 0xc0; i++) assert( page_freed[i] == (i >= 0xb0) );  /* 0xa1-0xaf is 15 pages: too few */

    /* A whole-only piece goes all at once, and not at all with one page changed. */
    reset();
    page_whole[0x100] = page_whole[0x110] = 1;
    assert( !game_read( src_a, 0x100000, 0, 0x20000 ) );
    guest[0x118000] ^= 1;
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );
    assert( page_freed[0x100] && page_freed[0x10f] && !page_freed[0x110] && !page_freed[0x11f] );
}

static void test_forget_and_written(void)
{
    struct fp_note note;
    uintptr_t addr;
    size_t size;
    reset();
    assert( !game_read( src_a, 0x140000, 0, 0x30000 ) );
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, 0x10000, now, &ops, NULL ) == 0x10000 );
    /* Decommitted and committed again: nothing recorded, so nothing comes
     * back from the file; the new memory is the caller's zeros. */
    assert( fp_freed_in( &store, gaddr( 0x14f000 ), 0x2000 ) && !fp_freed_in( &store, gaddr( 0x150000 ), 0x1000 ) );
    assert( fp_freed_in( &store, gaddr( 0x13f800 ), 0x900 ) && !fp_freed_in( &store, gaddr( 0x13f000 ), 0x1000 ) );
    assert( fp_forget( &store, gaddr( 0x140000 ), 0x10000 ) == 16 );
    assert( fp_fill( &store, gaddr( 0x140000 ), 0x10000, guest + 0x1f0000, read_file, NULL ) == FP_FILL_NORECORD );
    assert( store.freed_pages == 0 );
    /* The rest is still there, cut at the right place. */
    assert( fp_find( &store, gaddr( 0x150000 ) ) && fp_find( &store, gaddr( 0x150000 ) )->offset == 0x10000 );
    assert( fp_find( &store, gaddr( 0x150000 ) )->pages == 32 );
    /* A forget inside cuts in two, dropping the partial pages. */
    assert( !fp_forget( &store, gaddr( 0x158800 ), 0x1000 ) );
    assert( fp_find( &store, gaddr( 0x150000 ) )->pages == 8 );
    assert( fp_find( &store, gaddr( 0x159800 ) )->pages == 22 );
    assert( fp_find( &store, gaddr( 0x159800 ) )->offset == 0x19800 );
    page_freed[0x140] = 0;  /* the model's mapping went with the decommit */
    memset( page_freed, 0, sizeof(page_freed) );

    /* A file that cannot be read back (no handle to spare) keeps its pages. */
    reset();
    assert( !game_read( src_b, 0x180000, 0, 0x10000 ) );
    now += FP_MIN_AGE_NS;
    unusable_b = 1;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 && !detaches );
    unusable_b = 0;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );

    /* The file is opened for writing: what was given up comes back first,
     * then everything of it is forgotten, and nothing more is recorded. */
    reset();
    assert( !game_read( src_a, 0x140000, 0, 0x20000 ) );
    assert( !game_read( src_b, 0x180000, 0, 0x10000 ) );
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x30000 );
    assert( fp_source_written( &store, "/switch/wine/games/a.dat" ) == src_a );
    while (fp_freed_run( &store, src_a, &addr, &size ))
    {
        assert( size && refault( addr - (uintptr_t)guest, size ) == FP_FILL_OK );
    }
    fp_forget_source( &store, src_a );
    assert( !src_a->extents && !src_a->freed_pages && src_b->freed_pages == 16 );
    assert( !memcmp( guest + 0x140000, file_a, 0x20000 ) );
    assert( game_read( src_a, 0x140000, 0, 0x1000 ) == -1 );
    /* A file not seen before is remembered as written. */
    assert( !fp_source_written( &store, "/switch/wine/save.dat" ) );
    assert( fp_source_find( &store, "/switch/wine/save.dat" )->written );

    /* A read over memory with given-up pages is refused: the caller makes
     * them resident and forgets the range before it reads. */
    assert( fp_note_prepare( &note, gaddr( 0x180000 ), 0x1000, 0 ) == 0 );
    assert( fp_note_commit( &store, &note, src_b, now ) == -1 );
    fp_note_release( &note );

    /* Excluded memory (a transfer memory, a device mapping) is never recorded. */
    reset();
    assert( !game_read( src_a, 0x1c0000, 0, 0x10000 ) );
    assert( !fp_exclude( &store, gaddr( 0x1c0000 ), 0x8000 ) );
    assert( !fp_find( &store, gaddr( 0x1c0000 ) ) && fp_find( &store, gaddr( 0x1c8000 ) ) );
    assert( game_read( src_a, 0x1c4000, 0x4000, 0x1000 ) == -1 );
    fp_unexclude( &store, gaddr( 0x1c0000 ), 0x10000 );
    assert( !game_read( src_a, 0x1c4000, 0x4000, 0x1000 ) );
}

static void test_verify_mode(void)
{
    reset();
    assert( !game_read( src_a, 0x40000, 0, 0x20000 ) );
    now += FP_MIN_AGE_NS;
    verify_calls = verify_differs = 0;
    /* The byte comparison with the file agrees with the fingerprints. */
    assert( fp_reclaim( &store, 0x10000, now, &verify_ops, NULL ) == 0x10000 );
    assert( verify_calls == 1 && !verify_differs );
    /* And refuses when the file says otherwise. */
    file_a[0x10000 + 1] ^= 1;
    assert( fp_reclaim( &store, 0x10000, now, &verify_ops, NULL ) == 0 );
    assert( verify_differs == 1 && store.st.verify_failed == 1 && !page_freed[0x50] );
    file_a[0x10000 + 1] ^= 1;
}

/* An extent whose clean pages lie only in runs too short is hashed once, not
 * at every refused allocation: left alone FP_IDLE_NS, or until it grows or a
 * page of it comes back. Replaced hashed ~7.6 MB a refusal for nothing
 * after memory ran out. A try that failed, or a pass cut
 * short, is not a pass with nothing to try. */
static void test_idle(void)
{
    unsigned long long hashed;
    unsigned int i;

    reset();
    assert( !game_read( src_a, 0x100000, 0, 0x40000 ) );   /* 64 pages */
    for (i = 7; i < 64; i += 8) guest[0x100000 + (size_t)i * 4096] ^= 1;   /* clean runs of 7 */
    now += FP_MIN_AGE_NS;
    hashed = store.st.hash_bytes;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 && !detaches && store.st.hash_bytes > hashed );
    /* The next refusals hash nothing of it ... */
    hashed = store.st.hash_bytes;
    assert( fp_reclaim( &store, SIZE_MAX, now + 1, &ops, NULL ) == 0 );
    assert( fp_reclaim( &store, SIZE_MAX, now + FP_IDLE_NS - 1, &ops, NULL ) == 0 );
    assert( store.st.hash_bytes == hashed );
    /* ... until its time is over. */
    now += FP_IDLE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 && store.st.hash_bytes > hashed );
    /* Grown by a read that carries on: looked at again, and the new run goes. */
    assert( !game_read( src_a, 0x140000, 0x40000, 0x10000 ) );
    assert( fp_find( &store, gaddr( 0x140000 ) ) == fp_find( &store, gaddr( 0x100000 ) ) );
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 && page_freed[0x140] );

    /* A run given up and read back: looked at again as soon as it may go. */
    reset();
    assert( !game_read( src_a, 0x100000, 0, 0x20000 ) );   /* 32 pages */
    guest[0x100000 + 20 * 4096] ^= 1;                      /* the second 64 KB: runs of 4 and 11 */
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 );   /* nothing to try: idle */
    assert( refault( 0x100000, 0x10000 ) == FP_FILL_OK );
    now += FP_MIN_AGE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );

    /* A try the kernel refused (lent to IPC) may go at the next refusal. */
    reset();
    assert( !game_read( src_a, 0x100000, 0, 0x10000 ) );
    now += FP_MIN_AGE_NS;
    page_busy[0x103] = 1;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 && store.st.busy == 1 );
    page_busy[0x103] = 0;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );

    /* A pass the time budget cut short looks at the rest next time. */
    reset();
    assert( !game_read( src_a, 0x100000, 0, 0x40000 ) );
    for (i = 7; i < 64; i += 8) guest[0x100000 + (size_t)i * 4096] ^= 1;
    now += FP_MIN_AGE_NS;
    expire_after = 2;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 );
    expire_after = -1;
    hashed = store.st.hash_bytes;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0 && store.st.hash_bytes > hashed );
    printf( "file pages: an extent with nothing to try is hashed once in %llu s, or again once it grows or a page "
            "of it comes back\n", (unsigned long long)(FP_IDLE_NS / 1000000000) );
}

static void test_thrash_and_limits(void)
{
    unsigned int i;
    reset();
    for (i = 0; i < 3; i++)
    {
        now = (UINT64_C(1000) + i) * 1000000000;
        fp_refaulted( &store, gaddr( 0 ), FP_THRASH_BYTES, now );
    }
    assert( store.st.thrash == 1 && store.thrash_until_ns == now + FP_THRASH_PAUSE_NS );
    assert( !game_read( src_a, 0x40000, 0, 0x10000 ) );
    assert( fp_reclaim( &store, SIZE_MAX, now + FP_MIN_AGE_NS, &ops, NULL ) == 0 );
    now += FP_THRASH_PAUSE_NS;
    assert( fp_reclaim( &store, SIZE_MAX, now, &ops, NULL ) == 0x10000 );

    /* Past FP_MAX_EXTENTS the oldest go, but never one with pages given up. */
    reset();
    for (i = 0; i < FP_MAX_EXTENTS + 10; i++)
    {
        struct fp_note note;
        uintptr_t addr = 0x100000000000 + (uintptr_t)i * 0x10000;  /* never touched: no whole pages */
        memset( &note, 0, sizeof(note) );
        note.addr = addr + 1;
        note.size = 10;
        note.offset = (uint64_t)i * 0x10000 + 1;
        assert( !fp_note_commit( &store, &note, src_a, now ) );
    }
    assert( store.extent_count <= FP_MAX_EXTENTS && store.st.evicted >= 10 );
    assert( !fp_find( &store, 0x100000000001 ) );
}

int main(void)
{
    guest = aligned_alloc( 4096, GUEST_PAGES * 4096 );
    {
        size_t i;
        for (i = 0; i < sizeof(file_a); i++) file_a[i] = (unsigned char)(i * 131 + (i >> 12) * 7 + 3);
        for (i = 0; i < sizeof(file_b); i++) file_b[i] = (unsigned char)(i * 17 + 5);
    }
    fp_store_init( &store );
    test_hash();
    test_coalesce();
    test_reclaim_and_refault();
    test_race_and_refusals();
    test_edges_and_whole();
    test_forget_and_written();
    test_verify_mode();
    test_idle();
    test_thrash_and_limits();
    reset();
    while (!list_empty( &store.sources ))
        fp_source_free( &store, LIST_ENTRY( list_head( &store.sources ), struct fp_source, entry ) );
    free( guest );
    printf( "file pages: ok\n" );
    return 0;
}
