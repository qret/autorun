/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Where the shader caches live on the card.
 *
 * Mesa (nvc0 for OpenGL, NVK for Vulkan), DXVK and VKD3D-Proton keep what
 * they compiled between runs; without it a game compiles every shader again
 * and stutters for its first minutes. Before, all three were under
 * switch/wine/drive_c/users/steamuser/AppData/Local, and a fresh install of
 * switch/wine -- what a user does after a broken build -- took them with it
 * Now they are in switch/autorun-cache, which nothing of Autorun
 * writes or removes but these caches: the release archive and the in-app
 * update put files under switch/wine only (autorun_install.c, managed), and
 * the runtime's own removals stay there too (dxvk_releases.c, wine_mono.c).
 * shader-cache-outside-wine=false in settings.json keeps them where they were.
 *
 * Mesa's folder on the card is named after the Mesa it is for
 * (mesa-<revision>, the revision [VERSIONS] gives): NVK keys its cache by
 * "nvk-" and Mesa's version only (nvk_instance.c, no build id on Horizon), so
 * a build of the same version with another compiler would take the shaders an
 * older one made. A folder of another revision is removed at start-up, as it
 * can only be wrong for this Mesa.
 *
 * Who reads which name: Mesa runs in the runtime and takes
 * MESA_SHADER_CACHE_DIR from its unix environment, a card path. DXVK and
 * VKD3D-Proton run in the program and read the program's environment
 * (runtime_environment), Windows paths: Z: is the card's root (Wine-NX's
 * drives, launcher_dos_path). DXVK has two caches: the state cache of DXVK
 * 1.x and 2.x before 2.7, Sarek and GPL-async included, at
 * DXVK_STATE_CACHE_PATH/<exe name>.dxvk-cache (DxvkStateCache::getCacheDir),
 * and the shader cache of 3.x, the 3.1.1-autorun builds included, at
 * DXVK_SHADER_CACHE_PATH/<hash>.dxvk.lut and .dxvk.bin
 * (DxvkShaderCache::getDefaultFilePaths); both fall back to LOCALAPPDATA/dxvk,
 * where they were. Their names differ, so both go in one folder.
 * VKD3D-Proton keeps vkd3d-proton.<exe name>.cache and .cache.write in
 * VKD3D_SHADER_CACHE_PATH (vkd3d_pipeline_library_init_disk_cache), up to
 * AppData/Local/Autorun, a folder of other files as well.
 *
 * A cache is moved, never copied: the card is slow and its room the player's.
 * The first start with a setting takes the other setting's cache with it --
 * a folder renamed whole when the new one is not there yet, else entry by
 * entry, the one written last kept where both have one. */
#ifndef WINE_NX_SHADER_CACHE_H
#define WINE_NX_SHADER_CACHE_H

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SHADER_CACHE_CARD
#define SHADER_CACHE_CARD "sdmc:/switch/autorun-cache"
#endif
/* The same folder as the program names it (launcher_dos_path). */
#define SHADER_CACHE_CARD_DOS "Z:\\switch\\autorun-cache"
#ifndef SHADER_CACHE_WINE
#define SHADER_CACHE_WINE "sdmc:/switch/wine/drive_c/users/steamuser/AppData/Local"
#endif
/* The Mesa this runtime links (autorun_version.h, from the switch-dev image). */
#ifndef SHADER_CACHE_MESA_REVISION
#ifdef AUTORUN_MESA_REVISION
#define SHADER_CACHE_MESA_REVISION AUTORUN_MESA_REVISION
#else
#define SHADER_CACHE_MESA_REVISION "unknown"
#endif
#endif
#define SHADER_CACHE_MESA_PREFIX "mesa-"
#define SHADER_CACHE_MESA_NAME SHADER_CACHE_MESA_PREFIX SHADER_CACHE_MESA_REVISION
/* How deep a merge goes (Mesa: <dir>/mesa_shader_cache_sf/<driver>/<GPU>/<file>,
 * the files three folders down) and how many entries one start moves or
 * removes at most: the rest on the next start. */
#define SHADER_CACHE_DEPTH 3
#define SHADER_CACHE_MOVE_MAX 4096

