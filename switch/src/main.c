// main.c - MySwitch: MyDouyin's Nintendo Switch client in Switch + Apple style.
//
// Supports two seamless providers behind a unified 1280x720 controller-first UI:
//   1. Native TVBox mode (default): zero-server CMS JSON + HLS direct playback.
//   2. Network Core mode: connects to cmd/switchcore for all 7 platforms.
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <SDL2/SDL.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#include "coreapi.h"
#include "http.h"
#include "input.h"
#include "json.h"
#include "native.h"
#include "player.h"
#include "render.h"
#include "store.h"
#include "ui.h"
#include "util.h"

#define SCR_W 1280
#define SCR_H 720
#define RAIL_W 164
#define COVER_CACHE 32
#define MAX_MODES 8
#define MAX_CHANNELS 24

typedef enum { SCR_CONNECT, SCR_HOME, SCR_FEED, SCR_DETAIL, SCR_PLAY, SCR_SEARCH } screen_t;

typedef struct {
    char url[512];
    ms_tex *tex;
    uint64_t used;
    uint64_t failed_at;
    bool pending;
    bool failed;
} cover_slot;

typedef struct {
    ms_config cfg;

    screen_t scr;
    int serial;            // bumped whenever the screen changes

    ms_mode modes[MAX_MODES];
    int nmodes;
    int rail;              // rail cursor
    int mode;              // mode index the content belongs to
    float rail_anim_y;     // smooth sidebar highlight y

    ms_channel chans[MAX_CHANNELS];
    int nchans;
    int chan;

    ms_feed *feed;
    int shelf, item;
    bool feed_more;        // a page is on its way
    float feed_scroll_y;
    float shelf_scroll_x[16];

    ms_detail *detail;
    int route, ep;
    int detail_ep_scroll;  // top visible episode row

    ms_card *hist;
    int nhist;
    int hist_sel;
    int home_focus;        // 0 = sidebar rail, 1 = continue watching shelf
    float home_scroll_x;

    char query[128];
    ms_card *hits;
    int nhits;
    int hit_sel;
    int hit_scroll_row;

    int set_row;           // focused row on SCR_CONNECT/settings
    int site_pick;         // pending site index in native mode

    ms_play *play;
    ms_card play_card;     // metadata for history upsert
    char play_route[64];
    int play_ep;
    bool overlay;
    uint64_t overlay_until;
    uint64_t last_progress;

    cover_slot covers[COVER_CACHE];

    char detail_cover[1024];   // the opened card's cover, when detail omits one

    char toast[256];
    uint64_t toast_until;
    bool connecting;
    float pulse;           // 0..1 breathing focus pulse
} app_state;

static app_state A;

static bool native_mode(void) { return A.cfg.native; }
static const ms_theme *theme(void) { return ui_theme(A.cfg.light_theme); }

// ---- small helpers ----

static uint32_t accent_of(int mode_idx) {
    const char *hex = (mode_idx >= 0 && mode_idx < A.nmodes) ? A.modes[mode_idx].accent : "";
    if (strlen(hex) == 7 && hex[0] == '#') {
        unsigned r = 0, g = 0, b = 0;
        if (sscanf(hex + 1, "%02x%02x%02x", &r, &g, &b) == 3) {
            return MS_RGBA(r, g, b, 255);
        }
    }
    return theme()->switch_blue;
}

static void toast(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(A.toast, sizeof A.toast, fmt, ap);
    va_end(ap);
    A.toast_until = ms_ticks_ms() + 3200;
    ms_log("toast: %s", A.toast);
}

static const char *mode_id(void) {
    if (A.mode < 0 || A.mode >= A.nmodes) return "tvbox";
    return A.modes[A.mode].id;
}

static void free_feed(void) {
    if (A.feed) {
        api_free_feed(A.feed);
        A.feed = NULL;
    }
    A.shelf = A.item = 0;
    A.feed_scroll_y = 0.0f;
    memset(A.shelf_scroll_x, 0, sizeof A.shelf_scroll_x);
}

static void free_detail(void) {
    if (A.detail) {
        api_free_detail(A.detail);
        A.detail = NULL;
    }
    A.route = A.ep = 0;
    A.detail_ep_scroll = 0;
}

static void free_play(void) {
    if (A.play) {
        api_free_play(A.play);
        A.play = NULL;
    }
}

static void free_hits_only(void) {
    free(A.hits);
    A.hits = NULL;
    A.nhits = 0;
    A.hit_sel = 0;
    A.hit_scroll_row = 0;
}

static void refresh_history(void);

// ---- cover cache (LRU + non-poisoning lookup) ----

static ms_tex *cover_lookup(const char *url) {
    if (!url || !url[0]) return NULL;
    uint64_t now = ms_ticks_ms();
    for (int i = 0; i < COVER_CACHE; i++) {
        cover_slot *s = &A.covers[i];
        if (s->url[0] && !strcmp(s->url, url)) {
            s->used = now;
            return s->tex;
        }
    }
    return NULL;
}

struct cover_wait {
    char url[512];
};

static void cover_ready(const unsigned char *data, size_t len, void *user) {
    struct cover_wait *w = user;
    for (int i = 0; i < COVER_CACHE; i++) {
        cover_slot *s = &A.covers[i];
        if (s->url[0] && !strcmp(s->url, w->url)) {
            s->pending = false;
            if (data && len) s->tex = tex_from_memory(data, len);
            if (!s->tex) {
                ms_log("cover: decode/fetch failed for %s (%zu bytes)", w->url, len);
                s->failed = true;
                s->failed_at = ms_ticks_ms();
            } else {
                s->failed = false;
                s->used = ms_ticks_ms();
            }
            break;
        }
    }
    free(w);
}

static void cover_request(const char *url) {
    if (!url || !url[0]) return;
    uint64_t now = ms_ticks_ms();
    int free_slot = -1;
    int lru_slot = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < COVER_CACHE; i++) {
        cover_slot *s = &A.covers[i];
        if (s->url[0] && !strcmp(s->url, url)) {
            if (s->pending || s->tex) return;
            // Retry failed covers after a 12s backoff.
            if (s->failed && now - s->failed_at < 12000) return;
            free_slot = i;
            break;
        }
        if (!s->url[0] && free_slot < 0) free_slot = i;
        if (s->url[0] && !s->pending && s->used < oldest) {
            oldest = s->used;
            lru_slot = i;
        }
    }
    if (free_slot < 0) {
        if (lru_slot < 0) return;
        free_slot = lru_slot;
        tex_free(A.covers[free_slot].tex);
        memset(&A.covers[free_slot], 0, sizeof A.covers[free_slot]);
    }
    cover_slot *s = &A.covers[free_slot];
    snprintf(s->url, sizeof s->url, "%s", url);
    s->used = now;
    s->pending = true;
    s->failed = false;
    struct cover_wait *w = calloc(1, sizeof *w);
    if (!w) { s->url[0] = 0; s->pending = false; return; }
    snprintf(w->url, sizeof w->url, "%s", url);
    api_image(url, cover_ready, w);
}

static void cover_draw(const char *url, float x, float y, float w, float h, float r,
                       uint32_t card_bg) {
    const ms_theme *th = theme();
    ms_tex *t = cover_lookup(url);
    if (t) {
        render_tex_cover(t, x, y, w, h, r, card_bg, 0xFFFFFFFFu);
        return;
    }
    uint32_t ph = th->light ? MS_RGBA(0xE2, 0xE6, 0xF0, 255) : MS_RGBA(0x23, 0x29, 0x38, 255);
    render_rrect(x, y, w, h, r, ph);
    ui_icon_film(x + w * 0.5f, y + h * 0.5f, 34.0f, th->text_muted);
    cover_request(url);
}

// ---- text input ----

#if defined(__SWITCH__)
static bool prompt_text(const char *title, const char *initial, char *out, size_t cap) {
    SwkbdConfig kbd;
    Result rc = swkbdCreate(&kbd, 0);
    if (R_FAILED(rc)) return false;
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, title ? title : "");
    if (initial && initial[0]) swkbdConfigSetInitialText(&kbd, initial);
    rc = swkbdShow(&kbd, out, cap);
    swkbdClose(&kbd);
    return R_SUCCEEDED(rc);
}
#else
static bool prompt_text(const char *title, const char *initial, char *out, size_t cap) {
    snprintf(out, cap, "%s", initial ? initial : "");
    size_t len = strlen(out);
    ms_log("prompt: %s", title);
    SDL_StartTextInput();
    bool done = false, ok = false;
    while (!done) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) { done = true; break; }
            if (ev.type == SDL_TEXTINPUT && len + strlen(ev.text.text) + 1 < cap) {
                strcat(out, ev.text.text);
                len = strlen(out);
            }
            if (ev.type == SDL_KEYDOWN) {
                if (ev.key.keysym.sym == SDLK_RETURN) { ok = done = true; }
                if (ev.key.keysym.sym == SDLK_ESCAPE) { done = true; }
                if (ev.key.keysym.sym == SDLK_BACKSPACE && len) {
                    int cnt = utf8_count(out);
                    len = (size_t)(utf8_at(out, cnt > 0 ? cnt - 1 : 0) - out);
                    out[len] = 0;
                }
            }
        }
        const ms_theme *th = theme();
        render_begin();
        ui_draw_backdrop(th, th->switch_blue);
        float px = 160, py = 150, pw = SCR_W - 320, ph = 320;
        ui_draw_panel(th, px, py, pw, ph, 24.0f, false, th->switch_blue, 0.5f);
        render_text(px + 36, py + 32, 28, title, th->text_primary);
        render_rrect(px + 36, py + 94, pw - 72, 68, 16.0f, th->pill_bg);
        render_rrect_border(px + 36, py + 94, pw - 72, 68, 16.0f, 2.0f, th->switch_blue);
        render_text_ellipsis(px + 54, py + 112, 26, out[0] ? out : " ", th->text_primary, pw - 108);
        float hx = px + 36;
        hx += ui_draw_hint(th, hx, py + 252, "Enter", "确认", th->switch_blue);
        ui_draw_hint(th, hx, py + 252, "Esc", "取消", th->switch_coral);
        render_end();
        SDL_Delay(16);
    }
    SDL_StopTextInput();
    return ok;
}
#endif

