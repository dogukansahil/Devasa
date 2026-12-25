/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * GPU scaling and colour conversion with the D3D11 Video Processor: the
 * captured BGRA desktop texture becomes an NV12 texture of the encoded
 * size (BT.709, limited range), rotated upright when the display is.
 */
#ifndef RC_GPU_SCALE_H
#define RC_GPU_SCALE_H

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

typedef struct rc_gpu_scale rc_gpu_scale;

/* src: BGRA texture of in_w x in_h (native orientation of the display).
 * rotation: DXGI_MODE_ROTATION_* of the display. out_w x out_h: the
 * upright output size. NULL when the GPU has no usable video processor. */
rc_gpu_scale *rc_gpu_scale_open(ID3D11Device *dev, ID3D11Texture2D *src, int in_w, int in_h, int rotation,
                                int out_w, int out_h);

/* Scales the source into dst (an NV12 texture of out_w x out_h). 0 on success. */
int rc_gpu_scale_run(rc_gpu_scale *g, ID3D11Texture2D *dst);

void rc_gpu_scale_close(rc_gpu_scale *g);

#endif
