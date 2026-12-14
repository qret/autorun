/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * XInput's two motors on the Switch's HD Rumble (xinput_unix.c), the part that
 * needs no console: which vibration devices player 1's controls have, and the
 * value each is sent. From CorkDeck (plv890/CorkDeck, LGPL-2.1), xinput_unix.c,
 * with both sides of a Pro Controller: libnx's _hidGetVibrationDeviceHandles
 * gives FullKey, Handheld and JoyDual two handles (device 0 left, 1 right) and
 * a single Joy-Con one, where CorkDeck asked a Pro Controller for one only.
 *
 * The values mirror libnx's (static asserts in xinput_unix.c), so the host
 * test needs no switch.h. */
#ifndef XINPUT_VIBRATION_H
#define XINPUT_VIBRATION_H

#define NX_VIB_ID_NO1        0x00u /* HidNpadIdType_No1 */
#define NX_VIB_ID_HANDHELD   0x20u /* HidNpadIdType_Handheld */
#define NX_VIB_FULLKEY       0x01u /* HidNpadStyleTag_NpadFullKey: Pro Controller */
#define NX_VIB_HANDHELD      0x02u /* HidNpadStyleTag_NpadHandheld */
#define NX_VIB_JOYDUAL       0x04u /* HidNpadStyleTag_NpadJoyDual */
#define NX_VIB_JOYLEFT       0x08u /* HidNpadStyleTag_NpadJoyLeft */
#define NX_VIB_JOYRIGHT      0x10u /* HidNpadStyleTag_NpadJoyRight */
/* HD Rumble's resonant frequencies, as libnx's examples and CorkDeck send. */
#define NX_VIB_FREQ_LOW      160.0f
#define NX_VIB_FREQ_HIGH     320.0f

struct nx_vib_device
{
    unsigned int id;      /* HidNpadIdType */
    unsigned int style;   /* one HidNpadStyleTag */
    int handles;          /* 1 or 2 */
};

struct nx_vib_value
{
    float amp_low, freq_low, amp_high, freq_high;   /* HidVibrationValue */
};

/* The one style of a controller's style set that vibrates, with its handles;
 * 0 when it has none of them. */
static inline int nx_vib_style_of( unsigned int style_set, struct nx_vib_device *device )
{
    static const struct { unsigned int style; int handles; } order[] =
    {
        { NX_VIB_FULLKEY, 2 }, { NX_VIB_JOYDUAL, 2 }, { NX_VIB_JOYLEFT, 1 }, { NX_VIB_JOYRIGHT, 1 },
    };
    unsigned int i;

    for (i = 0; i < sizeof(order) / sizeof(order[0]); i++)
        if (style_set & order[i].style)
        {
            device->style = order[i].style;
            device->handles = order[i].handles;
            return 1;
        }
    return 0;
}

/* Every controller player 1 reads from vibrates: the Joy-Cons on the console
 * and the controller that is player 1, as the pad reads both
 * (padInitializeDefault). Returns how many of out[2] are filled. */
static inline int nx_vib_plan( int handheld_active, int no1_active, unsigned int no1_style_set,
                               struct nx_vib_device out[2] )
{
    int count = 0;

    if (handheld_active)
    {
        out[count].id = NX_VIB_ID_HANDHELD;
        out[count].style = NX_VIB_HANDHELD;
        out[count].handles = 2;
        count++;
    }
    if (no1_active && nx_vib_style_of( no1_style_set, &out[count] ))
    {
        out[count].id = NX_VIB_ID_NO1;
        count++;
    }
    return count;
}

/* XInput's left motor is the heavy, low-frequency one, the right the light,
 * high-frequency one: the low band and the high band of every actuator, the
 * same on both sides, as CorkDeck sends them. */
static inline void nx_vib_value_of( unsigned short left, unsigned short right, struct nx_vib_value *value )
{
    value->amp_low = left / 65535.0f;
    value->freq_low = NX_VIB_FREQ_LOW;
    value->amp_high = right / 65535.0f;
    value->freq_high = NX_VIB_FREQ_HIGH;
}

#endif /* XINPUT_VIBRATION_H */
