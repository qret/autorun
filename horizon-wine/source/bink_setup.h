/*
 * Whether a game gets our Bink player (dlls/binkw32, dlls/binkw64,
 * source/bink_unix.c), and the environment that gives it the fork's DLL in
 * place of its own (runtime.c, runtime_bink_prepare). Nothing here needs
 * libnx or Wine, so tests/check_bink_player.py runs it.
 *
 * Any game with RAD's binkw32.dll (a 32-bit game) or binkw64.dll (a 64-bit
 * one) beside its executable: our DLL hands every export on to RAD's and
 * changes only what the game sees of the pictures, so it takes a game's DLL
 * when it has every export that DLL has (bink_exports.h; an export more is a
 * version it was not made for) and the version is one the player was checked
 * against (bink_versions.h: where BinkGetRects leaves its rectangles). Any
 * other is left alone, the game's own file as it is, with a [BINK] fallback
 * line that names the version, so the next one can be checked and added.
 *
 * The game's file loads as ours through WINEDLLOVERRIDES (binkw32=b,n:
 * builtin first, the game's file should ours be missing), ours is found as a
 * builtin in fork-dlls (syswow64 or system32), where the fork's modules live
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
#include "../../dlls/binkw32/bink_exports.h"
#include "../../dlls/binkw32/bink_versions.h"

#define BINK_SETUP_MAX_SIZE (4 * 1024 * 1024)

struct bink_setup_arch
{
    unsigned int bits;
    unsigned short machine;     /* the DLL's IMAGE_FILE_HEADER Machine */
    const char *dll;            /* the game's, beside its executable */
    const char *base;           /* WINEDLLOVERRIDES' name */
    const char *module;         /* the fork's, in fork-dlls */
    const char *rad;            /* RAD's copy, in AppData/Local/Autorun */
};

static const struct bink_setup_arch bink_setup_archs[] =
{
    { 32, 0x014c, "binkw32.dll", "binkw32", "syswow64/binkw32.dll", "binkw32_rad.dll" },
    { 64, 0x8664, "binkw64.dll", "binkw64", "system32/binkw64.dll", "binkw64_rad.dll" },
};

enum bink_setup
{
    BINK_SETUP_NONE,        /* no Bink DLL beside the game: nothing said */
    BINK_SETUP_OFF,         /* bink-player=0 or no-bink-player.txt */
    BINK_SETUP_NO_MODULE,   /* the fork's DLL is not ready (fork-dlls) */
    BINK_SETUP_FILE,        /* not a PE of the game's machine, or too big */
    BINK_SETUP_EXPORTS,     /* an export ours has not */
    BINK_SETUP_VERSION,     /* a version the player was not checked against */
    BINK_SETUP_ON,
};

static const char *const bink_setup_reasons[] =
{
    "none", "off", "no-module", "file", "exports", "version", "on",
};

/* What the game's DLL is. */
struct bink_setup_pe
{
    unsigned short machine;
    unsigned int exports;       /* named exports */
    unsigned int unknown;       /* of them, ones ours has not */
    char first_unknown[48];
    unsigned int file_ms, file_ls;
    int has_version;
};

#define BINK_SETUP_NAME32( name, bytes ) "_" #name "@" #bytes,
#define BINK_SETUP_NAME64( name, bytes ) #name,
static const char *const bink_setup_names32[] = { BINK_EXPORTS( BINK_SETUP_NAME32, BINK_SETUP_NAME32 ) };
static const char *const bink_setup_names64[] = { BINK_EXPORTS( BINK_SETUP_NAME64, BINK_SETUP_NAME64 ) };

static inline unsigned int bink_setup_u16( const unsigned char *p ) { return p[0] | p[1] << 8; }
static inline unsigned int bink_setup_u32( const unsigned char *p )
{
    return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24;
}

static inline int bink_setup_known( const char *name, size_t len, unsigned int bits )
{
    const char *const *names = bits == 64 ? bink_setup_names64 : bink_setup_names32;
    size_t i, count = sizeof(bink_setup_names32) / sizeof(bink_setup_names32[0]);

    for (i = 0; i < count; i++)
        if (strlen( names[i] ) == len && !memcmp( names[i], name, len )) return 1;
    return 0;
}

/* A file offset for an RVA, through the section table; 0 if none. */
static inline size_t bink_setup_rva( const unsigned char *data, size_t size, size_t sections, unsigned int count,
                                     unsigned int rva )
{
    unsigned int i;

    for (i = 0; i < count; i++)
    {
        const unsigned char *s = data + sections + 40 * (size_t)i;
        unsigned int va, raw, rawsize;

        if (sections + 40 * ((size_t)i + 1) > size) return 0;
        va = bink_setup_u32( s + 12 );
        raw = bink_setup_u32( s + 20 );
        rawsize = bink_setup_u32( s + 16 );
        if (rva >= va && rva - va < rawsize)
            return (size_t)raw + (rva - va) < size ? (size_t)raw + (rva - va) : 0;
    }
    return 0;
}

