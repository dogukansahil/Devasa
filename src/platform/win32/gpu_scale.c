/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * D3D11 Video Processor: BGRA -> NV12 with scaling (adapted from the
 * author's DONC gpu_scale).
 */
#include "gpu_scale.h"

#include <stdlib.h>
#include <string.h>

#define MAX_OUT_VIEWS 8

struct rc_gpu_scale {
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    ID3D11VideoDevice *vdev;
    ID3D11VideoContext *vctx;
    ID3D11VideoProcessorEnumerator *en;
    ID3D11VideoProcessor *vp;
    ID3D11VideoProcessorInputView *in_view;
    struct {
        ID3D11Texture2D *tex;
        ID3D11VideoProcessorOutputView *view;
    } outs[MAX_OUT_VIEWS];
    int nouts;
};

rc_gpu_scale *rc_gpu_scale_open(ID3D11Device *dev, ID3D11Texture2D *src, int in_w, int in_h, int rotation,
                                int out_w, int out_h) {
    rc_gpu_scale *g = calloc(1, sizeof *g);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE ics, ocs;
    UINT flags = 0;
    RECT sr, dr;
    if (!g) return NULL;
    g->dev = dev;
    ID3D11Device_AddRef(dev);
    ID3D11Device_GetImmediateContext(dev, &g->ctx);
    if (FAILED(ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&g->vdev))) goto fail;
    if (FAILED(ID3D11DeviceContext_QueryInterface(g->ctx, &IID_ID3D11VideoContext, (void **)&g->vctx))) goto fail;

    memset(&cd, 0, sizeof cd);
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = (UINT)in_w;
    cd.InputHeight = (UINT)in_h;
    cd.OutputWidth = (UINT)out_w;
    cd.OutputHeight = (UINT)out_h;
    cd.InputFrameRate.Numerator = 60;
    cd.InputFrameRate.Denominator = 1;
    cd.OutputFrameRate.Numerator = 60;
    cd.OutputFrameRate.Denominator = 1;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(g->vdev, &cd, &g->en))) goto fail;
    if (FAILED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(g->en, DXGI_FORMAT_NV12, &flags)) ||
        !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
        goto fail;
    flags = 0;
    if (FAILED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(g->en, DXGI_FORMAT_B8G8R8A8_UNORM, &flags)) ||
        !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT))
        goto fail;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessor(g->vdev, g->en, 0, &g->vp))) goto fail;

    memset(&ivd, 0, sizeof ivd);
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessorInputView(g->vdev, (ID3D11Resource *)src, g->en, &ivd, &g->in_view)))
        goto fail;

    /* full-range RGB in, BT.709 limited-range YCbCr out (the encoder's VUI says the same) */
    memset(&ics, 0, sizeof ics);
    memset(&ocs, 0, sizeof ocs);
    ics.RGB_Range = 0;
    ocs.YCbCr_Matrix = 1;
    ocs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(g->vctx, g->vp, 0, &ics);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(g->vctx, g->vp, &ocs);
    ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(g->vctx, g->vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(g->vctx, g->vp, 0, FALSE);
    sr.left = 0;
    sr.top = 0;
    sr.right = in_w;
    sr.bottom = in_h;
    dr.left = 0;
    dr.top = 0;
    dr.right = out_w;
    dr.bottom = out_h;
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(g->vctx, g->vp, 0, TRUE, &sr);
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(g->vctx, g->vp, 0, TRUE, &dr);
    ID3D11VideoContext_VideoProcessorSetOutputTargetRect(g->vctx, g->vp, TRUE, &dr);
    if (rotation == DXGI_MODE_ROTATION_ROTATE90 || rotation == DXGI_MODE_ROTATION_ROTATE180 ||
        rotation == DXGI_MODE_ROTATION_ROTATE270) {
        /* The duplicated image is in the panel's native orientation; turn it
         * the way the desktop is turned. */
        D3D11_VIDEO_PROCESSOR_ROTATION r = rotation == DXGI_MODE_ROTATION_ROTATE90    ? D3D11_VIDEO_PROCESSOR_ROTATION_90
                                           : rotation == DXGI_MODE_ROTATION_ROTATE180 ? D3D11_VIDEO_PROCESSOR_ROTATION_180
                                                                                      : D3D11_VIDEO_PROCESSOR_ROTATION_270;
        ID3D11VideoContext_VideoProcessorSetStreamRotation(g->vctx, g->vp, 0, TRUE, r);
    }
    return g;
fail:
    rc_gpu_scale_close(g);
    return NULL;
}

int rc_gpu_scale_run(rc_gpu_scale *g, ID3D11Texture2D *dst) {
    ID3D11VideoProcessorOutputView *ov = NULL;
    D3D11_VIDEO_PROCESSOR_STREAM st;
    for (int i = 0; i < g->nouts; i++)
        if (g->outs[i].tex == dst) {
            ov = g->outs[i].view;
            break;
        }
    if (!ov) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od;
        memset(&od, 0, sizeof od);
        od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessorOutputView(g->vdev, (ID3D11Resource *)dst, g->en, &od, &ov)))
            return -1;
        if (g->nouts == MAX_OUT_VIEWS) {
            ID3D11VideoProcessorOutputView_Release(g->outs[0].view);
            memmove(&g->outs[0], &g->outs[1], sizeof g->outs[0] * (MAX_OUT_VIEWS - 1));
            g->nouts--;
        }
        g->outs[g->nouts].tex = dst;
        g->outs[g->nouts].view = ov;
        g->nouts++;
    }
    memset(&st, 0, sizeof st);
    st.Enable = TRUE;
    st.pInputSurface = g->in_view;
    return SUCCEEDED(ID3D11VideoContext_VideoProcessorBlt(g->vctx, g->vp, ov, 0, 1, &st)) ? 0 : -1;
}

void rc_gpu_scale_close(rc_gpu_scale *g) {
    if (!g) return;
    for (int i = 0; i < g->nouts; i++) ID3D11VideoProcessorOutputView_Release(g->outs[i].view);
    if (g->in_view) ID3D11VideoProcessorInputView_Release(g->in_view);
    if (g->vp) ID3D11VideoProcessor_Release(g->vp);
    if (g->en) ID3D11VideoProcessorEnumerator_Release(g->en);
    if (g->vctx) ID3D11VideoContext_Release(g->vctx);
    if (g->vdev) ID3D11VideoDevice_Release(g->vdev);
    if (g->ctx) ID3D11DeviceContext_Release(g->ctx);
    if (g->dev) ID3D11Device_Release(g->dev);
    free(g);
}
