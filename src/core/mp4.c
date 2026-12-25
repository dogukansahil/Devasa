/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Fragmented MP4 writer, from ISO/IEC 14496-12 (boxes) and 14496-15
 * (avcC). Box sizes are written as a placeholder and patched when the box
 * is closed, so nesting needs no size arithmetic.
 */
#include "mp4.h"

static void u8(rc_buf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    rc_buf_put(b, &c, 1);
}

static void u16(rc_buf *b, unsigned v) {
    unsigned char c[2];
    c[0] = (unsigned char)(v >> 8);
    c[1] = (unsigned char)v;
    rc_buf_put(b, c, 2);
}

static void u32(rc_buf *b, uint32_t v) {
    unsigned char c[4];
    c[0] = (unsigned char)(v >> 24);
    c[1] = (unsigned char)(v >> 16);
    c[2] = (unsigned char)(v >> 8);
    c[3] = (unsigned char)v;
    rc_buf_put(b, c, 4);
}

static void u64(rc_buf *b, uint64_t v) {
    u32(b, (uint32_t)(v >> 32));
    u32(b, (uint32_t)v);
}

static void zeros(rc_buf *b, size_t n) {
    static const unsigned char z[32] = {0};
    while (n > 0) {
        size_t k = n > sizeof z ? sizeof z : n;
        rc_buf_put(b, z, k);
        n -= k;
    }
}

static void put_be32_at(rc_buf *b, size_t at, uint32_t v) {
    b->data[at] = (unsigned char)(v >> 24);
    b->data[at + 1] = (unsigned char)(v >> 16);
    b->data[at + 2] = (unsigned char)(v >> 8);
    b->data[at + 3] = (unsigned char)v;
}

/* Opens a box; returns where it starts, for box_end(). */
static size_t box(rc_buf *b, const char type[4]) {
    size_t at = b->len;
    u32(b, 0);
    rc_buf_put(b, type, 4);
    return at;
}

/* A full box: version and 24 bits of flags after the type. */
static size_t full_box(rc_buf *b, const char type[4], unsigned version, uint32_t flags) {
    size_t at = box(b, type);
    u32(b, ((uint32_t)version << 24) | (flags & 0xFFFFFFu));
    return at;
}

static void box_end(rc_buf *b, size_t at) {
    put_be32_at(b, at, (uint32_t)(b->len - at));
}

/* The unity matrix of tkhd and mvhd (16.16, 16.16, 2.30 fixed point). */
static void matrix(rc_buf *b) {
    u32(b, 0x00010000);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0x00010000);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0x40000000);
}

static void avcc(rc_buf *b, const uint8_t *sps, size_t sps_len, const uint8_t *pps, size_t pps_len) {
    size_t at = box(b, "avcC");
    u8(b, 1);                                  /* configurationVersion */
    u8(b, sps_len > 1 ? sps[1] : 0);           /* AVCProfileIndication */
    u8(b, sps_len > 2 ? sps[2] : 0);           /* profile_compatibility */
    u8(b, sps_len > 3 ? sps[3] : 0);           /* AVCLevelIndication */
    u8(b, 0xFC | 3);                           /* reserved, lengthSizeMinusOne = 3 */
    u8(b, 0xE0 | 1);                           /* reserved, numOfSequenceParameterSets */
    u16(b, (unsigned)sps_len);
    rc_buf_put(b, sps, sps_len);
    u8(b, 1);                                  /* numOfPictureParameterSets */
    u16(b, (unsigned)pps_len);
    rc_buf_put(b, pps, pps_len);
    box_end(b, at);
}

