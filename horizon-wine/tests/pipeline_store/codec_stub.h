/* The fake create-infos codec_stub.c encodes (see there). */

#ifndef CODEC_STUB_H
#define CODEC_STUB_H

#include "nx_pipeline_store.h"

#define STUB_MAX_REFS 8

/* An instance's or a device's create-info. */
struct stub_blob
{
    const void *bytes;
    size_t size;
    int status;                 /* NXP_OK or what encoding returns */
    uint32_t unknown_stype;
};

/* A sampler, layout or pipeline's create-info. */
struct stub_object
{
    const char *name;           /* the payload's own bytes */
    int status;                 /* forced: NXP_INCOMPLETE, NXP_UNSUPPORTED... */
    uint32_t unknown_stype;
    int fast_linked;            /* a GFX pipeline linked without LTO: NXP_SKIP */
    uint64_t refs[STUB_MAX_REFS];
    uint32_t ref_types[STUB_MAX_REFS];
    unsigned int ref_count;
    const uint32_t *code;       /* SPIR-V in the stage */
    size_t code_size;
    uint8_t identifier[NXP_IDENTIFIER_MAX];   /* a stage by identifier */
    uint32_t identifier_size;
};

/* The keys handle_key and identifier_key gave in the last nxp_encode_object. */
extern uint64_t stub_last_keys[STUB_MAX_REFS];
extern unsigned int stub_last_key_count;

#endif
