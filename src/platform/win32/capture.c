/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * DXGI Desktop Duplication (adapted from the author's DONC capture). The
 * pointer is reported apart from the frame; the frame never leaves the GPU.
 */
#include "capture.h"

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4201) /* nameless struct/union in the SDK headers */
#endif
#include <d3d10.h>
#include <dxgi1_5.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "dxguid")
#endif

struct rc_capture {
    IDXGIOutput *output;
    IDXGIOutput1 *output1;
    IDXGIOutput5 *output5;   /* NULL before Windows 10 1703 */
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIOutputDuplication *dup;
    ID3D11Texture2D *last;   /* newest desktop image */
    LUID adapter;
    WCHAR device[32];
    int x, y, w, h;          /* desktop rectangle */
    int tex_w, tex_h;        /* native orientation */
    int rotation;
    int have_frame;
    /* pointer */
    int ptr_visible, ptr_x, ptr_y; /* top-left of the shape, desktop pixels */
    uint8_t *shape_raw;
    UINT shape_raw_cap;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info;
    int shape_valid;
    uint8_t *rgba;
    size_t rgba_cap;
    int rgba_w, rgba_h;
    unsigned shape_serial;
    LARGE_INTEGER qpc_freq;
};

/* ---- helpers ------------------------------------------------------------ */

int rc_norm_coord(int pos, int n) {
    if (n <= 1) return 0;
    if (pos < 0) pos = 0;
    if (pos > n - 1) pos = n - 1;
    return (int)(((int64_t)pos * 65535 + (n - 1) / 2) / (n - 1));
}

static int display_number(const WCHAR *dev) {
    /* "\\.\DISPLAY12" -> 12 */
    const WCHAR *p = dev;
    int n = 0, any = 0;
    while (*p && !(*p >= L'0' && *p <= L'9')) p++;
    while (*p >= L'0' && *p <= L'9') {
        n = n * 10 + (int)(*p - L'0');
        any = 1;
        p++;
    }
    return any ? n : 0;
}

static void protect_device(ID3D11Device *dev) {
    ID3D10Multithread *mt = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&mt))) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }
}

static int rotated_sideways(int rot) {
    return rot == DXGI_MODE_ROTATION_ROTATE90 || rot == DXGI_MODE_ROTATION_ROTATE270;
}

/* ---- monitor list ------------------------------------------------------- */

static int cmp_monitor(const void *a, const void *b) {
    const rc_capture_monitor *x = a, *y = b;
    if (x->number != y->number) return x->number < y->number ? -1 : 1;
    if (x->x != y->x) return x->x < y->x ? -1 : 1;
    return x->y < y->y ? -1 : (x->y > y->y);
}

int rc_capture_list(rc_capture_monitor *out, int max, int *primary) {
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;
    int n = 0;
    if (primary) *primary = 0;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac))) return 0;
    for (UINT ai = 0; n < max && IDXGIFactory1_EnumAdapters1(fac, ai, &ad) != DXGI_ERROR_NOT_FOUND; ai++) {
        DXGI_ADAPTER_DESC1 adesc;
        IDXGIOutput *o = NULL;
        IDXGIAdapter1_GetDesc1(ad, &adesc);
        for (UINT oi = 0; n < max && IDXGIAdapter1_EnumOutputs(ad, oi, &o) != DXGI_ERROR_NOT_FOUND; oi++) {
            DXGI_OUTPUT_DESC od;
            int dup = 0;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &od)) && od.AttachedToDesktop) {
                for (int k = 0; k < n; k++)
                    if (!wcscmp(out[k].device, od.DeviceName)) dup = 1;
                if (!dup) {
                    rc_capture_monitor *m = &out[n++];
                    MONITORINFO mi;
                    memset(m, 0, sizeof *m);
                    memset(&mi, 0, sizeof mi);
                    mi.cbSize = sizeof mi;
                    m->x = od.DesktopCoordinates.left;
                    m->y = od.DesktopCoordinates.top;
                    m->w = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
                    m->h = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
                    if (GetMonitorInfoW(od.Monitor, &mi)) m->primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
                    m->adapter = adesc.AdapterLuid;
                    wcsncpy_s(m->device, 32, od.DeviceName, _TRUNCATE);
                    m->number = display_number(od.DeviceName);
                }
            }
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter1_Release(ad);
    }
    IDXGIFactory1_Release(fac);
    qsort(out, (size_t)n, sizeof *out, cmp_monitor);
    for (int i = 0; i < n; i++) {
        out[i].id = i;
        snprintf(out[i].name, sizeof out[i].name, "Display %d (%d x %d)", i + 1, out[i].w, out[i].h);
        if (out[i].primary && primary) *primary = i;
    }
    return n;
}

