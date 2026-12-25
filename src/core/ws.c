/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * WebSocket (RFC 6455) server side: accept key, frame writing and parsing.
 */
#include "ws.h"

#include <string.h>

#include "sha1.h"

#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

void rc_ws_accept_key(const char *client_key, char out[29]) {
    rc_sha1_ctx c;
    unsigned char digest[20];
    rc_sha1_init(&c);
    rc_sha1_update(&c, client_key, strlen(client_key));
    rc_sha1_update(&c, WS_GUID, strlen(WS_GUID));
    rc_sha1_final(&c, digest);
    rc_base64(digest, 20, out);
}

void rc_ws_handshake_response(rc_buf *out, const char *client_key) {
    char accept[29];
    rc_ws_accept_key(client_key, accept);
    rc_buf_puts(out, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: ");
    rc_buf_puts(out, accept);
    rc_buf_puts(out, "\r\n\r\n");
}

void rc_ws_frame(rc_buf *out, int opcode, const void *payload, size_t n) {
    unsigned char h[10];
    size_t hl;
    h[0] = (unsigned char)(0x80 | (opcode & 0x0F));
    if (n < 126) {
        h[1] = (unsigned char)n;
        hl = 2;
    } else if (n <= 65535) {
        h[1] = 126;
        h[2] = (unsigned char)(n >> 8);
        h[3] = (unsigned char)n;
        hl = 4;
    } else {
        uint64_t v = (uint64_t)n;
        int i;
        h[1] = 127;
        for (i = 0; i < 8; i++) h[2 + i] = (unsigned char)(v >> (56 - 8 * i));
        hl = 10;
    }
    rc_buf_reserve(out, hl + n);
    rc_buf_put(out, h, hl);
    rc_buf_put(out, payload, n);
}

void rc_ws_close_frame(rc_buf *out, int code, const char *reason) {
    unsigned char p[125];
    size_t rl = reason ? strlen(reason) : 0;
    if (rl > 123) rl = 123; /* control frames carry at most 125 bytes */
    p[0] = (unsigned char)(code >> 8);
    p[1] = (unsigned char)code;
    if (rl) memcpy(p + 2, reason, rl);
    rc_ws_frame(out, RC_WS_CLOSE, p, 2 + rl);
}

long rc_ws_parse(unsigned char *buf, size_t len, rc_ws_frame_info *f) {
    int fin, opcode, masked, i;
    uint64_t plen;
    size_t hl, total;
    const unsigned char *mask;

    if (len < 2) return 0;
    fin = (buf[0] & 0x80) != 0;
    opcode = buf[0] & 0x0F;
    if (buf[0] & 0x70) return -1;
    if (!(opcode <= 2 || (opcode >= 8 && opcode <= 10))) return -1;
    masked = (buf[1] & 0x80) != 0;
    if (!masked) return -1;
    plen = buf[1] & 0x7F;
    hl = 2;
    if (plen == 126) {
        if (len < 4) return 0;
        plen = ((uint64_t)buf[2] << 8) | buf[3];
        hl = 4;
    } else if (plen == 127) {
        if (len < 10) return 0;
        plen = 0;
        for (i = 0; i < 8; i++) plen = (plen << 8) | buf[2 + i];
        hl = 10;
    }
    /* Judge the size before waiting for the payload, so an oversized
     * frame is refused at once instead of being buffered. */
    if (plen > RC_WS_MAX_CLIENT_PAYLOAD) return -1;
    if (opcode >= 8 && (!fin || plen > 125)) return -1;
    hl += 4;
    total = hl + (size_t)plen;
    if (len < total) return 0;

    mask = buf + hl - 4;
    for (i = 0; i < (int)plen; i++) buf[hl + i] ^= mask[i & 3];
    f->fin = fin;
    f->opcode = opcode;
    f->header_len = hl;
    f->payload_len = (size_t)plen;
    f->payload = buf + hl;
    return (long)total;
}