// ---- requests ----

struct feed_req {
    char mode[16];
    char channel[64];
    int serial;
    bool append;
};

static void feed_loaded(ms_feed *feed, const char *err, void *user) {
    struct feed_req *r = user;
    bool current = r->serial == A.serial && A.scr == SCR_FEED && !strcmp(r->mode, mode_id());
    if (!current || err) {
        if (err && current) toast("加载失败：%s", err);
        api_free_feed(feed);
        free(r);
        A.feed_more = false;
        return;
    }
    if (r->append && A.feed && A.feed->nshelves > 0 && feed && feed->nshelves > 0) {
        ms_shelf *dst = &A.feed->shelves[A.feed->nshelves - 1];
        ms_shelf *src = &feed->shelves[feed->nshelves - 1];
        int total = dst->nitems + src->nitems;
        ms_card *merged = realloc(dst->items, sizeof(ms_card) * (size_t)total);
        if (merged) {
            dst->items = merged;
            memcpy(dst->items + dst->nitems, src->items, sizeof(ms_card) * (size_t)src->nitems);
            dst->nitems = total;
            dst->has_more = src->has_more;
            snprintf(dst->cursor, sizeof dst->cursor, "%s", src->cursor);
            free(src->items);
            src->items = NULL;
            src->nitems = 0;
        }
    } else {
        free_feed();
        A.feed = feed;
        feed = NULL;
    }
    if (feed) api_free_feed(feed);
    free(r);
    A.feed_more = false;
    ms_log("feed: %d shelves", A.feed ? A.feed->nshelves : 0);
}

static void load_feed(bool append) {
    if (!A.feed && append) return;
    struct feed_req *r = calloc(1, sizeof *r);
    if (!r) return;
    snprintf(r->mode, sizeof r->mode, "%s", mode_id());
    snprintf(r->channel, sizeof r->channel, "%s", A.nchans ? A.chans[A.chan].id : "");
    r->serial = A.serial;
    r->append = append;
    A.feed_more = true;
    const char *cursor = "";
    if (append && A.feed && A.feed->shelves && A.feed->nshelves) {
        cursor = A.feed->shelves[A.feed->nshelves - 1].cursor;
    }
    if (native_mode()) native_feed(r->mode, r->channel, cursor, feed_loaded, r);
    else api_feed(r->mode, r->channel, cursor, feed_loaded, r);
}

struct detail_req {
    char mode[16];
    char id[128];
    int serial;
};

static void detail_loaded(ms_detail *d, const char *err, void *user) {
    struct detail_req *r = user;
    bool current = r->serial == A.serial && A.scr == SCR_DETAIL && !strcmp(r->mode, mode_id());
    if (!current || err) {
        if (err && current) toast("详情失败：%s", err);
        api_free_detail(d);
        free(r);
        return;
    }
    free_detail();
    A.detail = d;
    A.route = 0;
    A.ep = d->resume_episode_index;
    if (d->resume_route_id[0]) {
        for (int i = 0; i < d->nroutes; i++)
            if (!strcmp(d->routes[i].id, d->resume_route_id)) A.route = i;
    }
    if (d->nroutes > 0) {
        if (A.ep < 0 || A.ep >= d->routes[A.route].neps) A.ep = 0;
    } else {
        A.ep = 0;
    }
    free(r);
}

static void load_detail(const char *id, const char *extra) {
    struct detail_req *r = calloc(1, sizeof *r);
    if (!r) return;
    snprintf(r->mode, sizeof r->mode, "%s", mode_id());
    snprintf(r->id, sizeof r->id, "%s", id);
    r->serial = A.serial;
    if (native_mode()) native_detail(r->mode, r->id, extra, detail_loaded, r);
    else api_detail(r->mode, r->id, extra, detail_loaded, r);
}

static void save_playback_progress(void) {
    if (!A.play) return;
    int pos = (int)player_position();
    int dur = (int)player_duration();
    if (native_mode()) {
        if (A.play_card.id[0]) store_history_upsert(&A.play_card, pos, dur, A.play_ep);
    } else if (A.play->source[0]) {
        api_progress(A.play->source, A.play->id, A.play_route, A.play_ep, pos, dur);
    }
}

static void play_started(ms_play *p, const char *err, void *user) {
    (void)user;
    if (err) {
        toast("播放失败：%s", err);
        api_free_play(p);
        return;
    }
    free_play();
    A.play = p;
    A.scr = SCR_PLAY;
    A.serial++;
    A.overlay = true;
    A.overlay_until = ms_ticks_ms() + 4000;
    A.last_progress = ms_ticks_ms();
    player_set_volume(A.cfg.volume);
    if (!player_open(p)) {
        toast("%s", player_error());
    }
}

static void start_play(const ms_card *c, const char *route_id, int ep) {
    if (!c || !c->id[0]) return;
    A.play_card = *c;
    if (!A.play_card.cover[0] && A.detail_cover[0]) {
        snprintf(A.play_card.cover, sizeof A.play_card.cover, "%s", A.detail_cover);
    }
    snprintf(A.play_route, sizeof A.play_route, "%s", route_id ? route_id : "");
    A.play_ep = ep;
    toast("正在解析播放地址…");
    if (native_mode()) native_play(mode_id(), c->id, route_id, ep, play_started, NULL);
    else api_play(mode_id(), c->id, route_id, ep, play_started, NULL);
}

static void history_loaded(ms_card *items, int n, const char *err, void *user) {
    (void)user;
    free(A.hist);
    A.hist = items;
    A.nhist = n;
    A.hist_sel = 0;
    A.home_scroll_x = 0.0f;
    if (err && A.scr == SCR_HOME) toast("历史：%s", err);
}

static void refresh_history(void) {
    if (native_mode()) {
        ms_card *items = NULL;
        int n = store_history_load(&items, 20);
        history_loaded(items, n, NULL, NULL);
    } else {
        api_history(20, history_loaded, NULL);
    }
}

static void hits_loaded(ms_card *items, int n, const char *err, void *user) {
    (void)user;
    free_hits_only();
    A.hits = items;
    A.nhits = n;
    A.hit_sel = 0;
    if (err) toast("搜索：%s", err);
    else if (!n) toast("没有找到相关结果");
}

static void modes_loaded(ms_mode *modes, int n, const char *err, void *user) {
    (void)user;
    if (err) {
        toast("连接失败：%s", err);
        A.connecting = false;
        return;
    }
    A.nmodes = n > MAX_MODES ? MAX_MODES : n;
    memcpy(A.modes, modes, sizeof(ms_mode) * (size_t)A.nmodes);
    api_free_modes(modes);
    A.connecting = false;
    A.scr = SCR_HOME;
    A.serial++;
    A.mode = 0;
    for (int i = 0; i < A.nmodes; i++)
        if (A.cfg.last_mode[0] && !strcmp(A.modes[i].id, A.cfg.last_mode)) A.mode = i;
    A.rail = A.mode;
    A.rail_anim_y = 92.0f + (float)A.rail * 58.0f;
    A.home_focus = 0;
    A.site_pick = native_site_index();
    refresh_history();
    ms_log("modes: %d, core %s", A.nmodes, A.cfg.core);
}

static void channels_loaded(ms_channel *chs, int n, const char *err, void *user) {
    (void)user;
    if (err) toast("频道失败：%s", err);
    A.nchans = n > MAX_CHANNELS ? MAX_CHANNELS : n;
    if (chs && A.nchans > 0) memcpy(A.chans, chs, sizeof(ms_channel) * (size_t)A.nchans);
    free(chs);
    A.chan = 0;
    for (int i = 0; i < A.nchans; i++) {
        if (!strcmp(A.chans[i].id, "推荐") || !strcmp(A.chans[i].id, "featured")) {
            A.chan = i;
            break;
        }
    }
    A.scr = SCR_FEED;
    A.serial++;
    load_feed(false);
}

static void channels_load(const char *mode) {
    if (native_mode()) native_channels(mode, channels_loaded, NULL);
    else api_channels(mode, channels_loaded, NULL);
}

static void enter_mode(int idx) {
    if (idx < 0 || idx >= A.nmodes) return;
    A.mode = idx;
    snprintf(A.cfg.last_mode, sizeof A.cfg.last_mode, "%s", A.modes[idx].id);
    store_save(&A.cfg);
    free_feed();
    A.serial++;
    A.nchans = A.chan = 0;
    channels_load(A.modes[idx].id);
}

// ---- connect ----

static void on_native_load(const char *err, void *user) {
    (void)user;
    A.connecting = false;
    if (err) {
        toast("本机模式：%s", err);
        return;
    }
    A.site_pick = native_site_index();
    native_modes(modes_loaded, NULL);
}

static void on_site_switched(const char *err, void *user) {
    (void)user;
    A.connecting = false;
    if (err) {
        toast("切换站点失败：%s", err);
        return;
    }
    A.site_pick = native_site_index();
    toast("已切换到：%s", native_site_name(A.site_pick));
    free_feed();
    native_modes(modes_loaded, NULL);
}

static void probe_core(void) {
    A.connecting = true;
    if (native_mode()) {
        native_set_subscription(A.cfg.tvbox);
        native_load(on_native_load, NULL);
        return;
    }
    http_set_endpoint(A.cfg.core, A.cfg.token);
    api_health(NULL, NULL);
    api_modes(modes_loaded, NULL);
}

// ---- card & layout geometry ----

static bool card_vertical(const ms_card *c) {
    return !strcmp(c->aspect, "2:3") || !strcmp(c->aspect, "3:4") || !strcmp(c->aspect, "9:16") ||
           c->is_vertical;
}

static float card_width(const ms_card *c, float height) {
    if (card_vertical(c)) return height * 0.65f;
    return height * 1.56f;
}

