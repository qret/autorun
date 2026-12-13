/*
 * binkw32.dll: RAD's Bink DLL with the pictures decoded natively
 *
 * RAD's DLL decodes a frame on the thread that asks for it. DmC asks on its
 * render thread, and under FEX that decode alone takes a whole core: its
 * movies ran at 4-9 frames a second. This DLL takes
 * the game's binkw32.dll place (the runtime sets WINEDLLOVERRIDES for a game
 * whose DLL it knows, horizon-wine/source/runtime.c, runtime_bink_prepare),
 * loads a copy of RAD's DLL under another name and hands every export on to
 * it, so the file, the sound, the clock, BinkGoto and the BINK structure stay
 * RAD's. Only the video is ours: RAD's is turned off (BinkSetVideoOnOff) for
 * a movie the runtime's decoder opened (horizon-wine/source/bink_unix.c,
 * FFmpeg on a native thread of its own, ahead of the game), and BinkDoFrame
 * copies the frame RAD's clock asks for into the buffers the game registered.
 * A movie the runtime cannot decode stays all RAD's, and so does every movie
 * of a game that does not register its own frame buffers.
 *
 * Copyright 2026 the Autorun fork
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef BINK_PC
#include <windows.h>
#else
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "wine/unixlib.h"
#endif
#include "unixlib.h"
#include "hybrid.h"

/* RAD's exports, by ordinal (binkw32.spec). The thunks jump through this. */
void *rad_funcs[77];

static const char *const rad_names[77] =
{
    "_BinkBufferBlit@12", "_BinkBufferCheckWinPos@12", "_BinkBufferClear@8", "_BinkBufferClose@4",
    "_BinkBufferGetDescription@4", "_BinkBufferGetError@0", "_BinkBufferLock@4", "_BinkBufferOpen@16",
    "_BinkBufferSetDirectDraw@8", "_BinkBufferSetHWND@8", "_BinkBufferSetOffset@12", "_BinkBufferSetResolution@12",
    "_BinkBufferSetScale@12", "_BinkBufferUnlock@4", "_BinkCheckCursor@20", "_BinkClose@4", "_BinkCloseTrack@4",
    "_BinkControlBackgroundIO@8", "_BinkControlPlatformFeatures@8", "_BinkCopyToBuffer@28",
    "_BinkCopyToBufferRect@44", "_BinkDDSurfaceType@4", "_BinkDX8SurfaceType@4", "_BinkDX9SurfaceType@4",
    "_BinkDoFrame@4", "_BinkDoFrameAsync@12", "_BinkDoFrameAsyncWait@8", "_BinkDoFramePlane@8",
    "_BinkFreeGlobals@0", "_BinkGetError@0", "_BinkGetFrameBuffersInfo@8", "_BinkGetKeyFrame@12",
    "_BinkGetPalette@4", "_BinkGetPlatformInfo@8", "_BinkGetRealtime@12", "_BinkGetRects@8", "_BinkGetSummary@8",
    "_BinkGetTrackData@8", "_BinkGetTrackID@8", "_BinkGetTrackMaxSize@8", "_BinkGetTrackType@8", "_BinkGoto@12",
    "_BinkIsSoftwareCursor@8", "_BinkLogoAddress@0", "_BinkNextFrame@4", "_BinkOpen@8", "_BinkOpenDirectSound@4",
    "_BinkOpenMiles@4", "_BinkOpenTrack@8", "_BinkOpenWaveOut@4", "_BinkOpenWithOptions@12", "_BinkOpenXAudio2@4",
    "_BinkPause@8", "_BinkRegisterFrameBuffers@8", "_BinkRequestStopAsyncThread@4", "_BinkRestoreCursor@4",
    "_BinkService@4", "_BinkSetError@4", "_BinkSetFileOffset@8", "_BinkSetFrameRate@8", "_BinkSetIO@4",
    "_BinkSetIOSize@4", "_BinkSetMemory@8", "_BinkSetPan@12", "_BinkSetSimulate@4", "_BinkSetSoundOnOff@8",
    "_BinkSetSoundSystem@8", "_BinkSetSoundTrack@8", "_BinkSetSpeakerVolumes@20", "_BinkSetVideoOnOff@8",
    "_BinkSetVolume@12", "_BinkSetWillLoop@8", "_BinkShouldSkip@4", "_BinkStartAsyncThread@8", "_BinkWait@4",
    "_BinkWaitStopAsyncThread@4", "_RADTimerRead@0",
};