/* ---- open / close ------------------------------------------------------- */

static HRESULT duplicate(rc_capture *c) {
    HRESULT hr = E_FAIL;
    if (c->output5) {
        DXGI_FORMAT fmts[1] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        hr = IDXGIOutput5_DuplicateOutput1(c->output5, (IUnknown *)c->dev, 0, 1, fmts, &c->dup);
    }
    if (FAILED(hr)) hr = IDXGIOutput1_DuplicateOutput(c->output1, (IUnknown *)c->dev, &c->dup);
    return hr;
}

static void describe_dup_error(HRESULT hr, char *err, size_t errlen) {
    if (!err || !errlen) return;
    if (hr == E_ACCESSDENIED)
        snprintf(err, errlen, "The screen cannot be captured right now (a secure screen such as UAC or the lock screen is shown).");
    else if (hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE)
        snprintf(err, errlen, "The screen cannot be captured right now (too many programs are capturing it).");
    else if (hr == DXGI_ERROR_UNSUPPORTED)
        snprintf(err, errlen, "This display does not support desktop duplication.");
    else
        snprintf(err, errlen, "Screen capture could not start (error 0x%08lX).", (unsigned long)hr);
}

/* Reads the duplication's description into the geometry fields. */
static void read_geometry(rc_capture *c, int *tw, int *th, int *rot, int *x, int *y, int *w, int *h) {
    DXGI_OUTDUPL_DESC dd;
    DXGI_OUTPUT_DESC od;
    IDXGIOutputDuplication_GetDesc(c->dup, &dd);
    IDXGIOutput_GetDesc(c->output, &od);
    *tw = (int)dd.ModeDesc.Width;
    *th = (int)dd.ModeDesc.Height;
    *rot = (int)dd.Rotation;
    if (*rot == DXGI_MODE_ROTATION_UNSPECIFIED) *rot = DXGI_MODE_ROTATION_IDENTITY;
    *x = od.DesktopCoordinates.left;
    *y = od.DesktopCoordinates.top;
    *w = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
    *h = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
    /* The desktop rectangle is in desktop orientation; trust the mode size
     * for the texture and derive the desktop size from it when they differ. */
    if (rotated_sideways(*rot)) {
        if (*w != *th || *h != *tw) { *w = *th; *h = *tw; }
    } else if (*w != *tw || *h != *th) {
        *w = *tw;
        *h = *th;
    }
}

