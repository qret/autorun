/* A stand-in for nx_pipeline_codec.c in the store's and the
 * recorder's host tests: the same API over a fake create-info, so the
 * recorder's side -- handles, identifiers, inline code, statuses -- is
 * driven without Vulkan. Payloads are plain bytes the test can predict. */

#include <stdlib.h>
#include <string.h>

#include "codec_stub.h"

uint64_t stub_last_keys[STUB_MAX_REFS];
unsigned int stub_last_key_count;

static void buf_add( struct nxp_buf *buf, const void *data, size_t size )
{
    if (buf->failed) return;
    if (buf->size + size > buf->capacity)
    {
        size_t capacity = buf->capacity ? buf->capacity : 64;
        unsigned char *bytes;

        while (capacity < buf->size + size) capacity *= 2;
        if (!(bytes = realloc( buf->data, capacity )))
        {
            buf->failed = 1;
            return;
        }
        buf->data = bytes;
        buf->capacity = capacity;
    }
    memcpy( buf->data + buf->size, data, size );
    buf->size += size;
}

void nxp_buf_free( struct nxp_buf *buf )
{
    free( buf->data );
    buf->data = NULL;
    buf->size = buf->capacity = 0;
}

int nxp_encode_tag( const struct nxp_tag *tag, struct nxp_buf *out )
{
    buf_add( out, "TAG:", 4 );
    buf_add( out, tag->graphics, strlen( tag->graphics ) + 1 );
    buf_add( out, tag->engine_name, strlen( tag->engine_name ) + 1 );
    buf_add( out, &tag->engine_version, 4 );
    buf_add( out, tag->app_name, strlen( tag->app_name ) + 1 );
    buf_add( out, &tag->app_version, 4 );
    return NXP_OK;
}

int nxp_encode_instance( const void *info, struct nxp_buf *out, struct nxp_encode_result *result )
{
    const struct stub_blob *blob = info;

    (void)result;
    buf_add( out, "INST", 4 );
    buf_add( out, blob->bytes, blob->size );
    return NXP_OK;
}

int nxp_encode_device( const void *info, struct nxp_buf *out, struct nxp_encode_result *result )
{
    const struct stub_blob *blob = info;

    if (blob->status)
    {
        result->unknown_stype = blob->unknown_stype;
        return blob->status;
    }
    buf_add( out, "DEVC", 4 );
    buf_add( out, blob->bytes, blob->size );
    return NXP_OK;
}

/* "Z", the level, then the code: the test sees it went through here. */
int nxp_encode_module( const uint32_t *code, size_t size, int level, struct nxp_buf *out )
{
    unsigned char head[2] = { 'Z', (unsigned char)level };

    buf_add( out, head, 2 );
    buf_add( out, code, size );
    return NXP_OK;
}

int nxp_encode_idmap( const struct nxp_idmap *map, struct nxp_buf *out )
{
    buf_add( out, map->identifier, NXP_IDENTIFIER_MAX );
    buf_add( out, &map->size, 4 );
    buf_add( out, &map->module_key, 8 );
    return NXP_OK;
}

int nxp_decode_idmap( const void *payload, size_t size, struct nxp_idmap *map )
{
    const unsigned char *p = payload;

    if (size != NXP_IDENTIFIER_MAX + 12) return NXP_CORRUPT;
    memcpy( map->identifier, p, NXP_IDENTIFIER_MAX );
    memcpy( &map->size, p + NXP_IDENTIFIER_MAX, 4 );
    memcpy( &map->module_key, p + NXP_IDENTIFIER_MAX + 4, 8 );
    return map->size && map->size <= NXP_IDENTIFIER_MAX ? NXP_OK : NXP_CORRUPT;
}

int nxp_encode_object( uint32_t type, const void *info, const struct nxp_encode_ctx *ctx, struct nxp_buf *out,
                       struct nxp_encode_result *result )
{
    const struct stub_object *object = info;
    unsigned int i;

    stub_last_key_count = 0;
    if (object->status == NXP_INCOMPLETE)
    {
        result->unknown_stype = object->unknown_stype;
        result->parent_stype = 28;
        return NXP_INCOMPLETE;
    }
    if (object->status) return object->status;
    if (object->fast_linked && !(ctx->flags & NXP_ENCODE_ALL)) return NXP_SKIP;
    buf_add( out, &type, 4 );
    buf_add( out, object->name, strlen( object->name ) + 1 );
    for (i = 0; i < object->ref_count; i++)
    {
        uint64_t key = ctx->handle_key( ctx->user, object->ref_types[i], object->refs[i] );

        stub_last_keys[stub_last_key_count++] = key;
        if (!key)
        {
            result->missing_type = object->ref_types[i];
            return NXP_UNKNOWN_HANDLE;
        }
        buf_add( out, &key, 8 );
    }
    if (object->code)
    {
        uint64_t key = nxp_module_key( object->code, object->code_size );

        ctx->inline_module( ctx->user, key, object->code, object->code_size );
        buf_add( out, &key, 8 );
    }
    if (object->identifier_size)
    {
        uint64_t key = ctx->identifier_key( ctx->user, object->identifier, object->identifier_size );

        stub_last_keys[stub_last_key_count++] = key;
        if (!key)
        {
            result->missing_type = NXP_REC_MODULE;
            return NXP_NO_CODE;
        }
        buf_add( out, &key, 8 );
    }
    return NXP_OK;
}
