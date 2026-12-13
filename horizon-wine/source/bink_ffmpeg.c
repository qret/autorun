/*
 * The fork's Bink player's Bink 1 decoder: FFmpeg's (libavcodec/bink.c,
 * libavformat/bink.c, 7.1.5, LGPL 2.1+), as a source of pictures for the
 * queue (bink_player.h) behind bink_unix.c. Its frames hash as RAD's own
 * 1.99r does (bink_versions.h) and as ffmpeg -f framemd5 does
 * (tests/check_bink_corpus.py).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "../../dlls/binkw32/unixlib.h"
#include "bink_decoder.h"

struct ff_source
{
    struct bink_source base;
    AVFormatContext *format;
    AVIOContext *io;
    AVCodecContext *codec;
    AVPacket *packet;
    AVFrame *frame, *shown;
    FILE *file;
    const uint8_t *data;
    int64_t size, pos;
    int video;
    unsigned int errors;
};

static int ff_read( void *opaque, uint8_t *buffer, int size )
{
    struct ff_source *s = opaque;
    int64_t left;

    if (s->file)
    {
        size_t got = fread( buffer, 1, (size_t)size, s->file );

        return got ? (int)got : AVERROR_EOF;
    }
    left = s->size - s->pos;
    if (left <= 0) return AVERROR_EOF;
    if (size > left) size = (int)left;
    memcpy( buffer, s->data + s->pos, (size_t)size );
    s->pos += size;
    return size;
}

static int64_t ff_seek( void *opaque, int64_t offset, int whence )
{
    struct ff_source *s = opaque;
    int64_t to;

    if (whence & AVSEEK_SIZE) return s->size;
    switch (whence & ~AVSEEK_FORCE)
    {
    case SEEK_SET: to = offset; break;
    case SEEK_CUR: to = (s->file ? (int64_t)ftello( s->file ) : s->pos) + offset; break;
    case SEEK_END: to = s->size + offset; break;
    default: return -1;
    }
    if (to < 0 || to > s->size) return -1;
    if (s->file) return fseeko( s->file, (off_t)to, SEEK_SET ) ? -1 : to;
    s->pos = to;
    return to;
}

static void ff_picture( struct ff_source *s, struct bink_picture *picture )
{
    int i;

    for (i = 0; i < 3; i++)
    {
        picture->plane[i] = s->shown->data[i];
        picture->stride[i] = s->shown->linesize[i];
    }
}

/* A frame FFmpeg refuses keeps the picture before it, under the frame's own
 * number: the frames after it still match RAD's count. */
static int ff_next( struct bink_source *base, struct bink_picture *picture )
{
    struct ff_source *s = (struct ff_source *)base;

    for (;;)
    {
        int64_t number;
        int status = av_read_frame( s->format, s->packet );

        if (status == AVERROR_EOF) return 0;
        if (status < 0) return -1;
        if (s->packet->stream_index != s->video)
        {
            av_packet_unref( s->packet );
            continue;
        }
        number = s->packet->pts + 1;
        status = avcodec_send_packet( s->codec, s->packet );
        av_packet_unref( s->packet );
        if (status >= 0) status = avcodec_receive_frame( s->codec, s->frame );
        if (status >= 0)
        {
            av_frame_unref( s->shown );
            av_frame_move_ref( s->shown, s->frame );
        }
        else
        {
            s->errors++;
            if (!s->shown->data[0]) return -1;
        }
        if (number < 1 || number > INT32_MAX) return -1;
        ff_picture( s, picture );
        return (int)number;
    }
}

static int ff_rewind( struct bink_source *base )
{
    struct ff_source *s = (struct ff_source *)base;

    if (av_seek_frame( s->format, s->video, 0, AVSEEK_FLAG_BACKWARD ) < 0) return -1;
    avcodec_flush_buffers( s->codec );
    return 0;
}

static void ff_destroy( struct bink_source *base )
{
    struct ff_source *s = (struct ff_source *)base;

    av_frame_free( &s->frame );
    av_frame_free( &s->shown );
    av_packet_free( &s->packet );
    avcodec_free_context( &s->codec );
    if (s->format) avformat_close_input( &s->format );
    if (s->io) av_freep( &s->io->buffer );
    avio_context_free( &s->io );
    if (s->file) fclose( s->file );
    free( s );
}

