/*
 * The part of binkw32.dll and binkw64.dll between RAD's DLL and the runtime's
 * decoder (main.c). Nothing here calls Windows, RAD or the runtime but through
 * the table in struct bink_hybrid, so the host test
 * (horizon-wine/tests/bink_player.c) runs it against a RAD of its own.
 *
 * A movie is RAD's until the game shows how it takes the pictures:
 *  - into frame buffers of its own (BinkOpen with BINKNOFRAMEBUFFERS, then
 *    BinkRegisterFrameBuffers): from there RAD's video is off and each
 *    BinkDoFrame puts our frame into the set RAD's toggle names (FrameNum,
 *    which RAD 1.99r goes on toggling with its video off); a frame not ready
 *    leaves FrameNum on the set ours was given to, never RAD's empty one;
 *  - through BinkCopyToBuffer(Rect) from RAD's buffers: at the first copy of a
 *    surface type the runtime converts (bink_copy.h), RAD copies that frame,
 *    its video goes off, and every copy after is ours.
 * BinkGetRects then says what is new: one rectangle, the whole frame, when a
 * frame came, none when none did, written where the version puts them
 * (bink_versions.h); with RAD's video off its own would be stale.
 *
 * What a movie is, RAD says through its API: BinkGetSummary (width, height,
 * frames) and BinkGetRealtime (the frame its clock is at). A version of RAD's
 * DLL not in bink_versions.h, a movie with alpha (the runtime's decoder
 * says), a game's own buffers not laid out as bink.h's, a first copy of
 * another kind: RAD's, as before.
 *
 * Copyright 2026 the Autorun fork
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_BINKW32_HYBRID_H
#define __WINE_BINKW32_HYBRID_H

#include "bink_versions.h"
#include "bink_copy.h"

/* BinkOpen's flags (bink.h 1.9x) */
#define BINK_ALPHA          0x00100000
#define BINK_NOFRAMEBUFFERS 0x00000400
#define BINK_FROMMEMORY     0x04000000

/* BINKSUMMARY's U32 fields RAD 1.99r fills (124 bytes; bink_probe). */
#define BINK_SUMMARY_WIDTH  0
#define BINK_SUMMARY_HEIGHT 1
#define BINK_SUMMARY_FRAMES 8
#define BINK_SUMMARY_WORDS  128

struct bink_buffer_plane
{
    INT32 Allocate;
    void *Buffer;
    UINT32 BufferPitch;
};

struct bink_frame_planes
{
    struct bink_buffer_plane YPlane, cRPlane, cBPlane, APlane;
};

struct bink_framebuffers
{
    INT32 TotalFrames;
    UINT32 YABufferWidth, YABufferHeight, cRcBBufferWidth, cRcBBufferHeight;
    UINT32 FrameNum;
    struct bink_frame_planes Frames[2];
};

struct bink_rect
{
    INT32 Left, Top, Width, Height;
};

#define BINK_HYBRID_MOVIES 8

enum bink_mode
{
    BINK_MODE_RAD,               /* RAD's, all of it */
    BINK_MODE_BUFFERS_WAIT,      /* opened, the game's buffers not registered yet */
    BINK_MODE_BUFFERS,           /* our frames into the game's buffers */
    BINK_MODE_COPY_WAIT,         /* opened, no copy yet */
    BINK_MODE_COPY,              /* our frames through BinkCopyToBuffer */
};

struct bink_hybrid_movie
{
    void *bink;
    UINT64 handle;                       /* the runtime's; 0 while it opens */
    enum bink_mode mode;
    struct bink_framebuffers *buffers;   /* the game's, as RAD keeps them */
    UINT32 width, height, frames;
    int fresh;                           /* a frame since BinkGetRects */
    int shown;                           /* the set our last frame went to, -1 for none */
    UINT32 frame;                        /* the copy mode's last frame */
    int said;                            /* a copy of another kind, said once */
    void *alpha_done[2];                 /* an A plane filled already */
};

struct bink_hybrid
{
    void *self;
    int native;                          /* the runtime's half answered */
    const struct bink_version *version;  /* RAD's DLL, if checked */
    void *(WINAPI *open)( const char *name, UINT32 flags );
    INT32 (*video_off)( void *bink );
    void (*summary)( void *bink, UINT32 *words );   /* BinkGetSummary into BINK_SUMMARY_WORDS */
    UINT32 (*frame_num)( void *bink );               /* BinkGetRealtime's FrameNum */
    int (*call)( unsigned int code, void *params );
    char *(*unix_name)( const char *name, char *why, size_t size );  /* NULL: why says, for the log */
    void (*free_name)( char *name );
    void (*lock)( void );
    void (*unlock)( void );
    void (*note)( const char *format, ... );
    struct bink_hybrid_movie movies[BINK_HYBRID_MOVIES];
};

