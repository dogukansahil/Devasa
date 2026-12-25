/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * SHA-1 (FIPS 180-4). Used only for the WebSocket handshake, where the
 * protocol requires it; it is not used for anything security related.
 */
#ifndef RC_SHA1_H
#define RC_SHA1_H

#include <stddef.h>
#include <stdint.h>

typedef struct rc_sha1_ctx {
    uint32_t h[5];
    uint64_t total;          /* bytes hashed so far */
    unsigned char block[64];
    size_t used;             /* bytes in block */
} rc_sha1_ctx;

void rc_sha1_init(rc_sha1_ctx *c);
void rc_sha1_update(rc_sha1_ctx *c, const void *data, size_t n);
void rc_sha1_final(rc_sha1_ctx *c, unsigned char out[20]);

/* One call: digest of data[0..n). */
void rc_sha1(const void *data, size_t n, unsigned char out[20]);

#endif
