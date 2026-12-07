// ui.c - Nintendo Switch Horizon OS + Apple tvOS/Liquid Glass theme & UI components.
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "util.h"

static const ms_theme THEME_DARK = {
    .light = false,
    .bg_top = MS_RGBA(0x0B, 0x0E, 0x15, 255),
    .bg_bot = MS_RGBA(0x13, 0x18, 0x24, 255),
    .sidebar_bg = MS_RGBA(0x15, 0x1A, 0x26, 238),
    .surface = MS_RGBA(0x1B, 0x20, 0x2E, 245),
    .surface_hi = MS_RGBA(0x25, 0x2C, 0x3F, 255),
    .surface_glass = MS_RGBA(0x18, 0x1C, 0x28, 214),
    .pill_bg = MS_RGBA(0x24, 0x2A, 0x3B, 230),
    .border_glass = MS_RGBA(0xFF, 0xFF, 0xFF, 28),
    .border_subtle = MS_RGBA(0xFF, 0xFF, 0xFF, 16),
    .text_primary = MS_RGBA(0xF5, 0xF7, 0xFA, 255),
    .text_secondary = MS_RGBA(0x9C, 0xA5, 0xB8, 255),
    .text_muted = MS_RGBA(0x64, 0x6E, 0x82, 255),
    .shadow = MS_RGBA(0x00, 0x00, 0x00, 120),
    .switch_blue = MS_RGBA(0x00, 0xB4, 0xF0, 255),
    .switch_coral = MS_RGBA(0xFF, 0x45, 0x3A, 255),
    .apple_green = MS_RGBA(0x30, 0xD1, 0x58, 255),
    .apple_amber = MS_RGBA(0xFF, 0xD6, 0x0A, 255),
    .scrim_dark = MS_RGBA(0x06, 0x08, 0x0D, 215),
};

static const ms_theme THEME_LIGHT = {
    .light = true,
    .bg_top = MS_RGBA(0xF2, 0xF4, 0xF8, 255),
    .bg_bot = MS_RGBA(0xE5, 0xEA, 0xF3, 255),
    .sidebar_bg = MS_RGBA(0xFF, 0xFF, 0xFF, 242),
    .surface = MS_RGBA(0xFF, 0xFF, 0xFF, 252),
    .surface_hi = MS_RGBA(0xF6, 0xF8, 0xFC, 255),
    .surface_glass = MS_RGBA(0xFF, 0xFF, 0xFF, 224),
    .pill_bg = MS_RGBA(0xE6, 0xEA, 0xF2, 245),
    .border_glass = MS_RGBA(0x00, 0x00, 0x00, 22),
    .border_subtle = MS_RGBA(0x00, 0x00, 0x00, 12),
    .text_primary = MS_RGBA(0x1C, 0x1C, 0x1E, 255),
    .text_secondary = MS_RGBA(0x5E, 0x64, 0x72, 255),
    .text_muted = MS_RGBA(0x8A, 0x91, 0xA0, 255),
    .shadow = MS_RGBA(0x12, 0x18, 0x26, 36),
    .switch_blue = MS_RGBA(0x00, 0x7A, 0xFF, 255),
    .switch_coral = MS_RGBA(0xFF, 0x3B, 0x30, 255),
    .apple_green = MS_RGBA(0x28, 0xCD, 0x41, 255),
    .apple_amber = MS_RGBA(0xFF, 0x9F, 0x0A, 255),
    .scrim_dark = MS_RGBA(0x08, 0x0B, 0x12, 210),
};

const ms_theme *ui_theme(bool light) {
    return light ? &THEME_LIGHT : &THEME_DARK;
}

void ui_draw_backdrop(const ms_theme *th, uint32_t accent) {
    int w = render_width(), h = render_height();
    render_grad_v(0, 0, (float)w, (float)h, th->bg_top, th->bg_bot);
    // Subtle Apple ambient color wash fading smoothly to zero so there is never a hard edge.
    uint8_t wash_a = th->light ? 16 : 24;
    render_grad_v(0, 0, (float)w, (float)h * 0.65f, ms_rgba_alpha(accent, wash_a),
                  ms_rgba_alpha(accent, 0));
}

void ui_draw_panel(const ms_theme *th, float x, float y, float w, float h, float r,
                   bool focused, uint32_t accent, float pulse) {
    if (focused) {
        render_shadow(x, y, w, h, r, 14.0f, th->shadow);
        render_rrect(x, y, w, h, r, th->surface_hi);
        // Switch Horizon OS animated breathing glow ring + crisp Apple inner rim.
        uint8_t glow_a = (uint8_t)(195.0f + 60.0f * pulse);
        render_rrect_border(x - 3.0f, y - 3.0f, w + 6.0f, h + 6.0f, r + 3.0f, 3.0f,
                            ms_rgba_alpha(accent, glow_a));
        render_rrect_border(x, y, w, h, r, 1.5f,
                            th->light ? MS_RGBA(0xFF, 0xFF, 0xFF, 200) : MS_RGBA(0xFF, 0xFF, 0xFF, 95));
    } else {
        render_shadow(x, y, w, h, r, 6.0f, ms_rgba_scale_alpha(th->shadow, 0.5f));
        render_rrect(x, y, w, h, r, th->surface);
        render_rrect_border(x, y, w, h, r, 1.0f, th->border_glass);
    }
}

