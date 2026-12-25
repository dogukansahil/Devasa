/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The server. One network thread serves HTTP and the WebSocket on all
 * IPv4 addresses. The platform's media pipeline hands it encoded video,
 * the pointer and sound; the server turns video into fragmented MP4
 * (core/h264.c, core/mp4.c) and sends everything to every page. Input and
 * requests from the pages come back through rc_server_host callbacks,
 * which run on the network thread and must return quickly.
 *
 * Routes
 *   GET /             the web page (core/client_page.h), "@VERSION@" and
 *                     "@NAME@" filled in. Public: it holds no secret.
 *   GET /icon.png     the logo at 192 px
 *   GET /manifest.json  web app manifest (name, icon, display standalone)
 *   GET /ws           WebSocket. Open to anyone who can reach the port:
 *                     the program is meant for a home or office network.
 *   anything else     404; methods other than GET and HEAD 405
 *
 * Every response carries Cache-Control: no-store, X-Content-Type-Options:
 * nosniff, Referrer-Policy: no-referrer.
 *
 * The wire protocol is core/proto.h and docs/PROTOCOL.md.
 *
 * Video flow control: the server never drops part of a generation for a
 * page. A page whose unsent backlog exceeds RC_SERVER_MAX_BACKLOG_MS of
 * video skips frames until the next keyframe (and the server asks for
 * one). rc_server_want_frame() tells the pipeline whether it is worth
 * encoding a frame now; the pipeline does not encode when no page has
 * room, so a slow network lowers the frame rate instead of the delay.
 */
#ifndef RC_SERVER_H
#define RC_SERVER_H

#include <stddef.h>
#include <stdint.h>

#define RC_SERVER_MAX_CLIENTS 4
#define RC_SERVER_MAX_BACKLOG_MS 250

typedef struct rc_server rc_server;

typedef struct rc_monitor {
    int id;          /* 0.. in the order the platform lists them */
    char name[64];   /* UTF-8 for the user, "Display 1 (2560 x 1440)" */
    int w, h;        /* pixels */
    int primary;
} rc_monitor;

/* What the pages ask of the video. The server merges the wishes of every
 * page (the largest view wins, the last "config" sets quality and
 * monitor) and calls host->stream_request when the result changes. */
typedef struct rc_stream_req {
    int monitor;     /* rc_monitor.id */
    int quality;     /* RC_QUALITY_* */
    int view_w;      /* largest page view in device pixels (CSS px * dpr) */
    int view_h;
    int audio;       /* 1 if any page wants sound */
} rc_stream_req;

enum { RC_QUALITY_AUTO = 0, RC_QUALITY_HIGH = 1, RC_QUALITY_MEDIUM = 2, RC_QUALITY_LOW = 3 };

typedef struct rc_server_host {
    void *user;
    /* A valid binary input message from a page (core/proto.h). */
    void (*input)(void *user, const uint8_t *msg, size_t n);
    /* The merged stream wishes changed, or the first page arrived. */
    void (*stream_request)(void *user, const rc_stream_req *req);
    /* A page needs a keyframe (it joined, or it fell behind). */
    void (*keyframe)(void *user);
    /* The number of connected pages changed (0 = stop capturing). */
    void (*clients)(void *user, int count);
} rc_server_host;

/* Opens the listening socket and starts the network thread. On failure
 * returns NULL and writes a message for the user to err ("Port 8770 is
 * in use by another program."). */
rc_server *rc_server_start(int port, const char *host_name, const rc_server_host *host, char *err,
                           size_t errlen);

/* Closes every page (close code 1001), stops the thread and frees. */
void rc_server_stop(rc_server *s);

/* The monitors the user can choose from; sent to the pages in "hello"
 * and again in a "monitors" message whenever this is called. */
void rc_server_set_monitors(rc_server *s, const rc_monitor *list, int count, int current);

/* ---- From the media pipeline (any one thread) --------------------------- */

/* Starts a new video generation: the encoder (re)opened. src_w/src_h is
 * the monitor's size, w/h the encoded size. The init segment is built and
 * sent when the first keyframe with SPS and PPS arrives. */
void rc_server_video_begin(rc_server *s, int w, int h, int fps, int src_w, int src_h,
                           int kbps, const char *encoder_name);

/* One encoded frame: an Annex B access unit. Keyframes must carry SPS and
 * PPS. capture_ms: rc_now_ms() when the frame was captured. */
void rc_server_video_frame(rc_server *s, const uint8_t *annexb, size_t n, int keyframe,
                           uint64_t capture_ms);

/* 1 if at least one page that is watching has room for another frame. */
int rc_server_want_frame(rc_server *s);

/* Pointer position on the streamed monitor, 0..65535 each, and its shape
 * (RGBA, w x h, straight alpha). The server encodes the shape as PNG and
 * repeats it to pages that join later. */
void rc_server_cursor_pos(rc_server *s, int visible, int x, int y);
void rc_server_cursor_shape(rc_server *s, const uint8_t *rgba, int w, int h, int hot_x, int hot_y);

/* Sound: interleaved stereo s16 at 48000 Hz, any number of frames. Cut
 * into RC_AUDIO_CHUNK_FRAMES messages and sent to the pages that asked for
 * sound; a page more than 200 ms behind skips chunks. */
void rc_server_audio(rc_server *s, const int16_t *frames, size_t count);

typedef struct rc_server_info {
    int clients;      /* pages connected now */
    double fps;       /* frames sent per second, last second */
    double kbps;      /* video bit rate sent, last second */
    char peer[64];    /* address of the most recent page, "" if none */
} rc_server_info;

void rc_server_get_info(rc_server *s, rc_server_info *out);

#endif
