// native.c - a built-in TVBox (CMS JSON) provider, mirroring coreapi.h.
#include "native.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   // strncasecmp

#include "http.h"
#include "json.h"
#include "util.h"

#define MAX_SITES 32
#define MAX_CATS 40
#define TVBOX_UA "okhttp/5.0.0-alpha.14"

typedef struct {
    char key[40];
    char name[64];
    char api[512];
    int type;   // 0 XML, 1 JSON (3/4 need a JAR/engine and are skipped)
} nsite;

static nsite g_sites[MAX_SITES];
static int g_nsites;
static int g_site;
static struct {
    char id[16];
    char name[64];
} g_cats[MAX_CATS];
static int g_ncats;
static char g_sub[512];
static bool g_ready;
// Play resolves from this cache: the episode's id field carries its URL, and
// the detail returned to the screen belongs to the caller.
static ms_route g_routes[8];
static int g_nroutes;
static char g_detail_id[64];
static char g_detail_title[512];
static char g_detail_cover[1024];

static void free_cached_routes(void) {
    for (int i = 0; i < g_nroutes; i++) free(g_routes[i].eps);
    memset(g_routes, 0, sizeof g_routes);
    g_nroutes = 0;
}

static void cache_routes(const ms_route *src, int n) {
    free_cached_routes();
    for (int i = 0; i < n && i < 8; i++) {
        g_routes[i] = src[i];
        g_routes[i].eps = NULL;
        if (src[i].neps > 0) {
            g_routes[i].eps = calloc((size_t)src[i].neps, sizeof *src[i].eps);
            if (g_routes[i].eps) memcpy(g_routes[i].eps, src[i].eps,
                                        sizeof *src[i].eps * (size_t)src[i].neps);
            g_routes[i].neps = src[i].neps;
        }
        g_nroutes++;
    }
}

static void cpy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

void native_set_subscription(const char *url) { cpy(g_sub, sizeof g_sub, url); }
const char *native_subscription(void) { return g_sub; }
bool native_ready(void) { return g_ready && g_nsites > 0; }
int native_site_count(void) { return g_nsites; }
int native_site_index(void) { return g_site; }
const char *native_site_name(int idx) {
    return (idx >= 0 && idx < g_nsites) ? g_sites[idx].name : "";
}

// ---- URLs ----

// origin_of keeps scheme://host[:port] of a URL, for Referer and for resolving
// relative covers.
static void origin_of(const char *url, char *out, size_t cap) {
    out[0] = 0;
    const char *p = strstr(url, "://");
    if (!p) return;
    const char *slash = strchr(p + 3, '/');
    size_t n = slash ? (size_t)(slash - url) : strlen(url);
    if (n >= cap) n = cap - 1;
    memcpy(out, url, n);
    out[n] = 0;
}

static void absolute_url(const char *origin, const char *maybe_rel, char *out, size_t cap) {
    if (!maybe_rel || !maybe_rel[0]) {
        out[0] = 0;
        return;
    }
    if (!strncmp(maybe_rel, "http://", 7) || !strncmp(maybe_rel, "https://", 8)) {
        cpy(out, cap, maybe_rel);
        return;
    }
    if (maybe_rel[0] == '/') {
        snprintf(out, cap, "%s%s", origin, maybe_rel);
        return;
    }
    snprintf(out, cap, "%s/%s", origin, maybe_rel);
}

static void query_url(const char *api, const char *query, char *out, size_t cap) {
    snprintf(out, cap, "%s%s%s", api, strchr(api, '?') ? "&" : "?", query);
}

static void site_of(int idx, nsite **out) { *out = (idx >= 0 && idx < g_nsites) ? &g_sites[idx] : NULL; }

// ---- small parsers ----

static void str_field(const jval *o, const char *key, char *dst, size_t cap) {
    const jval *v = jget(o, key);
    if (!v) {
        cpy(dst, cap, "");
        return;
    }
    if (v->t == JSTR) {
        cpy(dst, cap, v->s);
    } else if (v->t == JNUM) {
        snprintf(dst, cap, "%.0f", v->num);
    } else {
        cpy(dst, cap, "");
    }
}

