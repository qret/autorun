/*
 * The frame queue of our Bink player (dlls/binkw32, source/bink_unix.c).
 *
 * RAD's binkw32.dll decodes a Bink frame on the thread that asks for it: in
 * DmC that is the render thread, and under FEX the decode alone fills a core,
 * so the game's movies run at 4-9 frames a second.
 * Here a native thread decodes the file ahead, in order, into a ring of a few
 * frames, and the caller takes the frame RAD's clock asks for out of the ring
 * with a copy. Bink 1 has one key frame, the first, and every other frame
 * builds on the one before, so frames can only be decoded in order: a jump
 * back starts again at frame 1 (a restart), a jump forward decodes on.
 *
 * Sequence numbers count the frames the thread decodes since the last
 * restart; seq 0 is frame base_frame and the movie wraps to frame 1 after its
 * last, which is how a looping movie goes on without a restart. The ring holds
 * seqs [keep, produced); the thread writes seq produced into slot
 * produced % slots only while produced < keep + slots, so a slot the caller
 * may still read (seq >= keep) is never written. keep trails the last frame
 * given out by one, for RAD's "one frame back" (BinkGoto(FrameNum - 1)).
 *
 * Nothing here needs Wine or FFmpeg: the source of pictures is a table of
 * functions, so the host test drives the queue with a fake decoder.
 */

