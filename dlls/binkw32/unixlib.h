/*
 * binkw32.dll's and binkw64.dll's calls into the runtime
 * (horizon-wine/source/bink_unix.c).
 *
 * Every field has a fixed width and a pointer is a UINT64, so one table serves
 * both the 64-bit and the WoW64 caller (as wmadmod's does).
 */

#ifndef __WINE_BINKW32_UNIXLIB_H
#define __WINE_BINKW32_UNIXLIB_H

enum bink_call
{
    bink_call_open,
    bink_call_frame,
    bink_call_close,
    bink_call_note,
    bink_call_copy,
    bink_call_count
};

/* Why a movie stays with RAD's decoder (bink_open_params.reason). */
enum bink_reason
{
    BINK_REASON_NONE,
    BINK_REASON_OFF,         /* the player is off for this game */
    BINK_REASON_OPEN,        /* the file would not open */
    BINK_REASON_FORMAT,      /* not a Bink 1 file FFmpeg decodes */
    BINK_REASON_SIZE,        /* RAD and the file disagree on the size or the frame count */
    BINK_REASON_ALPHA,       /* the file has an alpha plane */
    BINK_REASON_MEMORY,      /* no memory for the decoder or its frames */
    BINK_REASON_THREAD,      /* no thread for the decoder */
    BINK_REASON_CODEC,       /* no decoder of the runtime's for the codec asked */
};

/* The decoder a movie is for (bink_open_params.codec): the queue, the thread
 * and the copies are the same for each (bink_player.h, bink_unix.c). */
enum bink_codec
{
    BINK_CODEC_BINK1 = 1,    /* BIK: FFmpeg (bink_ffmpeg.c) */
};

struct bink_open_params
{
    UINT64 path;         /* the file's Unix name, or 0 */
    UINT64 data;         /* BINKFROMMEMORY: the file in the game's memory, or 0 */
    UINT64 name;         /* what the game asked for, for the log */
    UINT64 handle;       /* out */
    UINT32 size;         /* of data */
    UINT32 width, height, frames;   /* RAD's BINK */
    UINT32 flags;        /* BinkOpen's */
    UINT32 reason;       /* out: enum bink_reason */
    UINT32 codec;        /* enum bink_codec */
    UINT32 pad;
};

struct bink_plane
{
    UINT64 data;
    UINT32 pitch, width, height, pad;
};

struct bink_frame_params
{
    UINT64 handle;
    struct bink_plane plane[3];   /* Y, Cr, Cb as BINKFRAMEPLANESET orders them */
    UINT32 frame;                 /* 1-based, RAD's FrameNum */
    UINT32 delivered;             /* out: the frame copied, 0 for none */
    INT32 result;                 /* out: 1 copied, 0 none ready, -1 the decoder gave up */
    UINT32 pad;
};

/* BinkCopyToBuffer(Rect): the frame's rectangle (src_*) into the game's
 * buffer at (dest_x, dest_y) in the surface type of flags (bink_copy.h). */
struct bink_copy_params
{
    UINT64 handle;
    UINT64 dest;
    UINT32 pitch, dest_height, dest_x, dest_y;
    UINT32 src_x, src_y, src_w, src_h;
    UINT32 flags;
    UINT32 frame;                 /* 1-based, RAD's FrameNum */
    UINT32 delivered;             /* out: the frame copied, 0 for none */
    INT32 result;                 /* out: as bink_frame_params' */
};

struct bink_close_params
{
    UINT64 handle;
};

struct bink_note_params
{
    UINT64 text;
};

C_ASSERT( sizeof(struct bink_open_params) == 64 );
C_ASSERT( sizeof(struct bink_copy_params) == 64 );
C_ASSERT( sizeof(struct bink_plane) == 24 );
C_ASSERT( sizeof(struct bink_frame_params) == 96 );

#endif
