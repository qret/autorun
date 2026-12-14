/*
 * Our Bink player's queue (source/bink_player.h) with a decoder of its own, and
 * binkw32.dll's part between RAD and the runtime (dlls/binkw32/hybrid.h) with a
 * RAD of its own (tests/check_bink_player.py builds it with ASan and with TSan
 * and against mutants). Every picture carries its frame number in its pixels,
 * so a frame given for another, or torn by the decoder writing its slot while
 * it is copied, shows.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "bink_player.h"

#define CHECK( x ) do { if (!(x)) { printf( "FAIL line %d: %s\n", __LINE__, #x ); exit( 1 ); } } while (0)

/* ---- a decoder of pictures that say their number ---- */

struct fake
{
    struct bink_source base;
    unsigned int width, height, frames, at, fail_at, skip_at, delay_us;
    unsigned int rewinds;
    uint8_t *plane[3];
};

static uint8_t pixel( unsigned int plane, unsigned int frame, unsigned int x, unsigned int y )
{
    return (uint8_t)(frame * (plane * 2 + 7) + x * (plane + 1) + y * 3 + plane * 50);
}

static int fake_next( struct bink_source *base, struct bink_picture *pic )
{
    struct fake *f = (struct fake *)base;
    unsigned int frame, plane, x, y;

    if (f->at == f->frames) return 0;
    frame = ++f->at;
    if (f->delay_us) usleep( f->delay_us );
    if (frame == f->fail_at) return -1;
    if (frame == f->skip_at) frame = ++f->at;
    for (plane = 0; plane < 3; plane++)
    {
        unsigned int w = plane ? (f->width + 1) / 2 : f->width, h = plane ? (f->height + 1) / 2 : f->height;
        /* a stride wider than the picture, as FFmpeg's */
        unsigned int stride = w + 24;

        for (y = 0; y < h; y++)
            for (x = 0; x < stride; x++)
                f->plane[plane][y * stride + x] = x < w ? pixel( plane, frame, x, y ) : 0xee;
        pic->plane[plane] = f->plane[plane];
        pic->stride[plane] = (int)stride;
    }
    return (int)frame;
}

static int fake_rewind( struct bink_source *base )
{
    struct fake *f = (struct fake *)base;

    f->at = 0;
    f->rewinds++;
    return 0;
}

static void fake_destroy( struct bink_source *base )
{
    struct fake *f = (struct fake *)base;
    unsigned int i;

    for (i = 0; i < 3; i++) free( f->plane[i] );
    free( f );
}

static struct fake *fake_new( unsigned int width, unsigned int height, unsigned int frames )
{
    struct fake *f = calloc( 1, sizeof(*f) );
    unsigned int i;

    f->base.next = fake_next;
    f->base.rewind = fake_rewind;
    f->base.destroy = fake_destroy;
    f->width = width;
    f->height = height;
    f->frames = frames;
    for (i = 0; i < 3; i++) f->plane[i] = malloc( (size_t)(width + 24) * height );
    return f;
}

/* ---- the game's buffers ---- */

struct game
{
    unsigned int w, h, cw, ch, bw[3], bh[3], pitch[3];
    uint8_t *data[3];    /* Y, Cb, Cr: the queue's order */
    struct bink_plane_out out[3];
};

static void game_init( struct game *g, unsigned int w, unsigned int h )
{
    unsigned int i;

    g->w = w;
    g->h = h;
    g->cw = (w + 1) / 2;
    g->ch = (h + 1) / 2;
    for (i = 0; i < 3; i++)
    {
        g->bw[i] = ((i ? g->cw : w) + 7) & ~7u;
        g->bh[i] = ((i ? g->ch : h) + 7) & ~7u;
        g->pitch[i] = g->bw[i] + 8;
        g->data[i] = malloc( (size_t)g->pitch[i] * g->bh[i] );
        memset( g->data[i], 0x5a, (size_t)g->pitch[i] * g->bh[i] );
        g->out[i].data = g->data[i];
        g->out[i].pitch = g->pitch[i];
        g->out[i].width = g->bw[i];
        g->out[i].height = g->bh[i];
    }
}

static void game_free( struct game *g )
{
    unsigned int i;

    for (i = 0; i < 3; i++) free( g->data[i] );
}

/* The buffers hold frame n, its edges repeated to the rounded size and
 * nothing written past it. */
static int game_holds( const struct game *g, unsigned int n )
{
    unsigned int plane, x, y;

    for (plane = 0; plane < 3; plane++)
    {
        unsigned int w = plane ? g->cw : g->w, h = plane ? g->ch : g->h;

        for (y = 0; y < g->bh[plane]; y++)
        {
            const uint8_t *row = g->data[plane] + (size_t)y * g->pitch[plane];

            for (x = 0; x < g->bw[plane]; x++)
                if (row[x] != pixel( plane, n, x < w ? x : w - 1, y < h ? y : h - 1 )) return 0;
            for (; x < g->pitch[plane]; x++) if (row[x] != 0x5a) return 0;
        }
    }
    return 1;
}

static struct bink_player *start( struct fake *f, unsigned int slots )
{
    struct bink_player *p = calloc( 1, sizeof(*p) );

    CHECK( !bink_player_start( p, &f->base, f->width, f->height, f->frames, slots, 0 ) );
    return p;
}

