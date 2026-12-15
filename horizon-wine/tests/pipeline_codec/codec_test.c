/* Host test of dlls/win32u/nx_pipeline_codec.c.
 * Built by tests/check_pipeline_codec.py with ASan and UBSan.
 *
 * Every record type goes create-info -> bytes -> create-info -> bytes and
 * must come back byte for byte; chains are the ones DXVK 3.1.1 and
 * VKD3D-Proton 3.2 send (GPL libraries, LTO, descriptor buffers, module
 * identifiers, mutable descriptors); every payload is then cut at each byte,
 * flipped and filled with noise, and decoding must refuse, never crash. */
#ifndef WINE_UNIX_LIB
#define WINE_UNIX_LIB
#endif
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "windef.h"
#include "winbase.h"
#include "wine/vulkan.h"
#include "nx_pipeline.h"

#define H( type, v ) ((type)(uintptr_t)(v))
#define CHECK( x ) do { if (!(x)) { fprintf( stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x ); exit( 1 ); } } while (0)
#define CHECK_EQ( a, b ) do { long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { \
    fprintf( stderr, "%s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b ); exit( 1 ); } } while (0)

char wine_nx_pipeline_tag[NXP_TAG_MAX], wine_nx_pipeline_game[NXP_GAME_MAX];

/* ---- The recorder's and the prebuild's tables, as the test keeps them ---- */

#define MAX_KEYS 256
static uint64_t known[MAX_KEYS];
static unsigned known_count;
static struct { uint64_t key; uint32_t *code; size_t size; } modules[64];
static unsigned module_count;
static struct { uint8_t id[32]; uint32_t size; uint64_t key; } ids[16];
static unsigned id_count;
static unsigned inline_calls;

static void remember( uint64_t key ) { CHECK( known_count < MAX_KEYS ); known[known_count++] = key; }
static int is_known( uint64_t key )
{
    unsigned i;
    for (i = 0; i < known_count; i++) if (known[i] == key) return 1;
    return 0;
}

/* A "handle" here is the key of the record it was made from. */
static uint64_t handle_key( void *user, uint32_t type, uint64_t handle ) { return is_known( handle ) ? handle : 0; }

static uint64_t identifier_key( void *user, const uint8_t *id, uint32_t size )
{
    unsigned i;
    for (i = 0; i < id_count; i++)
        if (ids[i].size == size && !memcmp( ids[i].id, id, size )) return ids[i].key;
    return 0;
}

static void add_module( uint64_t key, const uint32_t *code, size_t size )
{
    unsigned i;
    for (i = 0; i < module_count; i++) if (modules[i].key == key) return;
    CHECK( module_count < 64 );
    modules[module_count].key = key;
    modules[module_count].code = malloc( size );
    memcpy( modules[module_count].code, code, size );
    modules[module_count].size = size;
    module_count++;
}

static void inline_module( void *user, uint64_t key, const uint32_t *code, size_t size )
{
    CHECK( key == nxp_module_key( code, size ) );
    inline_calls++;
    add_module( key, code, size );
}

static uint64_t key_handle( void *user, uint32_t type, uint64_t key ) { return is_known( key ) ? key : 0; }

static int module_code( void *user, uint64_t key, const uint32_t **code, size_t *size )
{
    unsigned i;
    for (i = 0; i < module_count; i++)
        if (modules[i].key == key) { *code = modules[i].code; *size = modules[i].size; return 1; }
    return 0;
}

static const struct nxp_encode_ctx enc_ctx = { NULL, 0, handle_key, identifier_key, inline_module };
static const struct nxp_encode_ctx enc_all = { NULL, NXP_ENCODE_ALL, handle_key, identifier_key, inline_module };
static const struct nxp_decode_ctx dec_ctx = { NULL, 0, key_handle, module_code };
static const struct nxp_decode_ctx dec_ids = { NULL, NXP_DECODE_IDENTIFIERS, key_handle, module_code };

/* ---- Fuzzing: decoding refuses, never crashes ---------------------------- */

static uint64_t rng = 0x243f6a8885a308d3ull;
static uint32_t rnd( void ) { rng = rng * 6364136223846793005ull + 1442695040888963407ull; return rng >> 33; }

static int decode_any( uint32_t type, const unsigned char *p, size_t size, struct nxp_arena *arena, int reencode )
{
    void *info;
    int status;

    switch (type)
    {
    case NXP_REC_TAG: { struct nxp_tag tag; return nxp_decode_tag( p, size, arena, &tag ); }
    case NXP_REC_INSTANCE: return nxp_decode_instance( p, size, arena, &info );
    case NXP_REC_DEVICE:
        status = nxp_decode_device( p, size, arena, &info );
        if (!status && reencode)
        {
            struct nxp_buf buf = {0};
            CHECK( !nxp_encode_device( info, &buf, NULL ) );
            nxp_buf_free( &buf );
        }
        return status;
    case NXP_REC_MODULE: { const uint32_t *code; size_t n; return nxp_decode_module( p, size, arena, &code, &n ); }
    case NXP_REC_IDMAP: { struct nxp_idmap map; return nxp_decode_idmap( p, size, &map ); }
    }
    {
        struct nxp_record_info record;
        nxp_inspect( type, p, size, &record, NULL, NULL );
    }
    status = nxp_decode_object( type, p, size, arena, &dec_ctx, &info );
    if (!status && reencode)
    {
        /* what decodes is self-consistent: encoding it reads only what it holds */
        struct nxp_buf buf = {0};
        nxp_encode_object( type, info, &enc_all, &buf, NULL );
        nxp_buf_free( &buf );
    }
    return status;
}

static void fuzz( uint32_t type, const unsigned char *payload, size_t size )
{
    unsigned char *copy = malloc( size + 64 );
    struct nxp_arena arena;
    size_t i, n;

    nxp_arena_init( &arena, 64u << 20 );
    /* every cut short of the whole is refused */
    for (n = 0; n < size; n++)
    {
        memcpy( copy, payload, n );
        CHECK( decode_any( type, copy, n, &arena, 1 ) != NXP_OK );
        nxp_arena_reset( &arena );
    }
    /* a byte past the end is refused */
    memcpy( copy, payload, size );
    copy[size] = 0;
    CHECK( decode_any( type, copy, size + 1, &arena, 1 ) != NXP_OK );
    nxp_arena_reset( &arena );
    /* flipped bytes and runs of noise: any answer, no crash */
    for (i = 0; i < 1500; i++)
    {
        unsigned flips = 1 + rnd() % 4, f;
        memcpy( copy, payload, size );
        for (f = 0; f < flips && size; f++)
        {
            size_t at = rnd() % size;
            switch (rnd() % 4)
            {
            case 0: copy[at] ^= 1u << (rnd() % 8); break;
            case 1: copy[at] = rnd(); break;
            case 2: copy[at] = 0xff; break;
            case 3: if (at + 4 <= size) { uint32_t v = rnd() % 3 ? 0xffffffffu : rnd(); memcpy( copy + at, &v, 4 ); } break;
            }
        }
        decode_any( type, copy, size, &arena, 1 );
        nxp_arena_reset( &arena );
    }
    for (i = 0; i < 200; i++)
    {
        size_t len = rnd() % (size + 64);
        for (n = 0; n < len; n++) copy[n] = rnd();
        decode_any( type, copy, len, &arena, 1 );
        nxp_arena_reset( &arena );
    }
    nxp_arena_free( &arena );
    free( copy );
}

/* ---- Round trips ---------------------------------------------------------- */

static int same( const struct nxp_buf *a, const struct nxp_buf *b )
{
    return a->size == b->size && !memcmp( a->data, b->data, a->size );
}

/* Encodes, decodes, encodes again: the same bytes. Returns the record key,
 * remembered as a made object, as the recorder would. */
static uint64_t object( uint32_t type, const void *info, int expect, struct nxp_record_info *record )
{
    struct nxp_buf b1 = {0}, b2 = {0}, b3 = {0};
    struct nxp_encode_result result;
    struct nxp_arena arena;
    struct nxp_record_info dummy;
    void *decoded;
    uint64_t key;
    int status;

    status = nxp_encode_object( type, info, &enc_ctx, &b1, &result );
    CHECK_EQ( status, expect );
    if (status)
    {
        CHECK_EQ( b1.size, 0 );
        nxp_buf_free( &b1 );
        return 0;
    }
    key = nxp_key( type, b1.data, b1.size );
    nxp_arena_init( &arena, 0 );
    CHECK_EQ( nxp_decode_object( type, b1.data, b1.size, &arena, &dec_ctx, &decoded ), NXP_OK );
    status = nxp_encode_object( type, decoded, &enc_all, &b2, &result );
    if (status) fprintf( stderr, "type %u: again %d, sType %u in %u, missing %u\n", type, status,
                         result.unknown_stype, result.parent_stype, result.missing_type );
    CHECK_EQ( status, NXP_OK );
    CHECK_EQ( nxp_inspect( type, b1.data, b1.size, record ? record : &dummy, NULL, NULL ), NXP_OK );
    /* by default a stage the game gave by identifier comes back with its
     * code: the same record but for that */
    if (!(record ? record : &dummy)->identifier_stages) CHECK( same( &b1, &b2 ) );
    else CHECK( b1.size != b2.size );
    /* identifiers kept as identifiers come back the same too */
    CHECK_EQ( nxp_decode_object( type, b1.data, b1.size, &arena, &dec_ids, &decoded ), NXP_OK );
    CHECK_EQ( nxp_encode_object( type, decoded, &enc_all, &b3, &result ), NXP_OK );
    CHECK( same( &b1, &b3 ) );
    CHECK_EQ( nxp_inspect( type, b1.data, b1.size, record ? record : &dummy, NULL, NULL ), NXP_OK );
    fuzz( type, b1.data, b1.size );
    nxp_arena_free( &arena );
    nxp_buf_free( &b1 );
    nxp_buf_free( &b2 );
    nxp_buf_free( &b3 );
    remember( key );
    return key;
}

static uint64_t key_of( uint32_t type, const void *info, const struct nxp_encode_ctx *ctx )
{
    struct nxp_buf b = {0};
    uint64_t key;
    CHECK_EQ( nxp_encode_object( type, info, ctx, &b, NULL ), NXP_OK );
    key = nxp_key( type, b.data, b.size );
    nxp_buf_free( &b );
    return key;
}

/* ---- Fixtures ------------------------------------------------------------- */

static uint32_t spirv_vs[64], spirv_fs[96], spirv_cs[48];

static void make_spirv( uint32_t *code, size_t words, uint32_t seed )
{
    size_t i;
    code[0] = 0x07230203;
    code[1] = 0x00010600;
    /* instructions of a few shapes, as real SPIR-V: it packs */
    for (i = 2; i < words; i++) code[i] = ((uint32_t)(i % 6 + 2) << 16) | (uint32_t)((i / 6) % 40) | (seed << 24);
}

/* Structures with their padding filled with garbage, as a game leaves it:
 * memset first, then the members. */
#define DIRTY( s ) memset( &(s), 0xa5, sizeof(s) )

static void test_primitives( void )
{
    const char *s = "Nobody inspects the spammish repetition";
    char game[NXP_GAME_MAX], tag[NXP_TAG_MAX];

    CHECK( nxp_hash64( "", 0, 0 ) == 0xef46db3751d8e999ull );
    CHECK( nxp_hash64( "a", 1, 0 ) == 0xd24ec4f1a98c6e5bull );
    CHECK( nxp_hash64( "abc", 3, 0 ) == 0x44bc2cf5ad770999ull );
    CHECK( nxp_hash64( s, strlen( s ), 0 ) == 0xfbcea83c8a378bf1ull );
    CHECK( nxp_crc32c( 0, "123456789", 9 ) == 0xe3069283 );
    CHECK( nxp_crc32c( nxp_crc32c( 0, "1234", 4 ), "56789", 5 ) == 0xe3069283 );
    CHECK( nxp_key( NXP_REC_GFX, "x", 1 ) != nxp_key( NXP_REC_DSL, "x", 1 ) );
    nxp_game_dir( game, "sdmc:/Games/DmC/DMC Devil May Cry.exe" );
    CHECK( !strncmp( game, "DMC_Devil_May_Cry.exe-", 22 ) && strlen( game ) == 38 );
    nxp_tag_file( tag, "3.1.1-sarek/autorun" );
    CHECK( !strcmp( tag, "3.1.1-sarek_autorun" ) );
}

static void simple( uint32_t type, const void *payload, size_t size, int fuzz_it )
{
    if (fuzz_it) fuzz( type, payload, size );
}

static void test_tag_instance_device( void )
{
    struct nxp_tag tag = { "3.1.1-autorun", "DXVK", 0x4000, "DMC-DevilMayCry.exe", 1 }, back;
    struct nxp_buf b = {0}, b2 = {0};
    struct nxp_arena arena;
    struct nxp_encode_result result;
    void *info;

    nxp_arena_init( &arena, 0 );
    CHECK_EQ( nxp_encode_tag( &tag, &b ), NXP_OK );
    CHECK_EQ( nxp_decode_tag( b.data, b.size, &arena, &back ), NXP_OK );
    CHECK( !strcmp( back.graphics, tag.graphics ) && !strcmp( back.engine_name, "DXVK" ) && back.engine_version == 0x4000 );
    CHECK( !strcmp( back.app_name, tag.app_name ) && back.app_version == 1 );
    simple( NXP_REC_TAG, b.data, b.size, 1 );
    b.size = 0;

    {
        const char *exts[] = { "VK_KHR_surface", "VK_KHR_get_surface_capabilities2" };
        VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmc.exe", 3, "DXVK", 0x4000, VK_API_VERSION_1_3 };
        VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, exts };
        VkInstanceCreateInfo *d;
        CHECK_EQ( nxp_encode_instance( &ci, &b, &result ), NXP_OK );
        CHECK_EQ( nxp_decode_instance( b.data, b.size, &arena, &info ), NXP_OK );
        d = info;
        CHECK( d->pApplicationInfo && d->pApplicationInfo->apiVersion == VK_API_VERSION_1_3 );
        CHECK( d->enabledExtensionCount == 2 && !strcmp( d->ppEnabledExtensionNames[1], exts[1] ) );
        CHECK_EQ( nxp_encode_instance( d, &b2, &result ), NXP_OK );
        CHECK( same( &b, &b2 ) );
        simple( NXP_REC_INSTANCE, b.data, b.size, 1 );
        b.size = b2.size = 0;
    }

    {
        /* the chain win32u gives NVK: features2 + core 1.1-1.3 + extension
         * features, a device group (pointers: dropped, named) */
        const char *exts[] = { "VK_KHR_swapchain", "VK_EXT_graphics_pipeline_library", "VK_EXT_descriptor_buffer" };
        float priorities[2] = { 1.0f, 0.5f };
        VkDeviceQueueCreateInfo queues[2] = {
            { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 2, priorities },
            { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 1, 1, priorities },
        };
        VkPhysicalDeviceFeatures2 f2;
        VkPhysicalDeviceVulkan12Features v12;
        VkPhysicalDeviceVulkan13Features v13;
        VkPhysicalDeviceRobustness2FeaturesEXT rb2;
        VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl;
        VkPhysicalDeviceDescriptorBufferFeaturesEXT db;
        VkPhysicalDevice phys = H( VkPhysicalDevice, 0x1234 );
        VkDeviceGroupDeviceCreateInfo group = { VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO, NULL, 1, &phys };
        VkDeviceCreateInfo ci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 2, queues, 0, NULL, 3, exts, NULL };
        VkDeviceCreateInfo *d;
        const VkPhysicalDeviceRobustness2FeaturesEXT *drb;
        uint64_t k1, k2;

        DIRTY( f2 ); DIRTY( v12 ); DIRTY( v13 ); DIRTY( rb2 ); DIRTY( gpl ); DIRTY( db );
        memset( &f2.features, 0, sizeof(f2.features) );
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2; f2.pNext = &v12;
        f2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
        f2.features.robustBufferAccess = VK_TRUE;
        memset( (char *)&v12 + 16, 0, sizeof(v12) - 16 );
        v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES; v12.pNext = &v13;
        v12.descriptorIndexing = v12.bufferDeviceAddress = v12.timelineSemaphore = VK_TRUE;
        memset( (char *)&v13 + 16, 0, sizeof(v13) - 16 );
        v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES; v13.pNext = &group;
        v13.dynamicRendering = v13.synchronization2 = VK_TRUE;
        group.pNext = &rb2;
        rb2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT; rb2.pNext = &gpl;
        rb2.robustBufferAccess2 = VK_TRUE; rb2.robustImageAccess2 = VK_FALSE; rb2.nullDescriptor = VK_TRUE;
        gpl.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT; gpl.pNext = &db;
        gpl.graphicsPipelineLibrary = VK_TRUE;
        db.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT; db.pNext = NULL;
        db.descriptorBuffer = VK_TRUE; db.descriptorBufferCaptureReplay = VK_FALSE;
        db.descriptorBufferImageLayoutIgnored = VK_FALSE; db.descriptorBufferPushDescriptors = VK_TRUE;

        memset( &result, 0, sizeof(result) );
        CHECK_EQ( nxp_encode_device( &ci, &b, &result ), NXP_OK );
        CHECK_EQ( result.unknown_stype, VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO );
        k1 = nxp_key( NXP_REC_DEVICE, b.data, b.size );
        CHECK_EQ( nxp_decode_device( b.data, b.size, &arena, &info ), NXP_OK );
        d = info;
        CHECK( d->queueCreateInfoCount == 2 && d->pQueueCreateInfos[0].queueCount == 2 &&
               d->pQueueCreateInfos[0].pQueuePriorities[1] == 0.5f && d->pQueueCreateInfos[1].queueFamilyIndex == 1 );
        CHECK( d->enabledExtensionCount == 3 && !strcmp( d->ppEnabledExtensionNames[2], "VK_EXT_descriptor_buffer" ) );
        CHECK( !d->pEnabledFeatures );
        CHECK( ((const VkPhysicalDeviceFeatures2 *)d->pNext)->features.shaderStorageImageWriteWithoutFormat );
        drb = (const void *)((const VkBaseInStructure *)((const VkBaseInStructure *)d->pNext)->pNext)->pNext;
        CHECK( ((const VkPhysicalDeviceVulkan13Features *)drb)->dynamicRendering );   /* v13 came third */
        drb = (const void *)((const VkBaseInStructure *)drb)->pNext;   /* the group is gone */
        CHECK( drb->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT && drb->nullDescriptor &&
               drb->robustBufferAccess2 && !drb->robustImageAccess2 );
        CHECK_EQ( nxp_encode_device( d, &b2, NULL ), NXP_OK );
        /* the decoded chain has no group: its list of dropped ones is empty */
        CHECK( b2.size == b.size - 4 );
        /* garbage in padding changes nothing */
        f2.pNext = &v12;
        b2.size = 0;
        memset( &rb2, 0x3c, sizeof(rb2) );
        rb2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT; rb2.pNext = &gpl;
        rb2.robustBufferAccess2 = VK_TRUE; rb2.robustImageAccess2 = VK_FALSE; rb2.nullDescriptor = VK_TRUE;
        CHECK_EQ( nxp_encode_device( &ci, &b2, NULL ), NXP_OK );
        k2 = nxp_key( NXP_REC_DEVICE, b2.data, b2.size );
        CHECK( k1 == k2 );
        simple( NXP_REC_DEVICE, b.data, b.size, 1 );
        b.size = b2.size = 0;
        /* VkPhysicalDeviceFeatures given directly */
        ci.pNext = NULL;
        ci.pEnabledFeatures = &f2.features;
        CHECK_EQ( nxp_encode_device( &ci, &b, NULL ), NXP_OK );
        CHECK_EQ( nxp_decode_device( b.data, b.size, &arena, &info ), NXP_OK );
        CHECK( ((VkDeviceCreateInfo *)info)->pEnabledFeatures->robustBufferAccess );
        b.size = 0;
    }
    nxp_arena_free( &arena );
    nxp_buf_free( &b );
    nxp_buf_free( &b2 );
}

