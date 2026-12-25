/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * A small PNG writer: 8-bit RGBA, an adaptive filter per row, and deflate
 * (LZ77 with hash chains, fixed or dynamic Huffman codes, stored blocks for
 * data that does not compress) written from RFC 1950 and 1951, so no
 * compression library is needed.
 */
#ifndef RC_PNG_H
#define RC_PNG_H

#include "rcbuf.h"

/* Appends a PNG of rgba (w * h pixels, 4 bytes each, rows top-down) to out. */
void rc_png_rgba(rc_buf *out, const unsigned char *rgba, int w, int h);

/* CRC-32 (PNG / zlib polynomial) and Adler-32, exposed for the tests. */
unsigned long rc_crc32(unsigned long crc, const unsigned char *p, size_t n);
unsigned long rc_adler32(unsigned long adler, const unsigned char *p, size_t n);

#endif
