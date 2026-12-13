/*
 * A decoder of the fork's Bink player: what bink_unix.c (the calls, the
 * thread, the copies, the [BINK] lines) needs of one. Each codec of
 * dlls/binkw32/unixlib.h (enum bink_codec) has one; Bink 1 is FFmpeg's
 * (bink_ffmpeg.c). A Bink 2 decoder would be another, behind the same calls
 * and the same hybrid DLL.
 */

#ifndef BINK_DECODER_H
#define BINK_DECODER_H

#include <stdint.h>
#include "bink_player.h"

struct bink_decoder_info
{
    unsigned int width, height, frames, tracks;
    int rate_num, rate_den;
};

struct bink_decoder
{
    const char *name;
    /* The file by its Unix name, or in memory: NULL with *reason (enum
     * bink_reason) set when it is not one this decoder takes. */
    struct bink_source *(*open)( const char *path, const void *data, uint32_t size, struct bink_decoder_info *info,
                                 unsigned int *reason );
    /* Frames it could not decode and showed the one before for. */
    unsigned int (*errors)( struct bink_source *source );
};

extern const struct bink_decoder bink_decoder_bink1;

#endif