static void stop( struct bink_player *p )
{
    bink_player_stop( p );
    free( p );
}

/* Asked until it is the one given, as a game whose clock is ahead would. */
static void get_exact( struct bink_player *p, struct game *g, unsigned int n )
{
    unsigned int tries, delivered;

    for (tries = 0; tries < 2000; tries++)
    {
        int r = bink_player_frame( p, n, g->out, &delivered );

        CHECK( r != BINK_FAILED );
        if (r == BINK_FRAME)
        {
            CHECK( game_holds( g, delivered ) );
            if (delivered == n) return;
        }
    }
    CHECK( !"the frame never came" );
}

static void wait_full( struct bink_player *p )
{
    unsigned int i;

    for (i = 0; i < 1000; i++)
    {
        uint64_t produced, keep;

        bink_lock( &p->lock );
        produced = p->produced;
        keep = p->keep;
        bink_unlock( &p->lock );
        if (produced >= keep + p->slots) return;
        usleep( 1000 );
    }
}

static void test_play( void )
{
    struct fake *f = fake_new( 34, 21, 50 );
    struct bink_player *p = start( f, 6 );
    struct game g;
    unsigned int n, delivered;

    game_init( &g, 34, 21 );
    for (n = 1; n <= 50; n++)
    {
        get_exact( p, &g, n );
        CHECK( game_holds( &g, n ) );
    }
    /* The loop: on into frame 1 without starting again. */
    get_exact( p, &g, 1 );
    get_exact( p, &g, 2 );
    CHECK( !p->stats.restarts && f->rewinds == 1 );
    /* the same frame again, and one back (RAD's BinkGoto(FrameNum - 1)) */
    for (n = 3; n <= 11; n++) get_exact( p, &g, n );
    wait_full( p );
    CHECK( bink_player_frame( p, 11, g.out, &delivered ) == BINK_FRAME && delivered == 11 );
    CHECK( bink_player_frame( p, 10, g.out, &delivered ) == BINK_FRAME && delivered == 10 );
    CHECK( game_holds( &g, 10 ) );
    CHECK( bink_player_frame( p, 11, g.out, &delivered ) == BINK_FRAME && delivered == 11 );
    CHECK( game_holds( &g, 11 ) );
    CHECK( !p->stats.restarts );
    /* back further: from frame 1 again */
    get_exact( p, &g, 30 );
    get_exact( p, &g, 5 );
    CHECK( p->stats.restarts == 1 );
    get_exact( p, &g, 6 );
    /* ahead: decoded on, not started again */
    get_exact( p, &g, 40 );
    CHECK( p->stats.restarts == 1 );
    /* out of range: nothing */
    CHECK( bink_player_frame( p, 0, g.out, &delivered ) == BINK_NOT_READY && !delivered );
    CHECK( bink_player_frame( p, 51, g.out, &delivered ) == BINK_NOT_READY && !delivered );
    stop( p );
    game_free( &g );
}

/* A decoder slower than the game: the picture moves at its pace with older
 * frames, never a newer one, and none from across a jump. */
static void test_slow( void )
{
    struct fake *f = fake_new( 16, 16, 400 );
    struct bink_player *p;
    struct game g;
    unsigned int n, delivered, given = 0;

    f->delay_us = 6000;
    p = start( f, 6 );
    game_init( &g, 16, 16 );
    get_exact( p, &g, 1 );
    for (n = 2; n <= 60; n++)
    {
        int r = bink_player_frame( p, n, g.out, &delivered );

        CHECK( r != BINK_FAILED );
        if (r != BINK_FRAME) continue;
        CHECK( delivered <= n && n - delivered <= BINK_LATE_FRAMES && delivered >= given );
        CHECK( game_holds( &g, delivered ) );
        given = delivered;
    }
    CHECK( p->stats.late );
    /* A jump far ahead, decoded on to: nothing from before it meanwhile. */
    given = 0;
    for (n = 0; n < 3000 && given != 250; n++)
    {
        int r = bink_player_frame( p, 250, g.out, &delivered );

        CHECK( r != BINK_FAILED );
        if (r == BINK_FRAME) CHECK( (given = delivered) == 250 );
    }
    CHECK( given == 250 && game_holds( &g, 250 ) && !p->stats.restarts );
    /* A jump back while behind: frames from before it are not given. */
    for (n = 0; n < 40; n++)
    {
        int r = bink_player_frame( p, 3, g.out, &delivered );

        CHECK( r != BINK_FAILED );
        if (r == BINK_FRAME)
        {
            CHECK( delivered == 3 );
            break;
        }
    }
    CHECK( n < 40 && game_holds( &g, 3 ) );
    stop( p );
    game_free( &g );
}

