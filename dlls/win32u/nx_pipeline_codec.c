/*
 * Recorded Vulkan pipelines: create-info <-> bytes
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * The recorder (win32u/vulkan.c) gives this file the host create-infos NVK
 * got, the prebuild gets them back to hand to NVK again. What NVK keys its
 * cache on must come back exactly: code, stage flags, entry point,
 * specialisation, layouts, robustness, pipeline flags.
 *
 * Only structures on a white list are taken, each copied member by member --
 * never padding, which a game leaves uninitialised -- so the same pipeline
 * always gives the same bytes and the same key. A structure not on the list
 * stops encoding with NXP_INCOMPLETE and its sType, for the log: the list is
 * extended by what the log shows, never guessed. A few that change nothing
 * NVK compiles are dropped (creation feedback, debug names).
 *
 * Handles become the keys of the records that made them, through the
 * recorder's table; decoding turns keys back into the prebuild's handles.
 * Decoding trusts nothing: every count is checked against the bytes left
 * before anything is allocated, so a torn or forged payload gives
 * NXP_CORRUPT, never a crash (fuzzed by tests/check_pipeline_codec.py).
 *
 * Payload layout: little-endian u8/u32/u64, strings as u32 length + bytes, a
 * pNext chain as (u32 sType, members)... ended by u32 0. Version: the file's
 * NXP_FORMAT_VERSION -- any change here changes it.
 */

#ifndef WINE_UNIX_LIB
#define WINE_UNIX_LIB
#endif
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <zstd.h>

#include "windef.h"
#include "winbase.h"
#include "wine/vulkan.h"
#include "nx_pipeline.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE( x ) (sizeof(x) / sizeof((x)[0]))
#endif

struct nxp_field { uint16_t offset, size; };
struct nxp_flat
{
    uint32_t stype;
    uint32_t size;
    uint32_t in;                 /* NXP_IN_*: chains it may appear in */
    const struct nxp_field *fields;
    size_t count;
};

/* Where a chained structure appears: the chain's parent. */
#define NXP_IN_GFX      0x0001
#define NXP_IN_COMPUTE  0x0002
#define NXP_IN_STAGE    0x0004
#define NXP_IN_VI       0x0008
#define NXP_IN_TS       0x0010
#define NXP_IN_VP       0x0020
#define NXP_IN_RS       0x0040
#define NXP_IN_MS       0x0080
#define NXP_IN_DS       0x0100
#define NXP_IN_CB       0x0200
#define NXP_IN_DYN      0x0400
#define NXP_IN_IA       0x0800
#define NXP_IN_SAMPLER  0x1000
#define NXP_IN_DSL      0x2000
#define NXP_IN_PLAYOUT  0x4000
#define NXP_IN_DEVICE   0x8000

#include "nx_pipeline_structs.h"

/* Limits a decoder holds a payload to, past the bytes-left check. */
#define NXP_CHAIN_MAX   64
#define NXP_STAGES_MAX  32
#define NXP_STRING_MAX  4096

#define H2K( h ) ((uint64_t)(uintptr_t)(h))
#define K2H( type, k ) ((type)(uintptr_t)(k))

/* Flags that change nothing NVK makes, or only how a call returns. */
#define NXP_FLAGS_DROPPED ((uint64_t)(VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT | \
                                      VK_PIPELINE_CREATE_2_EARLY_RETURN_ON_FAILURE_BIT |          \
                                      VK_PIPELINE_CREATE_2_CAPTURE_STATISTICS_BIT_KHR |           \
                                      VK_PIPELINE_CREATE_2_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR | \
                                      VK_PIPELINE_CREATE_2_DERIVATIVE_BIT |                        \
                                      VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR))

/* ---- Buffers and arenas ---------------------------------------------------- */

void nxp_buf_free( struct nxp_buf *buf )
{
    free( buf->data );
    memset( buf, 0, sizeof(*buf) );
}

static void put( struct nxp_buf *buf, const void *data, size_t size )
{
    if (buf->failed || !size) return;
    if (size > NXP_RECORD_MAX || buf->size + size > NXP_RECORD_MAX)
    {
        buf->failed = NXP_TOO_BIG;
        return;
    }
    if (buf->size + size > buf->capacity)
    {
        size_t capacity = buf->capacity ? buf->capacity : 256;
        unsigned char *data2;
        while (capacity < buf->size + size) capacity *= 2;
        if (!(data2 = realloc( buf->data, capacity )))
        {
            buf->failed = NXP_NOMEM;
            return;
        }
        buf->data = data2;
        buf->capacity = capacity;
    }
    memcpy( buf->data + buf->size, data, size );
    buf->size += size;
}

static void put_u8( struct nxp_buf *buf, uint8_t v ) { put( buf, &v, 1 ); }
static void put_u32( struct nxp_buf *buf, uint32_t v ) { put( buf, &v, 4 ); }
static void put_u64( struct nxp_buf *buf, uint64_t v ) { put( buf, &v, 8 ); }

static void put_str( struct nxp_buf *buf, const char *str )
{
    size_t len = str ? strnlen( str, NXP_STRING_MAX ) : 0;
    put_u32( buf, len );
    put( buf, str, len );
}

static void put_fields( struct nxp_buf *buf, const void *s, const struct nxp_field *fields, size_t count )
{
    size_t i;
    for (i = 0; i < count; i++) put( buf, (const char *)s + fields[i].offset, fields[i].size );
}

static size_t fields_bytes( const struct nxp_field *fields, size_t count )
{
    size_t i, total = 0;
    for (i = 0; i < count; i++) total += fields[i].size;
    return total;
}

struct nxp_arena_block
{
    struct nxp_arena_block *next;
    size_t size;
    max_align_t data[];
};

#define NXP_ARENA_BLOCK (32u << 10)

void nxp_arena_init( struct nxp_arena *arena, size_t limit )
{
    memset( arena, 0, sizeof(*arena) );
    arena->limit = limit;
}

void nxp_arena_free( struct nxp_arena *arena )
{
    struct nxp_arena_block *block, *next;
    for (block = arena->head; block; block = next)
    {
        next = block->next;
        free( block );
    }
    arena->head = NULL;
    arena->used = arena->total = 0;
}

void nxp_arena_reset( struct nxp_arena *arena )
{
    struct nxp_arena_block *first = arena->head, *block, *next;

    if (!first) return;
    /* the first block made is the last in the list */
    while (first->next) first = first->next;
    for (block = arena->head; block != first; block = next)
    {
        next = block->next;
        free( block );
    }
    first->next = NULL;
    arena->head = first;
    arena->used = 0;
    arena->total = first->size;
}

static void *arena_alloc( struct nxp_arena *arena, size_t size )
{
    struct nxp_arena_block *block = arena->head;
    void *ret;

    size = (size + 15) & ~(size_t)15;
    if (!size) size = 16;
    if (!block || arena->used + size > block->size)
    {
        size_t block_size = size > NXP_ARENA_BLOCK ? size : NXP_ARENA_BLOCK;
        if (arena->limit && arena->total + block_size > arena->limit) return NULL;
        if (!(block = malloc( sizeof(*block) + block_size ))) return NULL;
        block->size = block_size;
        block->next = arena->head;
        arena->head = block;
        arena->used = 0;
        arena->total += block_size;
    }
    ret = (char *)block->data + arena->used;
    arena->used += size;
    memset( ret, 0, size );
    return ret;
}

/* ---- Reading --------------------------------------------------------------- */

struct dec
{
    const unsigned char *p, *end;
    struct nxp_arena *arena;
    const struct nxp_decode_ctx *ctx;
    int status;
    /* nxp_inspect */
    struct nxp_record_info *info;
    void (*dep)( void *user, uint32_t type, uint64_t key );
    void *dep_user;
    int inspect;
};

static void dec_fail( struct dec *d, int status )
{
    if (!d->status) d->status = status;
    d->p = d->end;
}

static int get( struct dec *d, void *out, size_t size )
{
    if (d->status || (size_t)(d->end - d->p) < size)
    {
        dec_fail( d, NXP_CORRUPT );
        if (out) memset( out, 0, size );
        return 0;
    }
    if (out) memcpy( out, d->p, size );
    d->p += size;
    return 1;
}

static uint8_t get_u8( struct dec *d ) { uint8_t v = 0; get( d, &v, 1 ); return v; }
static uint32_t get_u32( struct dec *d ) { uint32_t v = 0; get( d, &v, 4 ); return v; }
static uint64_t get_u64( struct dec *d ) { uint64_t v = 0; get( d, &v, 8 ); return v; }

static int get_bool( struct dec *d )
{
    uint8_t v = get_u8( d );
    if (v > 1) dec_fail( d, NXP_CORRUPT );
    return v == 1;
}

static void *dec_alloc( struct dec *d, size_t size )
{
    void *ret;
    if (d->status) return NULL;
    if (!(ret = arena_alloc( d->arena, size ))) dec_fail( d, NXP_NOMEM );
    return ret;
}

/* A count of elements at least min_bytes each: never more than the bytes left. */
static uint32_t get_count( struct dec *d, size_t min_bytes, uint32_t max )
{
    uint32_t count = get_u32( d );
    if (d->status) return 0;
    if (count > max || (min_bytes && count > (size_t)(d->end - d->p) / min_bytes))
    {
        dec_fail( d, NXP_CORRUPT );
        return 0;
    }
    return count;
}

static const char *get_str( struct dec *d )
{
    uint32_t len = get_count( d, 1, NXP_STRING_MAX );
    char *str;
    if (d->status || !(str = dec_alloc( d, len + 1 ))) return NULL;
    get( d, str, len );
    if (memchr( str, 0, len )) dec_fail( d, NXP_CORRUPT );
    return d->status ? NULL : str;
}

static void get_fields( struct dec *d, void *s, const struct nxp_field *fields, size_t count )
{
    size_t i;
    for (i = 0; i < count; i++) get( d, (char *)s + fields[i].offset, fields[i].size );
}

