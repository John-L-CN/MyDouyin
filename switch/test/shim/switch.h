// shim/switch.h - just enough of libnx to type-check the console branches on a
// development machine (`make check-switch` in switch/). It declares what
// switch/src uses; it does not implement anything and is never linked into the
// NRO, which uses the real headers from devkitA64.
#ifndef MYSWITCH_SHIM_SWITCH_H
#define MYSWITCH_SHIM_SWITCH_H

#include <stdbool.h>
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef int Result;

typedef struct {
    u64 buttons;
} PadState;

typedef enum {
    HidNpadButton_A = 1u << 0,
    HidNpadButton_B = 1u << 1,
    HidNpadButton_X = 1u << 2,
    HidNpadButton_Y = 1u << 3,
    HidNpadButton_Up = 1u << 4,
    HidNpadButton_Down = 1u << 5,
    HidNpadButton_Left = 1u << 6,
    HidNpadButton_Right = 1u << 7,
    HidNpadButton_L = 1u << 8,
    HidNpadButton_R = 1u << 9,
    HidNpadButton_ZL = 1u << 10,
    HidNpadButton_ZR = 1u << 11,
    HidNpadButton_Plus = 1u << 12,
    HidNpadButton_Minus = 1u << 13,
    HidNpadButton_Home = 1u << 14,
    HidNpadButton_Capture = 1u << 15,
} HidNpadButton;

typedef u32 HidNpadStyleSet;
#define HidNpadStyleSet_NpadStandard 1u

typedef struct {
    int32_t x;
    int32_t y;
} HidAnalogStickState;

void padConfigureInput(u32 max_players, HidNpadStyleSet style_set);
void padInitializeDefault(PadState *pad);
void padUpdate(PadState *pad);
u64 padGetButtons(const PadState *pad);
HidAnalogStickState padGetStickPos(PadState *pad, unsigned int stick);

typedef struct {
    int reserved;
} SwkbdConfig;

Result swkbdCreate(SwkbdConfig *kbd, int size);
void swkbdConfigMakePresetDefault(SwkbdConfig *kbd);
void swkbdConfigSetHeaderText(SwkbdConfig *kbd, const char *text);
void swkbdConfigSetInitialText(SwkbdConfig *kbd, const char *text);
Result swkbdShow(SwkbdConfig *kbd, char *out_string, size_t out_string_size);
void swkbdClose(SwkbdConfig *kbd);

#define R_FAILED(res) ((res) != 0)
#define R_SUCCEEDED(res) ((res) == 0)

bool appletMainLoop(void);
typedef int AppletType;
AppletType appletGetAppletType(void);
typedef u32 Mutex;
void mutexLock(Mutex *m);
void mutexUnlock(Mutex *m);
Result romfsInit(void);
void romfsExit(void);

Result socketInitializeDefault(void);
void socketExit(void);
typedef int NifmServiceType;
#define NifmServiceType_User 1
Result nifmInitialize(NifmServiceType type);
void nifmExit(void);
void appletInitializeGamePlayRecording(void);

u64 armGetSystemTick(void);
static inline u64 armTicksToNs(u64 ticks) { return ticks * 1000000ull / 19200ull; }
void svcSleepThread(s64 ns);

#endif
