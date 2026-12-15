/*
 * Recorded Vulkan pipelines, built again before a game starts
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * NVK compiles a pipeline's shaders when the game creates it, ~40 ms of a
 * core each, and Mesa keeps the result in its disk cache. That cache is lost
 * with a new Mesa, and what a crash or HOME left unwritten is compiled again
 * in the game. So while a game plays, win32u writes down every pipeline it
 * made -- SPIR-V and create-infos, Vulkan-level, independent of Mesa -- and
 * the launcher, after the game is picked and before it starts, makes again
 * those NVK's cache does not have, with the same device, the same layouts and
 * the same code, so Mesa's keys come out the same.
 *
 * Three parts, each in its own files, and this header is all they share:
 *   codec    nx_pipeline_codec.c -- create-info <-> bytes, by a white list of
 *            structures; handles become the keys of the records that made them
 *   store    nx_pipeline_store.c -- the .nxpipe file: read up to the first
 *            broken record, cut the rest, append in the background
 *   prebuild horizon-wine/source/pipeline_prebuild.c -- the launcher's build
 *
 * The file: one per game and graphics release (TAG), append only.
 *   file header, 32 bytes:  "NXPIPE\0\0", format version, header size,
 *                           hash of the tag, flags, crc32c of the first 28
 *   then records:           24-byte header, then `size` bytes of payload
 * A record's crc32c covers its header up to the crc and the payload. A reader
 * takes records in order until one runs past the end, fails its crc or does
 * not carry the next sequence number; the rest is cut before the next append
 * (Dolphin's LinearDiskCache), so one torn record costs that record only.
 * Records are in the order the game first made them: menu first. All numbers
 * little-endian (the Switch and the hosts the tests run on).
 *
 * Keys are 64-bit hashes of content (XXH64), never handles: a payload names
 * the records it depends on by their keys (Fossilize), so the same layout
 * made twice is one record, and a game's tenth run writes almost nothing.
 *   MODULE  nxp_module_key( SPIR-V )        -- the code, not its compression
 *   IDMAP   nxp_idmap_key( identifier )     -- looked up by identifier
 *   others  nxp_key( type, payload, size )  -- the encoded payload as is
 * No key is 0; 0 means "none" wherever a key is passed.
 *
 * The codec builds against Wine's own vulkan.h (win32u, WINE_UNIX_LIB); the
 * prebuild has Mesa's headers. So create-infos pass this header as void *:
 * the structures are Vulkan's ABI either way.
 */

#ifndef __WINE_NX_PIPELINE_H
#define __WINE_NX_PIPELINE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

/* ---- File format ---------------------------------------------------------- */

#define NXP_MAGIC            "NXPIPE\0\0"
#define NXP_FORMAT_VERSION   1
#define NXP_FILE_HEADER_SIZE 32
#define NXP_RECORD_HEADER_SIZE 24
/* A reader refuses a payload bigger than this: a size torn into a huge number
 * must not make it allocate (the biggest real record, a module, is ~100 KB). */
#define NXP_RECORD_MAX       (16u << 20)
/* Limits of the store. */
#define NXP_FILE_MAX         (64u << 20)
#define NXP_QUEUE_MAX        (8u << 20)
#define NXP_BATCH_BYTES      (64u << 10)
#define NXP_BATCH_MS         1000
/* VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT */
#define NXP_IDENTIFIER_MAX   32

struct nxp_file_header
{
    char     magic[8];      /* NXP_MAGIC */
    uint32_t version;       /* NXP_FORMAT_VERSION */
    uint32_t header_size;   /* NXP_FILE_HEADER_SIZE */
    uint64_t tag_hash;      /* nxp_tag_hash( tag->graphics ) */
    uint32_t flags;         /* 0 */
    uint32_t crc32c;        /* of the 28 bytes before it */
};

struct nxp_record_header
{
    uint32_t type;          /* enum nxp_record_type */
    uint32_t size;          /* payload bytes that follow */
    uint64_t key;           /* hash of the content, above */
    uint32_t seq;           /* 0 for the first record of the file, then +1 */
    uint32_t crc32c;        /* of the 20 bytes before it and the payload */
};

_Static_assert( sizeof(struct nxp_file_header) == NXP_FILE_HEADER_SIZE, "file header" );
_Static_assert( sizeof(struct nxp_record_header) == NXP_RECORD_HEADER_SIZE, "record header" );

