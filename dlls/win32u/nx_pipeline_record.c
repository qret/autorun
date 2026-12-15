/*
 * win32u's recorder of the Vulkan pipelines a game makes
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * vulkan.c's wrappers of the driver's functions call in here after the driver
 * made an object, and only when it did: a pipeline NVK refused, or made only
 * on DXVK's probe of its cache, is not one to make again. What the game made
 * goes through the codec (nx_pipeline_codec.c) into a record whose key is a
 * hash of its content, and to the store (nx_pipeline_store.c), which writes it
 * once.
 *
 * Payloads name the objects they use by the keys of their records, never by
 * handles: the table here turns a handle into the key of the record it was
 * made from, at the moment the user of the handle is made. NVK's handles are
 * pointers, and one destroyed is soon another object's, so the destroy
 * wrappers take a handle out of the table before the driver frees it.
 *
 * The time spent here on the game's threads -- hashing the code, encoding,
 * copying -- goes to wine_nx_vk_record_ns, [PROGRESS] rec_us; packing the
 * SPIR-V with zstd and writing are the store thread's.
 */

#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nx_pipeline_store.h"

extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
/* Tests: the store's thread calls it before it reads the file. */
extern void wine_nx_pipeline_record_before_read( void ) __attribute__((weak));

unsigned long long wine_nx_vk_record_ns;

/* zstd's level for SPIR-V, in the store's thread: ~5x smaller, under a
 * millisecond a module on the A57. */
#define REC_ZSTD_LEVEL 3
/* Lines about structures the codec does not know, at most. */
#define REC_STYPE_LINES 16

/* A handle the game made and the key of the record it was made from. */
struct rec_handle
{
    uint64_t handle, key, device;
    uint32_t type;
    uint32_t used;          /* 0 empty, 1 live, 2 removed */
};

/* Shader module identifier (by its hash) -> the module's key. */
struct rec_ident
{
    uint64_t id_key, module_key;
};

static pthread_mutex_t rec_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rec_waited = PTHREAD_COND_INITIALIZER;
static unsigned int rec_waiters;   /* pipelines waiting for the file without rec_lock */
static int rec_state;              /* 0 not opened yet, 1 recording, -1 not this run */
static struct nxp_store *rec_store;
static struct rec_handle *rec_handles;
static size_t rec_handle_capacity, rec_handle_live, rec_handle_used;
static struct rec_ident *rec_idents;
static size_t rec_ident_capacity, rec_ident_count;
static struct nxp_rec_stats rec_stats;
static struct nxp_store_stats rec_store_last;
static uint32_t rec_stype_said[REC_STYPE_LINES];
static unsigned int rec_stype_said_count;

static void rec_log( const char *format, ... ) __attribute__((format(printf, 1, 2)));
static void rec_log( const char *format, ... )
{
    char line[512];
    va_list args;

    if (!&wine_nx_runtime_trace) return;
    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

static void rec_store_log( const char *line )
{
    if (&wine_nx_runtime_trace) wine_nx_runtime_trace( line );
}

static unsigned long long rec_now_ns( void )
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return (unsigned long long)now.tv_sec * 1000000000ull + now.tv_nsec;
}

static void rec_add_time( unsigned long long start )
{
    __atomic_add_fetch( &wine_nx_vk_record_ns, rec_now_ns() - start, __ATOMIC_RELAXED );
}

/* ---- Handles -> keys, under rec_lock -------------------------------------- */

static size_t rec_handle_slot( uint32_t type, uint64_t handle, size_t mask )
{
    uint64_t h = (handle ^ ((uint64_t)type << 56)) * 0x9e3779b97f4a7c15ull;
    return (size_t)(h ^ (h >> 31)) & mask;
}

static struct rec_handle *rec_handle_find( uint32_t type, uint64_t handle )
{
    size_t mask = rec_handle_capacity - 1, i;

    if (!rec_handle_capacity) return NULL;
    for (i = rec_handle_slot( type, handle, mask ); rec_handles[i].used; i = (i + 1) & mask)
        if (rec_handles[i].used == 1 && rec_handles[i].handle == handle && rec_handles[i].type == type)
            return &rec_handles[i];
    return NULL;
}

