// store.h - the app's config file (config.json in the data directory).
#ifndef MYSWITCH_STORE_H
#define MYSWITCH_STORE_H

#include <stdbool.h>
#include "coreapi.h"

typedef struct {
    char core[512];    // http://host:port of the core
    char token[256];   // the core's API token
    char last_mode[16];
    char tvbox[512];   // TVBox subscription URL for the built-in provider
    bool native;       // true: no core, the subscription is the provider
    bool light_theme;  // false: Switch/Apple Dark; true: Switch/Apple Light
    int volume;        // 0..100
    int seek_step;     // seconds moved by the seek buttons
} ms_config;

void store_defaults(ms_config *cfg);
// store_load fills cfg from config.json; missing fields keep what cfg had.
void store_load(ms_config *cfg);
bool store_save(const ms_config *cfg);
// ensure_data_dir creates the data directory; it runs before logging starts.
void ensure_data_dir(void);

// Local watch history (used in native TVBox mode when no core is attached).
int store_history_load(ms_card **out, int max_items);
void store_history_upsert(const ms_card *card, int pos_sec, int dur_sec, int ep_index);

#endif
