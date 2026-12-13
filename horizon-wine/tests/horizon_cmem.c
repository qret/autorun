/* Host test for compressed memory (dlls/ntdll/unix/horizon_cmem.h), with the
 * host's libzstd at level 1 as on the console. Directed cases first: chunks
 * of one word keep no data, incompressible ones stay and are left alone -- for
 * long without pressure, briefly with it, and no longer once their memory is
 * freed or allocated again --, a chunk is checked as it is unpacked, a touch
 * during compression wins, a shortage policy that does nothing above its
 * mark, and the pace on the trace of a loading screen. Then a random run against
 * a shadow copy of the program's memory: whatever happens, every byte the
 * program reads back is the byte it wrote; and again with three compressions
 * in flight at once at level 1 and -3, one held off long, while the program
 * reads back what was just taken out. The "guest" is ordinary memory
 * here; a page given up is filled with a pattern, as an unmapped page reads
 * to nobody. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <zstd.h>
#include "wine/rbtree.h"
/* Steps along the tree and lookups in it, counted: what a walk of the store
 * costs under mapping_mutex (test_expire). */
static unsigned long long rb_steps, rb_lookups;
static inline struct rb_entry *counted_rb_next( struct rb_entry *iter ) { rb_steps++; return rb_next( iter ); }
static inline struct rb_entry *counted_rb_get( const struct rb_tree *tree, const void *key )
{
    rb_lookups++;
    return rb_get( tree, key );
}
#define rb_next counted_rb_next
#define rb_get counted_rb_get
#include "horizon_cmem.h"

#define CHUNKS 192
#define PAGES (CHUNKS * CM_CHUNK_PAGES)
#define POISON 0xee

enum { MAPPED, PROBED, OUT };

static unsigned char *guest, *shadow;
static unsigned char *backing[CHUNKS];   /* a probed chunk's pages, kept */
static unsigned char page_state[PAGES];
static struct cm_store store;
static uint64_t now = UINT64_C(100) * CM_SECOND_NS;
static unsigned int segments_live, segment_allocs, fail_segments;
static unsigned char scratch[CM_CHUNK], packed_buf[CM_STORED_MAX];
static ZSTD_CCtx *cctx;
static ZSTD_DCtx *dctx;
static uint64_t rng = 0x1234567;

static uint64_t rnd(void)
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return rng;
}

static void *seg_alloc( void *ctx )
{
    (void)ctx;
    if (fail_segments) return NULL;
    segments_live++;
    segment_allocs++;
    return aligned_alloc( 4096, CM_SEGMENT );
}

static void seg_free( void *ctx, void *segment )
{
    (void)ctx;
    assert( segments_live );
    segments_live--;
    memset( segment, 0xdd, CM_SEGMENT );   /* anything still pointing here reads garbage */
    free( segment );
}

static const struct cm_segment_ops seg_ops = { seg_alloc, seg_free };

static void fault( unsigned int page );
/* A touch that lands while the background compresses, from inside the
 * compressor, before it reads: the chunk is mapped back, and its source
 * pages are taken away as the kernel takes an alias's source. */
static int touch_in_compress = -1;

static size_t compress( void *ctx, void *dst, size_t capacity, const void *src, size_t size )
{
    size_t length;

    (void)ctx;
    if (touch_in_compress >= 0)
    {
        unsigned int page = (unsigned int)touch_in_compress;
        touch_in_compress = -1;
        fault( page );
    }
    length = ZSTD_compressCCtx( cctx, dst, capacity, src, size, 1 );
    return ZSTD_isError( length ) ? 0 : length;
}

/* A probe's pages, as the kernel has them: readable until the chunk is mapped
 * back, then nobody's (retired, given back at reset). */
static void *retired[4096];
static unsigned int retired_count;

static unsigned char *backing_alloc( void )
{
    void *pages = mmap( NULL, CM_CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );
    assert( pages != MAP_FAILED );
    return pages;
}

static void backing_mapped_back( unsigned int c )
{
    assert( !mprotect( backing[c], CM_CHUNK, PROT_NONE ) );
    if (retired_count == 4096)
        while (retired_count) munmap( retired[--retired_count], CM_CHUNK );
    retired[retired_count++] = backing[c];
    backing[c] = NULL;
}

static void backing_free( unsigned int c )
{
    munmap( backing[c], CM_CHUNK );
    backing[c] = NULL;
}

static int decompress( void *ctx, void *dst, size_t size, const void *src, size_t length )
{
    size_t got = ZSTD_decompressDCtx( dctx, dst, size, src, length );
    (void)ctx;
    return ZSTD_isError( got ) || got != size ? -1 : 0;
}

static uintptr_t chunk_addr( unsigned int c ) { return (uintptr_t)guest + (uintptr_t)c * CM_CHUNK; }
static unsigned char *page_ptr( unsigned int p ) { return guest + (size_t)p * CM_PAGE; }

/* Contents of four kinds: zeros, one word, compressible, noise. */
static void fill_chunk( unsigned int c, unsigned int kind )
{
    unsigned char *at = guest + (size_t)c * CM_CHUNK;
    size_t i;

    if (kind == 0) memset( at, 0, CM_CHUNK );
    else if (kind == 1)
    {
        uint64_t word = rnd() | 1, *w = (uint64_t *)at;
        for (i = 0; i < CM_CHUNK / 8; i++) w[i] = word;
    }
    else if (kind == 2)
    {
        /* RGBA-like: runs and small gradients */
        for (i = 0; i < CM_CHUNK; i++) at[i] = (unsigned char)((i / 64) * 3 + (i % 4) * 40 + (c & 7));
    }
    else for (i = 0; i < CM_CHUNK; i++) at[i] = (unsigned char)rnd();
    memcpy( shadow + (size_t)c * CM_CHUNK, at, CM_CHUNK );
}

/* The caller's side of a probe: take the chunk out, pages kept. */
static int probe( unsigned int c )
{
    unsigned int p;

    for (p = 0; p < CM_CHUNK_PAGES; p++) if (page_state[c * CM_CHUNK_PAGES + p] != MAPPED) return 0;
    if (!cm_candidate( &store, chunk_addr( c ), now )) return 0;
    backing[c] = backing_alloc();
    memcpy( backing[c], guest + (size_t)c * CM_CHUNK, CM_CHUNK );
    memset( guest + (size_t)c * CM_CHUNK, POISON, CM_CHUNK );
    for (p = 0; p < CM_CHUNK_PAGES; p++) page_state[c * CM_CHUNK_PAGES + p] = PROBED;
    assert( cm_probe_note( &store, chunk_addr( c ), now ) );
    return 1;
}

static void free_backing_if_unused( unsigned int c )
{
    unsigned int p;
    for (p = 0; p < CM_CHUNK_PAGES; p++) if (page_state[c * CM_CHUNK_PAGES + p] == PROBED) return;
    backing_free( c );
}

/* A fault on a page given up: a probed range comes back as it was, a
 * compressed one is unpacked a page run at a time, as a split mapping does. */
static void fault( unsigned int page )
{
    unsigned int c = page / CM_CHUNK_PAGES, p, first, last;

    if (page_state[page] == PROBED)
    {
        /* The caller maps the probed part of the chunk back. */
        for (p = 0; p < CM_CHUNK_PAGES; p++)
        {
            unsigned int q = c * CM_CHUNK_PAGES + p;
            if (page_state[q] != PROBED) continue;
            memcpy( page_ptr( q ), backing[c] + p * CM_PAGE, CM_PAGE );
            page_state[q] = MAPPED;
        }
        backing_mapped_back( c );
        cm_touched( &store, chunk_addr( c ), now );
        return;
    }
    if (page_state[page] != OUT) return;
    /* The run of pages still out around page, sometimes only part of it. */
    for (first = page; first > c * CM_CHUNK_PAGES && page_state[first - 1] == OUT; first--) {}
    for (last = page + 1; last < (c + 1) * CM_CHUNK_PAGES && page_state[last] == OUT; last++) {}
    if (rnd() % 4 == 0) { first = page; last = page + 1; }
    {
        unsigned char *dst = aligned_alloc( 4096, (size_t)(last - first) * CM_PAGE );
        enum cm_fill_result result = cm_fill( &store, (uintptr_t)page_ptr( first ), (size_t)(last - first) * CM_PAGE,
                                              dst, decompress, NULL, scratch );
        assert( result == CM_FILL_OK );
        memcpy( page_ptr( first ), dst, (size_t)(last - first) * CM_PAGE );
        free( dst );
    }
    for (p = first; p < last; p++) page_state[p] = MAPPED;
    cm_restored( &store, (uintptr_t)page_ptr( first ), (size_t)(last - first) * CM_PAGE, now );
}

/* cm_job_begin_fn: the probe's pages, if it still has them all. */
static int job_begin( void *ctx, struct cm_job *job )
{
    unsigned int c = (unsigned int)((job->addr - (uintptr_t)guest) / CM_CHUNK);

    (void)ctx;
    if (!backing[c]) return -1;
    job->source = backing[c];
    return 0;
}

/* The background's step, as horizon.c's cmem_round takes it: under the lock
 * the chunk and a copy of it, outside it the compression -- with a touch
 * landing in it now and then -- and under the lock again the result. */
static int pack_one( uint64_t min_age, int touch_during )
{
    static unsigned char copy[CM_CHUNK];
    struct cm_chunk *chunk;
    struct cm_packed packed;
    struct cm_job job;
    unsigned int c, p;
    int ret;

    if (!cm_job_take( &store, now, min_age, job_begin, NULL, &job, copy )) return 0;
    c = (unsigned int)((job.addr - (uintptr_t)guest) / CM_CHUNK);
    if (touch_during) touch_in_compress = (int)(c * CM_CHUNK_PAGES);
    cm_job_pack( &job, copy, packed_buf, compress, NULL, &packed );   /* outside the lock */
    touch_in_compress = -1;
    if (!(chunk = cm_pack_find( &store, job.addr, job.attempt ))) return 1;
    ret = cm_store_packed( &store, chunk, &packed, packed_buf, now );
    if (ret == 1)
    {
        /* incompressible: mapped back as it was */
        for (p = 0; p < CM_CHUNK_PAGES; p++)
        {
            unsigned int q = c * CM_CHUNK_PAGES + p;
            if (page_state[q] != PROBED) continue;
            memcpy( page_ptr( q ), backing[c] + p * CM_PAGE, CM_PAGE );
            page_state[q] = MAPPED;
        }
        free_backing_if_unused( c );
    }
    else if (!ret)
    {
        for (p = 0; p < CM_CHUNK_PAGES; p++) page_state[c * CM_CHUNK_PAGES + p] = OUT;
        backing_free( c );
    }
    return 1;
}

