// http.c - asynchronous HTTP on one worker thread, over libcurl.
#include "http.h"

#include <SDL2/SDL.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

struct http_inner {
    http_job pub;
    http_method method;
    char *url;
    char *body;
    http_cb cb;
    void *user;
    long timeout_ms;   // 0: the 30 s default
    bool cancelled;
    struct http_inner *next;
};

static char g_base[512] = "";
static char g_token[256] = "";

static SDL_mutex *g_mu;
static SDL_cond *g_cv;
static SDL_Thread *g_thread;
static struct http_inner *g_queue;   // pending, FIFO
static struct http_inner *g_done;    // finished, waiting for the main thread
static bool g_quit;
static bool g_curl_inited = false;
static int g_next_id = 1;
static int g_pending;

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *user) {
    sbuf *b = user;
    sb_putn(b, ptr, size * nmemb);
    return size * nmemb;
}

static void free_job(struct http_inner *job) {
    if (!job) return;
    free(job->url);
    free(job->body);
    free(job->pub.body);
    free(job->pub.error);
    free(job);
}

static void run_job(struct http_inner *job) {
    CURL *c = curl_easy_init();
    sbuf body;
    sb_init(&body);
    job->pub.ok = false;
    job->pub.status = 0;
    struct curl_slist *hdr = NULL;
    if (!c) {
        job->pub.error = xstrdup("curl_easy_init failed");
        goto out;
    }
    hdr = curl_slist_append(hdr, "Accept: application/json, */*");
    hdr = curl_slist_append(hdr, "User-Agent: " MS_APP_NAME "/" MS_VERSION);
    if (job->body) hdr = curl_slist_append(hdr, "Content-Type: application/json");
    // A host like 饭太硬.cc becomes xn--sss604efuw.cc: libcurl on the console is
    // not built with IDN, and the user may well type the Chinese form.
    char ascii[2048];
    curl_easy_setopt(c, CURLOPT_URL, util_url_ascii(job->url, ascii, sizeof ascii));
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, job->timeout_ms > 0 ? job->timeout_ms : 30000L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
#if defined(__SWITCH__)
    // The core is plain HTTP on the LAN; a TLS peer would need a CA store the
    // app does not carry.
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
#endif
    switch (job->method) {
    case HTTP_POST:
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, job->body ? job->body : "");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)(job->body ? strlen(job->body) : 0));
        break;
    case HTTP_PUT:
        curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "PUT");
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, job->body ? job->body : "");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)(job->body ? strlen(job->body) : 0));
        break;
    case HTTP_DELETE:
        curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "DELETE");
        break;
    default:
        break;
    }

    CURLcode rc = curl_easy_perform(c);
    if (rc != CURLE_OK) {
        job->pub.error = xstrdup(curl_easy_strerror(rc));
    } else {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &job->pub.status);
        job->pub.ok = job->pub.status >= 200 && job->pub.status < 300;
        if (!job->pub.ok) {
            char msg[128];
            snprintf(msg, sizeof msg, "HTTP %ld", job->pub.status);
            job->pub.error = xstrdup(msg);
        }
    }
    curl_slist_free_all(hdr);
    curl_easy_cleanup(c);
out:
    job->pub.body = body.p ? body.p : xstrdup("");
    job->pub.body_len = body.len;
    body.p = NULL;
    sb_free(&body);
    if (!job->pub.body) {
        job->pub.body = xstrdup("");
        job->pub.body_len = 0;
    }
}

static int worker(void *unused) {
    (void)unused;
    for (;;) {
        SDL_LockMutex(g_mu);
        while (!g_quit && !g_queue) SDL_CondWait(g_cv, g_mu);
        if (g_quit) { SDL_UnlockMutex(g_mu); break; }
        struct http_inner *job = g_queue;
        g_queue = job->next;
        job->next = NULL;
        SDL_UnlockMutex(g_mu);

        run_job(job);

        SDL_LockMutex(g_mu);
        job->next = g_done;
        g_done = job;
        SDL_CondSignal(g_cv);
        SDL_UnlockMutex(g_mu);
    }
    return 0;
}

void http_init(void) {
    if (!g_curl_inited) {
        CURLcode crc = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (crc != CURLE_OK) ms_log("http: curl_global_init failed: %d", (int)crc);
        else g_curl_inited = true;
    }
    if (!g_mu) {
        g_mu = SDL_CreateMutex();
        g_cv = SDL_CreateCond();
    }
    g_quit = false;
    if (!g_thread) g_thread = SDL_CreateThread(worker, "myswitch-http", NULL);
}

