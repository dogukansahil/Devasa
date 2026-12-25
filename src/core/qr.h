/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * QR code encoder (ISO/IEC 18004), written from the standard: byte mode,
 * versions 1 to 10, error correction level M, the mask with the lowest
 * penalty. Enough for the join address ("http://192.168.1.20:8770").
 */
#ifndef RC_QR_H
#define RC_QR_H

#include <stddef.h>

#define RC_QR_MAX_VERSION 10
#define RC_QR_MAX_SIZE (17 + 4 * RC_QR_MAX_VERSION) /* 57 modules */

typedef struct rc_qr {
    int version;   /* 1..10 */
    int size;      /* modules per side, 17 + 4 * version */
    int mask;      /* 0..7, the mask that was chosen */
    unsigned char modules[RC_QR_MAX_SIZE * RC_QR_MAX_SIZE]; /* 1 = dark */
} rc_qr;

/* Encodes data[0..n) (bytes, usually UTF-8 text) in the smallest version
 * that holds it. Returns 1 on success, 0 when it does not fit version 10.
 * The quiet zone (4 modules on each side) is not part of the matrix. */
int rc_qr_encode(const unsigned char *data, size_t n, rc_qr *q);

/* 1 when the module at column x, row y is dark (0 outside the matrix). */
int rc_qr_dark(const rc_qr *q, int x, int y);

#endif
