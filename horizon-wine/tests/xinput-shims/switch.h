#ifndef NX_XINPUT_TEST_SWITCH_H
#define NX_XINPUT_TEST_SWITCH_H

#include <stdint.h>

typedef uint64_t u64;
typedef struct PadState { unsigned int unused; } PadState;
typedef struct HidAnalogStickState { int x, y; } HidAnalogStickState;

enum
{
    HidNpadButton_A = 1ull << 0,
    HidNpadButton_B = 1ull << 1,
    HidNpadButton_X = 1ull << 2,
    HidNpadButton_Y = 1ull << 3,
    HidNpadButton_StickL = 1ull << 4,
    HidNpadButton_StickR = 1ull << 5,
    HidNpadButton_L = 1ull << 6,
    HidNpadButton_R = 1ull << 7,
    HidNpadButton_ZL = 1ull << 8,
    HidNpadButton_ZR = 1ull << 9,
    HidNpadButton_Plus = 1ull << 10,
    HidNpadButton_Minus = 1ull << 11,
    HidNpadButton_Left = 1ull << 12,
    HidNpadButton_Up = 1ull << 13,
    HidNpadButton_Right = 1ull << 14,
    HidNpadButton_Down = 1ull << 15,
    HidNpadStyleSet_NpadStandard = 1
};

typedef uint32_t u32;
typedef int32_t s32;
typedef uint32_t Result;
#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc) ((rc) != 0)
typedef enum { HidNpadIdType_No1 = 0, HidNpadIdType_Handheld = 0x20 } HidNpadIdType;
typedef enum
{
    HidNpadStyleTag_NpadFullKey = 1u << 0,
    HidNpadStyleTag_NpadHandheld = 1u << 1,
    HidNpadStyleTag_NpadJoyDual = 1u << 2,
    HidNpadStyleTag_NpadJoyLeft = 1u << 3,
    HidNpadStyleTag_NpadJoyRight = 1u << 4,
} HidNpadStyleTag;
typedef union HidVibrationDeviceHandle { u32 type_value; } HidVibrationDeviceHandle;
typedef struct HidVibrationValue { float amp_low, freq_low, amp_high, freq_high; } HidVibrationValue;

void padConfigureInput(int count, int style);
int padIsHandheld(const PadState *pad);
int padIsNpadActive(const PadState *pad, HidNpadIdType id);
u32 hidGetNpadStyleSet(HidNpadIdType id);
Result hidInitializeVibrationDevices(HidVibrationDeviceHandle *handles, s32 total_handles, HidNpadIdType id,
                                     HidNpadStyleTag style);
Result hidSendVibrationValues(const HidVibrationDeviceHandle *handles, const HidVibrationValue *values, s32 count);
void padInitializeDefault(PadState *pad);
void padUpdate(PadState *pad);
int padIsConnected(PadState *pad);
HidAnalogStickState padGetStickPos(PadState *pad, int index);
u64 padGetButtons(PadState *pad);
u64 armGetSystemTick(void);

#endif