rc_capture *rc_capture_open(const rc_capture_monitor *mon, char *err, size_t errlen) {
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL, *pick_ad = NULL;
    IDXGIOutput *pick_out = NULL;
    rc_capture *c = NULL;
    HRESULT hr;
    if (err && errlen) err[0] = 0;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac))) {
        if (err) snprintf(err, errlen, "DirectX graphics is not available.");
        return NULL;
    }
    for (UINT ai = 0; !pick_out && IDXGIFactory1_EnumAdapters1(fac, ai, &ad) != DXGI_ERROR_NOT_FOUND; ai++) {
        IDXGIOutput *o = NULL;
        for (UINT oi = 0; !pick_out && IDXGIAdapter1_EnumOutputs(ad, oi, &o) != DXGI_ERROR_NOT_FOUND; oi++) {
            DXGI_OUTPUT_DESC od;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &od)) && od.AttachedToDesktop && !wcscmp(od.DeviceName, mon->device)) {
                pick_out = o;
                pick_ad = ad;
                IDXGIAdapter1_AddRef(ad);
            } else {
                IDXGIOutput_Release(o);
            }
        }
        IDXGIAdapter1_Release(ad);
    }
    IDXGIFactory1_Release(fac);
    if (!pick_out) {
        if (err) snprintf(err, errlen, "The chosen display is no longer connected.");
        return NULL;
    }
    c = calloc(1, sizeof *c);
    if (!c) goto fail;
    QueryPerformanceFrequency(&c->qpc_freq);
    c->output = pick_out;
    pick_out = NULL;
    wcsncpy_s(c->device, 32, mon->device, _TRUNCATE);
    {
        DXGI_ADAPTER_DESC1 adesc;
        IDXGIAdapter1_GetDesc1(pick_ad, &adesc);
        c->adapter = adesc.AdapterLuid;
    }
    {
        D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        hr = D3D11CreateDevice((IDXGIAdapter *)pick_ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags, fl, 3, D3D11_SDK_VERSION,
                               &c->dev, NULL, &c->ctx);
        if (FAILED(hr))
            hr = D3D11CreateDevice((IDXGIAdapter *)pick_ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   fl, 3, D3D11_SDK_VERSION, &c->dev, NULL, &c->ctx);
        if (FAILED(hr)) {
            if (err) snprintf(err, errlen, "The graphics card could not be opened (error 0x%08lX).", (unsigned long)hr);
            goto fail;
        }
    }
    protect_device(c->dev);
    if (FAILED(IDXGIOutput_QueryInterface(c->output, &IID_IDXGIOutput1, (void **)&c->output1))) {
        if (err) snprintf(err, errlen, "Desktop duplication needs Windows 8 or later.");
        goto fail;
    }
    if (FAILED(IDXGIOutput_QueryInterface(c->output, &IID_IDXGIOutput5, (void **)&c->output5))) c->output5 = NULL;
    hr = duplicate(c);
    if (FAILED(hr)) {
        describe_dup_error(hr, err, errlen);
        goto fail;
    }
    read_geometry(c, &c->tex_w, &c->tex_h, &c->rotation, &c->x, &c->y, &c->w, &c->h);
    {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = (UINT)c->tex_w;
        td.Height = (UINT)c->tex_h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(c->dev, &td, NULL, &c->last))) {
            if (err) snprintf(err, errlen, "Out of video memory.");
            goto fail;
        }
        /* black until the first frame */
        {
            ID3D11RenderTargetView *rtv = NULL;
            if (SUCCEEDED(ID3D11Device_CreateRenderTargetView(c->dev, (ID3D11Resource *)c->last, NULL, &rtv))) {
                const FLOAT black[4] = {0, 0, 0, 1};
                ID3D11DeviceContext_ClearRenderTargetView(c->ctx, rtv, black);
                ID3D11RenderTargetView_Release(rtv);
            }
        }
    }
    IDXGIAdapter1_Release(pick_ad);
    return c;
fail:
    if (pick_out) IDXGIOutput_Release(pick_out);
    if (pick_ad) IDXGIAdapter1_Release(pick_ad);
    rc_capture_close(c);
    return NULL;
}

void rc_capture_close(rc_capture *c) {
    if (!c) return;
    if (c->dup) IDXGIOutputDuplication_Release(c->dup);
    if (c->last) ID3D11Texture2D_Release(c->last);
    if (c->ctx) ID3D11DeviceContext_Release(c->ctx);
    if (c->dev) ID3D11Device_Release(c->dev);
    if (c->output5) IDXGIOutput5_Release(c->output5);
    if (c->output1) IDXGIOutput1_Release(c->output1);
    if (c->output) IDXGIOutput_Release(c->output);
    free(c->shape_raw);
    free(c->rgba);
    free(c);
}

ID3D11Device *rc_capture_device(rc_capture *c) { return c->dev; }
LUID rc_capture_adapter(rc_capture *c) { return c->adapter; }

ID3D11Texture2D *rc_capture_texture(rc_capture *c, int *tex_w, int *tex_h) {
    if (tex_w) *tex_w = c->tex_w;
    if (tex_h) *tex_h = c->tex_h;
    return c->last;
}

void rc_capture_rect(rc_capture *c, int *x, int *y, int *w, int *h) {
    *x = c->x;
    *y = c->y;
    *w = c->w;
    *h = c->h;
}

int rc_capture_rotation(rc_capture *c) { return c->rotation; }

/* ---- pointer shape ------------------------------------------------------ */