static void draw_card(const ms_card *c, float x, float y, float w, float h, bool focus, uint32_t acc) {
    const ms_theme *th = theme();
    float lift = focus ? 4.0f : 0.0f;
    float cx = x - lift;
    float cy = y - lift;
    float cw = w + lift * 2.0f;
    float ch = h + lift * 2.0f;
    float cover_h = ch - 52.0f;
    float card_r = 14.0f;

    // 1. Card mat & Switch/Apple elevation shadow + focus ring (under the cover!).
    ui_draw_panel(th, cx, cy, cw, ch, card_r, focus, acc, A.pulse);

    // 2. Rounded aspect-cropped poster inside the card mat.
    float pad = 4.0f;
    float px = cx + pad;
    float py = cy + pad;
    float pw = cw - pad * 2.0f;
    float ph = cover_h - pad;
    uint32_t mat_bg = focus ? th->surface_hi : th->surface;
    cover_draw(c->cover, px, py, pw, ph, 10.0f, mat_bg);

    // 3. Subtle bottom scrim + badge / watch progress bar.
    if (c->badge[0]) {
        float bw = render_text_width(13, c->badge) + 16.0f;
        if (bw > pw - 12.0f) bw = pw - 12.0f;
        float bx = px + pw - bw - 6.0f;
        float by = py + 6.0f;
        render_rrect(bx, by, bw, 22.0f, 11.0f, MS_RGBA(0x0B, 0x0E, 0x15, 200));
        render_text_ellipsis(bx + 8.0f, by + 4.0f, 13, c->badge, MS_RGBA(0xFF, 0xFF, 0xFF, 255),
                             bw - 14.0f);
    }
    if (c->progress_sec > 0 && c->duration_sec > 0) {
        render_grad_v(px, py + ph - 32.0f, pw, 32.0f, MS_RGBA(0, 0, 0, 0), MS_RGBA(0, 0, 0, 190));
        float frac = (float)c->progress_sec / (float)c->duration_sec;
        if (frac < 0.04f) frac = 0.04f;
        if (frac > 1.0f) frac = 1.0f;
        render_rrect(px + 8.0f, py + ph - 11.0f, pw - 16.0f, 5.0f, 2.5f,
                     MS_RGBA(0xFF, 0xFF, 0xFF, 70));
        render_rrect(px + 8.0f, py + ph - 11.0f, (pw - 16.0f) * frac, 5.0f, 2.5f, acc);
    }

    // 4. Crisp title & subtitle inside lower card area.
    float ty = cy + cover_h + 6.0f;
    render_text_ellipsis(cx + 10.0f, ty, 16, c->title,
                         focus ? th->text_primary : th->text_secondary, cw - 20.0f);
    const char *sub = c->subtitle[0] ? c->subtitle : c->author;
    if (sub[0]) {
        render_text_ellipsis(cx + 10.0f, ty + 22.0f, 13, sub, th->text_muted, cw - 20.0f);
    }
}

// ---- shared chrome: floating Apple/Switch sidebar + footer ----

static void draw_rail(void) {
    const ms_theme *th = theme();
    float rx = 14.0f, ry = 14.0f, rw = RAIL_W - 24.0f, rh = SCR_H - 74.0f;
    render_shadow(rx, ry, rw, rh, 20.0f, 10.0f, th->shadow);
    render_rrect(rx, ry, rw, rh, 20.0f, th->sidebar_bg);
    render_rrect_border(rx, ry, rw, rh, 20.0f, 1.0f, th->border_glass);

    // Brand crest at top of sidebar.
    render_circle(rx + 28.0f, ry + 32.0f, 11.0f, th->switch_blue);
    render_circle(rx + 42.0f, ry + 32.0f, 11.0f, th->switch_coral);
    render_text(rx + 60.0f, ry + 22.0f, 18, "Switch", th->text_primary);
    render_line(rx + 14.0f, ry + 58.0f, rx + rw - 14.0f, ry + 58.0f, 1.0f, th->border_subtle);

    float target_y = 84.0f + (float)A.rail * 56.0f;
    A.rail_anim_y = ui_lerp(A.rail_anim_y, target_y, 0.28f);

    bool rail_focused = (A.scr == SCR_HOME && A.home_focus == 0);
    float y = 84.0f;
    for (int i = 0; i < A.nmodes; i++) {
        bool cur_mode = (i == A.mode);
        bool sel = (i == A.rail);
        uint32_t acc = accent_of(i);
        if (sel) {
            float hy = A.rail_anim_y;
            uint32_t pill = rail_focused ? th->surface_hi : th->pill_bg;
            render_rrect(rx + 10.0f, hy, rw - 20.0f, 46.0f, 13.0f, pill);
            if (rail_focused) {
                render_rrect_border(rx + 10.0f, hy, rw - 20.0f, 46.0f, 13.0f, 2.0f, acc);
            }
        }
        if (cur_mode) {
            render_rrect(rx + 12.0f, y + 10.0f, 4.0f, 26.0f, 2.0f, acc);
        }
        uint32_t fg = sel ? (rail_focused ? th->text_primary : acc) : th->text_secondary;
        uint32_t icon_c = (sel || cur_mode) ? acc : th->text_muted;
        ui_icon_mode(rx + 32.0f, y + 23.0f, 20.0f, A.modes[i].id, icon_c);
        const char *lbl = A.modes[i].label[0] ? A.modes[i].label : A.modes[i].name;
        render_text_ellipsis(rx + 50.0f, y + 13.0f, 18, lbl, fg, rw - 62.0f);
        y += 56.0f;
    }

    // Bottom quick actions inside sidebar.
    float by = ry + rh - 96.0f;
    render_line(rx + 14.0f, by - 10.0f, rx + rw - 14.0f, by - 10.0f, 1.0f, th->border_subtle);
    render_rrect(rx + 12.0f, by, rw - 24.0f, 36.0f, 11.0f, th->pill_bg);
    ui_icon_search(rx + 30.0f, by + 18.0f, 16.0f, th->text_secondary);
    render_text(rx + 46.0f, by + 9.0f, 15, "搜索 (Y)", th->text_secondary);

    render_rrect(rx + 12.0f, by + 44.0f, rw - 24.0f, 36.0f, 11.0f, th->pill_bg);
    ui_icon_gear(rx + 30.0f, by + 62.0f, 16.0f, th->text_secondary);
    render_text(rx + 46.0f, by + 53.0f, 15, "设置 (+)", th->text_secondary);
}

static void draw_footer(void) {
    const ms_theme *th = theme();
    uint32_t acc = accent_of(A.mode);
    float fy = SCR_H - 46.0f;
    render_line(20.0f, fy - 4.0f, SCR_W - 20.0f, fy - 4.0f, 1.0f, th->border_subtle);
    float x = 24.0f;
    switch (A.scr) {
    case SCR_CONNECT:
        x += ui_draw_hint(th, x, fy + 6.0f, "A", "确认/连接", th->switch_blue);
        x += ui_draw_hint(th, x, fy + 6.0f, "L/R", "切换模式", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "X", native_mode() ? "改订阅" : "改地址", 0);
        if (!native_mode()) x += ui_draw_hint(th, x, fy + 6.0f, "Y", "改令牌", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "-", "浅/深色", 0);
        if (A.nmodes > 0) ui_draw_hint(th, x, fy + 6.0f, "B", "返回首页", th->switch_coral);
        break;
    case SCR_HOME:
        x += ui_draw_hint(th, x, fy + 6.0f, "A", A.home_focus ? "打开详情" : "进入频道", acc);
        if (A.nhist > 0) x += ui_draw_hint(th, x, fy + 6.0f, "→", "继续观看", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "Y", "搜索", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "+", "设置", 0);
        ui_draw_hint(th, x, fy + 6.0f, "-", "主题", 0);
        break;
    case SCR_FEED:
        x += ui_draw_hint(th, x, fy + 6.0f, "A", "查看详情", acc);
        x += ui_draw_hint(th, x, fy + 6.0f, "L/R", "切频道", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "X", "刷新", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "Y", "搜索", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "+", "设置", 0);
        ui_draw_hint(th, x, fy + 6.0f, "B", "返回", th->switch_coral);
        break;
    case SCR_DETAIL:
        x += ui_draw_hint(th, x, fy + 6.0f, "A", "立即播放", acc);
        x += ui_draw_hint(th, x, fy + 6.0f, "L/R", "切线路", 0);
        x += ui_draw_hint(th, x, fy + 6.0f, "+", "设置", 0);
        ui_draw_hint(th, x, fy + 6.0f, "B", "返回", th->switch_coral);
        break;
    case SCR_SEARCH:
        x += ui_draw_hint(th, x, fy + 6.0f, "A", "打开详情", acc);
        x += ui_draw_hint(th, x, fy + 6.0f, "Y", "重新搜索", 0);
        ui_draw_hint(th, x, fy + 6.0f, "B", "返回", th->switch_coral);
        break;
    case SCR_PLAY:
        break;
    }
}

// ---- screens ----

