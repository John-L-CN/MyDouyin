// json.c - recursive-descent JSON parser and a small growing buffer.
#include "json.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p;
    const char *end;
    int depth;
} jparser;

static jval *jparse_value(jparser *ps);

static jval *jnew(jtype t) {
    jval *v = calloc(1, sizeof *v);
    if (v) v->t = t;
    return v;
}

void jfree(jval *v) {
    if (!v) return;
    if (v->t == JSTR) free(v->s);
    for (int i = 0; i < v->n; i++) {
        if (v->keys) free(v->keys[i]);
        jfree(v->items[i]);
    }
    free(v->keys);
    free(v->items);
    free(v);
}

static void skip_ws(jparser *ps) {
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ps->p++; continue; }
        break;
    }
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// utf8_put encodes cp and returns the bytes written.
static int utf8_put(char *out, unsigned cp) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

// jparse_string returns a malloc'd UTF-8 string or NULL.
static char *jparse_string(jparser *ps) {
    if (ps->p >= ps->end || *ps->p != '"') return NULL;
    ps->p++;
    size_t cap = 32, len = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    while (ps->p < ps->end) {
        char c = *ps->p++;
        if (c == '"') { out[len] = 0; return out; }
        if (c != '\\') {
            if (len + 2 > cap) { cap *= 2; out = realloc(out, cap); if (!out) return NULL; }
            out[len++] = c;
            continue;
        }
        if (ps->p >= ps->end) break;
        char e = *ps->p++;
        char tmp[8];
        int tn = 1;
        switch (e) {
        case 'n': tmp[0] = '\n'; break;
        case 't': tmp[0] = '\t'; break;
        case 'r': tmp[0] = '\r'; break;
        case 'b': tmp[0] = '\b'; break;
        case 'f': tmp[0] = '\f'; break;
        case '/': tmp[0] = '/'; break;
        case '\\': tmp[0] = '\\'; break;
        case '"': tmp[0] = '"'; break;
        case 'u': {
            unsigned cp = 0;
            for (int i = 0; i < 4 && ps->p < ps->end; i++) {
                int h = hexval(*ps->p++);
                if (h < 0) { free(out); return NULL; }
                cp = cp * 16 + (unsigned)h;
            }
            if (cp >= 0xD800 && cp <= 0xDBFF && ps->end - ps->p >= 6 && ps->p[0] == '\\' && ps->p[1] == 'u') {
                unsigned lo = 0;
                const char *save = ps->p;
                ps->p += 2;
                bool ok = true;
                for (int i = 0; i < 4; i++) {
                    int h = hexval(*ps->p++);
                    if (h < 0) { ok = false; break; }
                    lo = lo * 16 + (unsigned)h;
                }
                if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else {
                    ps->p = save;
                }
            }
            tn = utf8_put(tmp, cp);
            break;
        }
        default:
            free(out);
            return NULL;
        }
        if (len + (size_t)tn + 1 > cap) {
            cap = (cap + (size_t)tn) * 2;
            out = realloc(out, cap);
            if (!out) return NULL;
        }
        memcpy(out + len, tmp, (size_t)tn);
        len += (size_t)tn;
    }
    free(out);
    return NULL;
}

static jval *jparse_value(jparser *ps) {
    skip_ws(ps);
    if (ps->p >= ps->end) return NULL;
    char c = *ps->p;
    if (c == '{') {
        ps->p++;
        if (++ps->depth > 64) return NULL;
        jval *v = jnew(JOBJ);
        if (!v) return NULL;
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == '}') { ps->p++; ps->depth--; return v; }
        for (;;) {
            skip_ws(ps);
            char *key = jparse_string(ps);
            if (!key) { jfree(v); return NULL; }
            skip_ws(ps);
            if (ps->p >= ps->end || *ps->p != ':') { free(key); jfree(v); return NULL; }
            ps->p++;
            jval *item = jparse_value(ps);
            if (!item) { free(key); jfree(v); return NULL; }
            v->items = realloc(v->items, sizeof *v->items * (size_t)(v->n + 1));
            v->keys = realloc(v->keys, sizeof *v->keys * (size_t)(v->n + 1));
            if (!v->items || !v->keys) { free(key); jfree(item); jfree(v); return NULL; }
            v->keys[v->n] = key;
            v->items[v->n] = item;
            v->n++;
            skip_ws(ps);
            if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
            if (ps->p < ps->end && *ps->p == '}') { ps->p++; ps->depth--; return v; }
            jfree(v);
            return NULL;
        }
    }
    if (c == '[') {
        ps->p++;
        if (++ps->depth > 64) return NULL;
        jval *v = jnew(JARR);
        if (!v) return NULL;
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ']') { ps->p++; ps->depth--; return v; }
        for (;;) {
            jval *item = jparse_value(ps);
            if (!item) { jfree(v); return NULL; }
            v->items = realloc(v->items, sizeof *v->items * (size_t)(v->n + 1));
            if (!v->items) { jfree(item); jfree(v); return NULL; }
            v->items[v->n++] = item;
            skip_ws(ps);
            if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
            if (ps->p < ps->end && *ps->p == ']') { ps->p++; ps->depth--; return v; }
            jfree(v);
            return NULL;
        }
    }
    if (c == '"') {
        char *s = jparse_string(ps);
        if (!s) return NULL;
        jval *v = jnew(JSTR);
        if (!v) { free(s); return NULL; }
        v->s = s;
        return v;
    }
    if (!strncmp(ps->p, "true", 4)) { ps->p += 4; jval *v = jnew(JBOOL); if (v) v->b = true; return v; }
    if (!strncmp(ps->p, "false", 5)) { ps->p += 5; jval *v = jnew(JBOOL); if (v) v->b = false; return v; }
    if (!strncmp(ps->p, "null", 4)) { ps->p += 4; return jnew(JNULL); }
    if (c == '-' || (c >= '0' && c <= '9')) {
        char *endp = NULL;
        double d = strtod(ps->p, &endp);
        if (endp == ps->p) return NULL;
        ps->p = endp;
        jval *v = jnew(JNUM);
        if (v) v->num = d;
        return v;
    }
    return NULL;
}