void http_shutdown(void) {
    if (!g_mu) return;
    SDL_LockMutex(g_mu);
    g_quit = true;
    SDL_CondBroadcast(g_cv);
    SDL_UnlockMutex(g_mu);
    if (g_thread) SDL_WaitThread(g_thread, NULL);
    g_thread = NULL;
    SDL_LockMutex(g_mu);
    struct http_inner *job = g_queue;
    while (job) { struct http_inner *n = job->next; free_job(job); job = n; }
    g_queue = NULL;
    job = g_done;
    while (job) { struct http_inner *n = job->next; free_job(job); job = n; }
    g_done = NULL;
    g_pending = 0;
    SDL_UnlockMutex(g_mu);
    if (g_curl_inited) {
        curl_global_cleanup();
        g_curl_inited = false;
    }
}

void http_set_endpoint(const char *base, const char *token) {
    snprintf(g_base, sizeof g_base, "%s", base ? base : "");
    size_t n = strlen(g_base);
    while (n && g_base[n - 1] == '/') g_base[--n] = 0;
    snprintf(g_token, sizeof g_token, "%s", token ? token : "");
}

const char *http_base(void) { return g_base; }
const char *http_token(void) { return g_token; }

char *http_escape(const char *s, char *buf, size_t cap) {
    CURL *c = curl_easy_init();
    if (!c) { snprintf(buf, cap, "%s", s ? s : ""); return buf; }
    char *esc = curl_easy_escape(c, s ? s : "", 0);
    snprintf(buf, cap, "%s", esc ? esc : "");
    curl_free(esc);
    curl_easy_cleanup(c);
    return buf;
}

static char *build_url(const char *path, bool absolute) {
    sbuf b;
    sb_init(&b);
    sb_put(&b, absolute ? "" : g_base);
    sb_put(&b, path);
    if (!absolute && g_token[0] && !strstr(path, "token=")) {
        sb_put(&b, strchr(path, '?') ? "&token=" : "?token=");
        sb_put(&b, g_token);
    }
    return b.p ? b.p : xstrdup("");
}

static http_job *enqueue_timeout(http_method method, const char *path, bool absolute, const char *body,
                                 long timeout_ms, http_cb cb, void *user) {
    if (!g_mu) http_init();
    struct http_inner *job = calloc(1, sizeof *job);
    if (!job) return NULL;
    job->pub.id = g_next_id++;
    job->pub.user = user;
    job->method = method;
    job->url = build_url(path, absolute);
    job->body = body ? xstrdup(body) : NULL;
    job->pub.in_url = job->url;
    job->cb = cb;
    job->user = user;
    job->timeout_ms = timeout_ms;

    SDL_LockMutex(g_mu);
    if (!g_queue) {
        g_queue = job;
    } else {
        struct http_inner *t = g_queue;
        while (t->next) t = t->next;
        t->next = job;
    }
    g_pending++;
    SDL_CondSignal(g_cv);
    SDL_UnlockMutex(g_mu);
    return &job->pub;
}

static http_job *enqueue(http_method method, const char *path, bool absolute, const char *body,
                         http_cb cb, void *user) {
    return enqueue_timeout(method, path, absolute, body, 0, cb, user);
}

http_job *http_get(const char *path, http_cb cb, void *user) {
    return enqueue(HTTP_GET, path, false, NULL, cb, user);
}

http_job *http_get_abs(const char *url, http_cb cb, void *user) {
    return enqueue(HTTP_GET, url, true, NULL, cb, user);
}

http_job *http_get_abs_timeout(const char *url, long timeout_ms, http_cb cb, void *user) {
    return enqueue_timeout(HTTP_GET, url, true, NULL, timeout_ms, cb, user);
}

http_job *http_post(const char *path, const char *json, http_cb cb, void *user) {
    return enqueue(HTTP_POST, path, false, json, cb, user);
}

http_job *http_delete(const char *path, http_cb cb, void *user) {
    return enqueue(HTTP_DELETE, path, false, NULL, cb, user);
}

void http_cancel(void *user) {
    if (!g_mu) return;
    SDL_LockMutex(g_mu);
    for (struct http_inner *job = g_queue; job; job = job->next)
        if (job->user == user) job->cancelled = true;
    for (struct http_inner *job = g_done; job; job = job->next)
        if (job->user == user) job->cancelled = true;
    SDL_UnlockMutex(g_mu);
}

void http_poll(void) {
    if (!g_mu) return;
    SDL_LockMutex(g_mu);
    struct http_inner *done = g_done;
    g_done = NULL;
    g_pending -= 0; // adjusted per job below
    SDL_UnlockMutex(g_mu);

    while (done) {
        struct http_inner *job = done;
        done = job->next;
        job->next = NULL;
        bool run = !job->cancelled;
        SDL_LockMutex(g_mu);
        if (g_pending > 0) g_pending--;
        SDL_UnlockMutex(g_mu);
        if (run && job->cb) job->cb(&job->pub, job->user);
        free_job(job);
    }
}

bool http_busy(void) {
    if (!g_mu) return false;
    SDL_LockMutex(g_mu);
    int n = g_pending;
    SDL_UnlockMutex(g_mu);
    return n > 0;
}
