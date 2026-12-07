// json.h - a small JSON DOM, enough for MyDouyin's core API.
//
// The client parses responses from the Go core (internal/core/model.go: the
// wire types) and the config file on the SD card. Values own their strings;
// jfree() releases a whole tree.
#ifndef MYSWITCH_JSON_H
#define MYSWITCH_JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum { JNULL, JBOOL, JNUM, JSTR, JARR, JOBJ } jtype;

typedef struct jval {
    jtype t;
    double num;
    bool b;
    char *s;        // JSTR
    struct jval **items; // JARR/JOBJ values
    char **keys;    // JOBJ keys (same order as items)
    int n;
} jval;

jval *jparse(const char *text, size_t len);
jval *jparse_file(const char *path);   // NULL when missing or invalid
void jfree(jval *v);

jval *jget(const jval *obj, const char *key);
jval *jat(const jval *arr, int i);
int jlen(const jval *v);               // 0 for non-containers

const char *jstr(const jval *obj, const char *key, const char *def);
bool jbool(const jval *obj, const char *key, bool def);
double jnum(const jval *obj, const char *key, double def);
int jint(const jval *obj, const char *key, int def);

// as_* read a value directly (NULL-safe).
const char *jas_str(const jval *v, const char *def);
bool jas_bool(const jval *v, bool def);
int jas_int(const jval *v, int def);
double jas_num(const jval *v, double def);

// jwrite_string escapes s into out (a growing buffer), quotes included.
typedef struct {
    char *p;
    size_t len, cap;
} jbuf;

void jbuf_init(jbuf *b);
void jbuf_free(jbuf *b);
void jbuf_put(jbuf *b, const char *s);
void jbuf_printf(jbuf *b, const char *fmt, ...);
void jbuf_json_string(jbuf *b, const char *s);
const char *jbuf_cstr(jbuf *b);

#endif
