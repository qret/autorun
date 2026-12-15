/* Host test of the shader prebuild (horizon-wine/source/pipeline_prebuild.c)
 * with the real codec (dlls/win32u/nx_pipeline_codec.c) and lavapipe.
 *
 * Records are written as the recorder writes them (nxp_encode_*), and the
 * prebuild makes them again on lavapipe. Mesa's disk cache is played by a
 * layer over the create calls: a pipeline compiled once is in it (a file in
 * the Mesa folder, so it outlives the process, and *_idx.foz grows), with
 * FAIL_ON_PIPELINE_COMPILE_REQUIRED a miss is VK_PIPELINE_COMPILE_REQUIRED
 * -- what NVK answers. The platform is a fake one: the threads' cores and
 * priorities are noted, clocks, boost, focus and memory are the scenario's,
 * and time may run faster than the wall clock for the boost's 2 s.
 *
 * One scenario per process (argv[1]); a scenario of two runs that a crash
 * separates is two processes over the same folders (argv[2]). */
#include <vulkan/vulkan.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nx_pipeline.h"
#include "pipeline_prebuild.h"

#define CHECK( x ) do { if (!(x)) { fprintf( stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x ); \
                                    fflush( stdout ); _exit( 1 ); } } while (0)
#define CHECK_EQ( a, b ) do { long long a_ = (long long)(a), b_ = (long long)(b); if (a_ != b_) { \
        fprintf( stderr, "%s:%d: %s == %lld, wanted %lld\n", __FILE__, __LINE__, #a, a_, b_ ); \
        fflush( stdout ); _exit( 1 ); } } while (0)

static char work[512], records_dir[600], mesa_dir[600], game[NXP_GAME_MAX];
static const char *tag = "3.1.1-autorun";

/* ---- The log --------------------------------------------------------------- */

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static char log_text[1 << 17];
static size_t log_len;

void wine_nx_runtime_trace( const char *msg )
{
    pthread_mutex_lock( &log_lock );
    printf( "  | %s\n", msg );
    if (log_len + strlen( msg ) + 2 < sizeof(log_text))
        log_len += (size_t)sprintf( log_text + log_len, "%s\n", msg );
    pthread_mutex_unlock( &log_lock );
}

static const char *log_find( const char *needle )
{
    return strstr( log_text, needle );
}

static void log_clear( void )
{
    log_len = 0;
    log_text[0] = 0;
}

/* The runtime's counters (weak in the prebuild): Mesa's queue. */
unsigned int wine_nx_mesa_cache_puts, wine_nx_mesa_cache_done;
static unsigned fake_queued;
static int queue_full_seen;                  /* a worker found it past the limit */
static int crash_wait_armed;                 /* crash-wait: full for a worker that made a link */
static __thread unsigned links_made;
static unsigned long long first_queued_us;   /* the first look at the queue: a build began */
static unsigned long long real_us( void );
unsigned int wine_nx_mesa_cache_queued( void )
{
    unsigned long long zero = 0, now = real_us();
    unsigned queued = __atomic_load_n( &fake_queued, __ATOMIC_ACQUIRE );

    if (__atomic_load_n( &crash_wait_armed, __ATOMIC_ACQUIRE ) && links_made) queued = 1000;
    __atomic_compare_exchange_n( &first_queued_us, &zero, now, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE );
    if (queued > PREBUILD_QUEUE_JOBS) __atomic_store_n( &queue_full_seen, 1, __ATOMIC_RELEASE );
    return queued;
}

/* ---- Time ------------------------------------------------------------------ */

static unsigned time_scale = 1;
static unsigned long long real_start;

static unsigned long long real_us( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (unsigned long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static unsigned long long fake_now_us( void )
{
    return (real_us() - real_start) * time_scale + 1000000;
}

static void fake_sleep_ms( unsigned ms )
{
    struct timespec ts = { 0, (long)ms * 1000000 / time_scale };
    nanosleep( &ts, NULL );
}

/* ---- SPIR-V, by hand (no glslang here) ------------------------------------- */

/* model: 0 vertex, 4 fragment, 5 compute; variant goes in the generator word,
 * which makes another module of the same shader. */
static uint32_t *spirv( unsigned model, uint32_t variant, size_t *size )
{
    uint32_t head[] = { 0x07230203, 0x00010000, variant, 6, 0,
                        (2 << 16) | 17, 1,                          /* OpCapability Shader */
                        (3 << 16) | 14, 0, 1,                       /* OpMemoryModel Logical GLSL450 */
                        (5 << 16) | 15, model, 4, 0x6e69616d, 0 };  /* OpEntryPoint model %4 "main" */
    uint32_t local[] = { (6 << 16) | 16, 4, 17, 1, 1, 1 };          /* OpExecutionMode %4 LocalSize 1 1 1 */
    uint32_t origin[] = { (3 << 16) | 16, 4, 7 };                   /* OpExecutionMode %4 OriginUpperLeft */
    uint32_t body[] = { (2 << 16) | 19, 2,                          /* %2 = OpTypeVoid */
                        (3 << 16) | 33, 3, 2,                       /* %3 = OpTypeFunction %2 */
                        (5 << 16) | 54, 2, 4, 0, 3,                 /* %4 = OpFunction %2 None %3 */
                        (2 << 16) | 248, 5,                         /* OpLabel */
                        (1 << 16) | 253,                            /* OpReturn */
                        (1 << 16) | 56 };                           /* OpFunctionEnd */
    uint32_t *code = malloc( sizeof(head) + sizeof(local) + sizeof(body) );
    size_t n = 0;

    memcpy( code, head, sizeof(head) );
    n += sizeof(head) / 4;
    if (model == 5) { memcpy( code + n, local, sizeof(local) ); n += sizeof(local) / 4; }
    if (model == 4) { memcpy( code + n, origin, sizeof(origin) ); n += sizeof(origin) / 4; }
    memcpy( code + n, body, sizeof(body) );
    n += sizeof(body) / 4;
    *size = n * 4;
    return code;
}

/* ---- The record file, as the recorder writes it ---------------------------- */

struct writer
{
    FILE *file;
    uint32_t seq;
    struct { uint64_t handle, key; uint32_t type; } handles[256];
    unsigned nhandles;
    uint64_t modules[2048];
    unsigned nmodules;
    unsigned flags;
};

static void w_record( struct writer *w, uint32_t type, uint64_t key, const void *payload, uint32_t size )
{
    struct nxp_record_header header;

    nxp_record_header_init( &header, type, key, w->seq++, payload, size );
    CHECK( fwrite( &header, 1, NXP_RECORD_HEADER_SIZE, w->file ) == NXP_RECORD_HEADER_SIZE );
    CHECK( fwrite( payload, 1, size, w->file ) == size );
}

static uint64_t w_handle_key( void *user, uint32_t type, uint64_t handle )
{
    struct writer *w = user;
    unsigned i;

    for (i = 0; i < w->nhandles; i++)
        if (w->handles[i].handle == handle && w->handles[i].type == type) return w->handles[i].key;
    return 0;
}

static void w_inline_module( void *user, uint64_t key, const uint32_t *code, size_t size )
{
    struct writer *w = user;
    struct nxp_buf b = {0};
    unsigned i;

    for (i = 0; i < w->nmodules; i++) if (w->modules[i] == key) return;
    CHECK_EQ( nxp_encode_module( code, size, 1, &b ), NXP_OK );
    w_record( w, NXP_REC_MODULE, key, b.data, (uint32_t)b.size );
    nxp_buf_free( &b );
    CHECK( w->nmodules < 2048 );
    w->modules[w->nmodules++] = key;
}

static void w_name( struct writer *w, uint32_t type, uint64_t handle, uint64_t key )
{
    CHECK( w->nhandles < 256 );
    w->handles[w->nhandles].handle = handle;
    w->handles[w->nhandles].type = type;
    w->handles[w->nhandles++].key = key;
}

/* Module identifiers: the test's own, 16 bytes made from the code. */
static struct { uint8_t id[16]; uint64_t module_key, code_hash; } idents[8];
static unsigned nidents;

static uint64_t w_identifier_key( void *user, const uint8_t *identifier, uint32_t size )
{
    unsigned i;
    (void)user;
    for (i = 0; i < nidents; i++)
        if (size == 16 && !memcmp( idents[i].id, identifier, 16 )) return idents[i].module_key;
    return 0;
}

static uint64_t w_object( struct writer *w, uint32_t type, const void *info, uint64_t handle )
{
    struct nxp_encode_ctx ctx = { w, w->flags, w_handle_key, w_identifier_key, w_inline_module };
    struct nxp_encode_result result;
    struct nxp_buf b = {0};
    uint64_t key;

    CHECK_EQ( nxp_encode_object( type, info, &ctx, &b, &result ), NXP_OK );
    key = nxp_key( type, b.data, b.size );
    w_record( w, type, key, b.data, (uint32_t)b.size );
    nxp_buf_free( &b );
    if (handle) w_name( w, type, handle, key );
    return key;
}

static void w_instance( struct writer *w )
{
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "game.exe", 1, "DXVK", 0x4000, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    struct nxp_encode_result result;
    struct nxp_buf b = {0};

    CHECK_EQ( nxp_encode_instance( &ci, &b, &result ), NXP_OK );
    w_record( w, NXP_REC_INSTANCE, nxp_key( NXP_REC_INSTANCE, b.data, b.size ), b.data, (uint32_t)b.size );
    nxp_buf_free( &b );
}

/* The device as DXVK makes it on NVK: GPL, maintenance5, dynamic rendering;
 * mode 1: an extension lavapipe has not, so the device cannot be made;
 * mode 2: without maintenance5, as an older run made it. */
static void w_device( struct writer *w, int mode )
{
    const char *exts[] = { "VK_KHR_pipeline_library", "VK_EXT_graphics_pipeline_library", "VK_KHR_maintenance5",
                           "VK_NV_device_generated_commands" };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &priority };
    VkPhysicalDeviceMaintenance5FeaturesKHR m5 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, NULL, VK_TRUE };
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT, &m5, VK_TRUE };
    VkPhysicalDeviceVulkan13Features v13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &gpl };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v13 };
    VkDeviceCreateInfo ci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 1, &queue, 0, NULL, mode == 1 ? 4 : mode == 2 ? 2 : 3,
                              exts, NULL };
    struct nxp_encode_result result;
    struct nxp_buf b = {0};

    if (mode == 2) gpl.pNext = NULL;
    v13.dynamicRendering = VK_TRUE;
    v13.pipelineCreationCacheControl = VK_TRUE;
    CHECK_EQ( nxp_encode_device( &ci, &b, &result ), NXP_OK );
    w_record( w, NXP_REC_DEVICE, nxp_key( NXP_REC_DEVICE, b.data, b.size ), b.data, (uint32_t)b.size );
    nxp_buf_free( &b );
}

#define H_DSL     0x1100
#define H_LAYOUT  0x1200
#define H_SAMPLER 0x1300
#define H_GHOST   0x1300   /* a layout whose record is not in the file */
#define H_LIB     0x2000

/* samplers: that many immutable ones in a second binding, each its own
 * record, as VKD3D-Proton's static samplers. */
static void w_layouts( struct writer *w, unsigned samplers )
{
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL },
        { 1, VK_DESCRIPTOR_TYPE_SAMPLER, samplers, VK_SHADER_STAGE_ALL, NULL } };
    VkDescriptorSetLayoutCreateInfo dsl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0,
                                            samplers ? 2 : 1, bindings };
    VkDescriptorSetLayout set = (VkDescriptorSetLayout)(uintptr_t)H_DSL;
    VkPipelineLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &set, 0, NULL };
    VkSampler handles[64];
    unsigned i;

    CHECK( samplers <= 64 );
    for (i = 0; i < samplers; i++)
    {
        VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };

        sampler.maxLod = (float)(i + 1);
        handles[i] = (VkSampler)(uintptr_t)(H_SAMPLER + i);
        w_object( w, NXP_REC_SAMPLER, &sampler, H_SAMPLER + i );
    }
    bindings[1].pImmutableSamplers = handles;
    w_object( w, NXP_REC_DSL, &dsl, H_DSL );
    w_object( w, NXP_REC_PLAYOUT, &layout, H_LAYOUT );
}