/* store.raw_chunks is the chunks held for not compressing, counted anew. */
static void check_raw_count(void)
{
    struct rb_entry *entry;
    unsigned int count = 0;

    for (entry = rb_head( store.chunks.root ); entry; entry = rb_next( entry ))
    {
        const struct cm_chunk *chunk = RB_ENTRY_VALUE( entry, const struct cm_chunk, entry );
        if (chunk->state == CM_KEEP && chunk->raw) count++;
    }
    assert( count == store.raw_chunks );
}

static void check_all(void)
{
    unsigned int p;
    check_raw_count();
    for (p = 0; p < PAGES; p++)
    {
        if (page_state[p] != MAPPED) fault( p );
        assert( page_state[p] == MAPPED );
        if (memcmp( page_ptr( p ), shadow + (size_t)p * CM_PAGE, CM_PAGE ))
        {
            fprintf( stderr, "page %u differs\n", p );
            abort();
        }
    }
}

static void reset(void)
{
    unsigned int c;
    check_all();
    cm_forget( &store, (uintptr_t)guest, (size_t)CHUNKS * CM_CHUNK );
    for (c = 0; c < CHUNKS; c++) assert( !backing[c] );
    while (retired_count) munmap( retired[--retired_count], CM_CHUNK );
    while (!list_empty( &store.spare_records ))
    {
        struct cm_chunk *chunk = LIST_ENTRY( list_head( &store.spare_records ), struct cm_chunk, link );
        list_remove( &chunk->link );
        free( chunk );
    }
    assert( !store.records && !store.probed_bytes && !store.out_bytes && !store.stored_bytes && !store.raw_chunks );
    for (c = 0; c < store.segment_count; c++) assert( !store.segments[c].base || store.segments[c].live == 0 );
    for (c = 0; c < store.segment_count; c++) if (store.segments[c].base) seg_free( NULL, store.segments[c].base );
    if (store.spare) seg_free( NULL, store.spare );
    assert( !segments_live );
    cm_store_init( &store, &seg_ops, NULL );
    memset( page_state, 0, sizeof(page_state) );
    fail_segments = 0;
}

static void test_kinds(void)
{
    unsigned int c;

    reset();
    for (c = 0; c < 8; c++) fill_chunk( c, c % 4 );
    for (c = 0; c < 8; c++) assert( probe( c ) );
    assert( store.probed_bytes == 8 * CM_CHUNK );
    /* Not before CM_PROBE_AGE_NS. */
    assert( !pack_one( CM_PROBE_AGE_NS, 0 ) );
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    /* zeros and one word: no data; compressible: stored; noise: kept as it was. */
    assert( store.st.same == 4 && store.st.incompressible == 2 && store.st.packed == 6 );
    assert( page_state[0] == OUT && page_state[1 * CM_CHUNK_PAGES] == OUT && page_state[2 * CM_CHUNK_PAGES] == OUT );
    assert( page_state[3 * CM_CHUNK_PAGES] == MAPPED );
    assert( store.stored_bytes > 0 && store.stored_bytes < 2 * CM_STORED_MAX );
    assert( store.out_bytes == 6 * CM_CHUNK );
    /* The noise is not tried again for a while. */
    assert( !cm_candidate( &store, chunk_addr( 3 ), now + CM_HOT_NS ) );
    assert( cm_candidate( &store, chunk_addr( 3 ), now + CM_INCOMPRESSIBLE_NS ) );
    check_all();
    assert( !store.out_bytes && store.st.restores >= 6 );
    /* Unpacked chunks were in use: left alone for a while, then not. */
    assert( !cm_candidate( &store, chunk_addr( 2 ), now + 1 ) );
    assert( cm_candidate( &store, chunk_addr( 2 ), now + CM_HOT_NS ) );
}

static void test_mismatch_and_parts(void)
{
    struct cm_chunk *chunk;
    unsigned char *dst = aligned_alloc( 4096, CM_CHUNK );

    reset();
    fill_chunk( 10, 2 );
    assert( probe( 10 ) );
    now += CM_PROBE_AGE_NS;
    assert( pack_one( CM_PROBE_AGE_NS, 0 ) && page_state[10 * CM_CHUNK_PAGES] == OUT );
    chunk = cm_find( &store, chunk_addr( 10 ) );
    /* What unpacks is not what was packed: seen, never handed on. */
    chunk->check ^= 1;
    assert( cm_fill( &store, chunk_addr( 10 ), CM_CHUNK, dst, decompress, NULL, scratch ) == CM_FILL_MISMATCH );
    assert( store.st.mismatch == 1 );
    chunk->check ^= 1;
    /* A byte of the compressed copy goes bad: the same. */
    store.segments[chunk->segment].base[chunk->offset + chunk->length / 2] ^= 0x10;
    {
        enum cm_fill_result r = cm_fill( &store, chunk_addr( 10 ), CM_CHUNK, dst, decompress, NULL, scratch );
        assert( r == CM_FILL_MISMATCH || r == CM_FILL_FAILED );
    }
    store.segments[chunk->segment].base[chunk->offset + chunk->length / 2] ^= 0x10;
    /* A part of a chunk: the rest stays out, and comes back later intact. */
    assert( cm_fill( &store, chunk_addr( 10 ) + 3 * CM_PAGE, 2 * CM_PAGE, dst, decompress, NULL, scratch ) == CM_FILL_OK );
    assert( !memcmp( dst, shadow + 10 * CM_CHUNK + 3 * CM_PAGE, 2 * CM_PAGE ) );
    memcpy( guest + 10 * CM_CHUNK + 3 * CM_PAGE, dst, 2 * CM_PAGE );
    page_state[10 * CM_CHUNK_PAGES + 3] = page_state[10 * CM_CHUNK_PAGES + 4] = MAPPED;
    cm_restored( &store, chunk_addr( 10 ) + 3 * CM_PAGE, 2 * CM_PAGE, now );
    assert( chunk->state == CM_STORED && chunk->out == (CM_ALL_PAGES & ~0x18u) );
    /* Pages already back cannot be filled again. */
    assert( cm_fill( &store, chunk_addr( 10 ) + 3 * CM_PAGE, CM_PAGE, dst, decompress, NULL, scratch ) == CM_FILL_NORECORD );
    /* Decommitted in part: those pages are forgotten, the rest still come back. */
    assert( cm_forget( &store, chunk_addr( 10 ), 2 * CM_PAGE ) == 2 );
    memset( guest + 10 * CM_CHUNK, 0, 2 * CM_PAGE );
    memset( shadow + 10 * CM_CHUNK, 0, 2 * CM_PAGE );
    page_state[10 * CM_CHUNK_PAGES] = page_state[10 * CM_CHUNK_PAGES + 1] = MAPPED;
    check_all();
    free( dst );
}

static void test_touch_wins(void)
{
    reset();
    fill_chunk( 20, 2 );
    assert( probe( 20 ) );
    now += CM_PROBE_AGE_NS;
    /* Touched while it was being compressed: the result is thrown away. */
    assert( pack_one( CM_PROBE_AGE_NS, 1 ) );
    assert( store.st.raced == 1 && !store.out_bytes && page_state[20 * CM_CHUNK_PAGES] == MAPPED );
    assert( !cm_candidate( &store, chunk_addr( 20 ), now + 1 ) );
    /* A region touched often is left alone, longer each time. */
    {
        unsigned int i;
        for (i = 0; i < CM_REGION_FAULTS; i++) cm_touched( &store, chunk_addr( 21 ), now );
        assert( !cm_candidate( &store, chunk_addr( 22 ), now + CM_REGION_PAUSE_NS - 1 ) );
        assert( cm_candidate( &store, chunk_addr( 22 ), now + CM_REGION_PAUSE_NS ) );
        for (i = 0; i < CM_REGION_FAULTS; i++) cm_touched( &store, chunk_addr( 21 ), now + CM_REGION_WINDOW_NS );
        assert( !cm_candidate( &store, chunk_addr( 22 ), now + CM_REGION_WINDOW_NS + 2 * CM_REGION_PAUSE_NS - 1 ) );
    }
    now += CM_REGION_PAUSE_MAX_NS;
}

static void test_room_and_compaction(void)
{
    unsigned int c, stored = 0;
    size_t before;

    reset();
    /* No room and no spare: nothing is taken, and the chunk stays probed. */
    fill_chunk( 30, 2 );
    assert( probe( 30 ) );
    now += CM_PROBE_AGE_NS;
    fail_segments = 1;
    assert( !cm_can_accept( &store ) );
    assert( pack_one( CM_PROBE_AGE_NS, 0 ) && store.st.no_room == 1 && page_state[30 * CM_CHUNK_PAGES] == PROBED );
    fail_segments = 0;
    assert( !cm_refill_spare( &store ) && cm_can_accept( &store ) );
    assert( pack_one( CM_PROBE_AGE_NS, 0 ) && page_state[30 * CM_CHUNK_PAGES] == OUT );
    /* Many chunks of noise-ish data fill segments; most come back, and the
     * segments left mostly empty are copied together. */
    for (c = 32; c < CHUNKS; c++)
    {
        size_t i;
        unsigned char *at = guest + (size_t)c * CM_CHUNK;
        for (i = 0; i < CM_CHUNK; i++) at[i] = (unsigned char)(i % 1024 < 256 ? rnd() : (i / 512) ^ c);
        memcpy( shadow + (size_t)c * CM_CHUNK, at, CM_CHUNK );
        assert( probe( c ) );
    }
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) stored++;
    assert( stored == CHUNKS - 32 );
    assert( store.segment_count >= 1 );
    for (c = 32; c < CHUNKS; c += 1) if (c % 5) fault( c * CM_CHUNK_PAGES );
    before = store.segment_bytes;
    while (cm_compact( &store )) {}
    assert( store.segment_bytes <= before && store.st.compacted_bytes );
    check_all();
    printf( "compaction: %llu bytes copied, %u segments allocated\n", store.st.compacted_bytes, segment_allocs );
}

/* Short of memory, segments up to three quarters full are copied together too
 * (early builds ended with 420-450 MB of segments for 272-277 MB):
 * two thirds live, the rule of half leaves them, this one frees some. */
