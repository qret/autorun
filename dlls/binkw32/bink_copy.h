/*
 * BinkCopyToBuffer and BinkCopyToBufferRect done by the fork's player: a
 * decoded YUV 4:2:0 frame into the game's buffer in the surface type it asks
 * for. hybrid.h asks bink_copy_supported whether a copy is one it can take;
 * the runtime converts (source/bink_unix.c, bink_copy).
 *
 * What RAD's DLL 1.99r writes, from bink_probe (bink_versions.h): BT.601
 * limited range with each chroma sample over its 2x2 pixels, within 3 of
 * this per channel (24 and 32 bits; RAD dithers the 16-bit types in a 4x4
 * pattern, these truncate, within two steps of their bits);
 * the fourth byte of the 32-bit types 0 for a movie without alpha, 32A and
 * 32RA too; BinkCopyToBufferRect puts the source rectangle at destx, desty;
 * YV12 is Y at the pitch, then V and U at half of it, each under the one
 * before; RAD clips to nothing (a copy past the buffer is the game's), this
 * does, to pitch and height.
 *
 * Copyright 2026 the Autorun fork
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef BINK_COPY_H
#define BINK_COPY_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* bink.h's BINKSURFACE* (the low four bits) and BINKCOPYALL. */
#define BINK_SURFACE_MASK 15u
#define BINK_SURFACE_24   1u
#define BINK_SURFACE_24R  2u
#define BINK_SURFACE_32   3u
#define BINK_SURFACE_32R  4u
#define BINK_SURFACE_32A  5u
#define BINK_SURFACE_32RA 6u
#define BINK_SURFACE_5551 8u
#define BINK_SURFACE_555  9u
#define BINK_SURFACE_565  10u
#define BINK_SURFACE_YV12 15u
#define BINK_COPY_ALL     0x80000000u

/* Bytes per pixel of a type taken, 0 for one that is not (the palette, 4444,
 * 655, 664, YUY2, UYVY: RAD's own), or any other flag (scaling, grey,
 * interlacing): those stay RAD's. YV12: the Y plane's. */
static inline unsigned int bink_copy_supported( uint32_t flags )
{
    if (flags & ~(BINK_SURFACE_MASK | BINK_COPY_ALL)) return 0;
    switch (flags & BINK_SURFACE_MASK)
    {
    case BINK_SURFACE_24: case BINK_SURFACE_24R: return 3;
    case BINK_SURFACE_32: case BINK_SURFACE_32R: case BINK_SURFACE_32A: case BINK_SURFACE_32RA: return 4;
    case BINK_SURFACE_5551: case BINK_SURFACE_555: case BINK_SURFACE_565: return 2;
    case BINK_SURFACE_YV12: return 1;
    }
    return 0;
}

struct bink_copy_frame
{
    const uint8_t *plane[3];   /* Y, Cb (U), Cr (V) */
    size_t stride[3];
    unsigned int width, height;
};

