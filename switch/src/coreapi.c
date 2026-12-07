// coreapi.c - typed client for MyDouyin's core API.
#include "coreapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "util.h"

static void cpy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    snprintf(dst, cap, "%s", src);
}

static void jwrite(jbuf *b, const jval *v);

static void jwrite_str(jbuf *b, const jval *v) {
    jbuf_json_string(b, v->s ? v->s : "");
}

static void jwrite(jbuf *b, const jval *v) {
    if (!v) { jbuf_put(b, "null"); return; }
    switch (v->t) {
    case JNULL: jbuf_put(b, "null"); break;
    case JBOOL: jbuf_put(b, v->b ? "true" : "false"); break;
    case JNUM: jbuf_printf(b, "%.17g", v->num); break;
    case JSTR: jwrite_str(b, v); break;
    case JARR:
        jbuf_put(b, "[");
        for (int i = 0; i < v->n; i++) {
            if (i) jbuf_put(b, ",");
            jwrite(b, v->items[i]);
        }
        jbuf_put(b, "]");
        break;
    case JOBJ:
        jbuf_put(b, "{");
        for (int i = 0; i < v->n; i++) {
            if (i) jbuf_put(b, ",");
            jbuf_json_string(b, v->keys[i]);
            jbuf_put(b, ":");
            jwrite(b, v->items[i]);
        }
        jbuf_put(b, "}");
        break;
    }
}

static void parse_card(const jval *o, ms_card *c) {
    memset(c, 0, sizeof *c);
    if (!o) return;
    cpy(c->source, sizeof c->source, jstr(o, "source", ""));
    cpy(c->id, sizeof c->id, jstr(o, "id", ""));
    cpy(c->title, sizeof c->title, jstr(o, "title", ""));
    cpy(c->subtitle, sizeof c->subtitle, jstr(o, "subtitle", ""));
    cpy(c->author, sizeof c->author, jstr(o, "author", ""));
    cpy(c->author_id, sizeof c->author_id, jstr(o, "authorId", ""));
    cpy(c->cover, sizeof c->cover, jstr(o, "cover", ""));
    cpy(c->aspect, sizeof c->aspect, jstr(o, "aspect", ""));
    cpy(c->badge, sizeof c->badge, jstr(o, "badge", ""));
    c->duration_sec = jint(o, "durationSec", 0);
    c->progress_sec = jint(o, "progressSec", 0);
    c->episode = jint(o, "episode", 0);
    c->total_episodes = jint(o, "totalEpisodes", 0);
    c->is_live = jbool(o, "isLive", false);
    c->is_vertical = jbool(o, "isVertical", false);
    c->extra[0] = 0;
    const jval *x = jget(o, "extra");
    if (x && x->t == JOBJ && x->n) {
        jbuf b;
        jbuf_init(&b);
        jwrite(&b, x);
        cpy(c->extra, sizeof c->extra, jbuf_cstr(&b));
        jbuf_free(&b);
    }
}

// ---- modes ----

struct modes_ctx {
    void (*cb)(ms_mode *modes, int n, const char *err, void *user);
    void *user;
};

static void modes_done(http_job *j, void *user) {
    struct modes_ctx *ctx = user;
    ms_mode *modes = NULL;
    int n = 0;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    jval *list = root ? jget(root, "modes") : NULL;
    if (!err) {
        n = jlen(list);
        if (n > 0) {
            modes = calloc((size_t)n, sizeof *modes);
            if (!modes) { n = 0; err = "内存不足"; }
        }
        for (int i = 0; i < n && modes; i++) {
            const jval *o = jat(list, i);
            cpy(modes[i].id, sizeof modes[i].id, jstr(o, "id", ""));
            cpy(modes[i].name, sizeof modes[i].name, jstr(o, "name", ""));
            cpy(modes[i].label, sizeof modes[i].label, jstr(o, "label", ""));
            cpy(modes[i].accent, sizeof modes[i].accent, jstr(o, "accentColor", ""));
            modes[i].vertical = jbool(o, "isVertical", false);
            modes[i].ready = jbool(o, "ready", false);
            modes[i].signed_in = jbool(o, "signedIn", false);
            modes[i].needs_login = jbool(o, "needsLogin", false);
            modes[i].needs_proxy = jbool(o, "needsProxy", false);
        }
    }
    jfree(root);
    if (ctx->cb) ctx->cb(modes, n, err, ctx->user);
    free(ctx);
}

