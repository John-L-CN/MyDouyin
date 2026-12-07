// player.c - ffmpeg playback into an SDL audio device and a GL video texture.
#include "player.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include "render.h"
#include "util.h"

#define VQ_MAX 10
#define AUDIO_RATE 48000
#define AUDIO_CHANNELS 2
#define AUDIO_BYTES_PER_SEC ((size_t)AUDIO_RATE * AUDIO_CHANNELS * 2)
#define AUDIO_RING_SEC 3
#define AUDIO_RING_SIZE (AUDIO_BYTES_PER_SEC * AUDIO_RING_SEC)

typedef struct {
    AVFrame *f;
    double pts;
} vframe;

static struct {
    AVFormatContext *fmt;
    AVCodecContext *vctx, *actx;
    struct SwsContext *sws;
    SwrContext *swr;
    int vstream, astream;
    SDL_AudioDeviceID adev;
    SDL_Thread *thread;
    SDL_mutex *mu;
    SDL_cond *cv;

    vframe vq[VQ_MAX];
    int vq_head, vq_n;

    unsigned char *aring;
    size_t ar_read, ar_write, ar_len;
    double audio_base;     // stream time of the oldest unplayed audio
    size_t audio_played;   // bytes consumed since audio_base

    ms_video_tex vtex;
    bool has_frame;

    bool quit, paused, ended, seek_req;
    double seek_target;
    int volume;
    double started_at;     // ms ticks
    char err[256];
} P;

static double ticks(void) { return (double)ms_ticks_ms() / 1000.0; }

// last_error survives player_close(), which wipes the session state: the screen
// needs the reason after open failed.
static char g_last_err[256];
static int g_volume = 80;

static void set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(P.err, sizeof P.err, fmt, ap);
    va_end(ap);
    snprintf(g_last_err, sizeof g_last_err, "%s", P.err);
    ms_log("player: %s", P.err);
}

// ---- audio ring ----

static size_t audio_space(void) { return AUDIO_RING_SIZE - P.ar_len; }

static void audio_push(const unsigned char *data, size_t len) {
    while (len && audio_space() > 0) {
        size_t room = AUDIO_RING_SIZE - P.ar_write;
        size_t n = len < room ? len : room;
        size_t cap = audio_space();
        if (n > cap) n = cap;
        memcpy(P.aring + P.ar_write, data, n);
        P.ar_write = (P.ar_write + n) % AUDIO_RING_SIZE;
        P.ar_len += n;
        data += n;
        len -= n;
    }
}

static void audio_callback(void *user, Uint8 *stream, int len) {
    (void)user;
    SDL_LockMutex(P.mu);
    size_t want = (size_t)len;
    while (want) {
        if (!P.ar_len) break;
        size_t room = AUDIO_RING_SIZE - P.ar_read;
        size_t n = want < room ? want : room;
        if (n > P.ar_len) n = P.ar_len;
        memcpy(stream, P.aring + P.ar_read, n);
        stream += n;
        want -= n;
        P.ar_read = (P.ar_read + n) % AUDIO_RING_SIZE;
        P.ar_len -= n;
        P.audio_played += n;
    }
    if (want < (size_t)len) memset(stream, 0, want);
    int vol = P.volume;
    SDL_UnlockMutex(P.mu);
    if (vol < 100) {
        // There is no per-device gain in SDL2's callback path: scale the copy.
        Sint16 *samples = (Sint16 *)(stream - len);
        for (int i = 0; i < len / 2; i++) samples[i] = (Sint16)((samples[i] * vol) / 100);
    }
    SDL_CondSignal(P.cv);
}

static double audio_clock(void) {
    SDL_LockMutex(P.mu);
    size_t played = P.audio_played;
    double base = P.audio_base;
    SDL_UnlockMutex(P.mu);
    return base + (double)played / (double)AUDIO_BYTES_PER_SEC;
}

// ---- queues ----