/* A compute pipeline; flags2: its flags in VkPipelineCreateFlags2CreateInfo;
 * ident: its stage by module identifier, as DXVK tries first (the code's
 * record must be in the file before). */
static uint64_t w_compute_ex( struct writer *w, uint32_t variant, int flags2, uint64_t layout, int ident )
{
    size_t size;
    uint32_t *code = spirv( 5, variant, &size );
    VkShaderModuleCreateInfo module = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, size, code };
    VkPipelineShaderStageModuleIdentifierCreateInfoEXT by_id = {
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT, NULL, 16, NULL };
    VkPipelineCreateFlags2CreateInfoKHR f2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR, NULL, 0 };
    VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, flags2 ? &f2 : NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &module, 0, VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE,
          "main", NULL }, (VkPipelineLayout)(uintptr_t)layout, VK_NULL_HANDLE, -1 };
    uint64_t key;

    if (ident)
    {
        uint64_t hash = nxp_hash64( code, size, 0 );
        CHECK( nidents < 8 );
        memcpy( idents[nidents].id, &hash, 8 );
        memcpy( idents[nidents].id + 8, "identity", 8 );
        idents[nidents].module_key = nxp_module_key( code, size );
        idents[nidents].code_hash = hash;
        by_id.pIdentifier = idents[nidents++].id;
        info.stage.pNext = &by_id;
    }
    key = w_object( w, NXP_REC_COMPUTE, &info, 0 );
    free( code );
    return key;
}

static uint64_t w_compute( struct writer *w, uint32_t variant, int flags2, uint64_t layout )
{
    return w_compute_ex( w, variant, flags2, layout, 0 );
}

/* DXVK's way: four GPL libraries, an LTO link of them, and a fast link
 * (recorded only with NXP_ENCODE_ALL; it compiles nothing). Returns the LTO
 * pipeline's key; libs gets the libraries'. */
/* nested: the pre-rasterization and fragment shader libraries also put
 * together into a library of their own, which the link takes first (a
 * library of libraries). */
static uint64_t w_gpl_ex( struct writer *w, uint32_t variant, uint64_t libs[4], uint64_t *fast, int nested )
{
    size_t vs_size, fs_size;
    uint32_t *vs = spirv( 0, variant, &vs_size ), *fs = spirv( 4, variant, &fs_size );
    VkShaderModuleCreateInfo vs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, vs_size, vs };
    VkShaderModuleCreateInfo fs_code = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, fs_size, fs };
    VkPipelineShaderStageCreateInfo vs_stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &vs_code, 0,
                                                 VK_SHADER_STAGE_VERTEX_BIT, VK_NULL_HANDLE, "main", NULL };
    VkPipelineShaderStageCreateInfo fs_stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &fs_code, 0,
                                                 VK_SHADER_STAGE_FRAGMENT_BIT, VK_NULL_HANDLE, "main", NULL };
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkGraphicsPipelineLibraryCreateInfoEXT parts = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, NULL, 0 };
    VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, &parts, 0, 1, &format,
                                                VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0,
        VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0,
                                                VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState att = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0,
                                               VK_FALSE, VK_LOGIC_OP_COPY, 1, &att };
    VkDynamicState states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, states };
    VkPipeline handles[4];
    VkPipelineLibraryCreateInfoKHR link = { VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, &rendering, 4, handles };
    VkGraphicsPipelineCreateInfo info;
    uint64_t lto;
    unsigned i;

    for (i = 0; i < 4; i++) handles[i] = (VkPipeline)(uintptr_t)(H_LIB + variant * 8 + i);
    memset( &info, 0, sizeof(info) );
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
    info.basePipelineIndex = -1;

    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    libs[0] = w_object( w, NXP_REC_GFX, &info, (uint64_t)(uintptr_t)handles[0] );
    info.pVertexInputState = NULL;
    info.pInputAssemblyState = NULL;

    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;
    info.stageCount = 1;
    info.pStages = &vs_stage;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pDynamicState = &dyn;
    info.layout = (VkPipelineLayout)(uintptr_t)H_LAYOUT;
    libs[1] = w_object( w, NXP_REC_GFX, &info, (uint64_t)(uintptr_t)handles[1] );
    info.pViewportState = NULL;
    info.pRasterizationState = NULL;
    info.pDynamicState = NULL;

    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    info.pStages = &fs_stage;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds;
    libs[2] = w_object( w, NXP_REC_GFX, &info, (uint64_t)(uintptr_t)handles[2] );
    info.stageCount = 0;
    info.pStages = NULL;
    info.pDepthStencilState = NULL;
    info.layout = VK_NULL_HANDLE;

    parts.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
    info.pColorBlendState = &cb;
    libs[3] = w_object( w, NXP_REC_GFX, &info, (uint64_t)(uintptr_t)handles[3] );
    info.pColorBlendState = NULL;
    info.pMultisampleState = NULL;

    if (nested)
    {
        VkPipeline pair[2] = { handles[1], handles[2] };
        VkGraphicsPipelineLibraryCreateInfoEXT none = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                        NULL, 0 };
        VkPipelineLibraryCreateInfoKHR inner = { VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, &none, 2, pair };

        info.pNext = &inner;
        info.layout = (VkPipelineLayout)(uintptr_t)H_LAYOUT;
        w_object( w, NXP_REC_GFX, &info, H_LIB + variant * 8 + 4 );
        info.layout = VK_NULL_HANDLE;
        handles[1] = (VkPipeline)(uintptr_t)(H_LIB + variant * 8 + 4);
        handles[2] = handles[0];
        handles[0] = handles[1];
        handles[1] = handles[2];
        handles[2] = handles[3];
        link.libraryCount = 3;
    }

    /* the links: no parts of their own */
    rendering.pNext = NULL;
    info.pNext = &link;
    info.layout = (VkPipelineLayout)(uintptr_t)H_LAYOUT;
    info.flags = VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT;
    lto = w_object( w, NXP_REC_GFX, &info, 0 );
    if (fast)
    {
        info.flags = 0;
        w->flags = NXP_ENCODE_ALL;
        *fast = w_object( w, NXP_REC_GFX, &info, 0 );
        w->flags = 0;
    }
    free( vs );
    free( fs );
    return lto;
}

static uint64_t w_gpl( struct writer *w, uint32_t variant, uint64_t libs[4], uint64_t *fast )
{
    return w_gpl_ex( w, variant, libs, fast, 0 );
}

struct file_spec
{
    unsigned compute;        /* compute pipelines, variants 1.. */
    unsigned gpl;            /* GPL sets (4 libraries + LTO), variants 100.. */
    int fast;                /* a fast link after each set */
    int flags2;              /* compute variant 1 carries VkPipelineCreateFlags2CreateInfo */
    int incomplete;          /* a compute pipeline on a layout not recorded */
    unsigned bogus_device;   /* then a device that cannot be made here, and compute pipelines */
    int ident;               /* compute variant 1 again, by module identifier */
    int old_device_first;    /* a device as an older run made it before the one of now */
    int only_bogus;          /* the one device cannot be made here */
    unsigned base;           /* compute variants from base + 1: other pipelines, the same length */
    unsigned torn;           /* bytes of a torn record after the last one */
    unsigned samplers;       /* immutable samplers in the set layout */
    unsigned nested;         /* GPL sets with a library of libraries, variants 300.. */
    unsigned gpl_base;       /* the GPL sets' variants from 100 + it, the nested ones' from 300 + it */
};

/* compute_keys: the layer's keys of the compute pipelines (variant_key). */
static uint64_t compute_keys[1100], gpl_lto[64], gpl_libs[64][4];
static uint64_t variant_key( uint32_t variant );

static char *records_path( char *out, size_t size )
{
    char tag_file[NXP_TAG_MAX];

    nxp_tag_file( tag_file, tag );
    snprintf( out, size, "%s/%s/%s%s", records_dir, game, tag_file, NXP_FILE_SUFFIX );
    return out;
}

static void write_file( const struct file_spec *spec )
{
    struct writer w = {0};
    struct nxp_file_header header;
    char path[1024], dir[800];
    unsigned i;

    snprintf( dir, sizeof(dir), "%s/%s", records_dir, game );
    mkdir( records_dir, 0777 );
    mkdir( dir, 0777 );
    CHECK( (w.file = fopen( records_path( path, sizeof(path) ), "wb" )) );
    nxp_file_header_init( &header, nxp_tag_hash( tag ) );
    CHECK( fwrite( &header, 1, sizeof(header), w.file ) == sizeof(header) );
    w_instance( &w );
    if (spec->old_device_first) w_device( &w, 2 );
    w_device( &w, spec->only_bogus ? 1 : 0 );
    w_layouts( &w, spec->samplers );
    CHECK( spec->gpl <= 64 );
    for (i = 0; i < spec->gpl; i++) gpl_lto[i] = w_gpl( &w, 100 + spec->gpl_base + i, gpl_libs[i], NULL );
    for (i = 0; i < spec->nested; i++)
    {
        uint64_t libs[4];
        w_gpl_ex( &w, 300 + spec->gpl_base + i, libs, NULL, 1 );
    }
    for (i = 0; i < spec->compute; i++)
    {
        w_compute( &w, spec->base + 1 + i, spec->flags2 && !i, H_LAYOUT );
        compute_keys[i] = variant_key( spec->base + 1 + i );
    }
    if (spec->ident) w_compute_ex( &w, 1, 0, H_LAYOUT, 1 );
    if (spec->fast)
    {
        uint64_t libs[4], fast;
        w_gpl( &w, 200, libs, &fast );
    }
    if (spec->incomplete)
    {
        w_name( &w, NXP_REC_PLAYOUT, H_GHOST, 0x0badbadbadbadull );
        w_compute( &w, 900, 0, H_GHOST );
    }
    if (spec->bogus_device)
    {
        /* the store writes a record once: the layouts are not written again */
        w_device( &w, 1 );
        for (i = 0; i < spec->bogus_device; i++) w_compute( &w, 950 + i, 0, H_LAYOUT );
    }
    for (i = 0; i < spec->torn; i++) CHECK( fputc( 0x5a, w.file ) != EOF );
    CHECK( !fclose( w.file ) );
}

/* ---- Mesa's cache, played over lavapipe ------------------------------------- */

static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint64_t key; unsigned compiled, made, stored, busy; } cache[4096];
static unsigned ncache, compile_seq;
static int cache_loaded;
static struct { uint64_t pipeline, key; } live[4096];
static unsigned nlive, unknown_destroys;
static struct { uint64_t key; unsigned seq; int lto; } order[4096];
static unsigned norder;
static unsigned compile_jitter_us;
static unsigned instances_made, compile_delay_ms, ident_probes, device_extensions;
static PFN_vkCreateDevice real_create_device;

/* What the scenario does to the Nth compile (1-based); 0 = nothing. */
static unsigned crash_compile, hang_compile, oom_compile, fail_compile, hang_ms = 10000;
static int hang_started;
/* The first LTO link to compile waits until the other worker, past a link of
 * its own, waits on Mesa's queue, then crashes; what the driver is asked
 * for after that is counted. */
static int crash_wait_lto, crash_wait_taken;
static int crashed_now;
static unsigned after_crash_calls, after_crash_destroys;
static unsigned long long first_compile_us;

