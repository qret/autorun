/*
 * Our Bink player against a corpus of real movies (tests/check_bink_corpus.py):
 * every frame of each file through the calls binkw32.dll makes
 * (source/bink_unix.c), into buffers laid out as RAD's
 * BinkGetFrameBuffersInfo gives them, and its MD5 as ffmpeg -f framemd5
 * prints it (Y, then U, then V, rows without gaps). Then a walk the game's
 * players make: frame one back, a jump back to an earlier frame, one far
 * ahead, and the wrap from the last frame to the first, each frame checked
 * against the first pass. The padding past the picture must repeat its edge.
 *
 *   bink_corpus FILE...   prints "FILE n md5" lines and "[BINK]" lines
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libavutil/md5.h>
#include <libavutil/mem.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "wine/unixlib.h"
#include "../../dlls/binkw32/unixlib.h"

extern const unixlib_entry_t wine_nx_bink_unix_funcs[];
extern const unsigned int wine_nx_bink_unix_count;

void wine_nx_runtime_trace( const char *msg )
{
    fprintf( stderr, "%s\n", msg );
}

#define FAIL(...) do { fprintf( stderr, "FAIL %s: ", path ); fprintf( stderr, __VA_ARGS__ ); \
                       fprintf( stderr, "\n" ); exit( 1 ); } while (0)

struct buffers
{
    unsigned int w, h, cw, ch, bw, bh, cbw, cbh, pitch[3];
    uint8_t *plane[3];   /* Y, Cr, Cb */
};

static void buffers_init( struct buffers *b, unsigned int w, unsigned int h )
{
    unsigned int i, heights[3];

    b->w = w;
    b->h = h;
    b->cw = (w + 1) / 2;
    b->ch = (h + 1) / 2;
    /* as RAD's BinkGetFrameBuffersInfo rounds them */
    b->bw = (w + 7) & ~7u;
    b->bh = (h + 7) & ~7u;
    b->cbw = (b->cw + 7) & ~7u;
    b->cbh = (b->ch + 7) & ~7u;
    /* a pitch wider than the buffer, as a texture's can be */
    b->pitch[0] = b->bw + 32;
    b->pitch[1] = b->pitch[2] = b->cbw + 16;
    heights[0] = b->bh;
    heights[1] = heights[2] = b->cbh;
    for (i = 0; i < 3; i++)
    {
        b->plane[i] = malloc( (size_t)b->pitch[i] * heights[i] );
        memset( b->plane[i], 0xa5, (size_t)b->pitch[i] * heights[i] );
    }
}

static void buffers_params( const struct buffers *b, struct bink_frame_params *p )
{
    unsigned int i;

    for (i = 0; i < 3; i++)
    {
        p->plane[i].data = (UINT64)(uintptr_t)b->plane[i];
        p->plane[i].pitch = b->pitch[i];
        p->plane[i].width = i ? b->cbw : b->bw;
        p->plane[i].height = i ? b->cbh : b->bh;
    }
}

/* framemd5's hash: Y, then U (Cb), then V (Cr). */
static void frame_md5( const struct buffers *b, char out[33] )
{
    static const int order[3] = { 0, 2, 1 };
    struct AVMD5 *md5 = av_md5_alloc();
    uint8_t digest[16];
    unsigned int i, y;

    av_md5_init( md5 );
    for (i = 0; i < 3; i++)
    {
        unsigned int plane = order[i], w = plane ? b->cw : b->w, h = plane ? b->ch : b->h;

        for (y = 0; y < h; y++) av_md5_update( md5, b->plane[plane] + (size_t)y * b->pitch[plane], w );
    }
    av_md5_final( md5, digest );
    av_free( md5 );
    for (i = 0; i < 16; i++) sprintf( out + 2 * i, "%02x", digest[i] );
}

/* Past the picture each row repeats its last pixel and each row its last row. */
static int padding_ok( const struct buffers *b )
{
    unsigned int plane;

    for (plane = 0; plane < 3; plane++)
    {
        unsigned int w = plane ? b->cw : b->w, h = plane ? b->ch : b->h;
        unsigned int bw = plane ? b->cbw : b->bw, bh = plane ? b->cbh : b->bh, x, y;
        const uint8_t *data = b->plane[plane];
        size_t pitch = b->pitch[plane];

        for (y = 0; y < bh; y++)
        {
            const uint8_t *row = data + y * pitch, *src = data + (y < h ? y : h - 1) * pitch;

            for (x = 0; x < bw; x++)
                if (row[x] != src[x < w ? x : w - 1]) return 0;
            /* nothing written past the buffer's width */
            for (; x < pitch; x++) if (row[x] != 0xa5) return 0;
        }
    }
    return 1;
}

/* Frame n, waiting as a game whose clock is ahead would: asked again until it
 * is the one given. */
static int get( const char *path, UINT64 handle, const struct buffers *b, unsigned int n, unsigned int frames )
{
    struct bink_frame_params p;
    unsigned int tries;

    for (tries = 0; tries < 100000; tries++)
    {
        memset( &p, 0, sizeof(p) );
        p.handle = handle;
        p.frame = n;
        buffers_params( b, &p );
        if (wine_nx_bink_unix_funcs[bink_call_frame]( &p )) FAIL( "frame call refused" );
        if (p.result < 0) FAIL( "the decoder gave up at frame %u", n );
        if (p.result == 1 && p.delivered == n) return 1;
        /* an older frame only on the way to n */
        if (p.result == 1 && (n + frames - p.delivered) % frames > 60)
            FAIL( "frame %u given for %u", p.delivered, n );
    }
    FAIL( "frame %u never came", n );
    return 0;
}

