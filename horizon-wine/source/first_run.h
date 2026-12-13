#ifndef AUTORUN_FIRST_RUN_H
#define AUTORUN_FIRST_RUN_H

/* A game's first run on the Switch starts at 720p with its engine's lowest
 * graphics settings; what the player or the game has already set is left as
 * it is. The screen is 1280x720 and every larger image is scaled down into it
 * (win32u vulkan.c), and the GPU and memory are a laptop's of 2015: the
 * defaults a game picks for a desktop machine cost frame rate and memory the
 * player never sees the gain of. The engine's own menu changes everything
 * afterwards, as on Windows.
 *
 * Two engines keep their settings where nothing else is: a Unity player in
 * its PlayerPrefs (HKCU\Software\<company>\<product>, filled by the registry
 * server when asked for and missing, horizon_registry_fill.h), an Unreal
 * Engine 4 or 5 game in %LOCALAPPDATA%\<Project>\Saved\Config\<platform>\
 * GameUserSettings.ini, written here only when the game has none. Other
 * engines are left alone.
 *
 * Whether it was done is kept outside the game's files, in a mark beside the
 * game's settings file (<base>.wine-nx-firstrun.txt): a game that rewrites or
 * deletes its own settings file cannot make the next run apply it again over
 * what the player chose (the [Autorun] SettingsApplied line game_settings.c
 * keeps inside a game's INI can be lost so). A game
 * that already has its settings when this first sees it gets the mark too,
 * and from then nothing.
 *
 * Nothing here knows the console: the host test runs it on a scratch folder
 * (tests/first_run.c). */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define FIRST_RUN_SETTINGS_SUFFIX ".wine-nx.txt"
#define FIRST_RUN_MARK_SUFFIX     ".wine-nx-firstrun.txt"
#define FIRST_RUN_UNREAL_FILE     "GameUserSettings.ini"

enum first_run_engine
{
    FIRST_RUN_OTHER,
    FIRST_RUN_UNITY,
    FIRST_RUN_UNREAL,
};

enum first_run_step
{
    FIRST_RUN_SKIP_OFF,     /* first-run-low=0 or no-first-run-low.txt */
    FIRST_RUN_SKIP_ENGINE,  /* neither Unity nor Unreal: nothing known to set */
    FIRST_RUN_SKIP_MARKED,  /* done, or found set, on an earlier run */
    FIRST_RUN_GO,
};

/* What this run does. The switch first, so a player who turned it off reads
 * that and nothing else; the mark last, as it only means something for an
 * engine this knows. */
static inline int first_run_step( int enabled, int marked, int engine )
{
    if (!enabled) return FIRST_RUN_SKIP_OFF;
    if (engine != FIRST_RUN_UNITY && engine != FIRST_RUN_UNREAL) return FIRST_RUN_SKIP_ENGINE;
    if (marked) return FIRST_RUN_SKIP_MARKED;
    return FIRST_RUN_GO;
}

/* The mark beside the game's settings file: <base>.wine-nx-firstrun.txt for
 * <base>.wine-nx.txt, beside the program or in program-settings/ for a game
 * on USB (launcher_program_settings_path), as the memory notes are. */
static inline int first_run_mark_path( const char *settings_path, char *out, size_t size )
{
    size_t length = strlen( settings_path ), suffix = sizeof(FIRST_RUN_SETTINGS_SUFFIX) - 1;
    int n;

    if (size) out[0] = 0;
    if (length <= suffix || strcmp( settings_path + length - suffix, FIRST_RUN_SETTINGS_SUFFIX )) return 0;
    n = snprintf( out, size, "%.*s" FIRST_RUN_MARK_SUFFIX, (int)(length - suffix), settings_path );
    if (n <= 0 || (size_t)n >= size)
    {
        if (size) out[0] = 0;
        return 0;
    }
    return 1;
}

/* One line saying what was done, for whoever looks at the card. */
static inline int first_run_mark_write( const char *path, const char *text )
{
    FILE *file = fopen( path, "w" );
    int ok;

    if (!file) return 0;
    ok = fprintf( file, "%s\n", text ) > 0;
    if (fclose( file )) ok = 0;
    return ok;
}

/* Unreal Engine's major version from the ProductVersion of the program's
 * version resource (++UE4+Release-4.27-CL-0, ++UE5+Release-5.3-CL-...): 4 or
 * 5, 0 when it does not say (a game known by its -Win64-Shipping.exe only). */
static inline int first_run_unreal_major( const char *product_version )
{
    if (product_version && strstr( product_version, "++UE5+" )) return 5;
    if (product_version && strstr( product_version, "++UE4+" )) return 4;
    return 0;
}

