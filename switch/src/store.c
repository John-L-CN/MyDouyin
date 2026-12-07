// store.c - the app's config file and local native-mode watch history.
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "json.h"
#include "util.h"

#define MAX_LOCAL_HISTORY 24

void store_defaults(ms_config *cfg) {
    memset(cfg, 0, sizeof *cfg);
    snprintf(cfg->core, sizeof cfg->core, "http://%s", "192.168.1.21:8090");
    cfg->volume = 80;
    cfg->seek_step = 10;
    cfg->native = true;   // works out of the box: a subscription, no server
    cfg->light_theme = false;
    // Built in, editable: 饭太硬's navigation page, which this client resolves
    // to one of the config links it publishes (see native.c).
    snprintf(cfg->tvbox, sizeof cfg->tvbox, "%s", "http://www.饭太硬.cc/tv");
}

void ensure_data_dir(void) {
#if defined(__SWITCH__)
    mkdir("sdmc:/switch", 0777);
#endif
    mkdir(data_dir(), 0777);
    char logs[700];
    snprintf(logs, sizeof logs, "%s/logs", data_dir());
    mkdir(logs, 0777);
}

void store_load(ms_config *cfg) {
    jval *root = jparse_file(data_path("config.json"));
    if (!root) return;
    const char *s;
    if ((s = jstr(root, "core", ""))[0]) snprintf(cfg->core, sizeof cfg->core, "%s", s);
    if ((s = jstr(root, "token", ""))[0]) snprintf(cfg->token, sizeof cfg->token, "%s", s);
    if ((s = jstr(root, "lastMode", ""))[0]) snprintf(cfg->last_mode, sizeof cfg->last_mode, "%s", s);
    if ((s = jstr(root, "tvbox", ""))[0]) snprintf(cfg->tvbox, sizeof cfg->tvbox, "%s", s);
    if (jget(root, "native")) cfg->native = jbool(root, "native", cfg->native);
    if (jget(root, "lightTheme")) cfg->light_theme = jbool(root, "lightTheme", cfg->light_theme);
    if (jget(root, "volume")) cfg->volume = jint(root, "volume", cfg->volume);
    if (jget(root, "seekStep")) cfg->seek_step = jint(root, "seekStep", cfg->seek_step);
    jfree(root);
}

bool store_save(const ms_config *cfg) {
    jbuf b;
    jbuf_init(&b);
    jbuf_put(&b, "{\"core\":");
    jbuf_json_string(&b, cfg->core);
    jbuf_put(&b, ",\"token\":");
    jbuf_json_string(&b, cfg->token);
    jbuf_put(&b, ",\"lastMode\":");
    jbuf_json_string(&b, cfg->last_mode);
    jbuf_put(&b, ",\"tvbox\":");
    jbuf_json_string(&b, cfg->tvbox);
    jbuf_printf(&b, ",\"native\":%s", cfg->native ? "true" : "false");
    jbuf_printf(&b, ",\"lightTheme\":%s", cfg->light_theme ? "true" : "false");
    jbuf_printf(&b, ",\"volume\":%d,\"seekStep\":%d}", cfg->volume, cfg->seek_step);

    FILE *f = fopen(data_path("config.json"), "wb");
    bool ok = false;
    if (f) {
        size_t n = strlen(jbuf_cstr(&b));
        ok = fwrite(jbuf_cstr(&b), 1, n, f) == n;
        fclose(f);
    }
    jbuf_free(&b);
    return ok;
}

static void cpy_str(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

int store_history_load(ms_card **out, int max_items) {
    *out = NULL;
    jval *root = jparse_file(data_path("history.json"));
    if (!root) return 0;
    const jval *arr = root->t == JARR ? root : jget(root, "items");
    int n = jlen(arr);
    if (max_items > 0 && n > max_items) n = max_items;
    if (n <= 0) { jfree(root); return 0; }
    ms_card *items = calloc((size_t)n, sizeof *items);
    if (!items) { jfree(root); return 0; }
    int k = 0;
    for (int i = 0; i < n; i++) {
        const jval *o = jat(arr, i);
        if (!o) continue;
        ms_card *c = &items[k];
        cpy_str(c->source, sizeof c->source, jstr(o, "source", "tvbox"));
        cpy_str(c->id, sizeof c->id, jstr(o, "id", ""));
        if (!c->id[0]) continue;
        cpy_str(c->title, sizeof c->title, jstr(o, "title", ""));
        cpy_str(c->subtitle, sizeof c->subtitle, jstr(o, "subtitle", ""));
        cpy_str(c->cover, sizeof c->cover, jstr(o, "cover", ""));
        cpy_str(c->aspect, sizeof c->aspect, jstr(o, "aspect", "2:3"));
        cpy_str(c->badge, sizeof c->badge, jstr(o, "badge", ""));
        c->progress_sec = jint(o, "progressSec", 0);
        c->duration_sec = jint(o, "durationSec", 0);
        c->episode = jint(o, "episode", 0);
        c->total_episodes = jint(o, "totalEpisodes", 0);
        k++;
    }
    jfree(root);
    if (k == 0) { free(items); return 0; }
    *out = items;
    return k;
}

void store_history_upsert(const ms_card *card, int pos_sec, int dur_sec, int ep_index) {
    if (!card || !card->id[0]) return;
    ms_card *old = NULL;
    int nold = store_history_load(&old, MAX_LOCAL_HISTORY);

    ms_card list[MAX_LOCAL_HISTORY];
    int n = 0;
    list[n] = *card;
    list[n].progress_sec = pos_sec > 0 ? pos_sec : 0;
    list[n].duration_sec = dur_sec > 0 ? dur_sec : 0;
    list[n].episode = ep_index + 1;
    n++;
    for (int i = 0; i < nold && n < MAX_LOCAL_HISTORY; i++) {
        if (!strcmp(old[i].id, card->id) && !strcmp(old[i].source, card->source)) continue;
        list[n++] = old[i];
    }
    free(old);

    jbuf b;
    jbuf_init(&b);
    jbuf_put(&b, "{\"items\":[");
    for (int i = 0; i < n; i++) {
        if (i) jbuf_put(&b, ",");
        const ms_card *c = &list[i];
        jbuf_put(&b, "{\"source\":"); jbuf_json_string(&b, c->source);
        jbuf_put(&b, ",\"id\":"); jbuf_json_string(&b, c->id);
        jbuf_put(&b, ",\"title\":"); jbuf_json_string(&b, c->title);
        jbuf_put(&b, ",\"subtitle\":"); jbuf_json_string(&b, c->subtitle);
        jbuf_put(&b, ",\"cover\":"); jbuf_json_string(&b, c->cover);
        jbuf_put(&b, ",\"aspect\":"); jbuf_json_string(&b, c->aspect);
        jbuf_put(&b, ",\"badge\":"); jbuf_json_string(&b, c->badge);
        jbuf_printf(&b, ",\"progressSec\":%d,\"durationSec\":%d,\"episode\":%d,\"totalEpisodes\":%d}",
                    c->progress_sec, c->duration_sec, c->episode, c->total_episodes);
    }
    jbuf_put(&b, "]}");
    FILE *f = fopen(data_path("history.json"), "wb");
    if (f) {
        size_t len = strlen(jbuf_cstr(&b));
        fwrite(jbuf_cstr(&b), 1, len, f);
        fclose(f);
    }
    jbuf_free(&b);
}