/* An array of plain elements: count, then each element's members. */
static void *get_array( struct dec *d, uint32_t count, size_t elem_size, const struct nxp_field *fields, size_t nfields )
{
    size_t bytes = fields_bytes( fields, nfields );
    char *array;
    uint32_t i;

    if (!count || d->status) return NULL;
    if (count > (size_t)(d->end - d->p) / bytes)
    {
        dec_fail( d, NXP_CORRUPT );
        return NULL;
    }
    if (!(array = dec_alloc( d, (size_t)count * elem_size ))) return NULL;
    for (i = 0; i < count; i++) get_fields( d, array + (size_t)i * elem_size, fields, nfields );
    return array;
}

static void put_array( struct nxp_buf *buf, const void *array, uint32_t count, size_t elem_size,
                       const struct nxp_field *fields, size_t nfields )
{
    uint32_t i;
    for (i = 0; i < count; i++) put_fields( buf, (const char *)array + (size_t)i * elem_size, fields, nfields );
}

#define PUT_ARRAY( buf, array, count, type ) put_array( buf, array, count, sizeof(type), NXP_FIELDS( type ) )
#define GET_ARRAY( d, count, type ) ((type *)get_array( d, count, sizeof(type), NXP_FIELDS( type ) ))

/* ---- Encoding state -------------------------------------------------------- */

/* What of a graphics create-info is used (gfx_use below). */
struct gfx_use
{
    uint32_t parts;   /* VK_GRAPHICS_PIPELINE_LIBRARY_*_BIT_EXT the create-info defines */
    unsigned int stages : 1, layout : 1, render_pass : 1;
    unsigned int vi : 1, ia : 1, ts : 1, vp : 1, rs : 1, ms : 1, ds : 1, cb : 1;
    unsigned int viewports : 1, viewport_count : 1, scissors : 1, scissor_count : 1;
    unsigned int sample_mask : 1, cb_attachments : 1, color_write : 1;
    unsigned int sample_locations : 1, sample_locations_enable_dynamic : 1;
    unsigned int formats : 1, view_mask : 1;
};

struct enc
{
    struct nxp_buf *buf;
    const struct nxp_encode_ctx *ctx;
    struct nxp_encode_result *result;
    int status;
    const struct gfx_use *gfx;   /* set while a graphics pipeline is encoded */
};

static void enc_fail( struct enc *e, int status )
{
    if (!e->status) e->status = status;
}

static void enc_incomplete( struct enc *e, uint32_t stype, uint32_t parent )
{
    if (e->status) return;
    e->status = NXP_INCOMPLETE;
    if (e->result)
    {
        e->result->unknown_stype = stype;
        e->result->parent_stype = parent;
    }
}

static uint64_t enc_handle( struct enc *e, uint32_t type, uint64_t handle )
{
    uint64_t key = 0;
    if (!handle) return 0;
    if (e->ctx && e->ctx->handle_key) key = e->ctx->handle_key( e->ctx->user, type, handle );
    if (!key && !e->status)
    {
        e->status = NXP_UNKNOWN_HANDLE;
        if (e->result) e->result->missing_type = type;
    }
    return key;
}

static uint64_t dec_handle( struct dec *d, uint32_t type, uint64_t key )
{
    uint64_t handle = 0;
    if (!key || d->status) return 0;
    if (d->dep) d->dep( d->dep_user, type, key );
    if (d->inspect) return key;
    if (d->ctx && d->ctx->key_handle) handle = d->ctx->key_handle( d->ctx->user, type, key );
    if (!handle) dec_fail( d, NXP_MISSING_DEP );
    return handle;
}

static const struct nxp_flat *find_flat( const struct nxp_flat *table, size_t count, uint32_t stype, uint32_t in )
{
    size_t i;
    for (i = 0; i < count; i++)
        if (table[i].stype == stype && (table[i].in & in)) return &table[i];
    return NULL;
}

static int dropped_stype( uint32_t stype )
{
    return stype == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO ||
           stype == VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
}

/* Structures some encoder already took from the chain itself. */
static int taken_stype( uint32_t stype, uint32_t in )
{
    switch (stype)
    {
    case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO:
        return !!(in & (NXP_IN_GFX | NXP_IN_COMPUTE));
    case VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO:
    case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT:
        return !!(in & NXP_IN_STAGE);
    }
    return 0;
}

static const void *find_struct( const void *chain, uint32_t stype )
{
    const VkBaseInStructure *s;
    unsigned int n = 0;
    for (s = chain; s && n < NXP_CHAIN_MAX; s = s->pNext, n++)
        if (s->sType == stype) return s;
    return NULL;
}

/* ---- pNext chains ---------------------------------------------------------- */

static void enc_chain( struct enc *e, const void *chain, uint32_t in, uint32_t parent )
{
    const VkBaseInStructure *s;
    unsigned int n = 0;

    for (s = chain; s && !e->status; s = s->pNext)
    {
        const struct nxp_flat *flat;

        if (++n > NXP_CHAIN_MAX)
        {
            enc_fail( e, NXP_TOO_BIG );
            break;
        }
        if (dropped_stype( s->sType ) || taken_stype( s->sType, in )) continue;
        if ((flat = find_flat( nxp_pipeline_flat, ARRAY_SIZE(nxp_pipeline_flat), s->sType, in )))
        {
            put_u32( e->buf, s->sType );
            put_fields( e->buf, s, flat->fields, flat->count );
            continue;
        }
        switch (in == NXP_IN_GFX ? s->sType : 0)
        {
        case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO:
        {
            const VkPipelineRenderingCreateInfo *r = (const void *)s;
            put_u32( e->buf, s->sType );
            if (e->gfx && !e->gfx->formats)
            {
                /* formats are fragment output state, else ignored (Mesa
                 * vk_render_pass_state_init); the view mask goes with
                 * pre-rasterization and fragment shader state too */
                put_u32( e->buf, e->gfx->view_mask ? r->viewMask : 0 );
                put_u32( e->buf, 0 );
                put_u8( e->buf, 0 );
                put_u32( e->buf, VK_FORMAT_UNDEFINED );
                put_u32( e->buf, VK_FORMAT_UNDEFINED );
                continue;
            }
            put_u32( e->buf, r->viewMask );
            put_u32( e->buf, r->colorAttachmentCount );
            put_u8( e->buf, r->pColorAttachmentFormats && r->colorAttachmentCount );
            if (r->pColorAttachmentFormats)
                put( e->buf, r->pColorAttachmentFormats, r->colorAttachmentCount * sizeof(VkFormat) );
            put_u32( e->buf, r->depthAttachmentFormat );
            put_u32( e->buf, r->stencilAttachmentFormat );
            continue;
        }
        case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR:
        {
            const VkPipelineLibraryCreateInfoKHR *l = (const void *)s;
            uint32_t i;
            put_u32( e->buf, s->sType );
            put_u32( e->buf, l->libraryCount );
            for (i = 0; i < l->libraryCount; i++) put_u64( e->buf, enc_handle( e, NXP_REC_GFX, H2K( l->pLibraries[i] ) ) );
            continue;
        }
        }
        switch (in == NXP_IN_VI ? s->sType : 0)
        {
        case VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO:
        {
            const VkPipelineVertexInputDivisorStateCreateInfo *v = (const void *)s;
            put_u32( e->buf, s->sType );
            put_u32( e->buf, v->vertexBindingDivisorCount );
            PUT_ARRAY( e->buf, v->pVertexBindingDivisors, v->vertexBindingDivisorCount, VkVertexInputBindingDivisorDescription );
            continue;
        }
        }
        switch (in == NXP_IN_CB ? s->sType : 0)
        {
        case VK_STRUCTURE_TYPE_PIPELINE_COLOR_WRITE_CREATE_INFO_EXT:
        {
            const VkPipelineColorWriteCreateInfoEXT *c = (const void *)s;
            /* VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT: all of it is ignored */
            int used = !e->gfx || e->gfx->color_write;
            put_u32( e->buf, s->sType );
            put_u32( e->buf, used ? c->attachmentCount : 0 );
            if (used) put( e->buf, c->pColorWriteEnables, c->attachmentCount * sizeof(VkBool32) );
            continue;
        }
        }
        switch (in == NXP_IN_MS ? s->sType : 0)
        {
        case VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT:
        {
            const VkPipelineSampleLocationsStateCreateInfoEXT *m = (const void *)s;
            const VkSampleLocationsInfoEXT *info = &m->sampleLocationsInfo;
            /* the locations are read only when enabled and not dynamic (Mesa
             * needs_sample_locations_state) */
            if (e->gfx && (!e->gfx->sample_locations ||
                           (!m->sampleLocationsEnable && !e->gfx->sample_locations_enable_dynamic)))
            {
                static const VkExtent2D none;
                put_u32( e->buf, s->sType );
                put_u32( e->buf, m->sampleLocationsEnable );
                put_u32( e->buf, 0 );
                put_fields( e->buf, &none, NXP_FIELDS( VkExtent2D ) );
                put_u32( e->buf, 0 );
                continue;
            }
            if (info->pNext)
            {
                enc_incomplete( e, ((const VkBaseInStructure *)info->pNext)->sType, s->sType );
                break;
            }
            put_u32( e->buf, s->sType );
            put_u32( e->buf, m->sampleLocationsEnable );
            put_u32( e->buf, info->sampleLocationsPerPixel );
            put_fields( e->buf, &info->sampleLocationGridSize, NXP_FIELDS( VkExtent2D ) );
            put_u32( e->buf, info->sampleLocationsCount );
            PUT_ARRAY( e->buf, info->pSampleLocations, info->sampleLocationsCount, VkSampleLocationEXT );
            continue;
        }
        }
        switch (in == NXP_IN_DSL ? s->sType : 0)
        {
        case VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO:
        {
            const VkDescriptorSetLayoutBindingFlagsCreateInfo *f = (const void *)s;
            put_u32( e->buf, s->sType );
            put_u32( e->buf, f->bindingCount );
            put_u8( e->buf, !!f->pBindingFlags );
            if (f->pBindingFlags) put( e->buf, f->pBindingFlags, f->bindingCount * sizeof(VkDescriptorBindingFlags) );
            continue;
        }
        case VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT:
        {
            const VkMutableDescriptorTypeCreateInfoEXT *m = (const void *)s;
            uint32_t i;
            put_u32( e->buf, s->sType );
            put_u32( e->buf, m->mutableDescriptorTypeListCount );
            for (i = 0; i < m->mutableDescriptorTypeListCount; i++)
            {
                const VkMutableDescriptorTypeListEXT *list = &m->pMutableDescriptorTypeLists[i];
                put_u32( e->buf, list->descriptorTypeCount );
                put( e->buf, list->pDescriptorTypes, list->descriptorTypeCount * sizeof(VkDescriptorType) );
            }
            continue;
        }
        }
        if (!e->status) enc_incomplete( e, s->sType, parent );
    }
    put_u32( e->buf, 0 );
}