static void test_compact_short(void)
{
    unsigned int c, stored = 0, rounds = 0;
    size_t half, after;
    int released;

    reset();
    for (c = 32; c < CHUNKS; c++)
    {
        size_t i;
        unsigned char *at = guest + (size_t)c * CM_CHUNK;
        for (i = 0; i < CM_CHUNK; i++) at[i] = (unsigned char)(i % 1024 < 600 ? rnd() : (i / 512) ^ c);
        memcpy( shadow + (size_t)c * CM_CHUNK, at, CM_CHUNK );
        assert( probe( c ) );
    }
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) stored++;
    assert( stored == CHUNKS - 32 && store.segment_count >= 3 );
    for (c = 32; c < CHUNKS; c++)
    {
        unsigned int p;

        if (c % 5 >= 2) continue;   /* two of five back: segments three fifths live */
        for (p = 0; p < CM_CHUNK_PAGES; p++) fault( c * CM_CHUNK_PAGES + p );   /* all of it back */
    }
    while (cm_compact( &store )) {}
    half = store.segment_bytes;
    do cm_compact_below( &store, CM_COMPACT_LIVE_SHORT, &released ); while (released && ++rounds < 64);
    after = store.segment_bytes;
    assert( rounds >= 1 && after < half );
    check_all();
    printf( "compaction short of memory: %zu KB of segments after the rule of half, %zu KB after, %u segments freed\n",
            half >> 10, after >> 10, rounds );
}

/* Chunk c filled with r random bytes in every KB, the rest a pattern: r = 16
 * packs to ~1 KB, r = 600 to ~40 KB. */
static void fill_random( unsigned int c, unsigned int r )
{
    size_t i;
    unsigned char *at = guest + (size_t)c * CM_CHUNK;

    for (i = 0; i < CM_CHUNK; i++) at[i] = (unsigned char)(i % 1024 < r ? rnd() : (i / 512) ^ c);
    memcpy( shadow + (size_t)c * CM_CHUNK, at, CM_CHUNK );
}

static unsigned int segments_held(void)
{
    unsigned int i, n = 0;

    for (i = 0; i < store.segment_count; i++) n += !!store.segments[i].base;
    return n;
}

/* The sample's entropy in bits a byte, which [MEMDETAIL] counts the raw
 * verify by: none for one byte repeated, 1 for two halves, 8 for every byte
 * value as often. */
static void test_entropy_bits(void)
{
    static unsigned char chunk[CM_CHUNK];
    size_t i;

    memset( chunk, 0x5a, sizeof(chunk) );
    assert( cm_entropy_bits( chunk ) < 0.01f && !cm_entropy_raw( chunk ) );
    for (i = 0; i < sizeof(chunk); i++) chunk[i] = (unsigned char)(i & 1);
    assert( cm_entropy_bits( chunk ) > 0.99f && cm_entropy_bits( chunk ) < 1.01f );
    for (i = 0; i < sizeof(chunk); i++) chunk[i] = (unsigned char)i;
    assert( cm_entropy_bits( chunk ) > 7.99f && cm_entropy_bits( chunk ) < 8.01f && cm_entropy_raw( chunk ) );
}

/* Compaction short of memory until it does nothing more, a segment let go
 * taken back by the pool at once: how many went. */
static unsigned int compact_dry( int shift )
{
    unsigned int freed = 0, rounds = 0;
    int released;

    store.no_shift = !shift;
    for (;;)
    {
        unsigned long long shifts = store.st.shifts;

        cm_compact_below( &store, CM_COMPACT_LIVE_SHORT, &released );
        if (store.spare)
        {
            seg_free( NULL, store.spare );
            store.spare = NULL;
            store.segment_bytes -= CM_SEGMENT;
            freed++;
        }
        if ((!released && store.st.shifts == shifts) || ++rounds == 256) break;
    }
    assert( rounds < 256 );
    store.no_shift = 0;
    return freed;
}

/* With no spare, no arena for a segment and the open one full, compaction had
 * nowhere to copy to, and segments half empty stayed so while the probes
 * found no room: a segment is moved down in place
 * instead, and takes what the next one holds. */
static void test_shift(void)
{
    unsigned int c, held, plain, freed;
    uint32_t gap, gained;

    /* One segment: a small chunk at its start back with the program, the big
     * one after it moved down over it -- overlapping where it was. */
    reset();
    for (c = 32; c < 42; c++)
    {
        fill_random( c, c == 32 ? 16 : 600 );
        assert( probe( c ) );
    }
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    assert( cm_find( &store, chunk_addr( 32 ) )->state == CM_STORED );
    gap = cm_slot( cm_find( &store, chunk_addr( 32 ) )->length );
    assert( gap < cm_find( &store, chunk_addr( 33 ) )->length );
    for (c = 0; c < CM_CHUNK_PAGES; c++) fault( 32 * CM_CHUNK_PAGES + c );
    gained = cm_shift_segment( &store, cm_find( &store, chunk_addr( 33 ) )->segment );
    assert( gained == gap && cm_find( &store, chunk_addr( 33 ) )->offset == 0 );
    assert( store.st.shifts == 1 );
    check_all();

    /* Segments three fifths live, nothing to copy into: no arena for a new
     * segment, and a segment let go is taken by the pool at once. */
    reset();
    for (c = 0; c < CHUNKS; c++)
    {
        fill_random( c, 600 );
        assert( probe( c ) );
    }
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    assert( segments_held() >= 3 );
    for (c = 0; c < CHUNKS; c++)
    {
        unsigned int p;

        if (c % 5 >= 2) continue;
        for (p = 0; p < CM_CHUNK_PAGES; p++) fault( c * CM_CHUNK_PAGES + p );
    }
    fail_segments = 1;
    held = segments_held();
    /* Without the move: what the open one takes, then nothing. */
    plain = compact_dry( 0 );
    assert( !store.st.shifts && !plain );
    /* With it: segments go. */
    freed = compact_dry( 1 );
    assert( store.st.shifts && freed );
    check_all();
    printf( "shift: of %u segments three fifths live, none given back without moving down in place, %u with it "
            "(%llu moves, %llu KB moved)\n", held, freed, store.st.shifts, store.st.shifted_bytes >> 10 );
}

/* Chunks a rush packed at the fast level are packed again from their own
 * bytes when the helper is idle: smaller, still right after an
 * unpack, and a chunk unpacked or moved in between is left as it is. */
static void test_repack(void)
{
    static unsigned char old[CM_STORED_MAX], plain[CM_CHUNK], again[CM_STORED_MAX];
    struct cm_repack job;
    uintptr_t cursor = 0;
    unsigned int c, taken = 0, put = 0;
    unsigned long long before;
    size_t length;

    reset();
    for (c = 40; c < 72; c++)
    {
        fill_chunk( c, 2 );
        assert( probe( c ) );
    }
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    for (c = 40; c < 72; c++)
    {
        struct cm_chunk *chunk = cm_find( &store, chunk_addr( c ) );
        assert( chunk && chunk->state == CM_STORED );
        chunk->fast = 1;
    }
    /* Not while they are young, likely unpacked again soon. */
    assert( !cm_repack_take( &store, &cursor, 64, old, &job, now + CM_REPACK_AGE_NS - 1 ) );
    now += CM_REPACK_AGE_NS;
    cursor = 0;
    /* Moved by compaction, or unpacked, after it was taken: not put back. */
    assert( cm_repack_take( &store, &cursor, 64, old, &job, now ) );
    {
        unsigned int p, first = (unsigned int)((job.addr - (uintptr_t)guest) / CM_PAGE);

        for (p = 0; p < CM_CHUNK_PAGES; p++) fault( first + p );   /* all of it back */
        assert( !cm_repack_put( &store, &job, old, job.length / 2 ) && store.st.repack_raced == 1 );
    }
    before = store.stored_bytes;
    cursor = 0;
    while (cm_repack_take( &store, &cursor, 64, old, &job, now ))
    {
        taken++;
        assert( !decompress( NULL, plain, CM_CHUNK, old, job.length ) && fp_xxh64( plain, CM_CHUNK ) == job.check );
        length = ZSTD_compressCCtx( cctx, again, sizeof(again), plain, CM_CHUNK, 19 );
        assert( !ZSTD_isError( length ) );
        put += (unsigned int)cm_repack_put( &store, &job, again, length );
    }
    assert( taken >= 30 && put >= 1 && store.stored_bytes < before && store.st.repacked == put );
    /* Nothing packed at the fast level is left to take. */
    cursor = 0;
    assert( !cm_repack_take( &store, &cursor, 4096, old, &job, now ) );
    check_all();
    printf( "repack: %u taken, %u put back, %llu bytes saved, %llu raced\n", taken, put, store.st.repack_saved,
            store.st.repack_raced );
}

static void test_thrash(void)
{
    unsigned int i;
    reset();
    for (i = 0; i < CM_THRASH_SECONDS; i++)
        cm_note_unpacked( &store, CM_THRASH_BYTES, (UINT64_C(5000) + i) * CM_SECOND_NS );
    assert( store.st.thrash == 1 && cm_paused( &store, UINT64_C(5002) * CM_SECOND_NS ) );
    assert( !cm_paused( &store, UINT64_C(5002) * CM_SECOND_NS + CM_THRASH_PAUSE_NS ) );
}

/* ---- Records forgotten as their time runs out (cm_expire), and a range let
 * go (cm_forget): along the tree from where they start, never from its first
 * record or a lookup for every 64 KB. An earlier build walked half the tree each round of
 * the background, ~2.5 ms of mapping_mutex in every 100 ms on Mewgenics'
 * plateau with ~41,000 records. ---- */
#define FAR_RECORDS 50000
static uintptr_t far_addr( unsigned int i ) { return (uintptr_t)0x7000000000ull + (uintptr_t)i * CM_CHUNK; }

static void test_expire(void)
{
    uintptr_t cursor;
    unsigned int i, calls = 0;

    reset();
    /* Chunks touched lately, far from the guest: left alone a minute. */
    for (i = 0; i < FAR_RECORDS; i++)
    {
        struct cm_chunk *chunk = cm_record( &store, far_addr( i ) );
        assert( chunk );
        cm_keep( &store, chunk, now + CM_HOT_NS );
    }
    /* A round from near the end looks at its budget of records, no more. */
    cursor = far_addr( FAR_RECORDS - 1000 );
    rb_steps = 0;
    cm_expire( &store, now, 256, &cursor );
    assert( rb_steps <= 256 && cursor == far_addr( FAR_RECORDS - 1000 + 256 ) );
    assert( store.records == FAR_RECORDS );   /* nothing ran out yet */
    /* Once their time is over, rounds from the start forget them all, and the
     * cursor comes back to 0 at the end of the tree. */
    cursor = 0;
    do
    {
        cm_expire( &store, now + CM_HOT_NS, 256, &cursor );
        calls++;
    } while (cursor && calls < 1000);
    assert( !cursor && !store.records && calls == (FAR_RECORDS + 255) / 256 );
    /* A hundred records spread over 100 GB, let go in one call: as many steps,
     * not a lookup for each of its 1.6 million chunks. */
    for (i = 0; i < 100; i++)
    {
        struct cm_chunk *chunk = cm_record( &store, (uintptr_t)0x100000000000ull + ((uintptr_t)i << 30) );
        assert( chunk );
        cm_keep( &store, chunk, now + CM_HOT_NS );
    }
    rb_lookups = rb_steps = 0;
    cm_forget( &store, (uintptr_t)0x100000000000ull - CM_PAGE, (size_t)100 << 30 );
    assert( !store.records && rb_lookups < 1000 && rb_steps <= 100 );
    printf( "expiry: a round looks at its 256 records from the cursor on; 100 records over 100 GB let go in "
            "%llu steps and %llu lookups\n", rb_steps, rb_lookups );
}

