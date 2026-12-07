// render.c - SDL_Renderer 2D UI & video renderer with Switch + Apple style primitives.
//
// Uses SDL_Renderer (OpenGL ES on Switch, OpenGL/Vulkan/Direct3D on host) so
// both targets share one fast path without missing GLES2 entry points.
#include "render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>

#include "stb_image.h"
#include "stb_image_write.h"
#include "stb_truetype.h"
#include "util.h"

#define FONT_BAKE_PX 36.0f
#define ATLAS_W 1024
#define ATLAS_H 1024
#define GLYPH_BUCKETS 8192
#define SHAPE_CACHE_MAX 128

typedef struct {
    unsigned cp;
    SDL_Rect src;
    int w, h;
    int xoff, yoff;
    float adv;
} glyph;

struct ms_tex {
    SDL_Texture *t;
    int w, h;
};

typedef enum {
    SHAPE_CIRCLE = 1,
    SHAPE_RING = 2,
    SHAPE_CUTOUT = 3,
} shape_kind;

typedef struct {
    shape_kind kind;
    int r;
    int thick;
    SDL_Texture *tex;
    int size;   // full texture width/height = 2 * r
} shape_entry;

static SDL_Window *g_win;
static SDL_Renderer *g_ren;
static int g_w = 1280, g_h = 720;

static SDL_Texture *g_white;
static SDL_Texture *g_grad_v_down;   // 1x64 alpha 255 -> 0
static SDL_Texture *g_grad_v_up;     // 1x64 alpha 0 -> 255
static SDL_Texture *g_grad_h_right;  // 64x1 alpha 255 -> 0
static SDL_Texture *g_grad_h_left;   // 64x1 alpha 0 -> 255
static SDL_Texture *g_shadow_edge_v; // 1x32 smoothstep 0 -> 255
static SDL_Texture *g_shadow_edge_h; // 32x1 smoothstep 0 -> 255

static shape_entry g_shapes[SHAPE_CACHE_MAX];
static int g_nshapes;

static SDL_Texture *g_atlas_tex;
static unsigned char *g_atlas;
static int g_atlas_x = 2, g_atlas_y = 2, g_atlas_row_h = 0;

static stbtt_fontinfo g_font;
static stbtt_fontinfo g_font_cjk;
static bool g_have_cjk;
static glyph *g_glyphs;
static int g_nglyphs, g_glyphs_cap;
static int g_buckets[GLYPH_BUCKETS];
static float g_ascent, g_descent;

// ---- color & blend helpers ----

static void set_color(uint32_t rgba) {
    SDL_SetRenderDrawColor(g_ren, (Uint8)((rgba >> 24) & 0xFF), (Uint8)((rgba >> 16) & 0xFF),
                           (Uint8)((rgba >> 8) & 0xFF), (Uint8)(rgba & 0xFF));
}

static void mod_tex(SDL_Texture *t, uint32_t rgba) {
    SDL_SetTextureColorMod(t, (Uint8)((rgba >> 24) & 0xFF), (Uint8)((rgba >> 16) & 0xFF),
                           (Uint8)((rgba >> 8) & 0xFF));
    SDL_SetTextureAlphaMod(t, (Uint8)(rgba & 0xFF));
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// ---- procedural SDF shape cache ----

static SDL_Texture *make_alpha_tex(const unsigned char *alpha, int w, int h) {
    unsigned char *rgba = malloc((size_t)w * (size_t)h * 4);
    if (!rgba) return NULL;
    for (int i = 0; i < w * h; i++) {
        rgba[i * 4 + 0] = 0xFF;
        rgba[i * 4 + 1] = 0xFF;
        rgba[i * 4 + 2] = 0xFF;
        rgba[i * 4 + 3] = alpha[i];
    }
    SDL_Texture *t = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (t) {
        SDL_UpdateTexture(t, NULL, rgba, w * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    }
    free(rgba);
    return t;
}

static shape_entry *get_shape(shape_kind kind, int r, int thick) {
    if (r < 1) r = 1;
    if (r > 96) r = 96;
    if (thick < 1) thick = 1;
    if (thick > r) thick = r;
    for (int i = 0; i < g_nshapes; i++) {
        if (g_shapes[i].kind == kind && g_shapes[i].r == r && g_shapes[i].thick == thick)
            return &g_shapes[i];
    }
    int size = r * 2;
    unsigned char *alpha = calloc((size_t)size * (size_t)size, 1);
    if (!alpha) return NULL;
    float center = (float)r - 0.5f;
    float fr = (float)r - 0.5f;
    float fthick = (float)thick;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float dx = (float)x - center;
            float dy = (float)y - center;
            float dist = sqrtf(dx * dx + dy * dy);
            float cov = 0.0f;
            if (kind == SHAPE_CIRCLE) {
                cov = clampf(fr + 0.5f - dist, 0.0f, 1.0f);
            } else if (kind == SHAPE_RING) {
                float outer = clampf(fr + 0.5f - dist, 0.0f, 1.0f);
                float inner = clampf((fr - fthick) + 0.5f - dist, 0.0f, 1.0f);
                cov = clampf(outer - inner, 0.0f, 1.0f);
            } else if (kind == SHAPE_CUTOUT) {
                cov = 1.0f - clampf(fr + 0.5f - dist, 0.0f, 1.0f);
            }
            alpha[(size_t)y * (size_t)size + (size_t)x] = (unsigned char)(cov * 255.0f + 0.5f);
        }
    }
    SDL_Texture *t = make_alpha_tex(alpha, size, size);
    free(alpha);
    if (!t) return NULL;

    int slot = g_nshapes < SHAPE_CACHE_MAX ? g_nshapes++ : 0;
    if (slot == 0 && g_nshapes == SHAPE_CACHE_MAX) {
        // Evict the oldest slot (slot 0) and rotate by shifting.
        if (g_shapes[0].tex) SDL_DestroyTexture(g_shapes[0].tex);
        memmove(&g_shapes[0], &g_shapes[1], sizeof(shape_entry) * (SHAPE_CACHE_MAX - 1));
        slot = SHAPE_CACHE_MAX - 1;
    }
    g_shapes[slot].kind = kind;
    g_shapes[slot].r = r;
    g_shapes[slot].thick = thick;
    g_shapes[slot].tex = t;
    g_shapes[slot].size = size;
    return &g_shapes[slot];
}