static void clear_video(void) {
    for (int i = 0; i < P.vq_n; i++) {
        if (P.vq[i].f) av_frame_free(&P.vq[i].f);
        P.vq[i].f = NULL;
    }
    P.vq_n = P.vq_head = 0;
}

static void push_video(AVFrame *f, double pts) {
    SDL_LockMutex(P.mu);
    while (P.vq_n == VQ_MAX && !P.quit) SDL_CondWaitTimeout(P.cv, P.mu, 100);
    if (P.vq_n == VQ_MAX) {
        // Still full: drop the oldest.
        av_frame_free(&P.vq[P.vq_head].f);
        P.vq_head = (P.vq_head + 1) % VQ_MAX;
        P.vq_n--;
    }
    int slot = (P.vq_head + P.vq_n) % VQ_MAX;
    P.vq[slot].f = f;
    P.vq[slot].pts = pts;
    P.vq_n++;
    SDL_UnlockMutex(P.mu);
}

// ---- decoder setup ----

static bool open_audio(void) {
    if (P.astream < 0) return true;
    const AVCodec *codec = avcodec_find_decoder(P.fmt->streams[P.astream]->codecpar->codec_id);
    if (!codec) return true;   // video only
    P.actx = avcodec_alloc_context3(codec);
    if (!P.actx) return true;
    if (avcodec_parameters_to_context(P.actx, P.fmt->streams[P.astream]->codecpar) < 0) {
        avcodec_free_context(&P.actx);
        return true;
    }
    if (avcodec_open2(P.actx, codec, NULL) < 0) {
        avcodec_free_context(&P.actx);
        return true;
    }
    SwrContext *swr = swr_alloc();
    if (!swr) return true;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100)
    AVChannelLayout in_ch = P.actx->ch_layout;
    if (in_ch.nb_channels <= 0) av_channel_layout_default(&in_ch, AUDIO_CHANNELS);
    AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_STEREO;
    av_opt_set_chlayout(swr, "in_chlayout", &in_ch, 0);
    av_opt_set_chlayout(swr, "out_chlayout", &out_ch, 0);
#else
    int64_t in_layout = P.actx->channel_layout;
    if (!in_layout) in_layout = av_get_default_channel_layout(P.actx->channels);
    av_opt_set_int(swr, "in_channel_layout", in_layout, 0);
    av_opt_set_int(swr, "out_channel_layout", AV_CH_LAYOUT_STEREO, 0);
    av_opt_set_int(swr, "in_channel_count", P.actx->channels, 0);
    av_opt_set_int(swr, "out_channel_count", AUDIO_CHANNELS, 0);
#endif
    av_opt_set_int(swr, "in_sample_rate", P.actx->sample_rate, 0);
    av_opt_set_int(swr, "out_sample_rate", AUDIO_RATE, 0);
    av_opt_set_sample_fmt(swr, "in_sample_fmt", P.actx->sample_fmt, 0);
    av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);
    if (swr_init(swr) < 0) {
        swr_free(&swr);
        return true;
    }
    P.swr = swr;

    SDL_AudioSpec want, have;
    SDL_memset(&want, 0, sizeof want);
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = AUDIO_CHANNELS;
    want.samples = 1024;
    want.callback = audio_callback;
    P.adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!P.adev) ms_log("player: audio device: %s", SDL_GetError());
    return true;
}

static void push_audio(AVFrame *f) {
    if (!P.swr || !P.adev) return;
    int max_out = (int)av_rescale_rnd(swr_get_delay(P.swr, P.actx->sample_rate) + f->nb_samples,
                                      AUDIO_RATE, P.actx->sample_rate, AV_ROUND_UP);
    if (max_out <= 0) return;
    uint8_t *out = malloc((size_t)max_out * AUDIO_CHANNELS * 2);
    if (!out) return;
    uint8_t *planes[1] = { out };
    uint8_t **in_planes = f->extended_data;
    int got = swr_convert(P.swr, planes, max_out, (const uint8_t **)in_planes, f->nb_samples);
    if (got > 0) {
        SDL_LockMutex(P.mu);
        while (audio_space() < (size_t)got * AUDIO_CHANNELS * 2 && !P.quit)
            SDL_CondWaitTimeout(P.cv, P.mu, 50);
        if (P.ar_len == 0 && P.audio_played == 0) {
            P.audio_base = (double)f->pts * av_q2d(P.fmt->streams[P.astream]->time_base);
        }
        audio_push(out, (size_t)got * AUDIO_CHANNELS * 2);
        SDL_UnlockMutex(P.mu);
    }
    free(out);
}