enum nxp_record_type
{
    NXP_REC_TAG = 1,    /* who wrote it: graphics release, engine (struct nxp_tag) */
    NXP_REC_INSTANCE,   /* VkInstanceCreateInfo: API version, application, extensions */
    NXP_REC_DEVICE,     /* VkDeviceCreateInfo: extensions, the whole feature chain, queues */
    NXP_REC_MODULE,     /* SPIR-V, zstd-packed */
    NXP_REC_IDMAP,      /* shader module identifier -> MODULE key */
    NXP_REC_SAMPLER,    /* VkSamplerCreateInfo (immutable samplers of layouts) */
    NXP_REC_DSL,        /* VkDescriptorSetLayoutCreateInfo */
    NXP_REC_PLAYOUT,    /* VkPipelineLayoutCreateInfo */
    NXP_REC_RPASS,      /* VkRenderPassCreateInfo(2): reserved; not recorded yet */
    NXP_REC_GFX,        /* VkGraphicsPipelineCreateInfo: whole, library or linked */
    NXP_REC_COMPUTE,    /* VkComputePipelineCreateInfo */
    NXP_REC_TYPE_COUNT
};

/* What a GFX or COMPUTE record makes (nxp_inspect). The prebuild's first pass
 * takes MONOLITHIC, LIBRARY and COMPUTE -- without them the game stutters --
 * and its second LINKED_LTO, which DXVK makes in the background anyway.
 * LINKED_FAST is not recorded: linking libraries without LTO compiles nothing. */
enum nxp_pipeline_kind
{
    NXP_PIPE_NONE = 0,
    NXP_PIPE_MONOLITHIC,
    NXP_PIPE_LIBRARY,
    NXP_PIPE_LINKED_LTO,
    NXP_PIPE_LINKED_FAST,
    NXP_PIPE_COMPUTE,
};

/* ---- Results -------------------------------------------------------------- */

enum nxp_status
{
    NXP_OK = 0,
    NXP_INCOMPLETE,       /* a structure not on the white list: result->unknown_stype */
    NXP_UNSUPPORTED,      /* known but not replayed: a render pass, ray tracing */
    NXP_SKIP,             /* not worth a record: a fast-linked GPL pipeline */
    NXP_NO_CODE,          /* a stage given by identifier whose code is not known */
    NXP_UNKNOWN_HANDLE,   /* a handle not in the caller's table (made before recording) */
    NXP_NOMEM,
    NXP_TOO_BIG,          /* past NXP_RECORD_MAX or a count past the codec's limits */
    NXP_CORRUPT,          /* decoding: bytes that are not a payload of this type */
    NXP_MISSING_DEP,      /* decoding: a key the caller has no handle or code for */
};

/* Why encoding stopped, for the log: "[PIPEREC] ... incomplete X (sType ...)". */
struct nxp_encode_result
{
    uint32_t unknown_stype;   /* NXP_INCOMPLETE: the sType, else 0 */
    uint32_t parent_stype;    /* the structure whose pNext chain carried it */
    uint32_t missing_type;    /* NXP_UNKNOWN_HANDLE / NXP_NO_CODE: record type wanted */
};

/* ---- Primitives (here, inline: every part needs them) --------------------- */

/* CRC-32C (Castagnoli), chainable as zlib's crc32: start from 0, pass the
 * result on. Cortex-A57 has the CRC32C instructions (ARMv8 CRC extension). */
static inline uint32_t nxp_crc32c( uint32_t crc, const void *data, size_t size )
{
    const unsigned char *p = data;

    crc = ~crc;
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
    for (; size >= 8; p += 8, size -= 8)
    {
        uint64_t v;
        memcpy( &v, p, 8 );
        crc = __crc32cd( crc, v );
    }
    for (; size; p++, size--) crc = __crc32cb( crc, *p );
#else
    {
        static const uint32_t nibble[16] =
        {
            0x00000000, 0x105ec76f, 0x20bd8ede, 0x30e349b1, 0x417b1dbc, 0x5125dad3, 0x61c69362, 0x7198540d,
            0x82f63b78, 0x92a8fc17, 0xa24bb5a6, 0xb21572c9, 0xc38d26c4, 0xd3d3e1ab, 0xe330a81a, 0xf36e6f75,
        };
        for (; size; p++, size--)
        {
            crc ^= *p;
            crc = (crc >> 4) ^ nibble[crc & 15];
            crc = (crc >> 4) ^ nibble[crc & 15];
        }
    }
#endif
    return ~crc;
}