// card_from_vod fills a card the way the core does for a TVBox entry.
static void card_from_vod(const jval *o, const char *origin, ms_card *c) {
    memset(c, 0, sizeof *c);
    cpy(c->source, sizeof c->source, "tvbox");
    str_field(o, "vod_id", c->id, sizeof c->id);
    str_field(o, "vod_name", c->title, sizeof c->title);
    str_field(o, "vod_remarks", c->subtitle, sizeof c->subtitle);
    str_field(o, "vod_actor", c->author, sizeof c->author);
    char pic[512];
    str_field(o, "vod_pic", pic, sizeof pic);
    absolute_url(origin, pic, c->cover, sizeof c->cover);
    cpy(c->aspect, sizeof c->aspect, "2:3");
    str_field(o, "vod_score", c->badge, sizeof c->badge);
    if (!c->badge[0]) cpy(c->badge, sizeof c->badge, "");
}

static void parse_classes(const jval *root) {
    g_ncats = 0;
    const jval *classes = jget(root, "class");
    for (int i = 0; i < jlen(classes) && g_ncats < MAX_CATS; i++) {
        const jval *o = jat(classes, i);
        char id[16], name[64];
        str_field(o, "type_id", id, sizeof id);
        str_field(o, "type_name", name, sizeof name);
        if (!id[0] || !name[0]) continue;
        cpy(g_cats[g_ncats].id, sizeof g_cats[g_ncats].id, id);
        cpy(g_cats[g_ncats].name, sizeof g_cats[g_ncats].name, name);
        g_ncats++;
    }
}

static void parse_cards(const jval *root, const char *origin, ms_card **out, int *n) {
    const jval *list = jget(root, "list");
    int ni = jlen(list);
    *out = NULL;
    *n = 0;
    if (ni <= 0) return;
    ms_card *cards = calloc((size_t)ni, sizeof *cards);
    if (!cards) return;
    int k = 0;
    for (int i = 0; i < ni; i++) card_from_vod(jat(list, i), origin, &cards[k++]);
    *out = cards;
    *n = k;
}