static void dec_link( void **tail, void *s )
{
    ((VkBaseOutStructure *)s)->pNext = NULL;
    *(void **)tail = s;
}

/* Rebuilds a chain from the payload; *head gets its first structure. */
static void dec_chain( struct dec *d, const void **head, uint32_t in )
{
    void **tail = (void **)head;
    unsigned int n = 0;
    uint32_t stype;

    *head = NULL;
    while (!d->status && (stype = get_u32( d )))
    {
        const struct nxp_flat *flat;
        VkBaseOutStructure *s = NULL;

        if (++n > NXP_CHAIN_MAX || dropped_stype( stype ) || taken_stype( stype, in ))
        {
            dec_fail( d, NXP_CORRUPT );
            break;
        }
        if ((flat = find_flat( nxp_pipeline_flat, ARRAY_SIZE(nxp_pipeline_flat), stype, in )))
        {
            if (!(s = dec_alloc( d, flat->size ))) break;
            get_fields( d, s, flat->fields, flat->count );
        }
        else if (in == NXP_IN_GFX && stype == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO)
        {
            VkPipelineRenderingCreateInfo *r;
            if (!(r = dec_alloc( d, sizeof(*r) ))) break;
            r->viewMask = get_u32( d );
            r->colorAttachmentCount = get_count( d, 0, 64 );
            if (get_bool( d ) && r->colorAttachmentCount)
            {
                VkFormat *formats = dec_alloc( d, r->colorAttachmentCount * sizeof(VkFormat) );
                if (formats) get( d, formats, r->colorAttachmentCount * sizeof(VkFormat) );
                r->pColorAttachmentFormats = formats;
            }
            r->depthAttachmentFormat = get_u32( d );
            r->stencilAttachmentFormat = get_u32( d );
            s = (void *)r;
        }
        else if (in == NXP_IN_GFX && stype == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR)
        {
            VkPipelineLibraryCreateInfoKHR *l;
            VkPipeline *libraries;
            uint32_t i;
            if (!(l = dec_alloc( d, sizeof(*l) ))) break;
            l->libraryCount = get_count( d, 8, 16 );
            if (l->libraryCount && (libraries = dec_alloc( d, l->libraryCount * sizeof(*libraries) )))
            {
                for (i = 0; i < l->libraryCount; i++)
                {
                    uint64_t key = get_u64( d );
                    if (!key) dec_fail( d, NXP_CORRUPT );
                    libraries[i] = K2H( VkPipeline, dec_handle( d, NXP_REC_GFX, key ) );
                }
                l->pLibraries = libraries;
            }
            s = (void *)l;
        }
        else if (in == NXP_IN_VI && stype == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO)
        {
            VkPipelineVertexInputDivisorStateCreateInfo *v;
            if (!(v = dec_alloc( d, sizeof(*v) ))) break;
            v->vertexBindingDivisorCount = get_u32( d );
            v->pVertexBindingDivisors = GET_ARRAY( d, v->vertexBindingDivisorCount, VkVertexInputBindingDivisorDescription );
            s = (void *)v;
        }
        else if (in == NXP_IN_CB && stype == VK_STRUCTURE_TYPE_PIPELINE_COLOR_WRITE_CREATE_INFO_EXT)
        {
            VkPipelineColorWriteCreateInfoEXT *c;
            VkBool32 *enables;
            if (!(c = dec_alloc( d, sizeof(*c) ))) break;
            c->attachmentCount = get_count( d, sizeof(VkBool32), 64 );
            if (c->attachmentCount && (enables = dec_alloc( d, c->attachmentCount * sizeof(VkBool32) )))
            {
                get( d, enables, c->attachmentCount * sizeof(VkBool32) );
                c->pColorWriteEnables = enables;
            }
            s = (void *)c;
        }
        else if (in == NXP_IN_MS && stype == VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT)
        {
            VkPipelineSampleLocationsStateCreateInfoEXT *m;
            if (!(m = dec_alloc( d, sizeof(*m) ))) break;
            m->sampleLocationsEnable = get_u32( d );
            m->sampleLocationsInfo.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;
            m->sampleLocationsInfo.sampleLocationsPerPixel = get_u32( d );
            get_fields( d, &m->sampleLocationsInfo.sampleLocationGridSize, NXP_FIELDS( VkExtent2D ) );
            m->sampleLocationsInfo.sampleLocationsCount = get_u32( d );
            m->sampleLocationsInfo.pSampleLocations = GET_ARRAY( d, m->sampleLocationsInfo.sampleLocationsCount,
                                                                 VkSampleLocationEXT );
            s = (void *)m;
        }
        else if (in == NXP_IN_DSL && stype == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO)
        {
            VkDescriptorSetLayoutBindingFlagsCreateInfo *f;
            VkDescriptorBindingFlags *flags;
            if (!(f = dec_alloc( d, sizeof(*f) ))) break;
            f->bindingCount = get_u32( d );
            if (get_bool( d ))
            {
                if (f->bindingCount > (size_t)(d->end - d->p) / sizeof(*flags)) dec_fail( d, NXP_CORRUPT );
                else if (f->bindingCount && (flags = dec_alloc( d, f->bindingCount * sizeof(*flags) )))
                {
                    get( d, flags, f->bindingCount * sizeof(*flags) );
                    f->pBindingFlags = flags;
                }
            }
            s = (void *)f;
        }
        else if (in == NXP_IN_DSL && stype == VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT)
        {
            VkMutableDescriptorTypeCreateInfoEXT *m;
            VkMutableDescriptorTypeListEXT *lists;
            uint32_t i;
            if (!(m = dec_alloc( d, sizeof(*m) ))) break;
            m->mutableDescriptorTypeListCount = get_count( d, 4, 0xffffffff );
            if (m->mutableDescriptorTypeListCount &&
                (lists = dec_alloc( d, m->mutableDescriptorTypeListCount * sizeof(*lists) )))
            {
                for (i = 0; i < m->mutableDescriptorTypeListCount && !d->status; i++)
                {
                    VkDescriptorType *types;
                    lists[i].descriptorTypeCount = get_count( d, sizeof(VkDescriptorType), 64 );
                    if (lists[i].descriptorTypeCount &&
                        (types = dec_alloc( d, lists[i].descriptorTypeCount * sizeof(*types) )))
                    {
                        get( d, types, lists[i].descriptorTypeCount * sizeof(*types) );
                        lists[i].pDescriptorTypes = types;
                    }
                }
                m->pMutableDescriptorTypeLists = lists;
            }
            s = (void *)m;
        }
        else
        {
            dec_fail( d, NXP_CORRUPT );
            break;
        }
        if (!s || d->status) break;
        s->sType = stype;
        dec_link( tail, s );
        tail = (void **)&s->pNext;
    }
}

/* ---- TAG, INSTANCE, DEVICE ------------------------------------------------- */

int nxp_encode_tag( const struct nxp_tag *tag, struct nxp_buf *out )
{
    put_str( out, tag->graphics );
    put_str( out, tag->engine_name );
    put_u32( out, tag->engine_version );
    put_str( out, tag->app_name );
    put_u32( out, tag->app_version );
    return out->failed;
}

int nxp_decode_tag( const void *payload, size_t size, struct nxp_arena *arena, struct nxp_tag *tag )
{
    struct dec d = { payload, (const unsigned char *)payload + size, arena };

    memset( tag, 0, sizeof(*tag) );
    tag->graphics = get_str( &d );
    tag->engine_name = get_str( &d );
    tag->engine_version = get_u32( &d );
    tag->app_name = get_str( &d );
    tag->app_version = get_u32( &d );
    if (!d.status && d.p != d.end) d.status = NXP_CORRUPT;
    return d.status;
}

static void put_names( struct nxp_buf *buf, const char * const *names, uint32_t count )
{
    uint32_t i;
    put_u32( buf, names ? count : 0 );
    for (i = 0; names && i < count; i++) put_str( buf, names[i] );
}

static const char * const *get_names( struct dec *d, uint32_t *count )
{
    const char **names = NULL;
    uint32_t i;

    *count = get_count( d, 4, 1024 );
    if (*count && (names = dec_alloc( d, *count * sizeof(*names) )))
        for (i = 0; i < *count; i++) names[i] = get_str( d );
    if (d->status) *count = 0;
    return names;
}

int nxp_encode_instance( const void *create_info, struct nxp_buf *out, struct nxp_encode_result *result )
{
    const VkInstanceCreateInfo *info = create_info;
    const VkApplicationInfo *app = info->pApplicationInfo;

    put_u32( out, info->flags );
    put_u8( out, !!app );
    if (app)
    {
        put_str( out, app->pApplicationName );
        put_u32( out, app->applicationVersion );
        put_str( out, app->pEngineName );
        put_u32( out, app->engineVersion );
        put_u32( out, app->apiVersion );
    }
    /* layers are the game's business: the prebuild runs without */
    put_names( out, info->ppEnabledExtensionNames, info->enabledExtensionCount );
    return out->failed;
}

int nxp_decode_instance( const void *payload, size_t size, struct nxp_arena *arena, void **create_info )
{
    struct dec d = { payload, (const unsigned char *)payload + size, arena };
    VkInstanceCreateInfo *info = dec_alloc( &d, sizeof(*info) );

    *create_info = NULL;
    if (!info) return d.status;
    info->sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info->flags = get_u32( &d );
    if (get_bool( &d ))
    {
        VkApplicationInfo *app = dec_alloc( &d, sizeof(*app) );
        if (app)
        {
            app->sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
            app->pApplicationName = get_str( &d );
            app->applicationVersion = get_u32( &d );
            app->pEngineName = get_str( &d );
            app->engineVersion = get_u32( &d );
            app->apiVersion = get_u32( &d );
            info->pApplicationInfo = app;
        }
    }
    info->ppEnabledExtensionNames = get_names( &d, &info->enabledExtensionCount );
    if (!d.status && d.p != d.end) d.status = NXP_CORRUPT;
    if (!d.status) *create_info = info;
    return d.status;
}

