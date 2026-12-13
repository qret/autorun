/*
 * bink_copy.h against what RAD's own BinkCopyToBuffer wrote for the same frame
 * (horizon-wine/tools/bink_probe.c: yv12.raw, RAD's YUV of the frame, and
 * typeNN.raw, its copy in each surface type at a pitch of width * 4).
 *
 *   bink_copy_rad DIR WIDTH HEIGHT
 *
 * Per type the largest and the mean difference per channel; fails past 3 for
 * the 24 and 32-bit types, past two steps of their bits for the 16-bit ones
 * (RAD dithers them in a 4x4 pattern, this does not),
 * on any byte of YV12 or on a fourth byte not RAD's.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../dlls/binkw32/bink_copy.h"

static unsigned char *load( const char *dir, const char *name, size_t size )
{
    char path[1024];
    unsigned char *data = malloc( size );
    FILE *f;

    snprintf( path, sizeof(path), "%s/%s", dir, name );
    if (!(f = fopen( path, "rb" )) || fread( data, 1, size, f ) != size)
    {
        printf( "FAIL: cannot read %s\n", path );
        exit( 1 );
    }
    fclose( f );
    return data;
}

static void channels( unsigned int type, const unsigned char *p, int c[4] )
{
    unsigned int v = p[0] | p[1] << 8;

    switch (type)
    {
    case BINK_SURFACE_24: case BINK_SURFACE_32: case BINK_SURFACE_32A:
        c[0] = p[2]; c[1] = p[1]; c[2] = p[0]; c[3] = type == BINK_SURFACE_24 ? 0 : p[3]; break;
    case BINK_SURFACE_24R: case BINK_SURFACE_32R: case BINK_SURFACE_32RA:
        c[0] = p[0]; c[1] = p[1]; c[2] = p[2]; c[3] = type == BINK_SURFACE_24R ? 0 : p[3]; break;
    case BINK_SURFACE_565: c[0] = v >> 11; c[1] = (v >> 5) & 63; c[2] = v & 31; c[3] = 0; break;
    default: c[0] = (v >> 10) & 31; c[1] = (v >> 5) & 31; c[2] = v & 31; c[3] = v >> 15; break;
    }
}

int main( int argc, char **argv )
{
    static const unsigned int types[] = { 1, 2, 3, 4, 5, 6, 8, 9, 10 };
    unsigned int w, h, cw, ch, i, x, y, failed = 0;
    unsigned char *yv12, *ours;
    struct bink_copy_frame f;

    if (argc < 4) return 2;
    w = atoi( argv[2] );
    h = atoi( argv[3] );
    cw = (w + 1) / 2;
    ch = (h + 1) / 2;
    yv12 = load( argv[1], "yv12.raw", (size_t)w * h + 2 * (size_t)cw * ch );
    f.plane[0] = yv12;
    f.plane[2] = yv12 + (size_t)w * h;               /* V */
    f.plane[1] = yv12 + (size_t)w * h + (size_t)cw * ch;  /* U */
    f.stride[0] = w;
    f.stride[1] = f.stride[2] = cw;
    f.width = w;
    f.height = h;
    ours = malloc( (size_t)w * h * 4 );
    for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
    {
        unsigned int type = types[i], bpp = bink_copy_supported( type | BINK_COPY_ALL );
        unsigned int limit = bpp == 2 ? 2 : 3, worst = 0;
        double sum = 0;
        char name[32];
        unsigned char *rad;

        snprintf( name, sizeof(name), "type%02u.raw", type );
        rad = load( argv[1], name, (size_t)w * h * 4 );
        memset( ours, 0x5a, (size_t)w * h * 4 );
        if (bink_copy( &f, 0, 0, w, h, ours, (size_t)w * 4, h, 0, 0, type | BINK_COPY_ALL )) failed = 1;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
                size_t at = (size_t)y * w * 4 + (size_t)x * bpp;
                int a[4], b[4], k;

                channels( type, rad + at, a );
                channels( type, ours + at, b );
                for (k = 0; k < 4; k++)
                {
                    unsigned int d = abs( a[k] - b[k] );

                    if (k == 3 && d) worst = 99;
                    if (d > worst) worst = d;
                    sum += d;
                }
            }
        /* nothing past the row RAD writes */
        for (y = 0; y < h; y++)
            for (x = w * bpp; x < w * 4; x++)
                if (ours[(size_t)y * w * 4 + x] != 0x5a) worst = 99;
        printf( "type %2u: max %u mean %.3f%s\n", type, worst, sum / ((double)w * h * 3), worst > limit ? " FAIL" : "" );
        if (worst > limit) failed = 1;
        free( rad );
    }
    /* YV12: RAD's own layout, byte for byte. */
    memset( ours, 0x5a, (size_t)w * h * 2 );
    bink_copy( &f, 0, 0, w, h, ours, w, h, 0, 0, BINK_SURFACE_YV12 | BINK_COPY_ALL );
    if (memcmp( ours, yv12, (size_t)w * h + 2 * (size_t)cw * ch ))
    {
        printf( "type 15: FAIL, not RAD's layout\n" );
        failed = 1;
    }
    else printf( "type 15: same bytes\n" );
    printf( "%s\n", failed ? "FAIL" : "PASS" );
    return failed;
}
