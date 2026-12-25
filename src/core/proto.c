/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Decoding of the page's input messages and encoding of the server's
 * binary message headers (core/proto.h).
 */
#include "proto.h"

#include <string.h>

#include "hid_keys.h"

static unsigned rd16(const uint8_t *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static int rd16s(const uint8_t *p) {
    unsigned v = rd16(p);
    return v >= 0x8000u ? (int)v - 0x10000 : (int)v;
}

static void wr16(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Well-formed UTF-8 as RFC 3629 defines it: shortest form only, no
 * surrogates (U+D800..U+DFFF), nothing above U+10FFFF. NUL is refused too:
 * it cannot be typed. */
static int valid_utf8(const uint8_t *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        size_t need, k;
        uint32_t cp;
        if (c == 0) return 0;
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            need = 1;
            cp = c & 0x1Fu;
        } else if (c >= 0xE0 && c <= 0xEF) {
            need = 2;
            cp = c & 0x0Fu;
        } else if (c >= 0xF0 && c <= 0xF4) {
            need = 3;
            cp = c & 0x07u;
        } else {
            return 0; /* continuation byte, C0/C1 overlong lead, F5..FF */
        }
        if (n - i - 1 < need) return 0;
        for (k = 1; k <= need; k++) {
            uint8_t d = s[i + k];
            if ((d & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (d & 0x3Fu);
        }
        if (need == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;
        if (need == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
        i += need + 1;
    }
    return 1;
}

int rc_input_parse(const uint8_t *msg, size_t n, rc_input *out) {
    rc_input in;
    if (!msg || n < 1 || !out) return 0;
    memset(&in, 0, sizeof in);
    in.type = msg[0];
    switch (msg[0]) {
    case RC_IN_MOVE_ABS:
        if (n != 5) return 0;
        in.x = (int)rd16(msg + 1);
        in.y = (int)rd16(msg + 3);
        break;
    case RC_IN_MOVE_REL:
        if (n != 5) return 0;
        in.x = rd16s(msg + 1);
        in.y = rd16s(msg + 3);
        break;
    case RC_IN_BUTTON:
        if (n != 3 || msg[1] > RC_BTN_FORWARD || msg[2] > 1) return 0;
        in.button = msg[1];
        in.down = msg[2];
        break;
    case RC_IN_WHEEL:
        if (n != 5) return 0;
        in.wheel_dy = rd16s(msg + 1);
        in.wheel_dx = rd16s(msg + 3);
        break;
    case RC_IN_KEY: {
        unsigned hid;
        if (n != 4 || msg[3] > 1) return 0;
        hid = rd16(msg + 1);
        if (hid == HID_KEY_UNKNOWN || hid >= HID_KEY_COUNT) return 0;
        in.hid = (int)hid;
        in.down = msg[3];
        break;
    }
    case RC_IN_TEXT:
        if (n < 2 || n - 1 > RC_IN_TEXT_MAX || !valid_utf8(msg + 1, n - 1)) return 0;
        in.text = (const char *)(msg + 1);
        in.text_len = n - 1;
        break;
    case RC_IN_RELEASE_ALL:
        if (n != 1) return 0;
        break;
    default:
        return 0;
    }
    *out = in;
    return 1;
}

static unsigned clamp16(int v) {
    return v < 0 ? 0u : v > 65535 ? 65535u : (unsigned)v;
}

size_t rc_put_cursor_pos(uint8_t out[6], int visible, int x, int y) {
    out[0] = RC_MSG_CURSOR_POS;
    out[1] = (uint8_t)(visible ? 1 : 0);
    wr16(out + 2, clamp16(x));
    wr16(out + 4, clamp16(y));
    return 6;
}

size_t rc_put_video_frame_header(uint8_t out[RC_VIDEO_FRAME_HEADER], uint32_t gen,
                                 int keyframe, uint32_t capture_ms) {
    out[0] = RC_MSG_VIDEO_FRAME;
    wr32(out + 1, gen);
    out[5] = (uint8_t)(keyframe ? RC_VIDEO_FLAG_KEY : 0);
    wr32(out + 6, capture_ms);
    return RC_VIDEO_FRAME_HEADER;
}

size_t rc_put_video_init_header(uint8_t out[RC_VIDEO_INIT_HEADER], uint32_t gen) {
    out[0] = RC_MSG_VIDEO_INIT;
    wr32(out + 1, gen);
    return RC_VIDEO_INIT_HEADER;
}

size_t rc_put_cursor_shape_header(uint8_t out[RC_CURSOR_SHAPE_HEADER], int hot_x, int hot_y,
                                  int w, int h) {
    out[0] = RC_MSG_CURSOR_SHAPE;
    wr16(out + 1, clamp16(hot_x));
    wr16(out + 3, clamp16(hot_y));
    wr16(out + 5, clamp16(w));
    wr16(out + 7, clamp16(h));
    return RC_CURSOR_SHAPE_HEADER;
}