static PFN_vkGetInstanceProcAddr real_gipa;
static PFN_vkGetDeviceProcAddr real_gdpa;
static PFN_vkCreateGraphicsPipelines real_create_graphics;
static PFN_vkCreateComputePipelines real_create_compute;
static PFN_vkDestroyPipeline real_destroy_pipeline;
static PFN_vkCreateInstance real_create_instance;
static PFN_vkDestroyInstance real_destroy_instance;
static PFN_vkCreatePipelineLayout real_create_playout;
/* The driver crashes in vkCreateDevice, vkCreatePipelineLayout, vkDestroyInstance. */
static int crash_in_device, crash_in_layout, crash_in_destroy, boosted_at_destroy = -1;
/* close-slow: vkDestroyInstance writes Mesa's queue out for that long, a
 * shader every 50 ms (real time). */
static unsigned slow_destroy_ms;

static void cache_path( char *out, size_t size, const char *name )
{
    snprintf( out, size, "%s/%s", mesa_dir, name );
}

static int cache_find( uint64_t key )
{
    unsigned i;
    for (i = 0; i < ncache; i++) if (cache[i].key == key) return (int)i;
    return -1;
}

/* Under cache_lock. */
static unsigned cache_entry( uint64_t key )
{
    int at = cache_find( key );
    if (at >= 0) return (unsigned)at;
    CHECK( ncache < 4096 );
    cache[ncache].key = key;
    return ncache++;
}

static void cache_load( void )
{
    char path[800], line[64];
    FILE *file;

    cache_loaded = 1;
    cache_path( path, sizeof(path), "fake-cache.txt" );
    if (!(file = fopen( path, "r" ))) return;
    while (fgets( line, sizeof(line), file ))
    {
        unsigned long long key;
        if (sscanf( line, "%llx", &key ) == 1) cache[cache_entry( key )].stored = 1;
    }
    fclose( file );
}

/* A compile: into the list and Mesa's index grows, as foz does. */
static void cache_store( uint64_t key )
{
    char path[800], dir[800];
    FILE *file;

    cache_path( path, sizeof(path), "fake-cache.txt" );
    CHECK( (file = fopen( path, "a" )) );
    fprintf( file, "%016llx\n", (unsigned long long)key );
    fclose( file );
    cache_path( dir, sizeof(dir), "mesa_shader_cache_sf" );
    mkdir( dir, 0777 );
    cache_path( dir, sizeof(dir), "mesa_shader_cache_sf/lvp" );
    mkdir( dir, 0777 );
    cache_path( path, sizeof(path), "mesa_shader_cache_sf/lvp/foz_cache_idx.foz" );
    CHECK( (file = fopen( path, "a" )) );
    fwrite( "0123456789abcdef", 1, 16, file );
    fclose( file );
}

static uint64_t mix( uint64_t h, uint64_t v )
{
    return (h ^ v) * 0x100000001b3ull + 0x9e3779b97f4a7c15ull;
}

/* The layer's key of compute variant: what my_create_compute works out. */
static uint64_t variant_key( uint32_t variant )
{
    size_t size;
    uint32_t *code = spirv( 5, variant, &size );
    uint64_t key = mix( 0xc0, nxp_hash64( code, size, 0 ) );

    free( code );
    return key;
}

static uint64_t code_hash( const void *next )
{
    const VkBaseInStructure *s;
    for (s = next; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO)
        {
            const VkShaderModuleCreateInfo *m = (const void *)s;
            return nxp_hash64( m->pCode, m->codeSize, 0 );
        }
    return 0;
}

/* The flags the driver reads: VkPipelineCreateFlags2CreateInfo's when there
 * is one; FAIL_ON taken out of both for lavapipe, which has no cache. */
static uint64_t take_flags( VkPipelineCreateFlags *flags, const void *next )
{
    VkBaseOutStructure *s;
    uint64_t value = *flags;

    *flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    for (s = (void *)next; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR)
        {
            VkPipelineCreateFlags2CreateInfoKHR *f2 = (void *)s;
            value = f2->flags;
            f2->flags &= ~VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT_KHR;
        }
    return value;
}

static uint64_t live_key( VkPipeline pipeline )
{
    unsigned i;
    for (i = 0; i < nlive; i++) if (live[i].pipeline == (uint64_t)(uintptr_t)pipeline) return live[i].key;
    return 0;
}

static void crash_now( void )
{
    /* What the runtime's exception handler does on the faulting thread:
     * wine_nx_native_crash, then its parking loop (wine_nx_crash_park). */
    if (pipeline_prebuild_native_crash()) pipeline_prebuild_crash_park();
    fprintf( stderr, "crash outside a prebuild worker\n" );
    _exit( 3 );
}

/* Mesa's part: a hit is quick, a miss with FAIL_ON is COMPILE_REQUIRED, a miss
 * is compiled (lavapipe) and stored. */
static VkResult cache_call( uint64_t key, uint64_t flags, int lto, VkResult (*make)( void *arg ), void *arg,
                            VkPipeline *pipeline )
{
    unsigned at, seq = 0;
    int hit, injected = 0;
    VkResult vr;

    *pipeline = VK_NULL_HANDLE;
    if (__atomic_load_n( &crashed_now, __ATOMIC_ACQUIRE )) __atomic_add_fetch( &after_crash_calls, 1, __ATOMIC_RELAXED );
    pthread_mutex_lock( &cache_lock );
    if (!cache_loaded) cache_load();
    at = cache_entry( key );
    hit = cache[at].stored || cache[at].compiled;
    if (!hit && (flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT))
    {
        pthread_mutex_unlock( &cache_lock );
        return VK_PIPELINE_COMPILE_REQUIRED;
    }
    /* Another worker compiles the same key (the two sets' shared libraries):
     * Mesa's cache has it when that one is done. */
    while (!hit && cache[at].busy)
    {
        pthread_mutex_unlock( &cache_lock );
        usleep( 1000 );
        pthread_mutex_lock( &cache_lock );
        hit = cache[at].stored || cache[at].compiled;
    }
    if (!hit)
    {
        cache[at].busy = 1;
        seq = ++compile_seq;
        if (!first_compile_us) first_compile_us = real_us();
    }
    pthread_mutex_unlock( &cache_lock );

    if (seq)
    {
        if (crash_wait_lto && lto && !__atomic_exchange_n( &crash_wait_taken, 1, __ATOMIC_ACQ_REL ))
        {
            unsigned long long until = real_us() + 5000000;

            /* the other worker ends a link (its libraries kept), takes the
             * next one and waits on the queue, full for a worker that made a
             * link (wine_nx_mesa_cache_queued); then the crash */
            __atomic_store_n( &crash_wait_armed, 1, __ATOMIC_RELEASE );
            while (!__atomic_load_n( &queue_full_seen, __ATOMIC_ACQUIRE ) && real_us() < until) usleep( 1000 );
            usleep( 50000 );
            __atomic_store_n( &crashed_now, 1, __ATOMIC_RELEASE );
            crash_now();
        }
        if (seq == crash_compile) crash_now();
        if (seq == hang_compile)
        {
            __atomic_store_n( &hang_started, 1, __ATOMIC_RELEASE );
            unsigned long long until = real_us() + hang_ms * 1000ull;
            while (real_us() < until) usleep( 10000 );
        }
        if (seq == oom_compile) injected = VK_ERROR_OUT_OF_HOST_MEMORY;
        if (seq == fail_compile) injected = VK_ERROR_UNKNOWN;
        if (compile_delay_ms) usleep( compile_delay_ms * 1000 );
        if (compile_jitter_us) usleep( (seq * 2654435761u >> 8) % compile_jitter_us );   /* a cost of its own */
    }
    if (injected || (vr = make( arg )) != VK_SUCCESS)
    {
        if (seq)
        {
            pthread_mutex_lock( &cache_lock );
            cache[at].busy = 0;
            pthread_mutex_unlock( &cache_lock );
        }
        return injected ? (VkResult)injected : vr;
    }
    if (lto) links_made++;
    pthread_mutex_lock( &cache_lock );
    if (seq)
    {
        cache[at].busy = 0;
        cache[at].compiled++;
        cache_store( key );
        CHECK( norder < 4096 );
        order[norder].key = key;
        order[norder].lto = lto;
        order[norder++].seq = seq;
        __atomic_add_fetch( &wine_nx_mesa_cache_puts, 1, __ATOMIC_RELAXED );
        __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELAXED );
    }
    else cache[at].made++;
    pthread_mutex_unlock( &cache_lock );
    return VK_SUCCESS;
}

struct make_args
{
    VkDevice device;
    const void *info;
    VkPipeline *pipeline;
    int compute;
};

static VkResult make_real( void *arg )
{
    struct make_args *a = arg;
    if (a->compute) return real_create_compute( a->device, VK_NULL_HANDLE, 1, a->info, NULL, a->pipeline );
    return real_create_graphics( a->device, VK_NULL_HANDLE, 1, a->info, NULL, a->pipeline );
}

static void remember( VkPipeline pipeline, uint64_t key )
{
    pthread_mutex_lock( &cache_lock );
    CHECK( nlive < 4096 );
    live[nlive].pipeline = (uint64_t)(uintptr_t)pipeline;
    live[nlive++].key = key;
    pthread_mutex_unlock( &cache_lock );
}

static VkResult VKAPI_CALL my_create_compute( VkDevice device, VkPipelineCache cache_handle, uint32_t count,
                                              const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *a,
                                              VkPipeline *pipelines )
{
    VkComputePipelineCreateInfo *info = (VkComputePipelineCreateInfo *)infos;
    uint64_t flags = take_flags( &info->flags, info->pNext ), key = mix( 0xc0, code_hash( info->stage.pNext ) );
    struct make_args args = { device, info, pipelines, 1 };
    VkResult vr;

    (void)cache_handle; (void)a;
    CHECK_EQ( count, 1 );
    {
        const VkBaseInStructure *n;
        for (n = info->stage.pNext; n; n = n->pNext)
            if (n->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT)
            {
                const VkPipelineShaderStageModuleIdentifierCreateInfoEXT *id = (const void *)n;
                unsigned i;
                int at;

                /* By identifier: only with FAIL_ON (the prebuild never builds
                 * one), a hit when the same code was compiled. */
                CHECK( flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT );
                CHECK( id->identifierSize == 16 );
                for (i = 0; i < nidents && memcmp( idents[i].id, id->pIdentifier, 16 ); i++) ;
                CHECK( i < nidents );
                key = mix( 0xc0, idents[i].code_hash );
                pthread_mutex_lock( &cache_lock );
                if (!cache_loaded) cache_load();
                at = cache_find( key );
                vr = at >= 0 && (cache[at].stored || cache[at].compiled) ? VK_SUCCESS : VK_PIPELINE_COMPILE_REQUIRED;
                ident_probes++;
                pthread_mutex_unlock( &cache_lock );
                *pipelines = VK_NULL_HANDLE;
                return vr;
            }
    }
    CHECK( code_hash( info->stage.pNext ) );
    if ((vr = cache_call( key, flags, 0, make_real, &args, pipelines )) == VK_SUCCESS) remember( *pipelines, key );
    return vr;
}

