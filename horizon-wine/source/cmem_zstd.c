/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The compressor of compressed memory (dlls/ntdll/unix/horizon.c,
 * horizon_cmem.h): zstd at level 1 on 64 KB chunks. Its
 * contexts are made once, when a game starts with it on, in memory of their
 * own (ZSTD_initStaticCCtx): a fault unpacks without malloc, and the thread
 * that faulted may hold the heap's lock. One context compresses for the
 * background thread, outside every lock, one for the allocating thread under
 * mapping_mutex, one for the helper thread (outside every lock, under
 * pressure only), and one unpacks, under mapping_mutex as well.
 */
#define ZSTD_STATIC_LINKING_ONLY
#include <stdlib.h>
#include <zstd.h>

#define CMEM_CHUNK  (64 * 1024)
#define CMEM_LEVEL  1
#define CMEM_FAST_LEVEL (-3)     /* which | 0x100 (horizon.c's CMEM_FAST): same context, zstd's fast mode */

#define CMEM_COMPRESSORS 3
static ZSTD_CCtx *contexts[CMEM_COMPRESSORS];
static ZSTD_DCtx *unpacker;
/* The helper's own (wine_nx_cmem_decompress_helper): it unpacks what it packs
 * again outside mapping_mutex, where every other unpack is under it -- an earlier build
 * shared one context and corrupted it. */
static ZSTD_DCtx *helper_unpacker;
static void *memory[CMEM_COMPRESSORS + 2];
static size_t context_bytes;

/* Gives the contexts back: compression could not start after all. */
void wine_nx_cmem_fini( void )
{
    unsigned int i;

    for (i = 0; i < CMEM_COMPRESSORS + 2; i++)
    {
        free( memory[i] );
        memory[i] = NULL;
    }
    for (i = 0; i < CMEM_COMPRESSORS; i++) contexts[i] = NULL;
    unpacker = helper_unpacker = NULL;
    context_bytes = 0;
}

/* 0 once every context is there; the size they took in *bytes. */
int wine_nx_cmem_init( size_t *bytes )
{
    ZSTD_compressionParameters params = ZSTD_getCParams( CMEM_LEVEL, CMEM_CHUNK, 0 );
    size_t size = ZSTD_estimateCCtxSize_usingCParams( params ), dsize = ZSTD_estimateDCtxSize();
    unsigned int i;

    if (unpacker) goto done;
    for (i = 0; i < CMEM_COMPRESSORS; i++)
    {
        if (!(memory[i] = aligned_alloc( 64, (size + 63) & ~(size_t)63 )) ||
            !(contexts[i] = ZSTD_initStaticCCtx( memory[i], size )))
        {
            wine_nx_cmem_fini();
            return -1;
        }
        context_bytes += size;
    }
    if (!(memory[CMEM_COMPRESSORS] = aligned_alloc( 64, (dsize + 63) & ~(size_t)63 )) ||
        !(unpacker = ZSTD_initStaticDCtx( memory[CMEM_COMPRESSORS], dsize )))
    {
        wine_nx_cmem_fini();
        return -1;
    }
    context_bytes += dsize;
    if (!(memory[CMEM_COMPRESSORS + 1] = aligned_alloc( 64, (dsize + 63) & ~(size_t)63 )) ||
        !(helper_unpacker = ZSTD_initStaticDCtx( memory[CMEM_COMPRESSORS + 1], dsize )))
    {
        wine_nx_cmem_fini();
        return -1;
    }
    context_bytes += dsize;
done:
    if (bytes) *bytes = context_bytes;
    return 0;
}

/* which: 0 for the background thread, 1 for the allocating one, 2 for the
 * helper, with 0x100 for the fast level (a level 1 context takes it as it is:
 * the fast levels need no more memory). Returns the length, or 0 when the
 * result would not fit in capacity. */
size_t wine_nx_cmem_compress( int which, void *dst, size_t capacity, const void *src, size_t size )
{
    size_t length = ZSTD_compressCCtx( contexts[(unsigned int)(which & 0xff) % CMEM_COMPRESSORS], dst, capacity, src,
                                       size, which & 0x100 ? CMEM_FAST_LEVEL : CMEM_LEVEL );
    return ZSTD_isError( length ) ? 0 : length;
}

int wine_nx_cmem_decompress( void *dst, size_t size, const void *src, size_t length )
{
    size_t got = ZSTD_decompressDCtx( unpacker, dst, size, src, length );
    return ZSTD_isError( got ) || got != size ? -1 : 0;
}

/* The helper's alone: the one above is for unpacks under mapping_mutex. */
int wine_nx_cmem_decompress_helper( void *dst, size_t size, const void *src, size_t length )
{
    size_t got = ZSTD_decompressDCtx( helper_unpacker, dst, size, src, length );
    return ZSTD_isError( got ) || got != size ? -1 : 0;
}
