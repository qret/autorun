#ifndef AUTORUN_D3D12_MARK_H
#define AUTORUN_D3D12_MARK_H

/* A game that closed because Direct3D 12 does not start under Direct3D DXVK
 * starts its next runs with Direct3D DXVK + VKD3D by itself. Under DXVK alone
 * the dxgi.dll is DXVK's, which Wine's d3d12.dll cannot create a device on
 * (dlls/ntdll/unix/horizon_exit_notes.h, horizon_exit_wine_adapter_refused):
 * Resident Evil 2's newest build closed so with "D3D12CreateDeviceFailed"
 * every run, and its PCDXver=DirectX11 does not choose Direct3D 11
 * The launcher's note asked the player to choose the
 * renderer by hand; a game that cannot run any other way is now marked when
 * that happens and taken there from then on, for every game, not RE2 only.
 *
 * The mark is kept beside the game's settings file, as the memory mark is
 * (low_memory.h): <base>.wine-nx-d3d12.txt, one line of why. It holds
 * while the game's settings choose Direct3D DXVK, the default; a game set to
 * Wine or to DXVK + VKD3D keeps what it chose. Choosing the Direct3D
 * renderer again in Game Settings removes it (launcher.c), as the player
 * then decides. d3d12-mark=0 in the game's settings or no-d3d12-mark.txt in
 * its folder turns it off, read and written alike.
 *
 * Nothing here knows the console: the host test runs it on a scratch folder
 * (tests/d3d12_mark.c). */

#include <stdio.h>
#include <string.h>
#include <strings.h>

#define D3D12_MARK_SETTINGS_SUFFIX ".wine-nx.txt"
#define D3D12_MARK_SUFFIX          ".wine-nx-d3d12.txt"
#define D3D12_MARK_OFF_FILE        "no-d3d12-mark.txt"
#define D3D12_MARK_SETTING         "d3d12-mark"

enum d3d12_mark_step
{
    D3D12_MARK_NONE,      /* no mark: no run closed for Direct3D 12 */
    D3D12_MARK_OFF,       /* d3d12-mark=0 or no-d3d12-mark.txt */
    D3D12_MARK_CHOSEN,    /* the game's settings choose Wine or DXVK + VKD3D: theirs */
    D3D12_MARK_GO,        /* DXVK chosen: DXVK + VKD3D in its place */
};

/* What a run does with the mark: the mark first, then the switch, then
 * what the settings chose (dxvk_chosen: Direct3D DXVK, the default). */
static inline int d3d12_mark_step( int marked, int enabled, int dxvk_chosen )
{
    if (!marked) return D3D12_MARK_NONE;
    if (!enabled) return D3D12_MARK_OFF;
    if (!dxvk_chosen) return D3D12_MARK_CHOSEN;
    return D3D12_MARK_GO;
}

/* Whether a run that just closed leaves the mark: it closed with an error
 * code of its own after Wine's d3d12.dll met DXVK's dxgi.dll under Direct3D
 * DXVK -- what the launcher's note says (horizon_exit_note) -- before it
 * showed a frame, and the switch is on. A game that only asks whether
 * Direct3D 12 is there and goes on with Direct3D 11 meets DXVK's dxgi.dll as
 * well: quit with 0, or crashed (an exception's code, 0xc0000000 and up)
 * after it drew -- out of memory twenty minutes in -- it is not marked, or
 * its every run would take VKD3D for a crash of its own.
 * RE2 closed with 1 and no frame. */
static inline int d3d12_mark_wanted( unsigned int exit_code, int wine_adapter_refused, int dxvk_only, int enabled,
                                     int framed )
{
    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;
}

/* The setting's value: on unless 0 or off. */
static inline int d3d12_mark_setting( const char *value )
{
    return !value || (strcmp( value, "0" ) && strcasecmp( value, "off" ));
}

/* The mark beside the game's settings file: <base>.wine-nx-d3d12.txt for
 * <base>.wine-nx.txt, beside the program or in program-settings/ for a game
 * on USB (launcher_program_settings_path). */
static inline int d3d12_mark_path( const char *settings_path, char *out, size_t size )
{
    size_t length = strlen( settings_path ), suffix = sizeof(D3D12_MARK_SETTINGS_SUFFIX) - 1;
    int n;

    if (size) out[0] = 0;
    if (length <= suffix || strcmp( settings_path + length - suffix, D3D12_MARK_SETTINGS_SUFFIX )) return 0;
    n = snprintf( out, size, "%.*s" D3D12_MARK_SUFFIX, (int)(length - suffix), settings_path );
    if (n <= 0 || (size_t)n >= size)
    {
        if (size) out[0] = 0;
        return 0;
    }
    return 1;
}

/* The mark's one line: why, for the next run's line and whoever looks. */
static inline int d3d12_mark_text( char *out, size_t size, const char *program, unsigned int exit_code )
{
    int n = snprintf( out, size, "%.60s closed with code %#x after Wine's d3d12.dll found DXVK's dxgi.dll: Direct3D "
                      "12 does not start under Direct3D DXVK", program && program[0] ? program : "the game",
                      exit_code );

    return n > 0 && (size_t)n < size;
}

/* The mark's first line, without its line end; empty if there is none. */
static inline int d3d12_mark_read( const char *path, char *out, size_t size )
{
    FILE *file = fopen( path, "r" );

    if (size) out[0] = 0;
    if (!file) return 0;
    if (size && fgets( out, (int)size, file )) out[strcspn( out, "\r\n" )] = 0;
    fclose( file );
    return 1;
}

/* The note the launcher shows when the mark was left: what happened, and
 * that the next start takes DXVK + VKD3D by itself. */
static inline int d3d12_mark_note( char *note, size_t size, const char *program )
{
    int n = snprintf( note, size, "%.60s needs Direct3D 12, which Direct3D DXVK does not give. From the next start "
                      "Autorun runs it with DXVK + VKD3D; choosing the Direct3D renderer in the game's settings "
                      "decides again.", program && program[0] ? program : "The game" );

    return n > 0 && (size_t)n < size;
}

#endif
