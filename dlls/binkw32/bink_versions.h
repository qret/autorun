/*
 * The RAD Bink DLLs the fork's player has been checked against, and how to
 * tell which one a game has.
 *
 * The player asks RAD's DLL through its own API for what it needs of a movie
 * (BinkGetSummary: size and frame count; BinkGetRealtime: the frame RAD's
 * clock is at; the game's BINKFRAMEBUFFERS, as bink.h lays it out). The one
 * thing the API does not give is where BinkGetRects leaves its rectangles in
 * the BINK structure; with RAD's video off they would be its own stale ones,
 * so the player writes them, and needs their place. A DLL whose version is not
 * here is left to RAD as it is ([BINK] fallback reason=version).
 *
 * A version comes in once horizon-wine/tools/bink_probe.c has run RAD's DLL on
 * Windows with one of its game's movies: the summary and realtime fields, the
 * frame-buffer sets, the rectangles, the frames' YUV against FFmpeg's, and
 * each BinkCopyToBuffer surface type against bink_copy.h
 * (tests/bink_copy_rad.c).
 *
 * Nothing here needs Windows, Wine or libnx: the DLLs, the runtime and the
 * host tests share it.
 *
 * Copyright 2026 the Autorun fork
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef BINK_VERSIONS_H
#define BINK_VERSIONS_H

#include <stddef.h>

struct bink_version
{
    unsigned int file_ms, file_ls;  /* VS_FIXEDFILEINFO dwFileVersionMS, LS */
    unsigned int bits;              /* 32: binkw32.dll, 64: binkw64.dll */
    const char *name;               /* its FileVersion string */
    unsigned int num_rects_at;      /* BINK: S32 NumRects */
    unsigned int rects_at;          /* BINK: BINKRECT FrameRects[], {Left, Top, Width, Height} */
    const char *checked;
};

static const struct bink_version bink_versions[] =
{
    /* DmC: Devil May Cry: frames 1-60 of cs12_020_KatCapture
     * hash as FFmpeg's; NumRects at 0x3c, the rectangles from 0x40, written
     * whatever RAD's video does; the frame-buffer index toggles with the video
     * off as with it on. */
    { 0x00010009, 0x00630000, 32, "1.99r", 0x3c, 0x40, "DmC, bink_probe" },
};

static inline const struct bink_version *bink_version_find( unsigned int ms, unsigned int ls, unsigned int bits )
{
    size_t i;

    for (i = 0; i < sizeof(bink_versions) / sizeof(bink_versions[0]); i++)
        if (bink_versions[i].file_ms == ms && bink_versions[i].file_ls == ls && bink_versions[i].bits == bits)
            return &bink_versions[i];
    return NULL;
}

/* The file version of a module's VS_FIXEDFILEINFO, found by its signature
 * (0xfeef04bd, DWORD-aligned in the resource) in a mapped module or a file:
 * 0 if there is none. */
static inline int bink_version_scan( const unsigned char *data, size_t size, unsigned int *ms, unsigned int *ls )
{
    size_t i;

    for (i = 0; i + 16 <= size; i += 4)
    {
        if (data[i] != 0xbd || data[i + 1] != 0x04 || data[i + 2] != 0xef || data[i + 3] != 0xfe) continue;
        /* dwStrucVersion 1.0 */
        if (data[i + 4] != 0 || data[i + 5] != 0 || data[i + 6] != 1 || data[i + 7] != 0) continue;
        *ms = data[i + 8] | data[i + 9] << 8 | data[i + 10] << 16 | (unsigned int)data[i + 11] << 24;
        *ls = data[i + 12] | data[i + 13] << 8 | data[i + 14] << 16 | (unsigned int)data[i + 15] << 24;
        return 1;
    }
    return 0;
}

#endif
