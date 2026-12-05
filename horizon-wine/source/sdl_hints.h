/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * SDL's hints the runtime gives every program through its environment.
 *
 * SDL 2 (2.0.14 on) and SDL 3 on Windows take an XInput pad, a HID device
 * whose path holds "IG_", only through their raw input driver while that is
 * on, and it is on by default once hid.dll loads: the XInput driver then adds
 * no pad at all (SDL_xinputjoystick.c, AddXInputDevice), and the DirectInput
 * and HIDAPI drivers pass over XInput pads too (SDL_IsXInputDevice;
 * hidapi/windows/hid.c skips "&IG_"). The raw input driver reads the pad only
 * from WM_INPUT messages with the device's reports (SDL_rawinputjoystick.c,
 * RAWINPUT_WindowProc). Here no such message is ever sent and the pad is not
 * even listed for raw input (hid_gamepad.c), so an SDL game had no pad by any
 * path: Mewgenics, SDL 3.2.12. With raw input off SDL's
 * XInput driver takes player 1, which the runtime serves (xinput_unix.c).
 *
 * Windows.Gaming.Input is off as well. Its driver tells an XInput pad by the
 * version XInput gives (SDL_XINPUT_JoystickPresent through
 * SDL_JoystickHandledByAnotherDriver), and WGI's is 0 where ours is 0x0114,
 * so a pad WGI listed would come in a second time and every press twice
 * With the hint at 0 SDL 3's WGI_JoystickInit returns
 * before it asks WGI for anything, and its raw input driver, off already,
 * would not ask either (SDL_windows_gaming_input.c, SDL_rawinputjoystick.c).
 *
 * SDL reads a hint from the program's own environment before what the
 * program set, unless the program overrides it (SDL_hints.c,
 * SDL_SetHintWithPriority); on Windows through GetEnvironmentStringsW
 * (SDL_getenv.c, SDL_CreateEnvironment). That environment is not the
 * runtime's: runtime_create_process_params builds it from runtime_environment
 * and nothing of the unix one, so a setenv here never reached the game
 * These go into runtime_environment itself, and the log
 * reads them back from the block the program gets. The runtime takes no
 * variables from the user for the program, so there is nothing to keep.
 * Programs without SDL never read these names. */
#ifndef WINE_NX_SDL_HINTS_H
#define WINE_NX_SDL_HINTS_H

#include <stddef.h>

/* Sorted as runtime_environment is, between PUBLIC and SystemDrive. */
#define RUNTIME_SDL_ENVIRONMENT \
    "SDL_JOYSTICK_RAWINPUT=0\0" \
    "SDL_JOYSTICK_WGI=0\0"

/* The SDL_ entries of a program's environment block (NUL-separated, an
 * empty entry at its end), space-separated into out for the log; anything
 * outside ASCII is a '?'. Returns how many there are. */
static inline unsigned int runtime_sdl_environment_line( const WCHAR *environment, char *out, size_t size )
{
    unsigned int count = 0;
    size_t used = 0;

    if (size) out[0] = 0;
    while (*environment)
    {
        const WCHAR *entry = environment;
        size_t length = 0;

        while (environment[length]) length++;
        environment += length + 1;
        if (length < 4 || entry[0] != 'S' || entry[1] != 'D' || entry[2] != 'L' || entry[3] != '_') continue;
        count++;
        if (used + (used ? 1 : 0) + length + 1 > size) continue;
        if (used) out[used++] = ' ';
        while (length--)
        {
            out[used++] = *entry < 0x80 ? (char)*entry : '?';
            entry++;
        }
        out[used] = 0;
    }
    return count;
}

#endif
