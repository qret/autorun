/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The Switch controller behind Wine's XInput DLLs: player 1's pad, handheld
 * or docked. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "xinput.h"
#include "wine/unixlib.h"
#include "../../dlls/xinput1_3/nx_pad.h"
#include "../../dlls/xinput1_3/nx_pad_ask.h"
#include "input_profile.h"
#include "xinput_vibration.h"

extern struct input_profile wine_nx_input_profile;
extern uint64_t wine_nx_input_swallowed;

_Static_assert( NX_PAD_A == HidNpadButton_A && NX_PAD_B == HidNpadButton_B && NX_PAD_X == HidNpadButton_X &&
                NX_PAD_Y == HidNpadButton_Y && NX_PAD_STICKL == HidNpadButton_StickL &&
                NX_PAD_STICKR == HidNpadButton_StickR && NX_PAD_L == HidNpadButton_L &&
                NX_PAD_R == HidNpadButton_R && NX_PAD_ZL == HidNpadButton_ZL && NX_PAD_ZR == HidNpadButton_ZR &&
                NX_PAD_PLUS == HidNpadButton_Plus && NX_PAD_MINUS == HidNpadButton_Minus &&
                NX_PAD_LEFT == HidNpadButton_Left && NX_PAD_UP == HidNpadButton_Up &&
                NX_PAD_RIGHT == HidNpadButton_Right && NX_PAD_DOWN == HidNpadButton_Down,
                "nx_pad.h button bits match libnx" );
_Static_assert( NX_VIB_ID_NO1 == HidNpadIdType_No1 && NX_VIB_ID_HANDHELD == HidNpadIdType_Handheld &&
                NX_VIB_FULLKEY == HidNpadStyleTag_NpadFullKey && NX_VIB_HANDHELD == HidNpadStyleTag_NpadHandheld &&
                NX_VIB_JOYDUAL == HidNpadStyleTag_NpadJoyDual && NX_VIB_JOYLEFT == HidNpadStyleTag_NpadJoyLeft &&
                NX_VIB_JOYRIGHT == HidNpadStyleTag_NpadJoyRight &&
                sizeof(struct nx_vib_value) == sizeof(HidVibrationValue),
                "xinput_vibration.h matches libnx" );

static pthread_mutex_t pad_mutex = PTHREAD_MUTEX_INITIALIZER;
/* The floating keyboard (osk.c). */
int wine_nx_osk_visible( void );

static PadState pad;
static int pad_ready;
static XINPUT_GAMEPAD last_gamepad;
static DWORD packet;

static void nx_xinput_read( struct nx_xinput_state_params *params )
{
    XINPUT_GAMEPAD gamepad;

    params->connected = 0;
    if (params->index || wine_nx_input_profile.mode == INPUT_KEYBOARD_MOUSE) return;
    pthread_mutex_lock( &pad_mutex );
    if (!pad_ready)
    {
        padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
        padInitializeDefault( &pad );
        pad_ready = 1;
    }
    padUpdate( &pad );
    if (padIsConnected( &pad ))
    {
        HidAnalogStickState left = padGetStickPos( &pad, 0 ), right = padGetStickPos( &pad, 1 );

        struct input_pad raw = { padGetButtons( &pad ), { left.x, left.y, right.x, right.y } }, mapped;
        const u64 keyboard = HidNpadButton_Minus | HidNpadButton_StickR;

        raw.buttons &= ~__atomic_load_n( &wine_nx_input_swallowed, __ATOMIC_RELAXED );
        if ((raw.buttons & keyboard) == keyboard) raw.buttons &= ~keyboard;
        input_map_pad( &wine_nx_input_profile, &raw, &mapped );
        nx_xinput_map( mapped.buttons, mapped.axis[0], mapped.axis[1], mapped.axis[2], mapped.axis[3], &gamepad );
        /* The floating keyboard has the controller while it is up (osk.c). */
        if (wine_nx_osk_visible())
            memset( &gamepad, 0, sizeof(gamepad) );
        if (memcmp( &gamepad, &last_gamepad, sizeof(gamepad) ))
        {
            last_gamepad = gamepad;
            packet++;
        }
        params->connected = 1;
        params->state.dwPacketNumber = packet;
        params->state.Gamepad = gamepad;
    }
    pthread_mutex_unlock( &pad_mutex );
}