enum { SHADER_CACHE_MESA, SHADER_CACHE_DXVK, SHADER_CACHE_VKD3D, SHADER_CACHE_COUNT };

struct shader_cache_place
{
    const char *name;     /* for the log */
    const char *wine;     /* in switch/wine, as before */
    const char *card;     /* outside it */
    const char *card_dos; /* the card's, as the program names it; NULL: read by the runtime */
    const char *wine_dos; /* switch/wine's, NULL: the program's own default (DXVK: LOCALAPPDATA\dxvk) */
    const char *only;     /* in a folder shared with other files, the names that are the cache's */
};

static const struct shader_cache_place shader_cache_places[SHADER_CACHE_COUNT] =
{
    { "Mesa", SHADER_CACHE_WINE "/mesa-shader-cache", SHADER_CACHE_CARD "/" SHADER_CACHE_MESA_NAME, NULL, NULL, NULL },
    { "DXVK", SHADER_CACHE_WINE "/dxvk", SHADER_CACHE_CARD "/dxvk", SHADER_CACHE_CARD_DOS "\\dxvk", NULL, NULL },
    { "VKD3D", SHADER_CACHE_WINE "/Autorun", SHADER_CACHE_CARD "/vkd3d", SHADER_CACHE_CARD_DOS "\\vkd3d",
      "C:\\users\\steamuser\\AppData\\Local\\Autorun", "vkd3d-proton." },
};

/* shader-cache-outside-wine, set once at start-up before Mesa or a program runs. */
static int shader_cache_on_card = 1;

static inline const char *shader_cache_dir( int which )
{
    return shader_cache_on_card ? shader_cache_places[which].card : shader_cache_places[which].wine;
}

/* The program's environment entries that name a cache folder, in
 * runtime_environment with no value: the value is put in here. */
static const struct { const char *name; int which; } shader_cache_variables[] =
{
    { "DXVK_SHADER_CACHE_PATH=", SHADER_CACHE_DXVK },
    { "DXVK_STATE_CACHE_PATH=", SHADER_CACHE_DXVK },
    { "VKD3D_SHADER_CACHE_PATH=", SHADER_CACHE_VKD3D },
};

/* Whether entry is one of them (1), and then its value, NULL for none: the
 * entry is left out and the program takes its default. */
static inline int shader_cache_environment( const char *entry, const char **value )
{
    size_t i;

    for (i = 0; i < sizeof(shader_cache_variables) / sizeof(shader_cache_variables[0]); i++)
    {
        const struct shader_cache_place *place = &shader_cache_places[shader_cache_variables[i].which];

        if (strncmp( entry, shader_cache_variables[i].name, strlen( shader_cache_variables[i].name ) )) continue;
        *value = shader_cache_on_card ? place->card_dos : place->wine_dos;
        return 1;
    }
    return 0;
}

/* The room their values take in the block, in characters. */
static inline size_t shader_cache_environment_chars(void)
{
    size_t i, chars = 0;
    const char *value;

    for (i = 0; i < sizeof(shader_cache_variables) / sizeof(shader_cache_variables[0]); i++)
        if (shader_cache_environment( shader_cache_variables[i].name, &value ) && value) chars += strlen( value );
    return chars;
}

struct shader_cache_moved
{
    int whole;                            /* the folder renamed in one go */
    unsigned int moved, dropped;          /* entries moved, older ones removed */
    int left;                             /* entries still where they were, -1: that folder is gone */
};

/* One pass over from's entries (those starting with only, if given) into to.
 * Returns whether it changed anything: a folder listing read while its
 * entries go may skip some, so the caller passes again. */
static inline int shader_cache_merge( const char *from, const char *to, const char *only, int depth,
                                      struct shader_cache_moved *m )
{
    char a[512], b[512];
    struct dirent *entry;
    struct stat sa, sb;
    int changed = 0;
    DIR *dir;

