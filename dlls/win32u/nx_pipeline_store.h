/*
 * The recorder of Vulkan pipelines and its file
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * nx_pipeline.h has the format and the store's API every part shares; this
 * header has what only the recorder and its tests use:
 *   nx_pipeline_store.c   the .nxpipe file -- read in the store's own thread,
 *                         appended in batches from there
 *   nx_pipeline_record.c  win32u's side: handles -> keys, the codec, the log
 * vulkan.c calls nxp_rec_* from its wrappers of the driver's functions, after
 * the driver made the object; nothing here talks to the driver.
 */

#ifndef __WINE_NX_PIPELINE_STORE_H
#define __WINE_NX_PIPELINE_STORE_H

#include <sys/types.h>
#include "nx_pipeline.h"

/* ---- Store, more than nx_pipeline.h has ---------------------------------- */

/* A payload made in the store's thread, from what nxp_store_add_deferred got:
 * a module's SPIR-V is packed there, not on the game's thread. Appends to out
 * and returns NXP_OK, or anything else to drop the record. */
typedef int (*nxp_store_encode_fn)( const void *raw, size_t size, struct nxp_buf *out );

struct nxp_store_options
{
    /* Lines for the log, from the store's thread too; NULL = none. Each line
     * starts with prefix ("[PIPEREC] game ... tag ..."). */
    void (*log)( const char *line );
    const char *prefix;
    /* 0 = NXP_FILE_MAX, NXP_QUEUE_MAX, NXP_BATCH_BYTES, NXP_BATCH_MS (tests set smaller) */
    uint64_t file_max, queue_max, batch_bytes;
    unsigned int batch_ms;
    /* The file's write, for tests that tear it; NULL = write(2). */
    ssize_t (*write)( int fd, const void *data, size_t size );
    /* Tests: called in the store's thread before it reads the file. */
    void (*before_read)( void );
};

/* nxp_store_open with options; returns NXP_OK, NXP_NOMEM, or -1 when the file
 * cannot be opened or made (errno). The store's thread reads the file: until
 * it has, nxp_store_has says 0 and records added wait in the queue, and any
 * of them the file had already are dropped before the first append. */
int  nxp_store_open_ex( struct nxp_store **store, const char *path, uint64_t tag_hash,
                        const struct nxp_store_options *options );
/* Hands raw (malloc'd) to the store, which frees it: encode makes the payload
 * in the store's thread. The key is the caller's (nxp_module_key). Returns as
 * nxp_store_add. */
int  nxp_store_add_deferred( struct nxp_store *store, uint32_t type, uint64_t key, void *raw, size_t size,
                             nxp_store_encode_fn encode );
/* Waits until the store's thread has read the file. */
void nxp_store_wait_ready( struct nxp_store *store );
/* Whether it has, without a wait: 1 = read. */
int  nxp_store_ready( struct nxp_store *store );
/* IDMAP records the file had at open: identifier -> MODULE key, 0 = none.
 * wait: until the file is read, else 0 while it is not. */
uint64_t nxp_store_identifier( struct nxp_store *store, const uint8_t *identifier, uint32_t size, int wait );
/* Makes the folders of path, up to its last '/'. 0 = there. */
int  nxp_store_make_dirs( const char *path );

/* nxp_store_add's and nxp_store_add_deferred's answers, beside NXP_OK:
 * NXP_SKIP     the key is in the file or the queue already
 * NXP_TOO_BIG  the queue or the file is full: recording stops for the run
 * NXP_NOMEM    no memory for the copy */

/* ---- Recorder (nx_pipeline_record.c) ------------------------------------- */

/* Handles go as 64-bit numbers: non-dispatchable handles are uint64_t in
 * Wine's vulkan.h, and the device is the driver's VkDevice, a pointer. */

/* Whether the recorder is on for this run: a tag and a game set by the
 * runtime, and the file open (opened on the first call that finds them).
 * Cheap after the first call; the wrappers ask it before anything else. */
int  nxp_rec_active( void );
/* After the driver made them (VK_SUCCESS only). The create-infos are the
 * host's, as the driver got them. The instance's application, from its
 * VkApplicationInfo (NULL names = none), goes in the TAG record with the
 * graphics release. */
void nxp_rec_instance( const void *instance_create_info, const char *app_name, uint32_t app_version,
                       const char *engine_name, uint32_t engine_version );
void nxp_rec_device( uint64_t device, const void *device_create_info );
void nxp_rec_module( uint64_t device, uint64_t module, const uint32_t *code, size_t size );
/* type: NXP_REC_SAMPLER, NXP_REC_DSL, NXP_REC_PLAYOUT */
void nxp_rec_object( uint64_t device, uint32_t type, uint64_t handle, const void *create_info );
/* type: NXP_REC_GFX (one element of the array), NXP_REC_COMPUTE */
void nxp_rec_pipeline( uint64_t device, uint32_t type, uint64_t pipeline, const void *create_info );
/* vkGetShaderModuleIdentifierEXT (module, no code) or
 * vkGetShaderModuleCreateInfoIdentifierEXT (code, module 0) */
void nxp_rec_identifier( uint64_t module, const uint32_t *code, size_t code_size,
                         const uint8_t *identifier, uint32_t identifier_size );
/* Before the driver destroys it: a handle destroyed is soon another object's.
 * type: NXP_REC_MODULE, SAMPLER, DSL, PLAYOUT, GFX (any pipeline) */
void nxp_rec_destroy( uint32_t type, uint64_t handle );
void nxp_rec_device_destroyed( uint64_t device );
/* The queue to the card now; and at the exit, with the run's [PIPEREC] line,
 * the store closed and its thread joined. */
void nxp_rec_flush( void );
void nxp_rec_finish( void );

/* What this run recorded, for the exit's line and the tests. */
struct nxp_rec_stats
{
    unsigned int pipelines, modules;            /* added to the file this run */
    /* Of the pipelines, made by module identifier: a record of its own beside
     * the same pipeline made with code (the driver's key differs), so the
     * file may hold a pipeline twice. */
    unsigned int by_identifier;
    unsigned int incomplete, no_code, unknown_handle, unsupported, fast_linked, failed;
    unsigned int incomplete_stypes[4], incomplete_stype_count;
    unsigned long long rec_ns;                  /* on the game's threads */
};
void nxp_rec_stats( struct nxp_rec_stats *stats );
/* Time on the game's threads in the recorder, ns ([PROGRESS] rec_us). */
extern unsigned long long wine_nx_vk_record_ns;

/* The runtime's switch: pipeline-record off keeps the tag empty. And the HOME
 * menu and the exit (runtime.c, weak). */
void wine_nx_pipeline_record_flush( void );
void wine_nx_pipeline_record_finish( void );

#endif /* __WINE_NX_PIPELINE_STORE_H */
