/* The recorder with the real codec (branches A and B): Vulkan
 * create-infos as DXVK sends them go through dlls/win32u/nx_pipeline_record.c
 * into a .nxpipe file, which is then read the way the prebuild will read it:
 * nxp_scan, and every object decoded knowing only the records before it --
 * so a record never refers to one after it -- and encoded again to the same
 * bytes and key. Run "one" records a game's first run; run "two" is the next
 * run, its pipelines named by module identifier only (VKD3D-Proton from its
 * own cache), found through the identifiers the file kept.
 * Built by tests/check_pipeline_store.py with ASan and UBSan. */
#ifndef WINE_UNIX_LIB
#define WINE_UNIX_LIB
#endif
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "windef.h"
#include "winbase.h"
#include "wine/vulkan.h"
#include "nx_pipeline.h"
#include "nx_pipeline_store.h"

#define CHECK( x ) do { if (!(x)) { fprintf( stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #x ); exit( 1 ); } } while (0)
#define CHECK_EQ( a, b ) do { long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { \
    fprintf( stderr, "%s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b ); exit( 1 ); } } while (0)
#define H( type, v ) ((type)(uintptr_t)(v))

char wine_nx_pipeline_tag[NXP_TAG_MAX], wine_nx_pipeline_game[NXP_GAME_MAX];
static char logged[16384];
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

void wine_nx_runtime_trace( const char *line )
{
    pthread_mutex_lock( &log_lock );
    if (strlen( logged ) + strlen( line ) + 2 < sizeof(logged))
    {
        strcat( logged, line );
        strcat( logged, "\n" );
    }
    pthread_mutex_unlock( &log_lock );
    printf( "log: %s\n", line );
}

static uint32_t spirv_vs[64], spirv_fs[96], spirv_cs[48];
static uint8_t id_vs[32], id_fs[32];

static void make_spirv( uint32_t *code, size_t words, uint32_t seed )
{
    size_t i;
    code[0] = 0x07230203;
    code[1] = 0x00010600;
    for (i = 2; i < words; i++) code[i] = ((uint32_t)(i % 6 + 2) << 16) | (uint32_t)((i / 6) % 40) | (seed << 24);
}

static VkPipelineShaderStageCreateInfo stage( VkShaderStageFlagBits bit, VkShaderModule module, const void *next )
{
    VkPipelineShaderStageCreateInfo s = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, next, 0, bit, module, "main", NULL };
    return s;
}

/* The objects both runs make: a sampler, a set layout with it immutable, a
 * pipeline layout. The second run's are duplicates: not written, but mapped. */
static void layouts( void )
{
    VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkSampler immutable = H( VkSampler, 0x20 );
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &immutable },
        { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, NULL } };
    VkDescriptorSetLayoutCreateInfo set = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, bindings };
    VkDescriptorSetLayout sets[1] = { H( VkDescriptorSetLayout, 0x30 ) };
    VkPushConstantRange push = { VK_SHADER_STAGE_ALL_GRAPHICS, 0, 64 };
    VkPipelineLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, sets, 1, &push };

    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.maxLod = 16.0f;
    nxp_rec_object( 1, NXP_REC_SAMPLER, 0x20, &sampler );
    nxp_rec_object( 1, NXP_REC_DSL, 0x30, &set );
    nxp_rec_object( 1, NXP_REC_PLAYOUT, 0x40, &layout );
}

/* A pre-rasterization library, as DXVK's DxvkShaderPipelineLibrary. */
static void pre_raster( uint64_t handle, const VkPipelineShaderStageCreateInfo *vs, VkPipelineLayout layout )
{
    VkPipelineCreateFlags2CreateInfo flags2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, NULL,
        VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_2_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT };
    VkGraphicsPipelineLibraryCreateInfoEXT parts = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, &flags2,
                                                     VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE,
        VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0.0f, 0.0f, 0.0f, 1.0f };
    VkDynamicState states[2] = { VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, states };
    VkGraphicsPipelineCreateInfo info;

    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &parts;
    info.stageCount = 1;
    info.pStages = vs;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pDynamicState = &dyn;
    info.layout = layout;
    info.basePipelineIndex = -1;
    nxp_rec_pipeline( 1, NXP_REC_GFX, handle, &info );
}