    if (!(dir = opendir( from ))) return 0;
    while (m->moved + m->dropped < SHADER_CACHE_MOVE_MAX && (entry = readdir( dir )))
    {
        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        if (only && strncmp( entry->d_name, only, strlen( only ) )) continue;
        if (snprintf( a, sizeof(a), "%s/%s", from, entry->d_name ) >= (int)sizeof(a) ||
            snprintf( b, sizeof(b), "%s/%s", to, entry->d_name ) >= (int)sizeof(b) || stat( a, &sa ))
            continue;
        if (stat( b, &sb ))
        {
            if (errno == ENOENT && !rename( a, b )) { m->moved++; changed = 1; }
        }
        else if (S_ISDIR( sa.st_mode ) && S_ISDIR( sb.st_mode ) && depth < SHADER_CACHE_DEPTH)
        {
            while (shader_cache_merge( a, b, NULL, depth + 1, m )) changed = 1;
            if (!rmdir( a )) changed = 1;
        }
        else if (S_ISREG( sa.st_mode ) && S_ISREG( sb.st_mode ))
        {
            /* The one written last stays. A cache's database and its index
             * are written in the same run (Mesa's foz_cache.foz and
             * foz_cache_idx.foz, DXVK's .lut and .bin), so the two are
             * taken from the same side; a tie keeps the destination's. */
            if (sa.st_mtime > sb.st_mtime)
            {
                if (!unlink( b ) && !rename( a, b )) { m->moved++; m->dropped++; changed = 1; }
            }
            else if (!unlink( a )) { m->dropped++; changed = 1; }
        }
    }
    closedir( dir );
    return changed;
}

/* How many of the cache's entries a folder has, -1 if it is not there. */
static inline int shader_cache_entries( const char *path, const char *only )
{
    DIR *dir = opendir( path );
    struct dirent *entry;
    int count = 0;

    if (!dir) return -1;
    while ((entry = readdir( dir )))
        if (strcmp( entry->d_name, "." ) && strcmp( entry->d_name, ".." ) &&
            (!only || !strncmp( entry->d_name, only, strlen( only ) )))
            count++;
    closedir( dir );
    return count;
}

/* A cache from where the other setting keeps it to where this one does. The
 * usual start finds nothing there: one stat. */
static inline void shader_cache_move( int which, struct shader_cache_moved *m )
{
    const struct shader_cache_place *place = &shader_cache_places[which];
    const char *from = shader_cache_on_card ? place->wine : place->card;
    const char *to = shader_cache_dir( which );
    const char *only = shader_cache_on_card ? place->only : NULL;
    struct stat st;
    int passes;

    memset( m, 0, sizeof(*m) );
    m->left = -1;
    if (stat( from, &st ) || !S_ISDIR( st.st_mode )) return;
    if (!only && stat( to, &st ) && errno == ENOENT && !rename( from, to ))
    {
        m->whole = 1;
        return;
    }
    mkdir( to, 0777 );
    for (passes = 0; passes < 4 && shader_cache_merge( from, to, only, 0, m ); passes++) continue;
    /* Its own folder goes once empty; a shared one stays. */
    if (!only) rmdir( from );
    m->left = shader_cache_entries( from, only );
}

/* A folder and what is in it, SHADER_CACHE_DEPTH + 1 folders down at most
 * (Mesa's files are three down), *budget entries at most. Returns whether
 * it is gone; counts the files removed. */
static inline int shader_cache_remove_tree( const char *path, int depth, unsigned int *files, unsigned int *budget )
{
    char child[512];
    struct dirent *entry;
    struct stat st;
    int again = 1;
    DIR *dir;

    while (again && *budget)
    {
        again = 0;
        if (!(dir = opendir( path ))) return 0;
        while (*budget && (entry = readdir( dir )))
        {
            if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
            if (snprintf( child, sizeof(child), "%s/%s", path, entry->d_name ) >= (int)sizeof(child) ||
                stat( child, &st ))
                continue;
            --*budget;
            if (S_ISDIR( st.st_mode ))
            {
                if (depth < SHADER_CACHE_DEPTH && shader_cache_remove_tree( child, depth + 1, files, budget ))
                    again = 1;
            }
            else if (!unlink( child ))
            {
                ++*files;
                again = 1;
            }
        }
        closedir( dir );
    }
    return !rmdir( path );
}

