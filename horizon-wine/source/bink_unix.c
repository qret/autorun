/*
 * Our Bink player's native half: FFmpeg's Bink 1 decoder on a thread of its
 * own, behind binkw32.dll (dlls/binkw32/main.c), which leaves RAD's DLL the
 * file, the sound, the clock and the BINK structure and takes only the
 * pictures. The queue is bink_player.h; this is the
 * FFmpeg source of its pictures, the calls the DLL makes, the core the thread
 * runs on and the [BINK] lines.
 *
 * Built into the runtime (cmake/Media.cmake) with the FFmpeg it links, on
 * the host for the tests (tests/check_bink_player.py, tests/bink_corpus.c),
 * and with BINK_PC into the Windows build of the DLL that runs the game on a
 * PC (tests/bink-pc).
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>

#ifdef BINK_PC
#include <windows.h>
typedef NTSTATUS (*unixlib_entry_t)( void *args );
extern void wine_nx_runtime_trace( const char *msg );
#define BINK_TRACE_AVAILABLE 1
#else
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "wine/unixlib.h"
extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
#define BINK_TRACE_AVAILABLE (&wine_nx_runtime_trace != NULL)
#endif
#include "../../dlls/binkw32/unixlib.h"
#include "bink_player.h"

#define BINK_PLAYERS 8
/* Six frames: four decoded ahead of the one shown, which absorb a slower
 * frame of the decoder, and the one before it, for RAD's one frame back.
 * 8.3 MB for a 1280x720 movie. */
#define BINK_SLOTS 6
#define BINK_STACK (256 * 1024)
#define BINK_STATS_NS (10ull * 1000000000u)

static void bink_log( const char *format, ... ) __attribute__((format(printf, 1, 2)));
static void bink_log( const char *format, ... )
{
    char line[400];
    va_list args;

    if (!BINK_TRACE_AVAILABLE) return;
    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

/* ---- FFmpeg as the source of pictures ---- */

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

struct ff_info
{
    unsigned int width, height, frames, tracks;
    AVRational rate;
};

static struct bink_source *ff_open( const char *path, const void *data, uint32_t size, struct ff_info *info,
                                    enum bink_reason *reason )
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
    info->rate = stream->avg_frame_rate;
    *reason = BINK_REASON_NONE;
    return &s->base;
failed:
    ff_destroy( &s->base );
    return NULL;
}

/* ---- The core the decoder runs on ---- */

struct bink_core
{
    int core;            /* -1: left where it was made (the host) */
    unsigned int moves;
#ifdef __SWITCH__
    Handle thread;
#endif
};

#ifdef __SWITCH__
/* A core of the game's other than the caller's, the highest first: Horizon
 * runs a thread where it was made and does not move it, so a decoder made by
 * the render thread would share its core and take its time again. */
static int bink_other_core( int avoid )
{
    u64 mask = 7;
    int core;

    if (R_FAILED( svcGetInfo( &mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 ) )) mask = 7;
    mask &= 7;
    for (core = 2; core >= 0; core--) if ((mask >> core) & 1 && core != avoid) return core;
    return -1;
}

static void bink_thread_start( struct bink_player *p )
{
    struct bink_core *core = p->platform;

    core->thread = threadGetCurHandle();
    if (core->core >= 0) svcSetThreadCoreMask( CUR_THREAD_HANDLE, core->core, 1u << core->core );
}

/* The balancer (thread_profile.c) moves the game's threads and does not see
 * ours: should the caller come to the decoder's core, the decoder moves. */
static void bink_follow_caller( struct bink_player *p )
{
    struct bink_core *core = p->platform;
    int here = (int)svcGetCurrentProcessorNumber(), to;

    if (here != core->core || !core->thread || (to = bink_other_core( here )) < 0) return;
    if (R_SUCCEEDED( svcSetThreadCoreMask( core->thread, to, 1u << to ) ))
    {
        core->core = to;
        core->moves++;
    }
}
#endif

/* ---- The calls ---- */

struct bink_movie
{
    struct bink_player player;
    struct bink_core core;
    char name[64];
    struct ff_info info;
    uint64_t opened, stats_at, frames_given, stats_given;
    uint64_t decode_max_ns;   /* over the movie, for [BINK] bench */
    unsigned int last_frame;
    int failure_said;
};

static pthread_mutex_t bink_movies_lock = PTHREAD_MUTEX_INITIALIZER;
static struct bink_movie *bink_movies[BINK_PLAYERS];

static const char *const bink_reasons[] =
{
    "none", "off", "open", "format", "size", "alpha", "memory", "thread",
};

