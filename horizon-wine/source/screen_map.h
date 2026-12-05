/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Where a window's picture is on the screen, for the touch screen and the
 * arrow.
 *
 * A Vulkan swapchain smaller or larger than the screen is drawn over the whole
 * screen by the fullscreen hack's blit (dlls/win32u/vulkan.c,
 * nx_scaled_host_extent), and an OpenGL window of another size than the
 * screen through a framebuffer of its own (dlls/win32u/opengl.c,
 * blit_framebuffer_surface): scaled with the aspect ratio kept and bars
 * around, wherever the window is on the desktop. Both say where, for every
 * size of window and screen, and this is the one calculation.
 *
 * A finger, and the arrow the stick moves, are on that screen, but the server
 * hit-tests them against the windows' desktop rectangles: Mewgenics' window
 * is 480x360 in the middle of a 1280x720 desktop, so most touches were "over
 * no window". The point is taken from the screen into the
 * window's client area and back, the way the picture is put there. A point on
 * a bar goes to the nearest edge of the picture.
 *
 * Screen points are in the pointer's pixels (the touch screen's, 1280x720),
 * which may differ from the screen buffers' (1920x1080 docked). */
#ifndef WINE_NX_SCREEN_MAP_H
#define WINE_NX_SCREEN_MAP_H

#include <math.h>

struct screen_map
{
    int on;
    double left, top, width, height;  /* the picture, in the pointer's pixels */
};

/* As the blit (vulkan.c, the fullscreen hack's constants): the largest scale
 * that fits, whole steps with integer scaling, a rectangle of whole pixels
 * with integer scaling or FSR, centred. */
static inline int screen_map_set( struct screen_map *map, unsigned int image_width, unsigned int image_height,
                                  unsigned int host_width, unsigned int host_height, int pointer_width,
                                  int pointer_height, int integer, int whole )
{
    double scale, width, height, left, top;

    map->on = 0;
    if (!image_width || !image_height || !host_width || !host_height || pointer_width <= 0 || pointer_height <= 0)
        return 0;
    scale = fmin( (double)host_width / image_width, (double)host_height / image_height );
    if (integer && scale >= 1.0) scale = floor( scale );
    width = image_width * scale;
    height = image_height * scale;
    if (whole || integer)
    {
        width = fmin( floor( width + 0.5 ), host_width );
        height = fmin( floor( height + 0.5 ), host_height );
        left = floor( (host_width - width) / 2 );
        top = floor( (host_height - height) / 2 );
    }
    else
    {
        left = (host_width - width) / 2;
        top = (host_height - height) / 2;
    }
    map->left = left * pointer_width / host_width;
    map->top = top * pointer_height / host_height;
    map->width = width * pointer_width / host_width;
    map->height = height * pointer_height / host_height;
    map->on = map->width > 0 && map->height > 0;
    return map->on;
}

static inline int screen_map_clamp( double value, int size )
{
    int whole = (int)floor( value );

    if (whole < 0) return 0;
    if (whole >= size) return size - 1;
    return whole;
}

/* A point on the screen to the client area of client_width by client_height
 * pixels (the picture is the whole client area, whatever its own size). */
static inline void screen_map_to_client( const struct screen_map *map, int x, int y, int client_width,
                                         int client_height, int *client_x, int *client_y )
{
    *client_x = screen_map_clamp( (x + 0.5 - map->left) * client_width / map->width, client_width );
    *client_y = screen_map_clamp( (y + 0.5 - map->top) * client_height / map->height, client_height );
}

/* And back: a point of the client area to the screen, inside the picture. */
static inline void screen_map_to_screen( const struct screen_map *map, int client_x, int client_y,
                                         int client_width, int client_height, int *x, int *y )
{
    *x = (int)floor( map->left + (client_x + 0.5) * map->width / client_width );
    *y = (int)floor( map->top + (client_y + 0.5) * map->height / client_height );
}

#endif