static void test_failures( void )
{
    struct fake *f = fake_new( 8, 8, 20 );
    struct bink_player *p;
    struct game g;
    unsigned int n, delivered, i;
    int r = BINK_FRAME;

    game_init( &g, 8, 8 );
    f->fail_at = 7;
    p = start( f, 4 );
    for (n = 1; n <= 6; n++) get_exact( p, &g, n );
    for (i = 0; i < 100 && r != BINK_FAILED; i++) r = bink_player_frame( p, 7, g.out, &delivered );
    CHECK( r == BINK_FAILED && !strcmp( p->failure, "decode" ) );
    stop( p );

    /* a frame missing from the count */
    f = fake_new( 8, 8, 20 );
    f->skip_at = 9;
    p = start( f, 4 );
    for (n = 1; n <= 8; n++) get_exact( p, &g, n );
    for (i = 0, r = BINK_FRAME; i < 100 && r != BINK_FAILED; i++) r = bink_player_frame( p, 9, g.out, &delivered );
    CHECK( r == BINK_FAILED && !strcmp( p->failure, "frame-order" ) );
    stop( p );

    /* movies shorter than the ring */
    for (i = 1; i <= 3; i++)
    {
        f = fake_new( 8, 8, i );
        p = start( f, 6 );
        for (n = 0; n < 12; n++) get_exact( p, &g, n % i + 1 );
        CHECK( !p->stats.restarts );
        stop( p );
    }
    /* a ring too small or too large, and nothing to show: refused */
    f = fake_new( 8, 8, 5 );
    p = calloc( 1, sizeof(*p) );
    CHECK( bink_player_start( p, &f->base, 8, 8, 5, 1, 0 ) == -1 );
    f = fake_new( 8, 8, 5 );
    CHECK( bink_player_start( p, &f->base, 8, 8, 5, BINK_SLOTS_MAX + 1, 0 ) == -1 );
    f = fake_new( 8, 8, 5 );
    CHECK( bink_player_start( p, &f->base, 8, 8, 0, 4, 0 ) == -1 );
    free( p );
    game_free( &g );
}

/* Jumps of every kind as fast as they come, the decoder running beside: a
 * slot written while it is read would show as a frame that is not its number. */
static void test_stress( void )
{
    struct fake *f = fake_new( 40, 24, 90 );
    struct bink_player *p = start( f, 5 );
    struct game g;
    unsigned int n = 1, i, delivered;

    game_init( &g, 40, 24 );
    srand( 7 );
    for (i = 0; i < 6000; i++)
    {
        int r, step = rand() % 100;

        if (step < 70) n = n % 90 + 1;
        else if (step < 80 && n > 1) n--;
        else if (step < 85) n = (unsigned int)rand() % 90 + 1;
        r = bink_player_frame( p, n, g.out, &delivered );
        CHECK( r != BINK_FAILED );
        if (r == BINK_FRAME) CHECK( game_holds( &g, delivered ) );
    }
    stop( p );
    game_free( &g );
}

/* ---- the DLLs' part, against a RAD of its own ---- */

#define WINAPI
typedef int32_t INT32;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINT_PTR;
#define C_ASSERT( e ) _Static_assert( e, #e )
#include "../../dlls/binkw32/unixlib.h"
#include "../../dlls/binkw32/hybrid.h"

static struct
{
    UINT32 bink[8][0x40];
    unsigned int opened, video_off, unix_open, unix_frame, unix_close, unix_copy, notes, locks;
    int refuse_open, frame_result;
    UINT32 realtime;
    UINT64 next_handle, closed;
    struct bink_open_params open;
    struct bink_frame_params frame;
    struct bink_copy_params copy;
    char note[400], path[64];
} rad;

static void *WINAPI rad_open( const char *name, UINT32 flags )
{
    UINT32 *bink = rad.bink[rad.opened++ % 8];

    (void)name;
    (void)flags;
    memset( bink, 0x5a, sizeof(rad.bink[0]) );
    return bink;
}

static INT32 rad_video_off( void *bink ) { (void)bink; rad.video_off++; return 0; }
static void rad_summary( void *bink, UINT32 *words )
{
    (void)bink;
    words[BINK_SUMMARY_WIDTH] = 64;
    words[BINK_SUMMARY_HEIGHT] = 36;
    words[BINK_SUMMARY_FRAMES] = 300;
}
static UINT32 rad_frame_num( void *bink ) { (void)bink; CHECK( !rad.locks ); return rad.realtime; }
static void lock( void ) { rad.locks++; }
static void unlock( void ) { rad.locks--; }
/* "nopath:" stands for a file ntdll has no unix name for (older Horizon). */
static char *unix_name( const char *name, char *why, size_t size )
{
    char *s;

    if (!strncmp( name, "nopath:", 7 ))
    {
        snprintf( why, size, " full=C:\\%s unix_name_status=0xc0000002", name + 7 );
        return NULL;
    }
    s = malloc( strlen( name ) + 6 );
    sprintf( s, "unix:%s", name );
    return s;
}
static void free_name( char *name ) { free( name ); }
static void note( const char *format, ... )
{
    va_list args;

    va_start( args, format );
    vsnprintf( rad.note, sizeof(rad.note), format, args );
    va_end( args );
    rad.notes++;
}