/* XXH64 (Yann Collet's algorithm, written from its specification). */
#define NXP_P1 0x9e3779b185ebca87ull
#define NXP_P2 0xc2b2ae3d27d4eb4full
#define NXP_P3 0x165667b19e3779f9ull
#define NXP_P4 0x85ebca77c2b2ae63ull
#define NXP_P5 0x27d4eb2f165667c5ull

static inline uint64_t nxp_rotl64( uint64_t x, int r ) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t nxp_read64( const unsigned char *p ) { uint64_t v; memcpy( &v, p, 8 ); return v; }
static inline uint32_t nxp_read32( const unsigned char *p ) { uint32_t v; memcpy( &v, p, 4 ); return v; }
static inline uint64_t nxp_xxh_round( uint64_t acc, uint64_t input )
{
    acc += input * NXP_P2;
    acc = nxp_rotl64( acc, 31 );
    return acc * NXP_P1;
}
static inline uint64_t nxp_xxh_merge( uint64_t acc, uint64_t val )
{
    acc ^= nxp_xxh_round( 0, val );
    return acc * NXP_P1 + NXP_P4;
}

static inline uint64_t nxp_hash64( const void *data, size_t size, uint64_t seed )
{
    const unsigned char *p = data, *end = p + size;
    uint64_t h;

    if (size >= 32)
    {
        uint64_t v1 = seed + NXP_P1 + NXP_P2, v2 = seed + NXP_P2, v3 = seed, v4 = seed - NXP_P1;
        const unsigned char *limit = end - 32;
        do
        {
            v1 = nxp_xxh_round( v1, nxp_read64( p ) );
            v2 = nxp_xxh_round( v2, nxp_read64( p + 8 ) );
            v3 = nxp_xxh_round( v3, nxp_read64( p + 16 ) );
            v4 = nxp_xxh_round( v4, nxp_read64( p + 24 ) );
            p += 32;
        } while (p <= limit);
        h = nxp_rotl64( v1, 1 ) + nxp_rotl64( v2, 7 ) + nxp_rotl64( v3, 12 ) + nxp_rotl64( v4, 18 );
        h = nxp_xxh_merge( h, v1 );
        h = nxp_xxh_merge( h, v2 );
        h = nxp_xxh_merge( h, v3 );
        h = nxp_xxh_merge( h, v4 );
    }
    else h = seed + NXP_P5;

    h += (uint64_t)size;
    for (; p + 8 <= end; p += 8)
    {
        h ^= nxp_xxh_round( 0, nxp_read64( p ) );
        h = nxp_rotl64( h, 27 ) * NXP_P1 + NXP_P4;
    }
    if (p + 4 <= end)
    {
        h ^= (uint64_t)nxp_read32( p ) * NXP_P1;
        h = nxp_rotl64( h, 23 ) * NXP_P2 + NXP_P3;
        p += 4;
    }
    for (; p < end; p++)
    {
        h ^= (*p) * NXP_P5;
        h = nxp_rotl64( h, 11 ) * NXP_P1;
    }
    h ^= h >> 33;
    h *= NXP_P2;
    h ^= h >> 29;
    h *= NXP_P3;
    h ^= h >> 32;
    return h;
}

/* A record's key from its payload; the type seeds the hash, never 0. */
static inline uint64_t nxp_key( uint32_t type, const void *payload, size_t size )
{
    uint64_t key = nxp_hash64( payload, size, type );
    return key ? key : 1;
}

static inline uint64_t nxp_module_key( const uint32_t *code, size_t size )
{
    return nxp_key( NXP_REC_MODULE, code, size );
}

static inline uint64_t nxp_idmap_key( const void *identifier, uint32_t size )
{
    return nxp_key( NXP_REC_IDMAP, identifier, size );
}

static inline uint64_t nxp_tag_hash( const char *graphics )
{
    return nxp_key( NXP_REC_TAG, graphics, strlen( graphics ) );
}