void api_modes(void (*cb)(ms_mode *, int, const char *, void *), void *user) {
    struct modes_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    http_get("/api/v1/modes", modes_done, ctx);
}

void api_free_modes(ms_mode *modes) { free(modes); }

// ---- channels ----

struct chans_ctx {
    void (*cb)(ms_channel *chs, int n, const char *err, void *user);
    void *user;
};

static void channels_done(http_job *j, void *user) {
    struct chans_ctx *ctx = user;
    ms_channel *chs = NULL;
    int n = 0;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    const jval *list = root ? jget(root, "channels") : NULL;
    if (!err) {
        n = jlen(list);
        if (n > 0) {
            chs = calloc((size_t)n, sizeof *chs);
            if (!chs) { n = 0; err = "内存不足"; }
        }
        for (int i = 0; i < n && chs; i++) {
            const jval *o = jat(list, i);
            cpy(chs[i].id, sizeof chs[i].id, jstr(o, "id", ""));
            cpy(chs[i].title, sizeof chs[i].title, jstr(o, "title", ""));
        }
    }
    jfree(root);
    if (ctx->cb) ctx->cb(chs, n, err, ctx->user); // the callback owns chs
    free(ctx);
}

void api_channels(const char *mode, void (*cb)(ms_channel *, int, const char *, void *), void *user) {
    struct chans_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    char path[256];
    snprintf(path, sizeof path, "/api/v1/modes/%s/channels", mode);
    http_get(path, channels_done, ctx);
}

// ---- feed ----

struct feed_ctx {
    void (*cb)(ms_feed *feed, const char *err, void *user);
    void *user;
};

static void feed_done(http_job *j, void *user) {
    struct feed_ctx *ctx = user;
    ms_feed *feed = NULL;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    if (!err) {
        feed = calloc(1, sizeof *feed);
        if (!feed) {
            err = "内存不足";
        } else {
            cpy(feed->next_cursor, sizeof feed->next_cursor, jstr(root, "nextCursor", ""));
            feed->has_more = jbool(root, "hasMore", false);
            const jval *hero = jget(root, "hero");
            if (hero && hero->t == JOBJ) {
                parse_card(hero, &feed->hero);
                feed->has_hero = true;
            }
            const jval *shelves = jget(root, "shelves");
            int ns = jlen(shelves);
            if (ns > 0) {
                feed->shelves = calloc((size_t)ns, sizeof *feed->shelves);
                if (feed->shelves) {
                    for (int i = 0; i < ns; i++) {
                        const jval *o = jat(shelves, i);
                        ms_shelf *s = &feed->shelves[feed->nshelves++];
                        cpy(s->id, sizeof s->id, jstr(o, "id", ""));
                        cpy(s->title, sizeof s->title, jstr(o, "title", ""));
                        cpy(s->aspect, sizeof s->aspect, jstr(o, "aspect", ""));
                        cpy(s->cursor, sizeof s->cursor, jstr(o, "cursor", ""));
                        s->has_more = jbool(o, "hasMore", false);
                        const jval *items = jget(o, "items");
                        int ni = jlen(items);
                        if (ni > 0) {
                            s->items = calloc((size_t)ni, sizeof *s->items);
                            if (s->items) {
                                for (int k = 0; k < ni; k++) parse_card(jat(items, k), &s->items[s->nitems++]);
                            }
                        }
                    }
                }
            }
            const jval *items = jget(root, "items");
            int ni = jlen(items);
            if (ni > 0) {
                feed->items = calloc((size_t)ni, sizeof *feed->items);
                if (feed->items) {
                    for (int k = 0; k < ni; k++) parse_card(jat(items, k), &feed->items[feed->nitems++]);
                }
            }
        }
    }
    jfree(root);
    if (ctx->cb) ctx->cb(feed, err, ctx->user);
    free(ctx);
}

void api_feed(const char *mode, const char *channel, const char *cursor,
              void (*cb)(ms_feed *, const char *, void *), void *user) {
    struct feed_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    char esc[512];
    sbuf path;
    sb_init(&path);
    sb_printf(&path, "/api/v1/modes/%s/feed?channel=%s", mode,
              http_escape(channel ? channel : "", esc, sizeof esc));
    if (cursor && cursor[0]) {
        sb_printf(&path, "&cursor=%s", http_escape(cursor, esc, sizeof esc));
    }
    http_get(sb_cstr(&path), feed_done, ctx);
    sb_free(&path);
}