// routes_from splits vod_play_from / vod_play_url: "$$$" separates routes, "#"
// separates episodes, "title$url" names one. Splitting needs strstr, not
// strtok: strtok treats every character of "$$$" as a delimiter, which would
// cut "title$url" at the single '$'. The URL is kept in the episode's id field:
// the wire type has no URL, and play needs it.
static void routes_from(const jval *vod, ms_route **out, int *nroutes) {
    *out = NULL;
    *nroutes = 0;
    char *play = malloc(16384);
    char *from = malloc(2048);
    if (!play || !from) { free(play); free(from); return; }
    str_field(vod, "vod_play_url", play, 16384);
    if (!play[0]) { free(play); free(from); return; }
    str_field(vod, "vod_play_from", from, 2048);

    ms_route routes[8];
    int nr = 0;
    const char *rp = play;
    const char *fp = from[0] ? from : NULL;
    ms_episode *eps = calloc(256, sizeof *eps);
    if (!eps) { free(play); free(from); return; }
    while (rp && *rp && nr < 8) {
        const char *next_route = strstr(rp, "$$$");
        size_t rlen = next_route ? (size_t)(next_route - rp) : strlen(rp);

        const char *next_from = fp ? strstr(fp, "$$$") : NULL;
        size_t flen = fp ? (next_from ? (size_t)(next_from - fp) : strlen(fp)) : 0;

        ms_route *rt = &routes[nr];
        memset(rt, 0, sizeof *rt);
        snprintf(rt->id, sizeof rt->id, "%d", nr);
        if (fp && flen > 0) {
            if (flen >= sizeof rt->name) flen = sizeof rt->name - 1;
            memcpy(rt->name, fp, flen);
            rt->name[flen] = 0;
        } else {
            snprintf(rt->name, sizeof rt->name, "线路 %d", nr + 1);
        }

        memset(eps, 0, 256 * sizeof *eps);
        int ne = 0;
        const char *ep = rp;
        const char *route_end = rp + rlen;
        while (ep < route_end && ne < 256) {
            const char *hash = memchr(ep, '#', (size_t)(route_end - ep));
            const char *seg_end = hash ? hash : route_end;
            size_t seg_len = (size_t)(seg_end - ep);
            if (seg_len > 0) {
                const char *dollar = memchr(ep, '$', seg_len);
                const char *title = ep;
                size_t title_len = dollar ? (size_t)(dollar - ep) : 0;
                const char *url = dollar ? dollar + 1 : ep;
                size_t url_len = dollar ? seg_len - title_len - 1 : seg_len;
                if (url_len > 0 && url_len < sizeof eps[ne].id) {
                    if (title_len > sizeof eps[ne].title - 1) title_len = sizeof eps[ne].title - 1;
                    memcpy(eps[ne].title, title, title_len);
                    eps[ne].title[title_len] = 0;
                    memcpy(eps[ne].id, url, url_len);
                    eps[ne].id[url_len] = 0;
                    // Trim whitespace some sites leave around the URL.
                    while (url_len && (eps[ne].id[url_len - 1] == ' ' || eps[ne].id[url_len - 1] == '\r'))
                        eps[ne].id[--url_len] = 0;
                    eps[ne].index = ne;
                    if (!eps[ne].title[0]) snprintf(eps[ne].title, sizeof eps[ne].title, "第%d集", ne + 1);
                    ne++;
                }
            }
            ep = hash ? hash + 1 : route_end;
        }
        if (!ne) {
            rp = next_route ? next_route + 3 : NULL;
            fp = next_from ? next_from + 3 : NULL;
            continue;
        }
        rt->eps = calloc((size_t)ne, sizeof *rt->eps);
        if (!rt->eps) {
            rp = next_route ? next_route + 3 : NULL;
            fp = next_from ? next_from + 3 : NULL;
            continue;
        }
        memcpy(rt->eps, eps, sizeof(ms_episode) * (size_t)ne);
        rt->neps = ne;
        nr++;
        rp = next_route ? next_route + 3 : NULL;
        fp = next_from ? next_from + 3 : NULL;
    }
    free(eps);
    free(play);
    free(from);
    if (!nr) return;
    *out = calloc((size_t)nr, sizeof **out);
    if (!*out) {
        for (int i = 0; i < nr; i++) free(routes[i].eps);
        return;
    }
    memcpy(*out, routes, sizeof(ms_route) * (size_t)nr);
    *nroutes = nr;
}

// ---- subscription ----
//
// What the user pastes is not always a config: 饭太硬.cc/tv is a navigation
// page that offers its configs as `data-clipboard-text` links. So a body that
// is not JSON is read for candidate links, and the first one that parses wins.

#define MAX_CAND 6

struct sub_ctx {
    void (*cb)(const char *err, void *user);
    void *user;
    char cand[MAX_CAND][512];
    int ncand;
    int next;
    bool derived;   // the plain URL gave a picture, not a page: try neighbours
    int site_tries;
    bool auto_fallback;
};

static void load_categories(struct sub_ctx *ctx);

static bool looks_like_config(const char *u) {
    if (!u || !u[0]) return false;
    if (!strncmp(u, "data:", 5) || !strncmp(u, "javascript:", 11)) return false;
    const char *dot = strrchr(u, '.');
    if (dot) {
        static const char *bins[] = { ".png", ".jpg", ".jpeg", ".webp", ".bmp", ".gif",
                                      ".css", ".js", ".ico", ".svg", ".woff", ".woff2" };
        // Compare the whole extension: ".json" must not match ".js".
        for (size_t i = 0; i < sizeof bins / sizeof bins[0]; i++)
            if (!strcasecmp(dot, bins[i])) return false;
    }
    return strstr(u, ".json") || strstr(u, "tvbox") || strstr(u, "/tv") || strstr(u, "api.php");
}

