/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Annex B splitting, the sequence parameter set reader (ITU-T H.264
 * section 7.3.2.1.1) and the MP4 sample form. Written from the standard.
 */
#include "h264.h"

#include <stdio.h>
#include <string.h>

/* ---- Annex B ----------------------------------------------------------- */

/* Index of the next 00 00 01 at or after i, or n when there is none. */
static size_t find_start(const uint8_t *p, size_t n, size_t i) {
    while (i + 3 <= n) {
        if (p[i + 2] > 1) {
            i += 3; /* no start code can begin at i, i + 1 or i + 2 */
        } else if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            return i;
        } else {
            i++;
        }
    }
    return n;
}

size_t rc_h264_split(const uint8_t *p, size_t n, rc_nal *out, size_t max) {
    size_t count = 0, pos, sc;
    if (!p || n < 3) return 0;
    sc = find_start(p, n, 0);
    while (sc < n) {
        size_t next, end;
        pos = sc + 3;
        next = find_start(p, n, pos);
        /* The zero bytes before the next start code (the leading 00 of a
         * four byte start code, trailing_zero_8bits) belong to no NAL. */
        end = next;
        while (end > pos && p[end - 1] == 0) end--;
        if (end > pos) {
            if (count < max && out) {
                out[count].data = p + pos;
                out[count].len = end - pos;
                out[count].type = p[pos] & 0x1F;
            }
            count++;
        }
        sc = next;
    }
    return count;
}

/* ---- bit reader over the RBSP ------------------------------------------ */

#define RBSP_MAX 4096 /* an SPS with every scaling list is well under 1 KB */

typedef struct bits {
    const uint8_t *p;
    size_t nbits;
    size_t pos;
    int err;
} bits;