void api_free_feed(ms_feed *feed) {
    if (!feed) return;
    for (int i = 0; i < feed->nshelves; i++) free(feed->shelves[i].items);
    free(feed->shelves);
    free(feed->items);
    free(feed);
}

// ---- detail ----

struct detail_ctx {
    void (*cb)(ms_detail *d, const char *err, void *user);
    void *user;
};

static void parse_route(const jval *o, ms_route *r) {
    memset(r, 0, sizeof *r);
    cpy(r->id, sizeof r->id, jstr(o, "id", ""));
    cpy(r->name, sizeof r->name, jstr(o, "name", ""));
    const jval *eps = jget(o, "episodes");
    int ne = jlen(eps);
    if (ne > 0) {
        r->eps = calloc((size_t)ne, sizeof *r->eps);
        if (r->eps) {
            for (int i = 0; i < ne; i++) {
                const jval *e = jat(eps, i);
                ms_episode *ep = &r->eps[r->neps++];
                cpy(ep->id, sizeof ep->id, jstr(e, "id", ""));
                cpy(ep->title, sizeof ep->title, jstr(e, "title", ""));
                ep->index = jint(e, "index", i);
                ep->duration_sec = jint(e, "durationSec", 0);
            }
        }
    }
}

static void detail_done(http_job *j, void *user) {
    struct detail_ctx *ctx = user;
    ms_detail *d = NULL;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    if (!err) {
        d = calloc(1, sizeof *d);
        if (!d) {
            err = "内存不足";
        } else {
            parse_card(jget(root, "card"), &d->card);
            if (!d->card.source[0] && jget(root, "card") == NULL) {
                // TVBox answers a detail with the card fields inline.
                parse_card(root, &d->card);
            }
            cpy(d->description, sizeof d->description, jstr(root, "description", ""));
            cpy(d->year, sizeof d->year, jstr(root, "year", ""));
            cpy(d->area, sizeof d->area, jstr(root, "area", ""));
            const jval *tags = jget(root, "tags");
            d->tags[0] = 0;
            for (int i = 0; i < jlen(tags); i++) {
                const jval *t = jat(tags, i);
                if (i) strncat(d->tags, " · ", sizeof(d->tags) - strlen(d->tags) - 1);
                strncat(d->tags, jas_str(t, ""), sizeof(d->tags) - strlen(d->tags) - 1);
            }
            const jval *actors = jget(root, "actors");
            for (int i = 0; i < jlen(actors); i++) {
                const jval *t = jat(actors, i);
                if (i) strncat(d->actors, " / ", sizeof(d->actors) - strlen(d->actors) - 1);
                strncat(d->actors, jas_str(t, ""), sizeof(d->actors) - strlen(d->actors) - 1);
            }
            cpy(d->resume_route_id, sizeof d->resume_route_id, jstr(root, "resumeRouteId", ""));
            d->resume_episode_index = jint(root, "resumeEpisodeIndex", 0);
            d->resume_position_sec = jint(root, "resumePositionSec", 0);
            const jval *routes = jget(root, "routes");
            int nr = jlen(routes);
            if (nr > 0) {
                d->routes = calloc((size_t)nr, sizeof *d->routes);
                if (d->routes) {
                    for (int i = 0; i < nr; i++) parse_route(jat(routes, i), &d->routes[d->nroutes++]);
                }
            }
            const jval *rel = jget(root, "related");
            int nrel = jlen(rel);
            if (nrel > 0) {
                d->related = calloc((size_t)nrel, sizeof *d->related);
                if (d->related) {
                    for (int i = 0; i < nrel; i++) parse_card(jat(rel, i), &d->related[d->nrelated++]);
                }
            }
        }
    }
    jfree(root);
    if (ctx->cb) ctx->cb(d, err, ctx->user);
    free(ctx);
}

void api_detail(const char *mode, const char *id, const char *extra,
                void (*cb)(ms_detail *, const char *, void *), void *user) {
    struct detail_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    char esca[1024], escb[256];
    sbuf path;
    sb_init(&path);
    sb_printf(&path, "/api/v1/modes/%s/detail?id=%s", mode, http_escape(id, esca, sizeof esca));
    if (extra && extra[0]) {
        sb_printf(&path, "&extra=%s", http_escape(extra, escb, sizeof escb));
    }
    http_get(sb_cstr(&path), detail_done, ctx);
    sb_free(&path);
}

