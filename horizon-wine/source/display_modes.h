/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Which display modes a game is shown (dlls/win32u/sysparams.c,
 * source_enum_display_settings).
 *
 * The screen is 1280x720 and stays so; any other mode a game sets is drawn
 * scaled into it (vulkan.c, nx_scaled_host_extent). The virtual modes go up to
 * 1920x1080 (get_virtual_modes), and a game choosing the largest mode it is
 * shown on its first run -- RE2 did, DmC, Styx and Train too -- renders 2.25
 * times the pixels of the screen to have them scaled down
 * So modes wider than 1280, or of more pixels than 1280x720,
 * are left out of the list; 1024x768 (fewer pixels) stays in it. They are
 * still accepted when set: Cryostasis asks for 1152x864 and Train for
 * 1600x900, and a mode out of the modes ChangeDisplaySettings knows would be
 * refused (DISP_CHANGE_BADMODE). allow-1080p=1 in the game's settings lists
 * them all, as before. */
#ifndef WINE_NX_DISPLAY_MODES_H
#define WINE_NX_DISPLAY_MODES_H

#define DISPLAY_MODES_LISTED_WIDTH  1280
#define DISPLAY_MODES_LISTED_HEIGHT 720

/* 1 if a mode of this size is listed to the game. */
static inline int display_mode_listed( unsigned int width, unsigned int height, int allow_large )
{
    if (allow_large) return 1;
    return width <= DISPLAY_MODES_LISTED_WIDTH &&
           (unsigned long long)width * height <=
           (unsigned long long)DISPLAY_MODES_LISTED_WIDTH * DISPLAY_MODES_LISTED_HEIGHT;
}

#endif