static void bink_name( char *out, size_t size, const char *name )
{
    const char *base = name, *p;
    size_t i;

    if (!name)
    {
        snprintf( out, size, "<memory>" );
        return;
    }
    for (p = name; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') base = p + 1;
    for (i = 0; i + 1 < size && base[i]; i++)
        out[i] = (base[i] >= 0x20 && base[i] < 0x7f) ? base[i] : '?';
    out[i] = 0;
}

static struct bink_movie *bink_find( UINT64 handle )
{
    struct bink_movie *movie = NULL;
    unsigned int i;

    pthread_mutex_lock( &bink_movies_lock );
    for (i = 0; i < BINK_PLAYERS; i++)
        if (bink_movies[i] && (UINT64)(uintptr_t)bink_movies[i] == handle) movie = bink_movies[i];
    pthread_mutex_unlock( &bink_movies_lock );
    return movie;
}

static NTSTATUS bink_open( void *args )
{
    struct bink_open_params *params = args;
    const char *path = (const char *)(uintptr_t)params->path;
    enum bink_reason reason;
    struct bink_source *source;
    struct bink_movie *movie;
    char name[64];
    unsigned int slot;

    params->handle = 0;
    bink_name( name, sizeof(name), params->data ? NULL : (const char *)(uintptr_t)params->name );
    if (!(movie = calloc( 1, sizeof(*movie) )))
    {
        reason = BINK_REASON_MEMORY;
        goto fallback;
    }
    memcpy( movie->name, name, sizeof(name) );
    if (!(source = ff_open( params->data ? NULL : path, (const void *)(uintptr_t)params->data, params->size,
                            &movie->info, &reason )))
        goto fallback;
    if (params->width && (params->width != movie->info.width || params->height != movie->info.height ||
                          params->frames != movie->info.frames))
    {
        source->destroy( source );
        reason = BINK_REASON_SIZE;
        goto fallback;
    }
    movie->core.core = -1;
    movie->player.platform = &movie->core;
#ifdef __SWITCH__
    movie->core.core = bink_other_core( (int)svcGetCurrentProcessorNumber() );
    movie->player.thread_start = bink_thread_start;
#endif
    pthread_mutex_lock( &bink_movies_lock );
    for (slot = 0; slot < BINK_PLAYERS; slot++) if (!bink_movies[slot]) break;
    if (slot < BINK_PLAYERS) bink_movies[slot] = movie;
    pthread_mutex_unlock( &bink_movies_lock );
    if (slot == BINK_PLAYERS)
    {
        source->destroy( source );
        reason = BINK_REASON_THREAD;
        goto fallback;
    }
    if (bink_player_start( &movie->player, source, movie->info.width, movie->info.height, movie->info.frames,
                           BINK_SLOTS, BINK_STACK ))
    {
        pthread_mutex_lock( &bink_movies_lock );
        bink_movies[slot] = NULL;
        pthread_mutex_unlock( &bink_movies_lock );
        reason = BINK_REASON_THREAD;
        goto fallback;
    }
    movie->opened = movie->stats_at = bink_now_ns();
    params->handle = (UINT64)(uintptr_t)movie;
    params->reason = BINK_REASON_NONE;
    bink_log( "[BINK] open %s %ux%u %.2f frames=%u tracks=%u flags=%#x native=1 core=%d slots=%u",
              movie->name, movie->info.width, movie->info.height,
              movie->info.rate.den ? (double)movie->info.rate.num / movie->info.rate.den : 0.0,
              movie->info.frames, movie->info.tracks, (unsigned int)params->flags, movie->core.core, BINK_SLOTS );
    return STATUS_SUCCESS;

fallback:
    free( movie );
    params->reason = reason;
    bink_log( "[BINK] fallback %s reason=%s: RAD's decoder shows it", name,
              reason < sizeof(bink_reasons) / sizeof(bink_reasons[0]) ? bink_reasons[reason] : "?" );
    return STATUS_SUCCESS;
}

static void bink_stats_line( struct bink_movie *movie, int closing )
{
    struct bink_stats *st = &movie->player.stats;
    double ms = 1e-6;
    uint64_t now = bink_now_ns();

    bink_lock( &movie->player.lock );
    if (st->decode_max_ns > movie->decode_max_ns) movie->decode_max_ns = st->decode_max_ns;
    bink_log( "[BINK] %s %s frame=%u/%u given=%llu dec_avg=%.1fms dec_max=%.1fms copy_avg=%.2fms "
              "wait_avg=%.2fms wait_max=%.1fms late=%llu missed=%llu restarts=%llu skipped=%llu errors=%u "
              "core=%d moves=%u%s%s",
              closing ? "stats-end" : "stats", movie->name, movie->last_frame, movie->info.frames,
              (unsigned long long)(movie->frames_given - movie->stats_given),
              st->decoded ? st->decode_ns * ms / st->decoded : 0.0, st->decode_max_ns * ms,
              st->copies ? st->copy_ns * ms / st->copies : 0.0,
              st->copies ? st->wait_ns * ms / st->copies : 0.0, st->wait_max_ns * ms,
              (unsigned long long)st->late, (unsigned long long)st->missed, (unsigned long long)st->restarts,
              (unsigned long long)st->skipped, ((struct ff_source *)movie->player.source)->errors,
              movie->core.core, movie->core.moves,
              movie->player.failed ? " failed=" : "", movie->player.failed ? movie->player.failure : "" );
    /* Each line covers the time since the one before. */
    memset( st, 0, sizeof(*st) );
    bink_unlock( &movie->player.lock );
    movie->stats_given = movie->frames_given;
    movie->stats_at = now;
}

static NTSTATUS bink_frame( void *args )
{
    struct bink_frame_params *params = args;
    struct bink_movie *movie = bink_find( params->handle );
    struct bink_plane_out out[3];
    unsigned int i, delivered;
    /* BINKFRAMEPLANESET is Y, Cr, Cb; the queue's planes are Y, Cb, Cr. */
    static const unsigned int order[3] = { 0, 2, 1 };

    params->delivered = 0;
    if (!movie)
    {
        params->result = BINK_FAILED;
        return STATUS_INVALID_HANDLE;
    }
    for (i = 0; i < 3; i++)
    {
        const struct bink_plane *plane = &params->plane[order[i]];

        out[i].data = (uint8_t *)(uintptr_t)plane->data;
        out[i].pitch = plane->pitch;
        out[i].width = plane->width;
        out[i].height = plane->height;
    }
#ifdef __SWITCH__
    bink_follow_caller( &movie->player );
#endif
    params->result = bink_player_frame( &movie->player, params->frame, out, &delivered );
    if (params->result == BINK_FRAME)
    {
        params->delivered = delivered;
        movie->frames_given++;
    }
    movie->last_frame = params->frame;
    if (params->result == BINK_FAILED && !movie->failure_said)
    {
        movie->failure_said = 1;
        bink_log( "[BINK] fallback %s reason=%s at frame %u: the decoder gave up; the picture stays",
                  movie->name, movie->player.failure ? movie->player.failure : "?", params->frame );
    }
    if (bink_now_ns() - movie->stats_at >= BINK_STATS_NS) bink_stats_line( movie, 0 );
    return STATUS_SUCCESS;
}

static NTSTATUS bink_close( void *args )
{
    struct bink_close_params *params = args;
    struct bink_movie *movie = NULL;
    double seconds;
    unsigned int i;

    pthread_mutex_lock( &bink_movies_lock );
    for (i = 0; i < BINK_PLAYERS; i++)
    {
        if (!bink_movies[i] || (UINT64)(uintptr_t)bink_movies[i] != params->handle) continue;
        movie = bink_movies[i];
        bink_movies[i] = NULL;
    }
    pthread_mutex_unlock( &bink_movies_lock );
    if (!movie) return STATUS_INVALID_HANDLE;
    bink_stats_line( movie, 1 );
    bink_player_stop( &movie->player );
    seconds = (bink_now_ns() - movie->opened) * 1e-9;
    bink_log( "[BINK] bench %s %ux%u frames_given=%llu in %.1fs dec_max=%.1fms core=%d moves=%u",
              movie->name, movie->info.width, movie->info.height, (unsigned long long)movie->frames_given,
              seconds, movie->decode_max_ns * 1e-6, movie->core.core, movie->core.moves );
    free( movie );
    return STATUS_SUCCESS;
}

static NTSTATUS bink_note( void *args )
{
    struct bink_note_params *params = args;
    const char *text = (const char *)(uintptr_t)params->text;
    char line[200];
    size_t i;

    if (!text) return STATUS_INVALID_PARAMETER;
    for (i = 0; i + 1 < sizeof(line) && text[i]; i++)
        line[i] = (text[i] >= 0x20 && text[i] < 0x7f) ? text[i] : '?';
    line[i] = 0;
    bink_log( "[BINK] %s", line );
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_bink_unix_funcs[] =
{
    bink_open,
    bink_frame,
    bink_close,
    bink_note,
};

C_ASSERT( sizeof(wine_nx_bink_unix_funcs) / sizeof(wine_nx_bink_unix_funcs[0]) == bink_call_count );
const unsigned int wine_nx_bink_unix_count = sizeof(wine_nx_bink_unix_funcs) / sizeof(wine_nx_bink_unix_funcs[0]);