void api_free_detail(ms_detail *d) {
    if (!d) return;
    for (int i = 0; i < d->nroutes; i++) free(d->routes[i].eps);
    free(d->routes);
    free(d->related);
    free(d);
}

// ---- play ----

struct play_ctx {
    void (*cb)(ms_play *p, const char *err, void *user);
    void *user;
};

static void play_done(http_job *j, void *user) {
    struct play_ctx *ctx = user;
    ms_play *p = NULL;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    if (!err) {
        p = calloc(1, sizeof *p);
        if (!p) {
            err = "内存不足";
        } else {
            cpy(p->session_id, sizeof p->session_id, jstr(root, "sessionId", ""));
            cpy(p->source, sizeof p->source, jstr(root, "source", ""));
            cpy(p->id, sizeof p->id, jstr(root, "id", ""));
            cpy(p->title, sizeof p->title, jstr(root, "title", ""));
            cpy(p->subtitle, sizeof p->subtitle, jstr(root, "subtitle", ""));
            cpy(p->author, sizeof p->author, jstr(root, "author", ""));
            cpy(p->cover, sizeof p->cover, jstr(root, "cover", ""));
            cpy(p->stream_url, sizeof p->stream_url, jstr(root, "streamUrl", ""));
            cpy(p->stream_type, sizeof p->stream_type, jstr(root, "streamType", ""));
            cpy(p->audio_url, sizeof p->audio_url, jstr(root, "audioUrl", ""));
            p->duration_sec = jint(root, "durationSec", 0);
            p->resume_position_sec = jint(root, "resumePositionSec", 0);
            p->is_live = jbool(root, "isLive", false);
            p->is_vertical = jbool(root, "isVertical", false);
            p->aspect_ratio = jnum(root, "aspectRatio", 0);
            p->current_episode_index = jint(root, "currentEpisodeIndex", 0);
            const jval *hdrs = jget(root, "headers");
            if (hdrs && hdrs->t == JOBJ) {
                for (int i = 0; i < hdrs->n && p->nhdr < 16; i++) {
                    if (!hdrs->keys[i] || hdrs->items[i]->t != JSTR) continue;
                    p->hdr_names[p->nhdr] = xstrdup(hdrs->keys[i]);
                    p->hdr_values[p->nhdr] = xstrdup(hdrs->items[i]->s);
                    p->nhdr++;
                }
            }
        }
    }
    jfree(root);
    if (ctx->cb) ctx->cb(p, err, ctx->user);
    free(ctx);
}

void api_play(const char *mode, const char *id, const char *route_id, int episode_index,
              void (*cb)(ms_play *, const char *, void *), void *user) {
    struct play_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    jbuf body;
    jbuf_init(&body);
    jbuf_put(&body, "{\"source\":");
    jbuf_json_string(&body, mode);
    jbuf_put(&body, ",\"id\":");
    jbuf_json_string(&body, id);
    if (route_id && route_id[0]) {
        jbuf_put(&body, ",\"routeId\":");
        jbuf_json_string(&body, route_id);
    }
    if (episode_index > 0) jbuf_printf(&body, ",\"episodeIndex\":%d", episode_index);
    jbuf_put(&body, "}");
    http_post("/api/v1/play", jbuf_cstr(&body), play_done, ctx);
    jbuf_free(&body);
}

void api_free_play(ms_play *p) {
    if (!p) return;
    for (int i = 0; i < p->nhdr; i++) {
        free(p->hdr_names[i]);
        free(p->hdr_values[i]);
    }
    free(p);
}

void api_progress(const char *mode, const char *id, const char *route_id, int episode_index,
                  int position_sec, int duration_sec) {
    jbuf body;
    jbuf_init(&body);
    jbuf_put(&body, "{\"source\":");
    jbuf_json_string(&body, mode);
    jbuf_put(&body, ",\"id\":");
    jbuf_json_string(&body, id);
    if (route_id && route_id[0]) {
        jbuf_put(&body, ",\"routeId\":");
        jbuf_json_string(&body, route_id);
    }
    jbuf_printf(&body, ",\"episodeIndex\":%d,\"positionSec\":%d,\"durationSec\":%d}",
                episode_index, position_sec, duration_sec);
    http_post("/api/v1/play/progress", jbuf_cstr(&body), NULL, NULL);
    jbuf_free(&body);
}