/* Mesa's caches on the card for another Mesa: mesa-<revision> folders
 * other than this one's. Returns how many folders went; files counts their
 * files, kept how many stayed (too deep, too many, or not removable). */
static inline unsigned int shader_cache_remove_older_mesa( unsigned int *files, unsigned int *kept )
{
    char path[512];
    struct dirent *entry;
    struct stat st;
    unsigned int removed = 0, budget = SHADER_CACHE_MOVE_MAX;
    DIR *dir;

    *files = *kept = 0;
    if (!(dir = opendir( SHADER_CACHE_CARD ))) return 0;
    while ((entry = readdir( dir )))
    {
        if (strncmp( entry->d_name, SHADER_CACHE_MESA_PREFIX, sizeof(SHADER_CACHE_MESA_PREFIX) - 1 ) ||
            !strcmp( entry->d_name, SHADER_CACHE_MESA_NAME ) ||
            snprintf( path, sizeof(path), SHADER_CACHE_CARD "/%s", entry->d_name ) >= (int)sizeof(path) ||
            stat( path, &st ) || !S_ISDIR( st.st_mode ))
            continue;
        if (shader_cache_remove_tree( path, 0, files, &budget )) removed++;
        else ++*kept;
    }
    closedir( dir );
    return removed;
}

/* Mesa's cache, counted for the [MESA] line (runtime.c): its one-file kind
 * keeps <dir>/mesa_shader_cache_sf/<driver id>/<GPU>/foz_cache.foz and
 * foz_cache_idx.foz, the files three folders down; the GPU's folder says
 * whose they are -- nvk_012b for NVK (Vulkan), NV12B for nvc0 (OpenGL)
 * Anything else (the multi-file kind's
 * mesa_shader_cache/<xx>/<file>, a marker) is other. Up to
 * SHADER_CACHE_MESA_MAX entries, a stat each. */
enum { SHADER_CACHE_NVK, SHADER_CACHE_OPENGL, SHADER_CACHE_OTHER, SHADER_CACHE_MESA_KINDS };
#define SHADER_CACHE_MESA_MAX 1024

struct shader_cache_mesa_files
{
    unsigned int files[SHADER_CACHE_MESA_KINDS];
    unsigned long long bytes[SHADER_CACHE_MESA_KINDS];
    unsigned int seen;
};

static inline int shader_cache_mesa_kind( const char *gpu )
{
    if (!strncasecmp( gpu, "nvk", 3 )) return SHADER_CACHE_NVK;
    if (!strncmp( gpu, "NV", 2 )) return SHADER_CACHE_OPENGL;
    return SHADER_CACHE_OTHER;
}

static inline void shader_cache_mesa_walk( const char *path, int depth, int kind, struct shader_cache_mesa_files *count )
{
    DIR *dir = opendir( path );
    struct dirent *entry;
    struct stat st;
    char child[512];

    if (!dir) return;
    while (count->seen < SHADER_CACHE_MESA_MAX && (entry = readdir( dir )))
    {
        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        count->seen++;
        if (snprintf( child, sizeof(child), "%s/%s", path, entry->d_name ) >= (int)sizeof(child) ||
            stat( child, &st ))
            continue;
        if (S_ISDIR( st.st_mode ))
        {
            /* The folders of a driver's folder are its GPUs'. */
            if (depth < SHADER_CACHE_DEPTH)
                shader_cache_mesa_walk( child, depth + 1, depth == 2 ? shader_cache_mesa_kind( entry->d_name ) : kind,
                                        count );
        }
        else
        {
            int file_kind = depth == SHADER_CACHE_DEPTH ? kind : SHADER_CACHE_OTHER;

            count->files[file_kind]++;
            count->bytes[file_kind] += (unsigned long long)st.st_size;
        }
    }
    closedir( dir );
}

static inline void shader_cache_mesa_count( const char *dir, struct shader_cache_mesa_files *count )
{
    memset( count, 0, sizeof(*count) );
    shader_cache_mesa_walk( dir, 0, SHADER_CACHE_OTHER, count );
}

#endif /* WINE_NX_SHADER_CACHE_H */