static inline uint8_t bink_clamp8( int v )
{
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/* BT.601, limited range, 8.8 fixed point. */
static inline void bink_rgb( int y, int u, int v, uint8_t *r, uint8_t *g, uint8_t *b )
{
    int c = 298 * (y - 16) + 128, d = u - 128, e = v - 128;

    *r = bink_clamp8( (c + 409 * e) >> 8 );
    *g = bink_clamp8( (c - 100 * d - 208 * e) >> 8 );
    *b = bink_clamp8( (c + 516 * d) >> 8 );
}

/* The source rectangle (sx, sy, sw, sh) of the frame at (dx, dy) of the
 * buffer, clipped to the frame, the pitch and the height. 0, or -1 for a type
 * not taken. */
static inline int bink_copy( const struct bink_copy_frame *f, unsigned int sx, unsigned int sy, unsigned int sw,
                             unsigned int sh, uint8_t *dest, size_t pitch, unsigned int dest_height, unsigned int dx,
                             unsigned int dy, uint32_t flags )
{
    unsigned int type = flags & BINK_SURFACE_MASK, bpp = bink_copy_supported( flags ), x, y;

    if (!bpp || !dest) return -1;
    /* YV12's chroma is one sample to 2x2 pixels: from an even place to one. */
    if (type == BINK_SURFACE_YV12) { sx &= ~1u; sy &= ~1u; dx &= ~1u; dy &= ~1u; }
    if (sx >= f->width || sy >= f->height) return 0;
    if (sw > f->width - sx) sw = f->width - sx;
    if (sh > f->height - sy) sh = f->height - sy;
    if (dy >= dest_height || (size_t)dx * bpp >= pitch) return 0;
    if (sh > dest_height - dy) sh = dest_height - dy;
    if ((size_t)sw * bpp > pitch - (size_t)dx * bpp) sw = (unsigned int)((pitch - (size_t)dx * bpp) / bpp);

    if (type == BINK_SURFACE_YV12)
    {
        /* Y, then V and U at half the pitch, each under the one before. The
         * chroma planes hold half the rows, rounded down: a game sizes the
         * buffer pitch * height * 3 / 2, and an odd height rounded up would
         * write a row of U past it. */
        size_t cpitch = pitch / 2, cw = (sw + 1) / 2;
        unsigned int crows = dest_height / 2, ch = (sh + 1) / 2;
        uint8_t *vplane = dest + pitch * dest_height, *uplane = vplane + cpitch * crows;

        if (cw > cpitch - dx / 2) cw = cpitch > dx / 2 ? cpitch - dx / 2 : 0;
        for (y = 0; y < sh; y++)
            memcpy( dest + (size_t)(dy + y) * pitch + dx, f->plane[0] + (size_t)(sy + y) * f->stride[0] + sx, sw );
        for (y = 0; y < ch && dy / 2 + y < crows; y++)
        {
            size_t at = (size_t)(dy / 2 + y) * cpitch + dx / 2;

            memcpy( vplane + at, f->plane[2] + (size_t)(sy / 2 + y) * f->stride[2] + sx / 2, cw );
            memcpy( uplane + at, f->plane[1] + (size_t)(sy / 2 + y) * f->stride[1] + sx / 2, cw );
        }
        return 0;
    }
    for (y = 0; y < sh; y++)
    {
        const uint8_t *py = f->plane[0] + (size_t)(sy + y) * f->stride[0];
        const uint8_t *pu = f->plane[1] + (size_t)((sy + y) / 2) * f->stride[1];
        const uint8_t *pv = f->plane[2] + (size_t)((sy + y) / 2) * f->stride[2];
        uint8_t *out = dest + (size_t)(dy + y) * pitch + (size_t)dx * bpp;

        for (x = 0; x < sw; x++, out += bpp)
        {
            unsigned int px = sx + x;
            uint8_t r, g, b;

            bink_rgb( py[px], pu[px / 2], pv[px / 2], &r, &g, &b );
            switch (type)
            {
            case BINK_SURFACE_24: out[0] = b; out[1] = g; out[2] = r; break;
            case BINK_SURFACE_24R: out[0] = r; out[1] = g; out[2] = b; break;
            case BINK_SURFACE_32: case BINK_SURFACE_32A: out[0] = b; out[1] = g; out[2] = r; out[3] = 0; break;
            case BINK_SURFACE_32R: case BINK_SURFACE_32RA: out[0] = r; out[1] = g; out[2] = b; out[3] = 0; break;
            case BINK_SURFACE_565:
            {
                unsigned int v = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
                out[0] = (uint8_t)v; out[1] = (uint8_t)(v >> 8);
                break;
            }
            default:   /* 555 and 5551, the top bit 0 as RAD's */
            {
                unsigned int v = (r >> 3) << 10 | (g >> 3) << 5 | b >> 3;
                out[0] = (uint8_t)v; out[1] = (uint8_t)(v >> 8);
                break;
            }
            }
        }
    }
    return 0;
}

#endif
