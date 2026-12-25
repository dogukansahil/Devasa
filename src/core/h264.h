/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The little H.264 (ITU-T H.264 / ISO/IEC 14496-10) knowledge needed to
 * put an encoder's output into MP4: splitting an Annex B byte stream into
 * NAL units, reading the picture size and profile from a sequence
 * parameter set, and the codec string the browser asks for. No decoding.
 */
#ifndef RC_H264_H
#define RC_H264_H

#include <stddef.h>
#include <stdint.h>

#include "rcbuf.h"

enum {
    RC_NAL_SLICE = 1,
    RC_NAL_IDR = 5,
    RC_NAL_SEI = 6,
    RC_NAL_SPS = 7,
    RC_NAL_PPS = 8,
    RC_NAL_AUD = 9
};

typedef struct rc_nal {
    const uint8_t *data; /* first byte is the NAL header, start code removed */
    size_t len;          /* trailing zero bytes of the start code removed */
    int type;            /* data[0] & 0x1F */
} rc_nal;

/* Splits an Annex B stream (00 00 01 or 00 00 00 01 start codes) into at
 * most max NAL units. Bytes before the first start code are ignored.
 * Returns the number found (which may exceed max; only max are stored). */
size_t rc_h264_split(const uint8_t *p, size_t n, rc_nal *out, size_t max);

typedef struct rc_sps_info {
    int profile_idc;     /* 66 baseline, 77 main, 100 high ... */
    int constraint_flags; /* the byte after profile_idc */
    int level_idc;
    int width, height;   /* display size, cropping applied */
} rc_sps_info;

/* Reads an SPS NAL (header byte included, emulation prevention bytes
 * still in place). Returns 1, or 0 when it is malformed or uses features
 * this reader does not handle (it handles every profile an encoder for
 * screen content uses, scaling lists included). */
int rc_h264_parse_sps(const uint8_t *nal, size_t len, rc_sps_info *out);

/* "avc1.PPCCLL" in lower-case hex from the SPS, for
 * MediaSource.isTypeSupported('video/mp4; codecs="..."'). out: 16 bytes. */
void rc_h264_codec_string(const rc_sps_info *s, char out[16]);

/* Appends the NAL units of an access unit to out in MP4 sample form: each
 * NAL prefixed with its length as a 32-bit big-endian number. SPS, PPS
 * and AUD units are left out (they live in the init segment). Returns the
 * number of NAL units written. */
size_t rc_h264_to_sample(const rc_nal *nals, size_t count, rc_buf *out);

#endif
