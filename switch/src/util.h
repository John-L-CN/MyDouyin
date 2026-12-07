// util.h - logging, growable strings, UTF-8 helpers and paths.
#ifndef MYSWITCH_UTIL_H
#define MYSWITCH_UTIL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__SWITCH__)
#define MS_PLATFORM_SWITCH 1
#else
#define MS_PLATFORM_HOST 1
#endif

#define MS_APP_NAME "myswitch"
#define MS_VERSION "0.3.0"

// A growable byte string, always NUL terminated once anything is written.
typedef struct {
    char *p;
    size_t len, cap;
} sbuf;

void sb_init(sbuf *b);
void sb_free(sbuf *b);
void sb_clear(sbuf *b);
void sb_put(sbuf *b, const char *s);
void sb_putn(sbuf *b, const char *s, size_t n);
void sb_printf(sbuf *b, const char *fmt, ...);
const char *sb_cstr(sbuf *b);

// ms_log writes to the console and the log file (data dir/myswitch.log).
void ms_log_init(const char *path);
void ms_log(const char *fmt, ...);

uint64_t ms_ticks_ms(void);   // monotonic milliseconds
void ms_sleep_ms(int ms);
void ms_clock_hm(char *out, size_t cap);   // "HH:MM" local wall clock

// data_path returns a path inside the app's data directory.
const char *data_path(const char *name);
// data_dir is the directory config, cache and log live in.
const char *data_dir(void);
void data_dir_set(const char *dir);

// UTF-8: utf8_decode returns the codepoint at *p (advancing it), or 0 at end.
unsigned utf8_decode(const char **p);
int utf8_count(const char *s);
// utf8_prefix copies up to max_cp codepoints of s into out, appending "…" when
// shortened.
void utf8_prefix(const char *s, int max_cp, char *out, size_t out_cap);
// utf8_advance returns a pointer to the codepoint index n of s.
const char *utf8_at(const char *s, int n);

// util_url_ascii rewrites a URL whose host has non-ASCII labels (饭太硬.cc) into
// its A-label form (xn--sss604efuw.cc), which is what an HTTP client dials when
// it has no IDN support. Returns out; leaves the URL alone when it needs no
// conversion or cannot convert it.
const char *util_url_ascii(const char *url, char *out, size_t cap);

char *xstrdup(const char *s);
void *xrealloc(void *p, size_t n);

#endif