/* The runtime's HID gamepad (hid_gamepad.c) shows the same pad to DirectInput
 * and Windows.Gaming.Input: player 1 as XInput hands it out, bindings and
 * floating keyboard applied, and whether the controls are a controller at all.
 * From carafe-nx/carafe runtime/patches/autorun/0130 (Deskri). */
int wine_nx_xinput_presented( void )
{
    return wine_nx_input_profile.mode != INPUT_KEYBOARD_MOUSE;
}

int wine_nx_xinput_player( XINPUT_GAMEPAD *gamepad )
{
    struct nx_xinput_state_params params = { .index = 0 };

    nx_xinput_read( &params );
    *gamepad = params.state.Gamepad;
    return params.connected;
}

extern void wine_nx_pad_note_read( unsigned int buttons ) __attribute__((weak));
extern void wine_nx_pad_note_ask( void ) __attribute__((weak));
extern void wine_nx_pad_note_set( void ) __attribute__((weak));

/* Once each: the game's first read of player 1, and the first press that
 * reaches it, so a game that does not answer the pad shows whether it reads
 * the pad at all. */
static void nx_xinput_note( const struct nx_xinput_state_params *params, int ask )
{
    extern void wine_nx_runtime_trace( const char *msg );
    static int read_noted, press_noted;
    char message[128];

    if (params->index) return;
    /* Counted for the line every 10 s (hid_gamepad.c): a question whether the
     * pad is there apart from a read of its state, which alone hands presses. */
    if (ask)
    {
        if (wine_nx_pad_note_ask) wine_nx_pad_note_ask();
    }
    else if (wine_nx_pad_note_read) wine_nx_pad_note_read( params->connected ? params->state.Gamepad.wButtons : 0 );
    if (!__atomic_exchange_n( &read_noted, 1, __ATOMIC_RELAXED ))
    {
        snprintf( message, sizeof(message), "[XINPUT] the game reads player 1: %s",
                  params->connected ? "the pad is there" :
                  wine_nx_input_profile.mode == INPUT_KEYBOARD_MOUSE ? "no pad (the controls are keyboard and mouse)"
                                                                    : "no pad" );
        wine_nx_runtime_trace( message );
    }
    if (!ask && params->connected && params->state.Gamepad.wButtons &&
        !__atomic_load_n( &press_noted, __ATOMIC_RELAXED ) && !__atomic_exchange_n( &press_noted, 1, __ATOMIC_RELAXED ))
    {
        snprintf( message, sizeof(message), "[XINPUT] the first press reaches the game: buttons %#x",
                  params->state.Gamepad.wButtons );
        wine_nx_runtime_trace( message );
    }
}

static NTSTATUS nx_xinput_get_state_unix( void *args )
{
    struct nx_xinput_state_params *params = args;

    int ask = !!(params->index & NX_XINPUT_ASK_ONLY);

    params->index &= ~NX_XINPUT_ASK_ONLY;
    nx_xinput_read( params );
    nx_xinput_note( params, ask );
    return STATUS_SUCCESS;
}

/* controller-vibration in settings.json (runtime.c): XInput's motors on the
 * controller's HD Rumble (xinput_vibration.h; from CorkDeck, LGPL-2.1). Off,
 * a set state only says whether the pad is there, as before. */
int wine_nx_xinput_vibration = 1;

/* Under pad_mutex: the actuators of the controls player 1 reads now, set up
 * again when they change (a Pro Controller taken up, the Joy-Cons put on). */
static struct nx_vib_device vib_plan[2];
static int vib_plan_count = -1;
static HidVibrationDeviceHandle vib_handles[4];
static int vib_count;
static struct nx_vib_value vib_last;
static int vib_sent, vib_moving;

static const char *nx_vib_style_name( unsigned int style )
{
    switch (style)
    {
    case NX_VIB_FULLKEY: return "Pro Controller";
    case NX_VIB_HANDHELD: return "Joy-Cons on the console";
    case NX_VIB_JOYDUAL: return "two Joy-Cons";
    case NX_VIB_JOYLEFT: return "left Joy-Con";
    default: return "right Joy-Con";
    }
}