/* ---- The pace (cm_pace), against Mewgenics' loading screen ----
 * A log with compression on: the program's memory by time, MB; it ran
 * out at about 61.6 s with 2408 MB taken and 96 free.
 * Past the log it grows on at 84 MB/s to a peak the game was never seen to
 * reach on the console: 3000, 3400 or 4100 MB (4120 on a PC). */
static const double load_trace[][2] = { { 16, 136 }, { 26, 432 }, { 36, 808 }, { 46, 1212 }, { 57, 1988 },
                                        { 62, 2408 } };
#define REPLAY_CEILING 2430.0   /* MB the program can have at all */
#define MB 1048576.0

static double load_demand( double t, double peak )
{
    unsigned int i;

    if (t <= load_trace[0][0]) return load_trace[0][1];
    for (i = 1; i < sizeof(load_trace) / sizeof(load_trace[0]); i++)
        if (t <= load_trace[i][0])
            return load_trace[i - 1][1] + (load_trace[i][1] - load_trace[i - 1][1]) * (t - load_trace[i - 1][0]) /
                   (load_trace[i][0] - load_trace[i - 1][0]);
    t = load_trace[i - 1][1] + 84 * (t - load_trace[i - 1][0]);
    return t < peak ? t : peak;
}

struct replay
{
    double peak, incompressible, hot, speed;   /* MB a second one compressor does */
    int old_pace;                                   /* the old numbers: 8 MB/s, probes 5 s old, nobody helps */
    double out_of_memory;                      /* when, or 0 */
    double peak_used, flips;
};

/* Steps of 0.1 s: the program takes memory as the log says; the background
 * compresses the round's budget (one compressor at most), the allocating
 * threads help with what cm_assist_bytes says (another), out of what was
 * allocated min_age ago and is not hot; a chunk saves 0.81 of itself (x4.5,
 * 15 % of one word) unless incompressible, which the sample tells for 1/16
 * of the work. */
static void replay_run( struct replay *r )
{
    const double s_packed = 0.85 * (1 - 1 / 4.5) + 0.15;
    struct cm_policy policy;
    struct cm_feedback feedback = { 0, 0, 0 };
    double t, taken = 0, saved = 0, carry = 0, previous = load_demand( 16, r->peak );
    unsigned int chunk = 0;
    int was_working = 0;

    cm_pace_init( &policy, UINT64_C(16) * CM_SECOND_NS, 0 );
    r->out_of_memory = r->peak_used = r->flips = 0;
    for (t = 16; t < 130; t += 0.1)
    {
        double demand = load_demand( t, r->peak ), free = REPLAY_CEILING - (demand - saved), work, cold, cost, in;
        uint64_t now = (uint64_t)(t * CM_SECOND_NS);

        if (demand - saved > r->peak_used) r->peak_used = demand - saved;
        if (free <= 0)
        {
            r->out_of_memory = t;
            return;
        }
        cm_pace( &policy, (size_t)(free * MB), (size_t)(free * MB), (unsigned long long)(saved * MB), &feedback, now );
        work = policy.budget / MB;
        if (r->old_pace && work > 0.8) work = 0.8;
        if (work > r->speed * 0.1) work = r->speed * 0.1;
        if (policy.assist && !r->old_pace)
        {
            double help = cm_assist_bytes( &policy, (size_t)((demand - previous > 0 ? demand - previous : 0) * MB) ) / MB;
            work += help < r->speed * 0.1 ? help : r->speed * 0.1;
        }
        if ((work > 0) != was_working) r->flips++;
        was_working = work > 0;
        previous = demand;
        cost = (1 - r->incompressible) + r->incompressible / 16;
        cold = (1 - r->hot) * load_demand( t - (r->old_pace ? 5.0 : policy.min_age_ns / (double)CM_SECOND_NS ), r->peak ) - taken;
        in = work / cost;
        if (in > cold) in = cold;
        if (in <= 0) continue;
        taken += in;
        /* Every chunk tells the pace what it saved. */
        for (carry += in * 16; carry >= 1; carry -= 1, chunk++)
        {
            int raw = (chunk % 100) < (unsigned int)(r->incompressible * 100);
            cm_pace_packed( &policy, raw ? 0 : (size_t)(CM_CHUNK * s_packed), raw );
            if (!raw) saved += s_packed / 16;
        }
    }
}