// same_landing is true for the subscription URL and its neighbours (the page
// that pointed at itself with a trailing slash, /tv.txt, ...).
static bool same_landing(const char *u) {
    char a[512], b[512];
    origin_of(u, a, sizeof a);
    const char *sub_origin = u;
    origin_of(g_sub, b, sizeof b);
    sub_origin = g_sub;
    if (a[0] && b[0] && strcasecmp(a, b)) return false;
    const char *path = u + strlen(a);
    static const char *paths[] = { "", "/", "/tv", "/tv/", "/tv.txt", "/tv/index.html", "/index.html" };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++)
        if (!strcmp(path, paths[i])) return true;
    (void)sub_origin;
    return false;
}

static void add_candidate(struct sub_ctx *ctx, const char *u) {
    if (!looks_like_config(u) || ctx->ncand >= MAX_CAND) return;
    if (!strcmp(u, g_sub)) return;   // the page we just fetched
    for (int i = 0; i < ctx->ncand; i++)
        if (!strcmp(ctx->cand[i], u)) return;
    cpy(ctx->cand[ctx->ncand], sizeof ctx->cand[0], u);
    ctx->ncand++;
}

// unescape turns &amp; back into & so a copied URL still resolves.
static void unescape_html(char *s) {
    char *amp;
    while ((amp = strstr(s, "&amp;")) != NULL) {
        *amp = '&';
        memmove(amp + 1, amp + 5, strlen(amp + 5) + 1);
    }
}

static void collect_candidates(struct sub_ctx *ctx, const char *body) {
    // 1) the page's own copy buttons
    const char *p = body;
    while ((p = strstr(p, "data-clipboard-text=\"")) != NULL) {
        p += strlen("data-clipboard-text=\"");
        const char *end = strchr(p, '"');
        if (!end) break;
        char u[512];
        size_t n = (size_t)(end - p);
        if (n >= sizeof u) n = sizeof u - 1;
        memcpy(u, p, n);
        u[n] = 0;
        unescape_html(u);
        if (!same_landing(u)) add_candidate(ctx, u);
        p = end;
    }
    // 2) any bare link that looks like a config
    p = body;
    while ((p = strstr(p, "http")) != NULL) {
        if (strncmp(p, "http://", 7) && strncmp(p, "https://", 8)) {
            p += 4;
            continue;
        }
        size_t n = strcspn(p, "\"'<> )");
        char u[512];
        if (n >= sizeof u) n = sizeof u - 1;
        memcpy(u, p, n);
        u[n] = 0;
        if (!same_landing(u)) add_candidate(ctx, u);
        p += n;
    }
    ms_log("native: %d candidate config link(s) on the page", ctx->ncand);
}

static void on_subscription_body(http_job *j, void *user);

// add_derivations tries the obvious neighbours of a URL that answered with
// something else (an image, say): 饭太硬.cc/tv is a logo, its page is /tv.txt
// and the site root. One level only.
static void add_derivations(struct sub_ctx *ctx) {
    char origin[512];
    origin_of(g_sub, origin, sizeof origin);
    char buf[640];
    snprintf(buf, sizeof buf, "%s.txt", g_sub);
    add_candidate(ctx, buf);
    snprintf(buf, sizeof buf, "%s/", origin);
    add_candidate(ctx, buf);
    snprintf(buf, sizeof buf, "%s/index.html", origin);
    add_candidate(ctx, buf);
}

static void try_next(struct sub_ctx *ctx) {
    if (ctx->next >= ctx->ncand && !ctx->derived) {
        ctx->derived = true;
        add_derivations(ctx);
    }
    if (ctx->next >= ctx->ncand) {
        ctx->cb(ctx->ncand ? "页面里的配置链接都打不开" : "这个地址不像订阅：既不是 JSON，也没有配置链接",
                ctx->user);
        free(ctx);
        return;
    }
    const char *u = ctx->cand[ctx->next++];
    ms_log("native: trying %s", u);
    http_get_abs_timeout(u, 12000, on_subscription_body, ctx);
}