static void init_gradients(void) {
    unsigned char vd[64], vu[64], sv[32];
    for (int i = 0; i < 64; i++) {
        float t = (float)i / 63.0f;
        vd[i] = (unsigned char)((1.0f - t) * 255.0f + 0.5f);
        vu[i] = (unsigned char)(t * 255.0f + 0.5f);
    }
    for (int i = 0; i < 32; i++) {
        float t = (float)i / 31.0f;
        float s = t * t * (3.0f - 2.0f * t);
        sv[i] = (unsigned char)(s * 255.0f + 0.5f);
    }
    g_grad_v_down = make_alpha_tex(vd, 1, 64);
    g_grad_v_up = make_alpha_tex(vu, 1, 64);
    g_grad_h_right = make_alpha_tex(vd, 64, 1);
    g_grad_h_left = make_alpha_tex(vu, 64, 1);
    g_shadow_edge_v = make_alpha_tex(sv, 1, 32);
    g_shadow_edge_h = make_alpha_tex(sv, 32, 1);
}

// ---- font ----

static bool font_open(stbtt_fontinfo *info, const char *name) {
    FILE *f = fopen(data_path(name), "rb");
#if defined(__SWITCH__)
    if (!f) {
        char romfs[128];
        snprintf(romfs, sizeof romfs, "romfs:/%s", name);
        f = fopen(romfs, "rb");
        if (f) ms_log("render: %s from romfs", name);
    }
#endif
    if (!f) {
        ms_log("render: no %s", data_path(name));
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(data);
        return false;
    }
    fclose(f);
    int off = stbtt_GetFontOffsetForIndex(data, 0);
    if (off < 0 || !stbtt_InitFont(info, data, off)) {
        ms_log("render: %s is not a font", name);
        free(data);
        return false;
    }
    return true;
}

static void reset_atlas(void) {
    memset(g_atlas, 0xFF, (size_t)ATLAS_W * ATLAS_H * 4);
    for (size_t i = 3; i < (size_t)ATLAS_W * ATLAS_H * 4; i += 4) g_atlas[i] = 0;
    for (int i = 0; i < GLYPH_BUCKETS; i++) g_buckets[i] = -1;
    g_nglyphs = 0;
    g_atlas_x = 2;
    g_atlas_y = 2;
    g_atlas_row_h = 0;
}

static bool font_load(void) {
    if (!font_open(&g_font, "ui_font.ttf")) return false;
    g_have_cjk = font_open(&g_font_cjk, "ui_font_cjk.ttf");
    int a, d, l;
    stbtt_GetFontVMetrics(&g_font, &a, &d, &l);
    float scale = stbtt_ScaleForPixelHeight(&g_font, FONT_BAKE_PX);
    g_ascent = a * scale;
    g_descent = -d * scale;

    g_atlas = calloc((size_t)ATLAS_W * ATLAS_H, 4);
    if (!g_atlas) return false;
    g_atlas_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                    ATLAS_W, ATLAS_H);
    if (!g_atlas_tex) {
        ms_log("render: atlas texture: %s", SDL_GetError());
        return false;
    }
    SDL_SetTextureBlendMode(g_atlas_tex, SDL_BLENDMODE_BLEND);
    reset_atlas();
    return true;
}

