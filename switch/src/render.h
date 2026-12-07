// render.h - SDL_Renderer 2D UI & video renderer with Switch + Apple style primitives.
//
// Logical 1280x720 coordinate space with origin at top-left, linear filtering,
// cached SDF rounded rectangles, soft drop shadows, gradients, rounded-corner
// cover cropping, and dual-font (Latin + CJK) UTF-8 text wrapping/ellipsis.
#ifndef MYSWITCH_RENDER_H
#define MYSWITCH_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t rgba;   // 0xRRGGBBAA
} ms_color;

#define MS_RGBA(r, g, b, a) \
    (((uint32_t)(r) << 24) | ((uint32_t)(g) << 16) | ((uint32_t)(b) << 8) | (uint32_t)(a))

static inline uint32_t ms_rgba_alpha(uint32_t rgba, uint8_t a) {
    return (rgba & 0xFFFFFF00u) | (uint32_t)a;
}

static inline uint32_t ms_rgba_scale_alpha(uint32_t rgba, float factor) {
    if (factor <= 0.0f) return rgba & 0xFFFFFF00u;
    if (factor >= 1.0f) return rgba;
    uint32_t a = (uint32_t)((float)(rgba & 0xFFu) * factor);
    if (a > 255u) a = 255u;
    return (rgba & 0xFFFFFF00u) | a;
}

typedef struct ms_tex ms_tex;

bool render_init(const char *title);
void render_shutdown(void);
int render_width(void);
int render_height(void);

// render_begin starts a frame; render_end presents it.
void render_begin(void);
void render_end(void);

void render_clear(uint32_t rgba);
void render_rect(float x, float y, float w, float h, uint32_t rgba);
void render_line(float x0, float y0, float x1, float y1, float px, uint32_t rgba);
void render_scissor(float x, float y, float w, float h);
void render_scissor_off(void);

// Anti-aliased Switch + Apple geometric primitives (cached SDF textures).
void render_rrect(float x, float y, float w, float h, float r, uint32_t rgba);
void render_rrect_border(float x, float y, float w, float h, float r, float thick, uint32_t rgba);
void render_rrect_cutout(float x, float y, float w, float h, float r, uint32_t bg_rgba);
void render_circle(float cx, float cy, float radius, uint32_t rgba);
void render_circle_border(float cx, float cy, float radius, float thick, uint32_t rgba);
void render_shadow(float x, float y, float w, float h, float r, float spread, uint32_t rgba);
void render_grad_v(float x, float y, float w, float h, uint32_t top_rgba, uint32_t bot_rgba);
void render_grad_h(float x, float y, float w, float h, uint32_t left_rgba, uint32_t right_rgba);

// Text: size_px is nominal pixel height; y is top of line.
void render_text(float x, float y, float size_px, const char *utf8, uint32_t rgba);
void render_text_clip(float x, float y, float size_px, const char *utf8, uint32_t rgba, float max_w);
void render_text_ellipsis(float x, float y, float size_px, const char *utf8, uint32_t rgba, float max_w);
// Returns number of lines rendered.
int render_text_wrap(float x, float y, float size_px, const char *utf8, uint32_t rgba,
                     float max_w, int max_lines);
float render_text_width(float size_px, const char *utf8);
float render_line_height(float size_px);
void render_text_right(float x, float y, float size_px, const char *utf8, uint32_t rgba);
void render_text_center(float x, float y, float size_px, const char *utf8, uint32_t rgba);

// Images: ms_tex owns one renderer texture.
ms_tex *tex_from_rgba(const unsigned char *rgba, int w, int h);
ms_tex *tex_from_memory(const unsigned char *data, size_t len);
void tex_free(ms_tex *t);
int tex_width(const ms_tex *t);
int tex_height(const ms_tex *t);
void render_tex(const ms_tex *t, float x, float y, float w, float h, uint32_t tint);
// Aspect-preserving center-crop ("object-fit: cover") with optional rounded-corner cutout.
void render_tex_cover(const ms_tex *t, float x, float y, float w, float h, float r,
                      uint32_t corner_bg_rgba, uint32_t tint);

// Video: I420 frame upload and display.
typedef struct {
    void *tex[3];
    int w, h;
} ms_video_tex;
bool video_tex_upload(ms_video_tex *v, const unsigned char *y, int ys, const unsigned char *u,
                      int us, const unsigned char *vv, int vs, int w, int h);
void video_tex_free(ms_video_tex *v);
void render_video(const ms_video_tex *v, float x, float y, float w, float h);

// Screenshot PNG capture.
bool render_screenshot(const char *path);

#endif
