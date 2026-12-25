/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The PC's sound: WASAPI loopback of the default output on its own thread,
 * converted to interleaved stereo s16 at 48000 Hz (resampled when the mix
 * rate differs) and handed to a callback. Follows the default output when
 * the user switches it.
 */
#ifndef RC_AUDIO_WASAPI_H
#define RC_AUDIO_WASAPI_H

#include <stddef.h>
#include <stdint.h>

typedef void (*rc_audio_fn)(void *user, const int16_t *frames, size_t count);

typedef struct rc_audio rc_audio;

/* Starts the capture thread; fn runs on it. NULL on failure. */
rc_audio *rc_audio_start(rc_audio_fn fn, void *user);
void rc_audio_stop(rc_audio *a);

/* The last problem for the user ("" if none) and the mix format. */
void rc_audio_status(rc_audio *a, char *err, size_t errlen, int *rate, int *channels);

/* ---- resampler (pure, exposed for tests) ---- */

#define RC_RS_MAX_CH 8

/* 4-point cubic (Catmull-Rom) interpolation, streaming. */
typedef struct rc_resampler {
    int channels;
    double step;  /* input frames per output frame */
    double pos;   /* position of the next output between hist[1] and hist[2] */
    float hist[4][RC_RS_MAX_CH];
    int primed;
} rc_resampler;

void rc_resampler_init(rc_resampler *r, int in_rate, int out_rate, int channels);

/* Consumes in_frames interleaved frames, writes at most out_cap frames, and
 * returns the number written. out_cap of in_frames * out/in + 4 is enough. */
size_t rc_resampler_run(rc_resampler *r, const float *in, size_t in_frames, float *out, size_t out_cap);

#endif