/* Device chains: the plain structures (features and a few settings) as they
 * are; the others are named in a list, for the log, and not replayed. */
int nxp_encode_device( const void *create_info, struct nxp_buf *out, struct nxp_encode_result *result )
{
    const VkDeviceCreateInfo *info = create_info;
    const VkBaseInStructure *s;
    uint32_t i, dropped[NXP_CHAIN_MAX], dropped_count = 0;
    unsigned int n = 0;

    put_u32( out, info->flags );
    put_u32( out, info->queueCreateInfoCount );
    for (i = 0; i < info->queueCreateInfoCount; i++)
    {
        const VkDeviceQueueCreateInfo *q = &info->pQueueCreateInfos[i];
        put_u32( out, q->flags );
        put_u32( out, q->queueFamilyIndex );
        put_u32( out, q->queueCount );
        put_u8( out, !!q->pQueuePriorities );
        if (q->pQueuePriorities) put( out, q->pQueuePriorities, q->queueCount * sizeof(float) );
    }
    put_names( out, info->ppEnabledExtensionNames, info->enabledExtensionCount );
    put_u8( out, !!info->pEnabledFeatures );
    if (info->pEnabledFeatures) put_fields( out, info->pEnabledFeatures, NXP_FIELDS( VkPhysicalDeviceFeatures ) );
    for (s = info->pNext; s; s = s->pNext)
    {
        const struct nxp_flat *flat;
        if (++n > NXP_CHAIN_MAX) return NXP_TOO_BIG;
        if ((flat = find_flat( nxp_device_flat, ARRAY_SIZE(nxp_device_flat), s->sType, NXP_IN_DEVICE )))
        {
            put_u32( out, s->sType );
            put_fields( out, s, flat->fields, flat->count );
        }
        else dropped[dropped_count++] = s->sType;
    }
    put_u32( out, 0 );
    put_u32( out, dropped_count );
    put( out, dropped, dropped_count * sizeof(*dropped) );
    if (result && dropped_count) result->unknown_stype = dropped[0];
    return out->failed;
}

int nxp_decode_device( const void *payload, size_t size, struct nxp_arena *arena, void **create_info )
{
    struct dec d = { payload, (const unsigned char *)payload + size, arena };
    VkDeviceCreateInfo *info = dec_alloc( &d, sizeof(*info) );
    VkDeviceQueueCreateInfo *queues = NULL;
    void **tail;
    uint32_t i, stype, n = 0;

    *create_info = NULL;
    if (!info) return d.status;
    info->sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info->flags = get_u32( &d );
    info->queueCreateInfoCount = get_count( &d, 13, 64 );
    if (info->queueCreateInfoCount && (queues = dec_alloc( &d, info->queueCreateInfoCount * sizeof(*queues) )))
    {
        for (i = 0; i < info->queueCreateInfoCount && !d.status; i++)
        {
            queues[i].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            queues[i].flags = get_u32( &d );
            queues[i].queueFamilyIndex = get_u32( &d );
            queues[i].queueCount = get_u32( &d );
            if (queues[i].queueCount > 64) dec_fail( &d, NXP_CORRUPT );
            if (get_bool( &d ) && queues[i].queueCount)
            {
                float *priorities = dec_alloc( &d, queues[i].queueCount * sizeof(float) );
                if (priorities) get( &d, priorities, queues[i].queueCount * sizeof(float) );
                queues[i].pQueuePriorities = priorities;
            }
        }
        info->pQueueCreateInfos = queues;
    }
    info->ppEnabledExtensionNames = get_names( &d, &info->enabledExtensionCount );
    if (get_bool( &d ))
    {
        VkPhysicalDeviceFeatures *features = dec_alloc( &d, sizeof(*features) );
        if (features) get_fields( &d, features, NXP_FIELDS( VkPhysicalDeviceFeatures ) );
        info->pEnabledFeatures = features;
    }
    tail = (void **)&info->pNext;
    while (!d.status && (stype = get_u32( &d )))
    {
        const struct nxp_flat *flat = find_flat( nxp_device_flat, ARRAY_SIZE(nxp_device_flat), stype, NXP_IN_DEVICE );
        VkBaseOutStructure *s;
        if (!flat || ++n > NXP_CHAIN_MAX)
        {
            dec_fail( &d, NXP_CORRUPT );
            break;
        }
        if (!(s = dec_alloc( &d, flat->size ))) break;
        get_fields( &d, s, flat->fields, flat->count );
        s->sType = stype;
        dec_link( tail, s );
        tail = (void **)&s->pNext;
    }
    i = get_count( &d, 4, NXP_CHAIN_MAX );
    get( &d, NULL, (size_t)i * 4 );
    if (!d.status && d.p != d.end) d.status = NXP_CORRUPT;
    if (!d.status) *create_info = info;
    return d.status;
}

/* ---- MODULE, IDMAP --------------------------------------------------------- */

#define NXP_MODULE_STORED 0
#define NXP_MODULE_ZSTD   1
#define SPIRV_MAGIC 0x07230203

int nxp_encode_module( const uint32_t *code, size_t size, int level, struct nxp_buf *out )
{
    size_t bound, packed;

    if (size > NXP_RECORD_MAX - 8 || size % 4) return NXP_TOO_BIG;
    put_u32( out, level ? NXP_MODULE_ZSTD : NXP_MODULE_STORED );
    put_u32( out, size );
    if (!level || out->failed)
    {
        put( out, code, size );
        return out->failed;
    }
    bound = ZSTD_compressBound( size );
    if (out->size + bound > NXP_RECORD_MAX) return NXP_TOO_BIG;
    if (out->size + bound > out->capacity)
    {
        unsigned char *data = realloc( out->data, out->size + bound );
        if (!data) return out->failed = NXP_NOMEM;
        out->data = data;
        out->capacity = out->size + bound;
    }
    packed = ZSTD_compress( out->data + out->size, bound, code, size, level );
    if (ZSTD_isError( packed ))
    {
        /* stored instead: the record still holds the code */
        out->size -= 8;
        put_u32( out, NXP_MODULE_STORED );
        put_u32( out, size );
        put( out, code, size );
        return out->failed;
    }
    out->size += packed;
    return out->failed;
}

int nxp_decode_module( const void *payload, size_t size, struct nxp_arena *arena, const uint32_t **code, size_t *code_size )
{
    struct dec d = { payload, (const unsigned char *)payload + size, arena };
    uint32_t method = get_u32( &d ), length = get_u32( &d );
    size_t left;
    void *data;

    *code = NULL;
    *code_size = 0;
    if (d.status) return d.status;
    if (!length || length % 4 || length > NXP_RECORD_MAX || method > NXP_MODULE_ZSTD) return NXP_CORRUPT;
    left = d.end - d.p;
    if (method == NXP_MODULE_STORED && left != length) return NXP_CORRUPT;
    if (method == NXP_MODULE_ZSTD && ZSTD_getFrameContentSize( d.p, left ) != length) return NXP_CORRUPT;
    if (!(data = arena_alloc( arena, length ))) return NXP_NOMEM;
    if (method == NXP_MODULE_STORED) memcpy( data, d.p, length );
    else
    {
        size_t got = ZSTD_decompress( data, length, d.p, left );
        if (ZSTD_isError( got ) || got != length) return NXP_CORRUPT;
    }
    if (((const uint32_t *)data)[0] != SPIRV_MAGIC) return NXP_CORRUPT;
    *code = data;
    *code_size = length;
    return NXP_OK;
}

int nxp_encode_idmap( const struct nxp_idmap *map, struct nxp_buf *out )
{
    if (!map->size || map->size > NXP_IDENTIFIER_MAX || !map->module_key) return NXP_CORRUPT;
    put_u32( out, map->size );
    put( out, map->identifier, map->size );
    put_u64( out, map->module_key );
    return out->failed;
}

int nxp_decode_idmap( const void *payload, size_t size, struct nxp_idmap *map )
{
    struct dec d = { payload, (const unsigned char *)payload + size };

    memset( map, 0, sizeof(*map) );
    map->size = get_u32( &d );
    if (d.status || !map->size || map->size > NXP_IDENTIFIER_MAX) return NXP_CORRUPT;
    get( &d, map->identifier, map->size );
    map->module_key = get_u64( &d );
    if (!d.status && (d.p != d.end || !map->module_key)) d.status = NXP_CORRUPT;
    return d.status;
}

/* ---- SAMPLER, DSL, PLAYOUT -------------------------------------------------- */

static void enc_sampler( struct enc *e, const VkSamplerCreateInfo *info )
{
    put_fields( e->buf, info, NXP_FIELDS( VkSamplerCreateInfo ) );
    enc_chain( e, info->pNext, NXP_IN_SAMPLER, info->sType );
}

static void *dec_sampler( struct dec *d )
{
    VkSamplerCreateInfo *info = dec_alloc( d, sizeof(*info) );
    if (!info) return NULL;
    info->sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    get_fields( d, info, NXP_FIELDS( VkSamplerCreateInfo ) );
    dec_chain( d, &info->pNext, NXP_IN_SAMPLER );
    return info;
}