static inline void nxp_file_header_init( struct nxp_file_header *header, uint64_t tag_hash )
{
    memset( header, 0, sizeof(*header) );
    memcpy( header->magic, NXP_MAGIC, 8 );
    header->version = NXP_FORMAT_VERSION;
    header->header_size = NXP_FILE_HEADER_SIZE;
    header->tag_hash = tag_hash;
    header->crc32c = nxp_crc32c( 0, header, offsetof(struct nxp_file_header, crc32c) );
}

static inline uint32_t nxp_record_crc( const struct nxp_record_header *header, const void *payload )
{
    return nxp_crc32c( nxp_crc32c( 0, header, offsetof(struct nxp_record_header, crc32c) ), payload, header->size );
}

static inline void nxp_record_header_init( struct nxp_record_header *header, uint32_t type, uint64_t key,
                                           uint32_t seq, const void *payload, uint32_t size )
{
    header->type = type;
    header->size = size;
    header->key = key;
    header->seq = seq;
    header->crc32c = nxp_record_crc( header, payload );
}

/* ---- Codec (nx_pipeline_codec.c) ------------------------------------------ */

/* A growing byte buffer; encoders append to it. failed sticks after the first
 * allocation that did not succeed. */
struct nxp_buf
{
    unsigned char *data;
    size_t size, capacity;
    int failed;
};
void nxp_buf_free( struct nxp_buf *buf );

/* Memory for decoded create-infos, freed all at once; limit 0 = no limit. */
struct nxp_arena_block;
struct nxp_arena
{
    struct nxp_arena_block *head;
    size_t used, total, limit;
};
void nxp_arena_init( struct nxp_arena *arena, size_t limit );
void nxp_arena_reset( struct nxp_arena *arena );   /* keeps the first block */
void nxp_arena_free( struct nxp_arena *arena );

struct nxp_tag
{
    const char *graphics;      /* the release the runtime picked: "3.1.1-autorun", "vkd3d-proton-3.2" */
    const char *engine_name;   /* VkApplicationInfo, "" when none */
    uint32_t    engine_version;
    const char *app_name;
    uint32_t    app_version;
};

struct nxp_idmap
{
    uint8_t  identifier[NXP_IDENTIFIER_MAX];
    uint32_t size;
    uint64_t module_key;
};

/* What the encoder asks of the recorder. All calls come back on the caller's
 * thread, inside nxp_encode_object. */
struct nxp_encode_ctx
{
    void *user;
    unsigned flags;            /* NXP_ENCODE_* */
    /* handle -> key of the record it was made from; 0 = not known. type is
     * SAMPLER, DSL, PLAYOUT, RPASS, MODULE (a VkShaderModule) or GFX (a library). */
    uint64_t (*handle_key)( void *user, uint32_t type, uint64_t handle );
    /* shader module identifier -> key of the module with that code; 0 = not known */
    uint64_t (*identifier_key)( void *user, const uint8_t *identifier, uint32_t size );
    /* SPIR-V a stage carries inline (VkShaderModuleCreateInfo in its pNext).
     * code is the game's and lives only for this call: copy it to keep it. */
    void (*inline_module)( void *user, uint64_t key, const uint32_t *code, size_t size );
};
/* Encode fast-linked GPL pipelines too, instead of NXP_SKIP (tests). */
#define NXP_ENCODE_ALL 0x1

/* Encoders append the payload to out; the key is then nxp_key( type, out->data, out->size ). */
int nxp_encode_tag( const struct nxp_tag *tag, struct nxp_buf *out );
int nxp_encode_instance( const void *instance_create_info, struct nxp_buf *out, struct nxp_encode_result *result );
/* The host chain as win32u_vkCreateDevice gives it to the driver, after
 * convert_device_create_info: the extensions and features NVK keys on.
 * Never NXP_INCOMPLETE: structures with pointers (device groups, callbacks)
 * are left out and named in the record; result->unknown_stype gets the
 * first of them, for the log. */
int nxp_encode_device( const void *device_create_info, struct nxp_buf *out, struct nxp_encode_result *result );
/* SPIR-V -> zstd at level (1..19; 0 = stored). The key is nxp_module_key( code ). */
int nxp_encode_module( const uint32_t *code, size_t size, int level, struct nxp_buf *out );
int nxp_encode_idmap( const struct nxp_idmap *map, struct nxp_buf *out );
/* type: SAMPLER (VkSamplerCreateInfo), DSL, PLAYOUT, RPASS, GFX (one
 * VkGraphicsPipelineCreateInfo of the array), COMPUTE. */