static glyph *glyph_get(unsigned cp) {
    int h = (int)((cp * 2654435761u) % (unsigned)GLYPH_BUCKETS);
    for (int i = 0; i < GLYPH_BUCKETS; i++) {
        int slot = (h + i) % GLYPH_BUCKETS;
        int idx = g_buckets[slot];
        if (idx < 0) break;
        if (g_glyphs[idx].cp == cp) return &g_glyphs[idx];
    }
    stbtt_fontinfo *font = &g_font;
    if (!stbtt_FindGlyphIndex(&g_font, (int)cp) && g_have_cjk &&
        stbtt_FindGlyphIndex(&g_font_cjk, (int)cp)) {
        font = &g_font_cjk;
    }
    float scale = stbtt_ScaleForPixelHeight(font, FONT_BAKE_PX);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(font, (int)cp, &adv, &lsb);
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(font, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
    int bw = x1 - x0, bh = y1 - y0;
    if (bw > ATLAS_W - 6) bw = ATLAS_W - 6;
    if (bh > ATLAS_H - 6) bh = ATLAS_H - 6;
    if (g_atlas_x + bw + 3 > ATLAS_W) {
        g_atlas_x = 2;
        g_atlas_y += g_atlas_row_h + 3;
        g_atlas_row_h = 0;
    }
    if (g_atlas_y + bh + 3 > ATLAS_H) {
        reset_atlas();
        h = (int)((cp * 2654435761u) % (unsigned)GLYPH_BUCKETS);
    }
    if (bw > 0 && bh > 0) {
        unsigned char *cov = calloc((size_t)bw * (size_t)bh, 1);
        if (cov) {
            stbtt_MakeCodepointBitmap(font, cov, bw, bh, bw, scale, scale, (int)cp);
            for (int r = 0; r < bh; r++) {
                for (int c = 0; c < bw; c++) {
                    unsigned char a = cov[(size_t)r * bw + c];
                    unsigned char *px = g_atlas + (((size_t)(g_atlas_y + r) * ATLAS_W +
                                                    (size_t)(g_atlas_x + c)) * 4);
                    px[0] = 0xFF;
                    px[1] = 0xFF;
                    px[2] = 0xFF;
                    px[3] = a;
                }
            }
            SDL_Rect dst = { g_atlas_x, g_atlas_y, bw, bh };
            const unsigned char *slab = g_atlas + (((size_t)g_atlas_y * ATLAS_W +
                                                    (size_t)g_atlas_x) * 4);
            SDL_UpdateTexture(g_atlas_tex, &dst, slab, ATLAS_W * 4);
            free(cov);
        }
    }
    if (g_nglyphs == g_glyphs_cap) {
        g_glyphs_cap = g_glyphs_cap ? g_glyphs_cap * 2 : 256;
        g_glyphs = realloc(g_glyphs, sizeof(glyph) * (size_t)g_glyphs_cap);
    }
    glyph *g = &g_glyphs[g_nglyphs];
    memset(g, 0, sizeof *g);
    g->cp = cp;
    g->src = (SDL_Rect){ g_atlas_x, g_atlas_y, bw > 0 ? bw : 0, bh > 0 ? bh : 0 };
    g->w = bw;
    g->h = bh;
    g->xoff = x0;
    g->yoff = y0;
    g->adv = adv * scale;
    int slot = h;
    while (g_buckets[slot] >= 0) slot = (slot + 1) % GLYPH_BUCKETS;
    g_buckets[slot] = g_nglyphs;
    g_nglyphs++;
    g_atlas_x += bw + 3;
    if (bh > g_atlas_row_h) g_atlas_row_h = bh;
    return g;
}

// ---- init ----

bool render_init(const char *title) {
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_AUDIO) != 0) {
        ms_log("render: SDL_Init: %s", SDL_GetError());
        return false;
    }
    g_win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, g_w, g_h,
                             SDL_WINDOW_SHOWN);
    if (!g_win) {
        ms_log("render: window: %s", SDL_GetError());
        return false;
    }
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_ren) {
        ms_log("render: accelerated renderer unavailable (%s), trying software", SDL_GetError());
        g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_ren) {
        ms_log("render: renderer: %s", SDL_GetError());
        return false;
    }
    SDL_RenderSetLogicalSize(g_ren, g_w, g_h);
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    SDL_RendererInfo ri;
    memset(&ri, 0, sizeof ri);
    SDL_GetRendererInfo(g_ren, &ri);
    ms_log("render: video=%s renderer=%s %dx%d",
           SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?",
           ri.name ? ri.name : "?", g_w, g_h);

    g_white = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 1, 1);
    if (g_white) {
        unsigned white = 0xFFFFFFFFu;
        SDL_UpdateTexture(g_white, NULL, &white, 4);
        SDL_SetTextureBlendMode(g_white, SDL_BLENDMODE_BLEND);
    }
    init_gradients();
    if (!font_load()) ms_log("render: running without text");
    ms_log("render: init done (cjk=%d)", g_have_cjk ? 1 : 0);
    return true;
}