static int immutable_samplers( VkDescriptorType type )
{
    return type == VK_DESCRIPTOR_TYPE_SAMPLER || type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

static void enc_dsl( struct enc *e, const VkDescriptorSetLayoutCreateInfo *info )
{
    uint32_t i, j;

    put_u32( e->buf, info->flags );
    put_u32( e->buf, info->bindingCount );
    for (i = 0; i < info->bindingCount; i++)
    {
        const VkDescriptorSetLayoutBinding *b = &info->pBindings[i];
        /* pImmutableSamplers means something for samplers only, else it may be anything */
        int samplers = immutable_samplers( b->descriptorType ) && b->pImmutableSamplers && b->descriptorCount;
        put_u32( e->buf, b->binding );
        put_u32( e->buf, b->descriptorType );
        put_u32( e->buf, b->descriptorCount );
        put_u32( e->buf, b->stageFlags );
        put_u8( e->buf, samplers );
        for (j = 0; samplers && j < b->descriptorCount; j++)
            put_u64( e->buf, enc_handle( e, NXP_REC_SAMPLER, H2K( b->pImmutableSamplers[j] ) ) );
    }
    enc_chain( e, info->pNext, NXP_IN_DSL, info->sType );
}

static void *dec_dsl( struct dec *d )
{
    VkDescriptorSetLayoutCreateInfo *info = dec_alloc( d, sizeof(*info) );
    VkDescriptorSetLayoutBinding *bindings;
    uint32_t i, j;

    if (!info) return NULL;
    info->sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info->flags = get_u32( d );
    info->bindingCount = get_count( d, 17, 0xffffffff );
    if (info->bindingCount && (bindings = dec_alloc( d, info->bindingCount * sizeof(*bindings) )))
    {
        for (i = 0; i < info->bindingCount && !d->status; i++)
        {
            VkDescriptorSetLayoutBinding *b = &bindings[i];
            b->binding = get_u32( d );
            b->descriptorType = get_u32( d );
            b->descriptorCount = get_u32( d );
            b->stageFlags = get_u32( d );
            if (get_bool( d ))
            {
                VkSampler *samplers;
                if (!immutable_samplers( b->descriptorType ) || !b->descriptorCount ||
                    b->descriptorCount > (size_t)(d->end - d->p) / 8)
                {
                    dec_fail( d, NXP_CORRUPT );
                    break;
                }
                if (!(samplers = dec_alloc( d, b->descriptorCount * sizeof(*samplers) ))) break;
                for (j = 0; j < b->descriptorCount; j++)
                {
                    uint64_t key = get_u64( d );
                    if (!key) dec_fail( d, NXP_CORRUPT );
                    samplers[j] = K2H( VkSampler, dec_handle( d, NXP_REC_SAMPLER, key ) );
                }
                b->pImmutableSamplers = samplers;
            }
        }
        info->pBindings = bindings;
    }
    dec_chain( d, &info->pNext, NXP_IN_DSL );
    return info;
}

static void enc_playout( struct enc *e, const VkPipelineLayoutCreateInfo *info )
{
    uint32_t i;

    put_u32( e->buf, info->flags );
    put_u32( e->buf, info->setLayoutCount );
    /* VK_NULL_HANDLE is allowed with INDEPENDENT_SETS: key 0 */
    for (i = 0; i < info->setLayoutCount; i++)
        put_u64( e->buf, enc_handle( e, NXP_REC_DSL, H2K( info->pSetLayouts[i] ) ) );
    put_u32( e->buf, info->pushConstantRangeCount );
    PUT_ARRAY( e->buf, info->pPushConstantRanges, info->pushConstantRangeCount, VkPushConstantRange );
    enc_chain( e, info->pNext, NXP_IN_PLAYOUT, info->sType );
}

static void *dec_playout( struct dec *d )
{
    VkPipelineLayoutCreateInfo *info = dec_alloc( d, sizeof(*info) );
    VkDescriptorSetLayout *layouts;
    uint32_t i;

    if (!info) return NULL;
    info->sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info->flags = get_u32( d );
    info->setLayoutCount = get_count( d, 8, 64 );
    if (info->setLayoutCount && (layouts = dec_alloc( d, info->setLayoutCount * sizeof(*layouts) )))
    {
        for (i = 0; i < info->setLayoutCount; i++)
            layouts[i] = K2H( VkDescriptorSetLayout, dec_handle( d, NXP_REC_DSL, get_u64( d ) ) );
        info->pSetLayouts = layouts;
    }
    info->pushConstantRangeCount = get_u32( d );
    info->pPushConstantRanges = GET_ARRAY( d, info->pushConstantRangeCount, VkPushConstantRange );
    dec_chain( d, &info->pNext, NXP_IN_PLAYOUT );
    return info;
}

/* ---- Stages ---------------------------------------------------------------- */

#define NXP_SOURCE_CODE       1
#define NXP_SOURCE_IDENTIFIER 2

static void enc_stage( struct enc *e, const VkPipelineShaderStageCreateInfo *stage )
{
    const VkShaderModuleCreateInfo *inline_code = find_struct( stage->pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO );
    const VkPipelineShaderStageModuleIdentifierCreateInfoEXT *id =
        find_struct( stage->pNext, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT );
    const VkSpecializationInfo *spec = stage->pSpecializationInfo;

    put_u32( e->buf, stage->flags );
    put_u32( e->buf, stage->stage );
    put_str( e->buf, stage->pName );
    if (stage->module)
    {
        /* a VkShaderModule: NVK hashes its code as it hashes inline code */
        put_u8( e->buf, NXP_SOURCE_CODE );
        put_u64( e->buf, enc_handle( e, NXP_REC_MODULE, H2K( stage->module ) ) );
    }
    else if (inline_code)
    {
        uint64_t key;
        /* its pNext is the rest of the stage's chain, encoded below */
        if (inline_code->codeSize % 4 || inline_code->codeSize > NXP_RECORD_MAX) enc_fail( e, NXP_TOO_BIG );
        if (e->status) return;
        key = nxp_module_key( inline_code->pCode, inline_code->codeSize );
        if (e->ctx && e->ctx->inline_module) e->ctx->inline_module( e->ctx->user, key, inline_code->pCode, inline_code->codeSize );
        put_u8( e->buf, NXP_SOURCE_CODE );
        put_u64( e->buf, key );
    }
    else if (id && id->identifierSize && id->identifierSize <= NXP_IDENTIFIER_MAX)
    {
        uint64_t key = 0;
        if (e->ctx && e->ctx->identifier_key) key = e->ctx->identifier_key( e->ctx->user, id->pIdentifier, id->identifierSize );
        if (!key)
        {
            if (!e->status && e->result) e->result->missing_type = NXP_REC_MODULE;
            enc_fail( e, NXP_NO_CODE );
            return;
        }
        put_u8( e->buf, NXP_SOURCE_IDENTIFIER );
        put_u64( e->buf, key );
        put_u8( e->buf, id->identifierSize );
        put( e->buf, id->pIdentifier, id->identifierSize );
    }
    else
    {
        enc_fail( e, id ? NXP_TOO_BIG : NXP_NO_CODE );
        return;
    }
    put_u8( e->buf, !!spec );
    if (spec)
    {
        put_u32( e->buf, spec->mapEntryCount );
        PUT_ARRAY( e->buf, spec->pMapEntries, spec->mapEntryCount, VkSpecializationMapEntry );
        put_u64( e->buf, spec->dataSize );
        if (spec->dataSize > NXP_RECORD_MAX) enc_fail( e, NXP_TOO_BIG );
        else put( e->buf, spec->pData, spec->dataSize );
    }
    enc_chain( e, stage->pNext, NXP_IN_STAGE, stage->sType );
}

static void dec_stage( struct dec *d, VkPipelineShaderStageCreateInfo *stage )
{
    uint8_t source;
    uint64_t key;

    stage->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage->flags = get_u32( d );
    stage->stage = get_u32( d );
    stage->pName = get_str( d );
    source = get_u8( d );
    key = get_u64( d );
    if (d->status) return;
    if ((source != NXP_SOURCE_CODE && source != NXP_SOURCE_IDENTIFIER) || !key)
    {
        dec_fail( d, NXP_CORRUPT );
        return;
    }
    if (d->info)
    {
        d->info->stages |= stage->stage;
        if (source == NXP_SOURCE_IDENTIFIER) d->info->identifier_stages |= stage->stage;
    }
    if (source == NXP_SOURCE_IDENTIFIER)
    {
        uint8_t size = get_u8( d ), *bytes;
        VkPipelineShaderStageModuleIdentifierCreateInfoEXT *id;
        if (!size || size > NXP_IDENTIFIER_MAX) dec_fail( d, NXP_CORRUPT );
        if (d->status || !(bytes = dec_alloc( d, size ))) return;
        get( d, bytes, size );
        if (d->ctx && (d->ctx->flags & NXP_DECODE_IDENTIFIERS) && !d->inspect)
        {
            if (!(id = dec_alloc( d, sizeof(*id) ))) return;
            id->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT;
            id->identifierSize = size;
            id->pIdentifier = bytes;
            stage->pNext = id;
            stage->module = 0;
            key = 0;   /* no code wanted */
        }
    }
    if (key)
    {
        const uint32_t *code = NULL;
        size_t code_size = 0;
        VkShaderModuleCreateInfo *module;
        static const uint32_t inspect_code[] = { SPIRV_MAGIC };

        if (d->dep) d->dep( d->dep_user, NXP_REC_MODULE, key );
        if (d->inspect)
        {
            code = inspect_code;
            code_size = sizeof(inspect_code);
        }
        else if (!d->ctx || !d->ctx->module_code || !d->ctx->module_code( d->ctx->user, key, &code, &code_size ) ||
                 !code || !code_size || code_size % 4)
        {
            dec_fail( d, NXP_MISSING_DEP );
            return;
        }
        if (!(module = dec_alloc( d, sizeof(*module) ))) return;
        module->sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        module->codeSize = code_size;
        module->pCode = code;
        stage->pNext = module;
    }
    if (get_bool( d ))
    {
        VkSpecializationInfo *spec = dec_alloc( d, sizeof(*spec) );
        uint64_t data_size;
        if (!spec) return;
        spec->mapEntryCount = get_u32( d );
        spec->pMapEntries = GET_ARRAY( d, spec->mapEntryCount, VkSpecializationMapEntry );
        data_size = get_u64( d );
        if (data_size > (size_t)(d->end - d->p)) dec_fail( d, NXP_CORRUPT );
        else if (data_size)
        {
            void *data = dec_alloc( d, data_size );
            if (data) get( d, data, data_size );
            spec->pData = data;
            spec->dataSize = data_size;
        }
        stage->pSpecializationInfo = spec;
    }
    {
        /* the stage's own chain goes after the code (or identifier) */
        const void *chain;
        void **tail = (void **)&stage->pNext;
        dec_chain( d, &chain, NXP_IN_STAGE );
        while (*tail) tail = (void **)&((VkBaseOutStructure *)*tail)->pNext;
        *tail = (void *)chain;
    }
}

/* ---- GFX, COMPUTE ---------------------------------------------------------- */

enum { S_VI, S_IA, S_TS, S_VP, S_RS, S_MS, S_DS, S_CB, S_DYN, S_COUNT };

static uint64_t pipeline_flags( const void *info, uint32_t flags, const VkPipelineCreateFlags2CreateInfo **flags2 )
{
    *flags2 = find_struct( ((const VkBaseInStructure *)info)->pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO );
    return *flags2 ? (*flags2)->flags : flags;
}

static uint32_t pipeline_kind( uint64_t flags, const void *chain )
{
    const VkPipelineLibraryCreateInfoKHR *libraries = find_struct( chain, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR );

    if (flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR) return NXP_PIPE_LIBRARY;
    if (libraries && libraries->libraryCount)
        return (flags & VK_PIPELINE_CREATE_2_LINK_TIME_OPTIMIZATION_BIT_EXT) ? NXP_PIPE_LINKED_LTO : NXP_PIPE_LINKED_FAST;
    return NXP_PIPE_MONOLITHIC;
}

static void enc_flags( struct enc *e, uint32_t flags, const VkPipelineCreateFlags2CreateInfo *flags2 )
{
    put_u32( e->buf, flags & ~(uint32_t)NXP_FLAGS_DROPPED );
    put_u8( e->buf, !!flags2 );
    /* its pNext is the rest of the pipeline's chain, encoded with it */
    if (flags2) put_u64( e->buf, flags2->flags & ~NXP_FLAGS_DROPPED );
}

static void dec_flags( struct dec *d, VkPipelineCreateFlags *flags, const VkPipelineCreateFlags2CreateInfo **flags2,
                       uint64_t *all )
{
    *flags = get_u32( d );
    *all = *flags;
    *flags2 = NULL;
    if (get_bool( d ))
    {
        VkPipelineCreateFlags2CreateInfo *f = dec_alloc( d, sizeof(*f) );
        if (!f) return;
        f->sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO;
        f->flags = get_u64( d );
        *all = f->flags;
        *flags2 = f;
    }
}

/* Prepends a decoded flags2 structure to a chain, where DXVK puts it. */
static const void *with_flags2( const VkPipelineCreateFlags2CreateInfo *flags2, const void *chain )
{
    if (!flags2) return chain;
    ((VkPipelineCreateFlags2CreateInfo *)flags2)->pNext = chain;
    return flags2;
}

/* Dynamic states that make a create-info's pointer or count ignored. */
#define DYN_VIEWPORT             0x0001
#define DYN_VIEWPORT_COUNT       0x0002
#define DYN_SCISSOR              0x0004
#define DYN_SCISSOR_COUNT        0x0008
#define DYN_DISCARD              0x0010
#define DYN_VERTEX_INPUT         0x0020
#define DYN_SAMPLE_MASK          0x0040
#define DYN_BLEND_ENABLE         0x0080
#define DYN_BLEND_EQUATION       0x0100
#define DYN_WRITE_MASK           0x0200
#define DYN_COLOR_WRITE          0x0400
#define DYN_SAMPLE_LOCATIONS     0x0800
#define DYN_SAMPLE_LOCATIONS_ON  0x1000

static uint32_t dynamic_bits( const VkPipelineDynamicStateCreateInfo *dyn )
{
    uint32_t i, bits = 0;

    for (i = 0; dyn && i < dyn->dynamicStateCount; i++)
    {
        switch (dyn->pDynamicStates[i])
        {
        case VK_DYNAMIC_STATE_VIEWPORT: bits |= DYN_VIEWPORT; break;
        case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT: bits |= DYN_VIEWPORT | DYN_VIEWPORT_COUNT; break;
        case VK_DYNAMIC_STATE_SCISSOR: bits |= DYN_SCISSOR; break;
        case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT: bits |= DYN_SCISSOR | DYN_SCISSOR_COUNT; break;
        case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE: bits |= DYN_DISCARD; break;
        case VK_DYNAMIC_STATE_VERTEX_INPUT_EXT: bits |= DYN_VERTEX_INPUT; break;
        case VK_DYNAMIC_STATE_SAMPLE_MASK_EXT: bits |= DYN_SAMPLE_MASK; break;
        case VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT: bits |= DYN_BLEND_ENABLE; break;
        case VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT: bits |= DYN_BLEND_EQUATION; break;
        case VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT: bits |= DYN_WRITE_MASK; break;
        case VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT: bits |= DYN_COLOR_WRITE; break;
        case VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT: bits |= DYN_SAMPLE_LOCATIONS; break;
        case VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_ENABLE_EXT: bits |= DYN_SAMPLE_LOCATIONS_ON; break;
        default: break;
        }
    }
    return bits;
}

#define GPL_VERTEX_INPUT VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT
#define GPL_PRE_RASTER   VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT
#define GPL_FRAGMENT     VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT
#define GPL_OUTPUT       VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT

/* Vulkan lets a graphics create-info hold garbage where a member is ignored:
 * the state of a part a library does not define, what rasterizer discard
 * turns off, what dynamic state replaces. A driver never
 * reads it; neither does the encoder, or a game's garbage would crash the
 * recorder and change the key. The rules are Mesa's, which NVK runs
 * (vk_graphics_pipeline_state_fill and the vk_*_state_init it calls), and
 * Fossilize's (parse_global_state_info, copy_graphics_pipeline). What is not
 * used is written as absent and decodes as NULL. */
static void gfx_use( const VkGraphicsPipelineCreateInfo *info, uint64_t flags, struct gfx_use *u )
{
    const VkGraphicsPipelineLibraryCreateInfoEXT *gpl =
        find_struct( info->pNext, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT );
    const VkPipelineLibraryCreateInfoKHR *libraries =
        find_struct( info->pNext, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR );
    const VkPipelineRenderingCreateInfo *rendering =
        find_struct( info->pNext, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO );
    int library = !!(flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR), discard;
    uint32_t dyn = dynamic_bits( info->pDynamicState ), stages = 0, i;

    memset( u, 0, sizeof(*u) );
    /* a library's stages are those of its shader parts; a library that names
     * none has none */
    u->stages = !library || (gpl && (gpl->flags & (GPL_PRE_RASTER | GPL_FRAGMENT)));
    u->layout = u->stages;
    for (i = 0; u->stages && i < info->stageCount && i < NXP_STAGES_MAX; i++) stages |= info->pStages[i].stage;

    if (gpl) u->parts = gpl->flags;
    else if (library || (libraries && libraries->libraryCount)) u->parts = 0;
    else
    {
        /* complete: vertex input with a vertex shader, the fragment parts
         * unless rasterizer discard is on for good */
        u->parts = GPL_PRE_RASTER;
        if (stages & VK_SHADER_STAGE_VERTEX_BIT) u->parts |= GPL_VERTEX_INPUT;
        if ((dyn & DYN_DISCARD) || !info->pRasterizationState || !info->pRasterizationState->rasterizerDiscardEnable)
            u->parts |= GPL_FRAGMENT | GPL_OUTPUT;
    }
    u->render_pass = !library || (u->parts & (GPL_PRE_RASTER | GPL_FRAGMENT | GPL_OUTPUT));

    u->rs = (u->parts & GPL_PRE_RASTER) && info->pRasterizationState;
    discard = u->rs && info->pRasterizationState->rasterizerDiscardEnable && !(dyn & DYN_DISCARD);
    if (stages & (VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_TASK_BIT_EXT)) u->parts &= ~GPL_VERTEX_INPUT;

    u->vi = (u->parts & GPL_VERTEX_INPUT) && info->pVertexInputState && !(dyn & DYN_VERTEX_INPUT);
    u->ia = (u->parts & GPL_VERTEX_INPUT) && info->pInputAssemblyState;
    u->ts = (u->parts & GPL_PRE_RASTER) && info->pTessellationState &&
            (stages & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT));
    u->vp = (u->parts & GPL_PRE_RASTER) && info->pViewportState && !discard;
    u->ms = (u->parts & (GPL_FRAGMENT | GPL_OUTPUT)) && info->pMultisampleState && !discard;
    u->ds = (u->parts & GPL_FRAGMENT) && info->pDepthStencilState && !discard;
    /* blend state with no colour attachment is ignored; only dynamic
     * rendering is recorded, so the attachments are VkPipelineRenderingCreateInfo's */
    u->cb = (u->parts & GPL_OUTPUT) && info->pColorBlendState && !discard &&
            rendering && rendering->colorAttachmentCount;

    u->viewports = u->vp && !(dyn & DYN_VIEWPORT);
    u->viewport_count = u->vp && !(dyn & DYN_VIEWPORT_COUNT);
    u->scissors = u->vp && !(dyn & DYN_SCISSOR);
    u->scissor_count = u->vp && !(dyn & DYN_SCISSOR_COUNT);
    u->sample_mask = u->ms && !(dyn & DYN_SAMPLE_MASK);
    u->cb_attachments = u->cb && (~dyn & (DYN_BLEND_ENABLE | DYN_BLEND_EQUATION | DYN_WRITE_MASK));
    u->color_write = !(dyn & DYN_COLOR_WRITE);
    u->sample_locations = !(dyn & DYN_SAMPLE_LOCATIONS);
    u->sample_locations_enable_dynamic = !!(dyn & DYN_SAMPLE_LOCATIONS_ON);
    u->formats = !!(u->parts & GPL_OUTPUT);
    u->view_mask = !!(u->parts & (GPL_PRE_RASTER | GPL_FRAGMENT | GPL_OUTPUT));
}

