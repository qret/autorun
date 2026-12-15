#ifndef AUTORUN_GAME_PROFILES_H
#define AUTORUN_GAME_PROFILES_H

/* Defaults for games known to stop on Autorun's own, taken only where the
 * game's settings choose nothing else. A game is told by its program's name,
 * the folders that program sits in under the game's folder, and a folder of
 * the game's beside them, so another program of that name is left alone;
 * a Unity game on Mono by the runtime it carries (game_profile_unity_mono).
 * The launcher shows these defaults and the runtime takes them, writing a
 * [PROFILE] line for each. A profile's DXVK is the one exception: while it is
 * tested it goes over the game's choice of DXVK version, said in the log. */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "../carafe_dxvk.h"
#include "../fex_options.h"

struct game_profile
{
    const char *name;     /* the game, for the log */
    const char *program;  /* the program's file name, in any case; NULL for a Unity player on Mono */
    const char *folders;  /* the folders it is in under the game's folder, '/' between them; "" none */
    const char *beside;   /* a folder in the game's folder */
    int box64;            /* Box64 when no CPU translator is chosen for it */
    const char *fex_option, *fex_value;  /* a FEX option when the game's settings leave it out */
    const char *why;      /* for the log */
    /* When the game's graphics go through DXVK (runtime.c, runtime_profile_dxvk):
     * a version of the official DXVK in drive_c/dxvk{,64}/versions, one of
     * our builds (LAUNCHER_DXVK_OWN_SUFFIX), taken over the game's choice if
     * it is on the card, and lines for dxvk.conf, which go with it before the
     * game's own dxvk.conf, so that one can still turn them off. NULL: the
     * game's choice and nothing more. The build with Carafe's patches
     * (CARAFE_DXVK_VERSION) is taken by runtime_carafe_dxvk instead, which
     * carafe-dxvk=0 turns off (carafe_dxvk.h). */
    const char *dxvk_version;
    const char *dxvk_conf;
    const char *dxvk_why; /* for the log, when the DXVK has a reason of its own; NULL: why */
};

static const struct game_profile game_profiles[] =
{
    /* Box64 runs it; on FEX the guest's stack overflows as the opening video
     * ends. */
    { "The Witcher", "witcher.exe", "System", "Data", 1, NULL, NULL,
      "the game's stack overflows on FEX after the opening video", NULL, NULL, NULL },
    /* Its Unreal Engine 3 rendering thread reads through a null pointer
     * (exe+0x274b26) or calls a pure virtual function on the way to a level
     * with FEX_TSOENABLED=0, on our runtime and on Carafe's alike: every such
     * run fell, Carafe's three at 85-106 s. With 1 Carafe ran it nine times
     * for 3 to 25 minutes and another build once for 9. One earlier build
     * run with 1 fell before the logo; the game's settings can still say 0.
     * Direct3D 9: walking, its rendering thread took 92-99 % of a core in
     * DXVK's calls, and fights ran at 7-16 FPS where Carafe's runtime, with
     * the Direct3D 9 front end on a thread of its own, ran 19-23
     * The test builds run it on our DXVK with Carafe's patches
     * carafe-dxvk=0 in its settings turns that off. */
    { "DmC: Devil May Cry", "DMC-DevilMayCry.exe", "Binaries/Win32", "DevilGame", 0,
      "FEX_TSOENABLED", "1", "Unreal Engine 3's rendering thread needs x86 store order", CARAFE_DXVK_VERSION, NULL,
      "its Direct3D 9 calls took a core of the rendering thread; Carafe's front end and effect threads take them off it" },
    /* The same engine's rendering thread reads through a null pointer, at
     * exe+0x402a9b, as the splash screen ends with FEX_TSOENABLED=0, and
     * loads its menu with 1. */
    { "Styx: Master of Shadows", "StyxGame.exe", "Binaries/Win64", "Engine", 0,
      "FEX_TSOENABLED", "1", "Unreal Engine 3's rendering thread needs x86 store order", NULL, NULL, NULL },
    /* Unity 6, IL2CPP, Direct3D 11, no quality settings. "New Game" ran out
     * of memory on the console with about 3 GB taken, 1.1 GB of it Vulkan's
     * Our DXVK 3.1.1 makes its static textures of 512
     * and larger smaller (d3d11.downscaleTextures), and those of 1024 and
     * larger a second time (d3d11.downscaleLevels): halving those of 1024
     * once saved 450 MB and was not enough. Its allocator
     * asks the driver for chunks of 32 MB at most instead of up to 256 MB
     * (dxvk.maxChunkSize). */
    { "Replaced", "Replaced.exe", "", "Replaced_Data", 0, NULL, NULL,
      "its textures and DXVK's memory chunks did not fit the console's memory",
      "3.1.1-autorun", "d3d11.downscaleTextures = 512\nd3d11.downscaleLevels = 2\ndxvk.maxChunkSize = 32\n", NULL },
    /* Resident Evil 2 (2019), RE Engine, Direct3D 11. Twice in two runs it
     * reached its menu and ran out of memory as the first load began, about
     * 2.94 GB taken, 1.13 GB of it Vulkan's, two chunks of 256 MB among
     * that, on Sarek 1.14.1. The same remedy as
     * Replaced. Its folder holds the program, its .pak files and no folder
     * of its own to tell it by: re2.exe is the remake's program only (the
     * 1998 game's is ResidentEvil2.exe), so the game's folder itself is
     * what stands beside it. */
    { "Resident Evil 2", "re2.exe", "", "", 0, NULL, NULL,
      "its textures and DXVK's memory chunks did not fit the console's memory",
      "3.1.1-autorun", "d3d11.downscaleTextures = 512\nd3d11.downscaleLevels = 2\ndxvk.maxChunkSize = 32\n", NULL },
    /* FEX_X87REDUCEDPRECISION=1, every game's default, does x87 in doubles
     * instead of 80 bits. GTA San Andreas's intro cutscene then never ends
     * and its barber's animation stops halfway, on FEX itself: one of its
     * sums needs the 80 bits (FEX-Emu/FEX issue 6180, 1.0 and Steam's exe).
     * gta_sa.exe and the Steam release's gta-sa.exe, beside the models
     * folder in the game's own. */
    { "GTA San Andreas", "gta_sa.exe", "", "models", 0, "FEX_X87REDUCEDPRECISION", "0",
      "its intro hangs with x87 in 64-bit precision (FEX issue 6180)", NULL, NULL, NULL },
    { "GTA San Andreas", "gta-sa.exe", "", "models", 0, "FEX_X87REDUCEDPRECISION", "0",
      "its intro hangs with x87 in 64-bit precision (FEX issue 6180)", NULL, NULL, NULL },
    /* Any Unity game whose scripts Mono compiles as it runs: with page
     * tracking FEX ran BALDI at 42-52 FPS instead of 3-7 and CloverPit at 28
     * instead of 1. Last, so a game's own profile wins. */
    { "Unity on Mono", NULL, NULL, NULL, 0, "FEX_SMCCHECKS", "mtrack",
      "Mono's compiled code ran several times faster with page tracking", NULL, NULL, NULL },
};

