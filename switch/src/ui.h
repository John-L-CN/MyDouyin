// ui.h - Nintendo Switch Horizon OS + Apple tvOS/Liquid Glass theme & UI components.
#ifndef MYSWITCH_UI_H
#define MYSWITCH_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "coreapi.h"
#include "render.h"

typedef struct {
    bool light;
    uint32_t bg_top;
    uint32_t bg_bot;
    uint32_t sidebar_bg;
    uint32_t surface;
    uint32_t surface_hi;
    uint32_t surface_glass;
    uint32_t pill_bg;
    uint32_t border_glass;
    uint32_t border_subtle;
    uint32_t text_primary;
    uint32_t text_secondary;
    uint32_t text_muted;
    uint32_t shadow;
    uint32_t switch_blue;
    uint32_t switch_coral;
    uint32_t apple_green;
    uint32_t apple_amber;
    uint32_t scrim_dark;
} ms_theme;

const ms_theme *ui_theme(bool light);

// Draws the ambient Switch + Apple gradient canvas with subtle mode-accent glow.
void ui_draw_backdrop(const ms_theme *th, uint32_t accent);

// Draws a rounded elevated card surface with optional shadow and Switch focus ring.
void ui_draw_panel(const ms_theme *th, float x, float y, float w, float h, float r,
                   bool focused, uint32_t accent, float pulse);

// Draws a rounded pill tab/chip (active uses solid accent fill, idle uses glass pill).
void ui_draw_pill(const ms_theme *th, float x, float y, float w, float h, const char *label,
                  float font_px, bool active, bool focused, uint32_t accent);

// Draws a Switch Joy-Con / Pro Controller button hint: e.g. key="A", label="打开".
// Returns the total width drawn so hints can be laid out sequentially.
float ui_draw_hint(const ms_theme *th, float x, float y, const char *key, const char *label,
                   uint32_t key_accent);

// Draws the top-right Switch Horizon OS status cluster (mode/site pill, volume, clock).
void ui_draw_status_bar(const ms_theme *th, bool native_mode, const char *site_name,
                        int volume, bool connected);

// Vector-style procedural icons (all drawn via SDF circles/rrects/lines).
void ui_icon_mode(float cx, float cy, float size, const char *mode_id, uint32_t color);
void ui_icon_search(float cx, float cy, float size, uint32_t color);
void ui_icon_gear(float cx, float cy, float size, uint32_t color);
void ui_icon_play(float cx, float cy, float size, uint32_t color);
void ui_icon_pause(float cx, float cy, float size, uint32_t color);
void ui_icon_film(float cx, float cy, float size, uint32_t color);

// Smooth exponential interpolation helper (dt-independent feel at ~60fps).
static inline float ui_lerp(float cur, float target, float speed) {
    float d = target - cur;
    if (d > -0.25f && d < 0.25f) return target;
    return cur + d * speed;
}

#endif