static void flush_codecs(void) {
    if (P.vctx) avcodec_flush_buffers(P.vctx);
    if (P.actx) avcodec_flush_buffers(P.actx);
    SDL_LockMutex(P.mu);
    clear_video();
    P.ar_len = 0;
    P.ar_read = P.ar_write = 0;
    P.audio_played = 0;
    SDL_UnlockMutex(P.mu);
}

static void do_seek(double seconds) {
    int64_t ts = (int64_t)(seconds * AV_TIME_BASE);
    if (av_seek_frame(P.fmt, -1, ts, AVSEEK_FLAG_BACKWARD) < 0) {
        ms_log("player: seek to %.1fs failed", seconds);
        return;
    }
    flush_codecs();
    P.started_at = ticks() - seconds;
}

// Convert and enqueue one decoded frame.
static void on_video_frame(AVFrame *frame) {
    AVFrame *out = av_frame_alloc();
    if (!out) return;
    out->format = AV_PIX_FMT_YUV420P;
    out->width = P.vctx->width;
    out->height = P.vctx->height;
    if (av_frame_get_buffer(out, 32) < 0) {
        av_frame_free(&out);
        return;
    }
    P.sws = sws_getCachedContext(P.sws, frame->width, frame->height, (enum AVPixelFormat)frame->format,
                                 P.vctx->width, P.vctx->height, AV_PIX_FMT_YUV420P, SWS_FAST_BILINEAR,
                                 NULL, NULL, NULL);
    if (!P.sws) {
        av_frame_free(&out);
        return;
    }
    sws_scale(P.sws, (const uint8_t *const *)frame->data, frame->linesize, 0, frame->height,
              out->data, out->linesize);
    double pts = 0;
    if (frame->pts != AV_NOPTS_VALUE) {
        pts = (double)frame->pts * av_q2d(P.fmt->streams[P.vstream]->time_base);
    } else {
        pts = ticks() - P.started_at;
    }
    push_video(out, pts);
}

