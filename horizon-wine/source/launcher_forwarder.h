#ifndef LAUNCHER_FORWARDER_H
#define LAUNCHER_FORWARDER_H

#include <stddef.h>
struct ui;
struct wine_nx_launcher_options;

struct launcher_forwarder_game
{
    unsigned int id;
    const char *name;
    const char *path;
    const char *artwork;
};

void launcher_forwarder_run( struct ui *ui, const struct wine_nx_launcher_options *options,
    const struct launcher_forwarder_game *game, char *api_key, size_t key_size,
    int (*pick_image)( void *, char *, size_t ), void *picker_data );

/* The forwarders built before this release, rebuilt in place once the
 * launcher is up, and what came of it said on the screen. Nothing when there
 * are none. */
void launcher_forwarder_update_all( struct ui *ui, const struct wine_nx_launcher_options *options );

#endif
