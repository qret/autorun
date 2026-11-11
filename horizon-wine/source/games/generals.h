#ifndef AUTORUN_GENERALS_H
#define AUTORUN_GENERALS_H

/* Command & Conquer: Generals Zero Hour reads the archives (*.big) in its
 * own folder and then those of the base game, from the folder the base
 * game's installer wrote as InstallPath (Win32BIGFileSystem::init in EA's
 * released source). These helpers tell the two folders by their files and
 * turn paths between the card and Windows; runtime.c writes the key. */

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "../launcher_list.h"

#define GENERALS_FOLDER_EXE  1u  /* generals.exe, the program of both games */
#define GENERALS_FOLDER_BASE 2u  /* an archive of the base game */
#define GENERALS_FOLDER_ZH   4u  /* an archive only Zero Hour has */
#define GENERALS_FOLDER_MUSIC 8u /* the base game's Music.big, which Zero Hour asks its CD for */
/* Folders beside Zero Hour looked into, at most: it may sit in drive_c
 * among every other game. */
#define GENERALS_MAX_FOLDERS 64

static inline int generals_target( const char *target )
{
    const char *name = target;

    for (const char *p = target; *p; p++) if (*p == '/' || *p == '\\') name = p + 1;
    return !strcasecmp( name, "generals.exe" ) || !strcasecmp( name, "game.dat" ) ||
           !strcasecmp( name, "WorldBuilder.exe" );
}

/* Zero Hour names its own archives with a ZH suffix and looks for these by
 * name (GameEngine::init, FileSystem::areMusicFilesOnCD); the base game's
 * have no suffix, Music.big among them (MUSIC_BIG). */
static inline unsigned int generals_file_kind( const char *name )
{
    static const char *const zero_hour[] = { "INIZH.big", "MusicZH.big", "gensecZH.big" };
    static const char *const base[] = { "INI.big", "Music.big", "W3D.big" };
    unsigned int i;

    if (!strcasecmp( name, "generals.exe" )) return GENERALS_FOLDER_EXE;
    for (i = 0; i < sizeof(zero_hour) / sizeof(zero_hour[0]); i++)
        if (!strcasecmp( name, zero_hour[i] )) return GENERALS_FOLDER_ZH;
    for (i = 0; i < sizeof(base) / sizeof(base[0]); i++)
        if (!strcasecmp( name, base[i] ))
            return GENERALS_FOLDER_BASE | (!strcasecmp( name, "Music.big" ) ? GENERALS_FOLDER_MUSIC : 0);
    return 0;
}

/* What a folder holds, read from its listing, as the card may keep the
 * names in any case. A Mac's ._ files beside them match no name. */
static inline unsigned int generals_folder_kind( const char *dir )
{
    DIR *listing = opendir( dir );
    struct dirent *entry;
    unsigned int kind = 0;

    if (!listing) return 0;
    while ((entry = readdir( listing )))
        kind |= generals_file_kind( entry->d_name );
    closedir( listing );
    return kind;
}

static inline int generals_is_base( unsigned int kind )
{
    return (kind & (GENERALS_FOLDER_EXE | GENERALS_FOLDER_BASE)) == (GENERALS_FOLDER_EXE | GENERALS_FOLDER_BASE) &&
           !(kind & GENERALS_FOLDER_ZH);
}

/* The base game for the Zero Hour in zero_hour: the folder above it, when
 * Zero Hour was put inside the base game, or else the first by name of the
 * folders beside it, as the two installers place them. parent gets the
 * folder looked in and *checked how many folders were looked into. */
static inline int generals_find_base( const char *zero_hour, char *parent, size_t parent_size,
                                      char *base, size_t base_size, unsigned int *checked )
{
    const char *slash = strrchr( zero_hour, '/' ), *leaf;
    char best[256] = "", path[1024];
    struct dirent *entry;
    DIR *listing;
    size_t len;
    int ret;

    *checked = 0;
    base[0] = parent[0] = 0;
    if (!slash) return 0;
    leaf = slash + 1;
    len = slash - zero_hour;
    if (!len) return 0;
    if (zero_hour[len - 1] == ':') len++;  /* sdmc:/Game -> sdmc:/ */
    if (len >= parent_size) return 0;
    memcpy( parent, zero_hour, len );
    parent[len] = 0;
    if (generals_is_base( generals_folder_kind( parent ) ))
    {
        ret = snprintf( base, base_size, "%s", parent );
        return ret > 0 && (size_t)ret < base_size;
    }
    if (!(listing = opendir( parent ))) return 0;
    while ((entry = readdir( listing )) && *checked < GENERALS_MAX_FOLDERS)
    {
        if (entry->d_name[0] == '.' || !strcasecmp( entry->d_name, leaf )) continue;
#ifdef DT_REG
        if (entry->d_type == DT_REG) continue;
#endif
        ret = snprintf( path, sizeof(path), "%s%s%s", parent,
                        parent[len - 1] == '/' ? "" : "/", entry->d_name );
        if (ret <= 0 || (size_t)ret >= sizeof(path)) continue;
        ++*checked;
        if (!generals_is_base( generals_folder_kind( path ) )) continue;
        if (!best[0] || strcasecmp( entry->d_name, best ) < 0)
            snprintf( best, sizeof(best), "%s", entry->d_name );
    }
    closedir( listing );
    if (!best[0]) return 0;
    ret = snprintf( base, base_size, "%s%s%s", parent, parent[len - 1] == '/' ? "" : "/", best );
    return ret > 0 && (size_t)ret < base_size;
}