static int run_one( void )
{
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmc.exe", 3, "DXVK", 0x4000, VK_API_VERSION_1_3 };
    const char *instance_exts[] = { "VK_KHR_surface" };
    VkInstanceCreateInfo instance = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 1, instance_exts };
    VkPhysicalDeviceVulkan13Features v13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v13 };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &priority };
    const char *device_exts[] = { "VK_KHR_swapchain", "VK_EXT_graphics_pipeline_library" };
    VkDeviceCreateInfo device = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features, 0, 1, &queue, 0, NULL, 2, device_exts };
    VkShaderModuleCreateInfo cs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(spirv_cs), spirv_cs };
    VkPipelineShaderStageCreateInfo stages[2] = { stage( VK_SHADER_STAGE_VERTEX_BIT, H( VkShaderModule, 0x10 ), NULL ),
                                                  stage( VK_SHADER_STAGE_FRAGMENT_BIT, H( VkShaderModule, 0x11 ), NULL ) };
    VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &format,
                                                VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE,
        VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0.0f, 0.0f, 0.0f, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0,
                                                VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState att = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE,
                                               VK_LOGIC_OP_COPY, 1, &att };
    VkDynamicState states[2] = { VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, states };
    VkPipelineCreateFlags2CreateInfo flags2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, NULL,
                                                VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR };
    VkGraphicsPipelineLibraryCreateInfoEXT parts = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, &flags2,
                                                     VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT };
    VkPipeline libraries[2] = { H( VkPipeline, 0x51 ), H( VkPipeline, 0x52 ) };
    VkPipelineLibraryCreateInfoKHR link = { VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, NULL, 2, libraries };
    VkGraphicsPipelineCreateInfo info;
    VkComputePipelineCreateInfo compute = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    struct nxp_rec_stats stats;

    nxp_rec_instance( &instance, "dmc.exe", 3, "DXVK", 0x4000 );
    nxp_rec_device( 1, &device );
    nxp_rec_module( 1, 0x10, spirv_vs, sizeof(spirv_vs) );
    nxp_rec_module( 1, 0x11, spirv_fs, sizeof(spirv_fs) );
    /* vkGetShaderModuleIdentifierEXT, and its create-info form for code not yet a module */
    nxp_rec_identifier( 0x10, NULL, 0, id_vs, sizeof(id_vs) );
    nxp_rec_identifier( 0, spirv_fs, sizeof(spirv_fs), id_fs, sizeof(id_fs) );
    layouts();

    /* A whole pipeline, by its modules. */
    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pColorBlendState = &cb;
    info.pDynamicState = &dyn;
    info.layout = H( VkPipelineLayout, 0x40 );
    info.basePipelineIndex = -1;
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x50, &info );
    /* A layout the recorder never saw: not recorded. */
    info.layout = H( VkPipelineLayout, 0x99 );
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x58, &info );

    /* GPL: vertex input and pre-rasterization libraries, then linked fast
     * (not recorded) and with link-time optimization (recorded). */
    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &parts;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pDynamicState = &dyn;
    info.basePipelineIndex = -1;
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x51, &info );
    pre_raster( 0x52, &stages[0], H( VkPipelineLayout, 0x40 ) );
    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &link;
    info.layout = H( VkPipelineLayout, 0x40 );
    info.basePipelineIndex = -1;
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x53, &info );
    info.flags = VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT;
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x54, &info );

    /* Compute, its code inline in the stage. */
    compute.stage = stage( VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, &cs_code );
    compute.layout = H( VkPipelineLayout, 0x40 );
    compute.basePipelineIndex = -1;
    nxp_rec_pipeline( 1, NXP_REC_COMPUTE, 0x60, &compute );

    nxp_rec_destroy( NXP_REC_MODULE, 0x11 );
    nxp_rec_device_destroyed( 1 );
    nxp_rec_finish();
    nxp_rec_stats( &stats );
    CHECK_EQ( stats.pipelines, 5 );
    CHECK_EQ( stats.modules, 3 );
    CHECK_EQ( stats.fast_linked, 1 );
    CHECK_EQ( stats.unknown_handle, 1 );
    CHECK_EQ( stats.by_identifier, 0 );
    CHECK( !stats.incomplete && !stats.no_code && !stats.unsupported && !stats.failed );
    return 0;
}

