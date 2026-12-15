#ifndef AUTORUN_CARAFE_DXVK_H
#define AUTORUN_CARAFE_DXVK_H

/* DXVK 3.1.1 with Carafe's patches, a version of its own beside our
 * 3.1.1-autorun (tools/build-dxvk.sh; patches/dxvk-3.1.1-carafe, then
 * patches/dxvk-3.1.1). Carafe's 23 patches of the same release put a
 * Direct3D 9 game's calls on a thread of their own ("dxvk-frontend"), the
 * effects it applies on another ("d3dx-effects"), build pipelines in the
 * background, try a thread DXVK cannot create again rather than end the game
 * at the console's 96 threads, and refuse ProcessVertices without an output
 * format (on in their dxvk.conf defaults, each with a line to
 * turn it off). Their estimate for Direct3D 9 scenes heavy with calls is
 * 30-60 %, a guess until measured on the console; Direct3D
 * 11 games gain the background pipelines at most.
 *
 * A game's profile (games/profiles.h: DmC) names it; carafe-dxvk=1 in any
 * game's settings takes it too, carafe-dxvk=0 or no-carafe-dxvk.txt in the
 * game's folder leaves it out, and game-fix=0 leaves out a profile's as it
 * does every profile's DXVK. The player can also choose it as the game's DXVK
 * version: it is listed with our builds. Each choice is said in a [PROFILE]
 * or [DXVK] line, and a run on it says what it changes in a [DXVK] line.
 *
 * Nothing here knows the console: tests/carafe_dxvk.c runs it on the host. */

#include <string.h>
#include <strings.h>

#define CARAFE_DXVK_VERSION  "3.1.1-carafe-autorun"
#define CARAFE_DXVK_SUFFIX   "-carafe-autorun"
#define CARAFE_DXVK_SETTING  "carafe-dxvk"
#define CARAFE_DXVK_OFF_FILE "no-carafe-dxvk.txt"

/* The setting's value: 1 or on takes it for any game, 0 or off leaves it
 * out, anything else (and no setting) leaves it to the game's profile. */
enum carafe_dxvk_setting
{
    CARAFE_DXVK_SETTING_PROFILE = -1,
    CARAFE_DXVK_SETTING_OFF = 0,
    CARAFE_DXVK_SETTING_ON = 1,
};

static inline int carafe_dxvk_setting( const char *value )
{
    if (!value) return CARAFE_DXVK_SETTING_PROFILE;
    if (!strcmp( value, "0" ) || !strcasecmp( value, "off" )) return CARAFE_DXVK_SETTING_OFF;
    if (!strcmp( value, "1" ) || !strcasecmp( value, "on" )) return CARAFE_DXVK_SETTING_ON;
    return CARAFE_DXVK_SETTING_PROFILE;
}

enum carafe_dxvk_step
{
    CARAFE_DXVK_NONE,         /* neither the profile nor the setting asks for it */
    CARAFE_DXVK_OFF,          /* the profile asks; carafe-dxvk=0 or no-carafe-dxvk.txt */
    CARAFE_DXVK_GAME_FIX,     /* the profile asks; game-fix=0 */
    CARAFE_DXVK_VKD3D,        /* DXVK + VKD3D: the game draws through Direct3D 12 */
    CARAFE_DXVK_NOT_ON_CARD,  /* not there for the program's machine */
    CARAFE_DXVK_PROFILE,      /* taken: the profile's */
    CARAFE_DXVK_ASKED,        /* taken: carafe-dxvk=1 */
};

/* What a run does: the switch first -- the file in the game's folder wins
 * over a 1 --, then whether anything asks, then the renderer, game-fix=0
 * (a profile's only: carafe-dxvk=1 is the player's own choice), the card. */
static inline int carafe_dxvk_step( int profile_asks, int setting, int off_file, int game_fix, int vkd3d,
                                    int installed )
{
    int asked = setting == CARAFE_DXVK_SETTING_ON;

    if (off_file || setting == CARAFE_DXVK_SETTING_OFF) return profile_asks || asked ? CARAFE_DXVK_OFF : CARAFE_DXVK_NONE;
    if (!profile_asks && !asked) return CARAFE_DXVK_NONE;
    if (vkd3d) return CARAFE_DXVK_VKD3D;
    if (!asked && !game_fix) return CARAFE_DXVK_GAME_FIX;
    if (!installed) return CARAFE_DXVK_NOT_ON_CARD;
    return asked ? CARAFE_DXVK_ASKED : CARAFE_DXVK_PROFILE;
}

/* Whether a DXVK version is this build (whoever chose it). */
static inline int carafe_dxvk_build( const char *version )
{
    size_t length = version ? strlen( version ) : 0, suffix = sizeof(CARAFE_DXVK_SUFFIX) - 1;

    return length > suffix && !strcmp( version + length - suffix, CARAFE_DXVK_SUFFIX );
}

/* What a run on it changes, for its [DXVK] line: the defaults of Carafe's
 * patches (0004, 0015, 0022) and the dxvk.conf lines that turn each off. */
#define CARAFE_DXVK_SAYS "Carafe's patches: Direct3D 9 calls on the dxvk-frontend thread and a game's effects on " \
    "d3dx-effects (d3d9.frontEndThread, d3d9.effectThread, d3d9.effectPassMerge, d3d9.managedBufferCopies), " \
    "unchanged states dropped before the device lock (d3d9.unchangedStateFastPath), pipelines built in the " \
    "background on every compiler thread (dxvk.shaderCompilationMethod = async, dxvk.allCompilerWorkers); " \
    "= False (or none) in a dxvk.conf beside the game turns one off"

#endif