static void on_subscription_body(http_job *j, void *user) {
    struct sub_ctx *ctx = user;
    if (!j->ok) {
        ms_log("native: fetch failed: %s (status %ld, %zu bytes)", j->error ? j->error : "?",
               j->status, j->body_len);
        // A dead candidate is not fatal while others remain.
        try_next(ctx);
        return;
    }
    ms_log("native: subscription body %zu bytes, starts %c%c%c", j->body_len,
           j->body_len > 0 ? j->body[0] : '?', j->body_len > 1 ? j->body[1] : '?',
           j->body_len > 2 ? j->body[2] : '?');
    jval *root = jparse(j->body, j->body_len);
    if (!root) {
        // A picture is not a page: skip the scan, go for the neighbours.
        bool binary = j->body_len > 3 &&
                      ((unsigned char)j->body[0] == 0xFF || (unsigned char)j->body[0] == 0x89 ||
                       (unsigned char)j->body[0] == 'G' || (unsigned char)j->body[0] == 'B' ||
                       (unsigned char)j->body[0] == 'R');
        if (!binary) collect_candidates(ctx, j->body);
        else ms_log("native: %s answered with a picture", j->in_url ? j->in_url : g_sub);
        try_next(ctx);
        return;
    }
    const jval *list = root->t == JARR ? root : jget(root, "sites");
    if (!jlen(list)) {
        // TVBox configs can also be a list of configs ("urls").
        const jval *urls = jget(root, "urls");
        for (int i = 0; i < jlen(urls); i++) {
            const jval *v = jat(urls, i);
            if (jas_str(v, NULL)) add_candidate(ctx, jas_str(v, ""));
        }
        jfree(root);
        if (ctx->ncand) {
            try_next(ctx);
            return;
        }
        ctx->cb("订阅里没有 sites 列表", ctx->user);
        free(ctx);
        return;
    }

    g_nsites = g_site = 0;
    g_ready = false;
    int skipped = 0;
    for (int i = 0; i < jlen(list) && g_nsites < MAX_SITES; i++) {
        const jval *o = jat(list, i);
        int type = jint(o, "type", 1);
        char api[512];
        str_field(o, "api", api, sizeof api);
        if (!api[0]) continue;
        if (type != 0 && type != 1) {
            skipped++;
            continue;
        }
        nsite *st = &g_sites[g_nsites];
        str_field(o, "key", st->key, sizeof st->key);
        str_field(o, "name", st->name, sizeof st->name);
        cpy(st->api, sizeof st->api, api);
        st->type = type;
        g_nsites++;
    }
    jfree(root);
    if (!g_nsites) {
        char msg[160];
        snprintf(msg, sizeof msg, "订阅里没有可直接访问的站点（跳过 %d 个需要 JAR/引擎的）", skipped);
        ctx->cb(msg, ctx->user);
        free(ctx);
        return;
    }
    ms_log("native: %d usable site(s), using %s", g_nsites, g_sites[0].name);
    load_categories(ctx);
}

static void on_home(http_job *j, void *user) {
    struct sub_ctx *ctx = user;
    bool ok = false;
    const char *err = NULL;
    if (!j->ok) {
        err = j->error ? j->error : "站点没响应";
    } else {
        jval *root = jparse(j->body, j->body_len);
        if (!root) {
            err = "站点返回的不是 JSON";
        } else {
            parse_classes(root);
            jfree(root);
            if (g_ncats > 0) ok = true;
            else err = "站点没有分类";
        }
    }
    if (ok) {
        g_ready = true;
        ms_log("native: %d categories from %s", g_ncats, g_sites[g_site].name);
        ctx->cb(NULL, ctx->user);
        free(ctx);
        return;
    }
    if (ctx->auto_fallback && ctx->site_tries < 5 && g_site + 1 < g_nsites) {
        g_site++;
        ctx->site_tries++;
        ms_log("native: site fallback -> %s (%s)", g_sites[g_site].name, err);
        load_categories(ctx);
        return;
    }
    if (g_ncats == 0 && !err) err = "站点没有分类";
    ctx->cb(err ? err : "站点没响应", ctx->user);
    free(ctx);
}