/* The project's name, which names its folder under %LOCALAPPDATA%: the
 * folder above Binaries\Win64 (or Win32) the program is in, as a packaged
 * game is laid out (<Project>\Binaries\Win64\<Target>-Win64-Shipping.exe).
 * Not the program's name: that is the target's, which may differ. */
static inline int first_run_unreal_project( const char *target, char *out, size_t size )
{
    const char *end = target + strlen( target ), *part[4];
    size_t len[4];
    int i, n;

    if (size) out[0] = 0;
    /* The last four parts, from the program back to the project. */
    for (i = 0; i < 4; i++)
    {
        const char *p = end;

        while (p > target && p[-1] != '/' && p[-1] != '\\') p--;
        part[i] = p;
        len[i] = end - p;
        if (!len[i] || (p == target && i < 3)) return 0;
        end = p - 1;
    }
    if (len[1] != 5 || (strncasecmp( part[1], "Win64", 5 ) && strncasecmp( part[1], "Win32", 5 ))) return 0;
    if (len[2] != 8 || strncasecmp( part[2], "Binaries", 8 )) return 0;
    if (memchr( part[3], ':', len[3] )) return 0;  /* a drive, not a folder */
    n = snprintf( out, size, "%.*s", (int)len[3], part[3] );
    if (n <= 0 || (size_t)n >= size)
    {
        if (size) out[0] = 0;
        return 0;
    }
    return 1;
}

/* The folders under Saved\Config the engine reads its settings from:
 * WindowsNoEditor for UE4, Windows for UE5; both when the version is not
 * known, as the one it does not read is only a small file it never opens. */
static inline unsigned int first_run_unreal_platforms( int major, const char *platforms[2] )
{
    if (major == 4)
    {
        platforms[0] = "WindowsNoEditor";
        return 1;
    }
    if (major == 5)
    {
        platforms[0] = "Windows";
        return 1;
    }
    platforms[0] = "WindowsNoEditor";
    platforms[1] = "Windows";
    return 2;
}

/* GameUserSettings.ini as the engine writes it, with the first run's values.
 * [ScalabilityGroups] is the engine's own section (Scalability::LoadState),
 * read whatever class a game derives its settings from; each group at 0, Low.
 * sg.ResolutionQuality is a percentage of the 1280x720 asked for, which is
 * the screen: 100 keeps it sharp. GlobalIllumination and Reflection are
 * UE5's (Lumen off at 0); UE4 does not read them. The resolution lives in
 * the engine's class section, with Version, which UGameUserSettings compares
 * with its UE_GAMEUSERSETTINGS_VERSION, 5 in UE4 and UE5: a file of another
 * version is deleted and the defaults taken, as if it had never been there.
 * FullscreenMode 1 is a full-screen window, a game's usual default. VSync
 * off is the engine's default too: the launcher's own setting decides what
 * the screen waits for (win32u vulkan.c, wine_nx_graphics_configure), and the
 * game waiting as well only adds a frame of latency. */
static inline const char *first_run_unreal_text( void )
{
    return "[ScalabilityGroups]\r\n"
           "sg.ResolutionQuality=100.000000\r\n"
           "sg.ViewDistanceQuality=0\r\n"
           "sg.AntiAliasingQuality=0\r\n"
           "sg.ShadowQuality=0\r\n"
           "sg.GlobalIlluminationQuality=0\r\n"
           "sg.ReflectionQuality=0\r\n"
           "sg.PostProcessQuality=0\r\n"
           "sg.TextureQuality=0\r\n"
           "sg.EffectsQuality=0\r\n"
           "sg.FoliageQuality=0\r\n"
           "sg.ShadingQuality=0\r\n"
           "\r\n"
           "[/Script/Engine.GameUserSettings]\r\n"
           "bUseVSync=False\r\n"
           "bUseDynamicResolution=False\r\n"
           "ResolutionSizeX=1280\r\n"
           "ResolutionSizeY=720\r\n"
           "LastUserConfirmedResolutionSizeX=1280\r\n"
           "LastUserConfirmedResolutionSizeY=720\r\n"
           "FullscreenMode=1\r\n"
           "LastConfirmedFullscreenMode=1\r\n"
           "PreferredFullscreenMode=1\r\n"
           "Version=5\r\n";
}