int main( int argc, char **argv )
{
    int arg;

    if (wine_nx_bink_unix_count != bink_call_count) return 1;
    for (arg = 1; arg < argc; arg++)
    {
        const char *path = argv[arg];
        struct bink_open_params open;
        struct bink_close_params close;
        struct buffers b;
        char (*hashes)[33], hash[33];
        unsigned int n, frames, walk[64], count = 0, i;
        unsigned char header[44];
        FILE *file = fopen( path, "rb" );

        if (!file || fread( header, 1, sizeof(header), file ) != sizeof(header)) FAIL( "cannot read" );
        fclose( file );
        memset( &open, 0, sizeof(open) );
        open.path = (UINT64)(uintptr_t)path;
        open.name = (UINT64)(uintptr_t)path;
        /* RAD's numbers, from the header as RAD reads them */
        open.frames = header[8] | header[9] << 8 | header[10] << 16 | (unsigned int)header[11] << 24;
        open.width = header[20] | header[21] << 8;
        open.height = header[24] | header[25] << 8;
        open.flags = 0x204400;
        open.codec = BINK_CODEC_BINK1;
        wine_nx_bink_unix_funcs[bink_call_open]( &open );
        if (!open.handle) FAIL( "not opened, reason %u", open.reason );
        frames = open.frames;
        buffers_init( &b, open.width, open.height );
        hashes = calloc( frames + 1, sizeof(*hashes) );
        for (n = 1; n <= frames; n++)
        {
            get( path, open.handle, &b, n, frames );
            frame_md5( &b, hashes[n] );
            if (!padding_ok( &b )) FAIL( "padding of frame %u", n );
            printf( "%s %u %s\n", path, n, hashes[n] );
        }
        /* The walk: on past the end into frame 1 (a loop), one back, an earlier
         * frame (a restart), a later one, and the last ones again. */
        walk[count++] = 1;
        walk[count++] = frames > 2 ? 2 : 1;
        if (frames > 12)
        {
            walk[count++] = 11;
            walk[count++] = 12;
            walk[count++] = 11;   /* one back */
            walk[count++] = 12;
            walk[count++] = 5;    /* back: from frame 1 again */
            walk[count++] = 6;
            walk[count++] = frames / 2;   /* ahead */
            walk[count++] = frames / 2 + 1;
            walk[count++] = frames - 1;
            walk[count++] = frames;
            walk[count++] = 1;    /* the loop */
            walk[count++] = 2;
        }
        for (i = 0; i < count; i++)
        {
            get( path, open.handle, &b, walk[i], frames );
            frame_md5( &b, hash );
            if (strcmp( hash, hashes[walk[i]] )) FAIL( "walk step %u: frame %u differs", i, walk[i] );
        }
        /* BinkCopyToBuffer's YV12 is the frame itself, in RAD's layout
         * (bink_copy.h): the same hash, and the rest of the buffer untouched. */
        if (!(open.width & 1) && !(open.height & 1))
        {
            unsigned int w = open.width, h = open.height, steps[3] = { 1, frames / 2 ? frames / 2 : 1, 2 }, k;
            size_t size = (size_t)w * h * 3 / 2;
            uint8_t *yv12 = malloc( size + 64 );

            for (k = 0; k < 3; k++)
            {
                struct bink_copy_params c;
                struct AVMD5 *md5 = av_md5_alloc();
                uint8_t digest[16];
                unsigned int tries;

                memset( yv12, 0x3c, size + 64 );
                for (tries = 0; tries < 100000; tries++)
                {
                    memset( &c, 0, sizeof(c) );
                    c.handle = open.handle;
                    c.dest = (UINT64)(uintptr_t)yv12;
                    c.pitch = w;
                    c.dest_height = h;
                    c.src_w = w;
                    c.src_h = h;
                    c.flags = 0x8000000f;
                    c.frame = steps[k];
                    if (wine_nx_bink_unix_funcs[bink_call_copy]( &c ) || c.result < 0) FAIL( "copy refused" );
                    if (c.result == 1 && c.delivered == steps[k]) break;
                }
                av_md5_init( md5 );
                av_md5_update( md5, yv12, w * h );
                av_md5_update( md5, yv12 + (size_t)w * h + (size_t)(w / 2) * (h / 2), (w / 2) * (h / 2) );
                av_md5_update( md5, yv12 + (size_t)w * h, (w / 2) * (h / 2) );
                av_md5_final( md5, digest );
                av_free( md5 );
                for (i = 0; i < 16; i++) sprintf( hash + 2 * i, "%02x", digest[i] );
                if (strcmp( hash, hashes[steps[k]] )) FAIL( "YV12 copy of frame %u differs", steps[k] );
                for (i = 0; i < 64; i++) if (yv12[size + i] != 0x3c) FAIL( "YV12 copy past the buffer" );
                /* a copy of a kind RAD keeps: refused, nothing written */
                c.flags = 0x10000003;
                c.dest_height = 1;
                memset( yv12, 0x3c, 16 );
                wine_nx_bink_unix_funcs[bink_call_copy]( &c );
                if (c.result >= 0 || yv12[0] != 0x3c) FAIL( "a scaled copy was taken" );
            }
            free( yv12 );
        }
        close.handle = open.handle;
        if (wine_nx_bink_unix_funcs[bink_call_close]( &close )) FAIL( "close refused" );
        if (!wine_nx_bink_unix_funcs[bink_call_close]( &close )) FAIL( "closed twice" );
        free( hashes );
        for (i = 0; i < 3; i++) free( b.plane[i] );
        fflush( stdout );
    }
    return 0;
}
