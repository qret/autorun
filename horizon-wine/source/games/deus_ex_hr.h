#ifndef AUTORUN_DEUS_EX_HR_H
#define AUTORUN_DEUS_EX_HR_H

/* Deus Ex: Human Revolution (1.4.651.0, DXHR.exe beside its BIGFILE.000)
 * keeps its display settings in HKCU\Software\Eidos\Deus Ex: HR\Graphics.
 * Left to choose them itself on the Switch it drew its picture as a narrow
 * upright strip in the middle of the screen, and again whenever its video
 * options were applied in game; a player's settings show the whole picture.
 * AspectRatio is the screen's width over its height times 10000 (17777 is
 * 16:9; 23703 for 2560x1080 in the guides for wide screens), and the narrowest
 * the game's menu offers is 5:4. These helpers tell the game by its files and
 * say which values runtime.c writes: those of the user that are not there
 * yet, and an AspectRatio no screen has, replaced by the Switch's 16:9. */

#include <dirent.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#define DXHR_ASPECT_16_9 17777u
/* 5:4 is 12500 and 21:9 about 23333: anything outside these bounds is no
 * proportion of a screen the game could be shown on. */
#define DXHR_ASPECT_MIN  12000u
#define DXHR_ASPECT_MAX  40000u

#define DXHR_KEEP   0  /* the value is there and stays as it is */
#define DXHR_WRITE  1  /* not there yet: the user's value is written */
#define DXHR_REPAIR 2  /* an AspectRatio no screen has: 16:9 in its place */

#define DXHR_REG_SZ    1u
#define DXHR_REG_DWORD 4u

struct dxhr_value
{
    const char *name;
    const char *string;  /* a REG_SZ value; NULL for a REG_DWORD */
    uint32_t dword;
};

/* The player's Graphics key as the game wrote it, apart from AspectRatio
 * and the size: 960x540, fullscreen and windowed alike, filled out to the
 * screen by the runtime (FSR when it is on), Direct3D 9, the effects off. */
static const struct dxhr_value dxhr_graphics_values[] =
{
    { "AdapterId", NULL, 0 },
    { "AdapterIdentifier", "{00000000-0000-0000-0000-000000000000}", 0 },
    { "AntiAliasingMode", NULL, 0 },
    { "AspectRatio", NULL, DXHR_ASPECT_16_9 },
    { "AtiForceFetch4", NULL, 0 },
    { "BestTextureFilter", NULL, 1 },
    { "Brightness", NULL, 50 },
    { "Contrast", NULL, 500 },
    { "CreateGameFourCC", NULL, 1 },
    { "DisableDriverManagement", NULL, 0 },
    { "DisableDynamicTextures", NULL, 1 },
    { "DisableHardwareShadowMaps", NULL, 1 },
    { "DisableHardwareVP", NULL, 0 },
    { "DisableNonPow2Textures", NULL, 0 },
    { "DisableNullRenderTargets", NULL, 0 },
    { "DisablePureDevice", NULL, 0 },
    { "DOF", NULL, 0 },
    { "DontDeferShaderCreation", NULL, 1 },
    { "DX11AdapterId", NULL, 0 },
    { "DX11OutputId", NULL, 0 },
    { "EnableDirectX11", NULL, 0 },
    { "EnableGDI_Cursor", NULL, 1 },
    { "EnableMultiCoreFlush", NULL, 1 },
    { "EnablePostProcess", NULL, 0 },
    { "EnableTessellation", NULL, 0 },
    { "EnableTripleBuffer", NULL, 0 },
    { "EnableVSync", NULL, 0 },
    { "Fullscreen", NULL, 1 },
    { "FullscreenHeight", NULL, 540 },
    { "FullscreenRefreshRate", NULL, 60 },
    { "FullscreenWidth", NULL, 960 },
    { "LockedWindowHeight", NULL, 540 },
    { "LockedWindowWidth", NULL, 960 },
    { "LockWindowAspect", NULL, 1 },
    { "LockWindowResolution", NULL, 1 },
    { "LockWindowSize", NULL, 1 },
    { "PresentationIntervalTwo", NULL, 0 },
    { "ShadowMode", NULL, 0 },
    { "Showborder", NULL, 1 },
    { "SSAO", NULL, 0 },
    { "StereoMode", NULL, 0 },
    { "UseD3DFPUPreserve", NULL, 0 },
    { "UseRefDevice", NULL, 0 },
    { "UseShaderUsageData", NULL, 1 },
};

/* From the key above Graphics, the engine's own values only: its job
 * threads, focus and window. The player's (g_*: difficulty, volumes,
 * languages) and the Controls key are the game's to make. */
static const struct dxhr_value dxhr_general_values[] =
{
    { "AllowJobStealing", NULL, 0 },
    { "D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS", NULL, 1 },
    { "DisableForceFeedback", NULL, 0 },
    { "DontPauseOnFocusLoss", NULL, 0 },
    { "DontSleepOnFocusLoss", NULL, 0 },
    { "ForceJobThreadCount", NULL, 2 },
    { "Topmost", NULL, 0 },
};

static inline const char *dxhr_basename( const char *path )
{
    const char *name = path;

    for (const char *p = path; *p; p++) if (*p == '/' || *p == '\\') name = p + 1;
    return name;
}

/* DXHR.exe; the Director's Cut is DXHRDC.exe and keeps its settings under
 * another key ("Deus Ex: HRDC"), and is not this game. */
static inline int dxhr_target( const char *target )
{
    return !strcasecmp( dxhr_basename( target ), "DXHR.exe" );
}

/* The game's first archive in the program's folder, in any case. */
static inline int dxhr_folder( const char *dir )
{
    DIR *listing = opendir( dir );
    struct dirent *entry;
    int found = 0;

    if (!listing) return 0;
    while (!found && (entry = readdir( listing )))
        found = !strcasecmp( entry->d_name, "BIGFILE.000" );
    closedir( listing );
    return found;
}

static inline int dxhr_aspect_fits( uint32_t value )
{
    return value >= DXHR_ASPECT_MIN && value <= DXHR_ASPECT_MAX;
}

/* What becomes of one value, given whether it is there, its type and, for
 * a REG_DWORD, its number. Only AspectRatio is ever changed once there. */
static inline int dxhr_value_action( const struct dxhr_value *value, int present, uint32_t type, uint32_t dword )
{
    if (!present) return DXHR_WRITE;
    if (!value->string && !strcmp( value->name, "AspectRatio" ) &&
        (type != DXHR_REG_DWORD || !dxhr_aspect_fits( dword )))
        return DXHR_REPAIR;
    return DXHR_KEEP;
}

#endif
