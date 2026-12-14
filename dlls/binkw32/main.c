/*
 * binkw32.dll and binkw64.dll: RAD's Bink DLL with the pictures decoded
 * natively
 *
 * RAD's DLL decodes a frame on the thread that asks for it, often a game's
 * render thread, and under FEX that decode alone can take a whole core: DmC's
 * movies ran at 4-9 frames a second. This DLL takes
 * the place of a game's own (the runtime sets WINEDLLOVERRIDES for it,
 * horizon-wine/source/runtime.c, runtime_bink_prepare), loads a copy of RAD's
 * DLL under another name and hands every export on to it (bink_exports.h), so
 * the file, the sound, the clock, BinkGoto and the BINK structure stay RAD's.
 * Only the pictures are ours, for a version of RAD's DLL the player was
 * checked against (bink_versions.h): RAD's video is turned off
 * (BinkSetVideoOnOff) once the game shows how it takes them, and the
 * runtime's decoder (horizon-wine/source/bink_unix.c, on a native thread of
 * its own, ahead of the game) gives them, into the game's frame buffers or
 * through BinkCopyToBuffer (hybrid.h). Anything else stays RAD's.
 *
 * The same source builds binkw64.dll (dlls/binkw64), ARM64X for a 64-bit
 * game under FEX: there an export we do not change is a C call of RAD's
 * function with as many 64-bit arguments as the 32-bit export has 32-bit
 * ones; RAD's Bink 1 API takes no floating-point argument.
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

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "winuser.h"
#include "winternl.h"
#include "wine/unixlib.h"
#include "unixlib.h"
#include "bink_exports.h"
#include "hybrid.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE( x ) (sizeof(x) / sizeof((x)[0]))
#endif

#ifdef _WIN64
#define BINK_BITS 64
#define BINK_RAD_FILE L"binkw64_rad.dll"
#else
#define BINK_BITS 32
#define BINK_RAD_FILE L"binkw32_rad.dll"
#endif

/* RAD's function for each export, or a stub returning 0 for one its DLL does
 * not have (no game imports it: it was linked against that DLL). */
#define BINK_PTR( name, bytes ) void *rad_ptr_##name __attribute__((used));
BINK_EXPORTS( BINK_PTR, BINK_PTR )

#ifdef _WIN64
#define BINK_NAME( name, bytes ) #name,
#else
#define BINK_NAME( name, bytes ) "_" #name "@" #bytes,
#endif
static const char *const rad_names[] = { BINK_EXPORTS( BINK_NAME, BINK_NAME ) };

#define BINK_SLOT( name, bytes ) &rad_ptr_##name,
static void **const rad_slots[] = { BINK_EXPORTS( BINK_SLOT, BINK_SLOT ) };

#define BINK_INDEX( name, bytes ) RAD_INDEX_##name,
enum { BINK_EXPORTS( BINK_INDEX, BINK_INDEX ) RAD_INDEX_COUNT };

#define BINK_BYTES( name, bytes ) bytes,
static const unsigned char rad_bytes[] = { BINK_EXPORTS( BINK_BYTES, BINK_BYTES ) };

#define BINK_NONE( name, bytes )

#ifndef _WIN64

/* An export we do not change is a jump to RAD's: the stack, the arguments
 * and whatever RAD returns pass as they are, whatever the function. */