static VkResult VKAPI_CALL my_create_graphics( VkDevice device, VkPipelineCache cache_handle, uint32_t count,
                                               const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *a,
                                               VkPipeline *pipelines )
{
    VkGraphicsPipelineCreateInfo *info = (VkGraphicsPipelineCreateInfo *)infos;
    uint64_t flags = take_flags( &info->flags, info->pNext ), key = 0x9f;
    struct make_args args = { device, info, pipelines, 0 };
    const VkBaseInStructure *s;
    VkResult vr;
    unsigned i;

    (void)cache_handle; (void)a;
    CHECK_EQ( count, 1 );
    for (i = 0; i < info->stageCount; i++) key = mix( key, code_hash( info->pStages[i].pNext ) );
    for (s = info->pNext; s; s = s->pNext)
    {
        if (s->sType == VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT)
            key = mix( key, ((const VkGraphicsPipelineLibraryCreateInfoEXT *)s)->flags );
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR)
        {
            const VkPipelineLibraryCreateInfoKHR *link = (const void *)s;
            for (i = 0; i < link->libraryCount; i++)
            {
                uint64_t lib = live_key( link->pLibraries[i] );
                CHECK( lib );   /* a library made by this device and alive */
                key = mix( key, lib );
            }
        }
    }
    key = mix( key, flags & (VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT | VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) );
    if ((vr = cache_call( key, flags, !!(flags & VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT), make_real, &args,
                          pipelines )) == VK_SUCCESS)
        remember( *pipelines, key );
    return vr;
}

static void VKAPI_CALL my_destroy_pipeline( VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *a )
{
    unsigned i;
    int known = 0;

    if (__atomic_load_n( &crashed_now, __ATOMIC_ACQUIRE )) __atomic_add_fetch( &after_crash_destroys, 1, __ATOMIC_RELAXED );
    pthread_mutex_lock( &cache_lock );
    for (i = 0; i < nlive; i++)
        if (live[i].pipeline == (uint64_t)(uintptr_t)pipeline)
        {
            live[i] = live[--nlive];
            known = 1;
            break;
        }
    if (!known && pipeline) unknown_destroys++;   /* not one the driver made: not handed on */
    pthread_mutex_unlock( &cache_lock );
    if (!known && pipeline) return;
    real_destroy_pipeline( device, pipeline, a );
}

static VkResult VKAPI_CALL my_create_playout( VkDevice device, const VkPipelineLayoutCreateInfo *info,
                                              const VkAllocationCallbacks *a, VkPipelineLayout *layout )
{
    if (crash_in_layout) crash_now();
    return real_create_playout( device, info, a, layout );
}

static PFN_vkVoidFunction VKAPI_CALL my_gdpa( VkDevice device, const char *name )
{
    PFN_vkVoidFunction fn = real_gdpa( device, name );

    if (!strcmp( name, "vkCreatePipelineLayout" ))
    {
        real_create_playout = (PFN_vkCreatePipelineLayout)fn;
        return (PFN_vkVoidFunction)my_create_playout;
    }
    if (!strcmp( name, "vkCreateComputePipelines" ))
    {
        real_create_compute = (PFN_vkCreateComputePipelines)fn;
        return (PFN_vkVoidFunction)my_create_compute;
    }
    if (!strcmp( name, "vkCreateGraphicsPipelines" ))
    {
        real_create_graphics = (PFN_vkCreateGraphicsPipelines)fn;
        return (PFN_vkVoidFunction)my_create_graphics;
    }
    if (!strcmp( name, "vkDestroyPipeline" ))
    {
        real_destroy_pipeline = (PFN_vkDestroyPipeline)fn;
        return (PFN_vkVoidFunction)my_destroy_pipeline;
    }
    return fn;
}

static VkResult VKAPI_CALL my_create_instance( const VkInstanceCreateInfo *info, const VkAllocationCallbacks *a,
                                               VkInstance *instance )
{
    __atomic_add_fetch( &instances_made, 1, __ATOMIC_RELAXED );
    return real_create_instance( info, a, instance );
}

static unsigned boosted;

static void VKAPI_CALL my_destroy_instance( VkInstance instance, const VkAllocationCallbacks *a )
{
    boosted_at_destroy = (int)boosted;
    if (crash_in_destroy) crash_now();
    if (slow_destroy_ms)
    {
        unsigned long long until = real_us() + slow_destroy_ms * 1000ull;

        while (real_us() < until)
        {
            usleep( 50000 );
            __atomic_add_fetch( &wine_nx_mesa_cache_done, 1, __ATOMIC_RELAXED );
        }
    }
    real_destroy_instance( instance, a );
}

static VkResult VKAPI_CALL my_create_device( VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
                                             const VkAllocationCallbacks *a, VkDevice *device )
{
    VkResult vr;

    if (crash_in_device) crash_now();
    vr = real_create_device( gpu, info, a, device );
    if (vr == VK_SUCCESS) device_extensions = info->enabledExtensionCount;
    return vr;
}

static void *my_gipa( void *instance, const char *name )
{
    if (!real_gipa) real_gipa = vkGetInstanceProcAddr;
    if (!strcmp( name, "vkCreateDevice" ))
    {
        real_create_device = (PFN_vkCreateDevice)real_gipa( instance, name );
        return (void *)my_create_device;
    }
    if (!strcmp( name, "vkCreateInstance" ))
    {
        real_create_instance = (PFN_vkCreateInstance)real_gipa( instance, name );
        return (void *)my_create_instance;
    }
    if (!strcmp( name, "vkDestroyInstance" ))
    {
        real_destroy_instance = (PFN_vkDestroyInstance)real_gipa( instance, name );
        return (void *)my_destroy_instance;
    }
    if (!strcmp( name, "vkGetDeviceProcAddr" ))
    {
        real_gdpa = (PFN_vkGetDeviceProcAddr)real_gipa( instance, name );
        return (void *)my_gdpa;
    }
    return (void *)real_gipa( instance, name );
}

static unsigned compiled( uint64_t key )
{
    int at = cache_find( key );
    return at < 0 ? 0 : cache[at].compiled;
}

/* ---- The platform ----------------------------------------------------------- */

static struct { unsigned core; int priority; size_t stack; } started[8];
static unsigned nstarted;
static unsigned cpu_mhz = 1020, boost_mhz = 1785;
static int refuse_boost, focus = 1, focus_lost_when_boosted;
static char boost_calls[64];
static long free_before = 3000, free_after = 3000, memory_calls;
static const struct prebuild_platform *host;

static void *fake_thread_start( unsigned core, int priority, size_t stack, void (*fn)( void * ), void *arg )
{
    CHECK( nstarted < 8 );
    started[nstarted].core = core;
    started[nstarted].priority = priority;
    started[nstarted++].stack = stack;
    return host->thread_start( core, priority, stack, fn, arg );
}

static int fake_read_clocks( unsigned mhz[3] )
{
    mhz[0] = boosted ? boost_mhz : cpu_mhz;
    mhz[1] = 768;
    mhz[2] = 1600;
    return 0;
}

static int fake_perf_config( unsigned *config )
{
    *config = boosted ? 0x92220009 : 0x92220007;
    return 0;
}

static unsigned long long boost_asked_us;   /* fake time of the first set_boost( 1 ) */

static int fake_set_boost( int on )
{
    size_t len = strlen( boost_calls );
    if (on && !boost_asked_us) boost_asked_us = fake_now_us();
    snprintf( boost_calls + len, sizeof(boost_calls) - len, "%s%d", len ? "," : "", on );
    if (on && refuse_boost) return -1;
    boosted = on;
    return 0;
}

static int fake_in_focus( void )
{
    if (focus_lost_when_boosted && boosted) focus = 0;
    return focus;
}

static const char *fake_model( void )
{
    return "Mariko(Iowa)";
}

static int fake_memory( long *free_mb, long *largest_mb )
{
    *free_mb = memory_calls++ ? free_after : free_before;
    *largest_mb = *free_mb / 2;
    return 0;
}

static void fake_crash( void )
{
    crash_now();
}

static struct prebuild_platform platform;

/* The journal onto the card: the header before the first pipeline, and a
 * journal kept at a restart closed when no worker is left. */
static unsigned journal_flushes, journal_kept_closes;
static unsigned long long journal_first_flush_us;
static uint64_t journal_first_flush_device = ~0ull;  /* the device's slot then: 0 = the header's flush */

static int fake_journal_flush( void *journal )
{
    unsigned long long zero = 0;

    __atomic_add_fetch( &journal_flushes, 1, __ATOMIC_RELAXED );
    if (__atomic_compare_exchange_n( &journal_first_flush_us, &zero, real_us(), 0, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE ))
        /* the words: magic, attempts, then a slot for each worker and the device's */
        CHECK( !host->journal_read( journal, (2 + PREBUILD_THREADS_MAX + 1) * 8, &journal_first_flush_device, 8 ) );
    return host->journal_flush( journal );
}

static void fake_journal_close( void *journal, int remove_it )
{
    if (!remove_it) __atomic_add_fetch( &journal_kept_closes, 1, __ATOMIC_RELAXED );
    host->journal_close( journal, remove_it );
}

/* ---- The screen -------------------------------------------------------------- */

static unsigned ui_calls, ui_last_done, ui_last_total, ui_cancel_at = ~0u, ui_writing_seen;
static int ui_cancel_hang, ui_cancel_on_hang;
static char ui_what[256];

static int fake_progress( void *user, unsigned done, unsigned total, unsigned eta_s, const char *what )
{
    (void)user; (void)eta_s;
    ui_calls++;
    ui_last_done = done;
    ui_last_total = total;
    /* The device's steps on the helper: counted, the build's text kept. */
    if (strstr( what, "writing the shaders to the card" ) || strstr( what, "opening the graphics device" ))
    {
        ui_writing_seen += !!strstr( what, "writing" );
        return 0;
    }
    snprintf( ui_what, sizeof(ui_what), "%s", what );
    if (ui_cancel_hang && strstr( what, "too long" )) return 1;
    if (ui_cancel_on_hang && __atomic_load_n( &hang_started, __ATOMIC_ACQUIRE )) return 1;
    return strstr( what, "uilding" ) && done >= ui_cancel_at;
}

static const struct nxp_prebuild_ui ui = { NULL, fake_progress };

/* ---- Scenarios ---------------------------------------------------------------- */

static struct pipeline_prebuild_options options;

static void setup( const char *dir )
{
    snprintf( work, sizeof(work), "%s", dir );
    snprintf( records_dir, sizeof(records_dir), "%s/pipelines", work );
    snprintf( mesa_dir, sizeof(mesa_dir), "%s/mesa", work );
    mkdir( mesa_dir, 0777 );
    nxp_game_dir( game, "sdmc:/Games/Test Game/game.exe" );
    host = pipeline_prebuild_default_platform();
    platform = *host;
    platform.thread_start = fake_thread_start;
    platform.now_us = fake_now_us;
    platform.journal_flush = fake_journal_flush;
    platform.journal_close = fake_journal_close;
    platform.sleep_ms = fake_sleep_ms;
    platform.read_clocks = fake_read_clocks;
    platform.perf_config = fake_perf_config;
    platform.set_boost = fake_set_boost;
    platform.in_focus = fake_in_focus;
    platform.model = fake_model;
    platform.memory = fake_memory;
    platform.crash = fake_crash;
    platform.get_instance_proc_addr = my_gipa;
    pipeline_prebuild_set_platform( &platform );
    options.enabled = 1;
    options.boost = 1;
    options.core3 = 1;
    options.records_dir = records_dir;
    options.mesa_dir = mesa_dir;
    real_start = real_us();
}

static int run( struct nxp_prebuild_result *result )
{
    int ret;

    pipeline_prebuild_configure( &options );
    nstarted = 0;
    ret = pipeline_prebuild_run( &ui, game, NULL, result );
    printf( "run: ret %d records %u warm %u built %u skipped %u/%u/%u failed %u cancelled %d boost %d mem %ld/%ld\n",
            ret, result->records, result->warm, result->built, result->skipped_blacklist, result->skipped_incomplete,
            result->skipped_device, result->failed, result->cancelled_at, result->boost, result->mem_before_mb,
            result->mem_after_mb );
    return ret;
}