static void test_module_idmap( void )
{
    struct nxp_buf b = {0};
    struct nxp_arena arena;
    const uint32_t *code;
    size_t size;
    struct nxp_idmap map = { { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 }, 16, 0x1234 }, back;
    int level;

    nxp_arena_init( &arena, 0 );
    for (level = 0; level <= 3; level += 3)
    {
        CHECK_EQ( nxp_encode_module( spirv_fs, sizeof(spirv_fs), level, &b ), NXP_OK );
        if (level) CHECK( b.size < sizeof(spirv_fs) );   /* packed */
        CHECK_EQ( nxp_decode_module( b.data, b.size, &arena, &code, &size ), NXP_OK );
        CHECK( size == sizeof(spirv_fs) && !memcmp( code, spirv_fs, size ) );
        fuzz( NXP_REC_MODULE, b.data, b.size );
        b.size = 0;
    }
    CHECK_EQ( nxp_encode_module( spirv_fs, 6, 3, &b ), NXP_TOO_BIG );   /* not whole words */
    b.size = 0;
    CHECK_EQ( nxp_encode_idmap( &map, &b ), NXP_OK );
    CHECK_EQ( nxp_decode_idmap( b.data, b.size, &back ), NXP_OK );
    CHECK( back.size == 16 && back.module_key == 0x1234 && !memcmp( back.identifier, map.identifier, 16 ) );
    fuzz( NXP_REC_IDMAP, b.data, b.size );
    map.size = 33;
    b.size = 0;
    CHECK( nxp_encode_idmap( &map, &b ) != NXP_OK );
    nxp_arena_free( &arena );
    nxp_buf_free( &b );
}

