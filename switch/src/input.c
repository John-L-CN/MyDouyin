// input.c - buttons and stick, from libnx on the Switch and from SDL elsewhere.
#include "input.h"

#include <math.h>
#include <string.h>

#if defined(__SWITCH__)
#include <switch.h>
#else
#include <SDL2/SDL.h>
#endif

#define REPEAT_DELAY_MS 380
#define REPEAT_RATE_MS 90
#define STICK_DEADZONE 0.35f
#define STICK_REPEAT_MS 130

static bool g_prev[MSB_COUNT];
static uint64_t g_held_since[MSB_COUNT];
static uint64_t g_last_repeat[MSB_COUNT];

#if defined(__SWITCH__)
static PadState g_pad;
#else
static SDL_GameController *g_pad;
#endif

void input_init(void) {
#if defined(__SWITCH__)
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    padUpdate(&g_pad);
#else
    SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) {
            g_pad = SDL_GameControllerOpen(i);
            if (g_pad) break;
        }
    }
#endif
}

void input_shutdown(void) {
#if !defined(__SWITCH__)
    if (g_pad) SDL_GameControllerClose(g_pad);
    g_pad = NULL;
#endif
}

#if defined(__SWITCH__)
static void read_raw(bool raw[MSB_COUNT], float *lx, float *ly) {
    padUpdate(&g_pad);
    u64 b = padGetButtons(&g_pad);
    memset(raw, 0, sizeof(bool) * MSB_COUNT);
    raw[MSB_UP] = (b & HidNpadButton_Up) != 0;
    raw[MSB_DOWN] = (b & HidNpadButton_Down) != 0;
    raw[MSB_LEFT] = (b & HidNpadButton_Left) != 0;
    raw[MSB_RIGHT] = (b & HidNpadButton_Right) != 0;
    raw[MSB_OK] = (b & HidNpadButton_A) != 0;
    raw[MSB_BACK] = (b & HidNpadButton_B) != 0;
    raw[MSB_X] = (b & HidNpadButton_X) != 0;
    raw[MSB_Y] = (b & HidNpadButton_Y) != 0;
    raw[MSB_LB] = (b & HidNpadButton_L) != 0;
    raw[MSB_RB] = (b & HidNpadButton_R) != 0;
    raw[MSB_LT] = (b & HidNpadButton_ZL) != 0;
    raw[MSB_RT] = (b & HidNpadButton_ZR) != 0;
    raw[MSB_PLUS] = (b & HidNpadButton_Plus) != 0;
    raw[MSB_MINUS] = (b & HidNpadButton_Minus) != 0;
    // The HOME button is the system's, not the pad's: libnx reports it by
    // leaving appletMainLoop(), which main() checks instead.
    raw[MSB_QUIT] = false;
    HidAnalogStickState l = padGetStickPos(&g_pad, 0);
    *lx = (float)l.x / 32767.0f;
    *ly = (float)l.y / 32767.0f;
}
#else
static void read_raw(bool raw[MSB_COUNT], float *lx, float *ly) {
    memset(raw, 0, sizeof(bool) * MSB_COUNT);
    *lx = *ly = 0.0f;
    SDL_PumpEvents();
    const Uint8 *k = SDL_GetKeyboardState(NULL);
    raw[MSB_UP] = k[SDL_SCANCODE_UP] || k[SDL_SCANCODE_W];
    raw[MSB_DOWN] = k[SDL_SCANCODE_DOWN] || k[SDL_SCANCODE_S];
    raw[MSB_LEFT] = k[SDL_SCANCODE_LEFT] || k[SDL_SCANCODE_A];
    raw[MSB_RIGHT] = k[SDL_SCANCODE_RIGHT] || k[SDL_SCANCODE_D];
    raw[MSB_OK] = k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_SPACE] || k[SDL_SCANCODE_KP_ENTER];
    raw[MSB_BACK] = k[SDL_SCANCODE_ESCAPE] || k[SDL_SCANCODE_BACKSPACE];
    raw[MSB_X] = k[SDL_SCANCODE_Z];
    raw[MSB_Y] = k[SDL_SCANCODE_C];
    raw[MSB_LB] = k[SDL_SCANCODE_LEFTBRACKET];
    raw[MSB_RB] = k[SDL_SCANCODE_RIGHTBRACKET];
    raw[MSB_LT] = k[SDL_SCANCODE_COMMA];
    raw[MSB_RT] = k[SDL_SCANCODE_PERIOD];
    raw[MSB_PLUS] = k[SDL_SCANCODE_P] || k[SDL_SCANCODE_TAB];
    raw[MSB_MINUS] = k[SDL_SCANCODE_M];
    raw[MSB_QUIT] = k[SDL_SCANCODE_Q] && (SDL_GetModState() & KMOD_CTRL);

    if (!g_pad) {
        for (int i = 0; i < SDL_NumJoysticks(); i++) {
            if (SDL_IsGameController(i)) { g_pad = SDL_GameControllerOpen(i); break; }
        }
    }
    if (g_pad) {
        raw[MSB_UP] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP) != 0;
        raw[MSB_DOWN] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0;
        raw[MSB_LEFT] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0;
        raw[MSB_RIGHT] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0;
        raw[MSB_OK] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A) != 0;
        raw[MSB_BACK] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B) != 0;
        raw[MSB_X] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X) != 0;
        raw[MSB_Y] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y) != 0;
        raw[MSB_LB] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
        raw[MSB_RB] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;
        raw[MSB_PLUS] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START) != 0;
        raw[MSB_MINUS] |= SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK) != 0;
        Uint8 lt = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 8;
        Uint8 rt = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 8;
        raw[MSB_LT] |= lt > 64;
        raw[MSB_RT] |= rt > 64;
        Sint16 ax = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX);
        Sint16 ay = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY);
        if (abs(ax) > 8000) *lx = (float)ax / 32767.0f;
        if (abs(ay) > 8000) *ly = -(float)ay / 32767.0f;
    }
}
#endif

