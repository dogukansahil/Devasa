/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * WebSocket (RFC 6455), server side: the handshake answer and framing.
 * No I/O: the engine feeds received bytes in and sends what comes out.
 */
#ifndef RC_WS_H
#define RC_WS_H

#include <stddef.h>
#include <stdint.h>

#include "rcbuf.h"

enum {
    RC_WS_CONT = 0x0,
    RC_WS_TEXT = 0x1,
    RC_WS_BINARY = 0x2,
    RC_WS_CLOSE = 0x8,
    RC_WS_PING = 0x9,
    RC_WS_PONG = 0xA
};

/* Client frames larger than this are refused: clients only send control
 * frames and short text. */
#define RC_WS_MAX_CLIENT_PAYLOAD 4096

/* Sec-WebSocket-Accept for a client key: base64(SHA-1(key + GUID)).
 * out receives 28 characters and a NUL. */
void rc_ws_accept_key(const char *client_key, char out[29]);

/* Appends the "101 Switching Protocols" response for client_key. */
void rc_ws_handshake_response(rc_buf *out, const char *client_key);

/* Appends one unmasked server frame (FIN set) with the given opcode. */
void rc_ws_frame(rc_buf *out, int opcode, const void *payload, size_t n);

/* Appends a close frame with a status code (1000 normal, 1001 going away,
 * 1002 protocol error, 1009 too big ...) and an optional short reason. */
void rc_ws_close_frame(rc_buf *out, int code, const char *reason);

typedef struct rc_ws_frame_info {
    int fin;
    int opcode;
    size_t header_len;   /* bytes before the payload */
    size_t payload_len;
    unsigned char *payload; /* points into the caller's buffer, unmasked */
} rc_ws_frame_info;

/* Reads one client frame from buf[0..len). Client frames must be masked.
 * Returns the frame's total size (header plus payload) and unmasks the
 * payload in place, 0 when more bytes are needed, or -1 for a protocol
 * error (unmasked frame, reserved bits or opcode, a control frame that is
 * fragmented or longer than 125 bytes, payload over
 * RC_WS_MAX_CLIENT_PAYLOAD). */
long rc_ws_parse(unsigned char *buf, size_t len, rc_ws_frame_info *f);

#endif