void render_shutdown(void) {
    for (int i = 0; i < g_nshapes; i++) {
        if (g_shapes[i].tex) SDL_DestroyTexture(g_shapes[i].tex);
    }
    g_nshapes = 0;
    if (g_grad_v_down) SDL_DestroyTexture(g_grad_v_down);
    if (g_grad_v_up) SDL_DestroyTexture(g_grad_v_up);
    if (g_grad_h_right) SDL_DestroyTexture(g_grad_h_right);
    if (g_grad_h_left) SDL_DestroyTexture(g_grad_h_left);
    if (g_shadow_edge_v) SDL_DestroyTexture(g_shadow_edge_v);
    if (g_shadow_edge_h) SDL_DestroyTexture(g_shadow_edge_h);
    if (g_atlas_tex) SDL_DestroyTexture(g_atlas_tex);
    if (g_white) SDL_DestroyTexture(g_white);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    free(g_atlas);
    free(g_glyphs);
    SDL_Quit();
}

int render_width(void) { return g_w; }
int render_height(void) { return g_h; }

void render_begin(void) { SDL_RenderSetClipRect(g_ren, NULL); }
void render_end(void) { SDL_RenderPresent(g_ren); }

void render_clear(uint32_t rgba) {
    set_color(rgba);
    SDL_RenderClear(g_ren);
}

void render_rect(float x, float y, float w, float h, uint32_t rgba) {
    if (w <= 0 || h <= 0 || (rgba & 0xFFu) == 0) return;
    set_color(rgba);
    SDL_Rect r = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    if (r.w > 0 && r.h > 0) SDL_RenderFillRect(g_ren, &r);
}

void render_line(float x0, float y0, float x1, float y1, float px, uint32_t rgba) {
    if (y0 == y1) {
        render_rect(x0 < x1 ? x0 : x1, y0 - px / 2.0f, fabsf(x1 - x0), px, rgba);
    } else if (x0 == x1) {
        render_rect(x0 - px / 2.0f, y0 < y1 ? y0 : y1, px, fabsf(y1 - y0), rgba);
    } else {
        set_color(rgba);
        SDL_RenderDrawLine(g_ren, (int)roundf(x0), (int)roundf(y0), (int)roundf(x1), (int)roundf(y1));
    }
}

void render_scissor(float x, float y, float w, float h) {
    SDL_Rect r = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    SDL_RenderSetClipRect(g_ren, &r);
}

void render_scissor_off(void) { SDL_RenderSetClipRect(g_ren, NULL); }

// ---- Switch + Apple geometric primitives ----

static void draw_quad_corners(shape_entry *s, int ix, int iy, int iw, int ih, int ir, uint32_t rgba) {
    if (!s || !s->tex) return;
    mod_tex(s->tex, rgba);
    int r = s->r;
    SDL_Rect src_tl = { 0, 0, r, r };
    SDL_Rect src_tr = { r, 0, r, r };
    SDL_Rect src_bl = { 0, r, r, r };
    SDL_Rect src_br = { r, r, r, r };
    SDL_Rect dst_tl = { ix, iy, ir, ir };
    SDL_Rect dst_tr = { ix + iw - ir, iy, ir, ir };
    SDL_Rect dst_bl = { ix, iy + ih - ir, ir, ir };
    SDL_Rect dst_br = { ix + iw - ir, iy + ih - ir, ir, ir };
    SDL_RenderCopy(g_ren, s->tex, &src_tl, &dst_tl);
    SDL_RenderCopy(g_ren, s->tex, &src_tr, &dst_tr);
    SDL_RenderCopy(g_ren, s->tex, &src_bl, &dst_bl);
    SDL_RenderCopy(g_ren, s->tex, &src_br, &dst_br);
}

void render_rrect(float x, float y, float w, float h, float r, uint32_t rgba) {
    if (w <= 0 || h <= 0 || (rgba & 0xFFu) == 0) return;
    int ix = (int)roundf(x), iy = (int)roundf(y);
    int iw = (int)roundf(w), ih = (int)roundf(h);
    if (iw <= 0 || ih <= 0) return;
    int ir = (int)roundf(r);
    if (ir > iw / 2) ir = iw / 2;
    if (ir > ih / 2) ir = ih / 2;
    if (ir <= 1) {
        set_color(rgba);
        SDL_Rect full = { ix, iy, iw, ih };
        SDL_RenderFillRect(g_ren, &full);
        return;
    }
    shape_entry *s = get_shape(SHAPE_CIRCLE, ir, 1);
    draw_quad_corners(s, ix, iy, iw, ih, ir, rgba);
    set_color(rgba);
    // Non-overlapping interior strips so translucent alpha never double-blends.
    if (iw > 2 * ir) {
        SDL_Rect top = { ix + ir, iy, iw - 2 * ir, ir };
        SDL_Rect bot = { ix + ir, iy + ih - ir, iw - 2 * ir, ir };
        SDL_RenderFillRect(g_ren, &top);
        SDL_RenderFillRect(g_ren, &bot);
    }
    if (ih > 2 * ir) {
        SDL_Rect mid = { ix, iy + ir, iw, ih - 2 * ir };
        SDL_RenderFillRect(g_ren, &mid);
    }
}