/* The game's DLL from its file: machine, exports against ours, version.
 * 0 if it is not a PE this can read. */
static inline int bink_setup_parse( const unsigned char *data, size_t size, unsigned int bits,
                                    struct bink_setup_pe *pe )
{
    size_t nt, opt, sections, dir, names;
    unsigned int count, i, opt_size, number;

    memset( pe, 0, sizeof(*pe) );
    if (size < 0x40 || data[0] != 'M' || data[1] != 'Z') return 0;
    nt = bink_setup_u32( data + 0x3c );
    if (nt > size - 24 || memcmp( data + nt, "PE\0\0", 4 )) return 0;
    pe->machine = bink_setup_u16( data + nt + 4 );
    count = bink_setup_u16( data + nt + 6 );
    opt_size = bink_setup_u16( data + nt + 20 );
    opt = nt + 24;
    sections = opt + opt_size;
    if (sections > size || opt_size < 2) return 0;
    pe->has_version = bink_version_scan( data, size, &pe->file_ms, &pe->file_ls );
    /* the export directory: data directory 0, after 96 bytes of PE32's
     * optional header or 112 of PE32+'s */
    if (bink_setup_u16( data + opt ) != (bits == 64 ? 0x20b : 0x10b)) return 0;
    dir = opt + (bits == 64 ? 112 : 96);
    if (dir + 8 > sections) return 0;
    if (!bink_setup_u32( data + dir ) || !bink_setup_u32( data + dir + 4 )) return 1;
    if (!(dir = bink_setup_rva( data, size, sections, count, bink_setup_u32( data + dir ) ))) return 0;
    if (dir + 40 > size) return 0;
    if ((number = bink_setup_u32( data + dir + 24 )) > 4096) return 0;
    if (!number) return 1;
    if (!(names = bink_setup_rva( data, size, sections, count, bink_setup_u32( data + dir + 32 ) ))) return 0;
    for (i = 0; i < number; i++)
    {
        size_t name, len;

        if (names + 4 * ((size_t)i + 1) > size) return 0;
        if (!(name = bink_setup_rva( data, size, sections, count, bink_setup_u32( data + names + 4 * (size_t)i ) )))
            return 0;
        for (len = 0; name + len < size && data[name + len] && len <= 256; len++) ;
        if (name + len >= size || len > 256) return 0;
        pe->exports++;
        if (bink_setup_known( (const char *)data + name, len, bits )) continue;
        if (!pe->unknown++)
            snprintf( pe->first_unknown, sizeof(pe->first_unknown), "%.*s", (int)len, (const char *)data + name );
    }
    return 1;
}

static inline enum bink_setup bink_setup_decide( const struct bink_setup_arch *arch, int has_dll, int player_on,
                                                 int module_ready, int parsed, const struct bink_setup_pe *pe )
{
    if (!has_dll) return BINK_SETUP_NONE;
    if (!player_on) return BINK_SETUP_OFF;
    if (!module_ready) return BINK_SETUP_NO_MODULE;
    if (!parsed || pe->machine != arch->machine) return BINK_SETUP_FILE;
    if (pe->unknown || !pe->exports) return BINK_SETUP_EXPORTS;
    if (!pe->has_version || !bink_version_find( pe->file_ms, pe->file_ls, arch->bits )) return BINK_SETUP_VERSION;
    return BINK_SETUP_ON;
}

/* The bink-player setting: on unless 0 or off. */
static inline int bink_setup_setting( const char *value )
{
    return strcmp( value, "0" ) && strcasecmp( value, "off" ) && strcasecmp( value, "false" );
}

/* WINEDLLOVERRIDES with base=b,n after what was there; 0 when base is named
 * there already (left as it is) or it does not fit. */
static inline int bink_setup_overrides( char *out, size_t size, const char *existing, const char *base )
{
    size_t base_len = strlen( base );
    const char *p;
    int len;

    if (existing)
        for (p = existing; (p = strstr( p, base )); p++)
            if ((p == existing || p[-1] == ';' || p[-1] == ',' || p[-1] == '*') &&
                (p[base_len] == '=' || p[base_len] == ',' || p[base_len] == '.')) return 0;
    len = existing && *existing ? snprintf( out, size, "%s;%s=b,n", existing, base )
                                : snprintf( out, size, "%s=b,n", base );
    return len > 0 && (size_t)len < size;
}

#endif
