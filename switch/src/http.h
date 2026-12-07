// http.h - asynchronous HTTP on one worker thread.
//
// Every core call is issued here and completed on the main thread by
// http_poll(), so screens never block on the network while the player runs.
#ifndef MYSWITCH_HTTP_H
#define MYSWITCH_HTTP_H

#include <stdbool.h>
#include <stddef.h>

typedef struct http_job http_job;

typedef enum { HTTP_GET, HTTP_POST, HTTP_PUT, HTTP_DELETE } http_method;

// http_cb runs on the main thread with the finished job. job->body is NUL
// terminated; job is freed after the callback returns.
typedef void (*http_cb)(http_job *job, void *user);

struct http_job {
    int id;
    bool ok;          // transport succeeded and status is 2xx
    long status;      // HTTP status, 0 on a transport error
    char *body;
    size_t body_len;
    char *error;      // transport error text when !ok
    void *user;
    // in_url is the request URL, still owned by the job during the callback.
    const char *in_url;
};

void http_init(void);
void http_shutdown(void);

// http_set_endpoint points the client at a core: base is "http://host:port",
// token is the core's API token ("" when it does not need one).
void http_set_endpoint(const char *base, const char *token);
const char *http_base(void);
const char *http_token(void);

// http_get/api calls take a path such as "/api/v1/modes"; the token is added.
// http_get_abs takes a full URL and adds nothing.
http_job *http_get(const char *path, http_cb cb, void *user);
http_job *http_get_abs(const char *url, http_cb cb, void *user);
// http_get_abs_timeout is the same with its own ceiling: a subscription
// candidate that blackholes should not hold the screen for 30 s.
http_job *http_get_abs_timeout(const char *url, long timeout_ms, http_cb cb, void *user);
http_job *http_post(const char *path, const char *json, http_cb cb, void *user);
http_job *http_delete(const char *path, http_cb cb, void *user);

// http_cancel drops the callbacks of jobs tagged with user.
void http_cancel(void *user);

// http_poll runs the callbacks of finished jobs; call once a frame.
void http_poll(void);
bool http_busy(void);

// http_escape percent-encodes a query value into buf; returns buf.
char *http_escape(const char *s, char *buf, size_t cap);

#endif