static void test_pace(void)
{
    struct cm_policy policy;
    struct cm_feedback feedback = { 0, 0, 0 };
    struct replay r;
    uint64_t t = UINT64_C(1000) * CM_SECOND_NS;
    unsigned int i;
    double peaks[3] = { 3000, 3400, 4100 }, shares[2] = { 0, 0.3 };

    /* No growth: no pressure, no budget, nothing woken, however long. */
    cm_pace_init( &policy, t, 0 );
    for (i = 0; i < 600; i++, t += CM_SAMPLE_NS)
        assert( !cm_pace( &policy, (size_t)900 << 20, (size_t)900 << 20, 0, &feedback, t ) && !policy.budget );
    assert( policy.time_left_ns > 1e17 && !policy.assist );
    /* At full pressure the probe waits a second, not five. */
    for (i = 0; i < 100; i++, t += CM_SAMPLE_NS)
        cm_pace( &policy, (size_t)(300 - i) << 20, (size_t)(300 - i) << 20, 0, &feedback, t );
    assert( policy.u >= 1 && policy.min_age_ns <= CM_DIRECT_AGE_NS && policy.assist && policy.budget );
    /* A clock read before the lock, behind the last look. Nothing is
     * learned from it -- no demand of 10^25 bytes a second. */
    {
        double g_fast = policy.g_fast, g_slow = policy.g_slow;

        cm_pace( &policy, (size_t)150 << 20, (size_t)150 << 20, 0, &feedback, t - CM_SAMPLE_NS - CM_SAMPLE_NS / 4 );
        assert( policy.g_fast == g_fast && policy.g_slow == g_slow );
    }
    /* Stuck below the floor, the program refused and asking for nothing: the
     * budget does not fall to nothing with the growth (94 MB free). */
    for (i = 0; i < 300; i++, t += CM_SAMPLE_NS)
        cm_pace( &policy, (size_t)94 << 20, (size_t)94 << 20, 0, &feedback, t );
    assert( policy.u >= 1 && policy.g_fast < 1048576 &&
            policy.budget * (CM_SECOND_NS / CM_SAMPLE_NS) >= (unsigned long long)(CM_OFF_FREE - ((size_t)94 << 20)) );
    /* A sample of demand is bounded: a jump in free memory teaches no rate past it. */
    cm_pace( &policy, (size_t)3000 << 20, (size_t)3000 << 20, 0, &feedback, t += CM_SAMPLE_NS );
    assert( policy.g_fast >= -CM_DEMAND_MAX && policy.g_slow >= -CM_DEMAND_MAX );
    /* A run that ran short before keeps more free: pressure starts above the
     * usual watermark, with no growth at all, and stops only above it too. */
    cm_pace_init( &policy, t, 0 );
    policy.learned = (size_t)1024 << 20;
    for (i = 0; i < 50; i++, t += CM_SAMPLE_NS)
        cm_pace( &policy, (size_t)1200 << 20, (size_t)1200 << 20, 0, &feedback, t );
    assert( policy.background && policy.u > 0 && policy.budget );
    /* And it waits a second, not the 3.5 s of its pressure. */
    assert( policy.min_age_ns <= CM_PROBE_AGE_LOW_NS );
    /* And it is in a rush at any pressure while the background works. */
    assert( policy.u < CM_RUSH_U && policy.rush );
    /* Touched probes raise hotness, yet in a rush min_age_ns stays at 1 s;
     * without a rush it doubles via age_shift. */
    feedback.probed += 100;
    feedback.soft_faults += 50;
    for (i = 0; i < 110; i++, t += CM_SAMPLE_NS)
        cm_pace( &policy, (size_t)1200 << 20, (size_t)1200 << 20, 0, &feedback, t );
    assert( policy.age_shift >= 1 && policy.rush && policy.min_age_ns == CM_PROBE_AGE_LOW_NS );
    /* What was learned is a head start for the climb. Once
     * compression saved as much, and the program stopped growing, it counts
     * no more: Mewgenics once stood on its level with 650-890 MB free and the
     * background, aiming at 2176 MB, packed 4.1 GB there and unpacked 3.4 GB
     * of it again. Here 1200 MB free, 1100 MB saved, no growth: nothing works. */
    {
        unsigned long long saved = 0;

        assert( policy.learning );
        for (i = 0; i < 110; i++, t += CM_SAMPLE_NS)   /* saving climbs 100 MB/s: the program grows */
            cm_pace( &policy, (size_t)1200 << 20, (size_t)1200 << 20, saved += (unsigned long long)10 << 20,
                     &feedback, t );
        assert( policy.learning && policy.rush );
        for (i = 0; i < 600; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)1200 << 20, (size_t)1200 << 20, saved, &feedback, t );
        assert( policy.learned_given && !policy.learning && !policy.background && !policy.rush && !policy.budget );
        /* The usual watermarks still hold: below 512 MB it works, as before. */
        for (i = 0; i < 20; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)400 << 20, (size_t)400 << 20, saved, &feedback, t );
        assert( policy.background && policy.u > 0 && policy.budget );
        for (i = 0; i < 600; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)1200 << 20, (size_t)1200 << 20, saved, &feedback, t );
        assert( !policy.background && !policy.learning );
        /* It grows again, 40 MB/s: what was learned counts again within seconds. */
        for (i = 0; i < 100; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)(1200 - 4 * i) << 20, (size_t)(1200 - 4 * i) << 20, saved, &feedback, t );
        assert( policy.learning && policy.background && policy.rush );
    }
    /* Not given in full and the program no longer growing,
     * what was learned counts for the first minute of compression only.
     * Mewgenics once stood at 1531 MB saved of 1536 learned and the
     * background aimed at 2176 MB free for 80 s of no growth. */
    cm_pace_init( &policy, t, 0 );
    policy.learned = (size_t)1536 << 20;
    {
        unsigned long long saved = 0;
        uint64_t first;

        for (i = 0; i < 300; i++, t += CM_SAMPLE_NS)   /* 30 s at 300 MB free, saving 40 MB/s: it grows */
            cm_pace( &policy, (size_t)300 << 20, (size_t)300 << 20, saved += (unsigned long long)4 << 20,
                     &feedback, t );
        first = policy.first_active_ns;
        assert( first && policy.learning && policy.background && !policy.learned_given );
        for (i = 0; i < 250; i++, t += CM_SAMPLE_NS)   /* 25 s on a plateau, 1200 MB saved */
            cm_pace( &policy, (size_t)300 << 20, (size_t)300 << 20, saved, &feedback, t );
        assert( t - first < CM_LEARN_FIRST_NS && policy.learning );   /* the head start holds */
        for (i = 0; i < 150; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)300 << 20, (size_t)300 << 20, saved, &feedback, t );
        /* Past the first minute and 20 s with no growth: the usual watermarks only. */
        assert( !policy.learned_given && !policy.learning && policy.background );
        /* It grows again: back within seconds, given or not. */
        for (i = 0; i < 100; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)300 << 20, (size_t)300 << 20, saved += (unsigned long long)4 << 20,
                     &feedback, t );
        assert( policy.learning );
    }
    cm_pace_init( &policy, t, 0 );
    for (i = 0; i < 50; i++, t += CM_SAMPLE_NS)
        cm_pace( &policy, (size_t)480 << 20, (size_t)480 << 20, 0, &feedback, t );
    assert( !policy.rush && !policy.age_shift );
    {
        uint64_t base_age = policy.min_age_ns;
        feedback.probed += 100;
        feedback.soft_faults += 50;
        for (i = 0; i < 110; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)480 << 20, (size_t)480 << 20, 0, &feedback, t );
        assert( !policy.rush && policy.age_shift >= 1 && policy.min_age_ns >= base_age * 2 );
    }
    cm_pace_init( &policy, t, 0 );
    for (i = 0; i < 50; i++, t += CM_SAMPLE_NS)
        assert( !cm_pace( &policy, (size_t)1200 << 20, (size_t)1200 << 20, 0, &feedback, t ) && !policy.budget );
    /* Mewgenics' level, free above the mark by the pool's pages,
     * the heap at 85 MB. The heap presses alone, every round, below a rush
     * and with no thread made to help; on as arenas come back, until the
     * heap is above CM_HEAP_OFF. */
    {
        unsigned long long saved = 0;
        unsigned int working = 0;

        cm_pace_init( &policy, t, 0 );
        for (i = 0; i < 50; i++, t += CM_SAMPLE_NS)
        {
            cm_pace( &policy, (size_t)700 << 20, (size_t)85 << 20, saved += (unsigned long long)1 << 20, &feedback, t );
            if (i >= 30 && policy.background && policy.budget) working++;
        }
        assert( working == 20 && policy.heap_u > 0 && policy.u <= CM_HEAP_U && !policy.rush && !policy.assist );
        for (i = 0; i < 40; i++, t += CM_SAMPLE_NS)
        {
            size_t heap = ((size_t)85 + 2 * i) << 20;

            cm_pace( &policy, (size_t)700 << 20, heap, saved += (unsigned long long)1 << 20, &feedback, t );
            if (heap < CM_HEAP_OFF) assert( policy.background && policy.heap_u > 0 );
        }
        assert( !policy.background && !policy.budget && !policy.heap_u && !policy.heap_gave_up );
        printf( "pace: the heap at 85 MB with 700 MB free presses until it is back above %zu MB\n", CM_HEAP_OFF >> 20 );

        /* The heap no better while 128 MB is saved: holes in arenas in use,
         * not arenas. Compression gives up for CM_HEAP_RETRY_NS, then tries again. */
        cm_pace_init( &policy, t, 0 );
        for (i = 0; i < 200 && !policy.heap_gave_up; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)700 << 20, (size_t)85 << 20, saved += (unsigned long long)1 << 20, &feedback, t );
        assert( policy.heap_gave_up == 1 && !policy.heap_u && !policy.budget && i >= 128 && i < 140 );
        for (i = 0; i < 200; i++, t += CM_SAMPLE_NS)
        {
            cm_pace( &policy, (size_t)700 << 20, (size_t)85 << 20, saved, &feedback, t );
            if (i < 290) assert( !policy.heap_u );
        }
        for (i = 0; i < 120; i++, t += CM_SAMPLE_NS)
            cm_pace( &policy, (size_t)700 << 20, (size_t)85 << 20, saved, &feedback, t );
        assert( policy.heap_u > 0 && policy.background && policy.budget && policy.heap_gave_up == 1 );
        printf( "pace: 128 MB saved with the heap no better: given up for %u s, then tried again\n",
                (unsigned int)(CM_HEAP_RETRY_NS / CM_SECOND_NS) );
    }

    /* The old numbers on the same trace: out of memory before 64 s whatever the data. */
    memset( &r, 0, sizeof(r) );
    r.peak = 3400; r.hot = 0.28; r.speed = 70; r.old_pace = 1;
    replay_run( &r );
    printf( "pace: the old numbers run out at %.1f s\n", r.out_of_memory );
    assert( r.out_of_memory && r.out_of_memory < 64 );
    /* The pace holds to a peak of 4100 MB with up to 30 % incompressible.
     * At 4100 and 30 % the cold memory itself runs out: 72 % of it cold, a
     * second old at least, saves 2426 MB of a 2430 MB ceiling at the very
     * end -- no pace does better (the model passes there by
     * 6 MB); what the pace must do is keep up all the way up, and then it
     * fails, if at all, only on the last seconds of the climb. */
    for (i = 0; i < 6; i++)
    {
        memset( &r, 0, sizeof(r) );
        r.peak = peaks[i % 3]; r.incompressible = shares[i / 3]; r.hot = 0.28; r.speed = 70;
        replay_run( &r );
        printf( "pace: peak %.0f MB, %.0f %% incompressible: %s %.1f, at most %.0f MB taken, %.0f switches\n", r.peak,
                r.incompressible * 100, r.out_of_memory ? "out of memory at" : "holds", r.out_of_memory, r.peak_used,
                r.flips );
        if (r.peak == 4100 && r.incompressible > 0.25) assert( !r.out_of_memory || r.out_of_memory > 80 );
        else assert( !r.out_of_memory );
    }
    memset( &r, 0, sizeof(r) );
    r.peak = 4100; r.incompressible = 0.25; r.hot = 0.28; r.speed = 70;
    replay_run( &r );
    printf( "pace: peak 4100 MB, 25 %% incompressible: %s, at most %.0f MB taken\n",
            r.out_of_memory ? "out of memory" : "holds", r.peak_used );
    assert( !r.out_of_memory );

    /* What a run that needed 1670 MB saving 0.57 a byte asks of the next: a
     * head start for one compressor at 70 MB/s; a small need asks nothing. */
    assert( cm_learned_t_hi( (unsigned long long)1670 << 20, 0.57 ) > 49.0 * CM_SECOND_NS &&
            cm_learned_t_hi( (unsigned long long)1670 << 20, 0.57 ) < 51.0 * CM_SECOND_NS );
    assert( cm_learned_t_hi( (unsigned long long)100 << 20, 0.6 ) == CM_T_HI_NS );
    cm_pace_init( &policy, t, cm_learned_t_hi( (unsigned long long)1670 << 20, 0.57 ) );
    assert( policy.t_hi_ns > CM_T_HI_NS );

    /* Steady growth, 40 MB/s, compression keeping up: the background does not
     * flap on and off (demand counts what compression saved). */
    {
        double free = 1500, saved = 0;
        unsigned int flips = 0, on = 0;

        cm_pace_init( &policy, t, 0 );
        for (i = 0; i < 1200; i++, t += CM_SAMPLE_NS)
        {
            double got;

            free -= 4;   /* 40 MB/s taken */
            cm_pace( &policy, (size_t)(free * MB), (size_t)(free * MB), (unsigned long long)(saved * MB), &feedback, t );
            got = policy.budget / MB * 0.8;   /* what the round's budget saves */
            if (got > 7) got = 7;
            free += got;
            saved += got;
            if ((policy.budget > 0) != on) flips++;
            on = policy.budget > 0;
        }
        printf( "pace: steady growth, %u switches in 120 s, %.0f MB free at the end\n", flips, free );
        assert( flips <= 4 && free > 128 );
    }
}

/* The sample tells noise without compressing it whole, and a region of noise
 * is left alone. */
static void test_sample(void)
{
    unsigned int c;

    reset();
    for (c = 64; c < 64 + CM_REGION_INCOMPRESSIBLE + 2; c++) fill_chunk( c, 3 );
    fill_chunk( 96, 2 );
    for (c = 64; c < 64 + CM_REGION_INCOMPRESSIBLE; c++) assert( probe( c ) );
    assert( probe( 96 ) );
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    /* Noise: kept as it is, told by the sample alone; the picture-like chunk packs. */
    assert( store.st.incompressible == CM_REGION_INCOMPRESSIBLE && store.st.sampled_out == CM_REGION_INCOMPRESSIBLE );
    assert( page_state[96 * CM_CHUNK_PAGES] == OUT );
    /* Eight in a row: the rest of their 2 MB region is not tried for a while. */
    assert( !cm_candidate( &store, chunk_addr( 64 + CM_REGION_INCOMPRESSIBLE ), now + CM_HOT_NS ) );
    assert( cm_candidate( &store, chunk_addr( 64 + CM_REGION_INCOMPRESSIBLE ), now + CM_INCOMPRESSIBLE_NS ) );
    now += CM_INCOMPRESSIBLE_NS;
    /* Noise whose sampled places happen to pack: compressed whole, found
     * worse than CM_STORED_MAX, and kept as it is all the same. */
    {
        unsigned char *at = guest + (size_t)100 * CM_CHUNK;
        unsigned int k;

        fill_chunk( 100, 3 );
        for (k = 0; k < 4; k++) memset( at + k * (CM_CHUNK / 4) + CM_CHUNK / 8, 0, CM_SAMPLE / 4 );
        memcpy( shadow + (size_t)100 * CM_CHUNK, at, CM_CHUNK );
        assert( probe( 100 ) );
        now += CM_PROBE_AGE_NS;
        assert( pack_one( CM_PROBE_AGE_NS, 0 ) );
        assert( store.st.incompressible == CM_REGION_INCOMPRESSIBLE + 1 &&
                store.st.sampled_out == CM_REGION_INCOMPRESSIBLE );
        assert( page_state[100 * CM_CHUNK_PAGES] == MAPPED );
    }
}

