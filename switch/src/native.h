// native.h - the console's own provider: a TVBox (CMS JSON/XML) client built in,
// so the NRO plays something without any core running anywhere else.
//
// The API mirrors coreapi.h on purpose: the screens do not care whether a card
// came from the Go core over the LAN or from a subscription this file fetched.
// Plain HTTP and HLS only: no signatures, no accounts, no media proxy tricks
// (ads filtering, CENC) — see switch/README.md for what that costs.
#ifndef MYSWITCH_NATIVE_H
#define MYSWITCH_NATIVE_H

#include <stdbool.h>
#include <stddef.h>

#include "coreapi.h"

void native_set_subscription(const char *url);
const char *native_subscription(void);

// native_load fetches the subscription, picks the first supported site and asks
// it for its categories; cb runs when that is done (modes are ready then).
void native_load(void (*cb)(const char *err, void *user), void *user);

bool native_ready(void);
int native_site_count(void);
int native_site_index(void);
const char *native_site_name(int idx);
void native_select_site(int idx, void (*cb)(const char *err, void *user), void *user);

// The same six calls the core answers, implemented over the site's CMS API.
void native_modes(void (*cb)(ms_mode *modes, int n, const char *err, void *user), void *user);
void native_channels(const char *mode, void (*cb)(ms_channel *chs, int n, const char *err, void *user), void *user);
void native_feed(const char *mode, const char *channel, const char *cursor,
                 void (*cb)(ms_feed *feed, const char *err, void *user), void *user);
void native_detail(const char *mode, const char *id, const char *extra,
                   void (*cb)(ms_detail *d, const char *err, void *user), void *user);
void native_play(const char *mode, const char *id, const char *route_id, int episode_index,
                 void (*cb)(ms_play *p, const char *err, void *user), void *user);
void native_search(const char *mode, const char *text,
                   void (*cb)(ms_card *items, int n, const char *err, void *user), void *user);

#endif
