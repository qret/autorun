/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * What stat said about paths on the SD card, and that a path is not there.
 * libnx answers a stat with up to five requests to the FS service (the entry
 * type, opening the file, its size, closing it, its times), all on the system
 * core. Wine looks a path up one directory at a time, and F.E.A.R. asks for
 * PunkBuster's pb/pbcl.dll and pb/pbclnew.dll, which are not there, many times
 * a second for as long as it runs: 340 stats a second, half the system core.
 *
 * Every change to the card goes through the same device (sd_cache.c), which
 * forgets a path when it is created, written, truncated or deleted, and
 * everything when a path is renamed or a directory removed, as the paths under
 * it change too.
 *
 * Pure logic, so tests/sd_stat_cache.c can drive it on the host.
 */
#ifndef WINE_NX_SD_STAT_CACHE_H
#define WINE_NX_SD_STAT_CACHE_H

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "sd_read_cache.h"  /* sd_cache_same_path */

#define SD_STAT_SLOTS 512
#define SD_STAT_WAYS  4      /* slots a path may take, from its hash on */

/* A path answers "not there" once the card has said so, which still asks the
 * card once for every name. Mewgenics asks for a mod's patch beside each of
 * its resources (a .gon.patch in data/items, a .merge in audio/voices): 1,602
 * names asked for the first time in one pause, each a request on the system
 * core. So a
 * directory the card has said "not there" about SD_DIR_LIST_AFTER times is
 * listed once, and a name that is not in the listing is not there without a
 * request. Listing up to 32 names takes three requests (open, one read, close),
 * what three missing names cost.
 *
 * The listing keeps a hash of each name with ASCII case folded, so it never
 * says "not there" for a name the card would find; a hash that matches asks
 * the card. A name with other letters, or ending in a dot or a space, which
 * the card may find by a rule of its own, always asks. A name made in the
 * directory (created, made a directory, renamed) forgets the listing
 * (sd_dir_forget, sd_stat_forget_all), and a listing that took place while a
 * name was made is not kept. Directories of more than SD_DIR_NAMES_MAX names are
 * not listed: at most 16 KB a directory, 256 KB in all.
 *
 * A directory the card says is not there at all (its listing failed with
 * ENOENT) is kept as such, every name in it "not there": before, its listing
 * failed and was tried again every SD_DIR_LIST_AFTER names, three requests
 * each time. Making the directory itself, or a
 * name in its parent, forgets it, as a rename or a removal forgets all. */
#define SD_DIR_SLOTS       16
#define SD_DIR_LIST_AFTER  3
#define SD_DIR_NAMES_MAX   4096
#define SD_DIR_PATH_MAX    1024

struct sd_stat_entry
{
    char *path;              /* NULL for a free slot */
    unsigned int hash;
    int error;               /* 0, or ENOENT for a path that is not there */
    unsigned int used;       /* when it was last asked for */
    struct stat st;
};

struct sd_dir_entry
{
    char *dir;               /* NULL for a free slot */
    unsigned int hash;
    unsigned int misses;     /* names the card said were not there, before a listing */
    unsigned int *names;     /* sorted hashes of its names, once listed */
    unsigned int count;
    unsigned int listing;    /* the listing under way, 0 for none */
    int refused;             /* too many names to keep */
    int absent;              /* the directory itself is not there */
    unsigned int used;
};

struct sd_stat_cache
{
    struct sd_stat_entry slots[SD_STAT_SLOTS];
    unsigned int clock;
    unsigned int hits, misses;
    struct sd_dir_entry dirs[SD_DIR_SLOTS];
    unsigned int listings;   /* the last listing token given out */
    unsigned int dir_hits;   /* "not there" from a listing */
    unsigned int absent_lists;  /* listings that found the directory not there */
    unsigned int evicted;       /* listings dropped for another directory's place */
};

/* The hash of a path as sd_cache_same_path compares it: without the device,
 * repeated or trailing slashes, and case. */
static inline unsigned int sd_stat_hash( const char *path )
{
    unsigned int hash = 2166136261u;

    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    for (;;)
    {
        char c;

        while (path[0] == '/' && (path[1] == '/' || !path[1])) path++;
        if (!(c = *path++)) return hash;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        hash = (hash ^ (unsigned char)c) * 16777619u;
    }
}

/* Only whole paths: a relative one means something else in another directory. */
static inline int sd_stat_cacheable( const char *path )
{
    return path[0] == '/' || !strncmp( path, "sdmc:/", 6 );
}

/* A name the card's file system cannot hold, so the path is not there. Wine
 * looks for a reparse point as the name with '?' after it (file.c) every time
 * a file is missing, and the card answers that with an error of its own that
 * says nothing about whether the path exists, so it would be asked every time. */