static void draw_home(void) {
    const ms_theme *th = theme();
    uint32_t acc = accent_of(A.mode);
    ui_draw_backdrop(th, acc);
    ui_draw_status_bar(th, native_mode(), native_site_name(native_site_index()), A.cfg.volume,
                       A.nmodes > 0);

    float cx = RAIL_W + 16.0f;
    float cw = SCR_W - cx - 24.0f;

    // Apple TV+ style Hero Header card.
    ui_draw_panel(th, cx, 62.0f, cw, 146.0f, 22.0f, false, acc, A.pulse);
    render_rrect(cx + 1.0f, 63.0f, cw - 2.0f, 144.0f, 21.0f,
                 ms_rgba_alpha(acc, th->light ? 16 : 24));
    render_text(cx + 28.0f, 84.0f, 36, "MyDouyin · Switch", th->text_primary);
    char sub[256];
    if (A.connecting) {
        snprintf(sub, sizeof sub, "正在连接数据源…");
    } else if (native_mode()) {
        snprintf(sub, sizeof sub, "本机模式已就绪 · 当前片源：%s（按 + 可切换站点或主题）",
                 native_site_name(native_site_index())[0] ? native_site_name(native_site_index())
                                                          : "TVBox 订阅");
    } else {
        snprintf(sub, sizeof sub, "网络核心已连接 · %s", http_base());
    }
    render_text_ellipsis(cx + 30.0f, 134.0f, 18, sub, th->text_secondary, cw - 280.0f);

    // Quick badge pill on right side of hero.
    const char *mode_lbl = (A.mode >= 0 && A.mode < A.nmodes)
                               ? (A.modes[A.mode].label[0] ? A.modes[A.mode].label : A.modes[A.mode].name)
                               : "影视";
    char enter_lbl[64];
    snprintf(enter_lbl, sizeof enter_lbl, "进入「%s」", mode_lbl);
    ui_draw_pill(th, cx + cw - 196.0f, 112.0f, 168.0f, 44.0f, enter_lbl, 16, true,
                 A.home_focus == 0, acc);

    // Continue watching section.
    render_text(cx + 4.0f, 228.0f, 22, "继续观看", th->text_primary);
    if (A.nhist > 0) {
        char cnt_buf[32];
        snprintf(cnt_buf, sizeof cnt_buf, "%d / %d", A.hist_sel + 1, A.nhist);
        render_text_right(SCR_W - 28.0f, 232.0f, 15, cnt_buf, th->text_muted);
    }

    if (!A.nhist) {
        ui_draw_panel(th, cx, 268.0f, cw, 168.0f, 18.0f, false, acc, A.pulse);
        ui_icon_film(cx + 56.0f, 352.0f, 38.0f, th->text_muted);
        render_text(cx + 96.0f, 326.0f, 20, "还没有观看记录", th->text_primary);
        render_text(cx + 96.0f, 358.0f, 16, "在左侧选择模式按 A 进入浏览，播放后这里会自动记录进度",
                    th->text_secondary);
        return;
    }

    float row_y = 266.0f;
    float row_h = 228.0f;
    float card_w = card_vertical(&A.hist[0]) ? row_h * 0.65f : row_h * 1.48f;
    float step = card_w + 18.0f;
    float target_x = 0.0f;
    int vis = (int)((cw - 16.0f) / step);
    if (vis < 1) vis = 1;
    if (A.hist_sel >= vis) target_x = (float)(A.hist_sel - vis + 1) * step;
    A.home_scroll_x = ui_lerp(A.home_scroll_x, target_x, 0.25f);

    render_scissor(cx - 8.0f, row_y - 12.0f, cw + 16.0f, row_h + 32.0f);
    for (int i = 0; i < A.nhist; i++) {
        float x = cx + (float)i * step - A.home_scroll_x;
        if (x + card_w < cx - 32.0f || x > SCR_W + 32.0f) continue;
        float w = card_width(&A.hist[i], row_h);
        draw_card(&A.hist[i], x, row_y, w, row_h, A.home_focus == 1 && i == A.hist_sel, acc);
    }
    render_scissor_off();

    // Spotlight info bar for selected history item.
    const ms_card *sel = &A.hist[A.hist_sel];
    ui_draw_panel(th, cx, 522.0f, cw, 118.0f, 18.0f, false, acc, A.pulse);
    render_text_ellipsis(cx + 24.0f, 540.0f, 22, sel->title, th->text_primary, cw - 240.0f);
    char info[128];
    if (sel->episode > 0 && sel->duration_sec > 0) {
        snprintf(info, sizeof info, "第 %d 集 · 已播 %02d:%02d / %02d:%02d", sel->episode,
                 sel->progress_sec / 60, sel->progress_sec % 60, sel->duration_sec / 60,
                 sel->duration_sec % 60);
    } else if (sel->subtitle[0]) {
        snprintf(info, sizeof info, "%s", sel->subtitle);
    } else {
        snprintf(info, sizeof info, "按 A 查看详情或继续播放");
    }
    render_text_ellipsis(cx + 24.0f, 574.0f, 16, info, th->text_secondary, cw - 240.0f);
    if (sel->progress_sec > 0 && sel->duration_sec > 0) {
        float frac = (float)sel->progress_sec / (float)sel->duration_sec;
        if (frac > 1.0f) frac = 1.0f;
        render_rrect(cx + 24.0f, 610.0f, 380.0f, 6.0f, 3.0f, th->pill_bg);
        render_rrect(cx + 24.0f, 610.0f, 380.0f * frac, 6.0f, 3.0f, acc);
    }
    ui_draw_pill(th, cx + cw - 178.0f, 558.0f, 152.0f, 42.0f, "继续播放", 16,
                 A.home_focus == 1, A.home_focus == 1, acc);
}

static void draw_feed(void) {
    const ms_theme *th = theme();
    uint32_t acc = accent_of(A.mode);
    ui_draw_backdrop(th, acc);
    ui_draw_status_bar(th, native_mode(), native_site_name(native_site_index()), A.cfg.volume,
                       A.nmodes > 0);

    float cx = RAIL_W + 16.0f;
    float cw = SCR_W - cx - 24.0f;

    // Header bar with Apple segmented channel pills.
    ui_draw_panel(th, cx, 56.0f, cw, 56.0f, 18.0f, false, acc, A.pulse);
    const char *mname = A.modes[A.mode].label[0] ? A.modes[A.mode].label : A.modes[A.mode].name;
    render_text(cx + 20.0f, 70.0f, 24, mname, th->text_primary);

    // Horizontally scrolling channel tabs inside header.
    float tx_start = cx + 146.0f;
    float tx_end = cx + cw - (A.feed_more ? 110.0f : 20.0f);
    int first_chan = 0;
    if (A.nchans > 0) {
        float sum = 0.0f;
        for (int i = A.chan; i >= 0; i--) {
            float w = render_text_width(16, A.chans[i].title) + 28.0f;
            if (sum + w > (tx_end - tx_start) * 0.72f && i < A.chan) {
                first_chan = i + 1;
                break;
            }
            sum += w + 8.0f;
        }
    }
    render_scissor(tx_start, 60.0f, tx_end - tx_start, 48.0f);
    float tx = tx_start;
    for (int i = first_chan; i < A.nchans && tx < tx_end; i++) {
        float pw = render_text_width(16, A.chans[i].title) + 26.0f;
        ui_draw_pill(th, tx, 67.0f, pw, 34.0f, A.chans[i].title, 16, i == A.chan, false, acc);
        tx += pw + 8.0f;
    }
    render_scissor_off();
    if (A.feed_more) {
        render_text_right(cx + cw - 18.0f, 74.0f, 15, "加载中…", acc);
    }

    if (!A.feed) {
        ui_draw_panel(th, cx, 134.0f, cw, 490.0f, 20.0f, false, acc, A.pulse);
        render_text_center(cx + cw * 0.5f, 355.0f, 24, "正在加载精彩内容…", th->text_secondary);
        return;
    }

    // Compute vertical shelf positions and smooth scroll offset.
    float shelf_h = 266.0f;
    float shelf_gap = 20.0f;
    float shelf_step = shelf_h + shelf_gap;
    float content_top = 128.0f;
    float content_h = SCR_H - 54.0f - content_top;

    // Count visible shelves up to A.shelf so scroll keeps focused shelf cleanly framed.
    int vis_idx = 0;
    for (int s = 0; s < A.shelf && s < A.feed->nshelves; s++) {
        if (A.feed->shelves[s].nitems > 0) vis_idx++;
    }
    float target_y = (float)vis_idx * shelf_step - 20.0f;
    if (target_y < 0.0f) target_y = 0.0f;
    if (vis_idx == 0) target_y = 0.0f;
    A.feed_scroll_y = ui_lerp(A.feed_scroll_y, target_y, 0.24f);

    render_scissor(cx - 10.0f, content_top - 4.0f, cw + 20.0f, content_h + 4.0f);
    float sy = content_top - A.feed_scroll_y;
    for (int s = 0; s < A.feed->nshelves; s++) {
        ms_shelf *sh = &A.feed->shelves[s];
        if (!sh->nitems) continue;
        if (sy + shelf_h >= content_top - 40.0f && sy <= SCR_H) {
            bool sel_shelf = (s == A.shelf);
            render_text(cx + 4.0f, sy + 2.0f, 21, sh->title,
                        sel_shelf ? acc : th->text_primary);
            char count_str[32];
            if (sel_shelf) snprintf(count_str, sizeof count_str, "%d / %d", A.item + 1, sh->nitems);
            else snprintf(count_str, sizeof count_str, "%d 项", sh->nitems);
            render_text_right(cx + cw - 4.0f, sy + 6.0f, 14, count_str, th->text_muted);

            float row_y = sy + 36.0f;
            float row_h = 224.0f;
            float card_w = card_width(&sh->items[0], row_h);
            float step = card_w + 18.0f;
            int vis_cards = (int)((cw - 12.0f) / step);
            if (vis_cards < 1) vis_cards = 1;

            float target_sx = 0.0f;
            if (sel_shelf && A.item >= vis_cards) {
                target_sx = (float)(A.item - vis_cards + 1) * step;
            }
            if (s < 16) A.shelf_scroll_x[s] = ui_lerp(A.shelf_scroll_x[s], target_sx, 0.25f);
            float sx = (s < 16) ? A.shelf_scroll_x[s] : target_sx;

            for (int i = 0; i < sh->nitems; i++) {
                float card_x = cx + (float)i * step - sx;
                if (card_x + card_w < cx - 32.0f || card_x > SCR_W + 32.0f) continue;
                float w = card_width(&sh->items[i], row_h);
                draw_card(&sh->items[i], card_x, row_y, w, row_h, sel_shelf && i == A.item, acc);
            }
        }
        sy += shelf_step;
    }
    render_scissor_off();
}

