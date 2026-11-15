#ifndef WINE_NX_WINE_MONO_H
#define WINE_NX_WINE_MONO_H

#include <stddef.h>

/* Wine Mono, the .NET runtime Wine's mscoree looks for in C:\windows\mono\mono-2.0
 * (get_mono_path_local, dlls/mscoree/metahost.c). The DLL repository has
 * mscoree and not Mono, so a game that asks for the CLR stops at "Wine Mono is
 * not installed". This puts the release Wine 11.18 is made for there
 * (WINE_MONO_VERSION, dlls/mscoree/mscoree_private.h): downloaded from WineHQ,
 * or copied to the card by hand, checked against its SHA-256 and unpacked on
 * the console. It is the archive tools/wine_mono_payload.py takes, and the same
 * files are kept: the runtimes of 32- and 64-bit programs and the class
 * library, without the compilers, reference assemblies and the ARM64 runtime. */
#define WINE_MONO_VERSION "11.3.0"
#define WINE_MONO_ARCHIVE "wine-mono-" WINE_MONO_VERSION "-arm64.tar.xz"
#define WINE_MONO_URL "https://dl.winehq.org/wine/wine-mono/" WINE_MONO_VERSION "/" WINE_MONO_ARCHIVE
/* As WineHQ's release on GitHub lists it, and tools/wine_mono_payload.py. */
#define WINE_MONO_SHA256 "227cbeef943c71d9bbcbd9d00ea026decbc4ecfb758346f13d2a34a7fd8ecfcf"
#define WINE_MONO_ARCHIVE_SIZE 42809104ull
/* What the kept files take on the card. */
#define WINE_MONO_INSTALLED_MB 126
/* Under the runtime's folder: C:\windows\mono, where an archive copied by hand
 * is looked for, and mscoree's folder in it. */
#define WINE_MONO_PARENT "drive_c/windows/mono"
#define WINE_MONO_DIR WINE_MONO_PARENT "/mono-2.0"

enum wine_mono_result
{
    WINE_MONO_OK,
    WINE_MONO_NETWORK,
    WINE_MONO_HASH,
    WINE_MONO_CARD_ARCHIVE,
    WINE_MONO_INVALID,
    WINE_MONO_IO,
    WINE_MONO_MEMORY,
    WINE_MONO_CANCELLED
};

enum wine_mono_stage
{
    WINE_MONO_DOWNLOAD,
    WINE_MONO_VERIFY,
    WINE_MONO_UNPACK
};

/* Bytes so far and in all; nonzero stops. */
typedef int (*wine_mono_progress)( void *opaque, enum wine_mono_stage stage,
                                   unsigned long long current, unsigned long long total );

/* Whether mscoree finds a runtime for both kinds of programs there. */
int wine_mono_installed( const char *runtime_dir );
/* The version Autorun put there, or "" for one that came another way. */
void wine_mono_installed_version( const char *runtime_dir, char *version, size_t size );
/* An archive copied to the card by hand, at WINE_MONO_PARENT/WINE_MONO_ARCHIVE. */
int wine_mono_card_archive( const char *runtime_dir, char *path, size_t size );
/* From the archive on the card, else downloaded. */
enum wine_mono_result wine_mono_install( const char *runtime_dir, wine_mono_progress progress, void *opaque );
/* From that archive: checked, unpacked beside the old runtime, and put in its place. */
enum wine_mono_result wine_mono_install_archive( const char *runtime_dir, const char *archive,
                                                 wine_mono_progress progress, void *opaque );
const char *wine_mono_error( enum wine_mono_result result );
/* Whether a line of the runtime log is mscoree not finding Mono. */
int wine_mono_missing_line( const char *line );
/* The program that asked last, so the launcher offers Mono when it is started again. */
void wine_mono_note_wanted( const char *runtime_dir, const char *program );
int wine_mono_wanted( const char *runtime_dir, const char *program );
void wine_mono_forget_wanted( const char *runtime_dir );
/* A program whose import of mscoree.dll was offered Mono and started without it:
 * not asked again before it starts, only if it stops for want of Mono. */
void wine_mono_decline( const char *runtime_dir, const char *program );
int wine_mono_declined( const char *runtime_dir, const char *program );

#endif