static int run_two( void )
{
    VkPipelineShaderStageModuleIdentifierCreateInfoEXT vs_id = {
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT, NULL, sizeof(id_vs), id_vs };
    VkPipelineShaderStageModuleIdentifierCreateInfoEXT fs_id = {
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT, NULL, sizeof(id_fs), id_fs };
    VkPipelineShaderStageCreateInfo vs = stage( VK_SHADER_STAGE_VERTEX_BIT, VK_NULL_HANDLE, &vs_id );
    VkPipelineShaderStageCreateInfo fs = stage( VK_SHADER_STAGE_FRAGMENT_BIT, VK_NULL_HANDLE, &fs_id );
    VkPipelineCreateFlags2CreateInfo flags2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, NULL,
                                                VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR };
    VkGraphicsPipelineLibraryCreateInfoEXT parts = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, &flags2,
                                                     VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0,
                                                VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkGraphicsPipelineCreateInfo info;
    struct nxp_rec_stats stats;

    layouts();
    /* The same pre-rasterization library as run one's, by identifier now:
     * a record of its own. */
    pre_raster( 0x52, &vs, H( VkPipelineLayout, 0x40 ) );
    /* The fragment code: its identifier came from the create-info form. */
    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &parts;
    info.stageCount = 1;
    info.pStages = &fs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds;
    info.layout = H( VkPipelineLayout, 0x40 );
    info.basePipelineIndex = -1;
    nxp_rec_pipeline( 1, NXP_REC_GFX, 0x55, &info );
    nxp_rec_finish();
    nxp_rec_stats( &stats );
    CHECK_EQ( stats.pipelines, 2 );
    CHECK_EQ( stats.by_identifier, 2 );
    CHECK_EQ( stats.modules, 0 );
    CHECK( !stats.no_code && !stats.unknown_handle && !stats.failed );
    CHECK( strstr( logged, "+2 pipelines (2 by module identifier), +0 modules" ) );
    return 0;
}

/* ---- The file, read as the prebuild will -------------------------------- */

#define MAX_KEYS 64
static uint64_t known[MAX_KEYS];
static unsigned int known_count, by_type[NXP_REC_TYPE_COUNT], decode_failures;
static struct { uint64_t key; const uint32_t *code; size_t size; } modules[8];
static unsigned int module_count;
static struct nxp_arena arena;

static int is_known( uint64_t key )
{
    unsigned int i;
    for (i = 0; i < known_count; i++) if (known[i] == key) return 1;
    return 0;
}

static uint64_t handle_key( void *user, uint32_t type, uint64_t handle ) { return is_known( handle ) ? handle : 0; }
static uint64_t key_handle( void *user, uint32_t type, uint64_t key ) { return is_known( key ) ? key : 0; }

static int module_code( void *user, uint64_t key, const uint32_t **code, size_t *size )
{
    unsigned int i;
    for (i = 0; i < module_count; i++)
        if (modules[i].key == key) { *code = modules[i].code; *size = modules[i].size; return 1; }
    return 0;
}

static uint64_t identifier_key( void *user, const uint8_t *id, uint32_t size )
{
    if (size == sizeof(id_vs) && !memcmp( id, id_vs, size )) return nxp_module_key( spirv_vs, sizeof(spirv_vs) );
    if (size == sizeof(id_fs) && !memcmp( id, id_fs, size )) return nxp_module_key( spirv_fs, sizeof(spirv_fs) );
    return 0;
}

