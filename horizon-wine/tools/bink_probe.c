/*
 * What a version of RAD's binkw32.dll does, for bink_versions.h: run on
 * Windows (or a PC with the game) against a copy of the game's DLL and one of
 * its movies, read-only:
 *
 *   bink_probe.exe RAD_DLL MOVIE OUTDIR DUMPFRAME [MAXFRAMES]
 *
 * Built with llvm-mingw: i686-w64-mingw32-clang -O1 -o bink_probe.exe
 * bink_probe.c -ladvapi32. It prints
 *  - the BINK structure's first words, BinkGetSummary's and BinkGetRealtime's
 *    (how many bytes each writes, where width, height, frames and the frame
 *    number are);
 *  - per frame the MD5 of RAD's YUV as ffmpeg -f framemd5 hashes yuv420p
 *    (compare: ffmpeg -i MOVIE -f framemd5 -pix_fmt yuv420p -);
 *  - the BINK words from 13 on after BinkGetRects (NumRects and the
 *    rectangles: 1.99r has them at 0x3c and 0x40);
 *  - with the game's own buffers, BINKFRAMEBUFFERS as BinkGetFrameBuffersInfo
 *    fills it and FrameNum over BinkDoFrame, with RAD's video on and off;
 * and writes yv12.raw and typeNN.raw (each BinkCopyToBuffer surface type of
 * frame DUMPFRAME) to OUTDIR for tests/bink_copy_rad.c. RAD's copies do not
 * clip to the buffer: a copy past its end is the caller's to avoid.
 *
 * Copyright 2026 the Autorun fork
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */
#include <windows.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *(WINAPI *open_fn)( const char *, unsigned int );
typedef void (WINAPI *close_fn)( void * );
typedef int (WINAPI *doframe_fn)( void * );
typedef void (WINAPI *next_fn)( void * );
typedef int (WINAPI *copy_fn)( void *, void *, int, unsigned int, unsigned int, unsigned int, unsigned int );
typedef int (WINAPI *rects_fn)( void *, unsigned int );
typedef void (WINAPI *info_fn)( void *, void * );
typedef int (WINAPI *onoff_fn)( void *, int );
typedef void (WINAPI *track_fn)( unsigned int, unsigned int * );
typedef void (WINAPI *goto_fn)( void *, unsigned int, int );
typedef int (WINAPI *wait_fn)( void * );

static HMODULE rad;
static void *get( const char *name )
{
    void *p = GetProcAddress( rad, name );
    if (!p) { printf( "missing %s\n", name ); exit( 2 ); }
    return p;
}

static void md5( const unsigned char *a, size_t na, const unsigned char *b, size_t nb, const unsigned char *c, size_t nc,
                 char out[33] )
{
    HCRYPTPROV prov;
    HCRYPTHASH hash;
    unsigned char d[16];
    DWORD len = 16;
    int i;

    CryptAcquireContextA( &prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT );
    CryptCreateHash( prov, CALG_MD5, 0, 0, &hash );
    CryptHashData( hash, a, (DWORD)na, 0 );
    CryptHashData( hash, b, (DWORD)nb, 0 );
    CryptHashData( hash, c, (DWORD)nc, 0 );
    CryptGetHashParam( hash, HP_HASHVAL, d, &len, 0 );
    CryptDestroyHash( hash );
    CryptReleaseContext( prov, 0 );
    for (i = 0; i < 16; i++) sprintf( out + 2 * i, "%02x", d[i] );
}

static void dump_u32( const char *what, const void *p, int count )
{
    const unsigned int *u = p;
    int i;

    printf( "%s:", what );
    for (i = 0; i < count; i++) printf( " %u", u[i] );
    printf( "\n" );
}

static int written( const unsigned char *p, int size )
{
    while (size && p[size - 1] == 0xcc) size--;
    return size;
}

static void save( const char *dir, const char *name, const void *data, size_t size )
{
    char path[MAX_PATH];
    FILE *f;

    snprintf( path, sizeof(path), "%s\\%s", dir, name );
    f = fopen( path, "wb" );
    fwrite( data, 1, size, f );
    fclose( f );
}

