/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Fragmented MP4 (ISO/IEC 14496-12 and -15) for Media Source Extensions:
 * one init segment per stream, then one media segment per frame. Written
 * from the standards; no I/O.
 *
 * Init segment:  ftyp (iso5, iso6, avc1, mp41 ... see mp4.c)
 *                moov { mvhd, trak { tkhd, mdia { mdhd, hdlr "vide",
 *                minf { vmhd, dinf/dref, stbl { stsd/avc1/avcC, empty stts,
 *                stsc, stsz, stco } } } }, mvex { trex } }
 * Media segment: moof { mfhd, traf { tfhd (default-base-is-moof),
 *                tfdt (version 1), trun (data offset, one sample with
 *                duration, size, flags) } }, mdat
 *
 * The track has id 1, no edit list, duration 0 (live), and the timescale
 * RC_MP4_TIMESCALE.
 */
#ifndef RC_MP4_H
#define RC_MP4_H

#include <stddef.h>
#include <stdint.h>

#include "rcbuf.h"

#define RC_MP4_TIMESCALE 90000

/* Appends the init segment. sps/pps: one NAL each, header byte included,
 * as rc_h264_split() returns them. width/height: from the SPS. */
void rc_mp4_init_segment(rc_buf *out, const uint8_t *sps, size_t sps_len,
                         const uint8_t *pps, size_t pps_len, int width, int height);

/* Appends one media segment holding one sample.
 * seq: fragment sequence number, 1 for the first fragment of a stream.
 * decode_time: in RC_MP4_TIMESCALE units since the start of the stream.
 * duration: of this sample in the same units.
 * keyframe: sets the sync-sample flags (depends_on = 2, not non-sync);
 *           other frames get depends_on = 1 and sample_is_non_sync.
 * sample: length-prefixed NAL units (rc_h264_to_sample). */
void rc_mp4_media_segment(rc_buf *out, uint32_t seq, uint64_t decode_time, uint32_t duration,
                          int keyframe, const uint8_t *sample, size_t sample_len);

#endif