static int rec_handle_grow( void )
{
    size_t capacity = rec_handle_capacity, i, j;
    struct rec_handle *handles;

    /* Removed slots are dropped on the way: a game destroys as it makes. */
    while (capacity < 1024 || (rec_handle_live + 1) * 2 >= capacity) capacity = capacity ? capacity * 2 : 1024;
    if (!(handles = calloc( capacity, sizeof(*handles) ))) return 0;
    for (j = 0; j < rec_handle_capacity; j++)
    {
        if (rec_handles[j].used != 1) continue;
        for (i = rec_handle_slot( rec_handles[j].type, rec_handles[j].handle, capacity - 1 ); handles[i].used;
             i = (i + 1) & (capacity - 1)) ;
        handles[i] = rec_handles[j];
    }
    free( rec_handles );
    rec_handles = handles;
    rec_handle_capacity = capacity;
    rec_handle_used = rec_handle_live;
    return 1;
}

static void rec_handle_put( uint32_t type, uint64_t handle, uint64_t key, uint64_t device )
{
    struct rec_handle *entry;
    size_t i, mask;

    if (!handle) return;
    if ((entry = rec_handle_find( type, handle )))
    {
        /* Not destroyed through us (made before the recorder opened, or the
         * device went first): the new object's now. */
        entry->key = key;
        entry->device = device;
        return;
    }
    if ((rec_handle_used + 1) * 10 >= rec_handle_capacity * 7 && !rec_handle_grow()) return;
    mask = rec_handle_capacity - 1;
    for (i = rec_handle_slot( type, handle, mask ); rec_handles[i].used == 1; i = (i + 1) & mask) ;
    if (!rec_handles[i].used) rec_handle_used++;
    rec_handles[i].handle = handle;
    rec_handles[i].key = key;
    rec_handles[i].device = device;
    rec_handles[i].type = type;
    rec_handles[i].used = 1;
    rec_handle_live++;
}

static void rec_handle_remove( struct rec_handle *entry )
{
    entry->used = 2;
    rec_handle_live--;
}

/* ---- Identifiers -> module keys, under rec_lock --------------------------- */

static void rec_ident_put( uint64_t id_key, uint64_t module_key )
{
    size_t i, mask;

    if ((rec_ident_count + 1) * 10 >= rec_ident_capacity * 7)
    {
        size_t capacity = rec_ident_capacity ? rec_ident_capacity * 2 : 1024, j;
        struct rec_ident *idents = calloc( capacity, sizeof(*idents) );

        if (!idents) return;
        for (j = 0; j < rec_ident_capacity; j++)
        {
            if (!rec_idents[j].id_key) continue;
            for (i = rec_idents[j].id_key & (capacity - 1); idents[i].id_key; i = (i + 1) & (capacity - 1)) ;
            idents[i] = rec_idents[j];
        }
        free( rec_idents );
        rec_idents = idents;
        rec_ident_capacity = capacity;
    }
    mask = rec_ident_capacity - 1;
    for (i = id_key & mask; rec_idents[i].id_key; i = (i + 1) & mask)
        if (rec_idents[i].id_key == id_key)
        {
            rec_idents[i].module_key = module_key;
            return;
        }
    rec_idents[i].id_key = id_key;
    rec_idents[i].module_key = module_key;
    rec_ident_count++;
}

static uint64_t rec_ident_get( uint64_t id_key )
{
    size_t i, mask = rec_ident_capacity - 1;

    if (!rec_ident_capacity) return 0;
    for (i = id_key & mask; rec_idents[i].id_key; i = (i + 1) & mask)
        if (rec_idents[i].id_key == id_key) return rec_idents[i].module_key;
    return 0;
}

/* ---- Opening ------------------------------------------------------------- */

/* The game's folder keeps the file of this tag and of the one before it, the
 * newest other; older ones are a release the game no longer starts with. */