/* Each folder of path made in turn; a drive's colon (sdmc:/) is no folder. */
static inline int first_run_make_folders( const char *path )
{
    char copy[1024];
    char *p;

    if ((size_t)snprintf( copy, sizeof(copy), "%s", path ) >= sizeof(copy)) return 0;
    for (p = copy + 1; *p; p++)
    {
        if (*p != '/' || p[-1] == ':') continue;
        *p = 0;
        if (mkdir( copy, 0777 ) && errno != EEXIST) return 0;
        *p = '/';
    }
    return !mkdir( copy, 0777 ) || errno == EEXIST;
}

enum
{
    FIRST_RUN_UNREAL_FAILED = -1,  /* not looked at or not written: tried again next run */
    FIRST_RUN_UNREAL_KEPT = 0,     /* the game has its settings: left, and marked */
    FIRST_RUN_UNREAL_WRITTEN = 1,
};

/* local: %LOCALAPPDATA% on the card. A GameUserSettings.ini in any of the
 * engine's folders is the game's, and nothing is written: the player's or
 * the game's choice. Only when there is none is ours written, created so it
 * cannot replace one made in between (O_EXCL). what says which files, and
 * for a failure, why. */
static inline int first_run_unreal_seed( const char *local, const char *project, int major, char *what,
                                         size_t what_size )
{
    const char *platforms[2], *text = first_run_unreal_text();
    unsigned int count = first_run_unreal_platforms( major, platforms ), i;
    char folder[900], path[960], done[600] = "", failed[300] = "";
    size_t length = strlen( text ), at = 0;
    int fd, ok;

    if (what_size) what[0] = 0;
    for (i = 0; i < count; i++)
    {
        snprintf( path, sizeof(path), "%s/%s/Saved/Config/%s/" FIRST_RUN_UNREAL_FILE, local, project, platforms[i] );
        if (!access( path, F_OK ))
        {
            snprintf( what, what_size, "%s\\Saved\\Config\\%s\\" FIRST_RUN_UNREAL_FILE, project, platforms[i] );
            return FIRST_RUN_UNREAL_KEPT;
        }
        if (errno != ENOENT)
        {
            snprintf( what, what_size, "%s\\Saved\\Config\\%s\\" FIRST_RUN_UNREAL_FILE " could not be looked at "
                      "(errno %d)", project, platforms[i], errno );
            return FIRST_RUN_UNREAL_FAILED;
        }
    }
    for (i = 0; i < count && !failed[0]; i++)
    {
        if ((size_t)snprintf( folder, sizeof(folder), "%s/%s/Saved/Config/%s", local, project, platforms[i] ) >=
                sizeof(folder) ||
            (size_t)snprintf( path, sizeof(path), "%s/" FIRST_RUN_UNREAL_FILE, folder ) >= sizeof(path))
        {
            snprintf( failed, sizeof(failed), "the path of %s is too long", project );
            break;
        }
        if (!first_run_make_folders( folder ))
        {
            snprintf( failed, sizeof(failed), "%s\\Saved\\Config\\%s not made (errno %d)", project, platforms[i],
                      errno );
            break;
        }
        if ((fd = open( path, O_WRONLY | O_CREAT | O_EXCL, 0666 )) < 0)
        {
            /* Made in between: the game's, as above. */
            if (errno == EEXIST && !at)
            {
                snprintf( what, what_size, "%s\\Saved\\Config\\%s\\" FIRST_RUN_UNREAL_FILE, project, platforms[i] );
                return FIRST_RUN_UNREAL_KEPT;
            }
            snprintf( failed, sizeof(failed), "%s\\Saved\\Config\\%s\\" FIRST_RUN_UNREAL_FILE " not made (errno %d)",
                      project, platforms[i], errno );
            break;
        }
        ok = write( fd, text, length ) == (ssize_t)length;
        if (ok && fsync( fd )) ok = 0;
        if (close( fd )) ok = 0;
        if (!ok)
        {
            /* Ours, cut short: a half file would be the game's from now. */
            unlink( path );
            snprintf( failed, sizeof(failed), "%s\\Saved\\Config\\%s\\" FIRST_RUN_UNREAL_FILE " not written",
                      project, platforms[i] );
            break;
        }
        at += snprintf( done + at, sizeof(done) - at, "%s%s\\Saved\\Config\\%s\\" FIRST_RUN_UNREAL_FILE,
                        at ? " and " : "", project, platforms[i] );
        if (at >= sizeof(done)) at = sizeof(done) - 1;
    }
    snprintf( what, what_size, "%s%s%s", done, done[0] && failed[0] ? "; " : "", failed );
    return done[0] ? FIRST_RUN_UNREAL_WRITTEN : FIRST_RUN_UNREAL_FAILED;
}

#endif