static inline int sd_stat_impossible( const char *path )
{
    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    return strpbrk( path, "?*<>|\"\\:" ) != NULL;
}

static inline struct sd_stat_entry *sd_stat_find( struct sd_stat_cache *cache, const char *path, unsigned int hash )
{
    unsigned int i;

    for (i = 0; i < SD_STAT_WAYS; i++)
    {
        struct sd_stat_entry *entry = &cache->slots[(hash + i) % SD_STAT_SLOTS];

        if (entry->path && entry->hash == hash && sd_cache_same_path( entry->path, path )) return entry;
    }
    return NULL;
}

/* 1 with what stat said, in *st or *error; 0 when the card has to be asked. */
static inline int sd_stat_lookup( struct sd_stat_cache *cache, const char *path, struct stat *st, int *error )
{
    struct sd_stat_entry *entry;

    if (sd_stat_impossible( path ))
    {
        cache->hits++;
        *error = ENOENT;
        return 1;
    }
    if (!sd_stat_cacheable( path ) || !(entry = sd_stat_find( cache, path, sd_stat_hash( path ) )))
    {
        cache->misses++;
        return 0;
    }
    entry->used = ++cache->clock;
    cache->hits++;
    *error = entry->error;
    if (!entry->error) *st = entry->st;
    return 1;
}

/* Keeps what the card said: a stat that worked, or a path that is not there.
 * Any other failure is asked again. */
static inline void sd_stat_store( struct sd_stat_cache *cache, const char *path, const struct stat *st, int error )
{
    struct sd_stat_entry *entry, *oldest = NULL;
    unsigned int hash, i;
    char *copy;

    if (!sd_stat_cacheable( path ) || (error && error != ENOENT)) return;
    hash = sd_stat_hash( path );
    if (!(entry = sd_stat_find( cache, path, hash )))
    {
        for (i = 0; i < SD_STAT_WAYS; i++)
        {
            struct sd_stat_entry *slot = &cache->slots[(hash + i) % SD_STAT_SLOTS];

            if (!slot->path) { oldest = slot; break; }
            if (!oldest || slot->used < oldest->used) oldest = slot;
        }
        if (!(copy = strdup( path ))) return;
        entry = oldest;
        free( entry->path );
        entry->path = copy;
        entry->hash = hash;
    }
    entry->error = error;
    if (!error) entry->st = *st;
    else memset( &entry->st, 0, sizeof(entry->st) );
    entry->used = ++cache->clock;
}

static inline void sd_stat_forget( struct sd_stat_cache *cache, const char *path )
{
    struct sd_stat_entry *entry;

    if (!path || !sd_stat_cacheable( path )) return;
    if (!(entry = sd_stat_find( cache, path, sd_stat_hash( path ) ))) return;
    free( entry->path );
    entry->path = NULL;
}

static inline void sd_dir_free( struct sd_dir_entry *entry )
{
    free( entry->dir );
    free( entry->names );
    memset( entry, 0, sizeof(*entry) );
}

/* Everything: a rename or a directory removed changes paths under it, and a
 * name may have been made anywhere. */
static inline void sd_stat_forget_all( struct sd_stat_cache *cache )
{
    unsigned int i;

    for (i = 0; i < SD_STAT_SLOTS; i++)
    {
        free( cache->slots[i].path );
        cache->slots[i].path = NULL;
    }
    for (i = 0; i < SD_DIR_SLOTS; i++) sd_dir_free( &cache->dirs[i] );
}

/* The hash of a name as the card compares it: ASCII case folded. */
static inline unsigned int sd_dir_name_hash( const char *name )
{
    unsigned int hash = 2166136261u;
    char c;

    while ((c = *name++))
    {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        hash = (hash ^ (unsigned char)c) * 16777619u;
    }
    return hash;
}

/* The directory of a whole path into dir, and its last name; NULL for a path
 * without both (a relative one, the root, a trailing slash, a long one). */
static inline const char *sd_dir_split( const char *path, char *dir )
{
    const char *name = strrchr( path, '/' );
    size_t len;

    if (!sd_stat_cacheable( path ) || !name || !name[1]) return NULL;
    len = name - path;
    if (!len || len >= SD_DIR_PATH_MAX) return NULL;
    memcpy( dir, path, len );
    dir[len] = 0;
    return name + 1;
}

static inline struct sd_dir_entry *sd_dir_find( struct sd_stat_cache *cache, const char *dir )
{
    unsigned int i, hash = sd_stat_hash( dir );

    for (i = 0; i < SD_DIR_SLOTS; i++)
    {
        struct sd_dir_entry *entry = &cache->dirs[i];

        if (entry->dir && entry->hash == hash && sd_cache_same_path( entry->dir, dir )) return entry;
    }
    return NULL;
}