static void rec_prune( const char *dir, const char *keep )
{
    char newest[NXP_TAG_MAX + 8] = "", path[512];
    size_t dir_len = strlen( dir );
    time_t newest_time = 0;
    struct dirent *entry;
    struct stat st;
    int pass;
    DIR *list;

    for (pass = 0; pass < 2; pass++)
    {
        if (!(list = opendir( dir ))) return;
        while ((entry = readdir( list )))
        {
            size_t len = strlen( entry->d_name ), suffix = sizeof(NXP_FILE_SUFFIX) - 1;

            if (len <= suffix || len >= sizeof(newest) || dir_len + 1 + len >= sizeof(path) ||
                strcmp( entry->d_name + len - suffix, NXP_FILE_SUFFIX ) || !strcmp( entry->d_name, keep ))
                continue;
            memcpy( path, dir, dir_len );
            path[dir_len] = '/';
            memcpy( path + dir_len + 1, entry->d_name, len + 1 );
            if (stat( path, &st )) continue;
            if (!pass)
            {
                if (!newest[0] || st.st_mtime > newest_time ||
                    (st.st_mtime == newest_time && strcmp( entry->d_name, newest ) > 0))
                {
                    memcpy( newest, entry->d_name, len + 1 );
                    newest_time = st.st_mtime;
                }
            }
            else if (strcmp( entry->d_name, newest ) && !unlink( path ))
                rec_log( "[PIPEREC] %s removed: pipelines of a graphics release before the last two", path );
        }
        closedir( list );
        if (!newest[0]) return;
    }
}

/* Under rec_lock. */
static void rec_open( void )
{
    char game[NXP_GAME_MAX], tag[NXP_TAG_MAX], file[NXP_TAG_MAX + 8], dir[384], path[512], prefix[256];
    struct nxp_store_options options = {0};
    int ret;

    memcpy( game, wine_nx_pipeline_game, sizeof(game) );
    memcpy( tag, wine_nx_pipeline_tag, sizeof(tag) );
    game[sizeof(game) - 1] = tag[sizeof(tag) - 1] = 0;
    nxp_tag_file( file, tag );
    if (!game[0] || !file[0]) return;
    snprintf( dir, sizeof(dir), "%s/%s", NXP_PIPELINES_DIR, game );
    snprintf( path, sizeof(path), "%s/%s%s", dir, file, NXP_FILE_SUFFIX );
    snprintf( prefix, sizeof(prefix), "[PIPEREC] game %s tag %s: ", game, tag );
    nxp_store_make_dirs( path );
    strcat( file, NXP_FILE_SUFFIX );
    rec_prune( dir, file );
    options.log = rec_store_log;
    options.prefix = prefix;
    if (&wine_nx_pipeline_record_before_read) options.before_read = wine_nx_pipeline_record_before_read;
    if ((ret = nxp_store_open_ex( &rec_store, path, nxp_tag_hash( tag ), &options )))
    {
        rec_log( "%s%s not opened (%s): nothing recorded this run", prefix, path,
                 ret < 0 ? "the card refused it" : "no memory" );
        rec_state = -1;
        return;
    }
    rec_state = 1;
}

int nxp_rec_active( void )
{
    int state = __atomic_load_n( &rec_state, __ATOMIC_ACQUIRE );

    if (state) return state > 0;
    /* Set before the game starts: empty while the runtime's own code makes a
     * device, or with pipeline-record off. */
    if (!wine_nx_pipeline_tag[0] || !wine_nx_pipeline_game[0]) return 0;
    pthread_mutex_lock( &rec_lock );
    if (!rec_state) rec_open();
    state = rec_state;
    pthread_mutex_unlock( &rec_lock );
    return state > 0;
}

/* ---- Encoding ------------------------------------------------------------ */

struct rec_module
{
    uint64_t key;
    void *code;
    size_t size;
};

struct rec_encode
{
    struct rec_module modules[16];
    unsigned int count;
    int by_identifier;     /* a stage named its module by identifier */
    int unready;           /* one not known, and the file not read yet */
};

static uint64_t rec_handle_key( void *user, uint32_t type, uint64_t handle )
{
    struct rec_handle *entry = rec_handle_find( type, handle );

    (void)user;
    return entry ? entry->key : 0;
}

