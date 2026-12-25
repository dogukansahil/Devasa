/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Media Foundation H.264 encoder (adapted from the author's DONC venc_mf):
 * hardware MFT of the same GPU first, software MFT as the fallback.
 */
#include "venc_mf.h"
#include "gpu_scale.h"

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4201) /* nameless struct/union in the SDK headers */
#endif
#include <d3d10.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <strmif.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* codecapi.h wants DEFINE_GUIDEX in C; the values we use are defined below
 * from the STATIC_CODECAPI_* macros. */
#ifndef DEFINE_GUIDEX
#define DEFINE_GUIDEX(n) EXTERN_C const GUID n
#endif
#include <codecapi.h>

#ifdef _MSC_VER
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxguid")
#pragma comment(lib, "mfplat")
#pragma comment(lib, "mfuuid")
#pragma comment(lib, "strmiids")
#pragma comment(lib, "ole32")
#pragma comment(lib, "oleaut32")
#endif

#define CAPI_GUID(n) static const GUID K_##n = {STATIC_CODECAPI_##n}
CAPI_GUID(AVLowLatencyMode);
CAPI_GUID(AVEncCommonRateControlMode);
CAPI_GUID(AVEncCommonMeanBitRate);
CAPI_GUID(AVEncCommonMaxBitRate);
CAPI_GUID(AVEncCommonBufferSize);
CAPI_GUID(AVEncCommonQualityVsSpeed);
CAPI_GUID(AVEncMPVDefaultBPictureCount);
CAPI_GUID(AVEncMPVGOPSize);
CAPI_GUID(AVEncVideoForceKeyFrame);

#define RING 6                /* NV12 textures, so a frame the MFT still holds is not overwritten */
#define WAIT_TIMEOUT_US 50000 /* longest wait for one frame's output */

static void dbg(const char *fmt, ...) {
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
    OutputDebugStringA("\n");
}

static uint64_t now_us(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart) * 1000000u + (uint64_t)((c.QuadPart % f.QuadPart) * 1000000 / f.QuadPart);
}

/* ---- Annex B ------------------------------------------------------------ */

/* Position of the next 00 00 01 at or after from, n if none. */
static size_t find_sc(const uint8_t *p, size_t n, size_t from) {
    for (size_t i = from; i + 2 < n; i++) {
        if (p[i + 2] > 1) {
            i += 2;
            continue;
        }
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) return i;
    }
    return n;
}

/* Calls fn for each NAL: start (first payload byte) and end (exclusive,
 * trailing zero of a 4-byte start code excluded), and the offset of its
 * start code (including a leading zero). */
typedef void (*nal_fn)(void *u, const uint8_t *p, size_t sc_off, size_t s, size_t e);

static void each_nal(const uint8_t *p, size_t n, nal_fn fn, void *u) {
    size_t i = find_sc(p, n, 0);
    while (i < n) {
        size_t s = i + 3, j = find_sc(p, n, s), e = j;
        size_t sc_off = (i > 0 && p[i - 1] == 0) ? i - 1 : i;
        while (j < n && e > s && p[e - 1] == 0) e--;
        if (s < e) fn(u, p, sc_off, s, e);
        i = j;
    }
}

typedef struct {
    int type;
    int found;
} has_ctx;

static void has_cb(void *u, const uint8_t *p, size_t sc_off, size_t s, size_t e) {
    has_ctx *h = u;
    (void)sc_off;
    (void)e;
    if ((p[s] & 0x1F) == h->type) h->found = 1;
}

int rc_annexb_has_nal(const uint8_t *p, size_t n, int type) {
    has_ctx h = {type, 0};
    each_nal(p, n, has_cb, &h);
    return h.found;
}

typedef struct {
    size_t first_non_aud; /* start code offset of the first NAL that is not an AUD */
    int seen;
} ins_ctx;

static void ins_cb(void *u, const uint8_t *p, size_t sc_off, size_t s, size_t e) {
    ins_ctx *c = u;
    (void)e;
    if (!c->seen && (p[s] & 0x1F) != 9) {
        c->first_non_aud = sc_off;
        c->seen = 1;
    }
}

