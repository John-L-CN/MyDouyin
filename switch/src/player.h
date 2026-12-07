// player.h - ffmpeg playback into an SDL audio device and a GL video texture.
//
// The core hands over a stream URL (HLS, DASH bridged to HLS, or a plain file)
// plus the headers the origin wants; libavformat opens it, decodes video and
// audio, and the main loop draws the newest frame on time with the sound.
#ifndef MYSWITCH_PLAYER_H
#define MYSWITCH_PLAYER_H

#include <stdbool.h>

#include "coreapi.h"

// player_open starts playback of p; on failure it returns false and
// player_error() says why.
bool player_open(const ms_play *p);
void player_close(void);
bool player_active(void);

void player_set_paused(bool paused);
bool player_paused(void);
void player_set_volume(int vol);   // 0..100
int player_volume(void);

// player_tick advances the clock and syncs; call once a frame while active.
void player_tick(void);
// player_render draws the current frame to fit the rect (letterboxed).
void player_render(float x, float y, float w, float h);
bool player_has_frame(void);
int player_video_width(void);
int player_video_height(void);

double player_position(void);   // seconds
double player_duration(void);   // 0 for live
bool player_live(void);
bool player_ended(void);
void player_seek(double seconds);

const char *player_error(void);

#endif