/* InstallPath as the installer writes it, ending in a backslash: the game
 * puts "*.big" straight after it (Win32LocalFileSystem::getFileListInDirectory). */
static inline int generals_install_path( const char *dos, char *out, size_t size )
{
    size_t len = strlen( dos ), slash;

    if (!len) return 0;
    slash = dos[len - 1] != '\\';
    if (len + slash >= size) return 0;
    memcpy( out, dos, len );
    if (slash) out[len++] = '\\';
    out[len] = 0;
    return 1;
}

/* The card path of C:\... or Z:\..., the reverse of launcher_dos_path; 0 for
 * another drive, which cannot be looked at from here. */
static inline int generals_card_path( const char *dos, char *out, size_t size )
{
    const char *prefix;
    size_t i, len;
    int ret;

    if ((dos[0] | 0x20) == 'c') prefix = LAUNCHER_DRIVE_C "/";
    else if ((dos[0] | 0x20) == 'z') prefix = "sdmc:/";
    else return 0;
    if (dos[1] != ':' || dos[2] != '\\') return 0;
    ret = snprintf( out, size, "%s%s", prefix, dos + 3 );
    if (ret <= 0 || (size_t)ret >= size) return 0;
    for (i = strlen( prefix ); out[i]; i++) if (out[i] == '\\') out[i] = '/';
    len = strlen( out );
    while (len > strlen( prefix ) && out[len - 1] == '/') out[--len] = 0;
    if (len == strlen( prefix ) && len > 6) out[--len] = 0;  /* C:\ is drive_c itself */
    return 1;
}

/* UTF-8 of the card to UTF-16 of the registry and back; the count of
 * UTF-16 units or bytes without the terminator, or -1 when it does not fit
 * or is not well formed. */
static inline int generals_utf8_to_utf16( const char *in, uint16_t *out, size_t capacity )
{
    const unsigned char *s = (const unsigned char *)in;
    size_t n = 0;

    while (*s)
    {
        uint32_t c;
        int extra;

        if (*s < 0x80) { c = *s++; extra = 0; }
        else if ((*s & 0xe0) == 0xc0) { c = *s++ & 0x1f; extra = 1; }
        else if ((*s & 0xf0) == 0xe0) { c = *s++ & 0x0f; extra = 2; }
        else if ((*s & 0xf8) == 0xf0) { c = *s++ & 0x07; extra = 3; }
        else return -1;
        while (extra--)
        {
            if ((*s & 0xc0) != 0x80) return -1;
            c = (c << 6) | (*s++ & 0x3f);
        }
        if (c >= 0x10000)
        {
            if (c > 0x10ffff || n + 2 >= capacity) return -1;
            c -= 0x10000;
            out[n++] = 0xd800 | (c >> 10);
            out[n++] = 0xdc00 | (c & 0x3ff);
        }
        else
        {
            if (n + 1 >= capacity) return -1;
            out[n++] = c;
        }
    }
    if (n >= capacity) return -1;
    out[n] = 0;
    return n;
}

static inline int generals_utf16_to_utf8( const uint16_t *in, size_t count, char *out, size_t size )
{
    size_t i, n = 0;

    for (i = 0; i < count && in[i]; i++)
    {
        uint32_t c = in[i];

        if (c >= 0xd800 && c < 0xdc00 && i + 1 < count && in[i + 1] >= 0xdc00 && in[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (in[++i] - 0xdc00);
        if (c < 0x80)
        {
            if (n + 1 >= size) return -1;
            out[n++] = c;
        }
        else if (c < 0x800)
        {
            if (n + 2 >= size) return -1;
            out[n++] = 0xc0 | (c >> 6);
            out[n++] = 0x80 | (c & 0x3f);
        }
        else if (c < 0x10000)
        {
            if (n + 3 >= size) return -1;
            out[n++] = 0xe0 | (c >> 12);
            out[n++] = 0x80 | ((c >> 6) & 0x3f);
            out[n++] = 0x80 | (c & 0x3f);
        }
        else
        {
            if (n + 4 >= size) return -1;
            out[n++] = 0xf0 | (c >> 18);
            out[n++] = 0x80 | ((c >> 12) & 0x3f);
            out[n++] = 0x80 | ((c >> 6) & 0x3f);
            out[n++] = 0x80 | (c & 0x3f);
        }
    }
    if (n >= size) return -1;
    out[n] = 0;
    return n;
}

#endif