static void mark_text( char *out, size_t size )
{
    char path[1024], tag_file[NXP_TAG_MAX];
    FILE *file;
    size_t n;

    nxp_tag_file( tag_file, tag );
    CHECK( pipeline_prebuild_mark_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    out[0] = 0;
    if (!(file = fopen( path, "r" ))) return;
    n = fread( out, 1, size - 1, file );
    out[n] = 0;
    fclose( file );
}

static char *mark_path_of( char *out, size_t size )
{
    char tag_file[NXP_TAG_MAX];

    nxp_tag_file( tag_file, tag );
    CHECK( pipeline_prebuild_mark_path( out, size, mesa_dir, game, tag_file ) );
    return out;
}

static unsigned long long mark_length( void )
{
    char mark[2048];
    const char *at;
    unsigned long long length = 0;

    mark_text( mark, sizeof(mark) );
    CHECK( (at = strstr( mark, "length " )) && sscanf( at, "length %llu", &length ) == 1 );
    return length;
}

static unsigned long long records_size( void )
{
    char path[1024];
    struct stat st;

    CHECK( !stat( records_path( path, sizeof(path) ), &st ) );
    return (unsigned long long)st.st_size;
}

static int journal_exists( void )
{
    char path[1024], tag_file[NXP_TAG_MAX];
    nxp_tag_file( tag_file, tag );
    CHECK( pipeline_prebuild_journal_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    return !access( path, F_OK );
}

static void rm_rf( const char *path )
{
    struct stat st;
    DIR *d;
    struct dirent *e;

    if (lstat( path, &st )) return;
    if (S_ISDIR( st.st_mode ) && (d = opendir( path )))
    {
        while ((e = readdir( d )))
        {
            char sub[1200];
            if (!strcmp( e->d_name, "." ) || !strcmp( e->d_name, ".." )) continue;
            snprintf( sub, sizeof(sub), "%s/%s", path, e->d_name );
            rm_rf( sub );
        }
        closedir( d );
        rmdir( path );
    }
    else unlink( path );
}

static const struct file_spec plain = { .compute = 12, .gpl = 1 };

/* Every cold pipeline built once, the libraries and compute before the LTO
 * link; again: two stats, no Vulkan. */
static void scenario_cold( void )
{
    struct nxp_prebuild_result r;
    char mark[2048], line[256];
    unsigned i, last_first = 0, lto_seq = ~0u;

    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 12 + 5 );
    CHECK_EQ( r.built, 12 + 5 );
    CHECK_EQ( r.warm, 0 );
    CHECK_EQ( r.failed, 0 );
    CHECK_EQ( r.cancelled_at, -1 );
    CHECK( journal_first_flush_us && journal_first_flush_us <= first_compile_us );
    CHECK_EQ( journal_first_flush_device, 0 );   /* the header's, before the device was made */
    CHECK( journal_flushes >= 2 );               /* and the device's slot */
    for (i = 0; i < 12; i++) CHECK_EQ( compiled( compute_keys[i] ), 1 );
    for (i = 0; i < norder; i++)
    {
        CHECK_EQ( compiled( order[i].key ), 1 );
        if (order[i].lto) lto_seq = order[i].seq;
        else if (order[i].seq > last_first) last_first = order[i].seq;
    }
    CHECK( lto_seq != ~0u && lto_seq > last_first );   /* the second pass after the first */
    CHECK_EQ( norder, 17 );
    /* the layout: 3 at 59 on 0-2 and core 3 at 63, 8 MB each; then the
     * device's steps, made and closed on a thread on core 0 at 59 */
    CHECK_EQ( nstarted, 6 );
    for (i = 0; i < 6; i++)
    {
        CHECK_EQ( started[i].core, i < 4 ? i : 0 );
        CHECK_EQ( started[i].priority, i == 3 ? 63 : 59 );
        CHECK_EQ( started[i].stack, 8u << 20 );
    }
    /* the screen: 17 cold, more than 8 */
    CHECK( ui_calls > 0 );
    CHECK_EQ( ui_last_total, 17 );
    CHECK( strstr( ui_what, "Graphics driver updated" ) );
    /* the lines */
    snprintf( line, sizeof(line), "[PREBUILD] %s tag 3.1.1-autorun: 17 records, warm 0 (probe ", game );
    CHECK( log_find( line ) );
    CHECK( log_find( "), built 17 in " ) );
    CHECK( log_find( "on 4 threads (boost FastLoad " ) );
    CHECK( log_find( "skipped 0 (blacklist 0, incomplete 0, device 0), failed 0, cancelled at -, memory before/after "
                     "3000/3000 MB" ) );
    CHECK( log_find( "[PREBUILD] cores model=Mariko(Iowa) perf=0x9222000" ) );
    CHECK( log_find( " threads=3+1 cores=0,1,2@59+3@63 built=17 nak=n/a0 " ) );
    CHECK( log_find( " disk_puts=17 written=17 queued_max=0 " ) );
    CHECK( !log_find( "(so far)" ) || time_scale > 1 );
    /* the new journal grew by the card's old bytes (the host's are "[BUILD] "):
     * written with zeros before it is read */
    CHECK( !log_find( "not one a prebuild wrote" ) );
    CHECK( !journal_exists() );
    mark_text( mark, sizeof(mark) );
    CHECK( !strncmp( mark, "nxpipe-prebuilt 2\nlength ", 25 ) );
    CHECK( !strstr( mark, "blacklist" ) );

    /* again: nothing to do, not even an instance */
    log_clear();
    instances_made = 0;
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( instances_made, 0 );
    CHECK_EQ( r.records, 0 );
    CHECK( !log_find( "[PREBUILD]" ) );

    /* Mesa's index gone (a new Mesa, a fresh switch/wine): all again */
    {
        char path[800];
        cache_path( path, sizeof(path), "mesa_shader_cache_sf" );
        rm_rf( path );
        cache_path( path, sizeof(path), "fake-cache.txt" );
        unlink( path );
        pthread_mutex_lock( &cache_lock );
        for (i = 0; i < ncache; i++) cache[i].compiled = cache[i].made = cache[i].stored = 0;
        norder = 0;
        pthread_mutex_unlock( &cache_lock );
    }
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
    CHECK_EQ( r.warm, 0 );
}

/* One worker builds in the order it is given: the LTO link after every
 * library and compute pipeline. */
static void scenario_passes( void )
{
    struct nxp_prebuild_result r;
    unsigned i;

    options.threads = 1;
    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
    CHECK_EQ( norder, 17 );
    for (i = 0; i + 1 < norder; i++) CHECK( !order[i].lto );
    CHECK( order[norder - 1].lto );
}

/* V6: 4 workers, 1000 records of random cost: each built
 * exactly once, the second pass begun after the end of the first. */
static void scenario_many( void )
{
    struct file_spec spec = { .compute = 1000, .gpl = 2 };
    struct nxp_prebuild_result r;
    unsigned i, last_first = 0, first_lto = ~0u, lto = 0;

    compile_jitter_us = 3000;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 1010 );
    /* the two sets' vertex input and fragment output libraries are the same
     * pipeline: Mesa compiles it once */
    CHECK_EQ( norder, 1008 );
    for (i = 0; i < 1000; i++) CHECK_EQ( compiled( compute_keys[i] ), 1 );
    for (i = 0; i < norder; i++)
    {
        CHECK_EQ( compiled( order[i].key ), 1 );
        if (order[i].lto)
        {
            lto++;
            if (order[i].seq < first_lto) first_lto = order[i].seq;
        }
        else if (order[i].seq > last_first) last_first = order[i].seq;
    }
    CHECK_EQ( lto, 2 );
    CHECK( first_lto > last_first );
    CHECK( log_find( " cpu_ms=" ) );
}

/* More GPL libraries than a worker keeps (64): the links past that still find
 * all theirs alive -- also the shared ones an earlier link made. */
static void scenario_libs( void )
{
    struct file_spec spec = { .gpl = 34 };
    struct nxp_prebuild_result r;
    unsigned i, lto = 0;

    options.threads = 1;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.skipped_incomplete, 0 );
    CHECK_EQ( r.failed, 0 );
    CHECK_EQ( r.built, 34 * 5 );
    for (i = 0; i < norder; i++) lto += order[i].lto;
    CHECK_EQ( lto, 34 );
}

/* The mark gone, Mesa's cache there: all warm, nothing built, no screen. */
static void scenario_warm( void )
{
    struct nxp_prebuild_result r;
    char path[1024], tag_file[NXP_TAG_MAX];

    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
    nxp_tag_file( tag_file, tag );
    CHECK( pipeline_prebuild_mark_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    CHECK( !unlink( path ) );
    ui_calls = 0;
    norder = 0;
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.warm, 17 );
    CHECK_EQ( r.built, 0 );
    CHECK_EQ( norder, 0 );
    CHECK_EQ( ui_calls, 0 );
    CHECK( log_find( ": 17 records, warm 17 (probe " ) );
    CHECK( !log_find( "[PREBUILD] cores" ) );
    CHECK( !journal_exists() );
}

/* New records past the mark: only those are probed and built. */
static void scenario_tail( void )
{
    struct file_spec more = plain;
    struct nxp_prebuild_result r;
    unsigned i;

    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    more.compute = 15;
    write_file( &more );
    norder = 0;
    pthread_mutex_lock( &cache_lock );
    for (i = 0; i < ncache; i++) cache[i].made = 0;
    pthread_mutex_unlock( &cache_lock );
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 20 );
    CHECK_EQ( r.built, 3 );
    CHECK_EQ( r.warm, 0 );
    CHECK_EQ( norder, 3 );
    for (i = 12; i < 15; i++) CHECK_EQ( compiled( compute_keys[i] ), 1 );
    /* the first ones were not even probed */
    for (i = 0; i < 12; i++) CHECK_EQ( cache[cache_find( compute_keys[i] )].made, 0 );
}

/* FAIL_ON in VkPipelineCreateFlags2CreateInfo too: the probe reads it there. */
static void scenario_flags2( void )
{
    struct file_spec spec = { .compute = 3, .flags2 = 1 };
    struct nxp_prebuild_result r;
    char path[1024], tag_file[NXP_TAG_MAX];

    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 3 );
    nxp_tag_file( tag_file, tag );
    CHECK( pipeline_prebuild_mark_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    CHECK( !unlink( path ) );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.warm, 3 );
    CHECK_EQ( compiled( compute_keys[0] ), 1 );
}

/* Records it cannot make: a layout not in the file, a device lavapipe cannot
 * make, a fast link (nothing to compile); a pipeline the driver refuses. */
static void scenario_skips( void )
{
    struct file_spec spec = { .compute = 4, .gpl = 1, .fast = 1, .incomplete = 1, .bogus_device = 2 };
    struct nxp_prebuild_result r;
    char mark[2048];

    fail_compile = 2;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 4 + 5 + 5 + 1 + 2 + 1 );   /* the fast set's libraries count, its link is skipped */
    CHECK_EQ( r.skipped_incomplete, 1 );
    CHECK_EQ( r.skipped_device, 0 );
    CHECK_EQ( r.failed, 1 );
    CHECK_EQ( r.built, 4 + 5 + 5 + 2 - 1 );
    /* the last device cannot be made here: the one before it */
    CHECK( log_find( "(1 of 2 back from the last) could not be made: vkCreateDevice" ) );
    CHECK( log_find( "this NVK lacks what the game enabled" ) );
    CHECK( log_find( ", an older one of 2 recorded" ) );
    CHECK_EQ( device_extensions, 3 );
    /* a refused one is not tried again: the mark reaches the end */
    mark_text( mark, sizeof(mark) );
    {
        char path[1024];
        struct stat st;
        unsigned long long length = 0;
        CHECK( sscanf( strstr( mark, "length " ), "length %llu", &length ) == 1 );
        CHECK( !stat( records_path( path, sizeof(path) ), &st ) );
        CHECK_EQ( length, st.st_size );
    }
}