/* 1 when the listing of path's directory says path is not there. */
static inline int sd_dir_absent( struct sd_stat_cache *cache, const char *path )
{
    char dir[SD_DIR_PATH_MAX];
    struct sd_dir_entry *entry;
    const char *name, *p;
    unsigned int hash, low, high;

    if (!(name = sd_dir_split( path, dir ))) return 0;
    for (p = name; *p; p++) if ((unsigned char)*p >= 0x80) return 0;
    if (p[-1] == '.' || p[-1] == ' ') return 0;
    if (!(entry = sd_dir_find( cache, dir )) || (!entry->names && !entry->absent)) return 0;
    hash = sd_dir_name_hash( name );
    for (low = 0, high = entry->absent ? 0 : entry->count; low < high;)
    {
        unsigned int mid = low + (high - low) / 2;

        if (entry->names[mid] == hash) return 0;
        if (entry->names[mid] < hash) low = mid + 1;
        else high = mid;
    }
    entry->used = ++cache->clock;
    cache->dir_hits++;
    return 1;
}

/* The card said path is not there. Returns the token of a listing to make of
 * its directory, whose path is then in dir, or 0. */
static inline unsigned int sd_dir_missed( struct sd_stat_cache *cache, const char *path, char *dir )
{
    struct sd_dir_entry *entry, *oldest = NULL;
    unsigned int i;
    char *copy;

    if (!sd_dir_split( path, dir )) return 0;
    if (!(entry = sd_dir_find( cache, dir )))
    {
        for (i = 0; i < SD_DIR_SLOTS; i++)
        {
            struct sd_dir_entry *slot = &cache->dirs[i];

            if (!slot->dir) { oldest = slot; break; }
            if (slot->listing) continue;
            if (!oldest || slot->used < oldest->used) oldest = slot;
        }
        if (!oldest || !(copy = strdup( dir ))) return 0;
        entry = oldest;
        if (entry->names || entry->absent) cache->evicted++;
        sd_dir_free( entry );
        entry->dir = copy;
        entry->hash = sd_stat_hash( dir );
    }
    entry->used = ++cache->clock;
    if (entry->names || entry->absent || entry->listing || entry->refused) return 0;
    if (++entry->misses < SD_DIR_LIST_AFTER) return 0;
    if (!++cache->listings) ++cache->listings;
    entry->listing = cache->listings;
    return entry->listing;
}

static inline int sd_dir_hash_order( const void *a, const void *b )
{
    unsigned int x = *(const unsigned int *)a, y = *(const unsigned int *)b;

    return x < y ? -1 : x > y;
}

/* What the listing with this token found: the hashes of its names, taken over,
 * or NULL when it failed or found more than SD_DIR_NAMES_MAX (too_many). Not
 * kept if a name was made in the directory meanwhile. */
static inline void sd_dir_listed( struct sd_stat_cache *cache, const char *dir, unsigned int token,
                                  unsigned int *names, unsigned int count, int too_many )
{
    struct sd_dir_entry *entry = sd_dir_find( cache, dir );

    if (!entry || !token || entry->listing != token)
    {
        free( names );
        return;
    }
    entry->listing = 0;
    entry->misses = 0;
    if (too_many) entry->refused = 1;
    if (!names) return;
    qsort( names, count, sizeof(*names), sd_dir_hash_order );
    entry->names = names;
    entry->count = count;
}

/* The listing with this token found no directory: the card said ENOENT. Not
 * kept if a name was made in it or its parent meanwhile. */
static inline void sd_dir_listed_absent( struct sd_stat_cache *cache, const char *dir, unsigned int token )
{
    struct sd_dir_entry *entry = sd_dir_find( cache, dir );

    if (!entry || !token || entry->listing != token) return;
    entry->listing = 0;
    entry->misses = 0;
    entry->absent = 1;
    cache->absent_lists++;
}

/* A name was made at path: its directory's listing, or one under way, is out
 * of date, and so is what is kept of path itself as a directory not there. */
static inline void sd_dir_forget( struct sd_stat_cache *cache, const char *path )
{
    char dir[SD_DIR_PATH_MAX];
    struct sd_dir_entry *entry;

    if (!path) return;
    if (!sd_dir_split( path, dir ))
    {
        /* A directory it cannot name: every listing goes. */
        unsigned int i;

        for (i = 0; i < SD_DIR_SLOTS; i++) sd_dir_free( &cache->dirs[i] );
        return;
    }
    if ((entry = sd_dir_find( cache, dir ))) sd_dir_free( entry );
    if ((entry = sd_dir_find( cache, path ))) sd_dir_free( entry );
}

#endif