static int call( unsigned int code, void *params )
{
    CHECK( !rad.locks );   /* never into the runtime under the DLL's lock */
    switch (code)
    {
    case bink_call_open:
        rad.unix_open++;
        rad.open = *(struct bink_open_params *)params;
        CHECK( rad.open.path ? !strncmp( (const char *)(UINT_PTR)rad.open.path, "unix:", 5 ) : !!rad.open.data );
        snprintf( rad.path, sizeof(rad.path), "%s", rad.open.path ? (const char *)(UINT_PTR)rad.open.path : "" );
        ((struct bink_open_params *)params)->handle = rad.refuse_open ? 0 : ++rad.next_handle;
        return 0;
    case bink_call_frame:
    {
        struct bink_frame_params *frame = params;

        rad.unix_frame++;
        rad.frame = *frame;
        frame->result = rad.frame_result;
        if (rad.frame_result == 1)
        {
            frame->delivered = frame->frame;
            memset( (void *)(UINT_PTR)frame->plane[0].data, (int)frame->frame, frame->plane[0].pitch );
        }
        return 0;
    }
    case bink_call_copy:
        rad.unix_copy++;
        rad.copy = *(struct bink_copy_params *)params;
        ((struct bink_copy_params *)params)->result = 1;
        return 0;
    case bink_call_close:
        rad.unix_close++;
        rad.closed = ((struct bink_close_params *)params)->handle;
        return 0;
    }
    return -1;
}

static void hybrid_init( struct bink_hybrid *h, int native )
{
    memset( h, 0, sizeof(*h) );
    memset( &rad, 0, sizeof(rad) );
    h->native = native;
    h->version = bink_version_find( 0x00010009, 0x00630000, 32 );
    CHECK( h->version && h->version->num_rects_at == 0x3c && h->version->rects_at == 0x40 );
    h->open = rad_open;
    h->video_off = rad_video_off;
    h->summary = rad_summary;
    h->frame_num = rad_frame_num;
    h->call = call;
    h->unix_name = unix_name;
    h->free_name = free_name;
    h->lock = lock;
    h->unlock = unlock;
    h->note = note;
    rad.frame_result = 1;
}

static void fb_init( struct bink_framebuffers *fb, uint8_t (*planes)[4][64 * 40], int alpha )
{
    unsigned int i;

    memset( fb, 0, sizeof(*fb) );
    fb->TotalFrames = 2;
    fb->YABufferWidth = 64;
    fb->YABufferHeight = 40;
    fb->cRcBBufferWidth = 32;
    fb->cRcBBufferHeight = 24;
    for (i = 0; i < 2; i++)
    {
        fb->Frames[i].YPlane.Buffer = planes[i][0];
        fb->Frames[i].YPlane.BufferPitch = 64;
        fb->Frames[i].cRPlane.Buffer = planes[i][1];
        fb->Frames[i].cRPlane.BufferPitch = 32;
        fb->Frames[i].cBPlane.Buffer = planes[i][2];
        fb->Frames[i].cBPlane.BufferPitch = 32;
        fb->Frames[i].APlane.Allocate = alpha;
        fb->Frames[i].APlane.Buffer = alpha ? planes[i][3] : NULL;
        fb->Frames[i].APlane.BufferPitch = 64;
    }
}

/* BinkGetRects as the game reads it: the count, and the rectangles where
 * the version keeps them. */
static int rects_are( UINT32 *bink, INT32 count, INT32 w, INT32 h )
{
    INT32 num, rect[4];

    memcpy( &num, (char *)bink + 0x3c, 4 );
    memcpy( rect, (char *)bink + 0x40, 16 );
    if (num != count) return 0;
    return !count || (!rect[0] && !rect[1] && rect[2] == w && rect[3] == h);
}