size_t rc_annexb_insert_ps(const uint8_t *au, size_t n, const uint8_t *ps, size_t ps_len, uint8_t *out) {
    ins_ctx c = {0, 0};
    size_t at;
    each_nal(au, n, ins_cb, &c);
    at = c.seen ? c.first_non_aud : n;
    memcpy(out, au, at);
    memcpy(out + at, ps, ps_len);
    memcpy(out + at + ps_len, au + at, n - at);
    return n + ps_len;
}

/* ---- the MFT session ---------------------------------------------------- */

typedef struct {
    IMFActivate *act;
    IMFTransform *mft;
    IMFMediaEventGenerator *eg; /* async MFT only */
    ICodecAPI *api;
    IMFDXGIDeviceManager *dm;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    ID3D11Texture2D *stg;       /* NV12 staging texture for the system memory path */
    DWORD in_id, out_id;
    int hw, async, d3d;
    int mft_alloc_out;
    IMFSample *osample;
    IMFMediaBuffer *obuf;
    int w, h, fps;
    int need, inflight, lag, timeouts_row;
    int64_t frame_no;
    uint8_t *ps;                /* last SPS+PPS, Annex B */
    size_t ps_len, ps_cap;
    uint8_t *tmp;
    size_t tmp_cap;
    char name[96];
    rc_venc_out_fn cb;
    void *user;
    char err[96];
    HANDLE timer;
} mfenc;

static void wide_to_utf8(const WCHAR *w, char *out, int cap) {
    if (!w || !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL)) snprintf(out, (size_t)cap, "?");
}

static void act_name(IMFActivate *a, char *out, int cap) {
    WCHAR *w = NULL;
    UINT32 len = 0;
    if (SUCCEEDED(IMFActivate_GetAllocatedString(a, &MFT_FRIENDLY_NAME_Attribute, &w, &len))) {
        wide_to_utf8(w, out, cap);
        CoTaskMemFree(w);
    } else {
        snprintf(out, (size_t)cap, "H.264 encoder");
    }
}

static int act_is_hw(IMFActivate *a) {
    UINT32 fl = 0, len = 0;
    if (SUCCEEDED(IMFActivate_GetUINT32(a, &MF_TRANSFORM_FLAGS_Attribute, &fl)) && (fl & MFT_ENUM_FLAG_HARDWARE)) return 1;
    return SUCCEEDED(IMFActivate_GetStringLength(a, &MFT_ENUM_HARDWARE_URL_Attribute, &len));
}

static int act_luid(IMFActivate *a, LUID *l) {
    UINT64 v = 0;
    UINT32 got = 0;
    if (SUCCEEDED(IMFActivate_GetUINT64(a, &MFT_ENUM_ADAPTER_LUID, &v))) {
        memcpy(l, &v, sizeof *l);
        return 1;
    }
    return SUCCEEDED(IMFActivate_GetBlob(a, &MFT_ENUM_ADAPTER_LUID, (UINT8 *)l, sizeof *l, &got)) && got == sizeof *l;
}

static UINT32 enum_encoders(UINT32 flags, const LUID *luid, IMFActivate ***out) {
    MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO ot = {MFMediaType_Video, MFVideoFormat_H264};
    UINT32 n = 0;
    *out = NULL;
    if (luid) {
        IMFAttributes *at = NULL;
        if (SUCCEEDED(MFCreateAttributes(&at, 1))) {
            HRESULT hr;
            IMFAttributes_SetBlob(at, &MFT_ENUM_ADAPTER_LUID, (const UINT8 *)luid, sizeof *luid);
            hr = MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, flags, &in, &ot, at, out, &n);
            IMFAttributes_Release(at);
            if (SUCCEEDED(hr)) return n;
        }
    }
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &in, &ot, out, &n))) return 0;
    return n;
}

static void free_acts(IMFActivate **a, UINT32 n) {
    for (UINT32 i = 0; i < n; i++)
        if (a[i]) IMFActivate_Release(a[i]);
    CoTaskMemFree(a);
}

static int capi_u4(mfenc *e, const GUID *g, UINT32 v) {
    VARIANT var;
    if (!e->api) return 0;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    if (FAILED(ICodecAPI_SetValue(e->api, g, &var))) {
        dbg("%s: a codec setting was refused", e->name);
        return 0;
    }
    return 1;
}

static void capi_bool(mfenc *e, const GUID *g, int v) {
    VARIANT var;
    if (!e->api) return;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    if (FAILED(ICodecAPI_SetValue(e->api, g, &var))) {
        var.vt = VT_UI4;
        var.ulVal = v ? 1 : 0;
        ICodecAPI_SetValue(e->api, g, &var);
    }
}