static void enc_gfx( struct enc *e, const VkGraphicsPipelineCreateInfo *info, uint32_t *kind )
{
    const VkPipelineCreateFlags2CreateInfo *flags2;
    uint64_t flags = pipeline_flags( info, info->flags, &flags2 );
    uint32_t i, stage_count;
    struct gfx_use use;

    *kind = pipeline_kind( flags, info->pNext );
    if (*kind == NXP_PIPE_LINKED_FAST && !(e->ctx && (e->ctx->flags & NXP_ENCODE_ALL)))
    {
        enc_fail( e, NXP_SKIP );
        return;
    }
    gfx_use( info, flags, &use );
    if (use.render_pass && info->renderPass)
    {
        /* DXVK and VKD3D-Proton render dynamically; render passes come later */
        if (!e->status && e->result) e->result->missing_type = NXP_REC_RPASS;
        enc_fail( e, NXP_UNSUPPORTED );
        return;
    }
    e->gfx = &use;
    enc_flags( e, info->flags, flags2 );
    stage_count = use.stages ? info->stageCount : 0;
    if (stage_count > NXP_STAGES_MAX) enc_fail( e, NXP_TOO_BIG );
    put_u32( e->buf, stage_count );
    for (i = 0; i < stage_count && !e->status; i++) enc_stage( e, &info->pStages[i] );

    put_u8( e->buf, (use.vi << S_VI) | (use.ia << S_IA) | (use.ts << S_TS) | (use.vp << S_VP) );
    put_u8( e->buf, (use.rs << (S_RS - 4)) | (use.ms << (S_MS - 4)) | (use.ds << (S_DS - 4)) |
                    (use.cb << (S_CB - 4)) | (!!info->pDynamicState << (S_DYN - 4)) );
    if (use.vi)
    {
        const VkPipelineVertexInputStateCreateInfo *vi = info->pVertexInputState;
        put_u32( e->buf, vi->flags );
        put_u32( e->buf, vi->vertexBindingDescriptionCount );
        PUT_ARRAY( e->buf, vi->pVertexBindingDescriptions, vi->vertexBindingDescriptionCount, VkVertexInputBindingDescription );
        put_u32( e->buf, vi->vertexAttributeDescriptionCount );
        PUT_ARRAY( e->buf, vi->pVertexAttributeDescriptions, vi->vertexAttributeDescriptionCount, VkVertexInputAttributeDescription );
        enc_chain( e, vi->pNext, NXP_IN_VI, vi->sType );
    }
    if (use.ia)
    {
        put_fields( e->buf, info->pInputAssemblyState, NXP_FIELDS( VkPipelineInputAssemblyStateCreateInfo ) );
        enc_chain( e, info->pInputAssemblyState->pNext, NXP_IN_IA, info->pInputAssemblyState->sType );
    }
    if (use.ts)
    {
        put_fields( e->buf, info->pTessellationState, NXP_FIELDS( VkPipelineTessellationStateCreateInfo ) );
        enc_chain( e, info->pTessellationState->pNext, NXP_IN_TS, info->pTessellationState->sType );
    }
    if (use.vp)
    {
        /* dynamic viewports and scissors: the arrays are ignored, with
         * _WITH_COUNT their counts too */
        const VkPipelineViewportStateCreateInfo *vp = info->pViewportState;
        int viewports = use.viewports && vp->pViewports, scissors = use.scissors && vp->pScissors;
        put_u32( e->buf, vp->flags );
        put_u32( e->buf, use.viewport_count ? vp->viewportCount : 0 );
        put_u8( e->buf, viewports );
        if (viewports) PUT_ARRAY( e->buf, vp->pViewports, vp->viewportCount, VkViewport );
        put_u32( e->buf, use.scissor_count ? vp->scissorCount : 0 );
        put_u8( e->buf, scissors );
        if (scissors) PUT_ARRAY( e->buf, vp->pScissors, vp->scissorCount, VkRect2D );
        enc_chain( e, vp->pNext, NXP_IN_VP, vp->sType );
    }
    if (use.rs)
    {
        put_fields( e->buf, info->pRasterizationState, NXP_FIELDS( VkPipelineRasterizationStateCreateInfo ) );
        enc_chain( e, info->pRasterizationState->pNext, NXP_IN_RS, info->pRasterizationState->sType );
    }
    if (use.ms)
    {
        const VkPipelineMultisampleStateCreateInfo *ms = info->pMultisampleState;
        uint32_t words = (ms->rasterizationSamples + 31) / 32;
        int mask = use.sample_mask && ms->pSampleMask;
        /* VK_SAMPLE_COUNT_64_BIT at most: two words; more is no sample count */
        if (mask && words > 2) enc_fail( e, NXP_UNSUPPORTED );
        put_u32( e->buf, ms->flags );
        put_u32( e->buf, ms->rasterizationSamples );
        put_u32( e->buf, ms->sampleShadingEnable );
        put( e->buf, &ms->minSampleShading, sizeof(float) );
        put_u32( e->buf, mask ? words : 0 );
        if (mask && !e->status) put( e->buf, ms->pSampleMask, words * sizeof(VkSampleMask) );
        put_u32( e->buf, ms->alphaToCoverageEnable );
        put_u32( e->buf, ms->alphaToOneEnable );
        enc_chain( e, ms->pNext, NXP_IN_MS, ms->sType );
    }
    if (use.ds)
    {
        put_fields( e->buf, info->pDepthStencilState, NXP_FIELDS( VkPipelineDepthStencilStateCreateInfo ) );
        enc_chain( e, info->pDepthStencilState->pNext, NXP_IN_DS, info->pDepthStencilState->sType );
    }
    if (use.cb)
    {
        /* blend enables, equations and write masks all dynamic: attachmentCount
         * and pAttachments are ignored (EXT_extended_dynamic_state3) */
        const VkPipelineColorBlendStateCreateInfo *cb = info->pColorBlendState;
        int attachments = use.cb_attachments && cb->pAttachments;
        put_u32( e->buf, cb->flags );
        put_u32( e->buf, cb->logicOpEnable );
        put_u32( e->buf, cb->logicOp );
        put_u32( e->buf, use.cb_attachments ? cb->attachmentCount : 0 );
        put_u8( e->buf, attachments );
        if (attachments) PUT_ARRAY( e->buf, cb->pAttachments, cb->attachmentCount, VkPipelineColorBlendAttachmentState );
        put( e->buf, cb->blendConstants, sizeof(cb->blendConstants) );
        enc_chain( e, cb->pNext, NXP_IN_CB, cb->sType );
    }
    if (info->pDynamicState)
    {
        const VkPipelineDynamicStateCreateInfo *dyn = info->pDynamicState;
        put_u32( e->buf, dyn->flags );
        put_u32( e->buf, dyn->dynamicStateCount );
        put( e->buf, dyn->pDynamicStates, dyn->dynamicStateCount * sizeof(VkDynamicState) );
        enc_chain( e, dyn->pNext, NXP_IN_DYN, dyn->sType );
    }
    /* the layout belongs to the shader parts, the subpass to all but vertex input */
    put_u64( e->buf, use.layout ? enc_handle( e, NXP_REC_PLAYOUT, H2K( info->layout ) ) : 0 );
    put_u32( e->buf, use.render_pass ? info->subpass : 0 );
    enc_chain( e, info->pNext, NXP_IN_GFX, info->sType );
    e->gfx = NULL;
}