/* ---- The sample before the probe ----
 * An early build took out 1.1 GB of Mewgenics' noise and put it back 64 KB at a time:
 * a page table on both sides each, for nothing. The sample on the chunk
 * still mapped says what cm_pack's would; noise is left mapped, alone as raw. */
static void test_presample(void)
{
    static unsigned char strip[CM_SAMPLE], out[CM_SAMPLE], out_buffer[CM_STORED_MAX];
    struct cm_packed packed;
    unsigned int c;

    reset();
    for (c = 120; c < 124; c++) fill_chunk( c, c & 1 ? 3 : 2 );
    for (c = 120; c < 124; c++)
    {
        int raw = cm_sample_raw( guest + (size_t)c * CM_CHUNK, strip, out, compress, NULL );

        cm_pack( guest + (size_t)c * CM_CHUNK, out_buffer, compress, NULL, &packed );
        assert( raw == (c & 1) && raw == (packed.kind == CM_PACK_RAW && packed.sampled) );
        if (!raw) continue;
        assert( cm_candidate( &store, chunk_addr( c ), now ) );
        cm_note_raw( &store, chunk_addr( c ), now );
        assert( !cm_candidate( &store, chunk_addr( c ), now + CM_HOT_NS ) );
        assert( page_state[c * CM_CHUNK_PAGES] == MAPPED );
    }
    assert( store.st.presampled == 2 && store.st.incompressible == 2 && store.raw_chunks == 2 && !store.st.probed );
    /* The entropy of the same sample says the same, at a fraction
     * of the cost; and the log2 behind it is close. */
    for (c = 120; c < 124; c++)
        assert( cm_entropy_raw( guest + (size_t)c * CM_CHUNK ) == (int)(c & 1) );
    fill_chunk( 124, 0 );
    assert( !cm_entropy_raw( guest + (size_t)124 * CM_CHUNK ) );
    {
        float x;
        for (x = 1.5f; x < 5000; x *= 1.37f)
        {
            float d = cm_log2( x ) - (float)(log( x ) / log( 2 ));
            assert( d < 0.01f && d > -0.01f );
        }
    }
    /* Let go like any raw chunk when the memory is allocated again. */
    assert( cm_unhold( &store, chunk_addr( 121 ), CM_CHUNK ) == 1 && store.raw_chunks == 1 );
    assert( cm_candidate( &store, chunk_addr( 121 ), now ) );
    /* Eight presampled raw chunks keep only themselves, never locking their 2 MB region. */
    for (c = 128; c < 128 + CM_REGION_INCOMPRESSIBLE; c++)
    {
        fill_chunk( c, 3 );
        assert( cm_candidate( &store, chunk_addr( c ), now ) );
        cm_note_raw( &store, chunk_addr( c ), now );
        assert( !cm_candidate( &store, chunk_addr( c ), now ) );
    }
    fill_chunk( 128 + CM_REGION_INCOMPRESSIBLE, 2 );
    assert( !cm_region_of( &store, chunk_addr( 128 ) )->raw_ns );
    assert( cm_candidate( &store, chunk_addr( 128 + CM_REGION_INCOMPRESSIBLE ), now ) );
}

/* ---- In a rush, what was touched comes back in seconds ----
 * Mewgenics reads what it just loaded once more a few seconds later; an earlier build
 * left such chunks alone a minute and their regions 30 s and more. */
static void test_rush(void)
{
    struct cm_chunk *chunk;
    unsigned int i;
    uint64_t rng_kept;

    reset();
    chunk = cm_record( &store, chunk_addr( 200 ) );
    assert( chunk );
    chunk->state = CM_PROBED;
    list_add_tail( &store.probed, &chunk->link );
    store.probed_bytes += CM_CHUNK;
    for (i = 0; i < CM_REGION_FAULTS; i++) cm_touched( &store, chunk_addr( 200 ), now );
    assert( cm_find( &store, chunk_addr( 200 ) )->state == CM_KEEP );
    store.rush = 0;
    assert( !cm_candidate( &store, chunk_addr( 200 ), now + CM_HOT_RUSH_NS ) );
    assert( !cm_candidate( &store, chunk_addr( 201 ), now + CM_HOT_RUSH_NS ) );   /* its region too */
    store.rush = 1;
    assert( !cm_candidate( &store, chunk_addr( 201 ), now + CM_HOT_RUSH_NS - 1 ) );
    assert( cm_candidate( &store, chunk_addr( 201 ), now + CM_HOT_RUSH_NS ) );
    assert( cm_candidate( &store, chunk_addr( 200 ), now + CM_HOT_RUSH_NS ) );
    store.rush = 0;

    /* A chunk unpacked for the game holds its minute in a
     * rush too -- an earlier build unpacked 70 % of what it packed, each chunk about
     * twice -- and goes again after CM_HOT_RUSH_NS only when memory runs out
     * now (acute), as before. The random sequence of the tests after it is
     * kept as it was: test_concurrent's counts depend on it. */
    rng_kept = rng;
    reset();
    fill_chunk( 150, 2 );
    assert( probe( 150 ) );
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    assert( cm_find( &store, chunk_addr( 150 ) )->state == CM_STORED );
    for (i = 0; i < CM_CHUNK_PAGES; i++) fault( 150 * CM_CHUNK_PAGES + i );
    chunk = cm_find( &store, chunk_addr( 150 ) );
    assert( chunk && chunk->state == CM_KEEP && chunk->restored );
    store.rush = 1;
    assert( !cm_candidate( &store, chunk_addr( 150 ), now + CM_HOT_RUSH_NS ) );
    assert( !cm_candidate( &store, chunk_addr( 150 ), now + CM_HOT_NS - 1 ) );
    store.acute = 1;
    assert( cm_candidate( &store, chunk_addr( 150 ), now + CM_HOT_RUSH_NS ) );
    store.acute = 0;
    store.rush = 0;
    /* Probed and touched again, it is only touched: short in a rush. */
    now += CM_HOT_NS;
    assert( probe( 150 ) && !cm_find( &store, chunk_addr( 150 ) )->restored );
    fault( 150 * CM_CHUNK_PAGES );
    store.rush = 1;
    assert( cm_candidate( &store, chunk_addr( 150 ), now + CM_HOT_RUSH_NS ) );
    store.rush = 0;
    check_all();
    rng = rng_kept;
}

/* ---- What did not compress, and the memory taken again ----
 * An early build left a chunk that did not compress alone for 300 s, and its 2 MB region
 * after eight in a row, whatever became of the memory. Mewgenics' loading
 * screen reads raw data, decodes it into pictures and frees it in seconds. */

/* The pace under pressure (memory falling 40 MB/s near the end) or with none,
 * and the store's hold from it, as cmem_sample_locked sets it. */
static void pace_hold( int pressure )
{
    struct cm_policy policy;
    struct cm_feedback feedback = { 0, 0, 0 };
    uint64_t t = UINT64_C(7000) * CM_SECOND_NS;
    unsigned int i;

    cm_pace_init( &policy, t, 0 );
    for (i = 0; i < 100; i++, t += CM_SAMPLE_NS)
    {
        size_t free = pressure ? ((size_t)900 << 20) - ((size_t)i << 22) : (size_t)900 << 20;
        cm_pace( &policy, free, free, 0, &feedback, t );
    }
    assert( pressure ? policy.u > 0 : policy.u == 0 );
    store.hold_ns = policy.hold_ns;
}

/* Raw data in chunks [first, first + count): probed, found incompressible. */
static void raw_data( unsigned int first, unsigned int count )
{
    unsigned int c;

    for (c = first; c < first + count; c++) fill_chunk( c, 3 );
    for (c = first; c < first + count; c++) assert( probe( c ) );
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    for (c = first; c < first + count; c++) assert( page_state[c * CM_CHUNK_PAGES] == MAPPED );
}

/* Pictures in chunks [first, first + count), probed and compressed if they
 * may be: how many went out. */
static unsigned int pictures( unsigned int first, unsigned int count )
{
    unsigned int c, out = 0;

    for (c = first; c < first + count; c++) fill_chunk( c, 2 );
    for (c = first; c < first + count; c++) probe( c );
    now += CM_PROBE_AGE_NS;
    while (pack_one( CM_PROBE_AGE_NS, 0 )) {}
    for (c = first; c < first + count; c++) out += page_state[c * CM_CHUNK_PAGES] == OUT;
    return out;
}