void render_rrect_border(float x, float y, float w, float h, float r, float thick, uint32_t rgba) {
    if (w <= 0 || h <= 0 || thick <= 0 || (rgba & 0xFFu) == 0) return;
    int ix = (int)roundf(x), iy = (int)roundf(y);
    int iw = (int)roundf(w), ih = (int)roundf(h);
    int it = (int)roundf(thick);
    if (it < 1) it = 1;
    int ir = (int)roundf(r);
    if (ir > iw / 2) ir = iw / 2;
    if (ir > ih / 2) ir = ih / 2;
    if (ir <= it) {
        set_color(rgba);
        SDL_Rect top = { ix, iy, iw, it };
        SDL_Rect bot = { ix, iy + ih - it, iw, it };
        SDL_Rect left = { ix, iy + it, it, ih - 2 * it };
        SDL_Rect right = { ix + iw - it, iy + it, it, ih - 2 * it };
        SDL_RenderFillRect(g_ren, &top);
        SDL_RenderFillRect(g_ren, &bot);
        if (ih > 2 * it) {
            SDL_RenderFillRect(g_ren, &left);
            SDL_RenderFillRect(g_ren, &right);
        }
        return;
    }
    shape_entry *s = get_shape(SHAPE_RING, ir, it);
    draw_quad_corners(s, ix, iy, iw, ih, ir, rgba);
    set_color(rgba);
    if (iw > 2 * ir) {
        SDL_Rect top = { ix + ir, iy, iw - 2 * ir, it };
        SDL_Rect bot = { ix + ir, iy + ih - it, iw - 2 * ir, it };
        SDL_RenderFillRect(g_ren, &top);
        SDL_RenderFillRect(g_ren, &bot);
    }
    if (ih > 2 * ir) {
        SDL_Rect left = { ix, iy + ir, it, ih - 2 * ir };
        SDL_Rect right = { ix + iw - it, iy + ir, it, ih - 2 * ir };
        SDL_RenderFillRect(g_ren, &left);
        SDL_RenderFillRect(g_ren, &right);
    }
}

void render_rrect_cutout(float x, float y, float w, float h, float r, uint32_t bg_rgba) {
    if (w <= 0 || h <= 0 || r <= 1 || (bg_rgba & 0xFFu) == 0) return;
    int ix = (int)roundf(x), iy = (int)roundf(y);
    int iw = (int)roundf(w), ih = (int)roundf(h);
    int ir = (int)roundf(r);
    if (ir > iw / 2) ir = iw / 2;
    if (ir > ih / 2) ir = ih / 2;
    if (ir <= 1) return;
    shape_entry *s = get_shape(SHAPE_CUTOUT, ir, 1);
    draw_quad_corners(s, ix, iy, iw, ih, ir, bg_rgba);
}

void render_circle(float cx, float cy, float radius, uint32_t rgba) {
    if (radius <= 0 || (rgba & 0xFFu) == 0) return;
    int ir = (int)roundf(radius);
    if (ir < 1) ir = 1;
    shape_entry *s = get_shape(SHAPE_CIRCLE, ir, 1);
    if (!s || !s->tex) return;
    mod_tex(s->tex, rgba);
    SDL_Rect dst = { (int)roundf(cx - radius), (int)roundf(cy - radius),
                     (int)roundf(radius * 2.0f), (int)roundf(radius * 2.0f) };
    SDL_RenderCopy(g_ren, s->tex, NULL, &dst);
}

void render_circle_border(float cx, float cy, float radius, float thick, uint32_t rgba) {
    if (radius <= 0 || thick <= 0 || (rgba & 0xFFu) == 0) return;
    int ir = (int)roundf(radius);
    int it = (int)roundf(thick);
    if (ir < 1) ir = 1;
    if (it < 1) it = 1;
    shape_entry *s = get_shape(SHAPE_RING, ir, it);
    if (!s || !s->tex) return;
    mod_tex(s->tex, rgba);
    SDL_Rect dst = { (int)roundf(cx - radius), (int)roundf(cy - radius),
                     (int)roundf(radius * 2.0f), (int)roundf(radius * 2.0f) };
    SDL_RenderCopy(g_ren, s->tex, NULL, &dst);
}