static int each_record( void *user, const struct nxp_record_header *header, const void *payload, uint64_t offset )
{
    static const struct nxp_decode_ctx dec = { NULL, NXP_DECODE_IDENTIFIERS, key_handle, module_code };
    static const struct nxp_encode_ctx enc = { NULL, 0, handle_key, identifier_key, NULL };
    struct nxp_buf again = {0};
    struct nxp_idmap map;
    void *info;

    CHECK( header->type < NXP_REC_TYPE_COUNT );
    by_type[header->type]++;
    switch (header->type)
    {
    case NXP_REC_TAG:
    {
        struct nxp_tag tag;
        CHECK_EQ( nxp_decode_tag( payload, header->size, &arena, &tag ), NXP_OK );
        CHECK( !strcmp( tag.graphics, "3.1.1-autorun" ) && !strcmp( tag.engine_name, "DXVK" ) );
        break;
    }
    case NXP_REC_INSTANCE:
        CHECK_EQ( nxp_decode_instance( payload, header->size, &arena, &info ), NXP_OK );
        break;
    case NXP_REC_DEVICE:
        CHECK_EQ( nxp_decode_device( payload, header->size, &arena, &info ), NXP_OK );
        break;
    case NXP_REC_MODULE:
        CHECK( module_count < 8 );
        CHECK_EQ( nxp_decode_module( payload, header->size, &arena, &modules[module_count].code,
                                     &modules[module_count].size ), NXP_OK );
        CHECK( header->key == nxp_module_key( modules[module_count].code, modules[module_count].size ) );
        modules[module_count++].key = header->key;
        break;
    case NXP_REC_IDMAP:
        CHECK_EQ( nxp_decode_idmap( payload, header->size, &map ), NXP_OK );
        CHECK( module_code( NULL, map.module_key, &(const uint32_t *){0}, &(size_t){0} ) );
        break;
    default:
        /* Everything it names is above it, and it encodes back the same. */
        if (nxp_decode_object( header->type, payload, header->size, &arena, &dec, &info ) != NXP_OK)
        {
            fprintf( stderr, "record at %llu (type %u) refers to what is not above it\n",
                     (unsigned long long)offset, header->type );
            decode_failures++;
            break;
        }
        CHECK_EQ( nxp_encode_object( header->type, info, &enc, &again, NULL ), NXP_OK );
        CHECK( again.size == header->size && !memcmp( again.data, payload, again.size ) );
        CHECK( nxp_key( header->type, payload, header->size ) == header->key );
        nxp_buf_free( &again );
    }
    CHECK( known_count < MAX_KEYS );
    known[known_count++] = header->key;
    return 0;
}

static int read_file( const char *path, unsigned int pipelines, unsigned int by_identifier )
{
    FILE *file = fopen( path, "rb" );
    static unsigned char data[1 << 20];
    size_t size;
    uint32_t records;

    CHECK( file );
    size = fread( data, 1, sizeof(data), file );
    fclose( file );
    nxp_arena_init( &arena, 0 );
    CHECK_EQ( nxp_scan( data, size, nxp_tag_hash( "3.1.1-autorun" ), each_record, NULL, &records ), size );
    CHECK_EQ( decode_failures, 0 );
    CHECK_EQ( by_type[NXP_REC_TAG], 1 );
    CHECK_EQ( by_type[NXP_REC_INSTANCE], 1 );
    CHECK_EQ( by_type[NXP_REC_DEVICE], 1 );
    CHECK_EQ( by_type[NXP_REC_MODULE], 3 );
    CHECK_EQ( by_type[NXP_REC_IDMAP], 2 );
    CHECK_EQ( by_type[NXP_REC_SAMPLER] + by_type[NXP_REC_DSL] + by_type[NXP_REC_PLAYOUT], 3 );
    CHECK_EQ( by_type[NXP_REC_GFX] + by_type[NXP_REC_COMPUTE], pipelines );
    (void)by_identifier;
    nxp_arena_free( &arena );
    return 0;
}

int main( int argc, char **argv )
{
    setvbuf( stdout, NULL, _IONBF, 0 );
    CHECK( argc == 3 );
    make_spirv( spirv_vs, 64, 1 );
    make_spirv( spirv_fs, 96, 2 );
    make_spirv( spirv_cs, 48, 3 );
    memset( id_vs, 0x5a, sizeof(id_vs) );
    memset( id_fs, 0xa5, sizeof(id_fs) );
    strcpy( wine_nx_pipeline_tag, "3.1.1-autorun" );
    strcpy( wine_nx_pipeline_game, "Game-0123456789abcdef" );
    CHECK( nxp_rec_active() );
    if (!strcmp( argv[1], "one" ) && !run_one() && !read_file( argv[2], 5, 0 )) return printf( "ok one\n" ) < 0;
    if (!strcmp( argv[1], "two" ) && !run_two() && !read_file( argv[2], 7, 2 )) return printf( "ok two\n" ) < 0;
    return 1;
}
