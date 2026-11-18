/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The compressor of compressed memory (dlls/ntdll/unix/horizon.c,
 * horizon_cmem.h): zstd at level 1 on 64 KB chunks. Its
 * contexts are made once, when a game starts with it on, in memory of their
 * own (ZSTD_initStaticCCtx): a fault unpacks without malloc, and the thread
 * that faulted may hold the heap's lock. One context compresses for the
 * background thread, outside every lock, one for the allocating thread under
 * mapping_mutex, and one unpacks, under mapping_mutex as well.
 */
#define ZSTD_STATIC_LINKING_ONLY
#include <stdlib.h>
#include <zstd.h>

#define CMEM_CHUNK  (64 * 1024)
#define CMEM_LEVEL  1

static ZSTD_CCtx *contexts[2];
static ZSTD_DCtx *unpacker;
static size_t context_bytes;

/* 0 once every context is there; the size they took in *bytes. */
int wine_nx_cmem_init( size_t *bytes )
{
    ZSTD_compressionParameters params = ZSTD_getCParams( CMEM_LEVEL, CMEM_CHUNK, 0 );
    size_t size = ZSTD_estimateCCtxSize_usingCParams( params ), dsize = ZSTD_estimateDCtxSize();
    unsigned int i;

    if (unpacker) goto done;
    for (i = 0; i < 2; i++)
    {
        void *memory = aligned_alloc( 64, (size + 63) & ~(size_t)63 );

        if (!memory || !(contexts[i] = ZSTD_initStaticCCtx( memory, size )))
        {
            free( memory );
            return -1;
        }
        context_bytes += size;
    }
    {
        void *memory = aligned_alloc( 64, (dsize + 63) & ~(size_t)63 );

        if (!memory || !(unpacker = ZSTD_initStaticDCtx( memory, dsize )))
        {
            free( memory );
            return -1;
        }
        context_bytes += dsize;
    }
done:
    if (bytes) *bytes = context_bytes;
    return 0;
}

/* which: 0 for the background thread, 1 for the allocating one. Returns the
 * length, or 0 when the result would not fit in capacity. */
size_t wine_nx_cmem_compress( int which, void *dst, size_t capacity, const void *src, size_t size )
{
    size_t length = ZSTD_compressCCtx( contexts[which & 1], dst, capacity, src, size, CMEM_LEVEL );
    return ZSTD_isError( length ) ? 0 : length;
}

int wine_nx_cmem_decompress( void *dst, size_t size, const void *src, size_t length )
{
    size_t got = ZSTD_decompressDCtx( unpacker, dst, size, src, length );
    return ZSTD_isError( got ) || got != size ? -1 : 0;
}
