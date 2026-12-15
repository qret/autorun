/*
 * The graphics release a game's pipelines are recorded under
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * A pipeline is recorded as the DXVK or VKD3D-Proton that made it gave it to
 * the driver, so another release is another file: the runtime names it when
 * the game starts (runtime_create_process_params), and the launcher's
 * prebuild must name the same before it, from the same choice -- the
 * release the runtime resolved, not the one the settings ask for.
 *   VKD3D-Proton (Direct3D 12)  "vkd3d-proton-" + its version, "bundled" if none
 *   DXVK                        its version: "2.7.1", "3.1.1-autorun", "3.1.1-carafe-autorun"
 *   Sarek, GPLAsync             "Sarek-1.14.1", "GPLAsync-2.6.2"; "-bundled" if no version
 * Wine's own Direct3D draws through OpenGL: no tag, nothing recorded.
 */

#ifndef PIPELINE_TAG_H
#define PIPELINE_TAG_H

#include <stdio.h>
#include <string.h>

/* vkd3d: the game draws through Direct3D 12. dxvk_source: "DXVK", "Sarek",
 * "GPLAsync". Returns 1, or 0 when the tag does not fit in size. */
static inline int pipeline_tag_make( char *out, size_t size, int vkd3d, const char *dxvk_source,
                                     const char *dxvk_version, const char *vkd3d_version )
{
    int len;

    if (vkd3d)
        len = snprintf( out, size, "vkd3d-proton-%s", vkd3d_version[0] ? vkd3d_version : "bundled" );
    else if (!strcmp( dxvk_source, "DXVK" ))
        len = snprintf( out, size, "%s", dxvk_version[0] ? dxvk_version : "dxvk-bundled" );
    else
        len = snprintf( out, size, "%s-%s", dxvk_source, dxvk_version[0] ? dxvk_version : "bundled" );
    if (len < 0 || (size_t)len >= size)
    {
        if (size) out[0] = 0;
        return 0;
    }
    return 1;
}

#endif /* PIPELINE_TAG_H */
