/* Host test for compressed memory (dlls/ntdll/unix/horizon_cmem.h), with the
 * host's libzstd at level 1 as on the console. Directed cases first: chunks
 * of one word keep no data, incompressible ones stay and are left alone, a
 * chunk is checked as it is unpacked, a touch during compression wins, a
 * shortage policy that does nothing above its mark. Then a random run against
 * a shadow copy of the program's memory: whatever happens, every byte the
 * program reads back is the byte it wrote. The "guest" is ordinary memory
 * here; a page given up is filled with a pattern, as an unmapped page reads
 * to nobody. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <zstd.h>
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

static void check_all(void)
{
    unsigned int p;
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
    assert( !store.records && !store.probed_bytes && !store.out_bytes && !store.stored_bytes );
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

static void test_thrash(void)
{
    unsigned int i;
    reset();
    for (i = 0; i < CM_THRASH_SECONDS; i++)
        cm_note_unpacked( &store, CM_THRASH_BYTES, (UINT64_C(5000) + i) * CM_SECOND_NS );
    assert( store.st.thrash == 1 && cm_paused( &store, UINT64_C(5002) * CM_SECOND_NS ) );
    assert( !cm_paused( &store, UINT64_C(5002) * CM_SECOND_NS + CM_THRASH_PAUSE_NS ) );
}

static void test_policy(void)
{
    struct cm_policy policy;
    uint64_t t = UINT64_C(1000) * CM_SECOND_NS;
    size_t free = (size_t)2048 << 20;
    unsigned int i;

    memset( &policy, 0, sizeof(policy) );
    /* Plenty, falling slowly: nothing works. */
    for (i = 0; i < 30; i++, t += CM_SAMPLE_NS, free -= (size_t)3 << 20)
        assert( !cm_policy_sample( &policy, free, free, t ) );
    assert( policy.rate >= ((size_t)25 << 20) && policy.rate <= ((size_t)35 << 20) );
    assert( cm_policy_low( &policy ) == CM_LOW_MIN );
    /* At 110 MB/s the mark is 1.1 GB: on well before 512 MB. */
    for (i = 0; i < 12; i++, t += CM_SAMPLE_NS, free -= (size_t)11 << 20)
        cm_policy_sample( &policy, free, free, t );
    assert( cm_policy_low( &policy ) >= ((size_t)1000 << 20) );
    while (free > ((size_t)1000 << 20)) { t += CM_SAMPLE_NS; free -= (size_t)11 << 20; cm_policy_sample( &policy, free, free, t ); }
    assert( policy.background && free > CM_LOW_MIN );
    /* Steady again: the mark falls back to 512 MB, and the background stops
     * only 128 MB above it, with the heap fed. */
    free = (size_t)600 << 20;
    for (i = 0; i < 30; i++, t += CM_SAMPLE_NS) cm_policy_sample( &policy, free, free, t );
    assert( policy.rate == 0 && policy.background );
    free = CM_LOW_MIN + CM_HYSTERESIS - 1;
    for (i = 0; i < 30; i++, t += CM_SAMPLE_NS) cm_policy_sample( &policy, free, free, t );
    assert( policy.background );
    free = CM_LOW_MIN + CM_HYSTERESIS;
    t += 2 * CM_SECOND_NS;
    assert( cm_policy_sample( &policy, free, CM_ARENAS_KEEP - 1, t ) );
    t += CM_SAMPLE_NS;
    assert( !cm_policy_sample( &policy, free, CM_ARENAS_KEEP, t ) );
    assert( policy.active_ns && policy.first_active_ns );
    /* Just at the mark, steady, from the start: still nothing; under it, on. */
    memset( &policy, 0, sizeof(policy) );
    for (i = 0; i < 30; i++, t += CM_SAMPLE_NS) assert( !cm_policy_sample( &policy, CM_LOW_MIN, CM_LOW_MIN, t ) );
    assert( cm_policy_sample( &policy, CM_LOW_MIN - 4096, CM_LOW_MIN, t ) );
}

/* The random run: the program reads and writes, the background probes and
 * compresses, ranges are decommitted, segments compacted; the shadow copy is
 * the truth. */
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
        else now += CM_SECOND_NS * (1 + rnd() % 3);
        if (i % 50000 == 0) check_all();
    }
    check_all();
    printf( "random run: %u steps, %llu packed (%llu same, %llu incompressible), %llu restores, "
            "%llu soft faults, %llu raced, %llu compacted bytes\n", steps, store.st.packed, store.st.same,
            store.st.incompressible, store.st.restores, store.st.soft_faults, store.st.raced,
            store.st.compacted_bytes );
    assert( store.st.packed > 100 && store.st.restores > 100 && store.st.soft_faults > 100 && store.st.raced );
}

int main( int argc, char **argv )
{
    unsigned int steps = argc > 1 ? (unsigned int)atoi( argv[1] ) : 300000;

    guest = aligned_alloc( (size_t)1 << CM_REGION_SHIFT, (size_t)CHUNKS * CM_CHUNK );
    shadow = malloc( (size_t)CHUNKS * CM_CHUNK );
    memset( guest, 0, (size_t)CHUNKS * CM_CHUNK );
    memset( shadow, 0, (size_t)CHUNKS * CM_CHUNK );
    cctx = ZSTD_createCCtx();
    dctx = ZSTD_createDCtx();
    cm_store_init( &store, &seg_ops, NULL );
    test_kinds();
    test_mismatch_and_parts();
    test_touch_wins();
    test_room_and_compaction();
    test_thrash();
    test_policy();
    test_random( steps );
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