static uint64_t rec_identifier_key( void *user, const uint8_t *identifier, uint32_t size )
{
    struct rec_encode *encode = user;
    uint64_t key;
    int ready;

    encode->by_identifier = 1;
    if (!size || size > NXP_IDENTIFIER_MAX) return 0;
    if ((key = rec_ident_get( nxp_idmap_key( identifier, size ) ))) return key;
    /* An earlier run's: VKD3D-Proton's pipelines from its own cache name
     * their stages by identifier only. The file is read by now but for the
     * first moments of a run; then the pipeline waits for it, without
     * rec_lock (nxp_rec_pipeline) -- under it every thread's sampler and
     * pipeline would wait for the card too. */
    ready = nxp_store_ready( rec_store );
    if (!(key = nxp_store_identifier( rec_store, identifier, size, 0 )) && !ready) encode->unready = 1;
    return key;
}

static void rec_inline_module( void *user, uint64_t key, const uint32_t *code, size_t size )
{
    struct rec_encode *encode = user;
    unsigned int i;

    if (!size || nxp_store_has( rec_store, NXP_REC_MODULE, key )) return;
    for (i = 0; i < encode->count; i++) if (encode->modules[i].key == key) return;
    if (encode->count == sizeof(encode->modules) / sizeof(encode->modules[0])) return;
    if (!(encode->modules[encode->count].code = malloc( size ))) return;
    memcpy( encode->modules[encode->count].code, code, size );
    encode->modules[encode->count].key = key;
    encode->modules[encode->count].size = size;
    encode->count++;
}

static int rec_pack_module( const void *raw, size_t size, struct nxp_buf *out )
{
    return nxp_encode_module( raw, size, REC_ZSTD_LEVEL, out );
}

static const char *const rec_type_names[NXP_REC_TYPE_COUNT] =
{
    "", "tag", "instance", "device", "module", "identifier", "sampler", "descriptor set layout", "pipeline layout",
    "render pass", "graphics pipeline", "compute pipeline",
};

/* An encoding that did not give a record, counted; under rec_lock. */
static void rec_count( int status, uint32_t type, const struct nxp_encode_result *result )
{
    unsigned int i;

    switch (status)
    {
    case NXP_INCOMPLETE:
        rec_stats.incomplete++;
        for (i = 0; i < rec_stats.incomplete_stype_count; i++)
            if (rec_stats.incomplete_stypes[i] == result->unknown_stype) break;
        if (i == rec_stats.incomplete_stype_count && i < sizeof(rec_stats.incomplete_stypes) / sizeof(uint32_t))
            rec_stats.incomplete_stypes[rec_stats.incomplete_stype_count++] = result->unknown_stype;
        for (i = 0; i < rec_stype_said_count; i++) if (rec_stype_said[i] == result->unknown_stype) return;
        if (rec_stype_said_count == REC_STYPE_LINES) return;
        rec_stype_said[rec_stype_said_count++] = result->unknown_stype;
        rec_log( "[PIPEREC] a %s not recorded: sType %u in the chain of sType %u is not on the codec's list",
                 rec_type_names[type], result->unknown_stype, result->parent_stype );
        return;
    case NXP_NO_CODE:        rec_stats.no_code++; return;
    case NXP_UNKNOWN_HANDLE: rec_stats.unknown_handle++; return;
    case NXP_UNSUPPORTED:    rec_stats.unsupported++; return;
    case NXP_SKIP:           rec_stats.fast_linked++; return;
    default:                 rec_stats.failed++; return;
    }
}

/* Encodes one object; under rec_lock. Its record and the modules its stages
 * carried go to the store when it encoded whole. Returns its key, 0 = none.
 * unready: set, and nothing counted, when a stage's identifier may be in the
 * file not read yet; NULL = counted as without code. */