/* ---- DXVK 3.1.1: samplers, layouts with descriptor buffers, GPL -------- */

static uint64_t dxvk_sampler( void )
{
    VkSamplerCustomBorderColorCreateInfoEXT border;
    VkSamplerReductionModeCreateInfo reduction;
    VkSamplerCreateInfo info;
    uint64_t key, key2;

    DIRTY( border ); DIRTY( reduction ); DIRTY( info );
    border.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT; border.pNext = &reduction;
    memset( &border.customBorderColor, 0, sizeof(border.customBorderColor) );
    border.customBorderColor.float32[3] = 1.0f;
    border.format = VK_FORMAT_UNDEFINED;
    reduction.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO; reduction.pNext = NULL;
    reduction.reductionMode = VK_SAMPLER_REDUCTION_MODE_MIN;
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO; info.pNext = &border; info.flags = 0;
    info.magFilter = info.minFilter = VK_FILTER_LINEAR; info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    info.mipLodBias = 0.25f; info.anisotropyEnable = VK_TRUE; info.maxAnisotropy = 16.0f;
    info.compareEnable = VK_FALSE; info.compareOp = VK_COMPARE_OP_NEVER; info.minLod = 0; info.maxLod = 1000.0f;
    info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT; info.unnormalizedCoordinates = VK_FALSE;
    key = object( NXP_REC_SAMPLER, &info, NXP_OK, NULL );
    /* other garbage in the padding: the same key */
    memset( &info, 0x5a, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO; info.pNext = &border; info.flags = 0;
    info.magFilter = info.minFilter = VK_FILTER_LINEAR; info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    info.mipLodBias = 0.25f; info.anisotropyEnable = VK_TRUE; info.maxAnisotropy = 16.0f;
    info.compareEnable = VK_FALSE; info.compareOp = VK_COMPARE_OP_NEVER; info.minLod = 0; info.maxLod = 1000.0f;
    info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT; info.unnormalizedCoordinates = VK_FALSE;
    memset( (char *)&border + offsetof(VkSamplerCustomBorderColorCreateInfoEXT, format) + 4, 0x77,
            sizeof(border) - offsetof(VkSamplerCustomBorderColorCreateInfoEXT, format) - 4 );
    key2 = key_of( NXP_REC_SAMPLER, &info, &enc_ctx );
    CHECK( key == key2 );
    /* a YCbCr conversion is not on the list: incomplete, with its sType */
    {
        VkSamplerYcbcrConversionInfo ycbcr = { VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO, NULL, H( VkSamplerYcbcrConversion, 9 ) };
        struct nxp_buf b = {0};
        struct nxp_encode_result result;
        reduction.pNext = &ycbcr;
        CHECK_EQ( nxp_encode_object( NXP_REC_SAMPLER, &info, &enc_ctx, &b, &result ), NXP_INCOMPLETE );
        CHECK_EQ( result.unknown_stype, VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO );
        CHECK_EQ( result.parent_stype, VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO );
        CHECK_EQ( b.size, 0 );
        reduction.pNext = NULL;
        nxp_buf_free( &b );
    }
    return key;
}

static uint64_t dxvk_set_layout( uint64_t sampler )
{
    VkSampler samplers[2] = { H( VkSampler, sampler ), H( VkSampler, sampler ) };
    VkSampler bogus[4] = { H( VkSampler, 0xdead ), H( VkSampler, 0xbeef ), 0, 0 };
    VkDescriptorSetLayoutBinding bindings[4] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, bogus },   /* ignored pointer */
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, VK_SHADER_STAGE_FRAGMENT_BIT, samplers },
        { 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 16, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
                                             VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT, 4, bindings };
    VkDescriptorSetLayoutCreateInfo *d;
    struct nxp_arena arena;
    struct nxp_buf b = {0};
    void *out;
    uint64_t key = object( NXP_REC_DSL, &info, NXP_OK, NULL );

    nxp_arena_init( &arena, 0 );
    CHECK_EQ( nxp_encode_object( NXP_REC_DSL, &info, &enc_ctx, &b, NULL ), NXP_OK );
    CHECK_EQ( nxp_decode_object( NXP_REC_DSL, b.data, b.size, &arena, &dec_ctx, &out ), NXP_OK );
    d = out;
    CHECK( d->flags == VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT && d->bindingCount == 4 );
    CHECK( !d->pBindings[0].pImmutableSamplers && d->pBindings[1].pImmutableSamplers[1] == H( VkSampler, sampler ) );
    /* a sampler not made while recording: not recordable */
    samplers[1] = H( VkSampler, 0x5555 );
    b.size = 0;
    CHECK_EQ( nxp_encode_object( NXP_REC_DSL, &info, &enc_ctx, &b, NULL ), NXP_UNKNOWN_HANDLE );
    /* a sampler record missing at the prebuild: refused */
    samplers[1] = H( VkSampler, sampler );
    b.size = 0;
    CHECK_EQ( nxp_encode_object( NXP_REC_DSL, &info, &enc_ctx, &b, NULL ), NXP_OK );
    known_count--;   /* forget the DSL itself, then the sampler */
    {
        unsigned i;
        for (i = 0; i < known_count; i++) if (known[i] == sampler) known[i] = 1;
        CHECK_EQ( nxp_decode_object( NXP_REC_DSL, b.data, b.size, &arena, &dec_ctx, &out ), NXP_MISSING_DEP );
        for (i = 0; i < known_count; i++) if (known[i] == 1) known[i] = sampler;
    }
    remember( key );
    nxp_arena_free( &arena );
    nxp_buf_free( &b );
    return key;
}