#define BINK_THUNK( name, bytes ) \
    __asm__( ".text\n\t.globl _thunk_" #name "@" #bytes "\n_thunk_" #name "@" #bytes ":\n\t" \
             "jmp *_rad_ptr_" #name "\n" );
BINK_EXPORTS( BINK_THUNK, BINK_NONE )

/* What a missing one returns: 0, its arguments off the stack. */
#define BINK_STUB( bytes ) \
    __asm__( ".text\n\t.globl _bink_stub_" #bytes "\n_bink_stub_" #bytes ":\n\t" \
             "xorl %eax,%eax\n\tret $" #bytes "\n" ); \
    extern char bink_stub_##bytes[];
BINK_STUB( 0 ) BINK_STUB( 4 ) BINK_STUB( 8 ) BINK_STUB( 12 ) BINK_STUB( 16 ) BINK_STUB( 20 ) BINK_STUB( 24 )
BINK_STUB( 28 ) BINK_STUB( 32 ) BINK_STUB( 36 ) BINK_STUB( 40 ) BINK_STUB( 44 )

static void *bink_stub( unsigned int bytes )
{
    static void *const stubs[] =
    {
        bink_stub_0, bink_stub_4, bink_stub_8, bink_stub_12, bink_stub_16, bink_stub_20, bink_stub_24,
        bink_stub_28, bink_stub_32, bink_stub_36, bink_stub_40, bink_stub_44,
    };
    return bytes / 4 < ARRAY_SIZE(stubs) ? stubs[bytes / 4] : NULL;
}

#else

typedef UINT64 U;
#define BINK_FWD_0( n )  U WINAPI fwd_##n( void ) { return ((U (WINAPI *)( void ))rad_ptr_##n)(); }
#define BINK_FWD_4( n )  U WINAPI fwd_##n( U a ) { return ((U (WINAPI *)( U ))rad_ptr_##n)( a ); }
#define BINK_FWD_8( n )  U WINAPI fwd_##n( U a, U b ) { return ((U (WINAPI *)( U, U ))rad_ptr_##n)( a, b ); }
#define BINK_FWD_12( n ) U WINAPI fwd_##n( U a, U b, U c ) \
    { return ((U (WINAPI *)( U, U, U ))rad_ptr_##n)( a, b, c ); }
#define BINK_FWD_16( n ) U WINAPI fwd_##n( U a, U b, U c, U d ) \
    { return ((U (WINAPI *)( U, U, U, U ))rad_ptr_##n)( a, b, c, d ); }
#define BINK_FWD_20( n ) U WINAPI fwd_##n( U a, U b, U c, U d, U e ) \
    { return ((U (WINAPI *)( U, U, U, U, U ))rad_ptr_##n)( a, b, c, d, e ); }
#define BINK_FWD_24( n ) U WINAPI fwd_##n( U a, U b, U c, U d, U e, U f ) \
    { return ((U (WINAPI *)( U, U, U, U, U, U ))rad_ptr_##n)( a, b, c, d, e, f ); }
#define BINK_FWD_28( n ) U WINAPI fwd_##n( U a, U b, U c, U d, U e, U f, U g ) \
    { return ((U (WINAPI *)( U, U, U, U, U, U, U ))rad_ptr_##n)( a, b, c, d, e, f, g ); }
#define BINK_FWD_44( n ) U WINAPI fwd_##n( U a, U b, U c, U d, U e, U f, U g, U h, U i, U j, U k ) \
    { return ((U (WINAPI *)( U, U, U, U, U, U, U, U, U, U, U ))rad_ptr_##n)( a, b, c, d, e, f, g, h, i, j, k ); }
#define BINK_FWD( name, bytes ) BINK_FWD_##bytes( name )
BINK_EXPORTS( BINK_FWD, BINK_NONE )

static U WINAPI bink_stub_call( void ) { return 0; }
static void *bink_stub( unsigned int bytes ) { return (void *)bink_stub_call; }

#endif

static CRITICAL_SECTION bink_section;
static struct bink_hybrid bink_hybrid;

static void bink_note( const char *format, ... )
{
    struct bink_note_params params;
    char text[600];
    va_list args;

    if (!bink_hybrid.native) return;
    va_start( args, format );
    vsnprintf( text, sizeof(text), format, args );
    va_end( args );
    params.text = (UINT_PTR)text;
    WINE_UNIX_CALL( bink_call_note, &params );
}

/* ---- the hybrid's ties to RAD, the runtime and Windows (hybrid.h) ---- */

static void *WINAPI rad_open_call( const char *name, UINT32 flags )
{
    return ((void *(WINAPI *)( const char *, UINT32 ))rad_ptr_BinkOpen)( name, flags );
}

static void bink_hybrid_lock( void ) { EnterCriticalSection( &bink_section ); }
static void bink_hybrid_unlock( void ) { LeaveCriticalSection( &bink_section ); }

static INT32 bink_rad_video_off( void *bink )
{
    return ((INT32 (WINAPI *)( void *, INT32 ))rad_ptr_BinkSetVideoOnOff)( bink, 0 );
}

static void bink_rad_summary( void *bink, UINT32 *words )
{
    ((void (WINAPI *)( void *, UINT32 * ))rad_ptr_BinkGetSummary)( bink, words );
}

static UINT32 bink_rad_frame_num( void *bink )
{
    /* BINKREALTIME: 56 bytes in 1.99r, FrameNum first */
    UINT32 realtime[64] = { 0 };

    ((void (WINAPI *)( void *, UINT32 *, UINT32 ))rad_ptr_BinkGetRealtime)( bink, realtime, 0 );
    return realtime[0];
}

static int bink_call( unsigned int code, void *params )
{
    return WINE_UNIX_CALL( code, params ) ? -1 : 0;
}

/* Why wine_get_unix_file_name gave no name, for [BINK] fallback: whether the
 * file opens, and what ntdll answers the question for its unix name, the call
 * that failed on Horizon before (dlls/ntdll/unix/file.c,
 * horizon_unix_name_info). */
static void bink_unix_name_why( const WCHAR *path, char *why, size_t size )
{
    NTSTATUS (WINAPI *query)( HANDLE, IO_STATUS_BLOCK *, void *, ULONG, FILE_INFORMATION_CLASS );
    HANDLE file = CreateFileW( path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, 0, NULL );
    char info[sizeof(WINE_FILE_UNIX_NAME_INFORMATION) + MAX_PATH * 3];
    IO_STATUS_BLOCK io;
    NTSTATUS status;

    if (file == INVALID_HANDLE_VALUE)
    {
        snprintf( why, size, " open_error=%lu", GetLastError() );
        return;
    }
    query = (void *)GetProcAddress( GetModuleHandleA( "ntdll.dll" ), "NtQueryInformationFile" );
    status = query ? query( file, &io, info, sizeof(info), WineFileUnixNameInformation ) : STATUS_PROCEDURE_NOT_FOUND;
    CloseHandle( file );
    snprintf( why, size, " unix_name_status=%#lx", (unsigned long)status );
}

/* The file's Unix name for the runtime's reader, NULL if there is none; then
 * why, a few words for the log. */
static char *bink_unix_name( const char *name, char *why, size_t size )
{
    WCHAR wide[MAX_PATH];
    char full[MAX_PATH], *unix_name;
    DWORD len = GetFullPathNameA( name, sizeof(full), full, NULL );
    int used;

    if (!len || len >= sizeof(full))
    {
        snprintf( why, size, " full_path_error=%lu", len ? (unsigned long)ERROR_FILENAME_EXCED_RANGE : GetLastError() );
        return NULL;
    }
    if (!MultiByteToWideChar( CP_ACP, 0, full, -1, wide, ARRAY_SIZE(wide) ))
    {
        snprintf( why, size, " full=%s widen_error=%lu", full, GetLastError() );
        return NULL;
    }
    if ((unix_name = wine_get_unix_file_name( wide ))) return unix_name;
    used = snprintf( why, size, " full=%s", full );
    if (used > 0 && (size_t)used < size) bink_unix_name_why( wide, why + used, size - used );
    return NULL;
}

static void bink_free_name( char *name )
{
    HeapFree( GetProcessHeap(), 0, name );
}

/* ---- the exports that are ours ---- */

void *WINAPI hybrid_BinkOpen( const char *name, UINT32 flags )
{
    return bink_hybrid_open( &bink_hybrid, name, flags );
}

INT32 WINAPI hybrid_BinkDoFrame( void *bink )
{
    INT32 ret = ((INT32 (WINAPI *)( void * ))rad_ptr_BinkDoFrame)( bink );

    bink_hybrid_frame( &bink_hybrid, bink );
    return ret;
}

INT32 WINAPI hybrid_BinkGetRects( void *bink, UINT32 flags )
{
    INT32 ret = ((INT32 (WINAPI *)( void *, UINT32 ))rad_ptr_BinkGetRects)( bink, flags );

    return bink_hybrid_rects( &bink_hybrid, bink, ret );
}

INT32 WINAPI hybrid_BinkRegisterFrameBuffers( void *bink, struct bink_framebuffers *buffers )
{
    INT32 ret = ((INT32 (WINAPI *)( void *, struct bink_framebuffers * ))rad_ptr_BinkRegisterFrameBuffers)(
                    bink, buffers );

    bink_hybrid_buffers( &bink_hybrid, bink, buffers );
    return ret;
}

INT32 WINAPI hybrid_BinkCopyToBuffer( void *bink, void *dest, INT32 pitch, UINT32 height, UINT32 x, UINT32 y,
                                      UINT32 flags )
{
    enum bink_copy_answer answer = bink_hybrid_copy( &bink_hybrid, bink, dest, pitch, height, x, y, 0, 0, 0, 0,
                                                     flags );
    INT32 ret;

    if (answer == BINK_COPY_DONE) return 0;
    ret = ((INT32 (WINAPI *)( void *, void *, INT32, UINT32, UINT32, UINT32, UINT32 ))rad_ptr_BinkCopyToBuffer)(
              bink, dest, pitch, height, x, y, flags );
    if (answer == BINK_COPY_TAKE) bink_hybrid_copy_taken( &bink_hybrid, bink );
    return ret;
}

INT32 WINAPI hybrid_BinkCopyToBufferRect( void *bink, void *dest, INT32 pitch, UINT32 height, UINT32 x, UINT32 y,
                                          UINT32 src_x, UINT32 src_y, UINT32 src_w, UINT32 src_h, UINT32 flags )
{
    enum bink_copy_answer answer;
    INT32 ret;

    /* a rectangle of none is none (0 is the whole frame to bink_hybrid_copy) */
    if (!src_w || !src_h) return 0;
    answer = bink_hybrid_copy( &bink_hybrid, bink, dest, pitch, height, x, y, src_x, src_y, src_w, src_h, flags );
    if (answer == BINK_COPY_DONE) return 0;
    ret = ((INT32 (WINAPI *)( void *, void *, INT32, UINT32, UINT32, UINT32, UINT32, UINT32, UINT32, UINT32,
                              UINT32 ))rad_ptr_BinkCopyToBufferRect)( bink, dest, pitch, height, x, y, src_x, src_y,
                                                                      src_w, src_h, flags );
    if (answer == BINK_COPY_TAKE) bink_hybrid_copy_taken( &bink_hybrid, bink );
    return ret;
}

void WINAPI hybrid_BinkClose( void *bink )
{
    bink_hybrid_close( &bink_hybrid, bink );
    ((void (WINAPI *)( void * ))rad_ptr_BinkClose)( bink );
}

/* RAD's DLL: the copy the runtime put beside its settings (it cannot be the
 * game's own file, which loads as this DLL again), or one beside this DLL. */
static HMODULE load_rad( WCHAR *path, DWORD size )
{
    WCHAR *slash;
    HMODULE module;
    DWORD len = GetEnvironmentVariableW( L"LOCALAPPDATA", path, size );

    if (len && len + 40 < size)
    {
        wcscat( path, L"\\Autorun\\" BINK_RAD_FILE );
        if ((module = LoadLibraryW( path ))) return module;
    }
    len = GetModuleFileNameW( bink_hybrid.self, path, size );
    if (!len || len >= size - 20 || !(slash = wcsrchr( path, '\\' ))) return NULL;
    wcscpy( slash + 1, BINK_RAD_FILE );
    return LoadLibraryW( path );
}

/* RAD's DLL's file version, from its VS_FIXEDFILEINFO. */
static int rad_version( HMODULE rad, unsigned int *ms, unsigned int *ls )
{
    HRSRC info = FindResourceW( rad, MAKEINTRESOURCEW( 1 ), (LPCWSTR)RT_VERSION );
    HGLOBAL data = info ? LoadResource( rad, info ) : NULL;
    const unsigned char *bytes = data ? LockResource( data ) : NULL;

    return bytes && bink_version_scan( bytes, SizeofResource( rad, info ), ms, ls );
}

BOOL WINAPI DllMain( HINSTANCE instance, DWORD reason, void *reserved )
{
    WCHAR path[MAX_PATH];
    unsigned int i, missing = 0, ms = 0, ls = 0;
    HMODULE rad;

    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls( instance );
    InitializeCriticalSection( &bink_section );
    bink_hybrid.self = instance;
    bink_hybrid.native = !__wine_init_unix_call();
    /* Without RAD's DLL there is no file, sound or clock to keep: the game
     * cannot load this one either, as it could not load a missing one. */
    if (!(rad = load_rad( path, ARRAY_SIZE(path) )))
    {
        bink_note( "fallback reason=rad-missing: no %s; the game cannot load its Bink DLL", "binkw*_rad.dll" );
        return FALSE;
    }
    for (i = 0; i < ARRAY_SIZE(rad_slots); i++)
        if (!(*rad_slots[i] = (void *)GetProcAddress( rad, rad_names[i] )))
        {
            *rad_slots[i] = bink_stub( rad_bytes[i] );
            missing++;
        }
    bink_hybrid.open = rad_open_call;
    bink_hybrid.video_off = bink_rad_video_off;
    bink_hybrid.summary = bink_rad_summary;
    bink_hybrid.frame_num = bink_rad_frame_num;
    bink_hybrid.call = bink_call;
    bink_hybrid.unix_name = bink_unix_name;
    bink_hybrid.free_name = bink_free_name;
    bink_hybrid.lock = bink_hybrid_lock;
    bink_hybrid.unlock = bink_hybrid_unlock;
    bink_hybrid.note = bink_note;
    rad_version( rad, &ms, &ls );
    bink_hybrid.version = bink_version_find( ms, ls, BINK_BITS );
    /* the API the player asks RAD through */
    if (bink_hybrid.version && (!GetProcAddress( rad, rad_names[RAD_INDEX_BinkGetSummary] ) ||
                                !GetProcAddress( rad, rad_names[RAD_INDEX_BinkGetRealtime] ) ||
                                !GetProcAddress( rad, rad_names[RAD_INDEX_BinkSetVideoOnOff] )))
        bink_hybrid.version = NULL;
    if (bink_hybrid.version)
        bink_note( "dll ready: RAD %s (%u.%u.%u.%u, %u-bit), %u of %u exports, pictures by the runtime's decoder",
                   bink_hybrid.version->name, ms >> 16, ms & 0xffff, ls >> 16, ls & 0xffff, BINK_BITS,
                   (unsigned int)ARRAY_SIZE(rad_slots) - missing, (unsigned int)ARRAY_SIZE(rad_slots) );
    else
        bink_note( "fallback reason=version: RAD %u.%u.%u.%u (%u-bit) is not one the player was checked "
                   "against (bink_versions.h); RAD's decoder shows every movie",
                   ms >> 16, ms & 0xffff, ls >> 16, ls & 0xffff, BINK_BITS );
    return TRUE;
}
