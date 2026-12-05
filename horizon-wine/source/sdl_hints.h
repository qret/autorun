/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * SDL's hints the runtime gives every program through its environment.
 *
 * SDL 2 (2.0.14 on) and SDL 3 on Windows take an XInput pad, a HID device
 * whose path holds "IG_", only through their raw input driver while that is
 * on, and it is on by default once hid.dll loads: the XInput driver then adds
 * no pad at all (SDL_xinputjoystick.c, AddXInputDevice), and the DirectInput,
 * Windows.Gaming.Input and HIDAPI drivers pass over XInput pads too
 * (SDL_IsXInputDevice; hidapi/windows/hid.c skips "&IG_"). The raw input
 * driver reads the pad only from WM_INPUT messages with the device's reports
 * (SDL_rawinputjoystick.c, RAWINPUT_WindowProc). Here no such message is ever
 * sent and the pad is not even listed for raw input (hid_gamepad.c), so an
 * SDL game had no pad by any path: Mewgenics, SDL 3.2.12.
 * With raw input off SDL's XInput driver takes player 1, which the runtime
 * serves (xinput_unix.c).
 *
 * SDL reads a hint from the environment before what the program set, unless
 * the program overrides it (SDL_hints.c, SDL_SetHintWithPriority), and Wine
 * builds the program's environment from the runtime's before it starts
 * (dlls/ntdll/unix/env.c, get_initial_environment). A value already there is
 * kept. Programs without SDL never read these names. */
#ifndef WINE_NX_SDL_HINTS_H
#define WINE_NX_SDL_HINTS_H

#include <stdlib.h>

static const char *const runtime_sdl_hints[][2] =
{
    { "SDL_JOYSTICK_RAWINPUT", "0" },
};

/* Returns how many it set; one already in the environment is left alone. */
static inline int runtime_set_sdl_hints( void )
{
    size_t i;
    int set = 0;

    for (i = 0; i < sizeof(runtime_sdl_hints) / sizeof(runtime_sdl_hints[0]); i++)
    {
        if (getenv( runtime_sdl_hints[i][0] )) continue;
        if (!setenv( runtime_sdl_hints[i][0], runtime_sdl_hints[i][1], 0 )) set++;
    }
    return set;
}

#endif