static void set_video_attrs(IMFMediaType *t, int w, int h, int fps) {
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    /* MFSetAttributeSize/Ratio are C++ only: high 32 bits are width / numerator */
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, ((UINT64)(UINT32)w << 32) | (UINT32)h);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, ((UINT64)(UINT32)fps << 32) | 1u);
    IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1u);
    IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    IMFMediaType_SetUINT32(t, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    IMFMediaType_SetUINT32(t, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
}

static void mfenc_close(mfenc *e) {
    if (e->mft) {
        IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_COMMAND_FLUSH, 0);
        IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        if (e->dm) IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    if (e->api) ICodecAPI_Release(e->api);
    if (e->eg) {
        IMFShutdown *sd = NULL;
        if (SUCCEEDED(IMFTransform_QueryInterface(e->mft, &IID_IMFShutdown, (void **)&sd))) {
            IMFShutdown_Shutdown(sd);
            IMFShutdown_Release(sd);
        }
        IMFMediaEventGenerator_Release(e->eg);
    }
    if (e->mft) IMFTransform_Release(e->mft);
    if (e->act) {
        IMFActivate_ShutdownObject(e->act);
        IMFActivate_Release(e->act);
    }
    if (e->osample) IMFSample_Release(e->osample);
    if (e->obuf) IMFMediaBuffer_Release(e->obuf);
    if (e->dm) IMFDXGIDeviceManager_Release(e->dm);
    if (e->stg) ID3D11Texture2D_Release(e->stg);
    if (e->ctx) ID3D11DeviceContext_Release(e->ctx);
    if (e->dev) ID3D11Device_Release(e->dev);
    if (e->timer) CloseHandle(e->timer);
    free(e->ps);
    free(e->tmp);
    memset(e, 0, sizeof *e);
}

/* Takes ownership of act (released on failure too). */
static int mfenc_open(mfenc *e, IMFActivate *act, ID3D11Device *dev, int w, int h, int fps, int kbps) {
    static const UINT32 profiles[2] = {eAVEncH264VProfile_High, eAVEncH264VProfile_Main};
    IMFMediaType *ot = NULL, *it = NULL;
    IMFAttributes *at = NULL;
    MFT_OUTPUT_STREAM_INFO osi;
    const char *step = "ActivateObject";
    HRESULT hr;
    int pi;

    memset(e, 0, sizeof *e);
    e->act = act;
    e->dev = dev;
    ID3D11Device_AddRef(dev);
    ID3D11Device_GetImmediateContext(dev, &e->ctx);
    e->w = w;
    e->h = h;
    e->fps = fps;
    e->hw = act_is_hw(act);
    act_name(act, e->name, sizeof e->name);

    if (FAILED(hr = IMFActivate_ActivateObject(act, &IID_IMFTransform, (void **)&e->mft))) goto fail;
    if (SUCCEEDED(IMFTransform_GetAttributes(e->mft, &at)) && at) {
        UINT32 v = 0;
        if (SUCCEEDED(IMFAttributes_GetUINT32(at, &MF_TRANSFORM_ASYNC, &v)) && v) {
            e->async = 1;
            IMFAttributes_SetUINT32(at, &MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }
        IMFAttributes_SetUINT32(at, &MF_LOW_LATENCY, TRUE);
        v = 0;
        e->d3d = SUCCEEDED(IMFAttributes_GetUINT32(at, &MF_SA_D3D11_AWARE, &v)) && v;
        IMFAttributes_Release(at);
    }
    if (e->async) {
        step = "event generator";
        if (FAILED(hr = IMFTransform_QueryInterface(e->mft, &IID_IMFMediaEventGenerator, (void **)&e->eg))) goto fail;
    }
    if (e->d3d) {
        UINT token = 0;
        step = "D3D manager";
        if (FAILED(hr = MFCreateDXGIDeviceManager(&token, &e->dm))) goto fail;
        if (FAILED(hr = IMFDXGIDeviceManager_ResetDevice(e->dm, (IUnknown *)dev, token))) goto fail;
        if (FAILED(IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)e->dm))) {
            e->d3d = 0;
            IMFDXGIDeviceManager_Release(e->dm);
            e->dm = NULL;
        }
    }
    if (FAILED(IMFTransform_GetStreamIDs(e->mft, 1, &e->in_id, 1, &e->out_id))) e->in_id = e->out_id = 0;

    if (SUCCEEDED(IMFTransform_QueryInterface(e->mft, &IID_ICodecAPI, (void **)&e->api))) {
        UINT32 bps = (UINT32)kbps * 1000u;
        capi_bool(e, &K_AVLowLatencyMode, 1);
        /* Peak-constrained VBR: still and calm screens cost far less than
         * the mean, motion may borrow up to 1.4x of it for a moment, and a
         * full-screen video settles at the mean. CBR if the MFT refuses. */
        if (capi_u4(e, &K_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR)) {
            capi_u4(e, &K_AVEncCommonMeanBitRate, bps);
            capi_u4(e, &K_AVEncCommonMaxBitRate, (UINT32)((uint64_t)bps * 7 / 5));
        } else {
            capi_u4(e, &K_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
            capi_u4(e, &K_AVEncCommonMeanBitRate, bps);
            capi_u4(e, &K_AVEncCommonMaxBitRate, bps);
        }
        /* a VBV of about two frames: a keyframe never takes long to send */
        capi_u4(e, &K_AVEncCommonBufferSize, (UINT32)((uint64_t)bps * 2 / (UINT32)fps));
        capi_u4(e, &K_AVEncMPVDefaultBPictureCount, 0);
        capi_u4(e, &K_AVEncMPVGOPSize, (UINT32)fps * 60u);
        /* A GPU encodes 1080p in a few ms: spend some of the spare time on
         * better compression. The software MFT stays on the fast side. */
        capi_u4(e, &K_AVEncCommonQualityVsSpeed, e->hw ? 60 : 33);
    } else {
        e->api = NULL;
    }

    step = "output type";
    hr = E_FAIL;
    for (pi = 0; pi < 2 && FAILED(hr); pi++) {
        if (ot) IMFMediaType_Release(ot);
        ot = NULL;
        if (FAILED(hr = MFCreateMediaType(&ot))) goto fail;
        set_video_attrs(ot, w, h, fps);
        IMFMediaType_SetGUID(ot, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
        IMFMediaType_SetUINT32(ot, &MF_MT_AVG_BITRATE, (UINT32)kbps * 1000u);
        IMFMediaType_SetUINT32(ot, &MF_MT_MPEG2_PROFILE, profiles[pi]);
        IMFMediaType_SetUINT32(ot, &MF_MT_MAX_KEYFRAME_SPACING, (UINT32)fps * 60u);
        hr = IMFTransform_SetOutputType(e->mft, e->out_id, ot, 0);
    }
    if (FAILED(hr)) goto fail;

    step = "input type";
    for (DWORD i = 0;; i++) {
        IMFMediaType *cand = NULL;
        GUID s;
        if (FAILED(IMFTransform_GetInputAvailableType(e->mft, e->in_id, i, &cand))) break;
        if (SUCCEEDED(IMFMediaType_GetGUID(cand, &MF_MT_SUBTYPE, &s)) && IsEqualGUID(&s, &MFVideoFormat_NV12)) {
            it = cand;
            break;
        }
        IMFMediaType_Release(cand);
    }
    if (!it && FAILED(hr = MFCreateMediaType(&it))) goto fail;
    set_video_attrs(it, w, h, fps);
    IMFMediaType_SetGUID(it, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    if (FAILED(hr = IMFTransform_SetInputType(e->mft, e->in_id, it, 0))) goto fail;

    memset(&osi, 0, sizeof osi);
    IMFTransform_GetOutputStreamInfo(e->mft, e->out_id, &osi);
    e->mft_alloc_out = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    if (!e->mft_alloc_out) {
        DWORD cb = osi.cbSize > (DWORD)(w * h * 2) ? osi.cbSize : (DWORD)(w * h * 2);
        step = "output buffer";
        if (FAILED(hr = MFCreateSample(&e->osample))) goto fail;
        if (FAILED(hr = MFCreateMemoryBuffer(cb, &e->obuf))) goto fail;
        IMFSample_AddBuffer(e->osample, e->obuf);
    }
    if (!e->d3d) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        step = "staging texture";
        if (FAILED(hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &e->stg))) goto fail;
    }
    step = "stream start";
    if (FAILED(hr = IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0))) goto fail;
    if (FAILED(hr = IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) goto fail;

    e->timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    if (!e->timer) e->timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    IMFMediaType_Release(ot);
    IMFMediaType_Release(it);
    dbg("%s opened: %s, %s, %s", e->name, e->hw ? "hardware" : "software", e->async ? "async" : "sync",
        e->d3d ? "D3D11 input" : "system memory input");
    return 1;
fail:
    {
        char why[96];
        dbg("%s could not be opened: %s (0x%08lx)", e->name, step, (unsigned long)hr);
        snprintf(why, sizeof why, "%s, 0x%08lX", step, (unsigned long)hr);
        if (ot) IMFMediaType_Release(ot);
        if (it) IMFMediaType_Release(it);
        mfenc_close(e);
        memcpy(e->err, why, sizeof why);
    }
    return 0;
}

/* Caches SPS and PPS of an access unit (all of them, in order). */
typedef struct {
    mfenc *e;
    int reset;
    int sps, idr;
} scan_ctx;

static void scan_cb(void *u, const uint8_t *p, size_t sc_off, size_t s, size_t end) {
    scan_ctx *c = u;
    int t = p[s] & 0x1F;
    (void)sc_off;
    if (t == 7) c->sps = 1;
    if (t == 5) c->idr = 1;
    if (t == 7 || t == 8) {
        mfenc *e = c->e;
        size_t need;
        if (!c->reset) {
            e->ps_len = 0;
            c->reset = 1;
        }
        need = e->ps_len + 4 + (end - s);
        if (need > e->ps_cap) {
            uint8_t *b = realloc(e->ps, need + 64);
            if (!b) return;
            e->ps = b;
            e->ps_cap = need + 64;
        }
        memcpy(e->ps + e->ps_len, "\0\0\0\1", 4);
        memcpy(e->ps + e->ps_len + 4, p + s, end - s);
        e->ps_len = need;
    }
}

static void load_seq_header(mfenc *e) {
    IMFMediaType *t = NULL;
    UINT32 len = 0;
    if (FAILED(IMFTransform_GetOutputCurrentType(e->mft, e->out_id, &t))) return;
    if (SUCCEEDED(IMFMediaType_GetBlobSize(t, &MF_MT_MPEG_SEQUENCE_HEADER, &len)) && len > 0) {
        uint8_t *b = malloc(len);
        if (b && SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_MPEG_SEQUENCE_HEADER, b, len, NULL))) {
            scan_ctx c = {e, 0, 0, 0};
            each_nal(b, len, scan_cb, &c);
        }
        free(b);
    }
    IMFMediaType_Release(t);
}