static uint64_t pipeline_layout( uint64_t set0, uint64_t set1, VkPipelineLayoutCreateFlags flags )
{
    VkDescriptorSetLayout sets[3] = { H( VkDescriptorSetLayout, set0 ), 0, H( VkDescriptorSetLayout, set1 ) };
    VkPushConstantRange push[2] = { { VK_SHADER_STAGE_ALL_GRAPHICS, 0, 64 }, { VK_SHADER_STAGE_COMPUTE_BIT, 64, 16 } };
    VkPipelineLayoutCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, flags, 3, sets, 2, push };
    return object( NXP_REC_PLAYOUT, &info, NXP_OK, NULL );
}

struct deps { unsigned n; uint32_t type[8]; uint64_t key[8]; };
static void dep( void *user, uint32_t type, uint64_t key )
{
    struct deps *g = user;
    CHECK( g->n < 8 );
    g->type[g->n] = type;
    g->key[g->n++] = key;
}

static VkPipelineShaderStageCreateInfo stage( VkShaderStageFlagBits bit, const void *next )
{
    VkPipelineShaderStageCreateInfo s = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, next, 0, bit, 0, "main", NULL };
    return s;
}

static void dxvk_pipelines( uint64_t layout )
{
    VkShaderModuleCreateInfo vs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(spirv_vs), spirv_vs };
    VkShaderModuleCreateInfo fs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(spirv_fs), spirv_fs };
    VkSpecializationMapEntry entries[2] = { { 0, 0, 4 }, { 1, 4, 8 } };
    uint32_t spec_data[3] = { 7, 0x11111111, 0x22222222 };
    VkSpecializationInfo spec = { 2, entries, sizeof(spec_data), spec_data };
    VkPipelineShaderStageCreateInfo stages[2] = { stage( VK_SHADER_STAGE_VERTEX_BIT, &vs_code ),
                                                  stage( VK_SHADER_STAGE_FRAGMENT_BIT, &fs_code ) };
    VkPipelineCreateFlags2CreateInfo flags2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, NULL, 0 };
    VkGraphicsPipelineLibraryCreateInfoEXT parts = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, &flags2, 0 };
    VkFormat formats[2] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT };
    VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, &parts, 0, 2, formats,
                                                VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT };
    VkVertexInputBindingDescription vb[2] = { { 0, 32, VK_VERTEX_INPUT_RATE_VERTEX }, { 1, 16, VK_VERTEX_INPUT_RATE_INSTANCE } };
    VkVertexInputAttributeDescription va[3] = { { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 }, { 1, 0, VK_FORMAT_R8G8B8A8_UNORM, 12 },
                                                { 2, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 } };
    VkVertexInputBindingDivisorDescription div = { 1, 4 };
    VkPipelineVertexInputDivisorStateCreateInfo divisor = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO, NULL, 1, &div };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, &divisor, 0, 2, vb, 3, va };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationDepthClipStateCreateInfoEXT clip = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT, NULL, 0, VK_TRUE };
    VkPipelineRasterizationStateStreamCreateInfoEXT stream = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT, &clip, 0, 0 };
    VkPipelineRasterizationLineStateCreateInfo line;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, &stream, 0, VK_FALSE, VK_FALSE,
                                                  VK_POLYGON_MODE_FILL, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE, VK_TRUE, 1.0f, 0.0f, 2.0f, 1.0f };
    VkSampleMask mask = 0xf;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_4_BIT,
                                                VK_FALSE, 0.0f, &mask, VK_TRUE, VK_FALSE };
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState att[2] = {
        { VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE,
          VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 0xf },
        { VK_FALSE, 0, 0, 0, 0, 0, 0, 0x7 } };
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE,
                                               VK_LOGIC_OP_COPY, 2, att, { 0.1f, 0.2f, 0.3f, 0.4f } };
    VkDynamicState dyn_states[6] = { VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
                                     VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                     VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 6, dyn_states };
    VkGraphicsPipelineCreateInfo info;
    struct nxp_record_info record;
    uint64_t lib_vi, lib_pre, lib_fs, lib_out, mono, mono2, lto;
    unsigned calls;

    DIRTY( line );
    line.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO; line.pNext = NULL;
    line.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM; line.stippledLineEnable = VK_FALSE;
    line.lineStippleFactor = 1; line.lineStipplePattern = 0xffff;
    clip.pNext = &line;
    DIRTY( ds );
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO; ds.pNext = NULL; ds.flags = 0;
    ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE; ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    ds.depthBoundsTestEnable = VK_FALSE; ds.stencilTestEnable = VK_TRUE;
    memset( &ds.front, 0, sizeof(ds.front) ); ds.front.compareMask = 0xff; ds.back = ds.front;
    ds.minDepthBounds = 0; ds.maxDepthBounds = 1;
    stages[1].pSpecializationInfo = &spec;

    /* GPL, as DxvkShaderPipelineLibrary and DxvkGraphicsPipeline make them:
     * vertex input, pre-rasterization (code inline), fragment shader, fragment output */
    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &parts;
    info.basePipelineIndex = -1;
    flags2.flags = VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pDynamicState = &dyn;
    lib_vi = object( NXP_REC_GFX, &info, NXP_OK, &record );
    CHECK( record.kind == NXP_PIPE_LIBRARY && record.library_parts == VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT && !record.stages );

    info.pVertexInputState = NULL;
    info.pInputAssemblyState = NULL;
    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;
    flags2.flags |= VK_PIPELINE_CREATE_2_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
    info.stageCount = 1;
    info.pStages = &stages[0];
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.layout = H( VkPipelineLayout, layout );
    calls = inline_calls;
    lib_pre = object( NXP_REC_GFX, &info, NXP_OK, &record );
    CHECK( inline_calls > calls );
    CHECK( record.kind == NXP_PIPE_LIBRARY && record.stages == VK_SHADER_STAGE_VERTEX_BIT && !record.identifier_stages );

    /* the same library tried by identifier first, with FAIL_ON: the flag is not recorded */
    {
        uint8_t id[32];
        VkPipelineShaderStageModuleIdentifierCreateInfoEXT ident = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT, NULL, 32, id };
        VkPipelineShaderStageCreateInfo by_id = stage( VK_SHADER_STAGE_VERTEX_BIT, &ident );
        uint64_t with_fail, plain;
        unsigned i;
        struct nxp_buf b = {0};
        struct nxp_encode_result result;

        for (i = 0; i < 32; i++) id[i] = i * 7;
        info.pStages = &by_id;
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, &result ), NXP_NO_CODE );
        CHECK_EQ( result.missing_type, NXP_REC_MODULE );
        CHECK_EQ( b.size, 0 );
        memcpy( ids[id_count].id, id, 32 );
        ids[id_count].size = 32;
        ids[id_count++].key = nxp_module_key( spirv_vs, sizeof(spirv_vs) );
        plain = object( NXP_REC_GFX, &info, NXP_OK, &record );
        CHECK( record.identifier_stages == VK_SHADER_STAGE_VERTEX_BIT );
        flags2.flags |= VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        info.flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT | VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
        with_fail = key_of( NXP_REC_GFX, &info, &enc_ctx );
        CHECK( with_fail == plain );
        flags2.flags &= ~VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        info.flags = 0;
        /* decoded for the probe, the identifier stays; for the build, code */
        {
            struct nxp_arena arena;
            void *out;
            const VkGraphicsPipelineCreateInfo *g;
            nxp_arena_init( &arena, 0 );
            b.size = 0;
            CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, NULL ), NXP_OK );
            CHECK_EQ( nxp_decode_object( NXP_REC_GFX, b.data, b.size, &arena, &dec_ids, &out ), NXP_OK );
            g = out;
            CHECK( ((const VkBaseInStructure *)g->pStages[0].pNext)->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT );
            CHECK_EQ( nxp_decode_object( NXP_REC_GFX, b.data, b.size, &arena, &dec_ctx, &out ), NXP_OK );
            g = out;
            CHECK( ((const VkShaderModuleCreateInfo *)g->pStages[0].pNext)->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO );
            CHECK( ((const VkShaderModuleCreateInfo *)g->pStages[0].pNext)->codeSize == sizeof(spirv_vs) );
            /* the flags2 structure is first in the chain and holds the flags */
            CHECK( ((const VkPipelineCreateFlags2CreateInfo *)g->pNext)->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO );
            CHECK( ((const VkPipelineCreateFlags2CreateInfo *)g->pNext)->flags & VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT );
            nxp_arena_free( &arena );
        }
        nxp_buf_free( &b );
        info.pStages = &stages[0];
    }

    info.stageCount = 1;
    info.pStages = &stages[1];
    info.pViewportState = NULL;
    info.pRasterizationState = NULL;
    info.pDepthStencilState = &ds;
    info.pMultisampleState = &ms;
    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    lib_fs = object( NXP_REC_GFX, &info, NXP_OK, &record );
    CHECK( record.stages == VK_SHADER_STAGE_FRAGMENT_BIT );

    info.stageCount = 0;
    info.pStages = NULL;
    info.pDepthStencilState = NULL;
    info.pColorBlendState = &cb;
    info.layout = 0;
    rendering.pNext = &parts;
    info.pNext = &rendering;
    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
    lib_out = object( NXP_REC_GFX, &info, NXP_OK, NULL );

    /* linked with LTO: recorded; fast-linked: skipped */
    {
        VkPipeline libs[4] = { H( VkPipeline, lib_vi ), H( VkPipeline, lib_pre ), H( VkPipeline, lib_fs ), H( VkPipeline, lib_out ) };
        VkPipelineLibraryCreateInfoKHR link = { VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, &flags2, 4, libs };
        struct nxp_buf b = {0};
        unsigned deps = 0;
        memset( &info, 0, sizeof(info) );
        info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        info.pNext = &link;
        info.layout = H( VkPipelineLayout, layout );
        flags2.pNext = NULL;
        flags2.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, NULL ), NXP_SKIP );
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_all, &b, NULL ), NXP_OK );
        CHECK_EQ( nxp_inspect( NXP_REC_GFX, b.data, b.size, &record, NULL, NULL ), NXP_OK );
        CHECK( record.kind == NXP_PIPE_LINKED_FAST );
        flags2.flags |= VK_PIPELINE_CREATE_2_LINK_TIME_OPTIMIZATION_BIT_EXT;
        lto = object( NXP_REC_GFX, &info, NXP_OK, &record );
        CHECK( record.kind == NXP_PIPE_LINKED_LTO );
        /* its dependencies, in the order the decoder asks: playout, then libraries */
        b.size = 0;
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, NULL ), NXP_OK );
        {
            struct deps got = {0};
            CHECK_EQ( nxp_inspect( NXP_REC_GFX, b.data, b.size, &record, dep, &got ), NXP_OK );
            CHECK_EQ( got.n, 5 );
            CHECK( got.type[0] == NXP_REC_PLAYOUT && got.key[0] == layout );
            CHECK( got.type[1] == NXP_REC_GFX && got.key[1] == lib_vi && got.key[4] == lib_out );
            deps = got.n;
        }
        CHECK( deps == 5 );
        /* a library not made while recording */
        libs[2] = H( VkPipeline, 0x4242 );
        b.size = 0;
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, NULL ), NXP_UNKNOWN_HANDLE );
        nxp_buf_free( &b );
        (void)lto;
    }

    /* monolithic, the stage chain with a creation feedback (dropped) */
    {
        VkPipelineCreationFeedback fb, fbs[2];
        VkPipelineCreationFeedbackCreateInfo feedback = { VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, NULL, &fb, 2, fbs };
        memset( &info, 0, sizeof(info) );
        info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        info.pNext = &rendering;
        rendering.pNext = NULL;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vi;
        info.pInputAssemblyState = &ia;
        info.pViewportState = &vp;
        info.pRasterizationState = &rs;
        info.pMultisampleState = &ms;
        info.pDepthStencilState = &ds;
        info.pColorBlendState = &cb;
        info.pDynamicState = &dyn;
        info.layout = H( VkPipelineLayout, layout );
        mono = object( NXP_REC_GFX, &info, NXP_OK, &record );
        CHECK( record.kind == NXP_PIPE_MONOLITHIC && record.stages == (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT) );
        rendering.pNext = &feedback;
        mono2 = key_of( NXP_REC_GFX, &info, &enc_ctx );
        CHECK( mono == mono2 );
        /* a change NVK keys on changes the key: the specialisation */
        spec_data[0] = 8;
        CHECK( key_of( NXP_REC_GFX, &info, &enc_ctx ) != mono );
        spec_data[0] = 7;
        /* and the entry point */
        stages[1].pName = "main2";
        CHECK( key_of( NXP_REC_GFX, &info, &enc_ctx ) != mono );
        stages[1].pName = "main";
        rendering.pNext = NULL;
    }

    /* a structure not on the list, deep in a state's chain */
    {
        VkPipelineRasterizationStateRasterizationOrderAMD order = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_RASTERIZATION_ORDER_AMD, NULL, 0 };
        struct nxp_buf b = {0};
        struct nxp_encode_result result;
        line.pNext = &order;
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, &result ), NXP_INCOMPLETE );
        CHECK_EQ( result.unknown_stype, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_RASTERIZATION_ORDER_AMD );
        CHECK_EQ( result.parent_stype, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO );
        CHECK_EQ( b.size, 0 );
        line.pNext = NULL;
        /* a render pass: not recorded yet */
        info.renderPass = H( VkRenderPass, 77 );
        CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &info, &enc_ctx, &b, &result ), NXP_UNSUPPORTED );
        CHECK_EQ( result.missing_type, NXP_REC_RPASS );
        info.renderPass = 0;
        /* a VkShaderModule made while recording counts as its code */
        nxp_buf_free( &b );
    }
    {
        uint64_t key = nxp_module_key( spirv_vs, sizeof(spirv_vs) );
        VkPipelineShaderStageCreateInfo by_module[2] = { stage( VK_SHADER_STAGE_VERTEX_BIT, NULL ), stages[1] };
        by_module[0].module = H( VkShaderModule, key );
        info.pStages = by_module;
        remember( key );
        CHECK( key_of( NXP_REC_GFX, &info, &enc_ctx ) == mono );
        info.pStages = stages;
    }
}