static int decode_thread(void *unused) {
    (void)unused;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    while (pkt && frame && !P.quit) {
        if (P.seek_req) {
            SDL_LockMutex(P.mu);
            double target = P.seek_target;
            P.seek_req = false;
            SDL_UnlockMutex(P.mu);
            do_seek(target);
        }
        if (P.paused) {
            ms_sleep_ms(30);
            continue;
        }
        int rc = av_read_frame(P.fmt, pkt);
        if (rc < 0) {
            if (rc == AVERROR_EOF) {
                // Flush the decoders, then wait for a seek.
                if (P.vctx) avcodec_send_packet(P.vctx, NULL);
                if (P.actx) avcodec_send_packet(P.actx, NULL);
                P.ended = true;
                while (!P.quit && !P.seek_req) ms_sleep_ms(50);
                P.ended = false;
                continue;
            }
            set_error("读取失败：%s", av_err2str(rc));
            ms_sleep_ms(200);
            continue;
        }
        if (pkt->stream_index == P.vstream && P.vctx) {
            if (avcodec_send_packet(P.vctx, pkt) >= 0) {
                while (avcodec_receive_frame(P.vctx, frame) == 0) {
                    on_video_frame(frame);
                    av_frame_unref(frame);
                    if (P.quit) break;
                }
            }
        } else if (pkt->stream_index == P.astream && P.actx) {
            if (avcodec_send_packet(P.actx, pkt) >= 0) {
                while (avcodec_receive_frame(P.actx, frame) == 0) {
                    push_audio(frame);
                    av_frame_unref(frame);
                }
            }
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    av_frame_free(&frame);
    return 0;
}

// ---- public API ----

bool player_open(const ms_play *p) {
    player_close();
    memset(&P, 0, sizeof P);
    P.vstream = P.astream = -1;
    P.mu = SDL_CreateMutex();
    P.cv = SDL_CreateCond();
    P.aring = malloc(AUDIO_RING_SIZE);
    if (!P.mu || !P.cv || !P.aring) {
        set_error("内存不足");
        player_close();
        return false;
    }
    P.volume = g_volume;

    AVDictionary *opts = NULL;
    for (int i = 0; i < p->nhdr; i++)
        av_dict_set(&opts, p->hdr_names[i], p->hdr_values[i], 0);
    av_dict_set(&opts, "user_agent", MS_APP_NAME "/" MS_VERSION, 0);
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "rw_timeout", "15000000", 0);

    int rc = avformat_open_input(&P.fmt, p->stream_url, NULL, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
        set_error("打开失败：%s（%s）", av_err2str(rc), p->stream_url);
        player_close();
        return false;
    }
    if (avformat_find_stream_info(P.fmt, NULL) < 0) {
        set_error("读不到流信息");
        player_close();
        return false;
    }
    P.vstream = av_find_best_stream(P.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    P.astream = av_find_best_stream(P.fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (P.vstream < 0 && P.astream < 0) {
        set_error("没有可播放的音视频流");
        player_close();
        return false;
    }
    if (P.vstream >= 0) {
        const AVCodec *codec = avcodec_find_decoder(P.fmt->streams[P.vstream]->codecpar->codec_id);
        if (!codec) {
            set_error("不支持的视频编码");
            player_close();
            return false;
        }
        P.vctx = avcodec_alloc_context3(codec);
        if (!P.vctx || avcodec_parameters_to_context(P.vctx, P.fmt->streams[P.vstream]->codecpar) < 0) {
            set_error("视频解码器初始化失败");
            player_close();
            return false;
        }
        P.vctx->thread_count = 3;
        P.vctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        if (avcodec_open2(P.vctx, codec, NULL) < 0) {
            set_error("视频解码器打不开");
            player_close();
            return false;
        }
    }
    open_audio();

    if (p->resume_position_sec > 5) {
        P.seek_req = true;
        P.seek_target = (double)p->resume_position_sec;
    }
    P.started_at = ticks();
    P.thread = SDL_CreateThread(decode_thread, "myswitch-decode", NULL);
    if (P.adev) SDL_PauseAudioDevice(P.adev, 0);
    ms_log("player: open %s (%s)", p->stream_url, p->stream_type);
    return true;
}

void player_close(void) {
    if (P.mu) {
        SDL_LockMutex(P.mu);
        P.quit = true;
        SDL_CondBroadcast(P.cv);
        SDL_UnlockMutex(P.mu);
    }
    if (P.thread) SDL_WaitThread(P.thread, NULL);
    P.thread = NULL;
    if (P.adev) {
        SDL_PauseAudioDevice(P.adev, 1);
        SDL_CloseAudioDevice(P.adev);
        P.adev = 0;
    }
    clear_video();
    if (P.vtex.tex[0]) video_tex_free(&P.vtex);
    if (P.actx) avcodec_free_context(&P.actx);
    if (P.vctx) avcodec_free_context(&P.vctx);
    if (P.sws) sws_freeContext(P.sws);
    if (P.fmt) avformat_close_input(&P.fmt);
    if (P.aring) free(P.aring);
    if (P.cv) SDL_DestroyCond(P.cv);
    if (P.mu) SDL_DestroyMutex(P.mu);
    memset(&P, 0, sizeof P);
}

bool player_active(void) { return P.fmt != NULL; }

void player_set_paused(bool paused) {
    P.paused = paused;
    if (P.adev) SDL_PauseAudioDevice(P.adev, paused ? 1 : 0);
}

bool player_paused(void) { return P.paused; }

void player_set_volume(int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    g_volume = vol;
    P.volume = vol;
}

int player_volume(void) { return P.fmt ? P.volume : g_volume; }

double player_position(void) {
    if (!P.fmt) return 0;
    if (P.adev && P.ar_len + P.audio_played > 0) return audio_clock();
    SDL_LockMutex(P.mu);
    double pts = 0;
    if (P.vq_n) pts = P.vq[(P.vq_head + P.vq_n - 1) % VQ_MAX].pts;
    SDL_UnlockMutex(P.mu);
    if (pts > 0) return pts;
    return ticks() - P.started_at;
}

double player_duration(void) {
    if (!P.fmt) return 0;
    if (P.fmt->duration > 0 && P.fmt->duration != AV_NOPTS_VALUE)
        return (double)P.fmt->duration / AV_TIME_BASE;
    return 0;
}

bool player_live(void) {
    if (!P.fmt) return false;
    return P.fmt->duration <= 0 || P.fmt->duration == AV_NOPTS_VALUE;
}

bool player_ended(void) { return P.ended; }

void player_seek(double seconds) {
    if (!P.fmt || seconds < 0) return;
    SDL_LockMutex(P.mu);
    P.seek_req = true;
    P.seek_target = seconds;
    SDL_CondBroadcast(P.cv);
    SDL_UnlockMutex(P.mu);
}

const char *player_error(void) { return g_last_err; }

bool player_has_frame(void) { return P.has_frame; }
int player_video_width(void) { return P.vctx ? P.vctx->width : 0; }
int player_video_height(void) { return P.vctx ? P.vctx->height : 0; }

void player_tick(void) {
    if (!P.fmt) return;
    SDL_LockMutex(P.mu);
    if (!P.vq_n) {
        SDL_UnlockMutex(P.mu);
        return;
    }
    double clock = 0;
    SDL_UnlockMutex(P.mu);
    clock = (P.adev && (P.ar_len > 0 || P.audio_played > 0)) ? audio_clock() : ticks() - P.started_at;

    SDL_LockMutex(P.mu);
    // Take the newest frame that is due; drop the ones it passed.
    int take = -1;
    for (int i = 0; i < P.vq_n; i++) {
        int slot = (P.vq_head + i) % VQ_MAX;
        if (P.vq[slot].pts <= clock + 0.08) take = i;
    }
    AVFrame *f = NULL;
    if (take >= 0) {
        for (int i = 0; i <= take; i++) {
            AVFrame *fr = P.vq[P.vq_head].f;
            P.vq[P.vq_head].f = NULL;
            P.vq_head = (P.vq_head + 1) % VQ_MAX;
            P.vq_n--;
            if (i == take) {
                f = fr;
            } else {
                av_frame_free(&fr);
            }
        }
    }
    SDL_CondBroadcast(P.cv);
    SDL_UnlockMutex(P.mu);
    if (f) {
        if (!video_tex_upload(&P.vtex, f->data[0], f->linesize[0], f->data[1], f->linesize[1],
                              f->data[2], f->linesize[2], f->width, f->height)) {
            ms_log("player: texture upload failed");
        }
        av_frame_free(&f);
        P.has_frame = true;
    }
}

void player_render(float x, float y, float w, float h) {
    if (!P.has_frame || !P.vtex.tex[0]) return;
    float vw = (float)P.vtex.w, vh = (float)P.vtex.h;
    if (vw <= 0 || vh <= 0) return;
    float scale = w / vw < h / vh ? w / vw : h / vh;
    float dw = vw * scale, dh = vh * scale;
    render_video(&P.vtex, x + (w - dw) / 2, y + (h - dh) / 2, dw, dh);
}