static void deliver(mfenc *e, IMFSample *smp) {
    UINT32 clean = 0;
    IMFMediaBuffer *buf = NULL;
    BYTE *p = NULL;
    DWORD len = 0;
    IMFSample_GetUINT32(smp, &MFSampleExtension_CleanPoint, &clean);
    if (FAILED(IMFSample_ConvertToContiguousBuffer(smp, &buf))) return;
    if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &p, NULL, &len))) {
        if (len > 0) {
            scan_ctx c = {e, 0, 0, 0};
            const uint8_t *out = p;
            size_t olen = len;
            int key;
            each_nal(p, len, scan_cb, &c);
            /* an IDR slice is the keyframe; the clean point flag alone is not
             * trusted (some MFTs set it on recovery points) */
            key = c.idr;
            (void)clean;
            if (key && !c.sps && e->ps_len == 0) load_seq_header(e);
            if (key && !c.sps && e->ps_len > 0) {
                size_t need = e->ps_len + len;
                if (need > e->tmp_cap) {
                    uint8_t *b = realloc(e->tmp, need + need / 2);
                    if (b) {
                        e->tmp = b;
                        e->tmp_cap = need + need / 2;
                    }
                }
                if (need <= e->tmp_cap) {
                    olen = rc_annexb_insert_ps(p, len, e->ps, e->ps_len, e->tmp);
                    out = e->tmp;
                }
            }
            if (e->cb) e->cb(e->user, out, olen, key);
        }
        IMFMediaBuffer_Unlock(buf);
    }
    IMFMediaBuffer_Release(buf);
}