void render_shadow(float x, float y, float w, float h, float r, float spread, uint32_t rgba) {
    if (w <= 0 || h <= 0 || spread <= 0 || (rgba & 0xFFu) == 0) return;
    // Two soft rounded passes keep shape cache tiny (no per-frame texture churn).
    uint8_t base_a = (uint8_t)(rgba & 0xFFu);
    float pad1 = roundf(spread);
    float pad2 = roundf(spread * 0.5f);
    render_rrect(x - pad1, y - pad1 * 0.35f + spread * 0.30f, w + pad1 * 2.0f, h + pad1 * 1.5f,
                 r + pad1 * 0.5f, ms_rgba_alpha(rgba, (uint8_t)clampf((float)base_a * 0.35f, 0.0f, 255.0f)));
    if (pad2 >= 1.0f) {
        render_rrect(x - pad2, y - pad2 * 0.25f + spread * 0.20f, w + pad2 * 2.0f, h + pad2 * 1.4f,
                     r + pad2 * 0.5f, ms_rgba_alpha(rgba, (uint8_t)clampf((float)base_a * 0.45f, 0.0f, 255.0f)));
    }
}

void render_grad_v(float x, float y, float w, float h, uint32_t top_rgba, uint32_t bot_rgba) {
    if (w <= 0 || h <= 0) return;
    SDL_Rect dst = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    if (dst.w <= 0 || dst.h <= 0) return;
    uint8_t ta = (uint8_t)(top_rgba & 0xFFu);
    uint8_t ba = (uint8_t)(bot_rgba & 0xFFu);
    if (ta > 0 && ba == 0 && g_grad_v_down) {
        mod_tex(g_grad_v_down, top_rgba);
        SDL_RenderCopy(g_ren, g_grad_v_down, NULL, &dst);
        return;
    }
    if (ta == 0 && ba > 0 && g_grad_v_up) {
        mod_tex(g_grad_v_up, bot_rgba);
        SDL_RenderCopy(g_ren, g_grad_v_up, NULL, &dst);
        return;
    }
    if (ta > 0) render_rect(x, y, w, h, top_rgba);
    if (ba > 0 && g_grad_v_up) {
        mod_tex(g_grad_v_up, bot_rgba);
        SDL_RenderCopy(g_ren, g_grad_v_up, NULL, &dst);
    }
}

void render_grad_h(float x, float y, float w, float h, uint32_t left_rgba, uint32_t right_rgba) {
    if (w <= 0 || h <= 0) return;
    SDL_Rect dst = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    if (dst.w <= 0 || dst.h <= 0) return;
    uint8_t la = (uint8_t)(left_rgba & 0xFFu);
    uint8_t ra = (uint8_t)(right_rgba & 0xFFu);
    if (la > 0 && ra == 0 && g_grad_h_right) {
        mod_tex(g_grad_h_right, left_rgba);
        SDL_RenderCopy(g_ren, g_grad_h_right, NULL, &dst);
        return;
    }
    if (la == 0 && ra > 0 && g_grad_h_left) {
        mod_tex(g_grad_h_left, right_rgba);
        SDL_RenderCopy(g_ren, g_grad_h_left, NULL, &dst);
        return;
    }
    if (la > 0) render_rect(x, y, w, h, left_rgba);
    if (ra > 0 && g_grad_h_left) {
        mod_tex(g_grad_h_left, right_rgba);
        SDL_RenderCopy(g_ren, g_grad_h_left, NULL, &dst);
    }
}

// ---- images ----

ms_tex *tex_from_rgba(const unsigned char *rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return NULL;
    ms_tex *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->t = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t->t) {
        free(t);
        return NULL;
    }
    SDL_UpdateTexture(t->t, NULL, rgba, w * 4);
    SDL_SetTextureBlendMode(t->t, SDL_BLENDMODE_BLEND);
    t->w = w;
    t->h = h;
    return t;
}

ms_tex *tex_from_memory(const unsigned char *data, size_t len) {
    int w = 0, h = 0, n = 0;
    stbi_uc *px = stbi_load_from_memory(data, (int)len, &w, &h, &n, 4);
    if (!px) return NULL;
    // Cap decoded cover size to preserve Applet Mode RAM/VRAM on Switch.
    const int max_dim = 480;
    if (w > max_dim || h > max_dim) {
        float scale = (float)max_dim / (float)(w > h ? w : h);
        int dw = (int)roundf((float)w * scale);
        int dh = (int)roundf((float)h * scale);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        unsigned char *small = malloc((size_t)dw * (size_t)dh * 4);
        if (small) {
            for (int y = 0; y < dh; y++) {
                int sy = (int)((long long)y * h / dh);
                if (sy >= h) sy = h - 1;
                for (int x = 0; x < dw; x++) {
                    int sx = (int)((long long)x * w / dw);
                    if (sx >= w) sx = w - 1;
                    memcpy(small + ((size_t)y * dw + x) * 4,
                           px + ((size_t)sy * w + sx) * 4, 4);
                }
            }
            ms_tex *t = tex_from_rgba(small, dw, dh);
            free(small);
            stbi_image_free(px);
            return t;
        }
    }
    ms_tex *t = tex_from_rgba(px, w, h);
    stbi_image_free(px);
    return t;
}