static void draw_detail(void) {
    const ms_theme *th = theme();
    uint32_t acc = accent_of(A.mode);
    ui_draw_backdrop(th, acc);
    ui_draw_status_bar(th, native_mode(), native_site_name(native_site_index()), A.cfg.volume,
                       A.nmodes > 0);

    float cx = RAIL_W + 16.0f;
    float cw = SCR_W - cx - 24.0f;
    if (!A.detail) {
        ui_draw_panel(th, cx, 62.0f, cw, 590.0f, 22.0f, false, acc, A.pulse);
        render_text_center(cx + cw * 0.5f, 340.0f, 24, "正在加载影片详情…", th->text_secondary);
        return;
    }

    const ms_detail *d = A.detail;
    // Top showcase card.
    ui_draw_panel(th, cx, 56.0f, cw, 336.0f, 22.0f, false, acc, A.pulse);
    float poster_x = cx + 22.0f, poster_y = 74.0f, poster_w = 204.0f, poster_h = 298.0f;
    render_shadow(poster_x, poster_y, poster_w, poster_h, 14.0f, 10.0f, th->shadow);
    cover_draw(d->card.cover[0] ? d->card.cover : A.detail_cover, poster_x, poster_y, poster_w,
               poster_h, 14.0f, th->surface);
    render_rrect_border(poster_x, poster_y, poster_w, poster_h, 14.0f, 1.0f, th->border_glass);

    float tx = poster_x + poster_w + 26.0f;
    float tw = cx + cw - tx - 24.0f;
    int tlines = render_text_wrap(tx, 76.0f, 30, d->card.title, th->text_primary, tw, 2);
    float y = 76.0f + (float)tlines * render_line_height(30) + 6.0f;

    // Metadata pills (Year / Area / Subtitle / Tags).
    float px = tx;
    const char *pills[4] = {
        d->year[0] ? d->year : NULL,
        d->area[0] ? d->area : NULL,
        d->card.subtitle[0] ? d->card.subtitle : NULL,
        d->tags[0] ? d->tags : NULL,
    };
    for (int i = 0; i < 4; i++) {
        if (!pills[i] || !pills[i][0]) continue;
        float pw = render_text_width(14, pills[i]) + 20.0f;
        if (pw > tw * 0.55f) pw = tw * 0.55f;
        if (px + pw > tx + tw) break;
        render_rrect(px, y, pw, 26.0f, 13.0f, th->pill_bg);
        render_text_ellipsis(px + 10.0f, y + 5.0f, 14, pills[i], th->text_secondary, pw - 18.0f);
        px += pw + 8.0f;
    }
    y += 36.0f;

    if (d->actors[0]) {
        render_text_ellipsis(tx, y, 16, d->actors, th->text_muted, tw);
        y += 26.0f;
    }
    if (d->description[0]) {
        int max_desc_lines = (int)((378.0f - y) / render_line_height(16));
        if (max_desc_lines < 1) max_desc_lines = 1;
        if (max_desc_lines > 4) max_desc_lines = 4;
        render_text_wrap(tx, y + 4.0f, 16, d->description, th->text_secondary, tw, max_desc_lines);
    }

    // Bottom routes & scrollable episode grid panel.
    float py = 408.0f;
    float ph = SCR_H - 54.0f - py;
    ui_draw_panel(th, cx, py, cw, ph, 22.0f, false, acc, A.pulse);

    float ey = py + 18.0f;
    if (d->nroutes > 0) {
        float rx = cx + 20.0f;
        render_text(rx, ey + 6.0f, 16, "播放线路", th->text_muted);
        rx += 78.0f;
        for (int i = 0; i < d->nroutes && rx < cx + cw - 120.0f; i++) {
            float rw = render_text_width(15, d->routes[i].name) + 26.0f;
            ui_draw_pill(th, rx, ey, rw, 32.0f, d->routes[i].name, 15, i == A.route, false, acc);
            rx += rw + 8.0f;
        }
        ey += 44.0f;
    }

    const ms_route *rt = d->nroutes ? &d->routes[A.route] : NULL;
    if (!rt || !rt->neps) {
        ui_draw_pill(th, cx + 20.0f, ey + 8.0f, 180.0f, 44.0f, "▶ 立即播放", 17, true, true, acc);
        return;
    }

    int cols = 6;
    float gap = 10.0f;
    float grid_x = cx + 20.0f;
    float grid_w = cw - 40.0f;
    float ep_w = (grid_w - gap * (float)(cols - 1)) / (float)cols;
    float ep_h = 44.0f;
    int vis_rows = (int)((py + ph - 14.0f - ey) / (ep_h + gap));
    if (vis_rows < 1) vis_rows = 1;
    int cur_row = A.ep / cols;
    if (cur_row < A.detail_ep_scroll) A.detail_ep_scroll = cur_row;
    if (cur_row >= A.detail_ep_scroll + vis_rows) A.detail_ep_scroll = cur_row - vis_rows + 1;

    char ep_stat[32];
    snprintf(ep_stat, sizeof ep_stat, "共 %d 集", rt->neps);
    render_text_right(cx + cw - 24.0f, py + 22.0f, 14, ep_stat, th->text_muted);

    render_scissor(grid_x - 4.0f, ey - 4.0f, grid_w + 8.0f, py + ph - 10.0f - ey);
    int start_idx = A.detail_ep_scroll * cols;
    int end_idx = start_idx + (vis_rows + 1) * cols;
    if (end_idx > rt->neps) end_idx = rt->neps;
    for (int i = start_idx; i < end_idx; i++) {
        int r = (i / cols) - A.detail_ep_scroll;
        int c = i % cols;
        float ex = grid_x + (float)c * (ep_w + gap);
        float epy = ey + (float)r * (ep_h + gap);
        bool sel = (i == A.ep);

        char full[96];
        if (rt->eps[i].title[0]) snprintf(full, sizeof full, "%s", rt->eps[i].title);
        else snprintf(full, sizeof full, "第 %d 集", rt->eps[i].index + 1);

        if (sel) {
            render_rrect(ex, epy, ep_w, ep_h, 12.0f, acc);
            render_rrect_border(ex - 2.0f, epy - 2.0f, ep_w + 4.0f, ep_h + 4.0f, 14.0f, 2.0f,
                                MS_RGBA(0xFF, 0xFF, 0xFF, 200));
            render_text_ellipsis(ex + 12.0f, epy + 12.0f, 16, full, MS_RGBA(0xFF, 0xFF, 0xFF, 255),
                                 ep_w - 24.0f);
        } else {
            render_rrect(ex, epy, ep_w, ep_h, 12.0f, th->pill_bg);
            render_rrect_border(ex, epy, ep_w, ep_h, 12.0f, 1.0f, th->border_subtle);
            render_text_ellipsis(ex + 12.0f, epy + 12.0f, 16, full, th->text_secondary,
                                 ep_w - 24.0f);
        }
    }
    render_scissor_off();
}

static void draw_player(void) {
    const ms_theme *th = theme();
    uint32_t acc = accent_of(A.mode);
    render_rect(0, 0, SCR_W, SCR_H, MS_RGBA(0, 0, 0, 255));
    player_render(0, 0, SCR_W, SCR_H);

    uint64_t now = ms_ticks_ms();
    if (now >= A.overlay_until && !player_paused()) A.overlay = false;
    if (!A.overlay) return;

    // Top translucent Apple TV+ title pill.
    const char *title = A.play ? A.play->title : "";
    if (title[0]) {
        render_grad_v(0, 0, SCR_W, 110, MS_RGBA(0, 0, 0, 180), MS_RGBA(0, 0, 0, 0));
        render_rrect(36.0f, 22.0f, SCR_W - 72.0f, 52.0f, 18.0f, MS_RGBA(0x12, 0x15, 0x1E, 195));
        render_rrect_border(36.0f, 22.0f, SCR_W - 72.0f, 52.0f, 18.0f, 1.0f,
                            MS_RGBA(0xFF, 0xFF, 0xFF, 32));
        render_text_ellipsis(58.0f, 35.0f, 22, title, MS_RGBA(0xFF, 0xFF, 0xFF, 255),
                             SCR_W - 280.0f);
        int vw = player_video_width(), vh = player_video_height();
        if (vw > 0 && vh > 0) {
            char res[32];
            snprintf(res, sizeof res, "%dx%d", vw, vh);
            render_rrect(SCR_W - 178.0f, 34.0f, 120.0f, 28.0f, 14.0f, MS_RGBA(0xFF, 0xFF, 0xFF, 28));
            render_text_center(SCR_W - 118.0f, 40.0f, 14, res, MS_RGBA(0xE8, 0xEE, 0xF8, 255));
        }
    }

    // Bottom floating Apple frosted HUD capsule.
    render_grad_v(0, SCR_H - 186, SCR_W, 186, MS_RGBA(0, 0, 0, 0), MS_RGBA(0, 0, 0, 210));
    float hx = 44.0f, hy = SCR_H - 138.0f, hw = SCR_W - 88.0f, hh = 114.0f;
    render_rrect(hx, hy, hw, hh, 22.0f, MS_RGBA(0x14, 0x18, 0x22, 215));
    render_rrect_border(hx, hy, hw, hh, 22.0f, 1.0f, MS_RGBA(0xFF, 0xFF, 0xFF, 36));

    // Play / Pause circle button.
    bool paused = player_paused();
    render_circle(hx + 40.0f, hy + 34.0f, 18.0f, acc);
    if (paused) ui_icon_play(hx + 41.0f, hy + 34.0f, 18.0f, MS_RGBA(0xFF, 0xFF, 0xFF, 255));
    else ui_icon_pause(hx + 40.0f, hy + 34.0f, 18.0f, MS_RGBA(0xFF, 0xFF, 0xFF, 255));

    double pos = player_position(), dur = player_duration();
    char tbuf[64];
    if (dur > 0) {
        snprintf(tbuf, sizeof tbuf, "%02d:%02d / %02d:%02d", (int)pos / 60, (int)pos % 60,
                 (int)dur / 60, (int)dur % 60);
    } else {
        snprintf(tbuf, sizeof tbuf, "%02d:%02d · 直播/流式", (int)pos / 60, (int)pos % 60);
    }
    render_text(hx + 72.0f, hy + 22.0f, 19, tbuf, MS_RGBA(0xFF, 0xFF, 0xFF, 255));

    char stat_buf[48];
    snprintf(stat_buf, sizeof stat_buf, "%s · 音量 %d%%", paused ? "已暂停" : "播放中",
             A.cfg.volume);
    render_text_right(hx + hw - 24.0f, hy + 24.0f, 16, stat_buf, MS_RGBA(0xC8, 0xD0, 0xDE, 255));

    // Progress bar with scrubber knob.
    float bx = hx + 24.0f, bw = hw - 48.0f, by = hy + 62.0f;
    render_rrect(bx, by, bw, 7.0f, 3.5f, MS_RGBA(0xFF, 0xFF, 0xFF, 48));
    if (dur > 0) {
        float frac = (float)(pos / dur);
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        float fill_w = bw * frac;
        if (fill_w > 0.0f) render_rrect(bx, by, fill_w, 7.0f, 3.5f, acc);
        render_circle(bx + fill_w, by + 3.5f, 7.0f, MS_RGBA(0xFF, 0xFF, 0xFF, 255));
    }

    // Concise control hints inside bottom edge of capsule.
    float kx = hx + 24.0f;
    float ky = hy + 78.0f;
    kx += ui_draw_hint(th, kx, ky, "A", paused ? "继续" : "暂停", acc);
    kx += ui_draw_hint(th, kx, ky, "ZL/ZR", "快退/快进", 0);
    kx += ui_draw_hint(th, kx, ky, "L/R", "上/下一集", 0);
    kx += ui_draw_hint(th, kx, ky, "X/Y", "音量-/+", 0);
    ui_draw_hint(th, kx, ky, "B", "退出", th->switch_coral);
}