/* An export we do not change is a jump to RAD's: the stack, the arguments
 * and whatever RAD returns pass as they are, whatever the function. */
#define THUNK( name, args, index ) \
    __asm__( ".text\n\t.globl _thunk_" #name "@" #args "\n_thunk_" #name "@" #args ":\n\t" \
             "jmp *_rad_funcs+" #index "*4\n" );
THUNK( BinkBufferBlit, 12, 0 )
THUNK( BinkBufferCheckWinPos, 12, 1 )
THUNK( BinkBufferClear, 8, 2 )
THUNK( BinkBufferClose, 4, 3 )
THUNK( BinkBufferGetDescription, 4, 4 )
THUNK( BinkBufferGetError, 0, 5 )
THUNK( BinkBufferLock, 4, 6 )
THUNK( BinkBufferOpen, 16, 7 )
THUNK( BinkBufferSetDirectDraw, 8, 8 )
THUNK( BinkBufferSetHWND, 8, 9 )
THUNK( BinkBufferSetOffset, 12, 10 )
THUNK( BinkBufferSetResolution, 12, 11 )
THUNK( BinkBufferSetScale, 12, 12 )
THUNK( BinkBufferUnlock, 4, 13 )
THUNK( BinkCheckCursor, 20, 14 )
THUNK( BinkCloseTrack, 4, 16 )
THUNK( BinkControlBackgroundIO, 8, 17 )
THUNK( BinkControlPlatformFeatures, 8, 18 )
THUNK( BinkCopyToBuffer, 28, 19 )
THUNK( BinkCopyToBufferRect, 44, 20 )
THUNK( BinkDDSurfaceType, 4, 21 )
THUNK( BinkDX8SurfaceType, 4, 22 )
THUNK( BinkDX9SurfaceType, 4, 23 )
THUNK( BinkDoFrameAsync, 12, 25 )
THUNK( BinkDoFrameAsyncWait, 8, 26 )
THUNK( BinkDoFramePlane, 8, 27 )
THUNK( BinkFreeGlobals, 0, 28 )
THUNK( BinkGetError, 0, 29 )
THUNK( BinkGetFrameBuffersInfo, 8, 30 )
THUNK( BinkGetKeyFrame, 12, 31 )
THUNK( BinkGetPalette, 4, 32 )
THUNK( BinkGetPlatformInfo, 8, 33 )
THUNK( BinkGetRealtime, 12, 34 )
THUNK( BinkGetSummary, 8, 36 )
THUNK( BinkGetTrackData, 8, 37 )
THUNK( BinkGetTrackID, 8, 38 )
THUNK( BinkGetTrackMaxSize, 8, 39 )
THUNK( BinkGetTrackType, 8, 40 )
THUNK( BinkGoto, 12, 41 )
THUNK( BinkIsSoftwareCursor, 8, 42 )
THUNK( BinkLogoAddress, 0, 43 )
THUNK( BinkNextFrame, 4, 44 )
THUNK( BinkOpenDirectSound, 4, 46 )
THUNK( BinkOpenMiles, 4, 47 )
THUNK( BinkOpenTrack, 8, 48 )
THUNK( BinkOpenWaveOut, 4, 49 )
THUNK( BinkOpenWithOptions, 12, 50 )
THUNK( BinkOpenXAudio2, 4, 51 )
THUNK( BinkPause, 8, 52 )
THUNK( BinkRequestStopAsyncThread, 4, 54 )
THUNK( BinkRestoreCursor, 4, 55 )
THUNK( BinkService, 4, 56 )
THUNK( BinkSetError, 4, 57 )
THUNK( BinkSetFileOffset, 8, 58 )
THUNK( BinkSetFrameRate, 8, 59 )
THUNK( BinkSetIO, 4, 60 )
THUNK( BinkSetIOSize, 4, 61 )
THUNK( BinkSetMemory, 8, 62 )
THUNK( BinkSetPan, 12, 63 )
THUNK( BinkSetSimulate, 4, 64 )
THUNK( BinkSetSoundOnOff, 8, 65 )
THUNK( BinkSetSoundSystem, 8, 66 )
THUNK( BinkSetSoundTrack, 8, 67 )
THUNK( BinkSetSpeakerVolumes, 20, 68 )
THUNK( BinkSetVideoOnOff, 8, 69 )
THUNK( BinkSetVolume, 12, 70 )
THUNK( BinkSetWillLoop, 8, 71 )
THUNK( BinkShouldSkip, 4, 72 )
THUNK( BinkStartAsyncThread, 8, 73 )
THUNK( BinkWait, 4, 74 )
THUNK( BinkWaitStopAsyncThread, 4, 75 )
THUNK( RADTimerRead, 0, 76 )

#define RAD_CLOSE                15
#define RAD_DOFRAME              24
#define RAD_GETRECTS             35
#define RAD_OPEN                 45
#define RAD_REGISTERFRAMEBUFFERS 53
#define RAD_SETVIDEOONOFF        69

#ifdef BINK_PC
/* The Windows build (horizon-wine/tests/bink-pc): the runtime's half is
 * linked in, and a call is a call. */
extern const unixlib_entry_t wine_nx_bink_unix_funcs[];
#define BINK_UNIX_CALL( code, args ) wine_nx_bink_unix_funcs[code]( args )
static int bink_unix_init( void ) { return 0; }
extern char *bink_pc_unix_name( const char *name );
extern void bink_pc_free_name( char *name );
#else
#define BINK_UNIX_CALL( code, args ) WINE_UNIX_CALL( code, args )
static int bink_unix_init( void ) { return __wine_init_unix_call(); }
#endif

#ifndef ARRAY_SIZE
#define ARRAY_SIZE( x ) (sizeof(x) / sizeof((x)[0]))
#endif

static CRITICAL_SECTION bink_section;
static struct bink_hybrid bink_hybrid;

static void bink_note( const char *format, ... )
{
    struct bink_note_params params;
    char text[200];
    va_list args;

    if (!bink_hybrid.native) return;
    va_start( args, format );
    vsnprintf( text, sizeof(text), format, args );
    va_end( args );
    params.text = (UINT_PTR)text;
    BINK_UNIX_CALL( bink_call_note, &params );
}

/* ---- the hybrid's ties to RAD, the runtime and Windows (hybrid.h) ---- */

static void *WINAPI rad_open_call( const char *name, UINT32 flags )
{
    return ((void *(WINAPI *)( const char *, UINT32 ))rad_funcs[RAD_OPEN])( name, flags );
}

static void bink_hybrid_lock( void ) { EnterCriticalSection( &bink_section ); }
static void bink_hybrid_unlock( void ) { LeaveCriticalSection( &bink_section ); }

static INT32 bink_rad_video_off( void *bink )
{
    return ((INT32 (WINAPI *)( void *, INT32 ))rad_funcs[RAD_SETVIDEOONOFF])( bink, 0 );
}

static int bink_call( unsigned int code, void *params )
{
    return BINK_UNIX_CALL( code, params ) ? -1 : 0;
}

/* The file's Unix name for the runtime's reader, NULL if there is none. */
static char *bink_unix_name( const char *name )
{
#ifdef BINK_PC
    return bink_pc_unix_name( name );
#else
    WCHAR wide[MAX_PATH];
    char full[MAX_PATH];
    DWORD len = GetFullPathNameA( name, sizeof(full), full, NULL );

    if (!len || len >= sizeof(full)) return NULL;
    if (!MultiByteToWideChar( CP_ACP, 0, full, -1, wide, ARRAY_SIZE(wide) )) return NULL;
    return wine_get_unix_file_name( wide );
#endif
}

static void bink_free_name( char *name )
{
#ifdef BINK_PC
    bink_pc_free_name( name );
#else
    HeapFree( GetProcessHeap(), 0, name );
#endif
}

/* ---- the exports that are ours ---- */

void *WINAPI hybrid_BinkOpen( const char *name, UINT32 flags )
{
    return bink_hybrid_open( &bink_hybrid, name, flags );
}

INT32 WINAPI hybrid_BinkDoFrame( void *bink )
{
    INT32 ret = ((INT32 (WINAPI *)( void * ))rad_funcs[RAD_DOFRAME])( bink );

    bink_hybrid_frame( &bink_hybrid, bink );
    return ret;
}

INT32 WINAPI hybrid_BinkGetRects( void *bink, UINT32 flags )
{
    INT32 ret = ((INT32 (WINAPI *)( void *, UINT32 ))rad_funcs[RAD_GETRECTS])( bink, flags );

    return bink_hybrid_rects( &bink_hybrid, bink, ret );
}

INT32 WINAPI hybrid_BinkRegisterFrameBuffers( void *bink, struct bink_framebuffers *buffers )
{
    INT32 ret = ((INT32 (WINAPI *)( void *, struct bink_framebuffers * ))rad_funcs[RAD_REGISTERFRAMEBUFFERS])(
                    bink, buffers );

    bink_hybrid_buffers( &bink_hybrid, bink, buffers );
    return ret;
}

void WINAPI hybrid_BinkClose( void *bink )
{
    bink_hybrid_close( &bink_hybrid, bink );
    ((void (WINAPI *)( void * ))rad_funcs[RAD_CLOSE])( bink );
}

/* RAD's DLL: the copy the runtime put beside its settings (it cannot be the
 * game's own file, which loads as this DLL again), or one beside this DLL
 * on a PC. */
static HMODULE load_rad( WCHAR *path, DWORD size )
{
    WCHAR *slash;
    HMODULE module;
    DWORD len = GetEnvironmentVariableW( L"LOCALAPPDATA", path, size );

    if (len && len + 40 < size)
    {
        wcscat( path, L"\\Autorun\\binkw32_rad.dll" );
        if ((module = LoadLibraryW( path ))) return module;
    }
    len = GetModuleFileNameW( bink_hybrid.self, path, size );
    if (!len || len >= size - 20 || !(slash = wcsrchr( path, '\\' ))) return NULL;
    wcscpy( slash + 1, L"binkw32_rad.dll" );
    return LoadLibraryW( path );
}

BOOL WINAPI DllMain( HINSTANCE instance, DWORD reason, void *reserved )
{
    WCHAR path[MAX_PATH];
    unsigned int i, missing = 0;
    HMODULE rad;

    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls( instance );
    InitializeCriticalSection( &bink_section );
    bink_hybrid.self = instance;
    bink_hybrid.native = !bink_unix_init();
    /* Without RAD's DLL there is no file, sound or clock to keep: the game
     * cannot load this one either, as it could not load a missing one. */
    if (!(rad = load_rad( path, ARRAY_SIZE(path) )))
    {
        bink_note( "fallback reason=rad-missing: no binkw32_rad.dll; the game cannot load binkw32.dll" );
        return FALSE;
    }
    for (i = 0; i < ARRAY_SIZE(rad_funcs); i++)
        if (!(rad_funcs[i] = (void *)GetProcAddress( rad, rad_names[i] ))) missing++;
    if (missing)
    {
        bink_note( "fallback reason=rad-version: %u of RAD's 77 exports missing", missing );
        FreeLibrary( rad );
        return FALSE;
    }
    bink_hybrid.open = rad_open_call;
    bink_hybrid.video_off = bink_rad_video_off;
    bink_hybrid.call = bink_call;
    bink_hybrid.unix_name = bink_unix_name;
    bink_hybrid.free_name = bink_free_name;
    bink_hybrid.lock = bink_hybrid_lock;
    bink_hybrid.unlock = bink_hybrid_unlock;
    bink_hybrid.note = bink_note;
    bink_note( "dll ready: RAD's DLL loaded, pictures by the runtime's decoder" );
    return TRUE;
}