void rc_mp4_init_segment(rc_buf *out, const uint8_t *sps, size_t sps_len,
                         const uint8_t *pps, size_t pps_len, int width, int height) {
    size_t ftyp, moov, mvhd, trak, tkhd, mdia, mdhd, hdlr, minf, vmhd, dinf, dref, url, stbl, stsd, avc1,
        stts, stsc, stsz, stco, mvex, trex;
    unsigned w = width > 0 && width < 65536 ? (unsigned)width : 0;
    unsigned h = height > 0 && height < 65536 ? (unsigned)height : 0;

    ftyp = box(out, "ftyp");
    rc_buf_put(out, "iso5", 4); /* major brand */
    u32(out, 512);              /* minor version */
    rc_buf_put(out, "iso5iso6avc1mp41", 16);
    box_end(out, ftyp);

    moov = box(out, "moov");

    mvhd = full_box(out, "mvhd", 0, 0);
    u32(out, 0);                /* creation_time */
    u32(out, 0);                /* modification_time */
    u32(out, RC_MP4_TIMESCALE); /* timescale */
    u32(out, 0);                /* duration: unknown, live */
    u32(out, 0x00010000);       /* rate 1.0 */
    u16(out, 0x0100);           /* volume 1.0 */
    zeros(out, 2 + 8);          /* reserved */
    matrix(out);
    zeros(out, 6 * 4);          /* pre_defined */
    u32(out, 2);                /* next_track_ID */
    box_end(out, mvhd);

    trak = box(out, "trak");
    tkhd = full_box(out, "tkhd", 0, 0x000003); /* track_enabled | track_in_movie */
    u32(out, 0);        /* creation_time */
    u32(out, 0);        /* modification_time */
    u32(out, 1);        /* track_ID */
    u32(out, 0);        /* reserved */
    u32(out, 0);        /* duration */
    zeros(out, 8);      /* reserved */
    u16(out, 0);        /* layer */
    u16(out, 0);        /* alternate_group */
    u16(out, 0);        /* volume: 0 for video */
    u16(out, 0);        /* reserved */
    matrix(out);
    u32(out, (uint32_t)w << 16); /* width, 16.16 */
    u32(out, (uint32_t)h << 16); /* height, 16.16 */
    box_end(out, tkhd);

    mdia = box(out, "mdia");
    mdhd = full_box(out, "mdhd", 0, 0);
    u32(out, 0);
    u32(out, 0);
    u32(out, RC_MP4_TIMESCALE);
    u32(out, 0);
    u16(out, 0x55C4); /* language "und", ISO-639-2/T packed in 5-bit letters */
    u16(out, 0);      /* pre_defined */
    box_end(out, mdhd);

    hdlr = full_box(out, "hdlr", 0, 0);
    u32(out, 0); /* pre_defined */
    rc_buf_put(out, "vide", 4);
    zeros(out, 12); /* reserved */
    rc_buf_put(out, "VideoHandler", 13); /* name with its NUL */
    box_end(out, hdlr);

    minf = box(out, "minf");
    vmhd = full_box(out, "vmhd", 0, 1);
    u16(out, 0);     /* graphicsmode: copy */
    zeros(out, 6);   /* opcolor */
    box_end(out, vmhd);

    dinf = box(out, "dinf");
    dref = full_box(out, "dref", 0, 0);
    u32(out, 1); /* entry_count */
    url = full_box(out, "url ", 0, 1); /* media data is in this file */
    box_end(out, url);
    box_end(out, dref);
    box_end(out, dinf);

    stbl = box(out, "stbl");
    stsd = full_box(out, "stsd", 0, 0);
    u32(out, 1); /* entry_count */
    avc1 = box(out, "avc1");
    zeros(out, 6);       /* SampleEntry reserved */
    u16(out, 1);         /* data_reference_index */
    u16(out, 0);         /* pre_defined */
    u16(out, 0);         /* reserved */
    zeros(out, 12);      /* pre_defined */
    u16(out, w);
    u16(out, h);
    u32(out, 0x00480000); /* horizresolution 72 dpi */
    u32(out, 0x00480000); /* vertresolution 72 dpi */
    u32(out, 0);          /* reserved */
    u16(out, 1);          /* frame_count */
    zeros(out, 32);       /* compressorname: empty Pascal string */
    u16(out, 0x0018);     /* depth */
    u16(out, 0xFFFF);     /* pre_defined = -1 */
    avcc(out, sps, sps_len, pps, pps_len);
    box_end(out, avc1);
    box_end(out, stsd);

    /* Empty sample tables: every sample lives in the fragments. */
    stts = full_box(out, "stts", 0, 0);
    u32(out, 0);
    box_end(out, stts);
    stsc = full_box(out, "stsc", 0, 0);
    u32(out, 0);
    box_end(out, stsc);
    stsz = full_box(out, "stsz", 0, 0);
    u32(out, 0); /* sample_size */
    u32(out, 0); /* sample_count */
    box_end(out, stsz);
    stco = full_box(out, "stco", 0, 0);
    u32(out, 0);
    box_end(out, stco);
    box_end(out, stbl);

    box_end(out, minf);
    box_end(out, mdia);
    box_end(out, trak);

    mvex = box(out, "mvex");
    trex = full_box(out, "trex", 0, 0);
    u32(out, 1); /* track_ID */
    u32(out, 1); /* default_sample_description_index */
    u32(out, 0); /* default_sample_duration */
    u32(out, 0); /* default_sample_size */
    u32(out, 0); /* default_sample_flags */
    box_end(out, trex);
    box_end(out, mvex);

    box_end(out, moov);
}

/* Sample flags (ISO/IEC 14496-12 section 8.8.3.1): is_leading 2 bits,
 * sample_depends_on 2, sample_is_depended_on 2, sample_has_redundancy 2,
 * sample_padding_value 3, sample_is_non_sync_sample 1, degradation 16. */
#define FLAGS_KEY 0x02000000u     /* depends on no other sample */
#define FLAGS_DELTA 0x01010000u   /* depends on others, not a sync sample */

void rc_mp4_media_segment(rc_buf *out, uint32_t seq, uint64_t decode_time, uint32_t duration,
                          int keyframe, const uint8_t *sample, size_t sample_len) {
    size_t moof, mfhd, traf, tfhd, tfdt, trun, offset_at;

    rc_buf_reserve(out, 120 + sample_len);
    moof = box(out, "moof");
    mfhd = full_box(out, "mfhd", 0, 0);
    u32(out, seq);
    box_end(out, mfhd);

    traf = box(out, "traf");
    tfhd = full_box(out, "tfhd", 0, 0x020000); /* default-base-is-moof */
    u32(out, 1);                                /* track_ID */
    box_end(out, tfhd);

    tfdt = full_box(out, "tfdt", 1, 0);
    u64(out, decode_time);
    box_end(out, tfdt);

    /* data-offset, sample-duration, sample-size and sample-flags present */
    trun = full_box(out, "trun", 0, 0x000001 | 0x000100 | 0x000200 | 0x000400);
    u32(out, 1); /* sample_count */
    offset_at = out->len;
    u32(out, 0); /* data_offset, patched below */
    u32(out, duration);
    u32(out, (uint32_t)sample_len);
    u32(out, keyframe ? FLAGS_KEY : FLAGS_DELTA);
    box_end(out, trun);
    box_end(out, traf);
    box_end(out, moof);

    /* The offset counts from the start of moof to the first sample byte,
     * which follows the 8 byte mdat header. */
    put_be32_at(out, offset_at, (uint32_t)(out->len - moof + 8));
    u32(out, (uint32_t)(8 + sample_len));
    rc_buf_put(out, "mdat", 4);
    rc_buf_put(out, sample, sample_len);
}