jval *jparse(const char *text, size_t len) {
    if (!text) return NULL;
    jparser ps = { text, text + len, 0 };
    jval *v = jparse_value(&ps);
    if (!v) return NULL;
    return v;
}

jval *jparse_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n < 0 || n > 8 * 1024 * 1024) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    jval *v = jparse(buf, got);
    free(buf);
    return v;
}

jval *jget(const jval *obj, const char *key) {
    if (!obj || obj->t != JOBJ || !key) return NULL;
    for (int i = 0; i < obj->n; i++)
        if (obj->keys[i] && !strcmp(obj->keys[i], key)) return obj->items[i];
    return NULL;
}

jval *jat(const jval *arr, int i) {
    if (!arr || (arr->t != JARR && arr->t != JOBJ) || i < 0 || i >= arr->n) return NULL;
    return arr->items[i];
}

int jlen(const jval *v) { return v ? v->n : 0; }

const char *jas_str(const jval *v, const char *def) { return (v && v->t == JSTR) ? v->s : def; }
bool jas_bool(const jval *v, bool def) { return v ? (v->t == JBOOL ? v->b : (v->t == JNUM ? v->num != 0 : def)) : def; }
int jas_int(const jval *v, int def) {
    if (!v) return def;
    if (v->t == JNUM) return (int)v->num;
    if (v->t == JSTR) return atoi(v->s);
    return def;
}
double jas_num(const jval *v, double def) {
    if (!v) return def;
    if (v->t == JNUM) return v->num;
    if (v->t == JSTR) return atof(v->s);
    return def;
}

const char *jstr(const jval *o, const char *k, const char *def) { return jas_str(jget(o, k), def); }
bool jbool(const jval *o, const char *k, bool def) { return jas_bool(jget(o, k), def); }
double jnum(const jval *o, const char *k, double def) { return jas_num(jget(o, k), def); }
int jint(const jval *o, const char *k, int def) { return jas_int(jget(o, k), def); }

void jbuf_init(jbuf *b) {
    b->p = NULL;
    b->len = b->cap = 0;
}

void jbuf_free(jbuf *b) {
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

static void jbuf_reserve(jbuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 128;
    while (cap < b->len + extra + 1) cap *= 2;
    char *p = realloc(b->p, cap);
    if (!p) return;
    b->p = p;
    b->cap = cap;
}

void jbuf_put(jbuf *b, const char *s) {
    if (!s) return;
    size_t n = strlen(s);
    jbuf_reserve(b, n);
    if (!b->p) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

void jbuf_printf(jbuf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    jbuf_put(b, tmp);
}

void jbuf_json_string(jbuf *b, const char *s) {
    jbuf_reserve(b, 2);
    if (b->p) { b->p[b->len++] = '"'; b->p[b->len] = 0; }
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        char tmp[8];
        switch (*p) {
        case '"': jbuf_put(b, "\\\""); break;
        case '\\': jbuf_put(b, "\\\\"); break;
        case '\n': jbuf_put(b, "\\n"); break;
        case '\r': jbuf_put(b, "\\r"); break;
        case '\t': jbuf_put(b, "\\t"); break;
        default:
            if (*p < 0x20) {
                snprintf(tmp, sizeof tmp, "\\u%04x", *p);
                jbuf_put(b, tmp);
            } else {
                tmp[0] = (char)*p;
                tmp[1] = 0;
                jbuf_put(b, tmp);
            }
        }
    }
    jbuf_reserve(b, 2);
    if (b->p) { b->p[b->len++] = '"'; b->p[b->len] = 0; }
}

const char *jbuf_cstr(jbuf *b) { return b->p ? b->p : ""; }