/* ---- What Vulkan lets be garbage ---------------------- */

/* A pointer no one may read: under ASan, or plainly, reading it crashes. */
#define GARBAGE( type ) ((type)(uintptr_t)0x1)

/* The garbage create-info encodes, round-trips (its decoded form holds NULL
 * where the garbage was) and has the clean one's key. */
static void same_as_clean( const char *what, const VkGraphicsPipelineCreateInfo *garbage,
                           const VkGraphicsPipelineCreateInfo *clean )
{
    uint64_t a = key_of( NXP_REC_GFX, garbage, &enc_ctx ), b = key_of( NXP_REC_GFX, clean, &enc_ctx );
    if (a != b)
    {
        fprintf( stderr, "garbage changes the key: %s\n", what );
        exit( 1 );
    }
    CHECK( object( NXP_REC_GFX, garbage, NXP_OK, NULL ) == a );
}

static void ignored_garbage( uint64_t layout )
{
    VkShaderModuleCreateInfo vs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(spirv_vs), spirv_vs };
    VkShaderModuleCreateInfo fs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(spirv_fs), spirv_fs };
    VkPipelineShaderStageCreateInfo stages[2] = { stage( VK_SHADER_STAGE_VERTEX_BIT, &vs_code ),
                                                  stage( VK_SHADER_STAGE_FRAGMENT_BIT, &fs_code ) };
    VkFormat formats[1] = { VK_FORMAT_B8G8R8A8_UNORM };
    VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, formats,
                                                VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineTessellationStateCreateInfo ts = { VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, NULL, 0, 3 };
    VkViewport viewport = { 0, 0, 1280, 720, 0, 1 };
    VkRect2D scissor = { { 0, 0 }, { 1280, 720 } };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &viewport, 1, &scissor };
    VkPipelineViewportStateCreateInfo vp_clean;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE,
                                                  VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE,
                                                  0.0f, 0.0f, 0.0f, 1.0f };
    VkSampleMask mask = 0x1;
    VkSampleLocationEXT locations[4] = { { 0.5f, 0.5f } };
    VkPipelineSampleLocationsStateCreateInfoEXT sample_locations;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT,
                                                VK_FALSE, 0.0f, &mask, VK_FALSE, VK_FALSE };
    VkPipelineMultisampleStateCreateInfo ms_clean;
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState att = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xf };
    VkBool32 enables[1] = { VK_TRUE };
    VkPipelineColorWriteCreateInfoEXT color_write = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_WRITE_CREATE_INFO_EXT, NULL, 1, enables };
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, &color_write, 0, VK_FALSE,
                                               VK_LOGIC_OP_COPY, 1, &att, { 0 } };
    VkPipelineColorBlendStateCreateInfo cb_clean;
    VkPipelineColorWriteCreateInfoEXT cw_clean;
    VkDynamicState dyn_states[4];
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 0, dyn_states };
    VkGraphicsPipelineLibraryCreateInfoEXT parts = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, &rendering, 0 };
    VkGraphicsPipelineCreateInfo full, garbage, clean;
    uint64_t key;

    memset( &ds, 0, sizeof(ds) );
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = VK_TRUE;
    memset( &sample_locations, 0, sizeof(sample_locations) );
    sample_locations.sType = VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT;
    sample_locations.sampleLocationsInfo.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;
    memset( &full, 0, sizeof(full) );
    full.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    full.pNext = &rendering;
    full.stageCount = 2;
    full.pStages = stages;
    full.pVertexInputState = &vi;
    full.pInputAssemblyState = &ia;
    full.pViewportState = &vp;
    full.pRasterizationState = &rs;
    full.pMultisampleState = &ms;
    full.pDepthStencilState = &ds;
    full.pColorBlendState = &cb;
    full.pDynamicState = &dyn;
    full.layout = H( VkPipelineLayout, layout );
    full.basePipelineIndex = -1;
    key = object( NXP_REC_GFX, &full, NXP_OK, NULL );
    /* what is used changes the key */
    viewport.width = 1920;
    CHECK( key_of( NXP_REC_GFX, &full, &enc_ctx ) != key );
    viewport.width = 1280;

    /* dynamic viewports and scissors: the arrays, with _WITH_COUNT the counts */
    dyn_states[0] = VK_DYNAMIC_STATE_VIEWPORT;
    dyn_states[1] = VK_DYNAMIC_STATE_SCISSOR;
    dyn.dynamicStateCount = 2;
    garbage = clean = full;
    vp_clean = vp;
    vp.pViewports = GARBAGE( const VkViewport * );
    vp.pScissors = GARBAGE( const VkRect2D * );
    vp_clean.pViewports = NULL;
    vp_clean.pScissors = NULL;
    clean.pViewportState = &vp_clean;
    same_as_clean( "dynamic viewport, scissor", &garbage, &clean );
    dyn_states[0] = VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT;
    dyn_states[1] = VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT;
    vp.viewportCount = vp.scissorCount = 0xa5a5a5a5;
    vp_clean.viewportCount = vp_clean.scissorCount = 0;
    same_as_clean( "dynamic viewport, scissor with count", &garbage, &clean );
    vp.viewportCount = vp.scissorCount = 1;
    vp.pViewports = &viewport;
    vp.pScissors = &scissor;
    dyn.dynamicStateCount = 0;

    /* rasterizer discard: viewport, multisample, depth-stencil, blend, formats */
    rs.rasterizerDiscardEnable = VK_TRUE;
    garbage = clean = full;
    garbage.pViewportState = GARBAGE( const VkPipelineViewportStateCreateInfo * );
    garbage.pMultisampleState = GARBAGE( const VkPipelineMultisampleStateCreateInfo * );
    garbage.pDepthStencilState = GARBAGE( const VkPipelineDepthStencilStateCreateInfo * );
    garbage.pColorBlendState = GARBAGE( const VkPipelineColorBlendStateCreateInfo * );
    clean.pViewportState = NULL;
    clean.pMultisampleState = NULL;
    clean.pDepthStencilState = NULL;
    clean.pColorBlendState = NULL;
    rendering.pColorAttachmentFormats = GARBAGE( const VkFormat * );
    same_as_clean( "rasterizer discard", &garbage, &clean );
    rendering.pColorAttachmentFormats = formats;
    /* discard made dynamic: all of it used again */
    dyn_states[0] = VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE;
    dyn.dynamicStateCount = 1;
    CHECK( key_of( NXP_REC_GFX, &full, &enc_ctx ) != key_of( NXP_REC_GFX, &clean, &enc_ctx ) );
    dyn.dynamicStateCount = 0;
    rs.rasterizerDiscardEnable = VK_FALSE;

    /* dynamic vertex input */
    dyn_states[0] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    dyn.dynamicStateCount = 1;
    garbage = clean = full;
    garbage.pVertexInputState = GARBAGE( const VkPipelineVertexInputStateCreateInfo * );
    clean.pVertexInputState = NULL;
    same_as_clean( "dynamic vertex input", &garbage, &clean );

    /* dynamic sample mask; sample locations off or dynamic */
    dyn_states[0] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
    dyn_states[1] = VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT;
    dyn.dynamicStateCount = 2;
    ms_clean = ms;
    ms.pNext = &sample_locations;
    ms.pSampleMask = GARBAGE( const VkSampleMask * );
    sample_locations.sampleLocationsEnable = VK_TRUE;
    sample_locations.sampleLocationsInfo.pNext = GARBAGE( const void * );
    sample_locations.sampleLocationsInfo.sampleLocationsPerPixel = VK_SAMPLE_COUNT_1_BIT;
    sample_locations.sampleLocationsInfo.sampleLocationGridSize.width = 7;
    sample_locations.sampleLocationsInfo.sampleLocationsCount = 0xa5a5;
    sample_locations.sampleLocationsInfo.pSampleLocations = GARBAGE( const VkSampleLocationEXT * );
    garbage = clean = full;
    {
        VkPipelineSampleLocationsStateCreateInfoEXT sl_clean = sample_locations;
        memset( &sl_clean.sampleLocationsInfo, 0, sizeof(sl_clean.sampleLocationsInfo) );
        sl_clean.sampleLocationsInfo.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;
        ms_clean.pNext = &sl_clean;
        ms_clean.pSampleMask = NULL;
        clean.pMultisampleState = &ms_clean;
        same_as_clean( "dynamic sample mask, sample locations", &garbage, &clean );
        /* locations not dynamic but off */
        dyn.dynamicStateCount = 1;
        sample_locations.sampleLocationsEnable = sl_clean.sampleLocationsEnable = VK_FALSE;
        same_as_clean( "sample locations off", &garbage, &clean );
        /* on: they are read */
        key = key_of( NXP_REC_GFX, &garbage, &enc_ctx );
        sample_locations.sampleLocationsEnable = VK_TRUE;
        sample_locations.sampleLocationsInfo.pNext = NULL;
        sample_locations.sampleLocationsInfo.sampleLocationsCount = 4;
        sample_locations.sampleLocationsInfo.pSampleLocations = locations;
        CHECK( key_of( NXP_REC_GFX, &garbage, &enc_ctx ) != key );
    }
    ms.pNext = NULL;
    ms.pSampleMask = &mask;

    /* blend enables, equations and write masks dynamic; colour write enables dynamic */
    dyn_states[0] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
    dyn_states[1] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
    dyn_states[2] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
    dyn_states[3] = VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT;
    dyn.dynamicStateCount = 4;
    cb_clean = cb;
    cw_clean = color_write;
    cb.attachmentCount = 0xa5a5a5a5;
    cb.pAttachments = GARBAGE( const VkPipelineColorBlendAttachmentState * );
    color_write.attachmentCount = 0xa5a5a5a5;
    color_write.pColorWriteEnables = GARBAGE( const VkBool32 * );
    cb_clean.attachmentCount = 0;
    cb_clean.pAttachments = NULL;
    cb_clean.pNext = &cw_clean;
    cw_clean.attachmentCount = 0;
    cw_clean.pColorWriteEnables = NULL;
    garbage = clean = full;
    clean.pColorBlendState = &cb_clean;
    same_as_clean( "dynamic blend attachments, colour write enables", &garbage, &clean );
    cb.attachmentCount = color_write.attachmentCount = 1;
    cb.pAttachments = &att;
    color_write.pColorWriteEnables = enables;
    dyn.dynamicStateCount = 0;

    /* tessellation state without tessellation shaders; blend state without
     * colour attachments */
    garbage = clean = full;
    garbage.pTessellationState = GARBAGE( const VkPipelineTessellationStateCreateInfo * );
    same_as_clean( "tessellation without its stages", &garbage, &clean );
    garbage.pTessellationState = &ts;
    same_as_clean( "valid tessellation without its stages", &garbage, &clean );
    rendering.colorAttachmentCount = 0;
    garbage.pColorBlendState = GARBAGE( const VkPipelineColorBlendStateCreateInfo * );
    clean.pColorBlendState = NULL;
    same_as_clean( "blend state without colour attachments", &garbage, &clean );
    rendering.colorAttachmentCount = 1;

    /* GPL libraries: the state of the parts each does not define */
    {
        static const struct { VkGraphicsPipelineLibraryFlagsEXT parts; const char *what; } libs[] = {
            { VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, "vertex input library" },
            { VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, "pre-rasterization library" },
            { VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, "fragment shader library" },
            { VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT, "fragment output library" },
            { 0, "library naming no part" },
        };
        unsigned i;

        for (i = 0; i < sizeof(libs) / sizeof(libs[0]); i++)
        {
            VkGraphicsPipelineLibraryFlagsEXT p = libs[i].parts;
            int shaders = !!(p & (VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT |
                                  VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT));
            VkPipelineRenderingCreateInfo rendering_clean = rendering;
            VkPipelineShaderStageCreateInfo *own = &stages[p == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT];

            parts.flags = p;
            parts.pNext = &rendering;
            memset( &garbage, 0, sizeof(garbage) );
            garbage.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            garbage.pNext = &parts;
            garbage.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
            garbage.basePipelineIndex = -1;
            garbage.stageCount = 7;
            garbage.pStages = GARBAGE( const VkPipelineShaderStageCreateInfo * );
            garbage.pVertexInputState = GARBAGE( const VkPipelineVertexInputStateCreateInfo * );
            garbage.pInputAssemblyState = GARBAGE( const VkPipelineInputAssemblyStateCreateInfo * );
            garbage.pTessellationState = GARBAGE( const VkPipelineTessellationStateCreateInfo * );
            garbage.pViewportState = GARBAGE( const VkPipelineViewportStateCreateInfo * );
            garbage.pRasterizationState = GARBAGE( const VkPipelineRasterizationStateCreateInfo * );
            garbage.pMultisampleState = GARBAGE( const VkPipelineMultisampleStateCreateInfo * );
            garbage.pDepthStencilState = GARBAGE( const VkPipelineDepthStencilStateCreateInfo * );
            garbage.pColorBlendState = GARBAGE( const VkPipelineColorBlendStateCreateInfo * );
            garbage.layout = H( VkPipelineLayout, 0x4242 );   /* no layout made: unknown */
            garbage.renderPass = H( VkRenderPass, 0x77 );
            garbage.subpass = 9;
            /* the parts it defines, valid */
            if (p & VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT)
            {
                garbage.pVertexInputState = &vi;
                garbage.pInputAssemblyState = &ia;
            }
            if (shaders)
            {
                garbage.stageCount = 1;
                garbage.pStages = own;
                garbage.layout = H( VkPipelineLayout, layout );
            }
            if (p & VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT)
            {
                garbage.pViewportState = &vp;
                garbage.pRasterizationState = &rs;
            }
            if (p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT)
            {
                garbage.pMultisampleState = &ms;
                garbage.pDepthStencilState = &ds;
            }
            if (p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT)
            {
                garbage.pMultisampleState = &ms;
                garbage.pColorBlendState = &cb;
            }
            if (p & (VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT |
                     VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT |
                     VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT))
            {
                garbage.renderPass = 0;
                garbage.subpass = 0;
            }
            if (!(p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT))
            {
                /* formats are the output's: garbage elsewhere */
                rendering.colorAttachmentCount = 0xa5;
                rendering.pColorAttachmentFormats = GARBAGE( const VkFormat * );
                rendering.depthAttachmentFormat = rendering.stencilAttachmentFormat = 0xa5a5;
                rendering_clean.colorAttachmentCount = 0;
                rendering_clean.pColorAttachmentFormats = NULL;
                rendering_clean.depthAttachmentFormat = rendering_clean.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
            }
            clean = garbage;
            if (!shaders)
            {
                clean.stageCount = 0;
                clean.pStages = NULL;
                clean.layout = 0;
            }
            if (!(p & VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT))
                clean.pVertexInputState = NULL, clean.pInputAssemblyState = NULL;
            if (!(p & VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT))
                clean.pViewportState = NULL, clean.pRasterizationState = NULL;
            clean.pTessellationState = NULL;
            if (!(p & (VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT)))
                clean.pMultisampleState = NULL;
            if (!(p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT)) clean.pDepthStencilState = NULL;
            if (!(p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT)) clean.pColorBlendState = NULL;
            clean.renderPass = 0;
            clean.subpass = 0;
            {
                VkGraphicsPipelineLibraryCreateInfoEXT parts_clean = parts;
                parts_clean.pNext = &rendering_clean;
                clean.pNext = &parts_clean;
                same_as_clean( libs[i].what, &garbage, &clean );
            }
            /* and the state of the parts it defines comes back */
            {
                struct nxp_buf b = {0};
                struct nxp_arena arena;
                const VkGraphicsPipelineCreateInfo *g;
                void *out;
                nxp_arena_init( &arena, 0 );
                CHECK_EQ( nxp_encode_object( NXP_REC_GFX, &garbage, &enc_ctx, &b, NULL ), NXP_OK );
                CHECK_EQ( nxp_decode_object( NXP_REC_GFX, b.data, b.size, &arena, &dec_ctx, &out ), NXP_OK );
                g = out;
                CHECK( !!g->stageCount == shaders && !!g->layout == shaders );
                CHECK( !!g->pVertexInputState == !!(p & VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT) );
                CHECK( !!g->pInputAssemblyState == !!(p & VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT) );
                CHECK( !!g->pViewportState == !!(p & VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT) );
                CHECK( !!g->pRasterizationState == !!(p & VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT) );
                CHECK( !!g->pDepthStencilState == !!(p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT) );
                CHECK( !!g->pColorBlendState == !!(p & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT) );
                CHECK( !!g->pMultisampleState == !!(p & (VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT |
                                                         VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT)) );
                CHECK( !g->pTessellationState );
                nxp_arena_free( &arena );
                nxp_buf_free( &b );
            }
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = formats;
            rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
            rendering.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
        }
    }
}

