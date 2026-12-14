#ifndef AUTORUN_UNREAL_H
#define AUTORUN_UNREAL_H

/* Unreal Engine 4 and 5 package a game as <Name>.exe, a small bootstrapper
 * (BootstrapPackagedGame), beside <Name>\Binaries\Win64\<Name>-Win64-Shipping.exe,
 * the game. The bootstrapper only checks the Windows components (the Visual
 * C++ runtime by the registry, XInput, DirectX) and then starts the game as a
 * second process, which Horizon cannot have: the launch is refused
 * ([LAUNCH] refused, horizon_launch_note.h) and nothing more happens (Queen's
 * Domain). The runtime starts the game in its place (runtime.c,
 * runtime_unreal_bootstrapper). Nothing here reads a file, so the host test
 * runs it as it is (tests/unreal.c). */

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define UNREAL_SHIPPING_SUFFIX "-Win64-Shipping.exe"

/* The game the bootstrapper at target ('/' or '\' paths) would start:
 * <folder>/<Name>/Binaries/Win64/<Name>-Win64-Shipping.exe, in target's own
 * separator. 0 when target is no <Name>.exe or the path does not fit. */
static inline int unreal_shipping_beside( const char *target, char *out, size_t size )
{
    const char *slash = strrchr( target, '/' ), *back = strrchr( target, '\\' ), *name, *dot;
    char sep = '/';
    int folder, stem, n;

    if (back && (!slash || back > slash))
    {
        slash = back;
        sep = '\\';
    }
    name = slash ? slash + 1 : target;
    if (!(dot = strrchr( name, '.' )) || strcasecmp( dot, ".exe" ) || dot == name) return 0;
    folder = (int)(name - target);
    stem = (int)(dot - name);
    n = snprintf( out, size, "%.*s%.*s%cBinaries%cWin64%c%.*s" UNREAL_SHIPPING_SUFFIX, folder, target, stem, name,
                  sep, sep, sep, stem, name );
    return n > 0 && (size_t)n < size;
}

/* The bootstrapper names itself in its version resource: ProductName and
 * FileDescription "BootstrapPackagedGame", OriginalFilename
 * "BootstrapPackagedGame-Win64-Shipping.exe" (4.27). A game's own launcher
 * beside the same folder is left alone. */
static inline int unreal_bootstrapper_named( const char *product_name, const char *original_filename )
{
    return (product_name && !strncasecmp( product_name, "BootstrapPackagedGame", 21 )) ||
           (original_filename && !strncasecmp( original_filename, "BootstrapPackagedGame", 21 ));
}

/* An Unreal Engine 4 or 5 game: its version resource says ++UE4+ or ++UE5+
 * in ProductVersion (++UE4+Release-4.27-CL-0), or its program is the
 * <Name>-Win64-Shipping.exe every packaged game has. The runtime starts such
 * a game in Auto with Horizon until a run decides (runtime.c): Queen's
 * Domain's first run under Standard reached the 96 threads and lost its
 * sound, and Horizon took it to a level three runs out of three. */
static inline int unreal_engine_game( const char *path, const char *product_version )
{
    size_t len = path ? strlen( path ) : 0, suffix = sizeof(UNREAL_SHIPPING_SUFFIX) - 1;

    if (product_version && (strstr( product_version, "++UE4+" ) || strstr( product_version, "++UE5+" ))) return 1;
    return len > suffix && path[len - suffix - 1] != '/' && path[len - suffix - 1] != '\\' &&
           !strcasecmp( path + len - suffix, UNREAL_SHIPPING_SUFFIX );
}

/* Unreal Engine 3 says nothing of itself in the version resource, and its
 * programs have their own names (DMC-DevilMayCry.exe, Dishonored.exe,
 * StyxGame.exe). What every packaged UE3 game has is its layout: the
 * program in <Root>/Binaries/Win32 or Win64 (or in Binaries itself, in the
 * engine's first games), and its packages in <Root>/<Name>Game/CookedPC,
 * CookedPCConsole or CookedPCServer -- DmC's DevilGame/CookedPCConsole,
 * Dishonored's DishonoredGame/CookedPCConsole, Styx's StyxGame/CookedPC, as
 * players' logs open them. UE4 and UE5 keep theirs in Content/Paks and
 * cook into no such folder; Mafia II (pc/mafia2.exe) and Wolfenstein (its
 * program at the top of its folder) are not laid out under Binaries at all.
 * DmC's first run under Standard reached the 96 threads and closed; Auto
 * with Horizon loaded it, so UE3 starts with Horizon too. */

/* The game's root for a program in <Root>/Binaries, <Root>/Binaries/Win32 or
 * <Root>/Binaries/Win64, '/' or '\' paths; 0 for any other program. */
static inline int unreal3_root( const char *target, char *out, size_t size )
{
    const char *end, *part[3];
    size_t len[3];
    int i, n, top;

    if (size) out[0] = 0;
    if (!target) return 0;
    end = target + strlen( target );
    /* The program, its folder and the one above, from the end. */
    for (i = 0; i < 3; i++)
    {
        const char *p = end;

        while (p > target && p[-1] != '/' && p[-1] != '\\') p--;
        part[i] = p;
        len[i] = end - p;
        if (p == target) break;
        end = p - 1;
    }
    if (i < 2 || !len[0]) return 0;
    if (len[1] == 8 && !strncasecmp( part[1], "Binaries", 8 )) top = 1;
    else if (i >= 2 && len[1] == 5 && (!strncasecmp( part[1], "Win32", 5 ) || !strncasecmp( part[1], "Win64", 5 )) &&
             len[2] == 8 && !strncasecmp( part[2], "Binaries", 8 )) top = 2;
    else return 0;
    /* The root ends before Binaries' separator; a drive alone is no game. */
    n = (int)(part[top] - target) - 1;
    if (n <= 0 || target[n - 1] == ':') return 0;
    n = snprintf( out, size, "%.*s", n, target );
    if (n <= 0 || (size_t)n >= size)
    {
        if (size) out[0] = 0;
        return 0;
    }
    return 1;
}

/* A folder the engine cooks a platform's packages into. */
static inline int unreal3_cooked_name( const char *name )
{
    return name && !strncasecmp( name, "Cooked", 6 );
}

/* Whether a folder in root holds a Cooked folder: where gets
 * <Folder>/<Cooked>. A few folders are looked into, none of them read. */
static inline int unreal3_cooked_beside( const char *root, char *where, size_t size )
{
    char path[1024];
    struct dirent *entry, *inner;
    DIR *top, *folder;
    unsigned int seen = 0, looked;
    int found = 0;

    if (size) where[0] = 0;
    if (!(top = opendir( root ))) return 0;
    while (!found && seen++ < 64 && (entry = readdir( top )))
    {
        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        if ((size_t)snprintf( path, sizeof(path), "%s/%s", root, entry->d_name ) >= sizeof(path)) continue;
        if (!(folder = opendir( path ))) continue;
        for (looked = 0; looked < 256 && (inner = readdir( folder )); looked++)
        {
            if (!unreal3_cooked_name( inner->d_name )) continue;
            snprintf( where, size, "%s/%s", entry->d_name, inner->d_name );
            found = 1;
            break;
        }
        closedir( folder );
    }
    closedir( top );
    return found;
}

/* An Unreal Engine 3 game: laid out under Binaries, a Cooked folder beside. */
static inline int unreal3_engine_game( const char *target, char *where, size_t size )
{
    char root[1024];

    if (size) where[0] = 0;
    return unreal3_root( target, root, sizeof(root) ) && unreal3_cooked_beside( root, where, size );
}

#endif