/* Two devices: the last one recorded is the one built on; none that can be
 * made: everything skipped. */
static void scenario_devices( void )
{
    struct file_spec spec = { .compute = 3, .old_device_first = 1 };
    struct file_spec bogus = { .compute = 3, .only_bogus = 1 };
    struct nxp_prebuild_result r;

    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 3 );
    CHECK_EQ( device_extensions, 3 );
    CHECK( log_find( ", the last of 2 recorded" ) );
    rm_rf( mesa_dir );
    mkdir( mesa_dir, 0777 );
    pthread_mutex_lock( &cache_lock );
    ncache = 0;
    pthread_mutex_unlock( &cache_lock );
    log_clear();
    write_file( &bogus );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.skipped_device, 3 );
    CHECK_EQ( r.built, 0 );
    CHECK( log_find( "3 pipelines skipped: no recorded device could be made here" ) );
}

/* By module identifier (a record of its own beside the one with code): only
 * probed; cold, the one with code is built and Mesa has both. */
static void scenario_identifier( void )
{
    struct file_spec spec = { .compute = 3, .ident = 1 };
    struct nxp_prebuild_result r;
    char path[1024], tag_file[NXP_TAG_MAX];

    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 4 );
    CHECK_EQ( r.built, 3 );
    CHECK_EQ( ident_probes, 1 );
    CHECK( log_find( "by identifier 1 (built with their code)" ) );
    nxp_tag_file( tag_file, tag );
    CHECK( pipeline_prebuild_mark_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    CHECK( !unlink( path ) );
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.warm, 4 );
    CHECK_EQ( r.built, 0 );
    CHECK( log_find( "by identifier 0 " ) );
}

/* Out of memory: tried again next time, so the mark stops before it. */
static void scenario_oom( void )
{
    struct file_spec spec = { .compute = 12 };
    struct nxp_prebuild_result r;
    unsigned i;

    oom_compile = 1;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.failed, 1 );
    CHECK_EQ( r.built, 11 );
    oom_compile = 0;
    norder = 0;
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 1 );
    CHECK_EQ( r.failed, 0 );
    for (i = 0; i < 12; i++) CHECK_EQ( compiled( compute_keys[i] ), 1 );
}

/* B in the middle: what was built stays built; the mark covers only the run
 * of records each done, and the next prebuild builds the rest. */
static void scenario_cancel( void )
{
    struct file_spec spec = { .compute = 40 };
    struct nxp_prebuild_result r;
    unsigned i, first;

    options.threads = 1;
    compile_delay_ms = 20;
    ui_cancel_at = 6;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( r.cancelled_at >= 6 && r.cancelled_at < 40 );
    CHECK_EQ( (unsigned)r.cancelled_at, r.built );
    CHECK( log_find( "cancelled at " ) );
    CHECK( !journal_exists() );
    first = r.built;
    ui_cancel_at = ~0u;
    compile_delay_ms = 0;
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built + first, 40 );
    CHECK_EQ( r.warm, 0 );   /* the mark started after the built ones: one worker builds in order */
    for (i = 0; i < 40; i++) CHECK_EQ( compiled( compute_keys[i] ), 1 );
    CHECK( log_find( "threads=1 cores=0@59 " ) );
}

/* A driver crash in a worker, run 1: restart into the game, the key kept in
 * the journal; run 2 (after the restart): it is in the black list. */
static void scenario_crash( int second, int by_switch )
{
    struct nxp_prebuild_result r;
    char mark[2048];
    unsigned i;

    if (!second)
    {
        if (by_switch) options.crash_at = 5;
        else crash_compile = 5;
        options.threads = 2;
        compile_delay_ms = 5;
        write_file( &plain );
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        CHECK( pipeline_prebuild_threads_ended() );
        CHECK( journal_exists() );
        CHECK( log_find( "the graphics driver crashed in a worker" ) );
        CHECK( log_find( "every worker ended" ) );
        CHECK( log_find( "it goes to the black list" ) );
        CHECK_EQ( journal_kept_closes, 1 );
        if (by_switch) CHECK( log_find( "prebuild-crash-at=5: pipeline " ) );
        return;
    }
    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "1 pipeline(s) an earlier prebuild stopped at go to the black list" ) );
    CHECK_EQ( r.skipped_blacklist, 1 );
    CHECK_EQ( r.failed, 0 );
    CHECK( !journal_exists() );
    mark_text( mark, sizeof(mark) );
    CHECK( strstr( mark, "blacklist " ) );
    for (i = 0; i < 12; i++) CHECK( compiled( compute_keys[i] ) <= 1 );
    /* and the run after: two stats */
    log_clear();
    instances_made = 0;
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( instances_made, 0 );
}

/* A pipeline that never ends: the watch says so, B restarts into the game,
 * and the worker still in the driver keeps the process from the loader. */
static void scenario_hang( int second )
{
    struct file_spec spec = { .compute = 12 };
    struct nxp_prebuild_result r;

    if (!second)
    {
        hang_compile = 3;
        hang_ms = 8000;
        options.watchdog_ms = 400;
        ui_cancel_hang = 1;
        write_file( &spec );
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        CHECK( !pipeline_prebuild_threads_ended() );
        CHECK( journal_exists() );
        CHECK( log_find( "has taken 0 s on core " ) );
        CHECK( log_find( "the graphics driver hangs in a worker" ) );
        CHECK( log_find( "a worker is still in the driver: the process is closed" ) );
        CHECK( strstr( ui_what, "too long" ) );
        return;
    }
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.skipped_blacklist, 1 );
    CHECK_EQ( r.built + r.warm, 11 );
}

/* One pipeline past the watch that then ends: the screen and B are as
 * before it, B starts the game without a restart. */
static void scenario_slow( void )
{
    struct file_spec spec = { .compute = 40 };
    struct nxp_prebuild_result r;

    options.threads = 1;
    options.watchdog_ms = 300;
    compile_delay_ms = 20;
    hang_compile = 3;
    hang_ms = 800;
    ui_cancel_at = 10;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "has taken 0 s on core 0" ) );
    CHECK( r.cancelled_at >= 10 && r.cancelled_at < 40 );
    CHECK( !log_find( "hangs" ) );
    CHECK( !journal_exists() );
}

/* B, and the pipeline being made then hangs: the watch goes on after B and
 * restarts into the game; the screen says what it waits for. */
static void scenario_cancel_hang( int second )
{
    struct file_spec spec = { .compute = 12 };
    struct nxp_prebuild_result r;
    unsigned long long from;

    if (!second)
    {
        options.threads = 1;
        options.watchdog_ms = 400;
        hang_compile = 3;
        hang_ms = 20000;
        ui_cancel_on_hang = 1;
        write_file( &spec );
        from = real_us();
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        CHECK( real_us() - from < 12000000 );   /* the watch and 3 s for the workers, not the hang */
        CHECK( !pipeline_prebuild_threads_ended() );
        CHECK( journal_exists() );
        CHECK( log_find( "the graphics driver hangs in a worker" ) );
        CHECK( strstr( ui_what, "finishing the shader" ) );
        return;
    }
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.skipped_blacklist, 1 );
}

/* A crash in one worker while another is on a long pipeline (under the
 * watch) that outlasts the wait: only the crashed one's key is blamed. */
static void scenario_crash_innocent( int second )
{
    struct file_spec spec = { .compute = 12 };   /* no library: one key, one pipeline */
    struct nxp_prebuild_result r;

    if (!second)
    {
        options.threads = 2;
        hang_compile = 4;
        hang_ms = 5000;
        crash_compile = 5;
        write_file( &spec );
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        CHECK( !pipeline_prebuild_threads_ended() );
        CHECK( log_find( "it is not blamed" ) );
        return;
    }
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "1 pipeline(s) an earlier prebuild stopped at go to the black list" ) );
    CHECK_EQ( r.skipped_blacklist, 1 );
    CHECK_EQ( r.built + r.warm, 11 );
}

/* A crash while the other worker waits on Mesa's queue with the libraries of
 * its last link kept: it makes no pipeline after the wait and destroys none
 * of them -- nothing of Vulkan after a crash. Four GPL sets on two
 * workers: the first LTO link to compile waits until the other worker has
 * ended a link and waits on the queue for its next, then crashes. */
static void scenario_crash_wait( void )
{
    struct file_spec spec = { .gpl = 4 };
    struct nxp_prebuild_result r;

    options.threads = 2;
    crash_wait_lto = 1;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_RESTART );
    CHECK( pipeline_prebuild_threads_ended() );
    CHECK( log_find( "the graphics driver crashed in a worker" ) );
    CHECK( queue_full_seen );
    CHECK_EQ( after_crash_calls, 0 );
    CHECK_EQ( after_crash_destroys, 0 );
}

/* The driver crashes in vkCreateDevice: the launcher's thread goes on and
 * restarts into the game; the device is kept back for 3 starts, then tried
 * again -- and its pipelines built then. */
static void scenario_device_crash( int second )
{
    struct nxp_prebuild_result r;
    char mark[2048];
    unsigned i;

    if (!second)
    {
        crash_in_device = 1;
        write_file( &plain );
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        CHECK( pipeline_prebuild_threads_ended() );
        CHECK( journal_exists() );
        CHECK( log_find( "the graphics driver crashed while making the device; the device is kept back for 3 starts" ) );
        return;
    }
    write_file( &plain );
    for (i = 0; i < 3; i++)
    {
        log_clear();
        CHECK_EQ( run( &r ), PREBUILD_START );
        CHECK_EQ( r.skipped_device, 17 );
        CHECK_EQ( r.built, 0 );
        CHECK( log_find( "not made for " ) );
        CHECK( mark_length() < records_size() );
    }
    CHECK( log_find( "not made for 0 more start(s)" ) );
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "kept back after a crash, tried again" ) );
    CHECK_EQ( r.built, 17 );
    mark_text( mark, sizeof(mark) );
    CHECK( !strstr( mark, "device-block" ) );
}

/* The driver crashes making a pipeline layout: the layout goes to the black
 * list, not the device; what needs the layout is skipped. */
static void scenario_object_crash( int second )
{
    struct nxp_prebuild_result r;

    if (!second)
    {
        crash_in_layout = 1;
        write_file( &plain );
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        CHECK( pipeline_prebuild_threads_ended() );
        CHECK( log_find( "the graphics driver crashed while making the samplers and layouts; the one being made goes "
                         "to the black list" ) );
        return;
    }
    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "1 pipeline(s) an earlier prebuild stopped at go to the black list" ) );
    CHECK( !log_find( "kept back" ) );
    CHECK_EQ( r.skipped_device, 0 );
    CHECK_EQ( r.skipped_incomplete, 12 + 3 );   /* the compute ones, two libraries and the link on that layout */
    CHECK_EQ( r.built, 2 );
}

/* The driver crashes in vkDestroyInstance (Mesa's queue written out):
 * FastLoad was already back to Normal; restart into the game. */
static void scenario_close_crash( int second )
{
    struct file_spec spec = { .compute = 120 };
    struct nxp_prebuild_result r;

    if (!second)
    {
        time_scale = 25;
        compile_delay_ms = 10;
        options.threads = 2;
        crash_in_destroy = 1;
        write_file( &spec );
        CHECK_EQ( run( &r ), PREBUILD_RESTART );
        printf( "boost calls: %s, boosted at the close %d\n", boost_calls, boosted_at_destroy );
        CHECK( !strcmp( boost_calls, "1,0" ) );
        CHECK_EQ( boosted_at_destroy, 0 );
        CHECK( log_find( "the graphics driver crashed while closing the device" ) );
        return;
    }
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "not made for 2 more start(s)" ) );
}