/* 1: a frame came out, 0: nothing (or the format changed), -1: error */
static int pull_output(mfenc *e) {
    MFT_OUTPUT_DATA_BUFFER odb;
    DWORD st = 0;
    HRESULT hr;
    memset(&odb, 0, sizeof odb);
    odb.dwStreamID = e->out_id;
    if (!e->mft_alloc_out) {
        IMFMediaBuffer_SetCurrentLength(e->obuf, 0);
        odb.pSample = e->osample;
    }
    hr = IMFTransform_ProcessOutput(e->mft, 0, 1, &odb, &st);
    if (odb.pEvents) IMFCollection_Release(odb.pEvents);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return 0;
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        IMFMediaType *t = NULL;
        if (SUCCEEDED(IMFTransform_GetOutputAvailableType(e->mft, e->out_id, 0, &t))) {
            HRESULT h2 = IMFTransform_SetOutputType(e->mft, e->out_id, t, 0);
            IMFMediaType_Release(t);
            if (FAILED(h2)) return -1;
        }
        e->ps_len = 0;
        return 0;
    }
    if (FAILED(hr)) {
        if (odb.pSample && e->mft_alloc_out) IMFSample_Release(odb.pSample);
        dbg("%s: ProcessOutput failed (0x%08lx)", e->name, (unsigned long)hr);
        return -1;
    }
    if (odb.pSample) {
        deliver(e, odb.pSample);
        if (e->mft_alloc_out) IMFSample_Release(odb.pSample);
        e->inflight--;
        return 1;
    }
    return 0;
}