static unsigned read_bit(bits *b) {
    unsigned v;
    if (b->pos >= b->nbits) {
        b->err = 1;
        return 0;
    }
    v = (b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1u;
    b->pos++;
    return v;
}

static uint32_t read_bits(bits *b, int n) {
    uint32_t v = 0;
    int i;
    for (i = 0; i < n; i++) v = (v << 1) | read_bit(b);
    return v;
}

/* ue(v), section 9.1. Values above 2^32 - 2 are reported as errors. */
static uint32_t read_ue(bits *b) {
    int zeros = 0;
    while (read_bit(b) == 0) {
        if (b->err || ++zeros > 31) {
            b->err = 1;
            return 0;
        }
    }
    if (zeros == 0) return 0;
    return (uint32_t)(((uint64_t)1 << zeros) - 1 + read_bits(b, zeros));
}

/* se(v), section 9.1.1. */
static int32_t read_se(bits *b) {
    uint32_t k = read_ue(b);
    if (k & 1u) return (int32_t)((k >> 1) + 1);
    return -(int32_t)(k >> 1);
}

/* Removes emulation prevention bytes (00 00 03 -> 00 00). */
static size_t unescape(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
    size_t i, o = 0;
    int zeros = 0;
    for (i = 0; i < n; i++) {
        if (zeros >= 2 && in[i] == 3) {
            zeros = 0;
            continue;
        }
        if (o >= cap) return (size_t)-1;
        out[o++] = in[i];
        zeros = in[i] == 0 ? zeros + 1 : 0;
    }
    return o;
}

/* scaling_list(), section 7.3.2.1.1.1: only parsed, the values are not needed. */
static void skip_scaling_list(bits *b, int size) {
    int last = 8, next = 8, j;
    for (j = 0; j < size && !b->err; j++) {
        if (next != 0) {
            int32_t delta = read_se(b);
            if (delta < -128 || delta > 127) {
                b->err = 1;
                return;
            }
            next = (last + (int)delta + 256) % 256;
        }
        if (next != 0) last = next;
    }
}

static int high_profile(int p) {
    return p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 || p == 118 ||
           p == 128 || p == 138 || p == 139 || p == 134 || p == 135;
}

int rc_h264_parse_sps(const uint8_t *nal, size_t len, rc_sps_info *out) {
    uint8_t rbsp[RBSP_MAX];
    size_t rl;
    bits b;
    int profile, chroma = 1, separate = 0, frame_mbs_only, cropping;
    uint32_t v, width_mbs, height_units;
    uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    long w, h, unit_x, unit_y;

    if (!nal || !out || len < 5) return 0;
    if ((nal[0] & 0x80) || (nal[0] & 0x1F) != RC_NAL_SPS) return 0;
    rl = unescape(nal + 1, len - 1, rbsp, sizeof rbsp);
    if (rl == (size_t)-1 || rl < 4) return 0;
    b.p = rbsp;
    b.nbits = rl * 8;
    b.pos = 0;
    b.err = 0;

    profile = (int)read_bits(&b, 8);
    memset(out, 0, sizeof *out);
    out->profile_idc = profile;
    out->constraint_flags = (int)read_bits(&b, 8);
    out->level_idc = (int)read_bits(&b, 8);
    if (read_ue(&b) > 31) return 0; /* seq_parameter_set_id */

    if (high_profile(profile)) {
        v = read_ue(&b); /* chroma_format_idc */
        if (v > 3) return 0;
        chroma = (int)v;
        if (chroma == 3) separate = (int)read_bit(&b);
        if (read_ue(&b) > 6) return 0; /* bit_depth_luma_minus8 */
        if (read_ue(&b) > 6) return 0; /* bit_depth_chroma_minus8 */
        read_bit(&b);                  /* qpprime_y_zero_transform_bypass_flag */
        if (read_bit(&b)) {            /* seq_scaling_matrix_present_flag */
            int i, lists = chroma != 3 ? 8 : 12;
            for (i = 0; i < lists && !b.err; i++) {
                if (read_bit(&b)) skip_scaling_list(&b, i < 6 ? 16 : 64);
            }
        }
    }
    if (read_ue(&b) > 12) return 0; /* log2_max_frame_num_minus4 */
    v = read_ue(&b);                /* pic_order_cnt_type */
    if (v > 2) return 0;
    if (v == 0) {
        if (read_ue(&b) > 12) return 0; /* log2_max_pic_order_cnt_lsb_minus4 */
    } else if (v == 1) {
        uint32_t i, cycle;
        read_bit(&b); /* delta_pic_order_always_zero_flag */
        read_se(&b);  /* offset_for_non_ref_pic */
        read_se(&b);  /* offset_for_top_to_bottom_field */
        cycle = read_ue(&b);
        if (cycle > 255) return 0;
        for (i = 0; i < cycle && !b.err; i++) read_se(&b);
    }
    read_ue(&b);  /* max_num_ref_frames */
    read_bit(&b); /* gaps_in_frame_num_value_allowed_flag */
    width_mbs = read_ue(&b);
    height_units = read_ue(&b);
    frame_mbs_only = (int)read_bit(&b);
    if (!frame_mbs_only) read_bit(&b); /* mb_adaptive_frame_field_flag */
    read_bit(&b);                      /* direct_8x8_inference_flag */
    cropping = (int)read_bit(&b);
    if (cropping) {
        crop_l = read_ue(&b);
        crop_r = read_ue(&b);
        crop_t = read_ue(&b);
        crop_b = read_ue(&b);
    }
    /* The VUI that may follow holds nothing needed here. */
    if (b.err) return 0;
    if (width_mbs >= 1024 || height_units >= 1024) return 0; /* over 16384 pixels */

    w = ((long)width_mbs + 1) * 16;
    h = ((long)height_units + 1) * 16 * (2 - frame_mbs_only);
    /* Table 6-1 and equations 7-19 .. 7-22. */
    if (separate || chroma == 0) {
        unit_x = 1;
        unit_y = 2 - frame_mbs_only;
    } else {
        long sub_w = chroma == 3 ? 1 : 2, sub_h = chroma == 1 ? 2 : 1;
        unit_x = sub_w;
        unit_y = sub_h * (2 - frame_mbs_only);
    }
    if (crop_l > 16384 || crop_r > 16384 || crop_t > 16384 || crop_b > 16384) return 0;
    w -= unit_x * ((long)crop_l + (long)crop_r);
    h -= unit_y * ((long)crop_t + (long)crop_b);
    if (w <= 0 || h <= 0) return 0;
    out->width = (int)w;
    out->height = (int)h;
    return 1;
}

void rc_h264_codec_string(const rc_sps_info *s, char out[16]) {
    snprintf(out, 16, "avc1.%02x%02x%02x", (unsigned)(s->profile_idc & 0xFF),
             (unsigned)(s->constraint_flags & 0xFF), (unsigned)(s->level_idc & 0xFF));
}

size_t rc_h264_to_sample(const rc_nal *nals, size_t count, rc_buf *out) {
    size_t i, written = 0, total = 0;
    for (i = 0; i < count; i++) {
        int t = nals[i].type;
        if (t == RC_NAL_SPS || t == RC_NAL_PPS || t == RC_NAL_AUD || nals[i].len == 0) continue;
        total += 4 + nals[i].len;
    }
    rc_buf_reserve(out, total);
    for (i = 0; i < count; i++) {
        uint8_t len[4];
        size_t n = nals[i].len;
        int t = nals[i].type;
        if (t == RC_NAL_SPS || t == RC_NAL_PPS || t == RC_NAL_AUD || n == 0) continue;
        len[0] = (uint8_t)(n >> 24);
        len[1] = (uint8_t)(n >> 16);
        len[2] = (uint8_t)(n >> 8);
        len[3] = (uint8_t)n;
        rc_buf_put(out, len, 4);
        rc_buf_put(out, nals[i].data, n);
        written++;
    }
    return written;
}