static void load_categories(struct sub_ctx *ctx) {
    char url[1024];
    query_url(g_sites[g_site].api, "ac=detail", url, sizeof url);
    http_get_abs_timeout(url, 10000, on_home, ctx);
}

void native_load(void (*cb)(const char *err, void *user), void *user) {
    struct sub_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    ctx->auto_fallback = true;
    if (!g_sub[0]) {
        cb("还没填订阅地址", user);
        free(ctx);
        return;
    }
    http_get_abs_timeout(g_sub, 12000, on_subscription_body, ctx);
}

void native_select_site(int idx, void (*cb)(const char *err, void *user), void *user) {
    if (idx < 0 || idx >= g_nsites) {
        if (cb) cb("无效站点", user);
        return;
    }
    struct sub_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    ctx->auto_fallback = false;
    g_site = idx;
    g_ready = false;
    load_categories(ctx);
}

// ---- provider API ----

void native_modes(void (*cb)(ms_mode *modes, int n, const char *err, void *user), void *user) {
    if (!native_ready()) {
        cb(NULL, 0, "本机模式还没加载订阅", user);
        return;
    }
    ms_mode *modes = calloc(1, sizeof *modes);
    if (!modes) {
        cb(NULL, 0, "内存不足", user);
        return;
    }
    cpy(modes[0].id, sizeof modes[0].id, "tvbox");
    cpy(modes[0].name, sizeof modes[0].name, "MyTV");
    cpy(modes[0].label, sizeof modes[0].label, "影视");
    cpy(modes[0].accent, sizeof modes[0].accent, "#3B82F6");
    modes[0].ready = true;
    cb(modes, 1, NULL, user);
}

void native_channels(const char *mode, void (*cb)(ms_channel *chs, int n, const char *err, void *user), void *user) {
    (void)mode;
    if (!native_ready()) {
        cb(NULL, 0, "本机模式还没加载订阅", user);
        return;
    }
    int n = g_ncats;
    ms_channel *chs = n ? calloc((size_t)n, sizeof *chs) : NULL;
    for (int i = 0; i < n && chs; i++) {
        cpy(chs[i].id, sizeof chs[i].id, g_cats[i].id);
        cpy(chs[i].title, sizeof chs[i].title, g_cats[i].name);
    }
    cb(chs, n, NULL, user);
}

struct feed_ctx {
    void (*cb)(ms_feed *feed, const char *err, void *user);
    void *user;
    char channel[64];
    int page;
};

static void on_category(http_job *j, void *user) {
    struct feed_ctx *ctx = user;
    if (!j->ok) {
        ctx->cb(NULL, j->error ? j->error : "分类取不到", ctx->user);
        free(ctx);
        return;
    }
    jval *root = jparse(j->body, j->body_len);
    if (!root) {
        ctx->cb(NULL, "站点返回的不是 JSON", ctx->user);
        free(ctx);
        return;
    }
    char origin[512];
    origin_of(g_sites[g_site].api, origin, sizeof origin);
    ms_card *items = NULL;
    int n = 0;
    parse_cards(root, origin, &items, &n);

    ms_feed *feed = calloc(1, sizeof *feed);
    if (!feed) {
        free(items);
        ctx->cb(NULL, "内存不足", ctx->user);
        jfree(root);
        free(ctx);
        return;
    }
    if (n) {
        feed->shelves = calloc(1, sizeof *feed->shelves);
        if (feed->shelves) {
            ms_shelf *sh = &feed->shelves[feed->nshelves++];
            cpy(sh->id, sizeof sh->id, ctx->channel);
            for (int i = 0; i < g_ncats; i++)
                if (!strcmp(g_cats[i].id, ctx->channel)) cpy(sh->title, sizeof sh->title, g_cats[i].name);
            if (!sh->title[0]) cpy(sh->title, sizeof sh->title, "列表");
            cpy(sh->aspect, sizeof sh->aspect, "2:3");
            sh->items = items;
            sh->nitems = n;
            int pages = jint(root, "pagecount", 0);
            sh->has_more = pages > ctx->page;
            snprintf(sh->cursor, sizeof sh->cursor, "%d", ctx->page + 1);
            feed->has_more = sh->has_more;
            cpy(feed->next_cursor, sizeof feed->next_cursor, sh->cursor);
        } else {
            free(items);
        }
    }
    jfree(root);
    ctx->cb(feed, NULL, ctx->user);
    free(ctx);
}