/* Called locked. */
static struct bink_hybrid_movie *bink_hybrid_find( struct bink_hybrid *h, void *bink )
{
    unsigned int i;

    if (!bink) return NULL;
    for (i = 0; i < BINK_HYBRID_MOVIES; i++)
        if (h->movies[i].bink == bink && h->movies[i].handle) return &h->movies[i];
    return NULL;
}

/* The movie is RAD's from here: the runtime's decoder closed. Called
 * unlocked; RAD's video is still on. */
static void bink_hybrid_drop( struct bink_hybrid *h, void *bink, const char *why )
{
    struct bink_close_params params = { 0 };
    struct bink_hybrid_movie *movie;

    h->lock();
    if ((movie = bink_hybrid_find( h, bink )))
    {
        params.handle = movie->handle;
        movie->bink = NULL;
        movie->handle = 0;
    }
    h->unlock();
    if (!params.handle) return;
    h->call( bink_call_close, &params );
    h->note( "fallback reason=%s: RAD's decoder shows the movie", why );
}

static void *bink_hybrid_open( struct bink_hybrid *h, const char *name, UINT32 flags )
{
    void *bink = h->open( name, flags );
    const char *shown = (flags & BINK_FROMMEMORY) ? "<memory>" : name;
    UINT32 summary[BINK_SUMMARY_WORDS];
    struct bink_open_params params;
    struct bink_hybrid_movie *movie = NULL;
    char *unix_name = NULL, why[400];
    unsigned int i;

    if (!bink || !h->native || !h->version) return bink;
    memset( summary, 0, sizeof(summary) );
    h->summary( bink, summary );
    memset( &params, 0, sizeof(params) );
    if (flags & BINK_FROMMEMORY)
    {
        /* The header says the file's size, less its first 8 bytes. */
        UINT32 rest = ((const UINT32 *)name)[1];

        if (rest > 0x7fffff00u) return bink;
        params.data = (UINT_PTR)name;
        params.size = rest + 8;
    }
    else
    {
        why[0] = 0;
        if (!(unix_name = h->unix_name( name, why, sizeof(why) )))
        {
            h->note( "fallback %s reason=path%s: RAD's decoder shows it", shown, why );
            return bink;
        }
        params.path = (UINT_PTR)unix_name;
        params.name = (UINT_PTR)name;
    }
    params.width = summary[BINK_SUMMARY_WIDTH];
    params.height = summary[BINK_SUMMARY_HEIGHT];
    params.frames = summary[BINK_SUMMARY_FRAMES];
    params.flags = flags;
    params.codec = BINK_CODEC_BINK1;

    h->lock();
    for (i = 0; i < BINK_HYBRID_MOVIES; i++)
    {
        if (h->movies[i].bink) continue;
        movie = &h->movies[i];
        memset( movie, 0, sizeof(*movie) );
        movie->bink = bink;
        break;
    }
    h->unlock();
    if (!movie)
    {
        h->note( "fallback %s reason=movies: %u open already", shown, BINK_HYBRID_MOVIES );
        if (unix_name) h->free_name( unix_name );
        return bink;
    }
    /* never into the runtime under the lock: its call waits for frames */
    if (h->call( bink_call_open, &params ) || !params.handle)
    {
        /* the runtime said why ([BINK] fallback) */
        h->lock();
        movie->bink = NULL;
        h->unlock();
        if (unix_name) h->free_name( unix_name );
        return bink;
    }
    if (unix_name) h->free_name( unix_name );
    h->lock();
    movie->width = params.width;
    movie->height = params.height;
    movie->frames = params.frames;
    movie->shown = -1;
    movie->mode = (flags & BINK_NOFRAMEBUFFERS) ? BINK_MODE_BUFFERS_WAIT : BINK_MODE_COPY_WAIT;
    movie->handle = params.handle;
    h->unlock();
    return bink;
}

/* The game's buffers, as bink.h lays them out: one or two sets of Y, Cr and
 * Cb at least the movie's size. */
static int bink_hybrid_buffers_ok( const struct bink_hybrid_movie *movie, const struct bink_framebuffers *fb )
{
    int i;

    if (!fb || fb->TotalFrames < 1 || fb->TotalFrames > 2) return 0;
    if (fb->YABufferWidth < movie->width || fb->YABufferHeight < movie->height ||
        fb->cRcBBufferWidth < (movie->width + 1) / 2 || fb->cRcBBufferHeight < (movie->height + 1) / 2)
        return 0;
    for (i = 0; i < fb->TotalFrames; i++)
    {
        const struct bink_frame_planes *set = &fb->Frames[i];

        if (!set->YPlane.Buffer || !set->cRPlane.Buffer || !set->cBPlane.Buffer ||
            set->YPlane.BufferPitch < fb->YABufferWidth || set->cRPlane.BufferPitch < fb->cRcBBufferWidth ||
            set->cBPlane.BufferPitch < fb->cRcBBufferWidth)
            return 0;
    }
    return 1;
}