static int search_cols(void) {
    if (!A.nhits) return 5;
    return card_vertical(&A.hits[0]) ? 6 : 4;
}

static void draw_search(void) {
    const ms_theme *th = theme();
    uint32_t acc = accent_of(A.mode);
    ui_draw_backdrop(th, acc);
    ui_draw_status_bar(th, native_mode(), native_site_name(native_site_index()), A.cfg.volume,
                       A.nmodes > 0);

    float cx = RAIL_W + 16.0f;
    float cw = SCR_W - cx - 24.0f;

    ui_draw_panel(th, cx, 56.0f, cw, 56.0f, 18.0f, false, acc, A.pulse);
    ui_icon_search(cx + 28.0f, 84.0f, 20.0f, acc);
    char head[200];
    snprintf(head, sizeof head, "搜索：%s", A.query);
    render_text_ellipsis(cx + 50.0f, 71.0f, 22, head, th->text_primary, cw - 200.0f);
    char cnt[32];
    snprintf(cnt, sizeof cnt, "共 %d 条", A.nhits);
    render_text_right(cx + cw - 20.0f, 75.0f, 16, cnt, th->text_muted);

    if (!A.nhits) {
        ui_draw_panel(th, cx, 134.0f, cw, 500.0f, 20.0f, false, acc, A.pulse);
        render_text_center(cx + cw * 0.5f, 360.0f, 22, "没有找到匹配内容 · 按 Y 换个关键词",
                           th->text_secondary);
        return;
    }

    int cols = search_cols();
    float gap = 16.0f;
    float card_w = (cw - gap * (float)(cols - 1)) / (float)cols;
    float card_h = card_vertical(&A.hits[0]) ? (card_w / 0.65f) : (card_w / 1.56f + 46.0f);
    if (card_h > 250.0f) card_h = 250.0f;
    float row_step = card_h + 18.0f;
    float content_top = 128.0f;
    float content_h = SCR_H - 54.0f - content_top;
    int vis_rows = (int)(content_h / row_step);
    if (vis_rows < 1) vis_rows = 1;
    int cur_row = A.hit_sel / cols;
    if (cur_row < A.hit_scroll_row) A.hit_scroll_row = cur_row;
    if (cur_row >= A.hit_scroll_row + vis_rows) A.hit_scroll_row = cur_row - vis_rows + 1;

    render_scissor(cx - 10.0f, content_top - 6.0f, cw + 20.0f, content_h + 6.0f);
    for (int i = A.hit_scroll_row * cols; i < A.nhits; i++) {
        int r = (i / cols) - A.hit_scroll_row;
        if (r > vis_rows) break;
        int c = i % cols;
        float x = cx + (float)c * (card_w + gap);
        float y = content_top + (float)r * row_step;
        draw_card(&A.hits[i], x, y, card_w, card_h, i == A.hit_sel, acc);
    }
    render_scissor_off();
}

static void draw_connect(void) {
    const ms_theme *th = theme();
    uint32_t acc = native_mode() ? th->apple_green : th->switch_blue;
    ui_draw_backdrop(th, acc);
    ui_draw_status_bar(th, native_mode(), native_site_name(native_site_index()), A.cfg.volume,
                       A.nmodes > 0);

    float px = 150.0f, py = 54.0f, pw = SCR_W - 300.0f, ph = SCR_H - 116.0f;
    ui_draw_panel(th, px, py, pw, ph, 24.0f, false, acc, A.pulse);

    // Header + Apple Segmented Mode Toggle.
    render_text(px + 34.0f, py + 24.0f, 30, "MySwitch 设置与连接", th->text_primary);
    float seg_x = px + pw - 394.0f, seg_y = py + 22.0f, seg_w = 360.0f, seg_h = 38.0f;
    render_rrect(seg_x, seg_y, seg_w, seg_h, 19.0f, th->pill_bg);
    ui_draw_pill(th, seg_x + 3.0f, seg_y + 3.0f, 175.0f, 32.0f, "本机模式 (TVBox)", 15,
                 native_mode(), false, th->apple_green);
    ui_draw_pill(th, seg_x + 182.0f, seg_y + 3.0f, 175.0f, 32.0f, "网络核心 (Core)", 15,
                 !native_mode(), false, th->switch_blue);

    render_line(px + 32.0f, py + 76.0f, px + pw - 32.0f, py + 76.0f, 1.0f, th->border_subtle);

    float rx = px + 34.0f, rw = pw - 68.0f, ry = py + 92.0f, rh = 58.0f, gap = 10.0f;

    for (int row = 0; row < 6; row++) {
        float y = ry + (float)row * (rh + gap);
        bool sel = (row == A.set_row);
        if (row == 2) {
            // Primary action button.
            const char *cta = A.connecting ? "正在连接…"
                                           : (native_mode() ? "加载订阅并进入" : "连接核心并进入");
            ui_draw_pill(th, rx, y + 4.0f, rw, 48.0f, cta, 19, true, sel, acc);
            continue;
        }
        render_rrect(rx, y, rw, rh, 14.0f, sel ? th->surface_hi : th->pill_bg);
        if (sel) render_rrect_border(rx - 1.5f, y - 1.5f, rw + 3.0f, rh + 3.0f, 15.5f, 2.5f, acc);
        else render_rrect_border(rx, y, rw, rh, 14.0f, 1.0f, th->border_subtle);

        const char *k = "";
        char v[512] = "";
        if (native_mode() && row == 0) {
            k = "TVBox 订阅地址";
            snprintf(v, sizeof v, "%s", A.cfg.tvbox[0] ? A.cfg.tvbox : "未设置（按 A 输入）");
        } else if (native_mode() && row == 1) {
            k = "当前站点（←/→ 切换）";
            int n = native_site_count();
            if (n > 0) snprintf(v, sizeof v, "< %d / %d · %s >", A.site_pick + 1, n,
                                native_site_name(A.site_pick));
            else snprintf(v, sizeof v, "加载订阅后可选");
        } else if (!native_mode() && row == 0) {
            k = "网络核心地址";
            snprintf(v, sizeof v, "%s", A.cfg.core[0] ? A.cfg.core : "http://192.168.1.21:8090");
        } else if (!native_mode() && row == 1) {
            k = "API 令牌 (Token)";
            snprintf(v, sizeof v, "%s", A.cfg.token[0] ? "••••••••（已设置，按 A 修改）" : "未设置");
        } else if (row == 3) {
            k = "默认音量（←/→ 调节）";
            snprintf(v, sizeof v, "%d%%", A.cfg.volume);
            // Visual Apple slider bar.
            float sx = rx + rw - 280.0f, sw = 180.0f, sy = y + 26.0f;
            render_rrect(sx, sy, sw, 6.0f, 3.0f, th->bg_bot);
            render_rrect(sx, sy, sw * ((float)A.cfg.volume / 100.0f), 6.0f, 3.0f, acc);
            render_circle(sx + sw * ((float)A.cfg.volume / 100.0f), sy + 3.0f, 8.0f,
                          MS_RGBA(0xFF, 0xFF, 0xFF, 255));
        } else if (row == 4) {
            k = "快进/快退步长（←/→）";
            snprintf(v, sizeof v, "< %d 秒 >", A.cfg.seek_step);
        } else if (row == 5) {
            k = "外观风格（Switch / Apple）";
            snprintf(v, sizeof v, "< %s >", A.cfg.light_theme ? "纯净浅色" : "极夜深色");
        }
        render_text(rx + 18.0f, y + 17.0f, 18, k, th->text_primary);
        if (row == 3) {
            render_rrect(rx + rw - 90.0f, y + 14.0f, 72.0f, 28.0f, 10.0f, th->surface);
            render_text_center(rx + rw - 54.0f, y + 19.0f, 16, v, th->text_primary);
        } else {
            render_text_ellipsis(rx + 280.0f, y + 18.0f, 17, v,
                                 sel ? th->text_primary : th->text_secondary, rw - 300.0f);
        }
    }

    if (A.toast[0] && ms_ticks_ms() <= A.toast_until) {
        bool is_err = strstr(A.toast, "失败") || strstr(A.toast, "错误") || strstr(A.toast, "不像") ||
                      strstr(A.toast, "打不开") || strstr(A.toast, "没有");
        render_text_ellipsis(rx, py + ph - 38.0f, 16, A.toast,
                             is_err ? th->switch_coral : th->text_secondary, rw);
    } else if (http_base()[0] && !native_mode()) {
        render_text_ellipsis(rx, py + ph - 38.0f, 15, http_base(), th->text_muted, rw);
    }
}

