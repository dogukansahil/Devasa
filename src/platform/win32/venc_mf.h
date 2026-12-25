/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * H.264 encoder with Media Foundation: a hardware MFT of the capture's GPU
 * first, the software MFT otherwise. Low latency, no B-frames, constant
 * bit rate. The captured BGRA texture is scaled to NV12 on the GPU
 * (gpu_scale.c) and fed to the encoder without leaving video memory when
 * the MFT accepts D3D11 textures.
 *
 * Output: one Annex B access unit per input frame. Every keyframe carries
 * SPS and PPS (taken from the sequence header when the MFT leaves them out).
 */
#ifndef RC_VENC_MF_H
#define RC_VENC_MF_H

#define COBJMACROS
#include <windows.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4201) /* nameless struct/union in the SDK headers */
#endif
#include <d3d11.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <stddef.h>
#include <stdint.h>

typedef struct rc_venc rc_venc;

typedef void (*rc_venc_out_fn)(void *user, const uint8_t *annexb, size_t n, int keyframe);

typedef struct rc_venc_cfg {
    ID3D11Device *dev;     /* the capture's device */
    ID3D11Texture2D *src;  /* BGRA source texture, src_w x src_h, native orientation */
    int src_w, src_h;
    int rotation;          /* DXGI_MODE_ROTATION_* */
    int w, h;              /* encoded size, even */
    int fps;
    int kbps;
    int allow_hw;          /* 0: software encoder only */
} rc_venc_cfg;

/* COM must be initialized (multithreaded) on the calling thread. */
rc_venc *rc_venc_open(const rc_venc_cfg *cfg, char *err, size_t errlen);

/* Scales the source texture as it is now and encodes it. The output (if
 * the encoder delivers it in time, normally before this returns) goes to
 * cb. force_idr makes this frame a keyframe. Returns 0, or -1 when the
 * encoder failed and must be opened again. */
int rc_venc_encode(rc_venc *v, int force_idr, rc_venc_out_fn cb, void *user);

const char *rc_venc_name(const rc_venc *v);
int rc_venc_is_hw(const rc_venc *v);
void rc_venc_close(rc_venc *v);

/* Annex B helpers (pure, exposed for tests). */

/* Returns 1 if the access unit has a NAL of this type. */
int rc_annexb_has_nal(const uint8_t *p, size_t n, int type);

/* Writes ps (Annex B SPS/PPS) into au after any access unit delimiter and
 * before everything else. out must hold n + ps_len bytes. Returns the
 * length written. */
size_t rc_annexb_insert_ps(const uint8_t *au, size_t n, const uint8_t *ps, size_t ps_len, uint8_t *out);

#endif
