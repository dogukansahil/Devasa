/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The wire protocol between the program and the web page, carried in one
 * WebSocket (/ws). docs/PROTOCOL.md is the prose version of this
 * file; when they disagree, this file wins and the document is fixed.
 *
 * Binary messages start with one type byte. All integers are
 * little-endian. Coordinates of the pointer are normalized to the monitor
 * being streamed: 0 is the left/top edge, 65535 the right/bottom edge.
 * Text messages are JSON objects with a "type" field (see PROTOCOL.md).
 */
#ifndef RC_PROTO_H
#define RC_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define RC_PROTO_VERSION 1

/* ---- Server to page (binary) ------------------------------------------- */

/* [u8 type][u32 gen][init segment: ftyp + moov]
 * Sent after the "stream" text message of the same generation, and to
 * every page that joins while that generation runs. */
#define RC_MSG_VIDEO_INIT 0x01

/* [u8 type][u32 gen][u8 flags][u32 capture_ms][media segment: moof + mdat]
 * One frame per message. flags bit 0: keyframe. capture_ms: the low 32 bits
 * of the server's monotonic clock when the frame was captured (the page
 * compares it with "pong" to show the delay). */
#define RC_MSG_VIDEO_FRAME 0x02
#define RC_VIDEO_FLAG_KEY 0x01
#define RC_VIDEO_FRAME_HEADER 10 /* bytes before the media segment */
#define RC_VIDEO_INIT_HEADER 5

/* [u8 type][s16le stereo frames at 48000 Hz]
 * RC_AUDIO_CHUNK_FRAMES frames per message (10 ms). Sent only while the
 * page has asked for sound. */
#define RC_MSG_AUDIO 0x03
#define RC_AUDIO_RATE 48000
#define RC_AUDIO_CHANNELS 2
#define RC_AUDIO_CHUNK_FRAMES 480

/* [u8 type][u8 visible][u16 x][u16 y]   (6 bytes)
 * Where the mouse pointer is. The page draws the pointer itself on top of
 * the video, so it moves without waiting for a video frame. */
#define RC_MSG_CURSOR_POS 0x04

/* [u8 type][u16 hot_x][u16 hot_y][u16 w][u16 h][PNG, RGBA, w x h]
 * The pointer's picture in screen pixels of the streamed monitor, with its
 * hot spot. Sent when the shape changes and to every page that joins. */
#define RC_MSG_CURSOR_SHAPE 0x05
#define RC_CURSOR_SHAPE_HEADER 9

/* ---- Page to server (binary input) ------------------------------------- */

#define RC_IN_MOVE_ABS 0x10    /* [u16 x][u16 y]           5 bytes */
#define RC_IN_MOVE_REL 0x11    /* [i16 dx][i16 dy]         5 bytes, pixels */
#define RC_IN_BUTTON 0x12      /* [u8 button][u8 down]     3 bytes */
#define RC_IN_WHEEL 0x13       /* [i16 dy][i16 dx]         5 bytes */
#define RC_IN_KEY 0x14         /* [u16 hid][u8 down]       4 bytes */
#define RC_IN_TEXT 0x15        /* [UTF-8, 1..RC_IN_TEXT_MAX bytes] */
#define RC_IN_RELEASE_ALL 0x16 /* nothing more             1 byte */

#define RC_IN_TEXT_MAX 1024

enum rc_button {
    RC_BTN_LEFT = 0,
    RC_BTN_RIGHT = 1,
    RC_BTN_MIDDLE = 2,
    RC_BTN_BACK = 3,
    RC_BTN_FORWARD = 4
};

/* Wheel units: 120 is one notch, as on Windows. Positive dy scrolls the
 * content up (wheel turned away from the user); positive dx scrolls right.
 * Smaller values give smooth scrolling where programs support it. */
#define RC_WHEEL_NOTCH 120

typedef struct rc_input {
    int type;       /* RC_IN_* */
    int x, y;       /* MOVE_ABS: 0..65535; MOVE_REL: signed pixels */
    int button;     /* BUTTON: enum rc_button */
    int down;       /* BUTTON, KEY: 1 pressed, 0 released */
    int wheel_dx;   /* WHEEL */
    int wheel_dy;
    int hid;        /* KEY: USB HID usage, see hid_keys.h */
    const char *text; /* TEXT: points into the message, not terminated */
    size_t text_len;
} rc_input;

/* Decodes one binary input message from the page. Returns 1 and fills
 * *out, or 0 when the type is unknown, the length is wrong for the type,
 * a button or key code is out of range, or TEXT is empty, too long or not
 * valid UTF-8. Never reads past msg[n-1]. */
int rc_input_parse(const uint8_t *msg, size_t n, rc_input *out);

/* Encoders for the server side (and tests). Each writes one message to out
 * and returns its length; out must hold the stated size. */
size_t rc_put_cursor_pos(uint8_t out[6], int visible, int x, int y);
size_t rc_put_video_frame_header(uint8_t out[RC_VIDEO_FRAME_HEADER], uint32_t gen,
                                 int keyframe, uint32_t capture_ms);
size_t rc_put_video_init_header(uint8_t out[RC_VIDEO_INIT_HEADER], uint32_t gen);
size_t rc_put_cursor_shape_header(uint8_t out[RC_CURSOR_SHAPE_HEADER], int hot_x, int hot_y,
                                  int w, int h);

#endif