void native_feed(const char *mode, const char *channel, const char *cursor,
                 void (*cb)(ms_feed *feed, const char *err, void *user), void *user) {
    (void)mode;
    if (!native_ready()) {
        cb(NULL, "本机模式还没加载订阅", user);
        return;
    }
    struct feed_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    cpy(ctx->channel, sizeof ctx->channel, channel ? channel : (g_ncats ? g_cats[0].id : ""));
    ctx->page = (cursor && cursor[0]) ? atoi(cursor) : 1;
    if (ctx->page < 1) ctx->page = 1;

    char q[256], url[1024];
    snprintf(q, sizeof q, "ac=detail&t=%s&pg=%d", ctx->channel, ctx->page);
    query_url(g_sites[g_site].api, q, url, sizeof url);
    http_get_abs(url, on_category, ctx);
}

struct detail_ctx {
    void (*cb)(ms_detail *d, const char *err, void *user);
    void *user;
    char id[64];
};

static void fill_detail(const jval *vod, const char *origin, const char *id, ms_detail *d) {
    card_from_vod(vod, origin, &d->card);
    if (!d->card.id[0]) cpy(d->card.id, sizeof d->card.id, id);
    str_field(vod, "vod_content", d->description, sizeof d->description);
    str_field(vod, "vod_actor", d->actors, sizeof d->actors);
    str_field(vod, "vod_year", d->year, sizeof d->year);
    str_field(vod, "vod_area", d->area, sizeof d->area);
    str_field(vod, "type_name", d->tags, sizeof d->tags);
    routes_from(vod, &d->routes, &d->nroutes);
}

static void on_detail(http_job *j, void *user) {
    struct detail_ctx *ctx = user;
    if (!j->ok) {
        ctx->cb(NULL, j->error ? j->error : "详情取不到", ctx->user);
        free(ctx);
        return;
    }
    jval *root = jparse(j->body, j->body_len);
    const jval *list = root ? jget(root, "list") : NULL;
    const jval *vod = jat(list, 0);
    if (!vod) {
        jfree(root);
        ctx->cb(NULL, "详情里没有条目", ctx->user);
        free(ctx);
        return;
    }
    char origin[512];
    origin_of(g_sites[g_site].api, origin, sizeof origin);
    ms_detail *d = calloc(1, sizeof *d);
    if (!d) {
        jfree(root);
        ctx->cb(NULL, "内存不足", ctx->user);
        free(ctx);
        return;
    }
    fill_detail(vod, origin, ctx->id, d);
    // Keep the routes for play(): the episode id carries the stream URL.
    cache_routes(d->routes, d->nroutes);
    cpy(g_detail_id, sizeof g_detail_id, d->card.id);
    cpy(g_detail_title, sizeof g_detail_title, d->card.title);
    cpy(g_detail_cover, sizeof g_detail_cover, d->card.cover);
    ctx->cb(d, NULL, ctx->user);
    jfree(root);
    free(ctx);
}

void native_detail(const char *mode, const char *id, const char *extra,
                   void (*cb)(ms_detail *d, const char *err, void *user), void *user) {
    (void)mode;
    (void)extra;
    if (!native_ready()) {
        cb(NULL, "本机模式还没加载订阅", user);
        return;
    }
    struct detail_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    cpy(ctx->id, sizeof ctx->id, id);
    char q[256], url[1024];
    snprintf(q, sizeof q, "ac=detail&ids=%s", id);
    query_url(g_sites[g_site].api, q, url, sizeof url);
    http_get_abs(url, on_detail, ctx);
}

