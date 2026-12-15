/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The shader options our DXVK build gets by default.
 *
 * dxvk.enableGraphicsPipelineLibrary = True. NVK gives every Switch
 * VK_EXT_graphics_pipeline_library (nvk_physical_device.c), so DXVK 3.x
 * builds a pipeline from libraries made with its shaders and, with Auto,
 * then compiles an optimized pipeline of the same state again in the
 * background (dxvk-shader-l, up to 91 % of a core in DmC):
 * NAK compiles the stages a second time. True keeps the linked pipelines
 * and leaves that out -- less work for the three cores while a game first
 * meets its shaders, perhaps a slower draw on the GPU (unknown on Maxwell).
 * A trial: on for our build, dxvk-pipeline-libraries-only=false in
 * settings.json turns it off, and a line of the game's profile or of a
 * dxvk.conf beside the game, or the launcher's option, chooses another.
 *
 * dxvk.shaderCacheKeepEntries, our patch's (patches/dxvk-3.1.1/0002): on in
 * DXVK unless the line sets it False, which dxvk-shader-cache-keep-entries=
 * false in settings.json writes.
 *
 * Only our build of DXVK 3.x (low_memory_own_dxvk), not the one with
 * Carafe's patches, which builds pipelines its own way (carafe_dxvk.h).
 * Nothing here knows the console: tests/check_dxvk_shader_defaults.py. */
#ifndef AUTORUN_DXVK_SHADER_DEFAULTS_H
#define AUTORUN_DXVK_SHADER_DEFAULTS_H

#include <string.h>
#include "low_memory.h"

#define DXVK_GPL_OPTION          "dxvk.enableGraphicsPipelineLibrary"
#define DXVK_GPL_LINE            "dxvk.enableGraphicsPipelineLibrary = True\n"
#define DXVK_CACHE_KEEP_OPTION   "dxvk.shaderCacheKeepEntries"
#define DXVK_CACHE_KEEP_OFF_LINE "dxvk.shaderCacheKeepEntries = False\n"

enum dxvk_shader_default
{
    DXVK_SHADER_NOT_OURS,  /* not our DXVK 3.x build: nothing to say */
    DXVK_SHADER_OFF,       /* the setting is off */
    DXVK_SHADER_CHOSEN,    /* a line so far chose the option already */
    DXVK_SHADER_ADD,       /* the line goes in */
};

/* Our build of DXVK 3.x, Carafe's left out. */
static inline int dxvk_shader_own_build( int official, const char *version )
{
    return low_memory_own_dxvk( official, version ) && version[0] == '3' && version[1] == '.' &&
           !strstr( version, "-carafe-" );
}

/* What to do with the GPL line (or the cache's off line): setting is the
 * settings.json switch; conf the lines so far. */
static inline int dxvk_shader_default( int setting, int official, const char *version, const char *conf,
                                       const char *option )
{
    if (!dxvk_shader_own_build( official, version )) return DXVK_SHADER_NOT_OURS;
    if (!setting) return DXVK_SHADER_OFF;
    if (low_memory_conf_sets( conf, option )) return DXVK_SHADER_CHOSEN;
    return DXVK_SHADER_ADD;
}

#endif
