/*
 * Whether a game gets our Bink player (dlls/binkw32, source/bink_unix.c), and
 * the environment that gives it the fork's binkw32.dll in place of its own
 * (runtime.c, runtime_bink_prepare). Nothing here needs libnx or Wine, so
 * tests/check_bink_player.py runs it.
 *
 * Our DLL hands every export on to RAD's and changes what a game sees of the
 * pictures only, so it is the game's own RAD DLL, byte for byte, that it is
 * made for: DmC's 1.99r. Any other binkw32.dll is
 * left alone. The game's file loads as ours through WINEDLLOVERRIDES
 * (binkw32=b,n: builtin first, the game's file should ours be missing), ours
 * is found as a builtin in fork-dlls/syswow64, where the fork's modules live
 * (horizon_fork_dlls.h; loader.c, find_builtin_dll, takes a module of the
 * list the DLL repository has none of from there), and RAD's is a copy under
 * another name beside the launcher's settings in the user's AppData: the
 * game's own file, by any path, is binkw32 to the load order and would load
 * ours again.
 */

#ifndef BINK_SETUP_H
#define BINK_SETUP_H

#include <stdio.h>
#include <string.h>
#include <strings.h>

/* DmC: Devil May Cry, Binaries/Win32/binkw32.dll, 226816 bytes. */
static const char bink_setup_known_sha256[][65] =
{
    "f62671dd9a5fedbf6434f519a24e95a07848db0f72142d9cac71512cb716bfea",
};
#define BINK_SETUP_MAX_SIZE (1024 * 1024)
#define BINK_SETUP_MODULE   "syswow64/binkw32.dll"
#define BINK_SETUP_RAD_NAME "binkw32_rad.dll"

enum bink_setup
{
    BINK_SETUP_NONE,        /* not a 32-bit game with a binkw32.dll: nothing said */
    BINK_SETUP_OFF,         /* bink-player=0 or no-bink-player.txt */
    BINK_SETUP_NO_MODULE,   /* the fork's binkw32.dll is not ready (fork-dlls) */
    BINK_SETUP_VERSION,     /* a binkw32.dll we were not made for */
    BINK_SETUP_ON,
};

static inline int bink_setup_known( const char *sha256 )
{
    unsigned int i;

    for (i = 0; i < sizeof(bink_setup_known_sha256) / sizeof(bink_setup_known_sha256[0]); i++)
        if (!strcmp( sha256, bink_setup_known_sha256[i] )) return 1;
    return 0;
}

static inline enum bink_setup bink_setup_decide( int i386, int has_dll, int player_on, int module_ready,
                                                 const char *sha256 )
{
    if (!i386 || !has_dll) return BINK_SETUP_NONE;
    if (!player_on) return BINK_SETUP_OFF;
    if (!module_ready) return BINK_SETUP_NO_MODULE;
    if (!sha256 || !bink_setup_known( sha256 )) return BINK_SETUP_VERSION;
    return BINK_SETUP_ON;
}

/* The bink-player setting: on unless 0 or off. */
static inline int bink_setup_setting( const char *value )
{
    return strcmp( value, "0" ) && strcasecmp( value, "off" ) && strcasecmp( value, "false" );
}

/* WINEDLLOVERRIDES with binkw32 after what was there; 0 when binkw32 is
 * named there already (left as it is) or it does not fit. */
static inline int bink_setup_overrides( char *out, size_t size, const char *existing )
{
    const char *p;
    int len;

    if (existing)
        for (p = existing; (p = strstr( p, "binkw32" )); p++)
            if ((p == existing || p[-1] == ';' || p[-1] == ',' || p[-1] == '*') &&
                (p[7] == '=' || p[7] == ',' || p[7] == '.')) return 0;
    len = existing && *existing ? snprintf( out, size, "%s;binkw32=b,n", existing )
                                : snprintf( out, size, "binkw32=b,n" );
    return len > 0 && (size_t)len < size;
}

static inline void bink_setup_hex( const unsigned char digest[32], char out[65] )
{
    static const char hex[] = "0123456789abcdef";
    unsigned int i;

    for (i = 0; i < 32; i++)
    {
        out[2 * i] = hex[digest[i] >> 4];
        out[2 * i + 1] = hex[digest[i] & 15];
    }
    out[64] = 0;
}

#endif