int nxp_encode_object( uint32_t type, const void *create_info, const struct nxp_encode_ctx *ctx,
                       struct nxp_buf *out, struct nxp_encode_result *result );

/* What the prebuild gives the decoder. */
struct nxp_decode_ctx
{
    void *user;
    unsigned flags;            /* NXP_DECODE_* */
    /* key -> the handle the caller made from that record (SAMPLER, DSL,
     * PLAYOUT, RPASS, GFX library); 0 = not made: NXP_MISSING_DEP */
    uint64_t (*key_handle)( void *user, uint32_t type, uint64_t key );
    /* MODULE key -> its SPIR-V (from nxp_decode_module, kept by the caller);
     * nonzero = found. Stages always get their code inline, as DXVK gives it
     * (VkShaderModuleCreateInfo in the stage's pNext). */
    int (*module_code)( void *user, uint64_t key, const uint32_t **code, size_t *size );
};
/* A stage the game gave by identifier gets its identifier again, not its
 * code: with FAIL_ON_PIPELINE_COMPILE_REQUIRED that is NVK's cache probe.
 * Without this flag such stages get their code like the others. */
#define NXP_DECODE_IDENTIFIERS 0x1

/* Decoders never crash on any bytes: they check every length against size
 * and return NXP_CORRUPT. Out-structures live in the arena. */
int nxp_decode_tag( const void *payload, size_t size, struct nxp_arena *arena, struct nxp_tag *tag );
int nxp_decode_instance( const void *payload, size_t size, struct nxp_arena *arena, void **instance_create_info );
int nxp_decode_device( const void *payload, size_t size, struct nxp_arena *arena, void **device_create_info );
int nxp_decode_module( const void *payload, size_t size, struct nxp_arena *arena, const uint32_t **code, size_t *code_size );
int nxp_decode_idmap( const void *payload, size_t size, struct nxp_idmap *map );
int nxp_decode_object( uint32_t type, const void *payload, size_t size, struct nxp_arena *arena,
                       const struct nxp_decode_ctx *ctx, void **create_info );

/* Without decoding: what a record makes and which records it needs, in the
 * order the decoder will ask for them (dep may be NULL). */
struct nxp_record_info
{
    uint32_t kind;             /* enum nxp_pipeline_kind, GFX and COMPUTE */
    uint32_t library_parts;    /* VkGraphicsPipelineLibraryFlagsEXT a GFX record makes */
    uint32_t stages;           /* VkShaderStageFlags of its stages */
    uint32_t identifier_stages;/* of them, those the game gave by identifier */
};
int nxp_inspect( uint32_t type, const void *payload, size_t size, struct nxp_record_info *info,
                 void (*dep)( void *user, uint32_t type, uint64_t key ), void *user );

/* Walks a whole file in memory: the header (version and tag must match, else
 * 0), then records in order while each is whole, has its crc and the next seq.
 * fn sees each sound record; nonzero from it stops the walk there. Returns the
 * length of the sound beginning: where the store cuts and appends; records,
 * when not NULL, gets their count. */
typedef int (*nxp_record_fn)( void *user, const struct nxp_record_header *header, const void *payload,
                              uint64_t offset );
uint64_t nxp_scan( const void *file, size_t size, uint64_t tag_hash, nxp_record_fn fn, void *user,
                   uint32_t *records );

/* ---- Store (nx_pipeline_store.c) ----------------------------------------- */

struct nxp_store;
struct nxp_store_stats
{
    uint32_t records, by_type[NXP_REC_TYPE_COUNT];  /* sound ones at open */
    uint64_t sound_size, file_size;                  /* file_size > sound_size: a tail was cut */
    uint32_t added, added_by_type[NXP_REC_TYPE_COUNT];
    uint32_t dropped;                                /* not queued: queue or file limit */
    uint64_t queued_bytes;
};
/* Opens or creates path for tag_hash: reads the keys of its sound records,
 * cuts a broken tail before the first append; another version or tag starts
 * the file anew. */
int  nxp_store_open( struct nxp_store **store, const char *path, uint64_t tag_hash );
int  nxp_store_has( struct nxp_store *store, uint32_t type, uint64_t key );
/* Queues a record unless its key is there; the payload is copied. The
 * background writer appends a batch every NXP_BATCH_MS or NXP_BATCH_BYTES. */