/* A file, not a folder, at <directory><name>. */
static inline int game_profile_file( const char *directory, int length, const char *name )
{
    char path[1024];
    struct stat st;
    int n = snprintf( path, sizeof(path), "%.*s%s", length, directory, name );

    return n >= 0 && (size_t)n < sizeof(path) && !stat( path, &st ) && S_ISREG( st.st_mode );
}

/* A Unity player run by Mono: <game>.exe beside its <game>_Data folder and a
 * Mono runtime, MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll since Unity
 * 2017, <game>_Data/Mono/mono.dll before it. IL2CPP's players, with
 * GameAssembly.dll beside them, compile their scripts ahead and are left
 * alone, as is any other program in the folder. */
static inline int game_profile_unity_mono( const char *path )
{
    const char *slash = strrchr( path, '/' ), *dot;
    char data[1024], mono[1024];
    struct stat st;
    int folder, stem, n;

    if (!slash || !(dot = strrchr( slash, '.' )) || strcasecmp( dot, ".exe" )) return 0;
    folder = slash + 1 - path;
    stem = dot - slash - 1;
    n = snprintf( data, sizeof(data), "%.*s%.*s_Data", folder, path, stem, slash + 1 );
    if (stem <= 0 || n < 0 || (size_t)n >= sizeof(data) || stat( data, &st ) || !S_ISDIR( st.st_mode )) return 0;
    if (game_profile_file( path, folder, "GameAssembly.dll" )) return 0;
    if (game_profile_file( path, folder, "MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll" )) return 1;
    n = snprintf( mono, sizeof(mono), "%.*s_Data/Mono/mono.dll", stem, slash + 1 );
    return n >= 0 && (size_t)n < sizeof(mono) && game_profile_file( path, folder, mono );
}

/* Any Unity player, Mono's or IL2CPP's: <game>.exe beside its <game>_Data
 * folder and UnityPlayer.dll (Unity 2017.2 on), GameAssembly.dll (IL2CPP)
 * or a Mono runtime (game_profile_unity_mono, which an older player with
 * its engine in the program has). data gets <game>_Data, in '/' form, where
 * app.info names the registry key its settings go to (runtime.c,
 * runtime_unity_quality). */
static inline int game_profile_unity_player( const char *target, char *data, size_t size )
{
    char path[1024];
    const char *slash, *dot;
    size_t length = strlen( target ), i;
    struct stat st;
    int folder, stem, n;

    if (length >= sizeof(path)) return 0;
    for (i = 0; i <= length; i++) path[i] = (target[i] == '\\') ? '/' : target[i];
    if (!(slash = strrchr( path, '/' )) || !(dot = strrchr( slash, '.' )) || strcasecmp( dot, ".exe" )) return 0;
    folder = slash + 1 - path;
    stem = dot - slash - 1;
    n = snprintf( data, size, "%.*s%.*s_Data", folder, path, stem, slash + 1 );
    if (stem <= 0 || n < 0 || (size_t)n >= size || stat( data, &st ) || !S_ISDIR( st.st_mode )) return 0;
    return game_profile_file( path, folder, "UnityPlayer.dll" ) || game_profile_file( path, folder, "GameAssembly.dll" ) ||
           game_profile_unity_mono( path );
}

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
        int n;
        size_t root;

        if (!profile->program)
        {
            if (game_profile_unity_mono( path )) return profile;
            continue;
        }
        /* No folders: the program is in the game's folder itself. */
        n = profile->folders[0] ? snprintf( suffix, sizeof(suffix), "/%s/%s", profile->folders, profile->program )
                                : snprintf( suffix, sizeof(suffix), "/%s", profile->program );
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

/* An option's choice when the game's settings leave it out. */
static inline int game_profile_fex_choice( const struct game_profile *profile, const struct nx_fex_option *option )
{
    int choice;

    if (profile && profile->fex_option && !strcmp( profile->fex_option, option->name ) &&
        (choice = nx_fex_option_choice( option, profile->fex_value )) >= 0) return choice;
    return option->default_choice;
}

#endif
