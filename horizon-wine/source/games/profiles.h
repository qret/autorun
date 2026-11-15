#ifndef AUTORUN_GAME_PROFILES_H
#define AUTORUN_GAME_PROFILES_H

/* Defaults for games known to stop on Autorun's own, taken only where the
 * game's settings choose nothing else. A game is told by its program's name,
 * the folders that program sits in under the game's folder, and a folder of
 * the game's beside them, so another program of that name is left alone.
 * The launcher shows these defaults and the runtime takes them, writing a
 * [PROFILE] line for each. */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

struct game_profile
{
    const char *name;     /* the game, for the log */
    const char *program;  /* the program's file name, in any case */
    const char *folders;  /* the folders it is in under the game's folder, '/' between them */
    const char *beside;   /* a folder in the game's folder */
    int box64;            /* Box64 when no CPU translator is chosen for it */
    const char *why;      /* for the log */
};

static const struct game_profile game_profiles[] =
{
    /* Box64 runs it; on FEX the guest's stack overflows as the opening video
     * ends. */
    { "The Witcher", "witcher.exe", "System", "Data", 1,
      "the game's stack overflows on FEX after the opening video" },
};

static inline const struct game_profile *game_profile_find( const char *target )
{
    char path[1024], suffix[256], beside[1024];
    size_t length = strlen( target ), i;
    struct stat st;

    if (length >= sizeof(path)) return NULL;
    for (i = 0; i <= length; i++) path[i] = target[i] == '\\' ? '/' : target[i];
    for (i = 0; i < sizeof(game_profiles) / sizeof(game_profiles[0]); i++)
    {
        const struct game_profile *profile = game_profiles + i;
        int n = snprintf( suffix, sizeof(suffix), "/%s/%s", profile->folders, profile->program );
        size_t root;

        if (n < 0 || (size_t)n >= sizeof(suffix) || (size_t)n > length) continue;
        root = length - n;
        if (strcasecmp( path + root, suffix )) continue;
        /* .../<game>/<folders>/<program>: the folder beside is .../<game>/<beside>. */
        n = snprintf( beside, sizeof(beside), "%.*s/%s", (int)root, path, profile->beside );
        if (n < 0 || (size_t)n >= sizeof(beside)) continue;
        if (!stat( beside, &st ) && S_ISDIR( st.st_mode )) return profile;
    }
    return NULL;
}

/* The translator a game runs on: the one chosen for it, else Box64 when its
 * profile asks for it, else FEX. */
static inline int game_profile_fex( const struct game_profile *profile, int chosen, int fex )
{
    if (chosen) return fex;
    return !(profile && profile->box64);
}

#endif
