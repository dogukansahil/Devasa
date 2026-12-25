/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The small part of HTTP/1.1 that Devasa needs: reading a request head
 * (method, path, the headers a WebSocket upgrade uses) and writing a
 * complete response. No I/O: bytes in, bytes out.
 */
#ifndef RC_HTTP_H
#define RC_HTTP_H

#include <stddef.h>

#include "rcbuf.h"

/* A request head larger than this is refused (431). */
#define RC_HTTP_MAX_HEAD 8192

typedef struct rc_http_request {
    char method[16];       /* "GET", ... */
    char path[512];        /* target without the query string, "/" ... */
    char ws_key[64];       /* Sec-WebSocket-Key, empty if missing */
    int ws_version;        /* Sec-WebSocket-Version, 0 if missing */
    int upgrade_websocket; /* Upgrade: websocket and Connection: upgrade */
    int keep_alive;        /* HTTP/1.1 without "Connection: close" */
} rc_http_request;

/* Parses the request head at buf[0..len).
 * Returns the length of the head including the blank line when a complete
 * head was read, 0 when more bytes are needed, -1 for a malformed request
 * and -2 when the head is longer than RC_HTTP_MAX_HEAD. Header names are
 * matched case-insensitively; header values may be folded in lists
 * ("Connection: keep-alive, Upgrade"). */
int rc_http_parse(const char *buf, size_t len, rc_http_request *req);

/* Appends a complete response: status line, Content-Type (omitted when
 * NULL), Content-Length, "Cache-Control: no-store",
 * "X-Content-Type-Options: nosniff", optional extra header lines (each
 * ending in "\r\n", may be NULL), the blank line and the body. */
void rc_http_response(rc_buf *out, int status, const char *content_type, const void *body, size_t body_len,
                      const char *extra_headers);

/* The reason phrase for a status code ("OK", "Not Found", ...). */
const char *rc_http_reason(int status);

#endif