static void draw_toast(void) {
    if (A.scr == SCR_CONNECT) return;
    if (!A.toast[0] || ms_ticks_ms() > A.toast_until) return;
    const ms_theme *th = theme();
    float w = render_text_width(17, A.toast) + 44.0f;
    if (w > SCR_W - 120.0f) w = SCR_W - 120.0f;
    float x = (SCR_W - w) * 0.5f;
    float y = (A.scr == SCR_PLAY) ? 84.0f : (SCR_H - 102.0f);
    render_shadow(x, y, w, 40.0f, 20.0f, 8.0f, th->shadow);
    render_rrect(x, y, w, 40.0f, 20.0f, th->surface_glass);
    render_rrect_border(x, y, w, 40.0f, 20.0f, 1.0f, th->border_glass);
    render_text_ellipsis(x + 22.0f, y + 10.0f, 17, A.toast, th->text_primary, w - 44.0f);
}

// ---- input per screen ----

static void move_home(const ms_input *in) {
    if (A.home_focus == 0) {
        if (in->repeat[MSB_UP] && A.nmodes) A.rail = (A.rail + A.nmodes - 1) % A.nmodes;
        if (in->repeat[MSB_DOWN] && A.nmodes) A.rail = (A.rail + 1) % A.nmodes;
        if (in->pressed[MSB_LB] && A.nmodes) A.rail = (A.rail + A.nmodes - 1) % A.nmodes;
        if (in->pressed[MSB_RB] && A.nmodes) A.rail = (A.rail + 1) % A.nmodes;
        if (in->pressed[MSB_RIGHT] && A.nhist > 0) A.home_focus = 1;
    } else {
        if (in->repeat[MSB_LEFT]) {
            if (A.hist_sel > 0) A.hist_sel--;
            else A.home_focus = 0;
        }
        if (in->repeat[MSB_RIGHT] && A.hist_sel + 1 < A.nhist) A.hist_sel++;
        if (in->pressed[MSB_UP] || in->pressed[MSB_DOWN]) A.home_focus = 0;
    }
}

static void move_feed(const ms_input *in) {
    ms_feed *f = A.feed;
    if (!f) return;
    if (in->pressed[MSB_LB] && A.nchans) {
        A.chan = (A.chan + A.nchans - 1) % A.nchans;
        free_feed();
        load_feed(false);
    }
    if (in->pressed[MSB_RB] && A.nchans) {
        A.chan = (A.chan + 1) % A.nchans;
        free_feed();
        load_feed(false);
    }
    if (in->repeat[MSB_DOWN] && A.shelf + 1 < f->nshelves) {
        A.shelf++;
        if (A.item >= f->shelves[A.shelf].nitems) A.item = f->shelves[A.shelf].nitems - 1;
        if (A.item < 0) A.item = 0;
    }
    if (in->repeat[MSB_UP] && A.shelf > 0) {
        A.shelf--;
        if (A.item >= f->shelves[A.shelf].nitems) A.item = f->shelves[A.shelf].nitems - 1;
        if (A.item < 0) A.item = 0;
    }
    ms_shelf *sh = &f->shelves[A.shelf];
    if (in->repeat[MSB_RIGHT] && A.item + 1 < sh->nitems) A.item++;
    if (in->repeat[MSB_LEFT] && A.item > 0) A.item--;
}

static void move_detail(const ms_input *in) {
    ms_detail *d = A.detail;
    if (!d) return;
    if (in->pressed[MSB_LB] && d->nroutes) {
        A.route = (A.route + d->nroutes - 1) % d->nroutes;
        A.ep = 0;
        A.detail_ep_scroll = 0;
    }
    if (in->pressed[MSB_RB] && d->nroutes) {
        A.route = (A.route + 1) % d->nroutes;
        A.ep = 0;
        A.detail_ep_scroll = 0;
    }
    const ms_route *rt = d->nroutes ? &d->routes[A.route] : NULL;
    int cols = 6;
    if (!rt) return;
    if (in->repeat[MSB_RIGHT] && A.ep + 1 < rt->neps) A.ep++;
    if (in->repeat[MSB_LEFT] && A.ep > 0) A.ep--;
    if (in->repeat[MSB_DOWN] && A.ep + cols < rt->neps) A.ep += cols;
    if (in->repeat[MSB_UP] && A.ep - cols >= 0) A.ep -= cols;
}

static void edit_tvbox_sub(void) {
    char buf[512];
    if (prompt_text("TVBox 订阅地址（http:// 或 https://）", A.cfg.tvbox, buf, sizeof buf) && buf[0]) {
        snprintf(A.cfg.tvbox, sizeof A.cfg.tvbox, "%s", buf);
        store_save(&A.cfg);
        toast("订阅已保存");
    }
}

static void edit_core_addr(void) {
    char buf[512];
    if (prompt_text("核心地址（http://主机:端口）", A.cfg.core, buf, sizeof buf) && buf[0]) {
        snprintf(A.cfg.core, sizeof A.cfg.core, "%s", buf);
        store_save(&A.cfg);
        toast("地址已保存");
    }
}

static void edit_core_token(void) {
    char buf[256];
    if (prompt_text("核心令牌 (Token)", A.cfg.token, buf, sizeof buf)) {
        snprintf(A.cfg.token, sizeof A.cfg.token, "%s", buf);
        store_save(&A.cfg);
        toast("令牌已保存");
    }
}