/* After RAD's BinkRegisterFrameBuffers: ours from here, RAD's video off. */
static void bink_hybrid_buffers( struct bink_hybrid *h, void *bink, struct bink_framebuffers *buffers )
{
    struct bink_hybrid_movie *movie;
    int take = 0, drop = 0;

    h->lock();
    if ((movie = bink_hybrid_find( h, bink )) &&
        (movie->mode == BINK_MODE_BUFFERS_WAIT || movie->mode == BINK_MODE_BUFFERS))
    {
        if (bink_hybrid_buffers_ok( movie, buffers ))
        {
            take = movie->mode == BINK_MODE_BUFFERS_WAIT;
            movie->buffers = buffers;
            movie->mode = BINK_MODE_BUFFERS;
            movie->shown = -1;
            movie->alpha_done[0] = movie->alpha_done[1] = NULL;
        }
        /* RAD's video still on: it is RAD's from here; once off, the game's
         * new buffers would hold nothing, so ours go on into the old */
        else drop = movie->mode == BINK_MODE_BUFFERS_WAIT;
    }
    h->unlock();
    if (take) h->video_off( bink );
    else if (drop) bink_hybrid_drop( h, bink, "buffers" );
}

/* After RAD's BinkDoFrame: the frame its clock is at. */
static void bink_hybrid_frame( struct bink_hybrid *h, void *bink )
{
    struct bink_hybrid_movie *movie;
    struct bink_frame_params params;
    struct bink_framebuffers *fb;
    const struct bink_frame_planes *set;
    void *alpha_done;
    UINT32 n;
    int index;

    h->lock();
    movie = bink_hybrid_find( h, bink );
    if (!movie || (movie->mode != BINK_MODE_BUFFERS && movie->mode != BINK_MODE_COPY))
    {
        h->unlock();
        return;
    }
    h->unlock();
    n = h->frame_num( bink );
    h->lock();
    if (!(movie = bink_hybrid_find( h, bink )))
    {
        h->unlock();
        return;
    }
    if (movie->mode == BINK_MODE_COPY)
    {
        /* the copy takes it; GetRects says there is one */
        if (n != movie->frame) movie->fresh = 1;
        movie->frame = n;
        h->unlock();
        return;
    }
    fb = movie->buffers;
    /* the set RAD's toggle names (FrameNum after its BinkDoFrame) */
    index = fb->TotalFrames == 2 && fb->FrameNum == 1 ? 1 : 0;
    set = &fb->Frames[index];
    memset( &params, 0, sizeof(params) );
    params.handle = movie->handle;
    params.plane[0].data = (UINT_PTR)set->YPlane.Buffer;
    params.plane[0].pitch = set->YPlane.BufferPitch;
    params.plane[0].width = fb->YABufferWidth;
    params.plane[0].height = fb->YABufferHeight;
    params.plane[1].data = (UINT_PTR)set->cRPlane.Buffer;
    params.plane[1].pitch = set->cRPlane.BufferPitch;
    params.plane[1].width = fb->cRcBBufferWidth;
    params.plane[1].height = fb->cRcBBufferHeight;
    params.plane[2].data = (UINT_PTR)set->cBPlane.Buffer;
    params.plane[2].pitch = set->cBPlane.BufferPitch;
    params.plane[2].width = fb->cRcBBufferWidth;
    params.plane[2].height = fb->cRcBBufferHeight;
    params.frame = n;
    alpha_done = movie->alpha_done[index];
    h->unlock();
    if (h->call( bink_call_frame, &params )) params.result = -1;
    /* A movie without alpha in buffers the game made with one: opaque, as
     * RAD leaves it for a movie it decodes without its alpha plane. */
    if (params.result == 1 && set->APlane.Allocate && set->APlane.Buffer && alpha_done != set->APlane.Buffer &&
        set->APlane.BufferPitch >= fb->YABufferWidth)
    {
        UINT32 y;

        for (y = 0; y < fb->YABufferHeight; y++)
            memset( (char *)set->APlane.Buffer + (size_t)y * set->APlane.BufferPitch, 0xff, fb->YABufferWidth );
    }
    h->lock();
    if ((movie = bink_hybrid_find( h, bink )) && movie->buffers == fb)
    {
        if (params.result == 1)
        {
            fb->FrameNum = index;
            movie->shown = index;
            movie->fresh = 1;
            movie->alpha_done[index] = set->APlane.Buffer;
        }
        /* RAD's set holds nothing of ours: the game goes on with the last
         * frame we gave */
        else if (movie->shown >= 0) fb->FrameNum = movie->shown;
    }
    h->unlock();
}

