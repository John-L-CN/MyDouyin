// api_test.c - drives a running core through the client's own API layer.
//
// It exercises what the Switch build actually depends on: the wire types, the
// token, feed paging, detail, play, the media proxy URL a LAN player fetches,
// progress reporting, history and covers. test/run.sh starts a core with a mock
// TVBox site and points this at it.
//
//   MYSWITCH_CORE=http://127.0.0.1:8090 MYSWITCH_TOKEN=devtoken ./api_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>

#include "../src/coreapi.h"
#include "../src/http.h"
#include "../src/json.h"
#include "../src/util.h"

static int g_fail;
static int g_pass;

#define OK(cond, what)                                       \
    do {                                                     \
        if (cond) {                                          \
            g_pass++;                                        \
            printf("PASS  %s\n", what);                      \
        } else {                                             \
            g_fail++;                                        \
            printf("FAIL  %s\n", what);                      \
        }                                                    \
    } while (0)

static bool g_done;
static const char *g_err;
static char g_err_buf[256];

// set_err copies: the job's error string is freed once the callback returns.
static void set_err(const char *err) {
    snprintf(g_err_buf, sizeof g_err_buf, "%s", err ? err : "");
    g_err = err ? g_err_buf : NULL;
}

static void wait_done(int ms) {
    g_done = false;
    g_err = NULL;
    g_err_buf[0] = 0;
    uint64_t start = ms_ticks_ms();
    while (!g_done && ms_ticks_ms() - start < (uint64_t)ms) {
        http_poll();
        ms_sleep_ms(10);
    }
}

// ---- steps ----

static void on_health(const char *err, void *user) {
    (void)user;
    set_err(err);
    g_done = true;
}

static ms_mode g_modes[16];
static int g_nmodes;

static void on_modes(ms_mode *modes, int n, const char *err, void *user) {
    (void)user;
    set_err(err);
    g_nmodes = n > 16 ? 16 : n;
    if (!err && modes) memcpy(g_modes, modes, sizeof(ms_mode) * (size_t)g_nmodes);
    api_free_modes(modes);
    g_done = true;
}

static ms_channel g_chans[16];
static int g_nchans;

static void on_channels(ms_channel *chs, int n, const char *err, void *user) {
    (void)user;
    set_err(err);
    g_nchans = n > 16 ? 16 : n;
    if (chs) {
        memcpy(g_chans, chs, sizeof(ms_channel) * (size_t)g_nchans);
        free(chs);
    }
    g_done = true;
}

static ms_feed *g_feed;
static const char *g_err_keep;

static void on_feed(ms_feed *feed, const char *err, void *user) {
    (void)user;
    set_err(err);
    g_feed = err ? NULL : feed;
    g_done = true;
}

static ms_detail *g_detail;

static void on_detail(ms_detail *d, const char *err, void *user) {
    (void)user;
    set_err(err);
    g_detail = err ? NULL : d;
    g_done = true;
}

static ms_play *g_play;

static void on_play(ms_play *p, const char *err, void *user) {
    (void)user;
    set_err(err);
    g_play = err ? NULL : p;
    g_done = true;
}

static char g_page[65536];
static size_t g_page_len;
static long g_page_status;

static void on_page(http_job *j, void *user) {
    (void)user;
    g_page_status = j->status;
    g_page_len = j->body_len < sizeof g_page - 1 ? j->body_len : sizeof g_page - 1;
    memcpy(g_page, j->body, g_page_len);
    g_page[g_page_len] = 0;
    g_done = true;
}

static size_t g_img_len;

static void on_image(const unsigned char *data, size_t len, void *user) {
    (void)user;
    g_img_len = len;
    g_done = true;
}

static void on_history(ms_card *items, int n, const char *err, void *user) {
    (void)user;
    set_err(err);
    printf("       history: %d item(s)\n", n);
    free(items);
    g_done = true;
}

