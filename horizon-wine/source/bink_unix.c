/*
 * Our Bink player's native half: a decoder on a thread of its own, behind
 * binkw32.dll and binkw64.dll (dlls/binkw32/main.c), which leave RAD's DLL
 * the file, the sound, the clock and the BINK structure and take only the
 * pictures. The queue is bink_player.h, the
 * decoders bink_decoder.h (Bink 1: bink_ffmpeg.c); this is the calls the DLLs
 * make, the copies into the game's buffers (bink_copy.h for
 * BinkCopyToBuffer), the core the thread runs on and the [BINK] lines, the
 * same for every decoder.
 *
 * Built into the runtime (cmake/Media.cmake) with the FFmpeg it links, and on
 * the host for the tests (tests/check_bink_corpus.py, tests/bink_corpus.c).
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "wine/unixlib.h"
#include "../../dlls/binkw32/unixlib.h"
#include "../../dlls/binkw32/bink_copy.h"
#include "bink_decoder.h"

extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
#define BINK_TRACE_AVAILABLE (&wine_nx_runtime_trace != NULL)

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
    char line[640];
    va_list args;

    if (!BINK_TRACE_AVAILABLE) return;
    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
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
    const struct bink_decoder *decoder;
    char name[64];
    struct bink_decoder_info info;
    /* BinkCopyToBuffer: the frame last given, converted from here */
    uint8_t *copy_planes;
    struct bink_copy_frame copy;
    unsigned int copy_frame;
    uint64_t opened, stats_at, frames_given, stats_given;
    uint64_t decode_max_ns;   /* over the movie, for [BINK] bench */
    unsigned int last_frame;
    int failure_said;
    /* Calls on it now (bink_find .. bink_put): BinkClose waits them out
     * before it frees the movie, as a game may close on another thread. */
    unsigned int users;
};

static pthread_mutex_t bink_movies_lock = PTHREAD_MUTEX_INITIALIZER;
static struct bink_movie *bink_movies[BINK_PLAYERS];

static const char *const bink_reasons[] =
{
    "none", "off", "open", "format", "size", "alpha", "memory", "thread", "codec",
};

static const struct bink_decoder *bink_decoder_for( unsigned int codec )
{
    switch (codec)
    {
    case BINK_CODEC_BINK1: return &bink_decoder_bink1;
    }
    return NULL;
}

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
    if (movie) __atomic_add_fetch( &movie->users, 1, __ATOMIC_ACQUIRE );
    pthread_mutex_unlock( &bink_movies_lock );
    return movie;
}

static void bink_put( struct bink_movie *movie )
{
    __atomic_sub_fetch( &movie->users, 1, __ATOMIC_RELEASE );
}

static NTSTATUS bink_open( void *args )
{
    struct bink_open_params *params = args;
    const char *path = (const char *)(uintptr_t)params->path;
    unsigned int reason;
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
    if (!(movie->decoder = bink_decoder_for( params->codec )))
    {
        reason = BINK_REASON_CODEC;
        goto fallback;
    }
    if (!(source = movie->decoder->open( params->data ? NULL : path, (const void *)(uintptr_t)params->data,
                                         params->size, &movie->info, &reason )))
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
    bink_log( "[BINK] open %s %s %ux%u %.2f frames=%u tracks=%u flags=%#x native=1 core=%d slots=%u",
              movie->name, movie->decoder->name, movie->info.width, movie->info.height,
              movie->info.rate_den ? (double)movie->info.rate_num / movie->info.rate_den : 0.0,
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
              (unsigned long long)st->skipped, movie->decoder->errors( movie->player.source ),
              movie->core.core, movie->core.moves,
              movie->player.failed ? " failed=" : "", movie->player.failed ? movie->player.failure : "" );
    /* Each line covers the time since the one before. */
    memset( st, 0, sizeof(*st) );
    bink_unlock( &movie->player.lock );
    movie->stats_given = movie->frames_given;
    movie->stats_at = now;
}

/* Frame n into out, as the queue gives it, with what goes with each frame
 * given: the decoder's core, the failure line, the stats line. */