// ---- history / search ----

struct list_ctx {
    void (*cb)(ms_card *items, int n, const char *err, void *user);
    void *user;
    const char *section;   // for search: the mode whose section to read
};

static void cards_from(const jval *list, ms_card **out, int *n) {
    int ni = jlen(list);
    if (ni <= 0) return;
    ms_card *cards = calloc((size_t)ni, sizeof *cards);
    if (!cards) return;
    int k = 0;
    for (int i = 0; i < ni; i++) parse_card(jat(list, i), &cards[k++]);
    *out = cards;
    *n = k;
}

static void history_done(http_job *j, void *user) {
    struct list_ctx *ctx = user;
    ms_card *items = NULL;
    int n = 0;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    if (!err) cards_from(jget(root, "items"), &items, &n);
    jfree(root);
    if (ctx->cb) ctx->cb(items, n, err, ctx->user); // the callback owns items
    free(ctx);
}

void api_history(int limit, void (*cb)(ms_card *, int, const char *, void *), void *user) {
    struct list_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    char path[128];
    snprintf(path, sizeof path, "/api/v1/hub/history?limit=%d", limit > 0 ? limit : 40);
    http_get(path, history_done, ctx);
}

static void search_done(http_job *j, void *user) {
    struct list_ctx *ctx = user;
    ms_card *items = NULL;
    int n = 0;
    const char *err = NULL;
    jval *root = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "请求失败";
    } else if (!(root = jparse(j->body, j->body_len))) {
        err = "响应不是 JSON";
    }
    if (!err) {
        const jval *sections = jget(root, "sections");
        int ns = jlen(sections);
        // Take the section of the requested mode, else the first with items.
        const jval *chosen = NULL;
        for (int i = 0; i < ns; i++) {
            const jval *s = jat(sections, i);
            if (ctx->section && !strcmp(jstr(s, "source", ""), ctx->section)) { chosen = s; break; }
        }
        for (int i = 0; i < ns && !chosen; i++) {
            const jval *s = jat(sections, i);
            if (jlen(jget(s, "items")) > 0) chosen = s;
        }
        if (chosen) {
            cards_from(jget(chosen, "items"), &items, &n);
            const char *sec_err = jstr(chosen, "error", "");
            if (!n && sec_err[0]) err = sec_err;
        }
        if (!chosen) err = "没有搜索结果";
    }
    jfree(root);
    if (ctx->cb) ctx->cb(items, n, err, ctx->user); // the callback owns items
    free(ctx);
}

void api_search(const char *mode, const char *text,
                void (*cb)(ms_card *, int, const char *, void *), void *user) {
    struct list_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    ctx->section = (mode && strcmp(mode, "all")) ? mode : NULL;
    char esca[512], escb[512];
    sbuf path;
    sb_init(&path);
    sb_printf(&path, "/api/v1/search?q=%s", http_escape(text, esca, sizeof esca));
    if (mode && mode[0]) sb_printf(&path, "&mode=%s", http_escape(mode, escb, sizeof escb));
    http_get(sb_cstr(&path), search_done, ctx);
    sb_free(&path);
}

// ---- images / health ----

struct image_ctx {
    void (*cb)(const unsigned char *data, size_t len, void *user);
    void *user;
};

static void image_done(http_job *j, void *user) {
    struct image_ctx *ctx = user;
    if (ctx->cb) {
        ctx->cb(j->ok ? (const unsigned char *)j->body : NULL, j->ok ? j->body_len : 0, ctx->user);
    }
    free(ctx);
}

void api_image(const char *url, void (*cb)(const unsigned char *, size_t, void *), void *user) {
    if (!url || !url[0]) return;
    struct image_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    http_get_abs(url, image_done, ctx);
}

struct health_ctx {
    void (*cb)(const char *err, void *user);
    void *user;
};

static void health_done(http_job *j, void *user) {
    struct health_ctx *ctx = user;
    if (ctx->cb) ctx->cb(j->ok ? NULL : (j->error ? j->error : "连接失败"), ctx->user);
    free(ctx);
}

void api_health(void (*cb)(const char *err, void *user), void *user) {
    struct health_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    http_get("/api/v1/health", health_done, ctx);
}
