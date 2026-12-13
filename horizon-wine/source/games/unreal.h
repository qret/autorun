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

#endif