int rc_pointer_to_rgba(int type, const uint8_t *src, int w, int h, int pitch, uint8_t *out) {
    /* class per pixel: 0 transparent, 1 opaque or blended colour, 2 inverts the screen */
    uint8_t *cls;
    int oh = type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? h / 2 : h;
    int x, y, any_invert = 0;
    if (!src || !out || w <= 0 || oh <= 0 || w > 1024 || oh > 1024) return 0;
    cls = calloc((size_t)w * (size_t)oh, 1);
    if (!cls) return 0;
    for (y = 0; y < oh; y++) {
        for (x = 0; x < w; x++) {
            uint8_t *d = out + ((size_t)y * (size_t)w + (size_t)x) * 4;
            uint8_t *k = cls + (size_t)y * (size_t)w + (size_t)x;
            if (type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                int bit = 0x80 >> (x & 7);
                int and_m = (src[(size_t)y * (size_t)pitch + (size_t)(x / 8)] & bit) != 0;
                int xor_m = (src[(size_t)(y + oh) * (size_t)pitch + (size_t)(x / 8)] & bit) != 0;
                if (!and_m) { /* replaces the screen: black or white */
                    uint8_t v = xor_m ? 255 : 0;
                    d[0] = d[1] = d[2] = v;
                    d[3] = 255;
                    *k = 1;
                } else if (xor_m) {
                    *k = 2;
                } else {
                    d[0] = d[1] = d[2] = d[3] = 0;
                }
            } else {
                const uint8_t *s = src + (size_t)y * (size_t)pitch + (size_t)x * 4; /* B G R A */
                if (type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                    d[0] = s[2];
                    d[1] = s[1];
                    d[2] = s[0];
                    d[3] = s[3];
                    *k = s[3] ? 1 : 0;
                } else { /* masked colour: alpha 0 replaces, alpha 255 XORs */
                    if (s[3] == 0) {
                        d[0] = s[2];
                        d[1] = s[1];
                        d[2] = s[0];
                        d[3] = 255;
                        *k = 1;
                    } else if (s[0] | s[1] | s[2]) {
                        *k = 2;
                    } else {
                        d[0] = d[1] = d[2] = d[3] = 0;
                    }
                }
            }
            if (*k == 2) any_invert = 1;
        }
    }
    if (any_invert) {
        /* Inverting pixels cannot be shown on a picture drawn on top of the
         * video: draw them black with a white outline, visible on any
         * background (the text I-beam of most programs is drawn this way). */
        for (y = 0; y < oh; y++)
            for (x = 0; x < w; x++) {
                uint8_t *d = out + ((size_t)y * (size_t)w + (size_t)x) * 4;
                uint8_t k = cls[(size_t)y * (size_t)w + (size_t)x];
                if (k == 2) {
                    d[0] = d[1] = d[2] = 0;
                    d[3] = 255;
                } else if (k == 0) {
                    int edge = 0;
                    for (int dy = -1; dy <= 1 && !edge; dy++)
                        for (int dx = -1; dx <= 1; dx++) {
                            int xx = x + dx, yy = y + dy;
                            if (xx >= 0 && yy >= 0 && xx < w && yy < oh && cls[(size_t)yy * (size_t)w + (size_t)xx] == 2) {
                                edge = 1;
                                break;
                            }
                        }
                    if (edge) {
                        d[0] = d[1] = d[2] = 255;
                        d[3] = 255;
                    }
                }
            }
    }
    free(cls);
    return oh;
}

static void convert_shape(rc_capture *c) {
    const DXGI_OUTDUPL_POINTER_SHAPE_INFO *si = &c->shape_info;
    int w = (int)si->Width;
    int oh = si->Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? (int)si->Height / 2 : (int)si->Height;
    size_t need;
    if (w <= 0 || oh <= 0) return;
    need = (size_t)w * (size_t)oh * 4;
    if (need > c->rgba_cap) {
        uint8_t *b = realloc(c->rgba, need);
        if (!b) return;
        c->rgba = b;
        c->rgba_cap = need;
    }
    if (rc_pointer_to_rgba((int)si->Type, c->shape_raw, w, (int)si->Height, (int)si->Pitch, c->rgba) <= 0) return;
    c->rgba_w = w;
    c->rgba_h = oh;
    c->shape_valid = 1;
    c->shape_serial++;
    if (c->shape_serial == 0) c->shape_serial = 1;
}

unsigned rc_capture_shape(rc_capture *c, const uint8_t **rgba, int *w, int *h, int *hot_x, int *hot_y) {
    if (!c->shape_valid) return 0;
    *rgba = c->rgba;
    *w = c->rgba_w;
    *h = c->rgba_h;
    *hot_x = (int)c->shape_info.HotSpot.x;
    *hot_y = (int)c->shape_info.HotSpot.y;
    return c->shape_serial;
}

int rc_capture_shape_type(rc_capture *c) { return c->shape_valid ? (int)c->shape_info.Type : 0; }

void rc_capture_pointer(rc_capture *c, int *visible, int *nx, int *ny) {
    int hx = c->shape_valid ? (int)c->shape_info.HotSpot.x : 0;
    int hy = c->shape_valid ? (int)c->shape_info.HotSpot.y : 0;
    *visible = c->ptr_visible;
    *nx = rc_norm_coord(c->ptr_x + hx, c->w);
    *ny = rc_norm_coord(c->ptr_y + hy, c->h);
}

/* ---- frames ------------------------------------------------------------- */