static void test_hybrid( void )
{
    static uint8_t planes[2][4][64 * 40];
    struct bink_hybrid h;
    struct bink_framebuffers fb, bad;
    UINT32 *bink, *other;
    unsigned int i;
    char memory_file[16] = "BIKi";
    uint8_t dest[64 * 36 * 4];

    /* Without the runtime's half, or with a RAD not checked: RAD's, all of it. */
    hybrid_init( &h, 0 );
    bink = bink_hybrid_open( &h, "a.bik", BINK_NOFRAMEBUFFERS );
    CHECK( bink && !rad.unix_open && !rad.video_off );
    hybrid_init( &h, 1 );
    h.version = NULL;
    bink = bink_hybrid_open( &h, "a.bik", BINK_NOFRAMEBUFFERS );
    CHECK( bink && !rad.unix_open && !rad.video_off );
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 0, 0, 0, 0, 3 ) == BINK_COPY_RAD );

    /* The runtime refusing the file: RAD's video stays on. */
    hybrid_init( &h, 1 );
    rad.refuse_open = 1;
    bink = bink_hybrid_open( &h, "b.bik", 0x204400 );
    CHECK( bink && rad.unix_open == 1 && !rad.video_off && !h.movies[0].bink );
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame );

    /* No unix name: RAD's, and the note says the path and why. */
    hybrid_init( &h, 1 );
    bink = bink_hybrid_open( &h, "nopath:m.bik", 0x204400 );
    CHECK( bink && !rad.unix_open && !rad.video_off && !h.movies[0].bink );
    CHECK( strstr( rad.note, "fallback nopath:m.bik reason=path full=C:\\m.bik unix_name_status=0xc0000002: " ) );

    /* Frame buffers: RAD's summary and the Unix name go to the runtime; RAD's
     * video goes off once the game's buffers are there and as bink.h has them. */
    hybrid_init( &h, 1 );
    bink = bink_hybrid_open( &h, "c.bik", 0x204400 );
    CHECK( rad.unix_open == 1 && !rad.video_off );
    CHECK( rad.open.width == 64 && rad.open.height == 36 && rad.open.frames == 300 && rad.open.flags == 0x204400 &&
           rad.open.codec == BINK_CODEC_BINK1 );
    CHECK( !strcmp( rad.path, "unix:c.bik" ) && !rad.open.data );
    /* no buffers yet: nothing to do, RAD's rectangles */
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame && bink_hybrid_rects( &h, bink, 3 ) == 3 );
    fb_init( &bad, planes, 0 );
    bad.cRcBBufferWidth = 31;   /* narrower than the movie's chroma */
    bink_hybrid_buffers( &h, bink, &bad );
    CHECK( !rad.video_off && rad.unix_close == 1 && strstr( rad.note, "reason=buffers" ) );
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame && bink_hybrid_rects( &h, bink, 3 ) == 3 );

    bink = bink_hybrid_open( &h, "c.bik", 0x204400 );
    fb_init( &fb, planes, 0 );
    bink_hybrid_buffers( &h, bink, &fb );
    CHECK( rad.video_off == 1 );
    bink_hybrid_buffers( &h, bink, &fb );   /* again: once */
    CHECK( rad.video_off == 1 );
    /* each frame into the set RAD's toggle names, FrameNum as RAD left it */
    for (i = 1; i <= 4; i++)
    {
        unsigned int set = i % 2;

        rad.realtime = i;
        fb.FrameNum = set;   /* RAD's BinkDoFrame */
        bink_hybrid_frame( &h, bink );
        CHECK( rad.unix_frame == i && rad.frame.frame == i );
        CHECK( rad.frame.plane[0].data == (UINT_PTR)planes[set][0] && rad.frame.plane[0].pitch == 64 &&
               rad.frame.plane[0].width == 64 && rad.frame.plane[0].height == 40 );
        CHECK( rad.frame.plane[1].data == (UINT_PTR)planes[set][1] && rad.frame.plane[2].data == (UINT_PTR)planes[set][2] &&
               rad.frame.plane[1].width == 32 && rad.frame.plane[1].height == 24 );
        CHECK( fb.FrameNum == set && planes[set][0][0] == i );
        /* a new picture, the whole frame, said once whatever RAD says */
        CHECK( bink_hybrid_rects( &h, bink, 0 ) == 1 && rects_are( bink, 1, 64, 36 ) );
        CHECK( !bink_hybrid_rects( &h, bink, 5 ) && rects_are( bink, 0, 0, 0 ) );
    }
    /* none ready: RAD's toggle names the set ours is not in; the game keeps ours */
    rad.frame_result = 0;
    rad.realtime = 5;
    fb.FrameNum = 1;
    bink_hybrid_frame( &h, bink );
    CHECK( fb.FrameNum == 0 && !bink_hybrid_rects( &h, bink, 2 ) && rects_are( bink, 0, 0, 0 ) );
    rad.frame_result = 1;
    fb.FrameNum = 0;
    bink_hybrid_frame( &h, bink );
    CHECK( fb.FrameNum == 0 && planes[0][0][0] == 5 && bink_hybrid_rects( &h, bink, 0 ) == 1 );

    /* A second movie from memory, with an A plane the file does not fill. */
    memory_file[4] = 0x10;
    other = bink_hybrid_open( &h, memory_file, 0x4304400 );
    CHECK( other && rad.unix_open == 3 );
    CHECK( rad.open.data == (UINT_PTR)memory_file && rad.open.size == 0x18 && !rad.open.path );
    {
        struct bink_framebuffers fb2;
        static uint8_t planes2[2][4][64 * 40];

        fb_init( &fb2, planes2, 1 );
        bink_hybrid_buffers( &h, other, &fb2 );
        CHECK( rad.video_off == 2 );
        rad.realtime = 1;
        fb2.FrameNum = 1;
        bink_hybrid_frame( &h, other );
        CHECK( planes2[1][3][0] == 0xff && planes2[1][3][64 * 40 - 1] == 0xff && !planes2[0][3][0] );
        CHECK( fb.FrameNum == 0 );   /* the first movie's left alone */
    }

    /* closed: the runtime's handle goes back, and the movie is RAD's again */
    bink_hybrid_close( &h, bink );
    CHECK( rad.unix_close == 2 && rad.closed == 2 );
    i = rad.unix_frame;
    bink_hybrid_frame( &h, bink );
    CHECK( rad.unix_frame == i && bink_hybrid_rects( &h, bink, 4 ) == 4 );
    bink_hybrid_close( &h, bink );
    CHECK( rad.unix_close == 2 );

    /* no more than BINK_HYBRID_MOVIES at once; the next stays RAD's */
    for (i = 0; i < BINK_HYBRID_MOVIES - 1; i++) bink_hybrid_open( &h, "d.bik", 0x204400 );
    i = rad.unix_open;
    bink_hybrid_open( &h, "e.bik", 0x204400 );
    CHECK( rad.unix_open == i && strstr( rad.note, "reason=movies" ) );
    CHECK( !rad.locks );

    /* BinkCopyToBuffer: RAD's buffers, a first copy of a kind RAD's only
     * (scaled): the movie RAD's from there. */
    hybrid_init( &h, 1 );
    bink = bink_hybrid_open( &h, "f.bik", 0 );
    CHECK( rad.unix_open == 1 && !rad.video_off );
    rad.realtime = 1;
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame && bink_hybrid_rects( &h, bink, 7 ) == 7 );
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 0, 0, 0, 0, 0x10000003 ) == BINK_COPY_RAD );
    CHECK( rad.unix_close == 1 && !rad.video_off && strstr( rad.note, "reason=copy" ) );
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 0, 0, 0, 0, 3 ) == BINK_COPY_RAD && !rad.unix_copy );
    /* a negative pitch (bottom up) is RAD's too */
    bink = bink_hybrid_open( &h, "f.bik", 0 );
    CHECK( bink_hybrid_copy( &h, bink, dest, -256, 36, 0, 0, 0, 0, 0, 0, 3 ) == BINK_COPY_RAD );
    CHECK( rad.unix_close == 2 && !rad.video_off );

    /* A first copy ours can make: RAD's this once, its video off after it. */
    bink = bink_hybrid_open( &h, "g.bik", 0 );
    rad.realtime = 1;
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 0, 0, 0, 0, BINK_COPY_ALL | 3 ) == BINK_COPY_TAKE );
    CHECK( !rad.video_off );
    bink_hybrid_copy_taken( &h, bink );
    CHECK( rad.video_off == 1 && !rad.unix_copy );
    bink_hybrid_copy_taken( &h, bink );
    CHECK( rad.video_off == 1 );
    /* the frame RAD's clock is at goes on; a new one is a new picture */
    bink_hybrid_frame( &h, bink );
    CHECK( !bink_hybrid_rects( &h, bink, 1 ) && rects_are( bink, 0, 0, 0 ) );
    rad.realtime = 2;
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame && bink_hybrid_rects( &h, bink, 0 ) == 1 && rects_are( bink, 1, 64, 36 ) );
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 5, 6, 0, 0, 0, 0, BINK_COPY_ALL | 3 ) == BINK_COPY_DONE );
    CHECK( rad.unix_copy == 1 && rad.copy.frame == 2 && rad.copy.dest == (UINT_PTR)dest && rad.copy.pitch == 256 &&
           rad.copy.dest_height == 36 && rad.copy.dest_x == 5 && rad.copy.dest_y == 6 && !rad.copy.src_x &&
           !rad.copy.src_y && rad.copy.src_w == 64 && rad.copy.src_h == 36 && rad.copy.flags == (BINK_COPY_ALL | 3) );
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 8, 4, 16, 10, 15 ) == BINK_COPY_DONE );
    CHECK( rad.unix_copy == 2 && rad.copy.src_x == 8 && rad.copy.src_y == 4 && rad.copy.src_w == 16 &&
           rad.copy.src_h == 10 && rad.copy.flags == 15 );
    /* RAD's video is off now: a kind ours cannot make copies nothing, said once */
    i = rad.notes;
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 0, 0, 0, 0, 0x10000003 ) == BINK_COPY_DONE );
    CHECK( bink_hybrid_copy( &h, bink, dest, 256, 36, 0, 0, 0, 0, 0, 0, 7 ) == BINK_COPY_DONE );
    CHECK( rad.unix_copy == 2 && rad.notes == i + 1 && rad.unix_close == 2 );
    /* registered buffers do not take a movie the copies have */
    fb_init( &fb, planes, 0 );
    bink_hybrid_buffers( &h, bink, &fb );
    CHECK( rad.video_off == 1 && rad.unix_close == 2 );
    bink_hybrid_close( &h, bink );
    CHECK( rad.unix_close == 3 && !rad.locks );
}

