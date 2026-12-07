// util.c - logging, growable strings, UTF-8 helpers and paths.
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__SWITCH__)
#include <switch.h>
#else
#include <pthread.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#endif

static char g_data_dir[512] = "";
static char g_log_path[600] = "";
#if defined(__SWITCH__)
static Mutex g_log_mu = 0;
#else
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
#endif

static void log_lock(void) {
#if defined(__SWITCH__)
    mutexLock(&g_log_mu);
#else
    pthread_mutex_lock(&g_log_mu);
#endif
}

static void log_unlock(void) {
#if defined(__SWITCH__)
    mutexUnlock(&g_log_mu);
#else
    pthread_mutex_unlock(&g_log_mu);
#endif
}

void sb_init(sbuf *b) { b->p = NULL; b->len = b->cap = 0; }

void sb_free(sbuf *b) {
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

void sb_clear(sbuf *b) {
    b->len = 0;
    if (b->p) b->p[0] = 0;
}

static void sb_reserve(sbuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 128;
    while (cap < b->len + extra + 1) cap *= 2;
    char *p = realloc(b->p, cap);
    if (!p) return;
    b->p = p;
    b->cap = cap;
}

void sb_putn(sbuf *b, const char *s, size_t n) {
    if (!s || !n) return;
    sb_reserve(b, n);
    if (!b->p) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

void sb_put(sbuf *b, const char *s) {
    if (s) sb_putn(b, s, strlen(s));
}

void sb_printf(sbuf *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        sb_putn(b, tmp, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    if (!big) return;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_putn(b, big, (size_t)n);
    free(big);
}

const char *sb_cstr(sbuf *b) { return b->p ? b->p : ""; }

void ms_log_init(const char *path) {
    if (!path) return;
    log_lock();
    snprintf(g_log_path, sizeof g_log_path, "%s", path);
    FILE *f = fopen(g_log_path, "w");
    if (f) fclose(f);
    log_unlock();
}

void ms_log(const char *fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);

    log_lock();
    char stamp[32];
    time_t now = time(NULL);
    struct tm tmv;
#if defined(__SWITCH__)
    struct tm *lt = localtime(&now);
    if (lt) {
        tmv = *lt;
        strftime(stamp, sizeof stamp, "%H:%M:%S", &tmv);
    } else {
        snprintf(stamp, sizeof stamp, "00:00:00");
    }
#else
    if (localtime_r(&now, &tmv)) {
        strftime(stamp, sizeof stamp, "%H:%M:%S", &tmv);
    } else {
        snprintf(stamp, sizeof stamp, "00:00:00");
    }
#endif
    printf("[%s] %s\n", stamp, line);
    fflush(stdout);
    if (g_log_path[0]) {
        FILE *f = fopen(g_log_path, "a");
        if (f) {
            fprintf(f, "[%s] %s\n", stamp, line);
            fclose(f);
        }
    }
    log_unlock();
}

uint64_t ms_ticks_ms(void) {
#if defined(__SWITCH__)
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
#endif
}

void ms_sleep_ms(int ms) {
#if defined(__SWITCH__)
    svcSleepThread((int64_t)ms * 1000000ll);
#else
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

void ms_clock_hm(char *out, size_t cap) {
    if (!out || !cap) return;
    time_t now = time(NULL);
    struct tm tmv;
#if defined(__SWITCH__)
    struct tm *lt = localtime(&now);
    if (!lt) { snprintf(out, cap, "--:--"); return; }
    tmv = *lt;
#else
    if (!localtime_r(&now, &tmv)) { snprintf(out, cap, "--:--"); return; }
#endif
    strftime(out, cap, "%H:%M", &tmv);
}

void data_dir_set(const char *dir) {
    if (!dir || !dir[0]) return;   // keep the platform default
    snprintf(g_data_dir, sizeof g_data_dir, "%s", dir);
}

const char *data_dir(void) {
    if (!g_data_dir[0]) {
#if defined(__SWITCH__)
        snprintf(g_data_dir, sizeof g_data_dir, "sdmc:/switch/" MS_APP_NAME);
#else
        const char *home = getenv("MYSWITCH_HOME");
        snprintf(g_data_dir, sizeof g_data_dir, "%s", home ? home : "./.myswitch");
#endif
    }
    return g_data_dir;
}

const char *data_path(const char *name) {
    static char path[4][768];
    static int slot = 0;
    char *out = path[slot = (slot + 1) % 4];
    snprintf(out, 768, "%s/%s", data_dir(), name);
    return out;
}

unsigned utf8_decode(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    if (!s || !*s) return 0;
    unsigned cp;
    int extra;
    if (*s < 0x80) { cp = *s; extra = 0; }
    else if ((*s & 0xE0) == 0xC0) { cp = *s & 0x1F; extra = 1; }
    else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0F; extra = 2; }
    else if ((*s & 0xF8) == 0xF0) { cp = *s & 0x07; extra = 3; }
    else { (*p)++; return 0xFFFD; }
    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) { *p += i; return 0xFFFD; }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p += extra + 1;
    return cp;
}

int utf8_count(const char *s) {
    int n = 0;
    const char *p = s;
    while (*p) {
        if (((const unsigned char)*p & 0xC0) != 0x80) n++;
        p++;
    }
    return n;
}

const char *utf8_at(const char *s, int n) {
    if (!s) return "";
    const char *p = s;
    for (int i = 0; i < n && *p; i++) {
        utf8_decode(&p);
    }
    return p;
}

void utf8_prefix(const char *s, int max_cp, char *out, size_t out_cap) {
    if (!out || !out_cap) return;
    if (!s) { out[0] = 0; return; }
    if (max_cp <= 1) { out[0] = 0; return; }
    if (utf8_count(s) <= max_cp) { snprintf(out, out_cap, "%s", s); return; }
    const char *cut = utf8_at(s, max_cp - 1);
    size_t n = (size_t)(cut - s);
    while (n + 4 > out_cap && n > 0) {
        n--;
        while (n > 0 && (((const unsigned char)s[n] & 0xC0) == 0x80)) n--;
    }
    memcpy(out, s, n);
    if (n + 4 <= out_cap) {
        memcpy(out + n, "…", 3);
        out[n + 3] = 0;
    } else {
        out[n] = 0;
    }
}

char *xstrdup(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

void *xrealloc(void *p, size_t n) { return realloc(p, n); }

// ---- IDN: just enough punycode (RFC 3492) for a host label ----

static unsigned adapt_bias(unsigned delta, unsigned numpoints, int first) {
    delta = first ? delta / 700 : delta / 2;
    delta += delta / numpoints;
    unsigned k = 0;
    while (delta > 455) {
        delta /= 35;
        k += 36;
    }
    return k + (36 * delta) / (delta + 38);
}

static char puny_digit(unsigned d) { return (char)(d < 26 ? 'a' + d : '0' + d - 26); }

// puny_label encodes one label of Unicode code points into out.
static int puny_label(const unsigned *cp, int n, char *out, size_t cap) {
    size_t o = 0;
    unsigned basic = 0;
    for (int i = 0; i < n; i++) {
        if (cp[i] < 0x80) {
            if (o + 1 >= cap) return -1;
            out[o++] = (char)cp[i];
            basic++;
        }
    }
    if (basic) {
        if (o + 1 >= cap) return -1;
        out[o++] = '-';
    }
    unsigned dl = 0, bias = 72, nn = 0x80, h = basic;
    while (h < (unsigned)n) {
        unsigned m = 0xFFFFFFFFu;
        for (int i = 0; i < n; i++)
            if (cp[i] >= nn && cp[i] < m) m = cp[i];
        if ((m - nn) > (0xFFFFFFFFu - dl) / (h + 1)) return -1;
        dl += (m - nn) * (h + 1);
        nn = m;
        for (int i = 0; i < n; i++) {
            if (cp[i] < nn && ++dl == 0) return -1;
            if (cp[i] == nn) {
                unsigned q = dl;
                for (unsigned k = 36;; k += 36) {
                    unsigned t = k <= bias ? 1 : (k >= bias + 26 ? 26 : k - bias);
                    if (q < t) break;
                    if (o + 1 >= cap) return -1;
                    out[o++] = puny_digit(t + (q - t) % (36 - t));
                    q = (q - t) / (36 - t);
                }
                if (o + 1 >= cap) return -1;
                out[o++] = puny_digit(q);
                bias = adapt_bias(dl, h + 1, h == basic);
                dl = 0;
                h++;
            }
        }
        dl++;
        nn++;
    }
    out[o] = 0;
    return (int)o;
}

const char *util_url_ascii(const char *url, char *out, size_t cap) {
    if (!url) {
        out[0] = 0;
        return out;
    }
    const char *scheme = strstr(url, "://");
    if (!scheme) {
        snprintf(out, cap, "%s", url);
        return out;
    }
    const char *host = scheme + 3;
    const char *host_end = host + strcspn(host, "/:?#");
    bool idn = false;
    for (const char *p = host; p < host_end; p++)
        if ((unsigned char)*p >= 0x80) idn = true;
    if (!idn) {
        snprintf(out, cap, "%s", url);
        return out;
    }

    sbuf b;
    sb_init(&b);
    sb_putn(&b, url, (size_t)(host - url));
    const char *label = host;
    while (label <= host_end) {
        const char *dot = memchr(label, '.', (size_t)(host_end - label));
        const char *label_end = dot ? dot : host_end;
        unsigned cp[64];
        int n = 0;
        bool ascii = true;
        const char *p = label;
        while (p < label_end && n < 64) {
            unsigned c = utf8_decode(&p);
            if (c >= 0x80) ascii = false;
            cp[n++] = c;
        }
        if (ascii) {
            sb_putn(&b, label, (size_t)(label_end - label));
        } else {
            char enc[128];
            if (puny_label(cp, n, enc, sizeof enc) > 0) {
                sb_put(&b, "xn--");
                sb_put(&b, enc);
            } else {
                sb_putn(&b, label, (size_t)(label_end - label));
            }
        }
        if (!dot) break;
        sb_put(&b, ".");
        label = dot + 1;
    }
    sb_put(&b, host_end);
    snprintf(out, cap, "%s", sb_cstr(&b));
    sb_free(&b);
    return out;
}