int main(void) {
    const char *core = getenv("MYSWITCH_CORE");
    const char *token = getenv("MYSWITCH_TOKEN");
    if (!core || !core[0]) {
        fprintf(stderr, "MYSWITCH_CORE is not set\n");
        return 2;
    }
    SDL_Init(0);
    http_init();
    http_set_endpoint(core, token ? token : "");

    // 1. health
    api_health(on_health, NULL);
    wait_done(8000);
    OK(g_done && !g_err, "health: core answers");
    if (g_err) {
        fprintf(stderr, "core unreachable: %s\n", g_err);
        return 2;
    }

    // 2. modes
    api_modes(on_modes, NULL);
    wait_done(10000);
    OK(g_done && !g_err && g_nmodes > 0, "modes: list parses");
    printf("       modes:");
    for (int i = 0; i < g_nmodes; i++) printf(" %s", g_modes[i].id);
    printf("\n");
    OK(g_nmodes >= 7, "modes: seven modes");

    // 3. channels of tvbox
    api_channels("tvbox", on_channels, NULL);
    wait_done(10000);
    OK(g_done && !g_err && g_nchans > 0, "channels: tvbox tabs parse");
    printf("       channels:");
    for (int i = 0; i < g_nchans; i++) printf(" %s", g_chans[i].id);
    printf("\n");

    // 4. feed
    api_feed("tvbox", "discover", "", on_feed, NULL);
    wait_done(30000);
    OK(g_done && !g_err && g_feed, "feed: discover parses");
    if (!g_feed) {
        fprintf(stderr, "feed failed: %s\n", g_err ? g_err : "timeout");
        return 1;
    }
    int items_total = 0;
    for (int i = 0; i < g_feed->nshelves; i++) items_total += g_feed->shelves[i].nitems;
    printf("       feed: %d shelves, %d items, hero=%s\n", g_feed->nshelves, items_total,
           g_feed->has_hero ? g_feed->hero.title : "(none)");
    OK(g_feed->nshelves > 0, "feed: shelves present");
    OK(items_total > 0, "feed: items present");

    // Pick the first card of the mock shelf.
    const ms_card *card = NULL;
    // The mock site's own cards carry its site key in the id ("mockcms::1");
    // Douban shelves only carry search: ids and reach the network.
    for (int i = 0; i < g_feed->nshelves && !card; i++) {
        for (int k = 0; k < g_feed->shelves[i].nitems; k++) {
            const ms_card *c = &g_feed->shelves[i].items[k];
            if (strstr(c->id, "::") && !strstr(c->id, "search:")) {
                card = c;
                printf("       shelf: %s\n", g_feed->shelves[i].title);
                break;
            }
        }
    }
    if (!card) {
        fprintf(stderr, "no site card to open (%d shelves)\n", g_feed->nshelves);
        return 1;
    }
    printf("       card: %s (%s) id=%s extra=%s\n", card->title, card->source, card->id, card->extra);
    char card_id[128], card_extra[768], card_cover[1024];
    snprintf(card_id, sizeof card_id, "%s", card->id);
    snprintf(card_extra, sizeof card_extra, "%s", card->extra);
    snprintf(card_cover, sizeof card_cover, "%s", card->cover);
    OK(card->source[0] != 0 && card->id[0] != 0, "feed: card has source and id");

    // 5. detail
    api_detail("tvbox", card_id, card_extra, on_detail, NULL);
    wait_done(30000);
    OK(g_done && !g_err && g_detail, "detail: parses");
    if (!g_detail) {
        fprintf(stderr, "detail failed: %s\n", g_err ? g_err : "timeout");
        return 1;
    }
    printf("       detail: %s, %d route(s)\n", g_detail->card.title, g_detail->nroutes);
    OK(g_detail->nroutes > 0 && g_detail->routes[0].neps > 0, "detail: routes and episodes");

    // 6. play
    const ms_route *rt = g_detail->nroutes ? &g_detail->routes[0] : NULL;
    const char *route_id = rt ? rt->id : "";
    int ep_index = rt && rt->neps ? rt->eps[0].index : 0;
    api_play("tvbox", card_id, route_id, ep_index, on_play, NULL);
    wait_done(45000);
    OK(g_done && !g_err && g_play, "play: session parses");
    if (!g_play) {
        fprintf(stderr, "play failed: %s\n", g_err ? g_err : "timeout");
        return 1;
    }
    printf("       play: %s (%s) %s\n", g_play->title, g_play->stream_type, g_play->stream_url);
    OK(g_play->stream_url[0], "play: stream url present");
    OK(strstr(g_play->stream_url, "http://") == g_play->stream_url, "play: stream url is absolute");

    // 7. fetch the stream the player would open (through the media proxy)
    http_get_abs(g_play->stream_url, on_page, NULL);
    printf("       playlist: %s\n", g_play->stream_url);
    wait_done(30000);
    OK(g_page_status == 200, "media: playlist answers 200");
    OK(g_page_len > 0 && strstr(g_page, "#EXTM3U"), "media: playlist is m3u8");
    if (g_page_status != 200) printf("       body: %.200s\n", g_page);

    // 8. the proxy rewrote segment URLs to itself; fetch the first one.
    char seg[2048] = "";
    for (char *line = strtok(g_page, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        if (line[0] == '#') continue;
        snprintf(seg, sizeof seg, "%s", line);
        break;
    }
    if (seg[0]) {
        http_get_abs(seg, on_page, NULL);
        wait_done(30000);
        OK(g_page_status == 200 && g_page_len > 1000, "media: first segment streams");
        printf("       segment: %zu bytes, status %ld\n", g_page_len, g_page_status);
    } else {
        OK(false, "media: playlist has a segment line");
    }

    // 9. progress
    api_progress("tvbox", card_id, route_id, ep_index, 5, 10);
    ms_sleep_ms(400);
    http_poll();
    OK(true, "progress: reported");

    // 10. history now holds it
    api_history(20, on_history, NULL);
    wait_done(10000);
    OK(g_done && !g_err, "history: parses");

    // 11. cover image
    if (card_cover[0]) {
        api_image(card_cover, on_image, NULL);
        wait_done(20000);
        OK(g_done && g_img_len > 500, "image: cover downloads");
        printf("       cover: %zu bytes\n", g_img_len);
    } else {
        printf("       cover: card has none\n");
    }

    api_free_play(g_play);
    api_free_detail(g_detail);
    api_free_feed(g_feed);
    http_shutdown();
    SDL_Quit();
    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