void tex_free(ms_tex *t) {
    if (!t) return;
    if (t->t) SDL_DestroyTexture(t->t);
    free(t);
}

int tex_width(const ms_tex *t) { return t ? t->w : 0; }
int tex_height(const ms_tex *t) { return t ? t->h : 0; }

void render_tex(const ms_tex *t, float x, float y, float w, float h, uint32_t tint) {
    if (!t || !t->t || w <= 0 || h <= 0) return;
    mod_tex(t->t, tint);
    SDL_Rect dst = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    SDL_RenderCopy(g_ren, t->t, NULL, &dst);
}

void render_tex_cover(const ms_tex *t, float x, float y, float w, float h, float r,
                      uint32_t corner_bg_rgba, uint32_t tint) {
    if (!t || !t->t || w <= 0 || h <= 0 || t->w <= 0 || t->h <= 0) return;
    float src_aspect = (float)t->w / (float)t->h;
    float dst_aspect = w / h;
    SDL_Rect src = { 0, 0, t->w, t->h };
    if (src_aspect > dst_aspect * 1.01f) {
        int cw = (int)roundf((float)t->h * dst_aspect);
        if (cw < 1) cw = 1;
        if (cw > t->w) cw = t->w;
        src.x = (t->w - cw) / 2;
        src.w = cw;
    } else if (dst_aspect > src_aspect * 1.01f) {
        int ch = (int)roundf((float)t->w / dst_aspect);
        if (ch < 1) ch = 1;
        if (ch > t->h) ch = t->h;
        src.y = (t->h - ch) / 2;
        src.h = ch;
    }
    mod_tex(t->t, tint);
    SDL_Rect dst = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    SDL_RenderCopy(g_ren, t->t, &src, &dst);
    if (r > 1.0f && (corner_bg_rgba & 0xFFu) > 0) {
        render_rrect_cutout(x, y, w, h, r, corner_bg_rgba);
    }
}

// ---- text ----

float render_line_height(float size_px) { return size_px * 1.28f; }

static void draw_glyph(glyph *g, float x, float y, float scale, uint32_t rgba) {
    if (!g || g->w <= 0 || g->h <= 0) return;
    mod_tex(g_atlas_tex, rgba);
    SDL_Rect dst = {
        (int)roundf(x + g->xoff * scale),
        (int)roundf(y + g->yoff * scale),
        (int)roundf(g->w * scale),
        (int)roundf(g->h * scale),
    };
    if (dst.w < 1) dst.w = 1;
    if (dst.h < 1) dst.h = 1;
    SDL_RenderCopy(g_ren, g_atlas_tex, &g->src, &dst);
}

void render_text(float x, float y, float size_px, const char *utf8, uint32_t rgba) {
    render_text_clip(x, y, size_px, utf8, rgba, 1e9f);
}

void render_text_clip(float x, float y, float size_px, const char *utf8, uint32_t rgba, float max_w) {
    if (!utf8 || !g_atlas || (rgba & 0xFFu) == 0) return;
    float scale = size_px / FONT_BAKE_PX;
    float penx = x;
    float baseline = y + g_ascent * scale;
    const char *p = utf8;
    while (*p) {
        unsigned cp = utf8_decode(&p);
        if (cp == '\n') break;
        glyph *g = glyph_get(cp);
        if (!g) continue;
        float adv = g->adv * scale;
        if (penx - x + adv > max_w) break;
        draw_glyph(g, penx, baseline, scale, rgba);
        penx += adv;
    }
}

void render_text_ellipsis(float x, float y, float size_px, const char *utf8, uint32_t rgba, float max_w) {
    if (!utf8 || !g_atlas || max_w <= 0 || (rgba & 0xFFu) == 0) return;
    float full_w = render_text_width(size_px, utf8);
    if (full_w <= max_w) {
        render_text(x, y, size_px, utf8, rgba);
        return;
    }
    float ell_w = render_text_width(size_px, "…");
    float limit = max_w - ell_w;
    if (limit <= 0) {
        render_text(x, y, size_px, "…", rgba);
        return;
    }
    float scale = size_px / FONT_BAKE_PX;
    float penx = x;
    float baseline = y + g_ascent * scale;
    const char *p = utf8;
    while (*p) {
        unsigned cp = utf8_decode(&p);
        if (cp == '\n') break;
        glyph *g = glyph_get(cp);
        if (!g) continue;
        float adv = g->adv * scale;
        if (penx - x + adv > limit) break;
        draw_glyph(g, penx, baseline, scale, rgba);
        penx += adv;
    }
    render_text(penx, y, size_px, "…", rgba);
}