static IMFSample *make_input(mfenc *e, ID3D11Texture2D *tex) {
    IMFSample *s = NULL;
    IMFMediaBuffer *b = NULL;
    int64_t dur;
    if (FAILED(MFCreateSample(&s))) return NULL;
    if (e->d3d) {
        IMF2DBuffer *b2 = NULL;
        DWORD cl = 0;
        if (FAILED(MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)tex, 0, FALSE, &b))) goto fail;
        if (SUCCEEDED(IMFMediaBuffer_QueryInterface(b, &IID_IMF2DBuffer, (void **)&b2))) {
            IMF2DBuffer_GetContiguousLength(b2, &cl);
            IMF2DBuffer_Release(b2);
        }
        IMFMediaBuffer_SetCurrentLength(b, cl ? cl : (DWORD)(e->w * e->h * 3 / 2));
    } else {
        D3D11_MAPPED_SUBRESOURCE m;
        DWORD sz = (DWORD)(e->w * e->h * 3 / 2);
        BYTE *d = NULL;
        const uint8_t *src, *uv;
        uint8_t *duv;
        ID3D11DeviceContext_CopyResource(e->ctx, (ID3D11Resource *)e->stg, (ID3D11Resource *)tex);
        if (FAILED(ID3D11DeviceContext_Map(e->ctx, (ID3D11Resource *)e->stg, 0, D3D11_MAP_READ, 0, &m))) goto fail;
        if (FAILED(MFCreateMemoryBuffer(sz, &b)) || FAILED(IMFMediaBuffer_Lock(b, &d, NULL, NULL))) {
            ID3D11DeviceContext_Unmap(e->ctx, (ID3D11Resource *)e->stg, 0);
            goto fail;
        }
        src = m.pData;
        for (int y = 0; y < e->h; y++) memcpy(d + (size_t)y * (size_t)e->w, src + (size_t)y * m.RowPitch, (size_t)e->w);
        uv = src + (size_t)m.RowPitch * (size_t)e->h;
        duv = d + (size_t)e->w * (size_t)e->h;
        for (int y = 0; y < e->h / 2; y++)
            memcpy(duv + (size_t)y * (size_t)e->w, uv + (size_t)y * m.RowPitch, (size_t)e->w);
        ID3D11DeviceContext_Unmap(e->ctx, (ID3D11Resource *)e->stg, 0);
        IMFMediaBuffer_Unlock(b);
        IMFMediaBuffer_SetCurrentLength(b, sz);
    }
    IMFSample_AddBuffer(s, b);
    IMFMediaBuffer_Release(b);
    dur = 10000000LL / e->fps;
    IMFSample_SetSampleTime(s, e->frame_no * dur);
    IMFSample_SetSampleDuration(s, dur);
    return s;
fail:
    if (b) IMFMediaBuffer_Release(b);
    IMFSample_Release(s);
    return NULL;
}

static void short_wait(mfenc *e) {
    if (e->timer) {
        LARGE_INTEGER due;
        due.QuadPart = -2000; /* 200 us */
        if (SetWaitableTimer(e->timer, &due, 0, NULL, NULL, FALSE)) {
            WaitForSingleObject(e->timer, 5);
            return;
        }
    }
    SwitchToThread();
}