/* BinkGetRects, with RAD's answer: ours for a movie whose video is ours. */
static INT32 bink_hybrid_rects( struct bink_hybrid *h, void *bink, INT32 rad )
{
    struct bink_hybrid_movie *movie;
    unsigned char *fields = bink;
    INT32 count;

    h->lock();
    if (!(movie = bink_hybrid_find( h, bink )) || (movie->mode != BINK_MODE_BUFFERS && movie->mode != BINK_MODE_COPY))
    {
        h->unlock();
        return rad;
    }
    count = movie->fresh ? 1 : 0;
    movie->fresh = 0;
    if (count)
    {
        struct bink_rect rect = { 0, 0, (INT32)movie->width, (INT32)movie->height };

        memcpy( fields + h->version->rects_at, &rect, sizeof(rect) );
    }
    memcpy( fields + h->version->num_rects_at, &count, sizeof(count) );
    h->unlock();
    return count;
}

enum bink_copy_answer
{
    BINK_COPY_RAD,       /* RAD's copy, as before */
    BINK_COPY_TAKE,      /* RAD's copy of this frame, then ours (bink_hybrid_copy_taken) */
    BINK_COPY_DONE,      /* ours, done */
};

/* BinkCopyToBuffer (src_w, src_h 0: the whole frame) and BinkCopyToBufferRect. */
static enum bink_copy_answer bink_hybrid_copy( struct bink_hybrid *h, void *bink, void *dest, INT32 pitch,
                                               UINT32 dest_height, UINT32 dest_x, UINT32 dest_y, UINT32 src_x,
                                               UINT32 src_y, UINT32 src_w, UINT32 src_h, UINT32 flags )
{
    struct bink_hybrid_movie *movie;
    struct bink_copy_params params;
    int supported = pitch > 0 && bink_copy_supported( flags );
    enum bink_mode mode;

    h->lock();
    if (!(movie = bink_hybrid_find( h, bink )) || (movie->mode != BINK_MODE_COPY_WAIT && movie->mode != BINK_MODE_COPY))
    {
        h->unlock();
        return BINK_COPY_RAD;
    }
    mode = movie->mode;
    if (mode == BINK_MODE_COPY && !supported)
    {
        /* RAD's video is off: there is nothing of its to copy */
        int said = movie->said;

        movie->said = 1;
        h->unlock();
        if (!said) h->note( "copy flags=%#x pitch=%d not taken: the buffer keeps what it had", flags, pitch );
        return BINK_COPY_DONE;
    }
    if (mode == BINK_MODE_COPY_WAIT)
    {
        h->unlock();
        if (supported) return BINK_COPY_TAKE;
        h->note( "copy flags=%#x pitch=%d is RAD's kind only", flags, pitch );
        bink_hybrid_drop( h, bink, "copy" );
        return BINK_COPY_RAD;
    }
    memset( &params, 0, sizeof(params) );
    params.handle = movie->handle;
    params.dest = (UINT_PTR)dest;
    params.pitch = (UINT32)pitch;
    params.dest_height = dest_height;
    params.dest_x = dest_x;
    params.dest_y = dest_y;
    params.src_x = src_x;
    params.src_y = src_y;
    params.src_w = src_w ? src_w : movie->width;
    params.src_h = src_h ? src_h : movie->height;
    params.flags = flags;
    params.frame = movie->frame;
    h->unlock();
    h->call( bink_call_copy, &params );
    return BINK_COPY_DONE;
}

/* RAD copied the frame its video decoded: the next ones are ours. */
static void bink_hybrid_copy_taken( struct bink_hybrid *h, void *bink )
{
    struct bink_hybrid_movie *movie;
    UINT32 n = h->frame_num( bink );
    int take = 0;

    h->lock();
    if ((movie = bink_hybrid_find( h, bink )) && movie->mode == BINK_MODE_COPY_WAIT)
    {
        movie->mode = BINK_MODE_COPY;
        movie->frame = n;
        take = 1;
    }
    h->unlock();
    if (take) h->video_off( bink );
}

static void bink_hybrid_close( struct bink_hybrid *h, void *bink )
{
    struct bink_close_params params = { 0 };
    struct bink_hybrid_movie *movie;

    h->lock();
    if ((movie = bink_hybrid_find( h, bink )))
    {
        params.handle = movie->handle;
        movie->bink = NULL;
        movie->handle = 0;
    }
    h->unlock();
    if (params.handle) h->call( bink_call_close, &params );
}

#endif