int render_text_wrap(float x, float y, float size_px, const char *utf8, uint32_t rgba,
                     float max_w, int max_lines) {
    if (!utf8 || !utf8[0] || !g_atlas || max_w <= 0 || max_lines <= 0 || (rgba & 0xFFu) == 0)
        return 0;
    float lh = render_line_height(size_px);
    float scale = size_px / FONT_BAKE_PX;
    const char *p = utf8;
    int line = 0;
    while (*p && line < max_lines) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '\n') { p++; line++; continue; }

        const char *line_start = p;
        const char *last_space = NULL;
        const char *cut = p;
        float w = 0.0f;
        bool hit_nl = false;
        while (*p) {
            if (*p == '\n') { cut = p; p++; hit_nl = true; break; }
            const char *prev = p;
            unsigned cp = utf8_decode(&p);
            if (cp == ' ' || cp == '\t') last_space = prev;
            glyph *g = glyph_get(cp);
            float adv = g ? g->adv * scale : 0.0f;
            if (w + adv > max_w && prev > line_start) {
                if (last_space && last_space > line_start) {
                    cut = last_space;
                    p = last_space + 1;
                } else {
                    cut = prev;
                    p = prev;
                }
                break;
            }
            w += adv;
            cut = p;
        }
        size_t len = (size_t)(cut - line_start);
        char buf[1024];
        if (len >= sizeof buf) len = sizeof buf - 1;
        memcpy(buf, line_start, len);
        buf[len] = 0;

        float ly = y + (float)line * lh;
        if (line == max_lines - 1 && *p && !hit_nl) {
            // Re-include trailing text when this is the final visible line so ellipsis fits cleanly.
            render_text_ellipsis(x, ly, size_px, line_start, rgba, max_w);
            line++;
            break;
        }
        render_text(x, ly, size_px, buf, rgba);
        line++;
    }
    return line;
}

float render_text_width(float size_px, const char *utf8) {
    if (!utf8 || !g_atlas) return 0;
    float scale = size_px / FONT_BAKE_PX;
    float w = 0;
    const char *p = utf8;
    while (*p) {
        unsigned cp = utf8_decode(&p);
        if (cp == '\n') break;
        glyph *g = glyph_get(cp);
        if (g) w += g->adv * scale;
    }
    return w;
}

void render_text_right(float x, float y, float size_px, const char *utf8, uint32_t rgba) {
    render_text(x - render_text_width(size_px, utf8), y, size_px, utf8, rgba);
}

void render_text_center(float x, float y, float size_px, const char *utf8, uint32_t rgba) {
    render_text(x - render_text_width(size_px, utf8) / 2.0f, y, size_px, utf8, rgba);
}

// ---- video ----

bool video_tex_upload(ms_video_tex *v, const unsigned char *y, int ys, const unsigned char *u,
                      int us, const unsigned char *vv, int vs, int w, int h) {
    if (!v || !y || !u || !vv) return false;
    if (!v->tex[0] || v->w != w || v->h != h) {
        if (v->tex[0]) SDL_DestroyTexture((SDL_Texture *)v->tex[0]);
        SDL_Texture *t = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING,
                                           w, h);
        if (!t) {
            ms_log("render: yuv texture: %s", SDL_GetError());
            return false;
        }
        v->tex[0] = t;
        v->w = w;
        v->h = h;
    }
    SDL_Texture *t = (SDL_Texture *)v->tex[0];
    if (SDL_UpdateYUVTexture(t, NULL, y, ys, u, us, vv, vs) != 0) return false;
    return true;
}

void video_tex_free(ms_video_tex *v) {
    if (!v) return;
    if (v->tex[0]) SDL_DestroyTexture((SDL_Texture *)v->tex[0]);
    memset(v, 0, sizeof *v);
}

void render_video(const ms_video_tex *v, float x, float y, float w, float h) {
    if (!v || !v->tex[0]) return;
    SDL_Rect dst = { (int)roundf(x), (int)roundf(y), (int)roundf(w), (int)roundf(h) };
    SDL_RenderCopy(g_ren, (SDL_Texture *)v->tex[0], NULL, &dst);
}

// ---- screenshot ----

bool render_screenshot(const char *path) {
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(g_ren, &w, &h) != 0 || w <= 0 || h <= 0) return false;
    unsigned char *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return false;
    int ok = SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_RGBA32, px, w * 4) == 0;
    if (ok) ok = stbi_write_png(path, w, h, 4, px, w * 4) != 0;
    free(px);
    ms_log("render: screenshot %s (%s)", path, ok ? "ok" : "failed");
    return ok;
}
