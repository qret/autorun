/*
 * binkw32.dll's part between RAD's DLL and the runtime's decoder (main.c).
 * Nothing here calls Windows, RAD or the runtime but through the table in
 * struct bink_hybrid, so the host test (horizon-wine/tests/bink_hybrid.c)
 * runs it against a RAD of its own.
 *
 * What RAD's DLL 1.99r does with the frame buffers a game registers
 * (from its code): BinkGetFrameBuffersInfo
 * gives two sets of planes (one for a movie of one frame), Y and A as wide as
 * the movie rounded up to 8, Cr and Cb half that rounded up to 8;
 * BinkRegisterFrameBuffers keeps the game's structure, not a copy; and each
 * decoded frame goes into the set the shown one is not, whose index RAD then
 * writes to FrameNum, where the game reads it after BinkGetRects said there
 * is a new picture. With RAD's video off this does the same with our frame.
 */

#ifndef __WINE_BINKW32_HYBRID_H
#define __WINE_BINKW32_HYBRID_H

/* BinkOpen's flags (bink.h 1.9x) */
#define BINK_ALPHA          0x00100000
#define BINK_NOFRAMEBUFFERS 0x00000400
#define BINK_FROMMEMORY     0x04000000

/* The BINK structure's first fields, as DmC reads them. */
#define BINK_WIDTH     0
#define BINK_HEIGHT    1
#define BINK_FRAMES    2
#define BINK_FRAMENUM  3
#define BINK_FIELD( bink, index ) (((const volatile UINT32 *)(bink))[index])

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

#define BINK_HYBRID_MOVIES 8

struct bink_hybrid_movie
{
    void *bink;
    UINT64 handle;                       /* the runtime's; 0 while it opens */
    struct bink_framebuffers *buffers;   /* the game's, as RAD keeps them */
    int fresh;                           /* a frame given since BinkGetRects */
    void *alpha_done[2];                 /* an A plane filled already */
};

struct bink_hybrid
{
    void *self;
    int native;                          /* the runtime's half answered */
    void *(WINAPI *open)( const char *name, UINT32 flags );
    INT32 (*video_off)( void *bink );
    int (*call)( unsigned int code, void *params );
    char *(*unix_name)( const char *name );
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

static void *bink_hybrid_open( struct bink_hybrid *h, const char *name, UINT32 flags )
{
    void *bink = h->open( name, flags );
    const char *shown = (flags & BINK_FROMMEMORY) ? "<memory>" : name;
    struct bink_open_params params;
    struct bink_hybrid_movie *movie = NULL;
    char *unix_name = NULL;
    unsigned int i;

    if (!bink || !h->native) return bink;
    /* A game that lets RAD keep its own buffers reads the pictures through
     * BinkCopyToBuffer and the like, which have nothing with RAD's video off. */
    if (!(flags & BINK_NOFRAMEBUFFERS))
    {
        h->note( "fallback %s reason=own-buffers: RAD's decoder shows it", shown );
        return bink;
    }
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
        if (!(unix_name = h->unix_name( name )))
        {
            h->note( "fallback %s reason=path: RAD's decoder shows it", shown );
            return bink;
        }
        params.path = (UINT_PTR)unix_name;
        params.name = (UINT_PTR)name;
    }
    params.width = BINK_FIELD( bink, BINK_WIDTH );
    params.height = BINK_FIELD( bink, BINK_HEIGHT );
    params.frames = BINK_FIELD( bink, BINK_FRAMES );
    params.flags = flags;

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
    h->video_off( bink );
    h->lock();
    movie->handle = params.handle;
    h->unlock();
    return bink;
}

/* After RAD's BinkDoFrame: the frame its clock is at into the set of buffers
 * not shown. */
static void bink_hybrid_frame( struct bink_hybrid *h, void *bink )
{
    struct bink_hybrid_movie *movie;
    struct bink_frame_params params;
    struct bink_framebuffers *fb;
    struct bink_frame_planes *set;
    unsigned int index;
    void *alpha_done;

    h->lock();
    movie = bink_hybrid_find( h, bink );
    fb = movie ? movie->buffers : NULL;
    if (!fb || fb->TotalFrames < 1 || fb->TotalFrames > 2)
    {
        h->unlock();
        return;
    }
    index = fb->TotalFrames == 2 && !fb->FrameNum ? 1 : 0;
    set = &fb->Frames[index];
    memset( &params, 0, sizeof(params) );
    params.handle = movie->handle;
    alpha_done = movie->alpha_done[index];
    h->unlock();
    if (!set->YPlane.Buffer) return;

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
    params.frame = BINK_FIELD( bink, BINK_FRAMENUM );
    if (h->call( bink_call_frame, &params ) || params.result != 1) return;

    /* A movie without alpha in buffers the game made with one: opaque, as
     * RAD leaves it for a movie it decodes without its alpha plane. */
    if (set->APlane.Allocate && set->APlane.Buffer && alpha_done != set->APlane.Buffer &&
        set->APlane.BufferPitch >= fb->YABufferWidth)
    {
        unsigned int y;

        for (y = 0; y < fb->YABufferHeight; y++)
            memset( (char *)set->APlane.Buffer + (size_t)y * set->APlane.BufferPitch, 0xff, fb->YABufferWidth );
    }
    h->lock();
    if ((movie = bink_hybrid_find( h, bink )) && movie->buffers == fb)
    {
        fb->FrameNum = index;
        movie->fresh = 1;
        movie->alpha_done[index] = set->APlane.Buffer;
    }
    h->unlock();
}

/* RAD's BinkGetRects with its video off has nothing new to say: a frame we
 * gave since the last call is a new picture, and none is none. */
static INT32 bink_hybrid_rects( struct bink_hybrid *h, void *bink, INT32 rad )
{
    struct bink_hybrid_movie *movie;
    int fresh;

    h->lock();
    if (!(movie = bink_hybrid_find( h, bink )))
    {
        h->unlock();
        return rad;
    }
    fresh = movie->fresh;
    movie->fresh = 0;
    h->unlock();
    return fresh ? (rad > 0 ? rad : 1) : 0;
}

static void bink_hybrid_buffers( struct bink_hybrid *h, void *bink, struct bink_framebuffers *buffers )
{
    struct bink_hybrid_movie *movie;

    h->lock();
    if ((movie = bink_hybrid_find( h, bink )))
    {
        movie->buffers = buffers;
        movie->alpha_done[0] = movie->alpha_done[1] = NULL;
    }
    h->unlock();
}

static void bink_hybrid_close( struct bink_hybrid *h, void *bink )
{
    struct bink_close_params params = { 0 };
    struct bink_hybrid_movie *movie;

    h->lock();
    if ((movie = bink_hybrid_find( h, bink )))
    {
        params.handle = movie->handle;
        memset( movie, 0, sizeof(*movie) );
    }
    h->unlock();
    if (params.handle) h->call( bink_call_close, &params );
}

#endif