/* ---- BinkCopyToBuffer's conversion (bink_copy.h; against RAD's own output:
 * tests/bink_copy_rad.c) ---- */

static void test_copy( void )
{
    /* 4x2: red, red, white, black; one chroma sample per 2x2 */
    static const uint8_t y[2][4] = { { 81, 81, 235, 16 }, { 81, 81, 235, 16 } };
    static const uint8_t u[1][2] = { { 90, 128 } }, v[1][2] = { { 240, 128 } };
    struct bink_copy_frame f = { { y[0], u[0], v[0] }, { 4, 2, 2 }, 4, 2 };
    uint8_t dest[64];
    unsigned int i;

    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 16, 2, 0, 0, BINK_COPY_ALL | BINK_SURFACE_32 ) );
    /* B, G, R, 0 */
    CHECK( dest[0] == 0 && dest[1] == 0 && dest[2] == 255 && dest[3] == 0 );
    CHECK( dest[8] == 255 && dest[9] == 255 && dest[10] == 255 && dest[11] == 0 );
    CHECK( dest[16 + 12] == 0 && dest[16 + 13] == 0 && dest[16 + 14] == 0 && dest[32] == 0xee );
    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 16, 2, 0, 0, BINK_SURFACE_32R ) );
    CHECK( dest[0] == 255 && dest[1] == 0 && dest[2] == 0 && dest[3] == 0 );
    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 12, 2, 0, 0, BINK_SURFACE_24 ) );
    CHECK( dest[0] == 0 && dest[2] == 255 && dest[3] == 0 && dest[6] == 255 && dest[12] == 0 && dest[24] == 0xee );
    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 8, 2, 0, 0, BINK_SURFACE_565 ) );
    CHECK( dest[0] == 0x00 && dest[1] == 0xf8 && dest[4] == 0xff && dest[5] == 0xff );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 8, 2, 0, 0, BINK_SURFACE_555 ) );
    CHECK( dest[0] == 0x00 && dest[1] == 0x7c && dest[4] == 0xff && dest[5] == 0x7f );
    /* a buffer narrower and lower than the copy: nothing past it */
    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 12, 1, 1, 0, BINK_SURFACE_32 ) );
    CHECK( dest[0] == 0xee && dest[4] == 0 && dest[6] == 255 && dest[8] == 0 && dest[10] == 255 && dest[11] == 0 &&
           dest[12] == 0xee );
    /* a rectangle: the source's (3,0) at the buffer's (0,0) */
    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 3, 0, 1, 1, dest, 16, 2, 0, 0, BINK_SURFACE_32 ) );
    CHECK( dest[0] == 0 && dest[2] == 0 && dest[4] == 0xee && dest[16] == 0xee );
    /* YV12: Y, then V and U at half the pitch */
    memset( dest, 0xee, sizeof(dest) );
    CHECK( !bink_copy( &f, 0, 0, 4, 2, dest, 4, 2, 0, 0, BINK_SURFACE_YV12 ) );
    CHECK( !memcmp( dest, y[0], 4 ) && !memcmp( dest + 4, y[1], 4 ) );
    CHECK( dest[8] == 240 && dest[9] == 128 && dest[10] == 90 && dest[11] == 128 && dest[12] == 0xee );
    /* a kind it does not make: nothing written */
    memset( dest, 0xee, sizeof(dest) );
    CHECK( bink_copy( &f, 0, 0, 4, 2, dest, 16, 2, 0, 0, 0x10000000 | BINK_SURFACE_32 ) < 0 );
    CHECK( bink_copy( &f, 0, 0, 4, 2, dest, 16, 2, 0, 0, 7 ) < 0 && !bink_copy_supported( 0 ) );
    for (i = 0; i < sizeof(dest); i++) CHECK( dest[i] == 0xee );
}