static int pump_events(mfenc *e) {
    for (;;) {
        IMFMediaEvent *ev = NULL;
        MediaEventType type = MEUnknown;
        HRESULT st = S_OK;
        HRESULT hr = IMFMediaEventGenerator_GetEvent(e->eg, MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) return 0;
        if (FAILED(hr)) return -1;
        IMFMediaEvent_GetType(ev, &type);
        IMFMediaEvent_GetStatus(ev, &st);
        IMFMediaEvent_Release(ev);
        if (FAILED(st)) return -1;
        if (type == METransformNeedInput) {
            e->need++;
        } else if (type == METransformHaveOutput) {
            if (pull_output(e) < 0) return -1;
        } else if (type == MEError) {
            return -1;
        }
    }
}

static int mfenc_encode(mfenc *e, ID3D11Texture2D *tex, int idr) {
    uint64_t deadline;
    int submitted = 0;
    if (!e->async) {
        IMFSample *s;
        HRESULT hr;
        int r;
        if (idr) capi_u4(e, &K_AVEncVideoForceKeyFrame, 1);
        s = make_input(e, tex);
        if (!s) return -1;
        hr = IMFTransform_ProcessInput(e->mft, e->in_id, s, 0);
        if (hr == MF_E_NOTACCEPTING) {
            while (pull_output(e) > 0) {
            }
            hr = IMFTransform_ProcessInput(e->mft, e->in_id, s, 0);
        }
        IMFSample_Release(s);
        if (FAILED(hr)) return -1;
        e->frame_no++;
        e->inflight++;
        while ((r = pull_output(e)) > 0) {
        }
        if (r < 0) return -1;
        if (e->inflight < 0) e->inflight = 0;
        return 0;
    }
    deadline = now_us() + WAIT_TIMEOUT_US;
    for (;;) {
        if (pump_events(e) < 0) return -1;
        if (!submitted && e->need > 0) {
            IMFSample *s;
            HRESULT hr;
            if (e->inflight >= RING - 2) return 0; /* stalled: skip rather than overwrite textures */
            if (idr) capi_u4(e, &K_AVEncVideoForceKeyFrame, 1);
            s = make_input(e, tex);
            if (!s) return -1;
            hr = IMFTransform_ProcessInput(e->mft, e->in_id, s, 0);
            IMFSample_Release(s);
            if (FAILED(hr)) return -1;
            e->need--;
            e->frame_no++;
            e->inflight++;
            submitted = 1;
        }
        if (submitted && e->inflight <= e->lag) {
            e->timeouts_row = 0;
            return 0;
        }
        if (now_us() >= deadline) break;
        short_wait(e);
    }
    /* late output is delivered by the next call */
    if (submitted && ++e->timeouts_row >= 3 && e->lag < 2) {
        e->lag++;
        e->timeouts_row = 0;
    }
    return submitted ? 0 : 1;
}

/* ---- rc_venc ------------------------------------------------------------ */

struct rc_venc {
    mfenc e;
    rc_gpu_scale *gs;
    ID3D11Texture2D *ring[RING];
    int ri;
    int com, mf;
};

static ID3D11Texture2D *make_nv12(ID3D11Device *dev, int w, int h) {
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *t = NULL;
    memset(&td, 0, sizeof td);
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &t))) {
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &t))) return NULL;
    }
    return t;
}

static int device_luid(ID3D11Device *dev, LUID *l) {
    IDXGIDevice *dd = NULL;
    IDXGIAdapter *ad = NULL;
    int ok = 0;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dd))) {
        if (SUCCEEDED(IDXGIDevice_GetAdapter(dd, &ad))) {
            DXGI_ADAPTER_DESC d;
            if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &d))) {
                *l = d.AdapterLuid;
                ok = 1;
            }
            IDXGIAdapter_Release(ad);
        }
        IDXGIDevice_Release(dd);
    }
    return ok;
}

static int name_has(const char *name, const char *part) {
    size_t pl = strlen(part);
    for (const char *p = name; *p; p++)
        if (!_strnicmp(p, part, pl)) return 1;
    return 0;
}