static void test_hold(void)
{
    unsigned int region = 2 * 1048576 / CM_CHUNK;   /* chunks in a region; guest starts on one */

    /* The loading screen under pressure: raw data in a region, then pictures
     * in its place, no system call between (the game's own heap). Before: not
     * looked at for 300 s. Now: the hold of 10 s, and they compress. */
    reset();
    pace_hold( 1 );
    raw_data( 4 * region, CM_REGION_INCOMPRESSIBLE + 2 );
    assert( store.raw_chunks == CM_REGION_INCOMPRESSIBLE + 2 );
    assert( !cm_candidate( &store, chunk_addr( 4 * region ), now ) );
    assert( !cm_candidate( &store, chunk_addr( 4 * region + 20 ), now ) );   /* the rest of the region */
    now += CM_INCOMPRESSIBLE_SHORT_NS;
    {
        unsigned int out = pictures( 4 * region, region );
        printf( "hold: under pressure, raw data then pictures in one region: %u of %u chunks compressed after %llu s\n",
                out, region, (unsigned long long)(CM_INCOMPRESSIBLE_SHORT_NS / CM_SECOND_NS) );
        assert( out == region && !store.raw_chunks );
        assert( store.hold_ns == CM_INCOMPRESSIBLE_SHORT_NS );
    }

    /* Without pressure the hold is long: noise is not tried over and over. */
    reset();
    pace_hold( 0 );
    assert( store.hold_ns == CM_INCOMPRESSIBLE_NS );
    raw_data( 5 * region, CM_REGION_INCOMPRESSIBLE );
    assert( !cm_candidate( &store, chunk_addr( 5 * region ), now + CM_INCOMPRESSIBLE_SHORT_NS ) );
    assert( !cm_candidate( &store, chunk_addr( 5 * region + 9 ), now + CM_INCOMPRESSIBLE_SHORT_NS ) );
    /* ... until pressure comes: a hold set before it is cut short. */
    now += CM_INCOMPRESSIBLE_SHORT_NS;
    pace_hold( 1 );
    assert( cm_candidate( &store, chunk_addr( 5 * region ), now ) );
    assert( cm_candidate( &store, chunk_addr( 5 * region + 9 ), now ) );

    /* Freed (MEM_RELEASE, MEM_DECOMMIT): the chunks and the whole region go,
     * long hold or not. */
    reset();
    pace_hold( 0 );
    raw_data( 3 * region, CM_REGION_INCOMPRESSIBLE + 1 );
    assert( !cm_candidate( &store, chunk_addr( 3 * region + 12 ), now ) );
    cm_forget( &store, chunk_addr( 3 * region ), (CM_REGION_INCOMPRESSIBLE + 1) * CM_CHUNK );
    assert( store.st.unheld_freed == CM_REGION_INCOMPRESSIBLE + 1 && store.st.unheld_regions == 1 && !store.raw_chunks );
    memset( guest + (size_t)3 * region * CM_CHUNK, 0, (CM_REGION_INCOMPRESSIBLE + 1) * CM_CHUNK );
    memset( shadow + (size_t)3 * region * CM_CHUNK, 0, (CM_REGION_INCOMPRESSIBLE + 1) * CM_CHUNK );
    assert( cm_candidate( &store, chunk_addr( 3 * region + 12 ), now ) );
    assert( pictures( 3 * region, region ) == region );

    /* Allocated again (NtAllocateVirtualMemory) over memory that did not
     * compress: what was there is tried at once. A range across two regions,
     * from the middle of a chunk. */
    reset();
    pace_hold( 0 );
    raw_data( 2 * region - 4, CM_REGION_INCOMPRESSIBLE + 4 );   /* 4 in region 1, 8 in region 2 */
    assert( cm_unhold( &store, chunk_addr( 2 * region - 3 ) + CM_PAGE, 5 * CM_CHUNK - CM_PAGE ) == 5 );
    assert( store.st.unheld_new == 5 && store.st.unheld_regions == 1 && store.raw_chunks == CM_REGION_INCOMPRESSIBLE - 1 );
    assert( !cm_candidate( &store, chunk_addr( 2 * region - 4 ), now ) );   /* not in the range: held */
    assert( cm_candidate( &store, chunk_addr( 2 * region - 2 ), now ) );
    assert( cm_candidate( &store, chunk_addr( 2 * region + 20 ), now ) );   /* its region let go */
    /* A range with nothing held: nothing changes. */
    assert( !cm_unhold( &store, chunk_addr( 0 ), 16 * CM_CHUNK ) && store.st.unheld_new == 5 );
    /* A reservation of 64 GB: every region of it, the table walked once. */
    raw_data( 5 * region, CM_REGION_INCOMPRESSIBLE );
    cm_unhold( &store, chunk_addr( 0 ) & ~(((uintptr_t)1 << 36) - 1), (size_t)1 << 36 );
    assert( !store.raw_chunks && cm_candidate( &store, chunk_addr( 5 * region + 9 ), now ) );
    check_all();
}

/* ---- The pace on a trace of Mewgenics' loading screen ----
 * [CMEM] every 10 s: free_mb 1922, 1575, 1259; out_mb - stored_mb (saved) 19,
 * 46, 144; packed 313, 902, 2914 (same 293, 314, 851); incompressible 0, 0,
 * 3756. Between 25 and 35 s 65 % of what was tried did not compress, and an earlier build
 * took s_est to 0. Before 15 s the trace goes on back at the same slope. */
static const double trace_256[][6] = {
    /* s, free, saved, packed, same, raw */
    { 5, 2269, 0, 0, 0, 0 }, { 15, 1922, 19, 313, 293, 0 }, { 25, 1575, 46, 902, 314, 0 },
    { 35, 1259, 144, 2914, 851, 3756 } };

static double trace_at( double t, unsigned int column )
{
    unsigned int i;

    for (i = 1; i < 3 && t > trace_256[i][0]; i++) {}
    return trace_256[i - 1][column] + (trace_256[i][column] - trace_256[i - 1][column]) * (t - trace_256[i - 1][0]) /
           (trace_256[i][0] - trace_256[i - 1][0]);
}

static void test_pace_256(void)
{
    struct cm_policy policy;
    struct cm_feedback feedback = { 0, 0, 0 };
    double t, data = 0, same = 0, raw = 0, high = 0;
    unsigned int pressured = 0;

    cm_pace_init( &policy, UINT64_C(5) * CM_SECOND_NS, 0 );
    for (t = 5; t <= 35.0001; t += 0.1)
    {
        uint64_t now_ns = (uint64_t)(t * CM_SECOND_NS + 0.5);
        double share, bound, expected;

        cm_pace( &policy, (size_t)(trace_at( t, 1 ) * MB), (size_t)(trace_at( t, 1 ) * MB),
                 (unsigned long long)(trace_at( t, 2 ) * MB), &feedback, now_ns );
        if (t >= 30 && policy.u > 0)
        {
            /* Under pressure, as the log had at 35 s: s_est is what
             * compressing saves, the budget is there and counts the raw
             * share, four times at most, and what did not compress is held
             * 10 s. */
            pressured++;
            share = policy.s_est > CM_SAVED_FLOOR ? policy.s_est : CM_SAVED_FLOOR;
            bound = CM_GAIN * policy.u * (policy.g_fast > policy.g_slow ? policy.g_fast : policy.g_slow) / share;
            assert( policy.s_est >= 0.6 && policy.raw_share > 0.4 );
            assert( policy.budget > 0 && policy.hold_ns == CM_INCOMPRESSIBLE_SHORT_NS );
            /* bound / (1 - raw share): the raw share counted, to 3/4 */
            expected = bound / (1 - (policy.raw_share < CM_RAW_SHARE_MAX ? policy.raw_share : CM_RAW_SHARE_MAX));
            assert( policy.budget * 10.0 >= expected * 0.999 && policy.budget * 10.0 <= expected * 1.001 );
            if (policy.budget * 10.0 / bound > high) high = policy.budget * 10.0 / bound;
        }
        /* The chunks of the log, in its order: a zstd-1 chunk of pictures
         * saves 0.8 of itself (x4.9), one word all of it. */
        for (; same < trace_at( t, 4 ); same++) cm_pace_packed( &policy, CM_CHUNK, 0 );
        while (data + raw < trace_at( t, 3 ) - trace_at( t, 4 ) + trace_at( t, 5 ))
        {
            if (raw < trace_at( t, 5 ) && raw * (trace_at( t, 3 ) - trace_at( t, 4 ) + trace_at( t, 5 )) <=
                    trace_at( t, 5 ) * (data + raw))
                cm_pace_packed( &policy, 0, 1 ), raw++;
            else cm_pace_packed( &policy, (size_t)(CM_CHUNK * 0.8), 0 ), data++;
        }
    }
    printf( "pace on a recorded trace: at 35 s u=%.2f budget %.0f MB/s, s_est=%.2f raw_share=%.2f (x%.1f for it), "
            "hold %llu s, %u samples under pressure\n", policy.u, policy.budget * 10.0 / MB, policy.s_est,
            policy.raw_share, high, (unsigned long long)(policy.hold_ns / CM_SECOND_NS), pressured );
    assert( pressured >= 10 );
    /* Nothing compresses at all: the raw share counts to 3/4, the budget is
     * finite, four times what compressible memory asks. */
    {
        unsigned int i;
        double bound;

        for (i = 0; i < 400; i++) cm_pace_packed( &policy, 0, 1 );
        cm_pace( &policy, (size_t)(1250 * MB), (size_t)(1250 * MB), (unsigned long long)(144 * MB), &feedback,
                 UINT64_C(35) * CM_SECOND_NS + CM_SAMPLE_NS );
        bound = CM_GAIN * policy.u * (policy.g_fast > policy.g_slow ? policy.g_fast : policy.g_slow) / policy.s_est;
        assert( policy.raw_share > 0.99 && policy.s_est >= 0.6 && policy.u > 0 );
        assert( policy.budget > 0 && policy.budget * 10.0 <= 4 * bound * 1.001 );
        assert( cm_assist_bytes( &policy, CM_CHUNK ) <= (size_t)(CM_CHUNK / (policy.s_est * (1 - CM_RAW_SHARE_MAX))) + 1 );
    }
}

static void test_random( unsigned int steps )
{
    unsigned int i, c;

    reset();
    for (c = 0; c < CHUNKS; c++) fill_chunk( c, (unsigned int)(rnd() % 7 < 2 ? rnd() % 2 : rnd() % 7 < 5 ? 2 : 3) );
    for (i = 0; i < steps; i++)
    {
        unsigned int op = (unsigned int)(rnd() % 100), page = (unsigned int)(rnd() % PAGES);

        if (op < 30)
        {
            /* the program writes a few bytes */
            size_t at = (size_t)page * CM_PAGE + rnd() % CM_PAGE;
            fault( page );
            guest[at] = shadow[at] = (unsigned char)rnd();
        }
        else if (op < 45)
        {
            /* the program reads */
            fault( page );
            assert( !memcmp( page_ptr( page ), shadow + (size_t)page * CM_PAGE, CM_PAGE ) );
        }
        else if (op < 70) probe( page / CM_CHUNK_PAGES );
        else if (op < 90) pack_one( rnd() % 3 ? CM_PROBE_AGE_NS : CM_DIRECT_AGE_NS, rnd() % 10 == 0 );
        else if (op < 93)
        {
            /* decommitted and committed again: zeros, nothing comes back */
            unsigned int count = 1 + (unsigned int)(rnd() % 24), p;
            if (page + count > PAGES) count = PAGES - page;
            cm_forget( &store, (uintptr_t)page_ptr( page ), (size_t)count * CM_PAGE );
            for (p = page; p < page + count; p++)
            {
                page_state[p] = MAPPED;
                memset( page_ptr( p ), 0, CM_PAGE );
                memset( shadow + (size_t)p * CM_PAGE, 0, CM_PAGE );
            }
            for (p = page / CM_CHUNK_PAGES; p <= (page + count - 1) / CM_CHUNK_PAGES; p++)
                if (backing[p]) free_backing_if_unused( p );
        }
        else if (op < 95) cm_compact( &store );
        else if (op < 96) cm_refill_spare( &store );
        else if (op < 97) { uintptr_t cursor = 0; cm_expire( &store, now, 64, &cursor ); }
        else if (op < 98)
        {
            /* allocated again over a few chunks, or the pressure comes and goes */
            if (rnd() % 2) cm_unhold( &store, (uintptr_t)page_ptr( page ), (size_t)(1 + rnd() % 64) * CM_PAGE );
            else store.hold_ns = rnd() % 2 ? CM_INCOMPRESSIBLE_SHORT_NS : CM_INCOMPRESSIBLE_NS;
        }
        else now += CM_SECOND_NS * (1 + rnd() % 3);
        if (i % 50000 == 0) check_all();
    }
    check_all();
    printf( "random run: %u steps, %llu packed (%llu same, %llu incompressible), %llu restores, "
            "%llu soft faults, %llu raced, %llu compacted bytes, %llu let go allocated again\n", steps, store.st.packed,
            store.st.same, store.st.incompressible, store.st.restores, store.st.soft_faults, store.st.raced,
            store.st.compacted_bytes, store.st.unheld_new );
    assert( store.st.packed > 100 && store.st.restores > 100 && store.st.soft_faults > 100 && store.st.raced );
}