/* The close writes Mesa's queue out for 30 s (time 25 times faster) with
 * the helper's limit at 10 s: a shader written now and then is no hang -- no
 * restart, the device not kept back, the screen says what goes on
 * (a review). */
static void scenario_close_slow( void )
{
    struct file_spec spec = { .compute = 120 };
    struct nxp_prebuild_result r;

    time_scale = 25;
    compile_delay_ms = 10;
    options.threads = 2;
    options.watchdog_ms = 1000;
    slow_destroy_ms = 1200;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 120 );
    CHECK( !log_find( "the driver may hang" ) );
    CHECK( !log_find( "kept back" ) );
    CHECK( ui_writing_seen >= 3 );
}

/* The journal's format (pipeline_prebuild.c, PB_JOURNAL_*): its name,
 * attempts, the workers' and the main thread's slots, the device. */
#define JOURNAL_MAGIC "NXPBJRN2"
#define JOURNAL_WORDS (2 + PREBUILD_THREADS_MAX + 1 + 1)

static void journal_write( const void *data, size_t size )
{
    char path[1024], tag_file[NXP_TAG_MAX], dir[800];
    FILE *file;

    nxp_tag_file( tag_file, tag );
    snprintf( dir, sizeof(dir), "%s/prebuilt", mesa_dir );
    mkdir( dir, 0777 );
    CHECK( pipeline_prebuild_journal_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    CHECK( (file = fopen( path, "wb" )) );
    CHECK_EQ( fwrite( data, 1, size, file ), size );
    fclose( file );
}

/* A mark ("nxpipe-prebuilt 1") over the whole file, with a key of it
 * in the black list. */
static void mark_v1_write( void )
{
    char path[1024], tag_file[NXP_TAG_MAX], dir[800];
    FILE *file;

    nxp_tag_file( tag_file, tag );
    snprintf( dir, sizeof(dir), "%s/prebuilt", mesa_dir );
    mkdir( dir, 0777 );
    CHECK( pipeline_prebuild_mark_path( path, sizeof(path), mesa_dir, game, tag_file ) );
    CHECK( (file = fopen( path, "w" )) );
    fprintf( file, "nxpipe-prebuilt 1\nlength %llu\nmesa-index 0\nbuilt 1\nblacklist %016llx\n",
             records_size(), (unsigned long long)compute_keys[0] );
    fclose( file );
}

/* Journals no prebuild wrote (seen on the console: a new file of the card's
 * old bytes): nothing of them goes to the black list or holds
 * the device back, the prebuild builds, the clean exit removes them. An earlier
 * mark is not read. */
static void scenario_foreign( void )
{
    static const char line[] = "[BUILD] nx-amd64-fex-2640 commit=5903a9fbb8 [BUILD] nx-amd64-fex-2640 ";
    struct nxp_prebuild_result r;
    uint64_t words[JOURNAL_WORDS];
    char mark[2048];

    /* The journal: 7 words of a log line */
    write_file( &plain );
    mark_v1_write();
    journal_write( line, 56 );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "the journal on the card is not one a prebuild wrote (" ) );
    CHECK( log_find( "nothing of it taken, written afresh" ) );
    CHECK( !log_find( "black list" ) );
    CHECK( !log_find( "kept back" ) );
    CHECK( !log_find( "did not finish" ) );
    CHECK_EQ( r.built, 17 );
    CHECK_EQ( r.skipped_blacklist, 0 );
    CHECK_EQ( r.skipped_device, 0 );
    CHECK_EQ( compiled( compute_keys[0] ), 1 );
    CHECK( !journal_exists() );
    mark_text( mark, sizeof(mark) );
    CHECK( !strncmp( mark, "nxpipe-prebuilt 2\n", 18 ) );
    CHECK( !strstr( mark, "blacklist" ) && !strstr( mark, "device-block" ) );

    /* the format's name, attempts no prebuild writes */
    log_clear();
    unlink( mark_path_of( mark, sizeof(mark) ) );
    memset( words, 0x5b, sizeof(words) );
    memcpy( &words[0], JOURNAL_MAGIC, 8 );
    words[1] = 87091576832ull;
    journal_write( words, sizeof(words) );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "the journal on the card is not one a prebuild wrote (" ) );
    CHECK( !log_find( "black list" ) );
    CHECK( !log_find( "did not finish" ) );
    CHECK_EQ( r.skipped_blacklist, 0 );
    CHECK( !journal_exists() );

    /* the clean exit: removed, nothing in the black list */
    log_clear();
    journal_write( line, 64 );
    pipeline_prebuild_note_start( game );
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( !journal_exists() );
    CHECK( log_find( "nothing of it taken, removed" ) );
    CHECK( !log_find( "went to the black list" ) );
    mark_text( mark, sizeof(mark) );
    CHECK( !strstr( mark, "blacklist" ) && !strstr( mark, "device-block" ) );
}

/* Three prebuilds that never ended: none until the game ends cleanly. */
static void scenario_attempts( void )
{
    struct nxp_prebuild_result r;
    uint64_t words[JOURNAL_WORDS] = { 0, 3 };

    write_file( &plain );
    memcpy( &words[0], JOURNAL_MAGIC, 8 );
    journal_write( words, sizeof(words) );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( instances_made, 0 );
    CHECK( log_find( "3 earlier prebuilds did not finish; none until the game ends cleanly" ) );
    CHECK( !log_find( "not one a prebuild wrote" ) );
    /* the game ends cleanly: the journal goes, and prebuilds again; the file
     * is not marked built -- no prebuild built it, and the game made only
     * what it made */
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( !journal_exists() );
    CHECK( log_find( "the mark stays at 0 of " ) );
    CHECK( log_find( "nothing of it was marked built when the game started" ) );
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
}

/* The game's clean exit moves a mark that covered the whole file at the
 * start over what the game wrote since; with no start seen it stays. */
static void scenario_clean( void )
{
    struct file_spec more = plain;
    struct nxp_prebuild_result r;

    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
    more.compute = 15;   /* the game made 3 more */
    write_file( &more );
    log_clear();
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "the game ended cleanly and Mesa wrote its queue out" ) );
    CHECK_EQ( mark_length(), records_size() );
    log_clear();
    instances_made = 0;
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( instances_made, 0 );
    CHECK( !log_find( "[PREBUILD]" ) );
    more.compute = 18;
    write_file( &more );
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK_EQ( mark_length(), records_size() );
    /* started without the launcher (a restart into the game): it stays */
    more.compute = 20;
    write_file( &more );
    log_clear();
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "Autorun did not see the record file when the game started" ) );
    CHECK( mark_length() < records_size() );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built + r.warm, 2 );
}

/* Started without the launcher (HOME's restart, run-next.txt, the prebuild
 * off): the runtime notes the start as it sets the recorder's tag, and what
 * the game recorded is marked at its clean exit; a start the
 * launcher noted keeps its own, which knows the torn tail. */
static void scenario_clean_unseen( void )
{
    struct file_spec spec = plain, more = plain;
    struct nxp_prebuild_result r;

    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK_EQ( mark_length(), records_size() );
    /* the next start, without the launcher */
    pipeline_prebuild_note_start_once( game );
    more.compute = 15;
    write_file( &more );
    log_clear();
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "the game ended cleanly and Mesa wrote its queue out" ) );
    CHECK_EQ( mark_length(), records_size() );
    /* with the launcher, a torn tail: its start stays */
    spec.compute = 15;
    spec.torn = 10;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( mark_length() + 10, records_size() );
    pipeline_prebuild_note_start_once( game );
    more.compute = 18;
    write_file( &more );
    log_clear();
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "the game ended cleanly and Mesa wrote its queue out" ) );
    CHECK_EQ( mark_length(), records_size() );
}

/* Nothing recorded when the game started: all it records is built. */
static void scenario_clean_first( void )
{
    struct nxp_prebuild_result r;

    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 0 );
    write_file( &plain );
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "the game ended cleanly and Mesa wrote its queue out" ) );
    log_clear();
    instances_made = 0;
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( instances_made, 0 );
}

/* B, then the game ends cleanly: the rest is still built by the next prebuild. */
static void scenario_clean_b( void )
{
    struct file_spec spec = { .compute = 40 };
    struct nxp_prebuild_result r;
    unsigned first;

    options.threads = 1;
    compile_delay_ms = 20;
    ui_cancel_at = 6;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( r.cancelled_at >= 6 && r.cancelled_at < 40 );
    first = r.built;
    ui_cancel_at = ~0u;
    compile_delay_ms = 0;
    log_clear();
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "the prebuild had not built all of it when the game started" ) );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built + first, 40 );
}

/* The store made the file anew -- the same length, other pipelines: the mark
 * knows it is not its file, at the clean exit and at the next prebuild. */
static void scenario_restarted( void )
{
    struct file_spec other = plain;
    struct nxp_prebuild_result r;
    unsigned long long size;

    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
    size = records_size();
    other.base = 500;
    write_file( &other );
    /* the modules compress to other sizes: a torn tail makes it the same length */
    CHECK( records_size() <= size );
    other.torn = (unsigned)(size - records_size());
    write_file( &other );
    CHECK_EQ( records_size(), size );
    log_clear();
    pipeline_prebuild_mark_clean_exit( game, tag );
    CHECK( log_find( "the record file is not the one the mark was made on" ) );
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK( log_find( "is not the one the mark was made on (made anew or replaced): all of it is probed" ) );
    CHECK_EQ( r.built, 12 );
    CHECK_EQ( r.warm, 5 );
}

/* A torn record at the end: the mark stops at the sound end, where the store
 * writes the next records -- they are built, the first ones not probed. */
static void scenario_torn( void )
{
    struct file_spec spec = plain, more = plain;
    struct nxp_prebuild_result r;
    unsigned i;

    spec.torn = 10;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
    CHECK_EQ( mark_length() + 10, records_size() );
    more.compute = 15;
    write_file( &more );
    pthread_mutex_lock( &cache_lock );
    for (i = 0; i < ncache; i++) cache[i].made = 0;
    pthread_mutex_unlock( &cache_lock );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 20 );
    CHECK_EQ( r.built, 3 );
    for (i = 0; i < 12; i++) CHECK_EQ( cache[cache_find( compute_keys[i] )].made, 0 );
}

/* Nothing recorded, the switch off, no Mesa folder: nothing at all. */
static void scenario_nothing( void )
{
    struct nxp_prebuild_result r;

    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 0 );
    write_file( &plain );
    options.enabled = 0;
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 0 );
    options.enabled = 1;
    options.mesa_dir = NULL;
    unsetenv( "MESA_SHADER_CACHE_DIR" );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.records, 0 );
    CHECK_EQ( instances_made, 0 );
    CHECK( !log_find( "[PREBUILD]" ) );
}

/* Mesa's queue too long: the workers wait for it before they build. */
static void *drain_later( void *arg )
{
    (void)arg;
    while (!__atomic_load_n( &first_queued_us, __ATOMIC_ACQUIRE )) usleep( 1000 );
    usleep( 300000 );
    __atomic_store_n( &fake_queued, 100, __ATOMIC_RELEASE );
    return NULL;
}

static void scenario_backpressure( void )
{
    struct nxp_prebuild_result r;
    unsigned long long from;
    unsigned wait_ms = 0;
    pthread_t thread;
    const char *at;

    write_file( &plain );
    fake_queued = 1000;
    from = real_us();
    pthread_create( &thread, NULL, drain_later, NULL );
    CHECK_EQ( run( &r ), PREBUILD_START );
    pthread_join( thread, NULL );
    CHECK_EQ( r.built, 17 );
    CHECK( first_queued_us >= from );
    CHECK( first_compile_us >= first_queued_us + 280000 );
    CHECK( log_find( " queued_max=1000 " ) );
    CHECK( (at = log_find( " disk_wait_ms=" )) && sscanf( at, " disk_wait_ms=%u", &wait_ms ) == 1 && wait_ms >= 250 );
}