#ifndef BINK_PLAYER_H
#define BINK_PLAYER_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#ifdef __SWITCH__
#include <switch.h>
typedef Mutex bink_mutex;
typedef CondVar bink_cond;
static inline void bink_mutex_init( bink_mutex *m ) { mutexInit( m ); }
static inline void bink_mutex_destroy( bink_mutex *m ) { (void)m; }
static inline void bink_lock( bink_mutex *m ) { mutexLock( m ); }
static inline void bink_unlock( bink_mutex *m ) { mutexUnlock( m ); }
static inline void bink_cond_init( bink_cond *c ) { condvarInit( c ); }
static inline void bink_cond_destroy( bink_cond *c ) { (void)c; }
static inline void bink_wake( bink_cond *c ) { condvarWakeAll( c ); }
static inline uint64_t bink_now_ns( void ) { return armTicksToNs( armGetSystemTick() ); }
/* libnx's condition variable takes a relative timeout. */
static inline void bink_wait( bink_cond *c, bink_mutex *m, uint64_t ns )
{
    if (ns == UINT64_MAX) condvarWait( c, m );
    else condvarWaitTimeout( c, m, ns );
}
#else
#include <time.h>
typedef pthread_mutex_t bink_mutex;
typedef pthread_cond_t bink_cond;
static inline void bink_mutex_init( bink_mutex *m ) { pthread_mutex_init( m, NULL ); }
static inline void bink_mutex_destroy( bink_mutex *m ) { pthread_mutex_destroy( m ); }
static inline void bink_lock( bink_mutex *m ) { pthread_mutex_lock( m ); }
static inline void bink_unlock( bink_mutex *m ) { pthread_mutex_unlock( m ); }
static inline void bink_cond_init( bink_cond *c )
{
    pthread_condattr_t attr;

    pthread_condattr_init( &attr );
    pthread_condattr_setclock( &attr, CLOCK_MONOTONIC );
    pthread_cond_init( c, &attr );
    pthread_condattr_destroy( &attr );
}
static inline void bink_cond_destroy( bink_cond *c ) { pthread_cond_destroy( c ); }
static inline void bink_wake( bink_cond *c ) { pthread_cond_broadcast( c ); }
static inline uint64_t bink_now_ns( void )
{
    struct timespec t;

    clock_gettime( CLOCK_MONOTONIC, &t );
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static inline void bink_wait( bink_cond *c, bink_mutex *m, uint64_t ns )
{
    struct timespec t;
    uint64_t at;

    if (ns == UINT64_MAX)
    {
        pthread_cond_wait( c, m );
        return;
    }
    at = bink_now_ns() + ns;
    t.tv_sec = (time_t)(at / 1000000000u);
    t.tv_nsec = (long)(at % 1000000000u);
    pthread_cond_timedwait( c, m, &t );
}
#endif

#define BINK_SLOTS_MAX 8
#define BINK_NONE      UINT64_MAX
/* How long a frame is waited for: the first after an open or a restart may
 * take the file's reading and a decode, any other is due within the ring's
 * lead and is late if it is not there almost at once. */
#define BINK_FIRST_WAIT_NS (250ull * 1000000u)
#define BINK_WAIT_NS       (4ull * 1000000u)
/* A frame older than the one asked for is given when the thread is behind,
 * so the picture moves at the decoder's pace; only on the way from the last
 * frame given to that one, at most this far, never across a jump the game
 * made (a BinkGoto, a loop start), which would show frames from elsewhere in
 * the movie. */
#define BINK_LATE_FRAMES   60

/* One decoded picture, valid until the source's next call: Y, Cb (U), Cr (V). */
struct bink_picture
{
    const uint8_t *plane[3];
    int stride[3];
};

struct bink_source
{
    /* The file's next frame in order into *picture: its number (1-based), 0
     * at the end of the file, -1 on an error the file cannot go on from. */
    int (*next)( struct bink_source *source, struct bink_picture *picture );
    /* Back to frame 1: 0, or -1. */
    int (*rewind)( struct bink_source *source );
    void (*destroy)( struct bink_source *source );
};

struct bink_stats
{
    uint64_t decode_ns, decode_max_ns, decoded;   /* the thread's decode of each frame */
    uint64_t copy_ns, copies;                     /* the caller's copy into the game's buffers */
    uint64_t wait_ns, wait_max_ns;                /* the caller waiting for a frame */
    uint64_t late, missed, restarts, skipped;     /* an older frame given, none given, decodes from frame 1, frames decoded and not kept */
};

/* A game's buffer for one plane: where and how wide each row is (pitch), and
 * the size RAD gave it (BinkGetFrameBuffersInfo: rounded up to 8). */
struct bink_plane_out
{
    uint8_t *data;
    unsigned int pitch, width, height;
};

enum bink_result { BINK_FRAME = 1, BINK_NOT_READY = 0, BINK_FAILED = -1 };

struct bink_player
{
    bink_mutex lock;
    bink_cond cond;           /* the ring changed, either way */
    bink_mutex caller;        /* one caller at a time */
    struct bink_source *source;
    unsigned int width, height, frames, chroma_width, chroma_height, slots;
    size_t luma_size, chroma_size, slot_size;
    uint8_t *store;
    uint64_t produced, keep, last;
    unsigned int base_frame, generation;
    int stop, failed, started;
    const char *failure;
    struct bink_stats stats;
    pthread_t thread;
    /* the platform's: which core the thread runs on (bink_unix.c) */
    void (*thread_start)( struct bink_player *player );
    void *platform;
};

static inline unsigned int bink_frame_of( const struct bink_player *p, uint64_t seq )
{
    return (unsigned int)((p->base_frame - 1 + seq) % p->frames) + 1;
}

static inline uint8_t *bink_slot( const struct bink_player *p, uint64_t seq )
{
    return p->store + (size_t)(seq % p->slots) * p->slot_size;
}

/* A picture into its slot, packed: Y, then Cb, then Cr, rows without gaps. */
static inline void bink_store_picture( const struct bink_player *p, uint8_t *slot, const struct bink_picture *pic )
{
    unsigned int widths[3] = { p->width, p->chroma_width, p->chroma_width };
    unsigned int heights[3] = { p->height, p->chroma_height, p->chroma_height };
    unsigned int plane, y;

    for (plane = 0; plane < 3; plane++)
    {
        for (y = 0; y < heights[plane]; y++)
            memcpy( slot + y * widths[plane], pic->plane[plane] + (ptrdiff_t)y * pic->stride[plane], widths[plane] );
        slot += (size_t)widths[plane] * heights[plane];
    }
}

/* One plane into the game's buffer. RAD decodes whole 8x8 blocks into buffers
 * rounded up to 8, so the columns and rows past the picture hold picture; the
 * edge pixel repeated stands in for them, in case the game's texture shows
 * the buffer's whole width. */
static inline void bink_copy_plane( const struct bink_plane_out *out, const uint8_t *src,
                                    unsigned int width, unsigned int height )
{
    unsigned int cols, rows, y, w, h;

    if (!out->data) return;
    w = out->width < out->pitch ? out->width : out->pitch;
    h = out->height;
    cols = width < w ? width : w;
    rows = height < h ? height : h;
    if (!cols || !rows) return;
    for (y = 0; y < rows; y++)
    {
        uint8_t *row = out->data + (size_t)y * out->pitch;

        memcpy( row, src + (size_t)y * width, cols );
        if (w > cols) memset( row + cols, row[cols - 1], w - cols );
    }
    for (; y < h; y++) memcpy( out->data + (size_t)y * out->pitch, out->data + (size_t)(rows - 1) * out->pitch, w );
}

static inline void bink_copy_out( const struct bink_player *p, const uint8_t *slot, const struct bink_plane_out out[3] )
{
    bink_copy_plane( &out[0], slot, p->width, p->height );
    bink_copy_plane( &out[1], slot + p->luma_size, p->chroma_width, p->chroma_height );
    bink_copy_plane( &out[2], slot + p->luma_size + p->chroma_size, p->chroma_width, p->chroma_height );
}

static void *bink_player_main( void *arg )
{
    struct bink_player *p = arg;
    unsigned int generation = p->generation - 1;

    if (p->thread_start) p->thread_start( p );
    bink_lock( &p->lock );
    for (;;)
    {
        struct bink_picture pic;
        unsigned int want, gen;
        uint64_t seq, start, took;
        int frame, keep_it;

        if (p->stop) break;
        if (p->failed)
        {
            bink_wait( &p->cond, &p->lock, UINT64_MAX );
            continue;
        }
        if (generation != p->generation)
        {
            /* A restart (or the start): from frame 1, as the file has no other key frame. */
            generation = p->generation;
            if (p->started)
            {
                int status;

                bink_unlock( &p->lock );
                status = p->source->rewind( p->source );
                bink_lock( &p->lock );
                if (status)
                {
                    p->failed = 1;
                    p->failure = "rewind";
                    bink_wake( &p->cond );
                }
            }
            p->started = 1;
            continue;
        }
        if (p->produced >= p->keep + p->slots)
        {
            bink_wait( &p->cond, &p->lock, UINT64_MAX );
            continue;
        }
        seq = p->produced;
        gen = p->generation;
        want = bink_frame_of( p, seq );
        bink_unlock( &p->lock );

        start = bink_now_ns();
        frame = p->source->next( p->source, &pic );
        if (!frame && !p->source->rewind( p->source )) frame = p->source->next( p->source, &pic );
        took = bink_now_ns() - start;

        bink_lock( &p->lock );
        p->stats.decode_ns += took;
        p->stats.decoded++;
        if (took > p->stats.decode_max_ns) p->stats.decode_max_ns = took;
        if (gen != p->generation) continue;
        if (frame <= 0)
        {
            p->failed = 1;
            p->failure = frame ? "decode" : "empty";
            bink_wake( &p->cond );
            continue;
        }
        if ((unsigned int)frame != want)
        {
            /* Frames before the one a restart starts at are decoded for the
             * ones after them and dropped. Any other number would mean the
             * file and the count disagree: the frames would not match RAD's. */
            if ((unsigned int)frame < want && !seq)
            {
                p->stats.skipped++;
                continue;
            }
            p->failed = 1;
            p->failure = "frame-order";
            bink_wake( &p->cond );
            continue;
        }
        keep_it = seq >= p->keep;
        if (keep_it)
        {
            bink_unlock( &p->lock );
            bink_store_picture( p, bink_slot( p, seq ), &pic );
            bink_lock( &p->lock );
            if (gen != p->generation) continue;
        }
        else p->stats.skipped++;
        p->produced = seq + 1;
        bink_wake( &p->cond );
    }
    bink_unlock( &p->lock );
    return NULL;
}

/* p zeroed but for thread_start and platform; slots: 2..BINK_SLOTS_MAX.
 * Takes the source; returns 0 or -1 (the source then destroyed). */
static int bink_player_start( struct bink_player *p, struct bink_source *source, unsigned int width,
                              unsigned int height, unsigned int frames, unsigned int slots, size_t stack )
{
    pthread_attr_t attr;
    int status;

    p->source = source;
    if (!width || !height || !frames || slots < 2 || slots > BINK_SLOTS_MAX)
    {
        source->destroy( source );
        return -1;
    }
    p->width = width;
    p->height = height;
    p->frames = frames;
    p->chroma_width = (width + 1) / 2;
    p->chroma_height = (height + 1) / 2;
    p->slots = slots;
    p->luma_size = (size_t)width * height;
    p->chroma_size = (size_t)p->chroma_width * p->chroma_height;
    p->slot_size = p->luma_size + 2 * p->chroma_size;
    p->base_frame = 1;
    p->last = BINK_NONE;
    if (!(p->store = malloc( p->slot_size * slots )))
    {
        source->destroy( source );
        return -1;
    }
    bink_mutex_init( &p->lock );
    bink_mutex_init( &p->caller );
    bink_cond_init( &p->cond );
    pthread_attr_init( &attr );
    if (stack) pthread_attr_setstacksize( &attr, stack );
    status = pthread_create( &p->thread, &attr, bink_player_main, p );
    pthread_attr_destroy( &attr );
    if (status)
    {
        bink_cond_destroy( &p->cond );
        bink_mutex_destroy( &p->caller );
        bink_mutex_destroy( &p->lock );
        free( p->store );
        source->destroy( source );
        return -1;
    }
    return 0;
}

static void bink_player_stop( struct bink_player *p )
{
    bink_lock( &p->lock );
    p->stop = 1;
    bink_wake( &p->cond );
    bink_unlock( &p->lock );
    pthread_join( p->thread, NULL );
    p->source->destroy( p->source );
    bink_cond_destroy( &p->cond );
    bink_mutex_destroy( &p->caller );
    bink_mutex_destroy( &p->lock );
    free( p->store );
    p->store = NULL;
}

/* Gives seq s out: it stays readable (keep <= s) while it is copied outside
 * the lock, and so does the frame before it. Called locked, returns unlocked. */
static int bink_deliver( struct bink_player *p, uint64_t s, const struct bink_plane_out out[3],
                         unsigned int *delivered )
{
    uint64_t start;

    p->last = s;
    if (s && s - 1 > p->keep) p->keep = s - 1;
    bink_wake( &p->cond );
    bink_unlock( &p->lock );
    start = bink_now_ns();
    bink_copy_out( p, bink_slot( p, s ), out );
    start = bink_now_ns() - start;
    bink_lock( &p->lock );
    p->stats.copy_ns += start;
    p->stats.copies++;
    if (delivered) *delivered = bink_frame_of( p, s );
    bink_unlock( &p->lock );
    return BINK_FRAME;
}

/* Frame n (1-based) into the game's buffers: BINK_FRAME with *delivered the
 * frame copied (n, or an older one when the thread is behind), BINK_NOT_READY
 * when no frame newer than the last one given is there in time, BINK_FAILED
 * when the thread gave up (the game keeps the last frame it had). */
static int bink_player_frame( struct bink_player *p, unsigned int n, const struct bink_plane_out out[3],
                              unsigned int *delivered )
{
    uint64_t now, deadline, waited_from;
    int result = BINK_NOT_READY;

    if (delivered) *delivered = 0;
    if (!n || n > p->frames) return BINK_NOT_READY;
    bink_lock( &p->caller );
    bink_lock( &p->lock );
    waited_from = now = bink_now_ns();
    deadline = now + (p->last == BINK_NONE ? BINK_FIRST_WAIT_NS : BINK_WAIT_NS);
    for (;;)
    {
        uint64_t s, found = BINK_NONE, behind = BINK_NONE, fwd, target, from;

        for (s = p->keep; s < p->produced; s++)
        {
            if (bink_frame_of( p, s ) != n) continue;
            if (p->last == BINK_NONE || s >= p->last)
            {
                found = s;
                break;
            }
            behind = s;
        }
        if (found == BINK_NONE) found = behind;
        if (found != BINK_NONE)
        {
            now = bink_now_ns() - waited_from;
            p->stats.wait_ns += now;
            if (now > p->stats.wait_max_ns) p->stats.wait_max_ns = now;
            result = bink_deliver( p, found, out, delivered );
            break;
        }
        /* The frames decoded before the thread gave up are still given. */
        if (p->failed)
        {
            bink_unlock( &p->lock );
            result = BINK_FAILED;
            break;
        }
        /* Where frame n comes next, decoding on; from frame 1 it is n - 1
         * frames away, so further on than that is a restart. */
        fwd = (n + p->frames - bink_frame_of( p, p->produced )) % p->frames;
        if (fwd > (uint64_t)(n - 1) + p->slots)
        {
            p->generation++;
            p->base_frame = n;
            p->produced = p->keep = 0;
            p->last = BINK_NONE;
            p->stats.restarts++;
            deadline = bink_now_ns() + BINK_FIRST_WAIT_NS;
            bink_wake( &p->cond );
        }
        else
        {
            /* Frames before the last slots ahead of n are not kept: the
             * thread decodes them and moves on. */
            target = p->produced + fwd;
            if (target >= p->slots && target - (p->slots - 1) > p->keep)
            {
                p->keep = target - (p->slots - 1);
                bink_wake( &p->cond );
            }
        }
        now = bink_now_ns();
        if (now >= deadline)
        {
            /* The newest frame there, if it is newer than the last given
             * and n follows that one in play. */
            from = p->last == BINK_NONE ? p->keep : p->last + 1;
            if (from < p->keep) from = p->keep;
            now -= waited_from;
            p->stats.wait_ns += now;
            if (now > p->stats.wait_max_ns) p->stats.wait_max_ns = now;
            if (p->last != BINK_NONE && p->produced > from &&
                (n + p->frames - bink_frame_of( p, p->last )) % p->frames <= BINK_LATE_FRAMES)
            {
                p->stats.late++;
                result = bink_deliver( p, p->produced - 1, out, delivered );
                break;
            }
            p->stats.missed++;
            bink_unlock( &p->lock );
            result = BINK_NOT_READY;
            break;
        }
        bink_wait( &p->cond, &p->lock, deadline - now );
    }
    bink_unlock( &p->caller );
    return result;
}

#endif
