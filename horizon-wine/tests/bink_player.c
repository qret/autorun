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

/* ---- binkw32.dll's part, against a RAD of its own ---- */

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
    unsigned int opened, video_off, unix_open, unix_frame, unix_close, notes, locks;
    int refuse_open, frame_result;
    UINT64 next_handle, closed;
    struct bink_open_params open;
    struct bink_frame_params frame;
    char note[200], path[64];
} rad;

static void *WINAPI rad_open( const char *name, UINT32 flags )
{
    UINT32 *bink = rad.bink[rad.opened++ % 8];

    (void)name;
    (void)flags;
    bink[0] = 64;
    bink[1] = 36;
    bink[2] = 300;
    bink[3] = 1;
    return bink;
}

static INT32 rad_video_off( void *bink ) { (void)bink; rad.video_off++; return 0; }
static void lock( void ) { rad.locks++; }
static void unlock( void ) { rad.locks--; }
static char *unix_name( const char *name ) { char *s = malloc( strlen( name ) + 6 ); sprintf( s, "unix:%s", name ); return s; }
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
    h->open = rad_open;
    h->video_off = rad_video_off;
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

static void test_hybrid( void )
{
    static uint8_t planes[2][4][64 * 40];
    struct bink_hybrid h;
    struct bink_framebuffers fb;
    UINT32 *bink, *other;
    unsigned int i;
    char memory_file[16] = "BIKi";

    /* Without the runtime's half: RAD's, all of it. */
    hybrid_init( &h, 0 );
    bink = bink_hybrid_open( &h, "a.bik", BINK_NOFRAMEBUFFERS );
    CHECK( bink && !rad.unix_open && !rad.video_off );

    /* RAD keeping its own buffers: RAD's too, said once. */
    hybrid_init( &h, 1 );
    bink = bink_hybrid_open( &h, "a.bik", 0x4000 );
    CHECK( bink && !rad.unix_open && !rad.video_off && strstr( rad.note, "reason=own-buffers" ) );
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame && bink_hybrid_rects( &h, bink, 3 ) == 3 );

    /* The runtime refusing the file: RAD's video stays on. */
    hybrid_init( &h, 1 );
    rad.refuse_open = 1;
    bink = bink_hybrid_open( &h, "b.bik", 0x204400 );
    CHECK( bink && rad.unix_open == 1 && !rad.video_off && !h.movies[0].bink );
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame );

    /* Ours: RAD's numbers and the Unix name go to the runtime, RAD's video goes off. */
    hybrid_init( &h, 1 );
    bink = bink_hybrid_open( &h, "c.bik", 0x204400 );
    CHECK( rad.unix_open == 1 && rad.video_off == 1 );
    CHECK( rad.open.width == 64 && rad.open.height == 36 && rad.open.frames == 300 && rad.open.flags == 0x204400 );
    CHECK( !strcmp( rad.path, "unix:c.bik" ) && !rad.open.data );
    /* no buffers yet: nothing to do */
    bink_hybrid_frame( &h, bink );
    CHECK( !rad.unix_frame );
    fb_init( &fb, planes, 0 );
    bink_hybrid_buffers( &h, bink, &fb );
    /* each frame into the set not shown, whose index FrameNum then says */
    for (i = 1; i <= 4; i++)
    {
        unsigned int set = i % 2;

        bink[3] = i;
        bink_hybrid_frame( &h, bink );
        CHECK( rad.unix_frame == i && rad.frame.frame == i );
        CHECK( rad.frame.plane[0].data == (UINT_PTR)planes[set][0] && rad.frame.plane[0].pitch == 64 &&
               rad.frame.plane[0].width == 64 && rad.frame.plane[0].height == 40 );
        CHECK( rad.frame.plane[1].data == (UINT_PTR)planes[set][1] && rad.frame.plane[2].data == (UINT_PTR)planes[set][2] &&
               rad.frame.plane[1].width == 32 && rad.frame.plane[1].height == 24 );
        CHECK( fb.FrameNum == set && planes[set][0][0] == i );
        /* a new picture, said once */
        CHECK( bink_hybrid_rects( &h, bink, 0 ) == 1 && !bink_hybrid_rects( &h, bink, 0 ) );
    }
    /* none ready: FrameNum and BinkGetRects as they were, even if RAD says otherwise */
    rad.frame_result = 0;
    bink[3] = 5;
    bink_hybrid_frame( &h, bink );
    CHECK( fb.FrameNum == 0 && !bink_hybrid_rects( &h, bink, 2 ) );
    rad.frame_result = 1;
    bink_hybrid_frame( &h, bink );
    CHECK( fb.FrameNum == 1 && bink_hybrid_rects( &h, bink, 2 ) == 2 );

    /* A second movie from memory, with an A plane the file does not fill. */
    memory_file[4] = 0x10;
    other = bink_hybrid_open( &h, memory_file, 0x4304400 );
    CHECK( other && rad.unix_open == 2 && rad.video_off == 2 );
    CHECK( rad.open.data == (UINT_PTR)memory_file && rad.open.size == 0x18 && !rad.open.path );
    {
        struct bink_framebuffers fb2;
        static uint8_t planes2[2][4][64 * 40];

        fb_init( &fb2, planes2, 1 );
        bink_hybrid_buffers( &h, other, &fb2 );
        other[3] = 1;
        bink_hybrid_frame( &h, other );
        CHECK( planes2[1][3][0] == 0xff && planes2[1][3][64 * 40 - 1] == 0xff && !planes2[0][3][0] );
        CHECK( fb.FrameNum == 1 );   /* the first movie's left alone */
    }

    /* closed: the runtime's handle goes back, and the movie is RAD's again */
    bink_hybrid_close( &h, bink );
    CHECK( rad.unix_close == 1 && rad.closed == 1 );
    i = rad.unix_frame;
    bink_hybrid_frame( &h, bink );
    CHECK( rad.unix_frame == i && bink_hybrid_rects( &h, bink, 4 ) == 4 );
    bink_hybrid_close( &h, bink );
    CHECK( rad.unix_close == 1 );

    /* no more than BINK_HYBRID_MOVIES at once; the next stays RAD's */
    for (i = 0; i < BINK_HYBRID_MOVIES - 1; i++) bink_hybrid_open( &h, "d.bik", 0x204400 );
    i = rad.video_off;
    bink_hybrid_open( &h, "e.bik", 0x204400 );
    CHECK( rad.video_off == i && strstr( rad.note, "reason=movies" ) );
    CHECK( !rad.locks );
}