static uint64_t rec_encode( uint32_t type, const void *create_info, int *unready )
{
    struct nxp_encode_ctx ctx = {0};
    struct nxp_encode_result result = {0};
    struct rec_encode encode = {0};
    struct nxp_buf buf = {0};
    uint64_t key = 0;
    unsigned int i;
    int status;

    ctx.user = &encode;
    ctx.handle_key = rec_handle_key;
    ctx.identifier_key = rec_identifier_key;
    ctx.inline_module = rec_inline_module;
    status = nxp_encode_object( type, create_info, &ctx, &buf, &result );
    if (status == NXP_OK && buf.failed) status = NXP_NOMEM;
    if (status == NXP_OK)
    {
        key = nxp_key( type, buf.data, buf.size );
        /* The modules first: the prebuild reads in order. */
        for (i = 0; i < encode.count; i++)
        {
            nxp_store_add_deferred( rec_store, NXP_REC_MODULE, encode.modules[i].key, encode.modules[i].code,
                                    encode.modules[i].size, rec_pack_module );
            encode.modules[i].code = NULL;
        }
        if (nxp_store_add( rec_store, type, key, buf.data, buf.size ) == NXP_OK && encode.by_identifier &&
            (type == NXP_REC_GFX || type == NXP_REC_COMPUTE))
            rec_stats.by_identifier++;
    }
    else if (status == NXP_NO_CODE && encode.unready && unready) *unready = 1;
    else rec_count( status, type, &result );
    for (i = 0; i < encode.count; i++) free( encode.modules[i].code );
    nxp_buf_free( &buf );
    return key;
}

/* ---- What vulkan.c calls ------------------------------------------------- */

void nxp_rec_instance( const void *create_info, const char *app_name, uint32_t app_version,
                       const char *engine_name, uint32_t engine_version )
{
    unsigned long long start = rec_now_ns();
    struct nxp_encode_result result = {0};
    struct nxp_buf buf = {0};
    struct nxp_tag tag;
    char graphics[NXP_TAG_MAX];
    int status;

    if (!nxp_rec_active()) return;
    memcpy( graphics, wine_nx_pipeline_tag, sizeof(graphics) );
    graphics[sizeof(graphics) - 1] = 0;
    tag.graphics = graphics;
    tag.engine_name = engine_name ? engine_name : "";
    tag.engine_version = engine_version;
    tag.app_name = app_name ? app_name : "";
    tag.app_version = app_version;
    pthread_mutex_lock( &rec_lock );
    if (rec_store)
    {
        if (nxp_encode_tag( &tag, &buf ) == NXP_OK && !buf.failed)
            nxp_store_add( rec_store, NXP_REC_TAG, nxp_key( NXP_REC_TAG, buf.data, buf.size ), buf.data, buf.size );
        nxp_buf_free( &buf );
        memset( &buf, 0, sizeof(buf) );
        if ((status = nxp_encode_instance( create_info, &buf, &result )) == NXP_OK && !buf.failed)
            nxp_store_add( rec_store, NXP_REC_INSTANCE, nxp_key( NXP_REC_INSTANCE, buf.data, buf.size ),
                           buf.data, buf.size );
        else rec_count( status, NXP_REC_INSTANCE, &result );
        nxp_buf_free( &buf );
    }
    pthread_mutex_unlock( &rec_lock );
    rec_add_time( start );
}

void nxp_rec_device( uint64_t device, const void *create_info )
{
    unsigned long long start = rec_now_ns();
    struct nxp_encode_result result = {0};
    struct nxp_buf buf = {0};
    int status;

    (void)device;
    if (!nxp_rec_active()) return;
    pthread_mutex_lock( &rec_lock );
    if (rec_store)
    {
        if ((status = nxp_encode_device( create_info, &buf, &result )) == NXP_OK && !buf.failed)
            nxp_store_add( rec_store, NXP_REC_DEVICE, nxp_key( NXP_REC_DEVICE, buf.data, buf.size ),
                           buf.data, buf.size );
        else
        {
            rec_count( status, NXP_REC_DEVICE, &result );
            rec_log( "[PIPEREC] the device not recorded (codec status %d): its pipelines cannot be made before "
                     "the game", status );
        }
        nxp_buf_free( &buf );
    }
    pthread_mutex_unlock( &rec_lock );
    rec_add_time( start );
}