static void *dec_gfx( struct dec *d )
{
    VkGraphicsPipelineCreateInfo *info = dec_alloc( d, sizeof(*info) );
    const VkPipelineCreateFlags2CreateInfo *flags2;
    VkPipelineShaderStageCreateInfo *stages;
    uint64_t flags;
    uint8_t present[2];
    uint32_t i;

    if (!info) return NULL;
    info->sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info->basePipelineIndex = -1;
    dec_flags( d, &info->flags, &flags2, &flags );
    info->stageCount = get_count( d, 14, NXP_STAGES_MAX );
    if (info->stageCount && (stages = dec_alloc( d, info->stageCount * sizeof(*stages) )))
    {
        for (i = 0; i < info->stageCount && !d->status; i++) dec_stage( d, &stages[i] );
        info->pStages = stages;
    }
    present[0] = get_u8( d );
    present[1] = get_u8( d );
    if ((present[0] & ~0x0f) || (present[1] & ~0x1f)) dec_fail( d, NXP_CORRUPT );
    if (present[0] & (1 << S_VI))
    {
        VkPipelineVertexInputStateCreateInfo *vi = dec_alloc( d, sizeof(*vi) );
        if (!vi) return NULL;
        vi->sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vi->flags = get_u32( d );
        vi->vertexBindingDescriptionCount = get_u32( d );
        vi->pVertexBindingDescriptions = GET_ARRAY( d, vi->vertexBindingDescriptionCount, VkVertexInputBindingDescription );
        vi->vertexAttributeDescriptionCount = get_u32( d );
        vi->pVertexAttributeDescriptions = GET_ARRAY( d, vi->vertexAttributeDescriptionCount, VkVertexInputAttributeDescription );
        dec_chain( d, &vi->pNext, NXP_IN_VI );
        info->pVertexInputState = vi;
    }
    if (present[0] & (1 << S_IA))
    {
        VkPipelineInputAssemblyStateCreateInfo *ia = dec_alloc( d, sizeof(*ia) );
        if (!ia) return NULL;
        ia->sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        get_fields( d, ia, NXP_FIELDS( VkPipelineInputAssemblyStateCreateInfo ) );
        dec_chain( d, &ia->pNext, NXP_IN_IA );
        info->pInputAssemblyState = ia;
    }
    if (present[0] & (1 << S_TS))
    {
        VkPipelineTessellationStateCreateInfo *ts = dec_alloc( d, sizeof(*ts) );
        if (!ts) return NULL;
        ts->sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
        get_fields( d, ts, NXP_FIELDS( VkPipelineTessellationStateCreateInfo ) );
        dec_chain( d, &ts->pNext, NXP_IN_TS );
        info->pTessellationState = ts;
    }
    if (present[0] & (1 << S_VP))
    {
        VkPipelineViewportStateCreateInfo *vp = dec_alloc( d, sizeof(*vp) );
        if (!vp) return NULL;
        vp->sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp->flags = get_u32( d );
        vp->viewportCount = get_u32( d );
        if (get_bool( d )) vp->pViewports = GET_ARRAY( d, vp->viewportCount, VkViewport );
        vp->scissorCount = get_u32( d );
        if (get_bool( d )) vp->pScissors = GET_ARRAY( d, vp->scissorCount, VkRect2D );
        dec_chain( d, &vp->pNext, NXP_IN_VP );
        info->pViewportState = vp;
    }
    if (present[1] & (1 << (S_RS - 4)))
    {
        VkPipelineRasterizationStateCreateInfo *rs = dec_alloc( d, sizeof(*rs) );
        if (!rs) return NULL;
        rs->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        get_fields( d, rs, NXP_FIELDS( VkPipelineRasterizationStateCreateInfo ) );
        dec_chain( d, &rs->pNext, NXP_IN_RS );
        info->pRasterizationState = rs;
    }
    if (present[1] & (1 << (S_MS - 4)))
    {
        VkPipelineMultisampleStateCreateInfo *ms = dec_alloc( d, sizeof(*ms) );
        uint32_t words;
        if (!ms) return NULL;
        ms->sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms->flags = get_u32( d );
        ms->rasterizationSamples = get_u32( d );
        ms->sampleShadingEnable = get_u32( d );
        get( d, &ms->minSampleShading, sizeof(float) );
        if ((words = get_count( d, sizeof(VkSampleMask), 2 )))
        {
            /* the encoder reads (samples + 31) / 32 words: no other count */
            if (words != (ms->rasterizationSamples + 31) / 32) dec_fail( d, NXP_CORRUPT );
            VkSampleMask *mask = dec_alloc( d, words * sizeof(*mask) );
            if (mask) get( d, mask, words * sizeof(*mask) );
            ms->pSampleMask = mask;
        }
        ms->alphaToCoverageEnable = get_u32( d );
        ms->alphaToOneEnable = get_u32( d );
        dec_chain( d, &ms->pNext, NXP_IN_MS );
        info->pMultisampleState = ms;
    }
    if (present[1] & (1 << (S_DS - 4)))
    {
        VkPipelineDepthStencilStateCreateInfo *ds = dec_alloc( d, sizeof(*ds) );
        if (!ds) return NULL;
        ds->sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        get_fields( d, ds, NXP_FIELDS( VkPipelineDepthStencilStateCreateInfo ) );
        dec_chain( d, &ds->pNext, NXP_IN_DS );
        info->pDepthStencilState = ds;
    }
    if (present[1] & (1 << (S_CB - 4)))
    {
        VkPipelineColorBlendStateCreateInfo *cb = dec_alloc( d, sizeof(*cb) );
        if (!cb) return NULL;
        cb->sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb->flags = get_u32( d );
        cb->logicOpEnable = get_u32( d );
        cb->logicOp = get_u32( d );
        cb->attachmentCount = get_u32( d );
        if (get_bool( d )) cb->pAttachments = GET_ARRAY( d, cb->attachmentCount, VkPipelineColorBlendAttachmentState );
        get( d, cb->blendConstants, sizeof(cb->blendConstants) );
        dec_chain( d, &cb->pNext, NXP_IN_CB );
        info->pColorBlendState = cb;
    }
    if (present[1] & (1 << (S_DYN - 4)))
    {
        VkPipelineDynamicStateCreateInfo *dyn = dec_alloc( d, sizeof(*dyn) );
        if (!dyn) return NULL;
        dyn->sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn->flags = get_u32( d );
        dyn->dynamicStateCount = get_count( d, sizeof(VkDynamicState), 1024 );
        if (dyn->dynamicStateCount)
        {
            VkDynamicState *states = dec_alloc( d, dyn->dynamicStateCount * sizeof(*states) );
            if (states) get( d, states, dyn->dynamicStateCount * sizeof(*states) );
            dyn->pDynamicStates = states;
        }
        dec_chain( d, &dyn->pNext, NXP_IN_DYN );
        info->pDynamicState = dyn;
    }
    info->layout = K2H( VkPipelineLayout, dec_handle( d, NXP_REC_PLAYOUT, get_u64( d ) ) );
    info->subpass = get_u32( d );
    dec_chain( d, &info->pNext, NXP_IN_GFX );
    info->pNext = with_flags2( flags2, info->pNext );
    if (d->info)
    {
        const VkGraphicsPipelineLibraryCreateInfoEXT *parts =
            find_struct( info->pNext, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT );
        d->info->kind = pipeline_kind( flags, info->pNext );
        d->info->library_parts = parts ? parts->flags : 0;
    }
    return info;
}