static uint64_t qpc_to_ms(rc_capture *c, LONGLONG q) {
    LONGLONG f = c->qpc_freq.QuadPart;
    if (f <= 0 || q <= 0) return 0;
    return (uint64_t)(q / f) * 1000u + (uint64_t)((q % f) * 1000 / f);
}

int rc_capture_next(rc_capture *c, int timeout_ms, uint64_t *present_ms) {
    DXGI_OUTDUPL_FRAME_INFO fi;
    IDXGIResource *res = NULL;
    HRESULT hr;
    int result = 0;
    if (present_ms) *present_ms = 0;
    if (!c->dup) {
        Sleep((DWORD)(timeout_ms < 0 ? 0 : (timeout_ms > 50 ? 50 : timeout_ms)));
        return RC_CAP_LOST;
    }
    hr = IDXGIOutputDuplication_AcquireNextFrame(c->dup, (UINT)(timeout_ms < 0 ? 0 : timeout_ms), &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return RC_CAP_TIMEOUT;
    if (FAILED(hr)) {
        IDXGIOutputDuplication_Release(c->dup);
        c->dup = NULL;
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) return RC_CAP_LOST;
        return RC_CAP_FAILED;
    }
    if (fi.LastPresentTime.QuadPart != 0 || !c->have_frame) {
        ID3D11Texture2D *tex = NULL;
        if (res && SUCCEEDED(IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&tex))) {
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc(tex, &d);
            if ((int)d.Width != c->tex_w || (int)d.Height != c->tex_h || d.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
                ID3D11Texture2D_Release(tex);
                IDXGIResource_Release(res);
                IDXGIOutputDuplication_ReleaseFrame(c->dup);
                return RC_CAP_FAILED;
            }
            ID3D11DeviceContext_CopyResource(c->ctx, (ID3D11Resource *)c->last, (ID3D11Resource *)tex);
            ID3D11Texture2D_Release(tex);
            c->have_frame = 1;
            result |= RC_CAP_DESKTOP;
            if (present_ms) *present_ms = qpc_to_ms(c, fi.LastPresentTime.QuadPart);
        }
    }
    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        int vis = fi.PointerPosition.Visible != 0;
        if (vis != c->ptr_visible || (vis && (fi.PointerPosition.Position.x != c->ptr_x ||
                                              fi.PointerPosition.Position.y != c->ptr_y)))
            result |= RC_CAP_POINTER;
        c->ptr_visible = vis;
        if (vis) {
            c->ptr_x = fi.PointerPosition.Position.x;
            c->ptr_y = fi.PointerPosition.Position.y;
        }
    }
    if (fi.PointerShapeBufferSize > 0) {
        if (fi.PointerShapeBufferSize > c->shape_raw_cap) {
            uint8_t *b = realloc(c->shape_raw, fi.PointerShapeBufferSize);
            if (b) {
                c->shape_raw = b;
                c->shape_raw_cap = fi.PointerShapeBufferSize;
            }
        }
        if (fi.PointerShapeBufferSize <= c->shape_raw_cap) {
            UINT req = 0;
            if (SUCCEEDED(IDXGIOutputDuplication_GetFramePointerShape(c->dup, c->shape_raw_cap, c->shape_raw, &req,
                                                                     &c->shape_info))) {
                unsigned before = c->shape_serial;
                convert_shape(c);
                if (c->shape_serial != before) result |= RC_CAP_SHAPE | RC_CAP_POINTER;
            }
        }
    }
    if (res) IDXGIResource_Release(res);
    IDXGIOutputDuplication_ReleaseFrame(c->dup);
    return result;
}

int rc_capture_reset(rc_capture *c) {
    HRESULT hr, why;
    int tw, th, rot, x, y, w, h;
    if (c->dup) {
        IDXGIOutputDuplication_Release(c->dup);
        c->dup = NULL;
    }
    why = ID3D11Device_GetDeviceRemovedReason(c->dev);
    if (why != S_OK) return -1;
    hr = duplicate(c);
    if (FAILED(hr)) {
        if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE || hr == DXGI_ERROR_SESSION_DISCONNECTED ||
            hr == DXGI_ERROR_ACCESS_LOST || hr == E_OUTOFMEMORY)
            return 0;
        return -1;
    }
    read_geometry(c, &tw, &th, &rot, &x, &y, &w, &h);
    if (tw != c->tex_w || th != c->tex_h || rot != c->rotation) return -1;
    c->x = x;
    c->y = y;
    c->have_frame = 0; /* take the first image even without a present */
    return 1;
}
