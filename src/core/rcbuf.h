/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Growable byte buffer, allocation helpers that abort on out-of-memory,
 * and a base64 encoder.
 */
#ifndef RC_DSBUF_H
#define RC_DSBUF_H

#include <stddef.h>

typedef struct rc_buf {
    unsigned char *data;
    size_t len;
    size_t cap;
} rc_buf;

void *rc_xmalloc(size_t n);
void *rc_xcalloc(size_t count, size_t size);
void *rc_xrealloc(void *p, size_t n);

void rc_buf_init(rc_buf *b);
void rc_buf_free(rc_buf *b);
void rc_buf_reserve(rc_buf *b, size_t extra);       /* room for extra more bytes */
void rc_buf_put(rc_buf *b, const void *p, size_t n);
void rc_buf_puts(rc_buf *b, const char *s);
void rc_buf_printf(rc_buf *b, const char *fmt, ...); /* vsnprintf formatting */
void rc_buf_consume(rc_buf *b, size_t n);           /* drop n bytes from the front */
void rc_buf_clear(rc_buf *b);                       /* len = 0, memory kept */

/* Writes the base64 of in[0..n) to out followed by a NUL and returns the
 * number of characters (without the NUL). out must hold
 * RC_BASE64_LEN(n) + 1 bytes. */
#define RC_BASE64_LEN(n) (4 * (((n) + 2) / 3))
size_t rc_base64(const unsigned char *in, size_t n, char *out);

#endif