void nxp_rec_module( uint64_t device, uint64_t module, const uint32_t *code, size_t size )
{
    unsigned long long start = rec_now_ns();
    uint64_t key;
    void *raw;

    if (!nxp_rec_active() || !code || !size) return;
    key = nxp_module_key( code, size );
    pthread_mutex_lock( &rec_lock );
    if (rec_store)
    {
        rec_handle_put( NXP_REC_MODULE, module, key, device );
        if (!nxp_store_has( rec_store, NXP_REC_MODULE, key ) && (raw = malloc( size )))
        {
            memcpy( raw, code, size );
            nxp_store_add_deferred( rec_store, NXP_REC_MODULE, key, raw, size, rec_pack_module );
        }
    }
    pthread_mutex_unlock( &rec_lock );
    rec_add_time( start );
}

void nxp_rec_identifier( uint64_t module, const uint32_t *code, size_t code_size,
                         const uint8_t *identifier, uint32_t identifier_size )
{
    unsigned long long start = rec_now_ns();
    uint64_t key = 0, id_key;
    struct nxp_idmap map;
    struct nxp_buf buf = {0};
    void *raw;

    if (!nxp_rec_active() || !identifier_size || identifier_size > NXP_IDENTIFIER_MAX) return;
    if (code && code_size) key = nxp_module_key( code, code_size );
    id_key = nxp_idmap_key( identifier, identifier_size );
    memset( &map, 0, sizeof(map) );
    pthread_mutex_lock( &rec_lock );
    if (rec_store)
    {
        if (!code)
        {
            struct rec_handle *entry = rec_handle_find( NXP_REC_MODULE, module );
            if (entry) key = entry->key;
        }
        else if (!nxp_store_has( rec_store, NXP_REC_MODULE, key ) && (raw = malloc( code_size )))
        {
            memcpy( raw, code, code_size );
            nxp_store_add_deferred( rec_store, NXP_REC_MODULE, key, raw, code_size, rec_pack_module );
        }
        if (key)
        {
            rec_ident_put( id_key, key );
            memcpy( map.identifier, identifier, identifier_size );
            map.size = identifier_size;
            map.module_key = key;
            if (!nxp_store_has( rec_store, NXP_REC_IDMAP, id_key ) && nxp_encode_idmap( &map, &buf ) == NXP_OK &&
                !buf.failed)
                nxp_store_add( rec_store, NXP_REC_IDMAP, id_key, buf.data, buf.size );
            nxp_buf_free( &buf );
        }
    }
    pthread_mutex_unlock( &rec_lock );
    rec_add_time( start );
}

void nxp_rec_object( uint64_t device, uint32_t type, uint64_t handle, const void *create_info )
{
    unsigned long long start = rec_now_ns();
    uint64_t key;

    if (!nxp_rec_active()) return;
    pthread_mutex_lock( &rec_lock );
    if (rec_store)
    {
        key = rec_encode( type, create_info, NULL );
        /* Not encoded: a user of the handle finds none and is not recorded. */
        if (key) rec_handle_put( type, handle, key, device );
    }
    pthread_mutex_unlock( &rec_lock );
    rec_add_time( start );
}

void nxp_rec_pipeline( uint64_t device, uint32_t type, uint64_t pipeline, const void *create_info )
{
    unsigned long long start = rec_now_ns();
    int unready = 0;
    uint64_t key;

    if (!nxp_rec_active()) return;
    pthread_mutex_lock( &rec_lock );
    if (rec_store)
    {
        key = rec_encode( type, create_info, &unready );
        if (unready)
        {
            /* The file read, then the pipeline once more; nxp_rec_finish
             * does not close the store while this waits. */
            struct nxp_store *store = rec_store;

            rec_waiters++;
            pthread_mutex_unlock( &rec_lock );
            nxp_store_wait_ready( store );
            pthread_mutex_lock( &rec_lock );
            if (!--rec_waiters) pthread_cond_broadcast( &rec_waited );
            if (rec_store == store) key = rec_encode( type, create_info, NULL );
        }
        /* A library, for the pipelines linked from it. */
        if (key && type == NXP_REC_GFX) rec_handle_put( NXP_REC_GFX, pipeline, key, device );
    }
    pthread_mutex_unlock( &rec_lock );
    rec_add_time( start );
}