void native_play(const char *mode, const char *id, const char *route_id, int episode_index,
                 void (*cb)(ms_play *p, const char *err, void *user), void *user) {
    (void)mode;
    if (!native_ready()) {
        cb(NULL, "本机模式还没加载订阅", user);
        return;
    }
    // Play resolves from the detail cache filled a moment ago.
    if (!g_nroutes || strcmp(g_detail_id, id)) {
        cb(NULL, "先打开详情再播放", user);
        return;
    }
    int ri = route_id && route_id[0] ? atoi(route_id) : 0;
    if (ri < 0 || ri >= g_nroutes) ri = 0;
    ms_route *rt = &g_routes[ri];
    ms_episode *ep = NULL;
    if (rt && rt->neps) {
        for (int i = 0; i < rt->neps; i++)
            if (rt->eps[i].index == episode_index) ep = &rt->eps[i];
        if (!ep) ep = &rt->eps[0];
    }
    if (!ep || !ep->id[0]) {
        cb(NULL, "这一集没有播放地址", user);
        return;
    }
    ms_play *p = calloc(1, sizeof *p);
    if (!p) {
        cb(NULL, "内存不足", user);
        return;
    }
    char origin[512];
    origin_of(g_sites[g_site].api, origin, sizeof origin);
    cpy(p->source, sizeof p->source, "tvbox");
    cpy(p->id, sizeof p->id, id);
    cpy(p->title, sizeof p->title, g_detail_title);
    if (ep->title[0] && strcmp(ep->title, "第1集")) {
        strncat(p->title, " · ", sizeof(p->title) - strlen(p->title) - 1);
        strncat(p->title, ep->title, sizeof(p->title) - strlen(p->title) - 1);
    }
    cpy(p->cover, sizeof p->cover, g_detail_cover);
    cpy(p->stream_url, sizeof p->stream_url, ep->id);
    const char *dot = strrchr(ep->id, '.');
    cpy(p->stream_type, sizeof p->stream_type,
        (dot && !strncasecmp(dot, ".m3u8", 5)) ? "hls"
        : (dot && !strncasecmp(dot, ".mpd", 4)) ? "dash"
                                                : "progressive");
    p->current_episode_index = ep->index;
    p->is_live = false;
    p->aspect_ratio = 16.0 / 9.0;
    // Sites usually want their own Referer; the player passes these to ffmpeg.
    p->hdr_names[p->nhdr] = xstrdup("Referer");
    p->hdr_values[p->nhdr] = xstrdup(origin);
    p->nhdr++;
    p->hdr_names[p->nhdr] = xstrdup("User-Agent");
    p->hdr_values[p->nhdr] = xstrdup(TVBOX_UA);
    p->nhdr++;
    cb(p, NULL, user);
}

struct search_ctx {
    void (*cb)(ms_card *items, int n, const char *err, void *user);
    void *user;
    char text[128];
};

static void on_search(http_job *j, void *user) {
    struct search_ctx *ctx = user;
    if (!j->ok) {
        ctx->cb(NULL, 0, j->error ? j->error : "搜索失败", ctx->user);
        free(ctx);
        return;
    }
    jval *root = jparse(j->body, j->body_len);
    char origin[512];
    origin_of(g_sites[g_site].api, origin, sizeof origin);
    ms_card *items = NULL;
    int n = 0;
    if (root) parse_cards(root, origin, &items, &n);
    jfree(root);
    ctx->cb(items, n, NULL, ctx->user);
    free(ctx);
}

void native_search(const char *mode, const char *text,
                   void (*cb)(ms_card *items, int n, const char *err, void *user), void *user) {
    (void)mode;
    if (!native_ready()) {
        cb(NULL, 0, "本机模式还没加载订阅", user);
        return;
    }
    struct search_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return;
    ctx->cb = cb;
    ctx->user = user;
    cpy(ctx->text, sizeof ctx->text, text);
    char esc[512], q[768], url[1024];
    http_escape(text, esc, sizeof esc);
    snprintf(q, sizeof q, "ac=detail&wd=%s", esc);
    query_url(g_sites[g_site].api, q, url, sizeof url);
    http_get_abs(url, on_search, ctx);
}