static void enc_compute( struct enc *e, const VkComputePipelineCreateInfo *info )
{
    const VkPipelineCreateFlags2CreateInfo *flags2;

    pipeline_flags( info, info->flags, &flags2 );
    enc_flags( e, info->flags, flags2 );
    enc_stage( e, &info->stage );
    put_u64( e->buf, enc_handle( e, NXP_REC_PLAYOUT, H2K( info->layout ) ) );
    enc_chain( e, info->pNext, NXP_IN_COMPUTE, info->sType );
}

static void *dec_compute( struct dec *d )
{
    VkComputePipelineCreateInfo *info = dec_alloc( d, sizeof(*info) );
    const VkPipelineCreateFlags2CreateInfo *flags2;
    uint64_t flags;

    if (!info) return NULL;
    info->sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info->basePipelineIndex = -1;
    dec_flags( d, &info->flags, &flags2, &flags );
    dec_stage( d, &info->stage );
    info->layout = K2H( VkPipelineLayout, dec_handle( d, NXP_REC_PLAYOUT, get_u64( d ) ) );
    dec_chain( d, &info->pNext, NXP_IN_COMPUTE );
    info->pNext = with_flags2( flags2, info->pNext );
    if (d->info) d->info->kind = NXP_PIPE_COMPUTE;
    return info;
}

/* ---- Entry points ---------------------------------------------------------- */

int nxp_encode_object( uint32_t type, const void *create_info, const struct nxp_encode_ctx *ctx,
                       struct nxp_buf *out, struct nxp_encode_result *result )
{
    struct enc e = { out, ctx, result };
    size_t start = out->size;
    uint32_t kind;

    if (result) memset( result, 0, sizeof(*result) );
    switch (type)
    {
    case NXP_REC_SAMPLER: enc_sampler( &e, create_info ); break;
    case NXP_REC_DSL:     enc_dsl( &e, create_info ); break;
    case NXP_REC_PLAYOUT: enc_playout( &e, create_info ); break;
    case NXP_REC_GFX:     enc_gfx( &e, create_info, &kind ); break;
    case NXP_REC_COMPUTE: enc_compute( &e, create_info ); break;
    case NXP_REC_RPASS:   e.status = NXP_UNSUPPORTED; break;
    default:              e.status = NXP_CORRUPT; break;
    }
    if (!e.status && out->failed) e.status = out->failed;
    if (e.status)
    {
        /* nothing half-written stays in the buffer */
        out->size = start;
        if (out->failed == NXP_TOO_BIG || out->failed == NXP_NOMEM) out->failed = 0;
    }
    return e.status;
}

static void *dec_object( struct dec *d, uint32_t type )
{
    switch (type)
    {
    case NXP_REC_SAMPLER: return dec_sampler( d );
    case NXP_REC_DSL:     return dec_dsl( d );
    case NXP_REC_PLAYOUT: return dec_playout( d );
    case NXP_REC_GFX:     return dec_gfx( d );
    case NXP_REC_COMPUTE: return dec_compute( d );
    }
    dec_fail( d, NXP_CORRUPT );
    return NULL;
}

int nxp_decode_object( uint32_t type, const void *payload, size_t size, struct nxp_arena *arena,
                       const struct nxp_decode_ctx *ctx, void **create_info )
{
    struct dec d = { payload, (const unsigned char *)payload + size, arena, ctx };
    void *info = dec_object( &d, type );

    *create_info = NULL;
    if (!d.status && d.p != d.end) d.status = NXP_CORRUPT;
    if (!d.status) *create_info = info;
    return d.status;
}

int nxp_inspect( uint32_t type, const void *payload, size_t size, struct nxp_record_info *info,
                 void (*dep)( void *user, uint32_t type, uint64_t key ), void *user )
{
    struct nxp_arena arena;
    struct dec d = { payload, (const unsigned char *)payload + size, &arena };
    int status;

    memset( info, 0, sizeof(*info) );
    switch (type)
    {
    case NXP_REC_SAMPLER: case NXP_REC_DSL: case NXP_REC_PLAYOUT: case NXP_REC_GFX: case NXP_REC_COMPUTE:
        break;
    default:
        return NXP_OK;   /* TAG, INSTANCE, DEVICE, MODULE, IDMAP need nothing */
    }
    nxp_arena_init( &arena, 0 );
    d.info = info;
    d.dep = dep;
    d.dep_user = user;
    d.inspect = 1;
    dec_object( &d, type );
    status = d.status;
    if (!status && d.p != d.end) status = NXP_CORRUPT;
    nxp_arena_free( &arena );
    if (status) memset( info, 0, sizeof(*info) );
    return status;
}

uint64_t nxp_scan( const void *file, size_t size, uint64_t tag_hash, nxp_record_fn fn, void *user, uint32_t *records )
{
    const unsigned char *base = file;
    struct nxp_file_header header;
    uint64_t offset = NXP_FILE_HEADER_SIZE;
    uint32_t seq = 0;

    if (records) *records = 0;
    if (size < NXP_FILE_HEADER_SIZE) return 0;
    memcpy( &header, base, sizeof(header) );
    if (memcmp( header.magic, NXP_MAGIC, 8 ) || header.version != NXP_FORMAT_VERSION ||
        header.header_size != NXP_FILE_HEADER_SIZE || header.tag_hash != tag_hash ||
        header.crc32c != nxp_crc32c( 0, &header, offsetof(struct nxp_file_header, crc32c) ))
        return 0;
    while (size - offset >= NXP_RECORD_HEADER_SIZE)
    {
        struct nxp_record_header rec;
        const unsigned char *payload = base + offset + NXP_RECORD_HEADER_SIZE;

        memcpy( &rec, base + offset, sizeof(rec) );
        if (rec.seq != seq || !rec.type || rec.type >= NXP_REC_TYPE_COUNT || !rec.key ||
            rec.size > NXP_RECORD_MAX || rec.size > size - offset - NXP_RECORD_HEADER_SIZE ||
            rec.crc32c != nxp_record_crc( &rec, payload ))
            break;
        if (fn && fn( user, &rec, payload, offset )) break;
        offset += NXP_RECORD_HEADER_SIZE + rec.size;
        seq++;
    }
    if (records) *records = seq;
    return offset;
}