void ui_draw_pill(const ms_theme *th, float x, float y, float w, float h, const char *label,
                  float font_px, bool active, bool focused, uint32_t accent) {
    float r = h * 0.5f;
    if (active) {
        render_rrect(x, y, w, h, r, accent);
        if (focused) {
            render_rrect_border(x - 2.5f, y - 2.5f, w + 5.0f, h + 5.0f, r + 2.5f, 2.5f,
                                MS_RGBA(0xFF, 0xFF, 0xFF, 220));
        }
        render_text_center(x + w * 0.5f, y + (h - font_px * 1.15f) * 0.5f, font_px, label,
                           MS_RGBA(0xFF, 0xFF, 0xFF, 255));
    } else {
        render_rrect(x, y, w, h, r, focused ? th->surface_hi : th->pill_bg);
        if (focused) {
            render_rrect_border(x - 2.0f, y - 2.0f, w + 4.0f, h + 4.0f, r + 2.0f, 2.5f, accent);
        } else {
            render_rrect_border(x, y, w, h, r, 1.0f, th->border_subtle);
        }
        render_text_center(x + w * 0.5f, y + (h - font_px * 1.15f) * 0.5f, font_px, label,
                           focused ? th->text_primary : th->text_secondary);
    }
}

float ui_draw_hint(const ms_theme *th, float x, float y, const char *key, const char *label,
                   uint32_t key_accent) {
    bool is_round = strlen(key) == 1 && (key[0] == 'A' || key[0] == 'B' || key[0] == 'X' ||
                                         key[0] == 'Y' || key[0] == '+' || key[0] == '-');
    float kw = is_round ? 24.0f : (render_text_width(14, key) + 16.0f);
    if (kw < 24.0f) kw = 24.0f;
    float kh = 24.0f;
    float cy = y + 2.0f;

    if (is_round) {
        uint32_t fill = key_accent ? key_accent : (th->light ? MS_RGBA(0x2C, 0x30, 0x3A, 255)
                                                             : MS_RGBA(0xEC, 0xEF, 0xF5, 255));
        uint32_t fg = key_accent ? MS_RGBA(0xFF, 0xFF, 0xFF, 255)
                                 : (th->light ? MS_RGBA(0xFF, 0xFF, 0xFF, 255)
                                              : MS_RGBA(0x14, 0x17, 0x20, 255));
        render_circle(x + kw * 0.5f, cy + kh * 0.5f, kw * 0.5f, fill);
        render_text_center(x + kw * 0.5f, cy + 3.0f, 15, key, fg);
    } else {
        uint32_t fill = th->light ? MS_RGBA(0xD8, 0xDD, 0xE8, 255) : MS_RGBA(0x2B, 0x32, 0x45, 255);
        render_rrect(x, cy, kw, kh, 7.0f, fill);
        render_rrect_border(x, cy, kw, kh, 7.0f, 1.0f, th->border_glass);
        render_text_center(x + kw * 0.5f, cy + 4.0f, 14, key, th->text_primary);
    }
    float lx = x + kw + 8.0f;
    render_text(lx, cy + 3.0f, 16, label, th->text_secondary);
    float lw = render_text_width(16, label);
    return kw + 8.0f + lw + 22.0f;
}

void ui_draw_status_bar(const ms_theme *th, bool native_mode, const char *site_name,
                        int volume, bool connected) {
    char clock_buf[16];
    ms_clock_hm(clock_buf, sizeof clock_buf);

    float right = (float)render_width() - 24.0f;
    float y = 16.0f;

    // Clock (Switch Horizon OS signature).
    float cw = render_text_width(18, clock_buf);
    render_text(right - cw, y + 6.0f, 18, clock_buf, th->text_primary);
    right -= cw + 14.0f;

    // Volume pill.
    char vol_buf[24];
    snprintf(vol_buf, sizeof vol_buf, "音量 %d%%", volume);
    float vw = render_text_width(14, vol_buf) + 20.0f;
    render_rrect(right - vw, y + 2.0f, vw, 28.0f, 14.0f, th->pill_bg);
    render_rrect_border(right - vw, y + 2.0f, vw, 28.0f, 14.0f, 1.0f, th->border_subtle);
    render_text_center(right - vw * 0.5f, y + 7.0f, 14, vol_buf, th->text_secondary);
    right -= vw + 10.0f;

    // Connection / Source pill with live status dot.
    char src_buf[96];
    if (native_mode) {
        if (site_name && site_name[0]) snprintf(src_buf, sizeof src_buf, "本机 · %s", site_name);
        else snprintf(src_buf, sizeof src_buf, "本机订阅");
    } else {
        snprintf(src_buf, sizeof src_buf, connected ? "网络核心" : "核心未连");
    }
    float sw = render_text_width(14, src_buf) + 34.0f;
    if (sw > 230.0f) sw = 230.0f;
    render_rrect(right - sw, y + 2.0f, sw, 28.0f, 14.0f, th->pill_bg);
    render_rrect_border(right - sw, y + 2.0f, sw, 28.0f, 14.0f, 1.0f, th->border_subtle);
    uint32_t dot = connected ? (native_mode ? th->apple_green : th->switch_blue) : th->apple_amber;
    render_circle(right - sw + 14.0f, y + 16.0f, 4.5f, dot);
    render_text_ellipsis(right - sw + 24.0f, y + 7.0f, 14, src_buf, th->text_secondary, sw - 34.0f);
}