void input_poll(ms_input *in, uint64_t now_ms) {
    bool raw[MSB_COUNT];
    float lx = 0, ly = 0;
    read_raw(raw, &lx, &ly);

    // The stick doubles as the d-pad: past the dead zone it presses the
    // direction, and holding it repeats like the buttons do.
    bool active[MSB_COUNT];
    memcpy(active, raw, sizeof active);
    active[MSB_UP] |= ly > STICK_DEADZONE;
    active[MSB_DOWN] |= ly < -STICK_DEADZONE;
    active[MSB_LEFT] |= lx < -STICK_DEADZONE;
    active[MSB_RIGHT] |= lx > STICK_DEADZONE;

    memset(in->down, 0, sizeof in->down);
    memset(in->pressed, 0, sizeof in->pressed);
    memset(in->repeat, 0, sizeof in->repeat);
    for (int b = 0; b < MSB_COUNT; b++) {
        bool now = active[b];
        in->down[b] = now;
        in->pressed[b] = now && !g_prev[b];
        if (now && !g_prev[b]) {
            g_held_since[b] = now_ms;
            g_last_repeat[b] = now_ms;
            in->repeat[b] = true;
        } else if (now) {
            bool nav = b == MSB_UP || b == MSB_DOWN || b == MSB_LEFT || b == MSB_RIGHT;
            uint64_t delay = nav ? REPEAT_DELAY_MS : 1000;
            uint64_t rate = nav ? REPEAT_RATE_MS : 1000;
            if (now_ms - g_held_since[b] >= delay && now_ms - g_last_repeat[b] >= rate) {
                in->repeat[b] = true;
                g_last_repeat[b] = now_ms;
            }
        }
        g_prev[b] = now;
    }
    in->lx = lx;
    in->ly = ly;
    in->stick = fabsf(lx) > STICK_DEADZONE || fabsf(ly) > STICK_DEADZONE;
}