static void handle_input(const ms_input *in) {
    if (in->pressed[MSB_MINUS] && A.scr != SCR_PLAY) {
        A.cfg.light_theme = !A.cfg.light_theme;
        store_save(&A.cfg);
        toast(A.cfg.light_theme ? "已切换到：纯净浅色主题" : "已切换到：极夜深色主题");
    }

    switch (A.scr) {
    case SCR_CONNECT:
        if (in->repeat[MSB_UP]) A.set_row = (A.set_row + 5) % 6;
        if (in->repeat[MSB_DOWN]) A.set_row = (A.set_row + 1) % 6;
        if (in->pressed[MSB_LB] || in->pressed[MSB_RB]) {
            A.cfg.native = !A.cfg.native;
            store_save(&A.cfg);
            toast(A.cfg.native ? "切换到：本机模式（TVBox 订阅，无需服务器）"
                               : "切换到：网络核心（switchcore）");
        }
        if (A.set_row == 1 && native_mode() && native_site_count() > 0) {
            int n = native_site_count();
            if (in->repeat[MSB_LEFT]) A.site_pick = (A.site_pick + n - 1) % n;
            if (in->repeat[MSB_RIGHT]) A.site_pick = (A.site_pick + 1) % n;
        } else if (A.set_row == 3) {
            if (in->repeat[MSB_LEFT]) {
                A.cfg.volume = A.cfg.volume >= 5 ? A.cfg.volume - 5 : 0;
                player_set_volume(A.cfg.volume);
                store_save(&A.cfg);
            }
            if (in->repeat[MSB_RIGHT]) {
                A.cfg.volume = A.cfg.volume <= 95 ? A.cfg.volume + 5 : 100;
                player_set_volume(A.cfg.volume);
                store_save(&A.cfg);
            }
        } else if (A.set_row == 4) {
            static const int steps[] = { 5, 10, 15, 30 };
            if (in->pressed[MSB_LEFT] || in->pressed[MSB_RIGHT]) {
                int idx = 1;
                for (int i = 0; i < 4; i++) if (steps[i] == A.cfg.seek_step) idx = i;
                idx = (idx + (in->pressed[MSB_RIGHT] ? 1 : 3)) % 4;
                A.cfg.seek_step = steps[idx];
                store_save(&A.cfg);
            }
        } else if (A.set_row == 5 && (in->pressed[MSB_LEFT] || in->pressed[MSB_RIGHT])) {
            A.cfg.light_theme = !A.cfg.light_theme;
            store_save(&A.cfg);
        }

        if (in->pressed[MSB_OK]) {
            if (A.set_row == 0) {
                if (native_mode()) edit_tvbox_sub();
                else edit_core_addr();
            } else if (A.set_row == 1) {
                if (native_mode() && native_site_count() > 0) {
                    A.connecting = true;
                    native_select_site(A.site_pick, on_site_switched, NULL);
                } else if (!native_mode()) {
                    edit_core_token();
                }
            } else if (A.set_row == 2) {
                probe_core();
            } else if (A.set_row == 5) {
                A.cfg.light_theme = !A.cfg.light_theme;
                store_save(&A.cfg);
            } else {
                probe_core();
            }
        }
        if (in->pressed[MSB_X]) {
            if (native_mode()) edit_tvbox_sub();
            else edit_core_addr();
        }
        if (in->pressed[MSB_Y] && !native_mode()) edit_core_token();
        if (in->pressed[MSB_PLUS]) probe_core();
        if (in->pressed[MSB_BACK] && A.nmodes > 0) {
            A.scr = SCR_HOME;
            A.serial++;
        }
        break;

    case SCR_HOME: {
        move_home(in);
        if (in->pressed[MSB_OK]) {
            if (A.home_focus == 1 && A.hist_sel < A.nhist) {
                const ms_card *c = &A.hist[A.hist_sel];
                if (c->source[0]) {
                    for (int i = 0; i < A.nmodes; i++)
                        if (!strcmp(A.modes[i].id, c->source)) A.mode = i;
                }
                A.scr = SCR_DETAIL;
                A.serial++;
                snprintf(A.detail_cover, sizeof A.detail_cover, "%s", c->cover);
                free_detail();
                load_detail(c->id, c->extra);
            } else {
                enter_mode(A.rail);
            }
        }
        if (in->pressed[MSB_PLUS] || in->pressed[MSB_BACK]) {
            A.set_row = 2;
            A.scr = SCR_CONNECT;
            A.serial++;
        }
        if (in->pressed[MSB_Y]) {
            char buf[128];
            if (prompt_text("搜索全站内容", "", buf, sizeof buf) && buf[0]) {
                snprintf(A.query, sizeof A.query, "%s", buf);
                A.scr = SCR_SEARCH;
                A.serial++;
                if (native_mode()) native_search(mode_id(), A.query, hits_loaded, NULL);
                else api_search("all", A.query, hits_loaded, NULL);
            }
        }
        break;
    }

    case SCR_FEED: {
        move_feed(in);
        ms_shelf *sh = (A.feed && A.feed->shelves && A.feed->nshelves) ? &A.feed->shelves[A.shelf] : NULL;
        if (in->pressed[MSB_OK] && sh && A.item < sh->nitems) {
            const ms_card *c = &sh->items[A.item];
            A.scr = SCR_DETAIL;
            A.serial++;
            snprintf(A.detail_cover, sizeof A.detail_cover, "%s", c->cover);
            free_detail();
            load_detail(c->id, c->extra);
        }
        if (in->pressed[MSB_BACK]) {
            A.scr = SCR_HOME;
            A.serial++;
            refresh_history();
        }
        if (in->pressed[MSB_PLUS]) {
            A.set_row = 2;
            A.scr = SCR_CONNECT;
            A.serial++;
        }
        if (in->pressed[MSB_Y]) {
            char buf[128];
            if (prompt_text("搜索当前频道", A.query, buf, sizeof buf) && buf[0]) {
                snprintf(A.query, sizeof A.query, "%s", buf);
                A.scr = SCR_SEARCH;
                A.serial++;
                if (native_mode()) native_search(mode_id(), A.query, hits_loaded, NULL);
                else api_search(mode_id(), A.query, hits_loaded, NULL);
            }
        }
        if (in->pressed[MSB_X]) {
            free_feed();
            load_feed(false);
            toast("已刷新列表");
        }
        if (sh && sh->has_more && A.item >= sh->nitems - 2 && !A.feed_more) load_feed(true);
        break;
    }

    case SCR_DETAIL: {
        move_detail(in);
        ms_detail *d = A.detail;
        if (in->pressed[MSB_OK] && d) {
            const ms_route *rt = d->nroutes ? &d->routes[A.route] : NULL;
            if (rt && A.ep < rt->neps) start_play(&d->card, rt->id, rt->eps[A.ep].index);
            else start_play(&d->card, "", 0);
        }
        if (in->pressed[MSB_BACK]) {
            A.scr = A.feed ? SCR_FEED : SCR_HOME;
            A.serial++;
        }
        if (in->pressed[MSB_PLUS]) {
            A.set_row = 2;
            A.scr = SCR_CONNECT;
            A.serial++;
        }
        break;
    }

    case SCR_PLAY: {
        if (in->pressed[MSB_BACK] || in->pressed[MSB_PLUS]) {
            save_playback_progress();
            player_close();
            free_play();
            A.scr = A.detail ? SCR_DETAIL : (A.nmodes ? SCR_HOME : SCR_CONNECT);
            if (in->pressed[MSB_PLUS]) A.scr = A.nmodes ? SCR_HOME : SCR_CONNECT;
            A.serial++;
            refresh_history();
            break;
        }
        if (in->pressed[MSB_OK]) {
            player_set_paused(!player_paused());
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 3500;
        }
        int step = A.cfg.seek_step > 0 ? A.cfg.seek_step : 10;
        if (in->pressed[MSB_LT]) {
            player_seek(player_position() - step);
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 3500;
        }
        if (in->pressed[MSB_RT]) {
            player_seek(player_position() + step);
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 3500;
        }
        if (in->repeat[MSB_LEFT]) {
            player_seek(player_position() - 5);
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 3500;
        }
        if (in->repeat[MSB_RIGHT]) {
            player_seek(player_position() + 5);
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 3500;
        }
        if ((in->pressed[MSB_LB] || in->pressed[MSB_RB]) && A.detail && A.detail->nroutes > 0) {
            const ms_route *rt = &A.detail->routes[A.route];
            if (rt->neps > 1) {
                int next_ep = A.ep + (in->pressed[MSB_RB] ? 1 : -1);
                if (next_ep >= 0 && next_ep < rt->neps) {
                    A.ep = next_ep;
                    start_play(&A.detail->card, rt->id, rt->eps[A.ep].index);
                }
            }
        }
        if (in->pressed[MSB_X]) {
            A.cfg.volume = A.cfg.volume > 10 ? A.cfg.volume - 10 : 0;
            player_set_volume(A.cfg.volume);
            store_save(&A.cfg);
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 2500;
            toast("音量 %d%%", A.cfg.volume);
        }
        if (in->pressed[MSB_Y]) {
            A.cfg.volume = A.cfg.volume < 100 ? A.cfg.volume + 10 : 100;
            player_set_volume(A.cfg.volume);
            store_save(&A.cfg);
            A.overlay = true;
            A.overlay_until = ms_ticks_ms() + 2500;
            toast("音量 %d%%", A.cfg.volume);
        }
        uint64_t now = ms_ticks_ms();
        if (A.play && now - A.last_progress > 10000) {
            A.last_progress = now;
            save_playback_progress();
        }
        break;
    }

    case SCR_SEARCH: {
        int cols = search_cols();
        if (in->repeat[MSB_RIGHT] && A.hit_sel + 1 < A.nhits) A.hit_sel++;
        if (in->repeat[MSB_LEFT] && A.hit_sel > 0) A.hit_sel--;
        if (in->repeat[MSB_DOWN] && A.hit_sel + cols < A.nhits) A.hit_sel += cols;
        if (in->repeat[MSB_UP] && A.hit_sel - cols >= 0) A.hit_sel -= cols;
        if (in->pressed[MSB_OK] && A.hit_sel < A.nhits) {
            A.scr = SCR_DETAIL;
            A.serial++;
            snprintf(A.detail_cover, sizeof A.detail_cover, "%s", A.hits[A.hit_sel].cover);
            free_detail();
            load_detail(A.hits[A.hit_sel].id, A.hits[A.hit_sel].extra);
        }
        if (in->pressed[MSB_Y]) {
            char buf[128];
            if (prompt_text("搜索", A.query, buf, sizeof buf) && buf[0]) {
                snprintf(A.query, sizeof A.query, "%s", buf);
                if (native_mode()) native_search(mode_id(), A.query, hits_loaded, NULL);
                else api_search("all", A.query, hits_loaded, NULL);
            }
        }
        if (in->pressed[MSB_BACK]) {
            A.scr = A.nmodes ? SCR_HOME : SCR_CONNECT;
            A.serial++;
        }
        break;
    }
    }
}

// ---- main ----

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
#if defined(__SWITCH__)
    Result rc_sock = socketInitializeDefault();
    Result rc_nifm = nifmInitialize(NifmServiceType_User);
    Result rc_romfs = romfsInit();
#endif
    const char *home = getenv("MYSWITCH_HOME");
    if (home && home[0]) data_dir_set(home);
    ensure_data_dir();
    mkdir(data_path("screens"), 0777);
    ms_log_init(data_path("myswitch.log"));
    ms_log("%s %s starting", MS_APP_NAME, MS_VERSION);
#if defined(__SWITCH__)
    ms_log("switch: appletType=%d sock=0x%x nifm=0x%x romfs=0x%x",
           (int)appletGetAppletType(), (unsigned)rc_sock, (unsigned)rc_nifm, (unsigned)rc_romfs);
#endif

    store_defaults(&A.cfg);
    store_load(&A.cfg);
    ms_log("main: config native=%d light=%d", A.cfg.native ? 1 : 0, A.cfg.light_theme ? 1 : 0);
    A.scr = SCR_CONNECT;
    A.set_row = 2;
    A.mode = 0;
    A.rail_anim_y = 84.0f;
    player_set_volume(A.cfg.volume);

    if (!render_init("MySwitch")) {
        ms_log("no renderer");
        return 1;
    }
    ms_log("main: render ok");
    input_init();
    http_init();
    ms_log("main: input+http ok");
    http_set_endpoint(A.cfg.core, A.cfg.token);
    native_set_subscription(A.cfg.tvbox);
    bool initial_probe_pending = (A.cfg.native ? A.cfg.tvbox[0] != 0 : A.cfg.core[0] != 0);
    bool first_frame_logged = false;

    bool running = true;
    while (running) {
#if defined(__SWITCH__)
        if (!appletMainLoop()) break;
#endif
        uint64_t now = ms_ticks_ms();
        A.pulse = 0.5f + 0.5f * sinf((float)now * 0.005f);

        ms_input in;
        input_poll(&in, now);
        http_poll();

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
#if !defined(__SWITCH__)
            if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_F12) {
                static int shot;
                char path[512];
                snprintf(path, sizeof path, "%s/shot-%02d.png", data_path("screens"), ++shot);
                render_screenshot(path);
            }
#endif
        }
        if (in.down[MSB_QUIT]) running = false;

        if (A.scr == SCR_PLAY) player_tick();
        handle_input(&in);

        render_begin();
        switch (A.scr) {
        case SCR_CONNECT: draw_connect(); break;
        case SCR_HOME: draw_home(); break;
        case SCR_FEED: draw_feed(); break;
        case SCR_DETAIL: draw_detail(); break;
        case SCR_PLAY: draw_player(); break;
        case SCR_SEARCH: draw_search(); break;
        }
        if (A.scr != SCR_CONNECT && A.scr != SCR_PLAY) draw_rail();
        if (A.scr != SCR_PLAY) draw_footer();
        draw_toast();
        render_end();
        if (!first_frame_logged) {
            first_frame_logged = true;
            ms_log("main: first frame presented");
            if (initial_probe_pending) {
                initial_probe_pending = false;
                ms_log("main: starting initial probe");
                probe_core();
            }
        }

        if (A.scr != SCR_PLAY) SDL_Delay(16);
    }

    player_close();
    http_shutdown();
    input_shutdown();
    render_shutdown();
#if defined(__SWITCH__)
    romfsExit();
    socketExit();
    nifmExit();
#endif
    return 0;
}