static void nx_vib_prepare_locked( void )
{
    extern void wine_nx_runtime_trace( const char *msg );
    static int changes;
    struct nx_vib_device plan[2];
    char line[256];
    int count, i, len;

    memset( plan, 0, sizeof(plan) );
    count = nx_vib_plan( padIsHandheld( &pad ), padIsNpadActive( &pad, HidNpadIdType_No1 ),
                         hidGetNpadStyleSet( HidNpadIdType_No1 ), plan );
    if (count == vib_plan_count && !memcmp( plan, vib_plan, sizeof(plan) )) return;
    memcpy( vib_plan, plan, sizeof(plan) );
    vib_plan_count = count;
    vib_count = vib_sent = vib_moving = 0;
    len = snprintf( line, sizeof(line), "[XINPUT] vibration (controller-vibration):" );
    if (!count) snprintf( line + len, sizeof(line) - len, " no controller that vibrates" );
    for (i = 0; i < count; i++)
    {
        Result rc = hidInitializeVibrationDevices( vib_handles + vib_count, plan[i].handles,
                                                   (HidNpadIdType)plan[i].id, (HidNpadStyleTag)plan[i].style );

        if (R_SUCCEEDED( rc )) vib_count += plan[i].handles;
        if (len > 0 && (size_t)len < sizeof(line))
            len += snprintf( line + len, sizeof(line) - len, R_SUCCEEDED( rc ) ? "%s %s, %u motors" : "%s %s refused (rc=%#x)",
                             i ? ";" : "", nx_vib_style_name( plan[i].style ),
                             R_SUCCEEDED( rc ) ? (unsigned int)plan[i].handles : (unsigned int)rc );
    }
    /* Said as it changes, a few times: a controller taken up and put down
     * again and again would fill the log. */
    if (++changes <= 8) wine_nx_runtime_trace( line );
}

/* Under pad_mutex: the value to every actuator, unless it is what they have. */
static void nx_vib_send_locked( WORD left, WORD right )
{
    extern void wine_nx_runtime_trace( const char *msg );
    static int said;
    HidVibrationValue values[4];
    struct nx_vib_value value;
    int i;

    if (!vib_count) return;
    nx_vib_value_of( left, right, &value );
    if (vib_sent && !memcmp( &value, &vib_last, sizeof(value) )) return;
    for (i = 0; i < vib_count; i++) memcpy( &values[i], &value, sizeof(values[i]) );
    if (R_FAILED( hidSendVibrationValues( vib_handles, values, vib_count ) )) return;
    vib_last = value;
    vib_sent = 1;
    vib_moving = left || right;
    if (vib_moving && !__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED ))
    {
        char line[128];

        snprintf( line, sizeof(line), "[XINPUT] the game's first rumble: motors %u and %u, to %d actuators",
                  left, right, vib_count );
        wine_nx_runtime_trace( line );
    }
}

/* runtime.c, as the program ends: a motor left running stops. */
void wine_nx_xinput_vibration_stop( void )
{
    pthread_mutex_lock( &pad_mutex );
    if (vib_moving) nx_vib_send_locked( 0, 0 );
    pthread_mutex_unlock( &pad_mutex );
}

static NTSTATUS nx_xinput_set_state_unix( void *args )
{
    struct nx_xinput_vibration_params *params = args;
    struct nx_xinput_state_params state = { .index = params->index };

    nx_xinput_read( &state );
    params->connected = state.connected;
    /* Counted for the line every 10 s (hid_gamepad.c): SDL sets the state
     * once as it opens the pad. */
    if (!params->index && wine_nx_pad_note_set) wine_nx_pad_note_set();
    if (state.connected && wine_nx_xinput_vibration)
    {
        pthread_mutex_lock( &pad_mutex );
        nx_vib_prepare_locked();
        nx_vib_send_locked( params->vibration.wLeftMotorSpeed, params->vibration.wRightMotorSpeed );
        pthread_mutex_unlock( &pad_mutex );
    }
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_xinput_wow64_unix_funcs[] =
{
    nx_xinput_get_state_unix,
    nx_xinput_set_state_unix,
};
C_ASSERT( ARRAY_SIZE(wine_nx_xinput_wow64_unix_funcs) == nx_xinput_funcs_count );
const unsigned int wine_nx_xinput_wow64_unix_count = ARRAY_SIZE(wine_nx_xinput_wow64_unix_funcs);

const unixlib_entry_t wine_nx_xinput_unix_funcs[] =
{
    nx_xinput_get_state_unix,
    nx_xinput_set_state_unix,
};
C_ASSERT( ARRAY_SIZE(wine_nx_xinput_unix_funcs) == nx_xinput_funcs_count );
const unsigned int wine_nx_xinput_unix_count = ARRAY_SIZE(wine_nx_xinput_unix_funcs);