/* ---- whether a game gets the player (runtime.c, runtime_bink_prepare) ---- */

#include "bink_setup.h"

static void put32( unsigned char *p, unsigned int v )
{
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

/* A PE with these named exports and, if ms, a VS_FIXEDFILEINFO. */
static size_t make_pe( unsigned char *pe, unsigned int bits, unsigned short machine, const char *const *names,
                       unsigned int count, unsigned int ms, unsigned int ls )
{
    size_t opt = 0x40 + 24, opt_size = bits == 64 ? 240 : 224, sections = opt + opt_size;
    size_t text = 0x400, dir = text, table = text + 0x40, strings = text + 0x200;
    unsigned int i;

    memset( pe, 0, 0x2000 );
    pe[0] = 'M';
    pe[1] = 'Z';
    put32( pe + 0x3c, 0x40 );
    memcpy( pe + 0x40, "PE\0\0", 4 );
    pe[0x44] = machine;
    pe[0x45] = machine >> 8;
    pe[0x46] = 1;
    pe[0x54] = opt_size;
    pe[opt] = bits == 64 ? 0x0b : 0x0b;
    pe[opt + 1] = bits == 64 ? 0x02 : 0x01;
    put32( pe + opt + (bits == 64 ? 112 : 96), 0x1000 );
    put32( pe + opt + (bits == 64 ? 116 : 100), 0x1000 );
    /* one section: RVA 0x1000 at file 0x400, 0x1000 bytes */
    put32( pe + sections + 8, 0x1000 );
    put32( pe + sections + 12, 0x1000 );
    put32( pe + sections + 16, 0x1000 );
    put32( pe + sections + 20, 0x400 );
    put32( pe + dir + 24, count );
    put32( pe + dir + 32, 0x1000 + (unsigned int)(table - text) );
    for (i = 0; i < count; i++)
    {
        put32( pe + table + 4 * i, 0x1000 + (unsigned int)(strings - text) );
        strcpy( (char *)pe + strings, names[i] );
        strings += strlen( names[i] ) + 1;
    }
    if (ms)
    {
        put32( pe + 0x1800, 0xfeef04bd );
        put32( pe + 0x1804, 0x00010000 );
        put32( pe + 0x1808, ms );
        put32( pe + 0x180c, ls );
    }
    return 0x2000;
}

static enum bink_setup setup_of( unsigned int bits, const unsigned char *pe, size_t size, struct bink_setup_pe *info )
{
    const struct bink_setup_arch *arch = &bink_setup_archs[bits == 64];

    return bink_setup_decide( arch, 1, 1, 1, bink_setup_parse( pe, size, bits, info ), info );
}

static void test_setup( void )
{
    static unsigned char pe[0x2000];
    const char *names[80];
    struct bink_setup_pe info;
    char out[64], longer[61];
    unsigned int i, count = sizeof(bink_setup_names32) / sizeof(bink_setup_names32[0]);
    size_t size;

    CHECK( count == 77 && bink_setup_archs[0].bits == 32 && bink_setup_archs[1].bits == 64 );
    /* RAD 1.99r's exports, every one ours: the player */
    for (i = 0; i < count; i++) names[i] = bink_setup_names32[i];
    size = make_pe( pe, 32, 0x14c, names, count, 0x00010009, 0x00630000 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_ON && info.exports == 77 && !info.unknown );
    /* fewer: still ours (the rest are stubs) */
    size = make_pe( pe, 32, 0x14c, names + 3, 20, 0x00010009, 0x00630000 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_ON && info.exports == 20 );
    /* switched off, the fork's DLL missing, none at all */
    CHECK( bink_setup_decide( &bink_setup_archs[0], 1, 0, 1, 1, &info ) == BINK_SETUP_OFF );
    CHECK( bink_setup_decide( &bink_setup_archs[0], 1, 1, 0, 1, &info ) == BINK_SETUP_NO_MODULE );
    CHECK( bink_setup_decide( &bink_setup_archs[0], 0, 1, 1, 1, &info ) == BINK_SETUP_NONE );
    /* an export more: another version */
    names[count] = "_BinkNotRads@8";
    size = make_pe( pe, 32, 0x14c, names, count + 1, 0x00010009, 0x00630000 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_EXPORTS && info.unknown == 1 &&
           !strcmp( info.first_unknown, "_BinkNotRads@8" ) );
    /* the same name, other arguments */
    names[0] = "_BinkBufferBlit@16";
    size = make_pe( pe, 32, 0x14c, names, count, 0x00010009, 0x00630000 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_EXPORTS );
    names[0] = bink_setup_names32[0];
    /* a version not checked, or none */
    size = make_pe( pe, 32, 0x14c, names, count, 0x00010009, 0x00610000 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_VERSION && info.has_version && info.file_ls == 0x00610000 );
    size = make_pe( pe, 32, 0x14c, names, count, 0, 0 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_VERSION && !info.has_version );
    /* another machine, a cut file, not a PE */
    size = make_pe( pe, 32, 0x8664, names, count, 0x00010009, 0x00630000 );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_FILE );
    size = make_pe( pe, 32, 0x14c, names, count, 0x00010009, 0x00630000 );
    CHECK( setup_of( 32, pe, 0x500, &info ) == BINK_SETUP_FILE );
    pe[0] = 'X';
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_FILE );
    /* 64-bit: plain names; no 64-bit version is checked yet */
    for (i = 0; i < count; i++) names[i] = bink_setup_names64[i];
    size = make_pe( pe, 64, 0x8664, names, count, 0x00010009, 0x00630000 );
    CHECK( setup_of( 64, pe, size, &info ) == BINK_SETUP_VERSION && info.exports == 77 && !info.unknown );
    CHECK( setup_of( 32, pe, size, &info ) == BINK_SETUP_FILE );
    for (i = 0; i < count; i++) names[i] = bink_setup_names32[i];
    size = make_pe( pe, 64, 0x8664, names, count, 0x00010009, 0x00630000 );
    CHECK( setup_of( 64, pe, size, &info ) == BINK_SETUP_EXPORTS );

    CHECK( !bink_setup_setting( "0" ) && !bink_setup_setting( "off" ) && !bink_setup_setting( "OFF" ) &&
           !bink_setup_setting( "false" ) && bink_setup_setting( "1" ) && bink_setup_setting( "on" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), NULL, "binkw32" ) && !strcmp( out, "binkw32=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "", "binkw64" ) && !strcmp( out, "binkw64=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "d3d11=n", "binkw32" ) && !strcmp( out, "d3d11=n;binkw32=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "mybinkw32x=n", "binkw32" ) &&
           !strcmp( out, "mybinkw32x=n;binkw32=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "binkw32=n", "binkw64" ) && !strcmp( out, "binkw32=n;binkw64=b,n" ) );
    /* named there already, by whoever: left as it is */
    CHECK( !bink_setup_overrides( out, sizeof(out), "binkw32=n", "binkw32" ) );
    CHECK( !bink_setup_overrides( out, sizeof(out), "d3d11=n;binkw64.dll=d", "binkw64" ) );
    CHECK( !bink_setup_overrides( out, sizeof(out), "dsound,binkw32=n", "binkw32" ) );
    /* does not fit */
    memset( longer, 'a', 60 );
    longer[60] = 0;
    CHECK( !bink_setup_overrides( out, sizeof(out), longer, "binkw32" ) );
}

/* bink_player FILE...: what the runtime would make of a game's Bink DLL. */
static int show_dlls( int argc, char **argv )
{
    int i;

    for (i = 1; i < argc; i++)
    {
        static unsigned char data[BINK_SETUP_MAX_SIZE];
        FILE *file = fopen( argv[i], "rb" );
        size_t size = file ? fread( data, 1, sizeof(data), file ) : 0;
        unsigned int bits = size > 0x40 && strstr( argv[i], "64" ) ? 64 : 32;
        struct bink_setup_pe pe;
        enum bink_setup setup;

        if (file) fclose( file );
        setup = setup_of( bits, data, size, &pe );
        printf( "%s: %u-bit setup=%s version=%u.%u.%u.%u exports=%u unknown=%u%s%s\n", argv[i], bits,
                bink_setup_reasons[setup], pe.file_ms >> 16, pe.file_ms & 0xffff, pe.file_ls >> 16,
                pe.file_ls & 0xffff, pe.exports, pe.unknown, pe.unknown ? " first=" : "", pe.first_unknown );
    }
    return 0;
}

int main( int argc, char **argv )
{
    if (argc > 1) return show_dlls( argc, argv );
    test_setup();
    test_play();
    test_slow();
    test_failures();
    test_stress();
    test_hybrid();
    test_copy();
    printf( "PASS\n" );
    return 0;
}