/* ---- VKD3D-Proton 3.2: mutable descriptors, subgroup sizes ------------- */

static void vkd3d( void )
{
    VkDescriptorType mutable_types[3] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                          VK_DESCRIPTOR_TYPE_STORAGE_IMAGE };
    VkMutableDescriptorTypeListEXT lists[2] = { { 3, mutable_types }, { 0, NULL } };
    VkMutableDescriptorTypeCreateInfoEXT mutable = { VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT, NULL, 2, lists };
    VkDescriptorBindingFlags bflags[2] = { VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                                           VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT };
    VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, &mutable, 2, bflags };
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, 1000000, VK_SHADER_STAGE_ALL, NULL },
        { 1, VK_DESCRIPTOR_TYPE_SAMPLER, 2048, VK_SHADER_STAGE_ALL, NULL } };
    VkDescriptorSetLayoutCreateInfo dsl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &binding_flags,
                                            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 2, bindings };
    VkShaderModuleCreateInfo cs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(spirv_cs), spirv_cs };
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, &cs_code, 32 };
    VkPipelineRobustnessCreateInfo robust = { VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO, NULL,
                                              VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2,
                                              VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT,
                                              VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED,
                                              VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_2 };
    VkComputePipelineCreateInfo cp;
    struct nxp_record_info record;
    struct nxp_arena arena;
    struct nxp_buf b = {0};
    uint64_t set, layout, key;
    void *out;

    set = object( NXP_REC_DSL, &dsl, NXP_OK, NULL );
    layout = pipeline_layout( set, set, 0 );
    nxp_arena_init( &arena, 0 );
    CHECK_EQ( nxp_encode_object( NXP_REC_DSL, &dsl, &enc_ctx, &b, NULL ), NXP_OK );
    CHECK_EQ( nxp_decode_object( NXP_REC_DSL, b.data, b.size, &arena, &dec_ctx, &out ), NXP_OK );
    {
        const VkDescriptorSetLayoutCreateInfo *d = out;
        const VkDescriptorSetLayoutBindingFlagsCreateInfo *f = d->pNext;
        const VkMutableDescriptorTypeCreateInfoEXT *m = f->pNext;
        CHECK( f->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO && f->pBindingFlags[1] == bflags[1] );
        CHECK( m->sType == VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT && m->mutableDescriptorTypeListCount == 2 );
        CHECK( m->pMutableDescriptorTypeLists[0].pDescriptorTypes[2] == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE );
        CHECK( !m->pMutableDescriptorTypeLists[1].descriptorTypeCount );
        CHECK( d->pBindings[0].descriptorCount == 1000000 );
    }

    memset( &cp, 0, sizeof(cp) );
    cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp.pNext = &robust;
    cp.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
    cp.stage = stage( VK_SHADER_STAGE_COMPUTE_BIT, &subgroup );
    cp.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
    cp.layout = H( VkPipelineLayout, layout );
    cp.basePipelineIndex = -1;
    key = object( NXP_REC_COMPUTE, &cp, NXP_OK, &record );
    CHECK( record.kind == NXP_PIPE_COMPUTE && record.stages == VK_SHADER_STAGE_COMPUTE_BIT );
    b.size = 0;
    CHECK_EQ( nxp_encode_object( NXP_REC_COMPUTE, &cp, &enc_ctx, &b, NULL ), NXP_OK );
    CHECK_EQ( nxp_decode_object( NXP_REC_COMPUTE, b.data, b.size, &arena, &dec_ctx, &out ), NXP_OK );
    {
        const VkComputePipelineCreateInfo *c = out;
        const VkShaderModuleCreateInfo *code = c->stage.pNext;
        const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *sg = code->pNext;
        CHECK( code->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO && !memcmp( code->pCode, spirv_cs, sizeof(spirv_cs) ) );
        CHECK( sg->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO && sg->requiredSubgroupSize == 32 );
        CHECK( ((const VkPipelineRobustnessCreateInfo *)c->pNext)->images == VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_2 );
        CHECK( c->flags == VK_PIPELINE_CREATE_DISPATCH_BASE_BIT && c->basePipelineIndex == -1 );
    }
    /* robustness changes NVK's key: so ours */
    robust.images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED;
    CHECK( key_of( NXP_REC_COMPUTE, &cp, &enc_ctx ) != key );
    nxp_arena_free( &arena );
    nxp_buf_free( &b );
}

