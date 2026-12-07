// input.h - the one input model, fed by the Switch pad or a host gamepad.
#ifndef MYSWITCH_INPUT_H
#define MYSWITCH_INPUT_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MSB_UP, MSB_DOWN, MSB_LEFT, MSB_RIGHT,
    MSB_OK, MSB_BACK, MSB_X, MSB_Y,
    MSB_LB, MSB_RB, MSB_LT, MSB_RT,
    MSB_PLUS, MSB_MINUS, MSB_QUIT,
    MSB_COUNT
} ms_button;

typedef struct {
    bool down[MSB_COUNT];     // held this frame
    bool pressed[MSB_COUNT];  // went down this frame
    bool repeat[MSB_COUNT];   // pressed, or an auto-repeat tick (menus use this)
    float lx, ly;             // left stick, -1..1, y up
    bool stick;               // the stick left its dead zone this frame
} ms_input;

void input_init(void);
void input_shutdown(void);
// input_poll reads the pad and fills in; call once a frame.
void input_poll(ms_input *in, uint64_t now_ms);

#endif
