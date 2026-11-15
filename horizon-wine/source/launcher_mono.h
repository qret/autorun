#ifndef WINE_NX_LAUNCHER_MONO_H
#define WINE_NX_LAUNCHER_MONO_H

/* .NET for Windows programs, Wine Mono (wine_mono.h): its row in Settings, and
 * the question before a game that asked for it the last time starts again. */
struct ui;

/* What Settings shows beside the row: tone is enum ui_value_tone. */
const char *launcher_mono_status( const char *runtime_dir, int *tone );
void launcher_mono_open( struct ui *ui, const char *runtime_dir );
/* 1 when the game may start: Mono is there, the game did not ask for it, it
 * has just been installed, or the player starts the game without it. The
 * runtime names the program as it was started: its card path or C:\ path. */
int launcher_mono_ready( struct ui *ui, const char *runtime_dir, const char *program, const char *dos,
                         const char *title );
/* Whether the program's .exe imports mscoree.dll, directly or delay-loaded. */
int launcher_mono_uses_dotnet( const char *program );

#endif