/* ---- whether a game gets the player (runtime.c, runtime_bink_prepare) ---- */

#include "bink_setup.h"

static void test_setup( void )
{
    static const char dmc[] = "f62671dd9a5fedbf6434f519a24e95a07848db0f72142d9cac71512cb716bfea";
    static const char other[] = "f62671dd9a5fedbf6434f519a24e95a07848db0f72142d9cac71512cb716bfeb";
    unsigned char digest[32];
    char out[64], hex[65];
    unsigned int i;

    CHECK( bink_setup_decide( 1, 1, 1, 1, dmc ) == BINK_SETUP_ON );
    CHECK( bink_setup_decide( 0, 1, 1, 1, dmc ) == BINK_SETUP_NONE );
    CHECK( bink_setup_decide( 1, 0, 1, 1, dmc ) == BINK_SETUP_NONE );
    CHECK( bink_setup_decide( 1, 1, 0, 1, dmc ) == BINK_SETUP_OFF );
    CHECK( bink_setup_decide( 1, 1, 1, 0, dmc ) == BINK_SETUP_NO_MODULE );
    CHECK( bink_setup_decide( 1, 1, 1, 1, other ) == BINK_SETUP_VERSION );
    CHECK( bink_setup_decide( 1, 1, 1, 1, NULL ) == BINK_SETUP_VERSION );
    CHECK( !bink_setup_setting( "0" ) && !bink_setup_setting( "off" ) && !bink_setup_setting( "OFF" ) &&
           !bink_setup_setting( "false" ) && bink_setup_setting( "1" ) && bink_setup_setting( "on" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), NULL ) && !strcmp( out, "binkw32=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "" ) && !strcmp( out, "binkw32=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "d3d11=n" ) && !strcmp( out, "d3d11=n;binkw32=b,n" ) );
    CHECK( bink_setup_overrides( out, sizeof(out), "mybinkw32x=n" ) && !strcmp( out, "mybinkw32x=n;binkw32=b,n" ) );
    /* named there already, by whoever: left as it is */
    CHECK( !bink_setup_overrides( out, sizeof(out), "binkw32=n" ) );
    CHECK( !bink_setup_overrides( out, sizeof(out), "d3d11=n;binkw32.dll=d" ) );
    CHECK( !bink_setup_overrides( out, sizeof(out), "dsound,binkw32=n" ) );
    /* does not fit */
    memset( hex, 'a', 60 );
    hex[60] = 0;
    CHECK( !bink_setup_overrides( out, sizeof(out), hex ) );
    for (i = 0; i < 32; i++) digest[i] = (unsigned char)(i * 37 + 5);
    bink_setup_hex( digest, hex );
    CHECK( !strncmp( hex, "052a4f7499", 10 ) && strlen( hex ) == 64 );
}

int main( void )
{
    test_setup();
    test_play();
    test_slow();
    test_failures();
    test_stress();
    test_hybrid();
    printf( "PASS\n" );
    return 0;
}