/* ---- The file: scan up to the first broken record ---------------------- */

static int count_fn( void *user, const struct nxp_record_header *h, const void *payload, uint64_t offset )
{
    ++*(unsigned *)user;
    return 0;
}

static void test_scan( void )
{
    struct nxp_file_header header;
    unsigned char *file = malloc( 1 << 16 );
    size_t size = 0, ends[8];
    uint64_t tag = nxp_tag_hash( "3.1.1-autorun" ), sound;
    uint32_t records, seq;
    unsigned seen, i;

    nxp_file_header_init( &header, tag );
    memcpy( file, &header, sizeof(header) );
    size = sizeof(header);
    for (seq = 0; seq < 8; seq++)
    {
        struct nxp_record_header rec;
        unsigned char payload[100];
        uint32_t len = 10 + seq * 9;
        memset( payload, seq + 1, len );
        nxp_record_header_init( &rec, NXP_REC_GFX, nxp_key( NXP_REC_GFX, payload, len ), seq, payload, len );
        memcpy( file + size, &rec, sizeof(rec) );
        memcpy( file + size + sizeof(rec), payload, len );
        size += sizeof(rec) + len;
        ends[seq] = size;
    }
    seen = 0;
    CHECK_EQ( nxp_scan( file, size, tag, count_fn, &seen, &records ), size );
    CHECK( records == 8 && seen == 8 );
    CHECK_EQ( nxp_scan( file, size, tag + 1, NULL, NULL, &records ), 0 );          /* another tag */
    CHECK_EQ( nxp_scan( file, 20, tag, NULL, NULL, &records ), 0 );
    /* cut at every byte of the last three records: exactly the whole ones before */
    for (sound = ends[4]; sound < size; sound++)
    {
        uint64_t want = sound >= ends[6] ? ends[6] : sound >= ends[5] ? ends[5] : ends[4];
        CHECK_EQ( nxp_scan( file, sound, tag, NULL, NULL, &records ), want );
    }
    /* a bad crc in the middle: the records before it */
    file[ends[2] + NXP_RECORD_HEADER_SIZE + 3] ^= 0x40;
    CHECK_EQ( nxp_scan( file, size, tag, NULL, NULL, &records ), ends[2] );
    CHECK_EQ( records, 3 );
    file[ends[2] + NXP_RECORD_HEADER_SIZE + 3] ^= 0x40;
    /* a record out of sequence (one appended twice by two writers) */
    {
        struct nxp_record_header rec;
        memcpy( &rec, file + ends[3], sizeof(rec) );
        rec.seq = 3;
        rec.crc32c = nxp_record_crc( &rec, file + ends[3] + sizeof(rec) );
        memcpy( file + ends[3], &rec, sizeof(rec) );
        CHECK_EQ( nxp_scan( file, size, tag, NULL, NULL, &records ), ends[3] );
    }
    /* a header with a bad crc is not ours */
    file[9] ^= 1;
    CHECK_EQ( nxp_scan( file, size, tag, NULL, NULL, &records ), 0 );
    for (i = 0; i < 3000; i++)
    {
        size_t at = rnd() % size;
        unsigned char old = file[at];
        file[at] = rnd();
        CHECK( nxp_scan( file, size, tag, NULL, NULL, &records ) <= size );
        file[at] = old;
    }
    free( file );
}

int main( void )
{
    uint64_t sampler, set, layout;

    make_spirv( spirv_vs, 64, 1 );
    make_spirv( spirv_fs, 96, 2 );
    make_spirv( spirv_cs, 48, 3 );
    test_primitives();
    test_tag_instance_device();
    test_module_idmap();
    sampler = dxvk_sampler();
    set = dxvk_set_layout( sampler );
    layout = pipeline_layout( set, set, VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT );
    dxvk_pipelines( layout );
    ignored_garbage( layout );
    vkd3d();
    test_scan();
    printf( "pipeline codec: %u records, %u modules: ok\n", known_count, module_count );
    return 0;
}