/* Mesa's queue past the limit and its writers stuck: the
 * workers do not wait for good -- after PREBUILD_QUEUE_STALL_MS with nothing
 * written the prebuild stops, one line says why, nothing is built and the
 * mark stays. Time runs 10 times faster here; the queue drains after 1.5 s
 * of real time, which only a prebuild that waits for good sees. */
static void *drain_much_later( void *arg )
{
    (void)arg;
    usleep( 1500000 );
    __atomic_store_n( &fake_queued, 0, __ATOMIC_RELEASE );
    return NULL;
}

static void scenario_stalled( void )
{
    struct nxp_prebuild_result r;
    unsigned long long from;
    pthread_t thread;
    const char *at;

    time_scale = 10;
    write_file( &plain );
    fake_queued = 1000;
    from = real_us();
    pthread_create( &thread, NULL, drain_much_later, NULL );
    CHECK_EQ( run( &r ), PREBUILD_START );
    printf( "stalled: %llu ms\n", (real_us() - from) / 1000 );
    CHECK( real_us() - from < 1400000 );
    pthread_join( thread, NULL );
    CHECK_EQ( r.built, 0 );
    CHECK( (at = log_find( "wrote nothing for 3000 ms with 1000 shader(s)" )) && !strstr( at + 1, "wrote nothing" ) );
    write_file( &plain );
    fake_queued = 0;
    log_clear();
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 17 );
}

/* FastLoad: asked for after 2 s of build, only below
 * 1785 MHz; taken back when the clock fell or HOME took the screen; Normal
 * again at the end and at B. Time runs 25 times faster here. */
static void scenario_boost( const char *how )
{
    struct file_spec spec = { .compute = 120 };
    struct nxp_prebuild_result r;

    time_scale = 25;
    compile_delay_ms = 10;
    options.threads = 2;
    if (!strcmp( how, "high" )) cpu_mhz = 1785;
    if (!strcmp( how, "lower" )) boost_mhz = 612;
    if (!strcmp( how, "refused" )) refuse_boost = 1;
    if (!strcmp( how, "off" )) options.boost = 0;
    if (!strcmp( how, "home" )) focus_lost_when_boosted = 1;
    if (!strcmp( how, "cancel" )) ui_cancel_at = 100;
    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    printf( "boost calls: %s\n", boost_calls );
    if (!strcmp( how, "on" ))
    {
        /* asked for after 2 s of build, not before */
        unsigned long long build_from = (first_compile_us - real_start) * time_scale + 1000000;
        printf( "boost asked %llu ms after the first build\n", (boost_asked_us - build_from) / 1000 );
        CHECK( boost_asked_us >= build_from + 1900000 );
        CHECK( !strcmp( boost_calls, "1,0" ) );
        CHECK( r.boost );
        CHECK( log_find( " boost=on clk=1020->1020->1785/768/1600 " ) );
        CHECK( log_find( "(boost FastLoad on)" ) );
        CHECK( log_find( "[PREBUILD] cores (so far) " ) );
        CHECK( log_find( " perf=0x92220009 " ) );
    }
    else if (!strcmp( how, "high" ))
    {
        CHECK( !strcmp( boost_calls, "" ) );
        CHECK( !r.boost );
        CHECK( log_find( " boost=off clk=1785->1785->0/" ) );
    }
    else if (!strcmp( how, "lower" ))
    {
        CHECK( !strcmp( boost_calls, "1,0" ) );
        CHECK( log_find( " boost=undone clk=1020->1020->612/" ) );
    }
    else if (!strcmp( how, "refused" ))
    {
        CHECK( !strcmp( boost_calls, "1" ) );
        CHECK( !r.boost );
        CHECK( log_find( " boost=refused " ) );
    }
    else if (!strcmp( how, "off" ))
    {
        CHECK( !strcmp( boost_calls, "" ) );
        CHECK( log_find( " boost=off(switch) " ) );
    }
    else if (!strcmp( how, "home" ))
    {
        CHECK( !strcmp( boost_calls, "1,0" ) );
        CHECK( log_find( " boost=undone " ) );
    }
    else if (!strcmp( how, "cancel" ))
    {
        CHECK( r.cancelled_at >= 100 );
        CHECK( !strcmp( boost_calls, "1,0" ) );
        CHECK( !boosted );
    }
    CHECK( !boosted );
}

/* What the prebuild leaves of memory, when it is 16 MB or more. */
static void scenario_memory( void )
{
    struct nxp_prebuild_result r;

    free_after = 2900;
    write_file( &plain );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.mem_before_mb, 3000 );
    CHECK_EQ( r.mem_after_mb, 2900 );
    CHECK( log_find( "[PREBUILD] memory after the prebuild: 2900 MB free (3000 before), largest piece 1450 MB (1500 "
                     "before) -- the prebuild left it smaller" ) );
}

/* A set layout of 20 immutable samplers, as VKD3D-Proton's static ones: every
 * sampler made, then the layout, then its pipelines (an earlier build took 16
 * of what a record refers to). */
static void scenario_samplers( void )
{
    struct file_spec spec = { .compute = 4, .samplers = 20 };
    struct nxp_prebuild_result r;

    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 4 );
    CHECK_EQ( r.skipped_incomplete, 0 );
    CHECK_EQ( r.failed, 0 );
}

/* Libraries of libraries: the libraries a library is made of
 * are kept too, and filled the worker's table of 64 after the check made
 * before them. On one worker a link's own libraries go into a table emptied
 * at the phase: the first set's 4, then 2 for each plain set (the vertex
 * input and output libraries are the same for all) and 3 for each nested
 * one -- so a nested set's library comes with the table at 62, its two
 * libraries fill it, and an earlier build wrote the library past its end. */
static void scenario_nested( void )
{
    static const unsigned combos[][3] = { { 30, 1, 0 }, { 27, 3, 40 }, { 24, 5, 80 } };
    unsigned c;

    options.threads = 1;
    for (c = 0; c < sizeof(combos) / sizeof(combos[0]); c++)
    {
        struct file_spec spec = { .gpl = combos[c][0], .nested = combos[c][1], .gpl_base = combos[c][2] };
        struct nxp_prebuild_result r;

        write_file( &spec );
        unknown_destroys = 0;
        CHECK_EQ( run( &r ), PREBUILD_START );
        CHECK_EQ( unknown_destroys, 0 );
        CHECK_EQ( r.failed, 0 );
        CHECK_EQ( r.skipped_incomplete, 0 );
    }
}

/* Few cold ones: built without the screen. */
static void scenario_quiet( void )
{
    struct file_spec spec = { .compute = 5 };
    struct nxp_prebuild_result r;

    write_file( &spec );
    CHECK_EQ( run( &r ), PREBUILD_START );
    CHECK_EQ( r.built, 5 );
    CHECK_EQ( ui_calls, 0 );
}

/* The layout of the workers by the switches. */
static void scenario_layout( void )
{
    struct pipeline_prebuild_options o = { .enabled = 1 };
    struct prebuild_layout l;

    o.core3 = 0;
    CHECK_EQ( pipeline_prebuild_layout( &o, &l ), 3 );
    CHECK( l.core[2] == 2 && l.priority[2] == 59 && !l.clamped );
    o.core3 = 1;
    CHECK_EQ( pipeline_prebuild_layout( &o, &l ), 4 );
    CHECK( l.core[3] == 3 && l.priority[3] == 63 );
    o.threads = 2;
    CHECK_EQ( pipeline_prebuild_layout( &o, &l ), 2 );
    CHECK( l.core[0] == 0 && l.core[1] == 1 && l.priority[1] == 59 );
    o.threads = 4;
    o.core3 = 0;
    CHECK_EQ( pipeline_prebuild_layout( &o, &l ), 4 );
    CHECK( l.core[3] == 3 && l.priority[3] == 63 );
    o.threads = 9;
    CHECK_EQ( pipeline_prebuild_layout( &o, &l ), 3 );
    CHECK( l.clamped );
    o.threads = -1;
    o.core3 = 1;
    CHECK_EQ( pipeline_prebuild_layout( &o, &l ), 4 );
    CHECK( l.clamped );
}

int main( int argc, char **argv )
{
    const char *name = argc > 1 ? argv[1] : "", *dir = argc > 2 ? argv[2] : NULL;
    int second = argc > 3 && !strcmp( argv[3], "2" );

    setvbuf( stdout, NULL, _IOLBF, 0 );
    CHECK( dir );
    setup( dir );
    if (!strcmp( name, "layout" )) scenario_layout();
    else if (!strcmp( name, "cold" )) scenario_cold();
    else if (!strcmp( name, "warm" )) scenario_warm();
    else if (!strcmp( name, "passes" )) scenario_passes();
    else if (!strcmp( name, "many" )) scenario_many();
    else if (!strcmp( name, "libs" )) scenario_libs();
    else if (!strcmp( name, "tail" )) scenario_tail();
    else if (!strcmp( name, "flags2" )) scenario_flags2();
    else if (!strcmp( name, "skips" )) scenario_skips();
    else if (!strcmp( name, "oom" )) scenario_oom();
    else if (!strcmp( name, "devices" )) scenario_devices();
    else if (!strcmp( name, "identifier" )) scenario_identifier();
    else if (!strcmp( name, "cancel" )) scenario_cancel();
    else if (!strcmp( name, "crash" )) scenario_crash( second, 0 );
    else if (!strcmp( name, "crash-at" )) scenario_crash( second, 1 );
    else if (!strcmp( name, "hang" )) scenario_hang( second );
    else if (!strcmp( name, "slow" )) scenario_slow();
    else if (!strcmp( name, "device-crash" )) scenario_device_crash( second );
    else if (!strcmp( name, "object-crash" )) scenario_object_crash( second );
    else if (!strcmp( name, "close-crash" )) scenario_close_crash( second );
    else if (!strcmp( name, "close-slow" )) scenario_close_slow();
    else if (!strcmp( name, "cancel-hang" )) scenario_cancel_hang( second );
    else if (!strcmp( name, "crash-innocent" )) scenario_crash_innocent( second );
    else if (!strcmp( name, "crash-wait" )) scenario_crash_wait();
    else if (!strcmp( name, "attempts" )) scenario_attempts();
    else if (!strcmp( name, "foreign" )) scenario_foreign();
    else if (!strcmp( name, "clean" )) scenario_clean();
    else if (!strcmp( name, "clean-first" )) scenario_clean_first();
    else if (!strcmp( name, "clean-unseen" )) scenario_clean_unseen();
    else if (!strcmp( name, "clean-b" )) scenario_clean_b();
    else if (!strcmp( name, "restarted" )) scenario_restarted();
    else if (!strcmp( name, "torn" )) scenario_torn();
    else if (!strcmp( name, "nothing" )) scenario_nothing();
    else if (!strcmp( name, "backpressure" )) scenario_backpressure();
    else if (!strncmp( name, "boost-", 6 )) scenario_boost( name + 6 );
    else if (!strcmp( name, "memory" )) scenario_memory();
    else if (!strcmp( name, "quiet" )) scenario_quiet();
    else if (!strcmp( name, "samplers" )) scenario_samplers();
    else if (!strcmp( name, "nested" )) scenario_nested();
    else if (!strcmp( name, "stalled" )) scenario_stalled();
    else
    {
        fprintf( stderr, "unknown scenario %s\n", name );
        return 2;
    }
    printf( "scenario %s%s passed\n", name, second ? " (second run)" : "" );
    fflush( stdout );
    _exit( 0 );  /* a hung worker may still sleep */
}