int  nxp_store_add( struct nxp_store *store, uint32_t type, uint64_t key, const void *payload, size_t size );
int  nxp_store_flush( struct nxp_store *store );  /* write the queue now: HOME, exit */
void nxp_store_stats( struct nxp_store *store, struct nxp_store_stats *stats );
void nxp_store_close( struct nxp_store *store );  /* flushes */

/* ---- Prebuild (horizon-wine/source/pipeline_prebuild.c, branch C) ---------- */

/* Where the records live: beside the shader caches (shader_cache.h), outside
 * switch/wine and outside Mesa's folder, as they outlive a Mesa update. */
#ifndef NXP_CACHE_ROOT
#define NXP_CACHE_ROOT "sdmc:/switch/autorun-cache"
#endif
#define NXP_PIPELINES_DIR NXP_CACHE_ROOT "/pipelines"
#define NXP_FILE_SUFFIX ".nxpipe"
#define NXP_TAG_MAX  64
#define NXP_GAME_MAX 96

/* The game's folder name: exe name (letters, digits, '.', '-', '_' kept, the
 * rest '_', at most 48) + '-' + FNV-1a 64 of the exe path as the game's
 * settings keep it, in hex. Same name from the recorder and the launcher. */
static inline void nxp_game_dir( char out[NXP_GAME_MAX], const char *exe_path )
{
    static const char hex[] = "0123456789abcdef";
    const char *name = exe_path, *p;
    uint64_t hash = 0xcbf29ce484222325ull;
    size_t len = 0;
    int i;

    for (p = exe_path; *p; p++)
    {
        hash = (hash ^ (unsigned char)*p) * 0x100000001b3ull;
        if (*p == '/' || *p == '\\' || *p == ':') name = p + 1;
    }
    for (p = name; *p && len < 48; p++)
    {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '-' || c == '_';
        out[len++] = ok ? c : '_';
    }
    out[len++] = '-';
    for (i = 60; i >= 0; i -= 4) out[len++] = hex[(hash >> i) & 15];
    out[len] = 0;
}

/* The tag as a file name: the same characters as above, at most 48. */
static inline void nxp_tag_file( char out[NXP_TAG_MAX], const char *graphics )
{
    size_t len = 0;
    for (; *graphics && len < 48; graphics++)
    {
        char c = *graphics;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '-' || c == '_';
        out[len++] = ok ? c : '_';
    }
    out[len] = 0;
}

/* Set by the runtime before the game starts (runtime.c), read by win32u's
 * recorder in the same process: the graphics release the runtime put in
 * place and the game's folder (nxp_game_dir). Empty = do not record. */
extern char wine_nx_pipeline_tag[NXP_TAG_MAX];
extern char wine_nx_pipeline_game[NXP_GAME_MAX];

/* Switches, as config_bool( name, 1, file, 1 ) (runtime.c). */
#define NXP_SWITCH_RECORD       "pipeline-record"
#define NXP_SWITCH_RECORD_OFF   "no-pipeline-record.txt"
#define NXP_SWITCH_PREBUILD     "pipeline-prebuild"
#define NXP_SWITCH_PREBUILD_OFF "no-pipeline-prebuild.txt"
#define NXP_SWITCH_BOOST        "prebuild-cpu-boost"

/* The launcher's screen while it builds; both may be NULL. */
struct nxp_prebuild_ui
{
    void *user;
    /* done of total, eta_s 0 = not known yet; nonzero back = B, start now */
    int (*progress)( void *user, unsigned done, unsigned total, unsigned eta_s, const char *what );
};

struct nxp_prebuild_result
{
    unsigned records;         /* GFX + COMPUTE in the file */
    unsigned warm;            /* already in NVK's cache (probe) */
    unsigned built;
    unsigned skipped_blacklist, skipped_incomplete, skipped_device;
    unsigned failed;
    unsigned probe_ms, build_ms;
    int      cancelled_at;    /* index at B, -1 = not cancelled */
    int      boost;           /* FastLoad was on */
    long     mem_before_mb, mem_after_mb;
};

/* Between run_library and ui_quit (launcher.c). game: nxp_game_dir of the
 * picked game; tag: the graphics release it will start with. */
int pipeline_prebuild_run( const struct nxp_prebuild_ui *ui, const char *game, const char *tag,
                           struct nxp_prebuild_result *result );

#endif /* __WINE_NX_PIPELINE_H */
