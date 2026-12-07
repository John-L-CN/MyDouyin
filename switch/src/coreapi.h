// coreapi.h - typed client for MyDouyin's core API.
//
// Mirrors the wire types in internal/core/model.go. Every call is async: the
// callback runs on the main thread from http_poll() and takes ownership of the
// parsed result when err is NULL.
#ifndef MYSWITCH_COREAPI_H
#define MYSWITCH_COREAPI_H

#include <stdbool.h>
#include <stddef.h>

#include "json.h"

typedef struct {
    char id[16];
    char name[64];
    char label[64];
    char accent[16];
    bool vertical;
    bool ready;
    bool signed_in;
    bool needs_login;
    bool needs_proxy;
} ms_mode;

typedef struct {
    char source[16];
    char id[128];
    char title[512];
    char subtitle[512];
    char author[128];
    char author_id[64];
    char cover[1024];
    char aspect[8];
    char badge[64];
    int duration_sec;
    int progress_sec;
    int episode;
    int total_episodes;
    bool is_live;
    bool is_vertical;
    char extra[768];   // the card's JSON "extra", reserialized
} ms_card;

typedef struct {
    char id[64];
    char title[256];
    char aspect[8];
    char cursor[256];
    bool has_more;
    ms_card *items;
    int nitems;
} ms_shelf;

typedef struct {
    ms_card hero;
    bool has_hero;
    ms_shelf *shelves;
    int nshelves;
    ms_card *items;
    int nitems;
    char next_cursor[256];
    bool has_more;
} ms_feed;

typedef struct {
    char id[64];
    char title[256];
    int index;
    int duration_sec;
} ms_episode;

typedef struct {
    char id[64];
    char name[128];
    ms_episode *eps;
    int neps;
} ms_route;

typedef struct {
    ms_card card;
    char description[1024];
    char tags[256];
    char year[16];
    char area[64];
    char actors[256];
    ms_route *routes;
    int nroutes;
    char resume_route_id[64];
    int resume_episode_index;
    int resume_position_sec;
    ms_card *related;
    int nrelated;
} ms_detail;

typedef struct {
    char session_id[64];
    char source[16];
    char id[128];
    char title[512];
    char subtitle[512];
    char author[128];
    char cover[1024];
    char stream_url[2048];
    char stream_type[16];
    char audio_url[2048];
    char *hdr_names[16];
    char *hdr_values[16];
    int nhdr;
    int duration_sec;
    int resume_position_sec;
    bool is_live;
    bool is_vertical;
    double aspect_ratio;
    int current_episode_index;
} ms_play;

// api_modes loads GET /api/v1/modes.
void api_modes(void (*cb)(ms_mode *modes, int n, const char *err, void *user), void *user);
void api_free_modes(ms_mode *modes);

// api_channels loads GET /api/v1/modes/{mode}/channels: JSON title/id pairs in
// the app's ChannelTab form.
typedef struct {
    char id[64];
    char title[128];
} ms_channel;
void api_channels(const char *mode, void (*cb)(ms_channel *chs, int n, const char *err, void *user), void *user);

void api_feed(const char *mode, const char *channel, const char *cursor,
              void (*cb)(ms_feed *feed, const char *err, void *user), void *user);
void api_free_feed(ms_feed *feed);

void api_detail(const char *mode, const char *id, const char *extra,
                void (*cb)(ms_detail *d, const char *err, void *user), void *user);
void api_free_detail(ms_detail *d);

void api_play(const char *mode, const char *id, const char *route_id, int episode_index,
              void (*cb)(ms_play *p, const char *err, void *user), void *user);
void api_free_play(ms_play *p);

// api_progress reports a play position; failure is not fatal and may pass NULL.
void api_progress(const char *mode, const char *id, const char *route_id, int episode_index,
                  int position_sec, int duration_sec);

// api_history loads GET /api/v1/hub/history.
void api_history(int limit, void (*cb)(ms_card *items, int n, const char *err, void *user), void *user);

// api_search searches one mode (mode "all" searches every mode).
void api_search(const char *mode, const char *text,
                void (*cb)(ms_card *items, int n, const char *err, void *user), void *user);

// api_image fetches cover bytes; the callback gets them on the main thread.
void api_image(const char *url, void (*cb)(const unsigned char *data, size_t len, void *user), void *user);

// api_health checks that the endpoint answers; err is set when it does not.
void api_health(void (*cb)(const char *err, void *user), void *user);

#endif