static struct bink_source *ff_open( const char *path, const void *data, uint32_t size,
                                    struct bink_decoder_info *info, unsigned int *reason )
{
    struct ff_source *s = calloc( 1, sizeof(*s) );
    const AVCodec *decoder;
    unsigned char *buffer;
    AVStream *stream;
    unsigned int i;

    *reason = BINK_REASON_MEMORY;
    if (!s) return NULL;
    s->base.next = ff_next;
    s->base.rewind = ff_rewind;
    s->base.destroy = ff_destroy;
    s->video = -1;
    if (path)
    {
        if (!(s->file = fopen( path, "rb" )))
        {
            *reason = BINK_REASON_OPEN;
            goto failed;
        }
        setvbuf( s->file, NULL, _IOFBF, 128 * 1024 );
        if (fseeko( s->file, 0, SEEK_END ) || (s->size = (int64_t)ftello( s->file )) <= 0 ||
            fseeko( s->file, 0, SEEK_SET ))
        {
            *reason = BINK_REASON_OPEN;
            goto failed;
        }
    }
    else
    {
        s->data = data;
        s->size = size;
    }
    if (!(buffer = av_malloc( 64 * 1024 ))) goto failed;
    if (!(s->io = avio_alloc_context( buffer, 64 * 1024, 0, s, ff_read, NULL, ff_seek )))
    {
        av_free( buffer );
        goto failed;
    }
    if (!(s->format = avformat_alloc_context())) goto failed;
    s->format->pb = s->io;
    s->format->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (avformat_open_input( &s->format, NULL, av_find_input_format( "bink" ), NULL ) < 0)
    {
        /* avformat_open_input frees the context it fails with. */
        s->format = NULL;
        *reason = BINK_REASON_FORMAT;
        goto failed;
    }
    for (i = 0; i < s->format->nb_streams; i++)
    {
        if (s->format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && s->video < 0) s->video = (int)i;
        else s->format->streams[i]->discard = AVDISCARD_ALL;
    }
    *reason = BINK_REASON_FORMAT;
    if (s->video < 0) goto failed;
    stream = s->format->streams[s->video];
    if (stream->codecpar->codec_id != AV_CODEC_ID_BINKVIDEO || stream->duration <= 0 ||
        stream->duration > INT32_MAX || !(decoder = avcodec_find_decoder( AV_CODEC_ID_BINKVIDEO )))
        goto failed;
    /* The video flags open the extradata (libavcodec/bink.c, decode_init). */
    if (stream->codecpar->extradata_size >= 4 && (stream->codecpar->extradata[2] & 0x10))
    {
        *reason = BINK_REASON_ALPHA;
        goto failed;
    }
    *reason = BINK_REASON_MEMORY;
    if (!(s->codec = avcodec_alloc_context3( decoder ))) goto failed;
    *reason = BINK_REASON_FORMAT;
    if (avcodec_parameters_to_context( s->codec, stream->codecpar ) < 0) goto failed;
    s->codec->thread_count = 1;
    s->codec->pkt_timebase = stream->time_base;
    if (avcodec_open2( s->codec, decoder, NULL ) < 0 || s->codec->pix_fmt != AV_PIX_FMT_YUV420P) goto failed;
    *reason = BINK_REASON_MEMORY;
    if (!(s->packet = av_packet_alloc()) || !(s->frame = av_frame_alloc()) || !(s->shown = av_frame_alloc()))
        goto failed;
    info->width = (unsigned int)stream->codecpar->width;
    info->height = (unsigned int)stream->codecpar->height;
    info->frames = (unsigned int)stream->duration;
    info->tracks = s->format->nb_streams - 1;
    info->rate_num = stream->avg_frame_rate.num;
    info->rate_den = stream->avg_frame_rate.den;
    *reason = BINK_REASON_NONE;
    return &s->base;
failed:
    ff_destroy( &s->base );
    return NULL;
}

static unsigned int ff_errors( struct bink_source *base )
{
    return ((struct ff_source *)base)->errors;
}

const struct bink_decoder bink_decoder_bink1 =
{
    "bink1",
    ff_open,
    ff_errors,
};