void nxp_rec_destroy( uint32_t type, uint64_t handle )
{
    struct rec_handle *entry;

    if (!nxp_rec_active() || !handle) return;
    pthread_mutex_lock( &rec_lock );
    if ((entry = rec_handle_find( type, handle ))) rec_handle_remove( entry );
    pthread_mutex_unlock( &rec_lock );
}

void nxp_rec_device_destroyed( uint64_t device )
{
    size_t i;

    if (!nxp_rec_active()) return;
    pthread_mutex_lock( &rec_lock );
    for (i = 0; i < rec_handle_capacity; i++)
        if (rec_handles[i].used == 1 && rec_handles[i].device == device) rec_handle_remove( &rec_handles[i] );
    pthread_mutex_unlock( &rec_lock );
}

void nxp_rec_flush( void )
{
    pthread_mutex_lock( &rec_lock );
    if (rec_store) nxp_store_flush( rec_store );
    pthread_mutex_unlock( &rec_lock );
}

void nxp_rec_stats( struct nxp_rec_stats *stats )
{
    struct nxp_store_stats store;

    pthread_mutex_lock( &rec_lock );
    if (rec_store) nxp_store_stats( rec_store, &store );
    else store = rec_store_last;
    *stats = rec_stats;
    stats->pipelines = store.added_by_type[NXP_REC_GFX] + store.added_by_type[NXP_REC_COMPUTE];
    stats->modules = store.added_by_type[NXP_REC_MODULE];
    pthread_mutex_unlock( &rec_lock );
    stats->rec_ns = __atomic_load_n( &wine_nx_vk_record_ns, __ATOMIC_RELAXED );
}

/* At the exit, with the program's threads gone: what is queued written, the
 * store's thread joined (it holds heap pages while it runs), the run said.
 * Nothing is recorded after it. */
void nxp_rec_finish( void )
{
    struct nxp_rec_stats stats;
    struct nxp_store *store;
    char stypes[64] = "";
    unsigned int i;
    int len = 0;

    pthread_mutex_lock( &rec_lock );
    while (rec_waiters) pthread_cond_wait( &rec_waited, &rec_lock );
    store = rec_store;
    if (store)
    {
        nxp_store_flush( store );
        nxp_store_stats( store, &rec_store_last );
    }
    rec_store = NULL;
    __atomic_store_n( &rec_state, -1, __ATOMIC_RELEASE );
    free( rec_handles );
    rec_handles = NULL;
    rec_handle_capacity = rec_handle_live = rec_handle_used = 0;
    free( rec_idents );
    rec_idents = NULL;
    rec_ident_capacity = rec_ident_count = 0;
    pthread_mutex_unlock( &rec_lock );
    if (!store) return;
    nxp_store_close( store );
    nxp_rec_stats( &stats );
    for (i = 0; i < stats.incomplete_stype_count && len >= 0 && len < (int)sizeof(stypes); i++)
        len += snprintf( stypes + len, sizeof(stypes) - len, "%s%u", i ? ", " : " (sType ",
                         stats.incomplete_stypes[i] );
    if (stats.incomplete_stype_count && len >= 0 && len < (int)sizeof(stypes) - 1) strcat( stypes, ")" );
    rec_log( "[PIPEREC] this run: +%u pipelines (%u by module identifier), +%u modules, incomplete %u%s, "
             "no_code %u, rec_us %llu; unknown handles %u, unsupported %u, fast-linked %u, failed %u, dropped %u "
             "(pipeline-record)",
             stats.pipelines, stats.by_identifier, stats.modules, stats.incomplete, stypes, stats.no_code,
             stats.rec_ns / 1000,
             stats.unknown_handle, stats.unsupported, stats.fast_linked, stats.failed, rec_store_last.dropped );
}

void wine_nx_pipeline_record_flush( void )
{
    nxp_rec_flush();
}

void wine_nx_pipeline_record_finish( void )
{
    nxp_rec_finish();
}