/* ---- Stress: three compressions in flight at once, as an early build runs them (the
 * background, the allocating thread and the helper), each at level 1 or the
 * fast level -3, while the program keeps touching what was just taken out
 * ("thrash" with no pause). Interleaved step by step: a job is taken under
 * the lock, any number of other steps happen, then it is finished. */
struct slot { int active, level; unsigned int c; struct cm_job job; unsigned char copy[CM_CHUNK], out[CM_STORED_MAX]; };
static struct slot slots[3];
static unsigned long long st_retaken, st_finished, st_stale, st_stored, st_raw, st_fast;

static size_t compress_at( void *ctx, void *dst, size_t capacity, const void *src, size_t size )
{
    size_t length = ZSTD_compressCCtx( cctx, dst, capacity, src, size, *(int *)ctx );
    return ZSTD_isError( length ) ? 0 : length;
}

static void slot_take( struct slot *s, uint64_t min_age )
{
    if (s->active) return;
    if (!cm_job_take( &store, now, min_age, job_begin, NULL, &s->job, s->copy )) return;
    s->c = (unsigned int)((s->job.addr - (uintptr_t)guest) / CM_CHUNK);
    { unsigned int k; for (k = 0; k < 3; k++) if (&slots[k] != s && slots[k].active && slots[k].c == s->c) st_retaken++; }
    s->level = rnd() % 2 ? -3 : 1;
    s->active = 1;
}

static void slot_finish( struct slot *s )
{
    struct cm_chunk *chunk;
    struct cm_packed packed;
    unsigned int p, c = s->c;
    int ret;

    if (!s->active) return;
    s->active = 0;
    st_finished++;
    if (s->level < 0) st_fast++;
    cm_job_pack( &s->job, s->copy, s->out, compress_at, &s->level, &packed );
    if (!(chunk = cm_pack_find( &store, s->job.addr, s->job.attempt ))) { st_stale++; return; }
    ret = cm_store_packed( &store, chunk, &packed, s->out, now );
    if (ret == 1)
    {
        st_raw++;
        for (p = 0; p < CM_CHUNK_PAGES; p++)
        {
            unsigned int q = c * CM_CHUNK_PAGES + p;
            if (page_state[q] != PROBED) continue;
            memcpy( page_ptr( q ), backing[c] + p * CM_PAGE, CM_PAGE );
            page_state[q] = MAPPED;
        }
        free_backing_if_unused( c );
    }
    else if (!ret)
    {
        st_stored++;
        for (p = 0; p < CM_CHUNK_PAGES; p++) page_state[c * CM_CHUNK_PAGES + p] = OUT;
        backing_free( c );
    }
}

/* A page of a chunk now out or being compressed, if any: the program reads
 * back what was just taken, as Mewgenics did earlier. */
static unsigned int hot_page(void)
{
    unsigned int i, page = (unsigned int)(rnd() % PAGES);
    for (i = 0; i < 8; i++)
    {
        unsigned int q = (unsigned int)(rnd() % PAGES);
        if (page_state[q] != MAPPED) return q;
    }
    if (rnd() % 2)
    {
        struct slot *s = &slots[rnd() % 3];
        if (s->active) return s->c * CM_CHUNK_PAGES + (unsigned int)(rnd() % CM_CHUNK_PAGES);
    }
    return page;
}


/* The helper held off past the hold: the chunk it took was touched, written,
 * probed and taken again by another thread. Its old copy must be thrown away
 * whichever finishes first, or the program reads what it wrote before. */
static void test_retake( int helper_last )
{
    struct slot *a = &slots[2], *b = &slots[0];
    size_t at;

    reset();
    memset( slots, 0, sizeof(slots) );
    fill_chunk( 30, 2 );
    assert( probe( 30 ) );
    now += CM_PROBE_AGE_NS;
    slot_take( a, CM_PROBE_AGE_NS );
    assert( a->active && a->c == 30 );
    at = (size_t)30 * CM_CHUNK + 100;
    fault( 30 * CM_CHUNK_PAGES );
    guest[at] = shadow[at] = (unsigned char)(guest[at] + 1);
    now += CM_HOT_NS + CM_REGION_PAUSE_MAX_NS + CM_PROBE_AGE_NS;
    assert( probe( 30 ) );
    now += CM_PROBE_AGE_NS;
    slot_take( b, CM_PROBE_AGE_NS );
    assert( b->active && b->c == 30 );
    if (helper_last) { slot_finish( b ); slot_finish( a ); }
    else { slot_finish( a ); slot_finish( b ); }
    check_all();
}

static void test_concurrent( unsigned int steps )
{
    unsigned int i, c;

    test_retake( 0 );
    test_retake( 1 );
    printf( "retake: an old copy is thrown away, the helper finishing first or last\n" );

    reset();
    memset( slots, 0, sizeof(slots) );
    for (c = 0; c < CHUNKS; c++) fill_chunk( c, (unsigned int)(rnd() % 7 < 2 ? rnd() % 2 : rnd() % 7 < 5 ? 2 : 3) );
    for (i = 0; i < steps; i++)
    {
        unsigned int op = (unsigned int)(rnd() % 100), page = hot_page();

        if (op < 25)
        {
            size_t at = (size_t)page * CM_PAGE + rnd() % CM_PAGE;
            fault( page );
            guest[at] = shadow[at] = (unsigned char)rnd();
        }
        else if (op < 40)
        {
            fault( page );
            assert( !memcmp( page_ptr( page ), shadow + (size_t)page * CM_PAGE, CM_PAGE ) );
        }
        else if (op < 60) probe( (unsigned int)(rnd() % CHUNKS) );
        else if (op < 75) slot_take( &slots[rnd() % 3], rnd() % 2 ? 0 : CM_DIRECT_AGE_NS );
        else if (op < 90)
        {
            /* the helper (slot 2) is often held off long, as the system
             * preempts a thread at 63 on core 3 */
            unsigned int k = (unsigned int)(rnd() % 3);
            if (k != 2 || rnd() % 40 == 0) slot_finish( &slots[k] );
        }
        else if (op < 92)
        {
            unsigned int count = 1 + (unsigned int)(rnd() % 24), p, q = (unsigned int)(rnd() % PAGES);
            if (q + count > PAGES) count = PAGES - q;
            cm_forget( &store, (uintptr_t)page_ptr( q ), (size_t)count * CM_PAGE );
            for (p = q; p < q + count; p++)
            {
                page_state[p] = MAPPED;
                memset( page_ptr( p ), 0, CM_PAGE );
                memset( shadow + (size_t)p * CM_PAGE, 0, CM_PAGE );
            }
            for (p = q / CM_CHUNK_PAGES; p <= (q + count - 1) / CM_CHUNK_PAGES; p++)
                if (backing[p]) free_backing_if_unused( p );
        }
        else if (op < 94) cm_compact( &store );
        else if (op < 95) cm_refill_spare( &store );
        else if (op < 96) { uintptr_t cursor = 0; cm_expire( &store, now, 64, &cursor ); }
        else if (op < 99) now += CM_SECOND_NS / 2;
        else now += CM_SECOND_NS * (1 + rnd() % 3);
        if (i % 20000 == 0) check_all();
    }
    for (c = 0; c < 3; c++) slot_finish( &slots[c] );
    check_all();
    printf( "concurrent run: %u steps, %llu taken again in flight, %llu jobs finished (%llu at -3), %llu stale, %llu stored, %llu raw; "
            "store: %llu packed, %llu restores, %llu raced\n", steps, st_retaken, st_finished, st_fast, st_stale, st_stored, st_raw,
            store.st.packed, store.st.restores, store.st.raced );
    assert( st_stored > 1000 && st_stale > 100 && store.st.restores > 1000 && st_retaken > 5 );
}

int main( int argc, char **argv )
{
    unsigned int steps = argc > 1 ? (unsigned int)atoi( argv[1] ) : 300000;

    setvbuf( stdout, NULL, _IONBF, 0 );   /* what was said before a failed assertion stays */

    guest = aligned_alloc( (size_t)1 << CM_REGION_SHIFT, (size_t)CHUNKS * CM_CHUNK );
    shadow = malloc( (size_t)CHUNKS * CM_CHUNK );
    memset( guest, 0, (size_t)CHUNKS * CM_CHUNK );
    memset( shadow, 0, (size_t)CHUNKS * CM_CHUNK );
    cctx = ZSTD_createCCtx();
    dctx = ZSTD_createDCtx();
    cm_store_init( &store, &seg_ops, NULL );
    if (argc > 2) { test_concurrent( steps * 4 ); printf( "concurrent only: ok\n" ); return 0; }
    test_kinds();
    test_mismatch_and_parts();
    test_touch_wins();
    test_room_and_compaction();
    test_compact_short();
    test_repack();
    test_thrash();
    test_expire();
    test_shift();
    test_entropy_bits();
    test_pace();
    test_sample();
    test_hold();
    test_presample();
    test_rush();
    test_pace_256();
    test_random( steps );
    test_concurrent( steps * 4 );
    reset();
    while (!list_empty( &store.spare_records ))
    {
        struct cm_chunk *chunk = LIST_ENTRY( list_head( &store.spare_records ), struct cm_chunk, link );
        list_remove( &chunk->link );
        free( chunk );
    }
    ZSTD_freeCCtx( cctx );
    ZSTD_freeDCtx( dctx );
    free( guest );
    free( shadow );
    printf( "compressed memory: ok\n" );
    return 0;
}