int main( int argc, char **argv )
{
    open_fn open; close_fn close; doframe_fn doframe; next_fn next; copy_fn copy; rects_fn rects; info_fn summary;
    onoff_fn video; track_fn track; goto_fn go; wait_fn wait;
    void (WINAPI *realtime)( void *, void *, unsigned int );
    void (WINAPI *fbinfo)( void *, void * );
    void (WINAPI *regfb)( void *, void * );
    unsigned char buf[1024], *bink;
    unsigned int w, h, frames, n, dumpframe, maxframes, cw, ch, type;
    unsigned char *yv12, *rgb;
    char hash[33], name[64];
    LARGE_INTEGER f0, f1, freq;

    setvbuf( stdout, NULL, _IONBF, 0 );
    if (argc < 5) return 1;
    dumpframe = atoi( argv[4] );
    maxframes = argc > 5 ? atoi( argv[5] ) : 100000;
    if (!(rad = LoadLibraryA( argv[1] ))) { printf( "no dll\n" ); return 2; }
    open = get( "_BinkOpen@8" ); close = get( "_BinkClose@4" ); doframe = get( "_BinkDoFrame@4" );
    next = get( "_BinkNextFrame@4" ); copy = get( "_BinkCopyToBuffer@28" ); rects = get( "_BinkGetRects@8" );
    summary = get( "_BinkGetSummary@8" ); realtime = get( "_BinkGetRealtime@12" ); video = get( "_BinkSetVideoOnOff@8" );
    track = get( "_BinkSetSoundTrack@8" ); fbinfo = get( "_BinkGetFrameBuffersInfo@8" );
    regfb = get( "_BinkRegisterFrameBuffers@8" ); go = get( "_BinkGoto@12" ); wait = get( "_BinkWait@4" );
    (void)wait; (void)go;
    track( 0, NULL );
    QueryPerformanceFrequency( &freq );

    /* --- 1: RAD's own buffers, copies of each surface type, YUV hashes --- */
    if (!(bink = open( argv[2], 0 ))) { printf( "open failed\n" ); return 3; }
    dump_u32( "bink[0..24]", bink, 24 );
    w = ((unsigned int *)bink)[0]; h = ((unsigned int *)bink)[1]; frames = ((unsigned int *)bink)[2];
    memset( buf, 0xcc, sizeof(buf) );
    summary( bink, buf );
    printf( "summary bytes=%d\n", written( buf, sizeof(buf) ) );
    dump_u32( "summary", buf, 32 );
    memset( buf, 0xcc, sizeof(buf) );
    realtime( bink, buf, 0 );
    printf( "realtime bytes=%d\n", written( buf, sizeof(buf) ) );
    dump_u32( "realtime", buf, 16 );
    cw = (w + 1) / 2; ch = (h + 1) / 2;
    yv12 = malloc( (size_t)w * h * 2 + 64 );
    rgb = malloc( (size_t)w * h * 4 + 64 );
    for (n = 1; n <= frames && n <= maxframes; n++)
    {
        int r;
        unsigned int fn;

        QueryPerformanceCounter( &f0 );
        doframe( bink );
        QueryPerformanceCounter( &f1 );
        fn = ((unsigned int *)bink)[3];
        memset( buf, 0xcc, sizeof(buf) );
        realtime( bink, buf, 0 );
        r = rects( bink, 0 );
        if (n <= 3 || n == dumpframe)
        {
            printf( "frame %u fieldFrameNum=%u realtimeFrameNum=%u rects=%d doframe_us=%lld\n", n, fn,
                    ((unsigned int *)buf)[0], r, (f1.QuadPart - f0.QuadPart) * 1000000 / freq.QuadPart );
            dump_u32( "  bink[13..13+40]", bink + 13 * 4, 40 );
        }
        memset( yv12, 0, (size_t)w * h * 2 );
        copy( bink, yv12, w, h, 0, 0, 15 | 0x80000000 );
        /* YV12 as RAD lays it out: Y w*h, then V, then U, pitch w/2 */
        md5( yv12, (size_t)w * h, yv12 + (size_t)w * h + (size_t)(w / 2) * (h / 2), (size_t)cw * ch,
             yv12 + (size_t)w * h, (size_t)cw * ch, hash );
        printf( "md5 %u %s\n", n, hash );
        if (n == dumpframe)
        {
            save( argv[3], "yv12.raw", yv12, (size_t)w * h * 2 );
            for (type = 0; type <= 14; type++)
            {
                int ret;

                memset( rgb, 0x5a, (size_t)w * h * 4 );
                ret = copy( bink, rgb, w * 4, h, 0, 0, type | 0x80000000 );
                snprintf( name, sizeof(name), "type%02u.raw", type );
                save( argv[3], name, rgb, (size_t)w * h * 4 );
                printf( "copy type %u ret=%d\n", type, ret );
            }
            {
                typedef int (WINAPI *rect_fn)( void *, void *, int, unsigned int, unsigned int, unsigned int, unsigned int,
                                               unsigned int, unsigned int, unsigned int, unsigned int );
                rect_fn copyrect = get( "_BinkCopyToBufferRect@44" );
                int ret;

                memset( rgb, 0x5a, (size_t)w * h * 4 );
                ret = copyrect( bink, rgb, w * 4, h, 100, 50, 16, 8, 64, 32, 3 | 0x80000000 );
                save( argv[3], "rect.raw", rgb, (size_t)w * h * 4 );
                printf( "copyrect ret=%d\n", ret );
            }
        }
        if (n != frames) next( bink );
    }
    close( bink );

    /* --- 2: the game's buffers (NOFRAMEBUFFERS), then video off --- */
    if (!(bink = open( argv[2], 0x400 ))) { printf( "open2 failed\n" ); return 3; }
    {
        unsigned int fb[0x78 / 4 + 64];
        unsigned int i, s;

        memset( fb, 0xcc, sizeof(fb) );
        fbinfo( bink, fb );
        printf( "fbinfo bytes=%d\n", written( (unsigned char *)fb, sizeof(fb) ) );
        dump_u32( "fbinfo", fb, 0x78 / 4 );
        for (s = 0; s < fb[0] && s < 2; s++)
            for (i = 0; i < 4; i++)
            {
                unsigned int *plane = &fb[6 + s * 12 + i * 3];
                unsigned int pw = i == 1 || i == 2 ? fb[3] : fb[1], ph = i == 1 || i == 2 ? fb[4] : fb[2];

                if (!plane[0]) { plane[1] = 0; continue; }
                plane[1] = (unsigned int)(UINT_PTR)malloc( pw * ph );
                plane[2] = pw;
            }
        regfb( bink, fb );
        for (n = 1; n <= 4 && n <= frames; n++)
        {
            doframe( bink );
            printf( "fb frame %u FrameNum(index)=%u rects=%d\n", n, fb[5], rects( bink, 0 ) );
            next( bink );
        }
        video( bink, 0 );
        for (; n <= 12 && n <= frames; n++)
        {
            QueryPerformanceCounter( &f0 );
            doframe( bink );
            QueryPerformanceCounter( &f1 );
            printf( "off frame %u field=%u index=%u rects=%d doframe_us=%lld\n", n, ((unsigned int *)bink)[3], fb[5],
                    rects( bink, 0 ), (f1.QuadPart - f0.QuadPart) * 1000000 / freq.QuadPart );
            next( bink );
        }
    }
    close( bink );

    /* --- 3: video off before the first frame, RAD's own buffers --- */
    if (!(bink = open( argv[2], 0 ))) { printf( "open3 failed\n" ); return 3; }
    video( bink, 0 );
    for (n = 1; n <= 3 && n <= frames; n++)
    {
        int r;

        doframe( bink );
        memset( buf, 0xcc, sizeof(buf) );
        realtime( bink, buf, 0 );
        r = rects( bink, 0 );
        printf( "off-from-start frame %u field=%u realtime=%u rects=%d\n", n, ((unsigned int *)bink)[3],
                ((unsigned int *)buf)[0], r );
        dump_u32( "  bink[13..21]", bink + 13 * 4, 8 );
        next( bink );
    }
    /* BinkGoto with video off: the frame it lands on */
    go( bink, 40, 0 );
    printf( "goto 40 with video off: field=%u\n", ((unsigned int *)bink)[3] );
    doframe( bink );
    printf( "doframe after goto: field=%u\n", ((unsigned int *)bink)[3] );
    close( bink );
    printf( "done\n" );
    return 0;
}