static int bink_give( struct bink_movie *movie, unsigned int n, const struct bink_plane_out out[3],
                      unsigned int *delivered )
{
    int result;

    *delivered = 0;
#ifdef __SWITCH__
    bink_follow_caller( &movie->player );
#endif
    result = bink_player_frame( &movie->player, n, out, delivered );
    if (result == BINK_FRAME) movie->frames_given++;
    movie->last_frame = n;
    if (result == BINK_FAILED && !movie->failure_said)
    {
        movie->failure_said = 1;
        bink_log( "[BINK] fallback %s reason=%s at frame %u: the decoder gave up; the picture stays",
                  movie->name, movie->player.failure ? movie->player.failure : "?", n );
    }
    if (bink_now_ns() - movie->stats_at >= BINK_STATS_NS) bink_stats_line( movie, 0 );
    return result;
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
    params->result = bink_give( movie, params->frame, out, &delivered );
    params->delivered = delivered;
    bink_put( movie );
    return STATUS_SUCCESS;
}

/* BinkCopyToBuffer(Rect): the frame into planes of the movie's own, then
 * converted into the game's buffer; with none newer there in time, the one
 * before again, as the game's buffer may hold nothing of it (a texture
 * locked with DISCARD). */
static NTSTATUS bink_copy_call( void *args )
{
    struct bink_copy_params *params = args;
    struct bink_movie *movie = bink_find( params->handle );
    struct bink_plane_out out[3];
    unsigned int i, delivered, w, h, cw, ch;

    params->delivered = 0;
    if (!movie)
    {
        params->result = BINK_FAILED;
        return STATUS_INVALID_HANDLE;
    }
    w = movie->info.width;
    h = movie->info.height;
    cw = (w + 1) / 2;
    ch = (h + 1) / 2;
    if (!movie->copy_planes)
    {
        if (!(movie->copy_planes = malloc( (size_t)w * h + 2 * (size_t)cw * ch )))
        {
            params->result = BINK_FAILED;
            bink_put( movie );
            return STATUS_SUCCESS;
        }
        movie->copy.plane[0] = movie->copy_planes;
        movie->copy.plane[1] = movie->copy_planes + (size_t)w * h;
        movie->copy.plane[2] = movie->copy_planes + (size_t)w * h + (size_t)cw * ch;
        movie->copy.stride[0] = w;
        movie->copy.stride[1] = movie->copy.stride[2] = cw;
        movie->copy.width = w;
        movie->copy.height = h;
    }
    for (i = 0; i < 3; i++)
    {
        out[i].data = (uint8_t *)movie->copy.plane[i];
        out[i].pitch = (unsigned int)movie->copy.stride[i];
        out[i].width = i ? cw : w;
        out[i].height = i ? ch : h;
    }
    params->result = bink_give( movie, params->frame, out, &delivered );
    if (params->result == BINK_FRAME) movie->copy_frame = delivered;
    params->delivered = delivered;
    if (movie->copy_frame && bink_copy( &movie->copy, params->src_x, params->src_y, params->src_w, params->src_h,
                                        (uint8_t *)(uintptr_t)params->dest, params->pitch, params->dest_height,
                                        params->dest_x, params->dest_y, params->flags ))
        params->result = BINK_FAILED;
    bink_put( movie );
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
    /* Out of the table, so no new call finds it; the ones under way end. */
    while (__atomic_load_n( &movie->users, __ATOMIC_ACQUIRE )) sched_yield();
    bink_stats_line( movie, 1 );
    bink_player_stop( &movie->player );
    free( movie->copy_planes );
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
    char line[600];  /* a fallback names the path and why (binkw32 main.c) */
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
    bink_copy_call,
};

C_ASSERT( sizeof(wine_nx_bink_unix_funcs) / sizeof(wine_nx_bink_unix_funcs[0]) == bink_call_count );
const unsigned int wine_nx_bink_unix_count = sizeof(wine_nx_bink_unix_funcs) / sizeof(wine_nx_bink_unix_funcs[0]);