static int open_encoder(mfenc *e, ID3D11Device *dev, const LUID *luid, const rc_venc_cfg *cfg, char *why, size_t whylen) {
    for (int pass = 0; pass < 2; pass++) {
        int hwpass = pass == 0;
        IMFActivate **acts = NULL;
        UINT32 n;
        if (hwpass && !cfg->allow_hw) continue;
        n = hwpass ? enum_encoders(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, luid, &acts)
                   : enum_encoders(MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, NULL, &acts);
        /* the vendor's own MFT first, generic D3D12 wrappers after */
        for (int round = 0; round < 2; round++) {
            for (UINT32 i = 0; i < n; i++) {
                char nm[96];
                IMFActivate *a;
                if (!acts[i]) continue;
                act_name(acts[i], nm, sizeof nm);
                if (round == 0 && name_has(nm, "DX12")) continue;
                if (hwpass && luid) {
                    LUID al;
                    if (act_luid(acts[i], &al) && memcmp(&al, luid, sizeof al) != 0) continue;
                }
                a = acts[i];
                acts[i] = NULL;
                if (mfenc_open(e, a, dev, cfg->w, cfg->h, cfg->fps, cfg->kbps)) {
                    free_acts(acts, n);
                    return 1;
                }
                if (why && whylen) snprintf(why, whylen, "%s: %s", nm, e->err);
            }
        }
        if (acts) free_acts(acts, n);
    }
    return 0;
}

rc_venc *rc_venc_open(const rc_venc_cfg *cfg, char *err, size_t errlen) {
    rc_venc *v = calloc(1, sizeof *v);
    char why[160] = "";
    LUID luid;
    int have_luid;
    if (err && errlen) err[0] = 0;
    if (!v) return NULL;
    v->com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        if (err) snprintf(err, errlen, "Windows Media Foundation is not available (an N edition needs the Media Feature Pack).");
        goto fail;
    }
    v->mf = 1;
    if (cfg->w < 64 || cfg->h < 64 || (cfg->w & 1) || (cfg->h & 1) || cfg->fps <= 0 || cfg->kbps <= 0) {
        if (err) snprintf(err, errlen, "Invalid video size %d x %d.", cfg->w, cfg->h);
        goto fail;
    }
    v->gs = rc_gpu_scale_open(cfg->dev, cfg->src, cfg->src_w, cfg->src_h, cfg->rotation, cfg->w, cfg->h);
    if (!v->gs) {
        if (err) snprintf(err, errlen, "The graphics card cannot scale the picture for the encoder.");
        goto fail;
    }
    for (int i = 0; i < RING; i++)
        if (!(v->ring[i] = make_nv12(cfg->dev, cfg->w, cfg->h))) {
            if (err) snprintf(err, errlen, "Out of video memory.");
            goto fail;
        }
    have_luid = device_luid(cfg->dev, &luid);
    if (!open_encoder(&v->e, cfg->dev, have_luid ? &luid : NULL, cfg, why, sizeof why)) {
        if (err) snprintf(err, errlen, "No H.264 encoder could be opened%s%s.", why[0] ? " (" : "", why[0] ? why : "");
        if (err && why[0]) strncat_s(err, errlen, ")", _TRUNCATE);
        goto fail;
    }
    return v;
fail:
    rc_venc_close(v);
    return NULL;
}

int rc_venc_encode(rc_venc *v, int force_idr, rc_venc_out_fn cb, void *user) {
    ID3D11Texture2D *tex = v->ring[v->ri];
    v->ri = (v->ri + 1) % RING;
    if (rc_gpu_scale_run(v->gs, tex) < 0) return -1;
    if (v->e.d3d) ID3D11DeviceContext_Flush(v->e.ctx);
    v->e.cb = cb;
    v->e.user = user;
    return mfenc_encode(&v->e, tex, force_idr) < 0 ? -1 : 0;
}

const char *rc_venc_name(const rc_venc *v) { return v->e.name; }
int rc_venc_is_hw(const rc_venc *v) { return v->e.hw; }

void rc_venc_close(rc_venc *v) {
    if (!v) return;
    if (v->e.mft || v->e.act) mfenc_close(&v->e);
    for (int i = 0; i < RING; i++)
        if (v->ring[i]) ID3D11Texture2D_Release(v->ring[i]);
    if (v->gs) rc_gpu_scale_close(v->gs);
    if (v->mf) MFShutdown();
    if (v->com) CoUninitialize();
    free(v);
}