// ---- procedural icons ----

void ui_icon_play(float cx, float cy, float size, uint32_t color) {
    // Crisp stepped play triangle inside a soft circle or standalone.
    float h = size * 0.52f;
    int steps = (int)ceilf(h);
    if (steps < 3) steps = 3;
    float x0 = cx - h * 0.42f;
    for (int i = -steps; i <= steps; i++) {
        float t = 1.0f - fabsf((float)i) / (float)steps;
        float len = h * 1.15f * t;
        if (len >= 1.0f) render_rect(x0, cy + (float)i, len, 1.5f, color);
    }
}

void ui_icon_pause(float cx, float cy, float size, uint32_t color) {
    float bw = size * 0.22f;
    float bh = size * 0.66f;
    float gap = size * 0.16f;
    render_rrect(cx - gap * 0.5f - bw, cy - bh * 0.5f, bw, bh, 2.0f, color);
    render_rrect(cx + gap * 0.5f, cy - bh * 0.5f, bw, bh, 2.0f, color);
}

void ui_icon_search(float cx, float cy, float size, uint32_t color) {
    float r = size * 0.32f;
    render_circle_border(cx - size * 0.08f, cy - size * 0.08f, r, 2.2f, color);
    float hx = cx + r * 0.45f;
    float hy = cy + r * 0.45f;
    render_line(hx, hy, hx + size * 0.24f, hy + size * 0.24f, 2.2f, color);
    render_line(hx + 1.0f, hy, hx + size * 0.24f + 1.0f, hy + size * 0.24f, 2.2f, color);
}

void ui_icon_gear(float cx, float cy, float size, uint32_t color) {
    render_circle_border(cx, cy, size * 0.30f, 2.2f, color);
    render_circle(cx, cy, size * 0.10f, color);
    float r = size * 0.40f;
    for (int i = 0; i < 6; i++) {
        float a = (float)i * 1.0471975f;
        render_circle(cx + cosf(a) * r, cy + sinf(a) * r, 2.1f, color);
    }
}

void ui_icon_film(float cx, float cy, float size, uint32_t color) {
    float w = size * 0.84f, h = size * 0.64f;
    render_rrect_border(cx - w * 0.5f, cy - h * 0.5f, w, h, 4.0f, 1.8f, color);
    ui_icon_play(cx + 1.0f, cy, size * 0.48f, color);
}

void ui_icon_mode(float cx, float cy, float size, const char *mode_id, uint32_t color) {
    if (!mode_id) mode_id = "";
    if (!strcmp(mode_id, "bili")) {
        // Bilibili-inspired rounded TV with two little antennas.
        float w = size * 0.82f, h = size * 0.60f;
        render_rrect_border(cx - w * 0.5f, cy - h * 0.38f, w, h, 5.0f, 1.8f, color);
        render_line(cx - size * 0.22f, cy - h * 0.58f, cx - size * 0.06f, cy - h * 0.36f, 1.8f, color);
        render_line(cx + size * 0.22f, cy - h * 0.58f, cx + size * 0.06f, cy - h * 0.36f, 1.8f, color);
        render_circle(cx - size * 0.14f, cy - h * 0.06f, 1.8f, color);
        render_circle(cx + size * 0.14f, cy - h * 0.06f, 1.8f, color);
    } else if (!strcmp(mode_id, "youtube")) {
        float w = size * 0.86f, h = size * 0.60f;
        render_rrect_border(cx - w * 0.5f, cy - h * 0.5f, w, h, 6.0f, 1.8f, color);
        ui_icon_play(cx + 1.0f, cy, size * 0.45f, color);
    } else if (!strcmp(mode_id, "douyin") || !strcmp(mode_id, "tiktok")) {
        // Music note / short vertical frame glyph.
        float r = size * 0.20f;
        render_circle_border(cx - size * 0.10f, cy + size * 0.20f, r, 2.0f, color);
        render_rect(cx + size * 0.08f, cy - size * 0.34f, 2.2f, size * 0.54f, color);
        render_rect(cx + size * 0.08f, cy - size * 0.34f, size * 0.24f, 2.4f, color);
    } else if (!strcmp(mode_id, "hongguo")) {
        // Vertical drama card stack.
        render_rrect_border(cx - size * 0.24f, cy - size * 0.38f, size * 0.48f, size * 0.76f, 4.0f,
                            1.8f, color);
        ui_icon_play(cx + 1.0f, cy, size * 0.40f, color);
    } else {
        ui_icon_film(cx, cy, size, color);
    }
}
