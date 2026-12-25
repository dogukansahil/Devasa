/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * WASAPI loopback capture (adapted from the author's Dospeka
 * capture_wasapi.c), with a cubic resampler to 48000 Hz.
 */
#define COBJMACROS
#include <windows.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_wasapi.h"
#include "core/pcm.h"

#ifdef _MSC_VER
#pragma comment(lib, "ole32")
#pragma comment(lib, "avrt")
#endif

/* Our own copies of the identifiers, so no import library has to define them. */
static const GUID k_clsid_enumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID k_iid_enumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID k_iid_audio_client = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID k_iid_capture_client = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const GUID k_iid_notification = {0x7991EEC9, 0x7E89, 0x4D85, {0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0}};
static const GUID k_iid_unknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID k_subtype_float = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const GUID k_subtype_pcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

#define BUFFER_HNS 200000 /* 20 ms in 100 ns units */
#define POLL_MS 10
#define RETRY_MS 2000
#define RETRY_SOON_MS 200
#define OUT_RATE 48000

enum { SAMPLE_F32, SAMPLE_F64, SAMPLE_U8, SAMPLE_S16, SAMPLE_S24, SAMPLE_S32 };
enum { SESSION_STOP, SESSION_RESTART, SESSION_RETRY, SESSION_RETRY_SOON };

struct rc_audio {
    IMMNotificationClient nc; /* first: the callbacks cast self back to rc_audio */
    HANDLE thread;
    HANDLE stop_ev;
    HANDLE wake_ev;
    volatile LONG default_changed;
    rc_audio_fn fn;
    void *user;
    CRITICAL_SECTION lock; /* err, rate, channels */
    char err[160];
    int rate, channels;
    float *buf;       /* converted input */
    size_t buf_cap;
    float *rs;        /* resampled */
    size_t rs_cap;
    int16_t *wire;
    size_t wire_cap;
    rc_resampler resampler;
};

/* ---- resampler ---------------------------------------------------------- */

void rc_resampler_init(rc_resampler *r, int in_rate, int out_rate, int channels) {
    memset(r, 0, sizeof *r);
    r->channels = channels < 1 ? 1 : (channels > RC_RS_MAX_CH ? RC_RS_MAX_CH : channels);
    r->step = (double)in_rate / (double)(out_rate > 0 ? out_rate : 1);
    r->pos = 0.0;
}

size_t rc_resampler_run(rc_resampler *r, const float *in, size_t in_frames, float *out, size_t out_cap) {
    const int ch = r->channels;
    size_t o = 0;
    for (size_t i = 0; i < in_frames; i++) {
        memmove(r->hist[0], r->hist[1], sizeof r->hist[0] * 3);
        memcpy(r->hist[3], in + i * (size_t)ch, sizeof(float) * (size_t)ch);
        if (r->primed < 3) {
            r->primed++;
            if (r->primed < 3) continue;
        }
        /* outputs between hist[1] (t = 0) and hist[2] (t = 1) */
        while (r->pos < 1.0 && o < out_cap) {
            const float t = (float)r->pos;
            for (int c = 0; c < ch; c++) {
                const float p0 = r->hist[0][c], p1 = r->hist[1][c], p2 = r->hist[2][c], p3 = r->hist[3][c];
                out[o * (size_t)ch + (size_t)c] =
                    p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
            }
            o++;
            r->pos += r->step;
        }
        r->pos -= 1.0;
        if (r->pos < 0.0) r->pos = 0.0; /* only when out_cap ran out */
    }
    return o;
}

/* ---- notifications ------------------------------------------------------ */

static HRESULT STDMETHODCALLTYPE nc_query(IMMNotificationClient *self, REFIID riid, void **out) {
    if (IsEqualGUID(riid, &k_iid_unknown) || IsEqualGUID(riid, &k_iid_notification)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE nc_addref(IMMNotificationClient *self) {
    (void)self;
    return 1;
}
static ULONG STDMETHODCALLTYPE nc_release(IMMNotificationClient *self) {
    (void)self;
    return 1;
}
static HRESULT STDMETHODCALLTYPE nc_state(IMMNotificationClient *self, LPCWSTR id, DWORD state) {
    (void)self;
    (void)id;
    (void)state;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE nc_added(IMMNotificationClient *self, LPCWSTR id) {
    (void)self;
    (void)id;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE nc_removed(IMMNotificationClient *self, LPCWSTR id) {
    (void)self;
    (void)id;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE nc_default(IMMNotificationClient *self, EDataFlow flow, ERole role, LPCWSTR id) {
    rc_audio *a = (rc_audio *)self;
    (void)id;
    /* only flag it: reopening happens on the capture thread */
    if (flow == eRender && (role == eConsole || role == eMultimedia)) {
        InterlockedExchange(&a->default_changed, 1);
        SetEvent(a->wake_ev);
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE nc_property(IMMNotificationClient *self, LPCWSTR id, const PROPERTYKEY key) {
    (void)self;
    (void)id;
    (void)key;
    return S_OK;
}

static IMMNotificationClientVtbl nc_vtbl = {nc_query, nc_addref, nc_release, nc_state,
                                            nc_added, nc_removed, nc_default, nc_property};

/* ---- helpers ------------------------------------------------------------ */

static void set_error(rc_audio *a, const char *msg) {
    EnterCriticalSection(&a->lock);
    snprintf(a->err, sizeof a->err, "%s", msg ? msg : "");
    LeaveCriticalSection(&a->lock);
}

static int sample_kind(const WAVEFORMATEX *wf) {
    int is_float = 0, is_pcm = 0;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE *x = (const WAVEFORMATEXTENSIBLE *)wf;
        is_float = IsEqualGUID(&x->SubFormat, &k_subtype_float);
        is_pcm = IsEqualGUID(&x->SubFormat, &k_subtype_pcm);
    } else {
        is_float = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        is_pcm = wf->wFormatTag == WAVE_FORMAT_PCM;
    }
    if (is_float && wf->wBitsPerSample == 32) return SAMPLE_F32;
    if (is_float && wf->wBitsPerSample == 64) return SAMPLE_F64;
    if (is_pcm) {
        switch (wf->wBitsPerSample) {
        case 8: return SAMPLE_U8;
        case 16: return SAMPLE_S16;
        case 24: return SAMPLE_S24;
        case 32: return SAMPLE_S32;
        default: break;
        }
    }
    return -1;
}

static int grow(void **p, size_t *cap, size_t need, size_t elem) {
    void *b;
    if (need <= *cap) return 1;
    b = realloc(*p, need * 2 * elem);
    if (!b) return 0;
    *p = b;
    *cap = need * 2;
    return 1;
}

/* Converts frames of the mix format to float, keeping at most 8 channels. */
static void convert(const BYTE *in, size_t frames, int channels, int kind, float *out) {
    int keep = channels > RC_RS_MAX_CH ? RC_RS_MAX_CH : channels;
    int bytes = kind == SAMPLE_F64 ? 8 : kind == SAMPLE_U8 ? 1 : kind == SAMPLE_S16 ? 2 : kind == SAMPLE_S24 ? 3 : 4;
    for (size_t f = 0; f < frames; f++) {
        for (int c = 0; c < keep; c++) {
            const BYTE *p = in + (f * (size_t)channels + (size_t)c) * (size_t)bytes;
            float v;
            switch (kind) {
            case SAMPLE_F32: memcpy(&v, p, 4); break;
            case SAMPLE_F64: {
                double d;
                memcpy(&d, p, 8);
                v = (float)d;
                break;
            }
            case SAMPLE_U8: v = ((float)p[0] - 128.0f) / 128.0f; break;
            case SAMPLE_S16: {
                int16_t s;
                memcpy(&s, p, 2);
                v = (float)s / 32768.0f;
                break;
            }
            case SAMPLE_S24: {
                int32_t s = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24);
                v = (float)((double)s / 2147483648.0);
                break;
            }
            default: {
                int32_t s;
                memcpy(&s, p, 4);
                v = (float)((double)s / 2147483648.0);
                break;
            }
            }
            out[f * (size_t)keep + (size_t)c] = v;
        }
    }
}

/* float frames (ch interleaved, ch <= 8) at rate -> s16 stereo 48 kHz -> callback */
static void emit(rc_audio *a, const float *in, size_t frames, int ch, int rate) {
    const float *src = in;
    size_t n = frames;
    if (rate != OUT_RATE) {
        size_t cap = frames * OUT_RATE / (size_t)rate + 8;
        if (!grow((void **)&a->rs, &a->rs_cap, cap * (size_t)ch, sizeof(float))) return;
        n = rc_resampler_run(&a->resampler, in, frames, a->rs, cap);
        src = a->rs;
    }
    if (n == 0) return;
    if (!grow((void **)&a->wire, &a->wire_cap, n * 2, sizeof(int16_t))) return;
    rc_pcm_to_wire(src, n, ch, (unsigned char *)a->wire); /* little-endian: same layout as int16_t */
    if (a->fn) a->fn(a->user, a->wire, n);
}

/* ---- one session -------------------------------------------------------- */

static int run_session(rc_audio *a, IMMDeviceEnumerator *en, HANDLE audio_ev) {
    IMMDevice *dev = NULL;
    IAudioClient *ac = NULL;
    IAudioCaptureClient *cc = NULL;
    WAVEFORMATEX *wf = NULL;
    int result = SESSION_RETRY, started = 0, use_event = 1, kind, channels, rate, keep;
    char msg[160];
    HRESULT hr;

    InterlockedExchange(&a->default_changed, 0);
    if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev)) || !dev) {
        set_error(a, "No sound output is available.");
        return SESSION_RETRY;
    }
    hr = IMMDevice_Activate(dev, &k_iid_audio_client, CLSCTX_ALL, NULL, (void **)&ac);
    if (FAILED(hr) || !ac) goto failed;
    hr = IAudioClient_GetMixFormat(ac, &wf);
    if (FAILED(hr) || !wf) goto failed;
    kind = sample_kind(wf);
    channels = wf->nChannels;
    rate = (int)wf->nSamplesPerSec;
    if (kind < 0 || channels < 1 || rate < 8000 || wf->nBlockAlign < 1) {
        set_error(a, "The sound output uses a format that cannot be read.");
        goto done;
    }
    keep = channels > RC_RS_MAX_CH ? RC_RS_MAX_CH : channels;
    hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                 BUFFER_HNS, 0, wf, NULL);
    if (FAILED(hr)) {
        /* some systems refuse event-driven loopback: poll (a fresh client is needed) */
        IAudioClient_Release(ac);
        ac = NULL;
        use_event = 0;
        hr = IMMDevice_Activate(dev, &k_iid_audio_client, CLSCTX_ALL, NULL, (void **)&ac);
        if (FAILED(hr) || !ac) goto failed;
        hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, BUFFER_HNS * 5, 0, wf, NULL);
        if (FAILED(hr)) goto failed;
    }
    if (use_event && FAILED(IAudioClient_SetEventHandle(ac, audio_ev))) use_event = 0;
    hr = IAudioClient_GetService(ac, &k_iid_capture_client, (void **)&cc);
    if (FAILED(hr) || !cc) goto failed;
    hr = IAudioClient_Start(ac);
    if (FAILED(hr)) goto failed;
    started = 1;
    rc_resampler_init(&a->resampler, rate, OUT_RATE, keep);
    EnterCriticalSection(&a->lock);
    a->rate = rate;
    a->channels = channels;
    a->err[0] = 0;
    LeaveCriticalSection(&a->lock);

    for (;;) {
        HANDLE hs[3] = {a->stop_ev, a->wake_ev, audio_ev};
        DWORD r = WaitForMultipleObjects(use_event ? 3 : 2, hs, FALSE, POLL_MS);
        UINT32 packet = 0;
        if (r == WAIT_OBJECT_0) {
            result = SESSION_STOP;
            break;
        }
        if (r == WAIT_OBJECT_0 + 1 && InterlockedExchange(&a->default_changed, 0)) {
            result = SESSION_RESTART;
            break;
        }
        hr = IAudioCaptureClient_GetNextPacketSize(cc, &packet);
        while (SUCCEEDED(hr) && packet > 0) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = IAudioCaptureClient_GetBuffer(cc, &data, &frames, &flags, NULL, NULL);
            if (FAILED(hr) || hr == AUDCLNT_S_BUFFER_EMPTY) break;
            if (frames > 0 && grow((void **)&a->buf, &a->buf_cap, (size_t)frames * (size_t)keep, sizeof(float))) {
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data)
                    memset(a->buf, 0, (size_t)frames * (size_t)keep * sizeof(float));
                else
                    convert(data, frames, channels, kind, a->buf);
                emit(a, a->buf, frames, keep, rate);
            }
            hr = IAudioCaptureClient_ReleaseBuffer(cc, frames);
            if (FAILED(hr)) break;
            hr = IAudioCaptureClient_GetNextPacketSize(cc, &packet);
        }
        if (FAILED(hr)) {
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                result = SESSION_RETRY_SOON; /* the default output changes right after */
            } else {
                snprintf(msg, sizeof msg, "Sound capture stopped (error 0x%08lX). Trying again.", (unsigned long)hr);
                set_error(a, msg);
                result = SESSION_RETRY;
            }
            break;
        }
    }
    goto done;
failed:
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
        result = SESSION_RETRY_SOON;
    } else {
        snprintf(msg, sizeof msg, "Could not capture the sound (error 0x%08lX). Trying again.", (unsigned long)hr);
        set_error(a, msg);
        result = SESSION_RETRY;
    }
done:
    if (started) IAudioClient_Stop(ac);
    if (cc) IAudioCaptureClient_Release(cc);
    if (ac) IAudioClient_Release(ac);
    if (wf) CoTaskMemFree(wf);
    IMMDevice_Release(dev);
    return result;
}

static int wait_retry(rc_audio *a, int ms) {
    HANDLE hs[2] = {a->stop_ev, a->wake_ev};
    return WaitForMultipleObjects(2, hs, FALSE, (DWORD)ms) == WAIT_OBJECT_0;
}

static DWORD WINAPI audio_thread(void *arg) {
    rc_audio *a = arg;
    HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD task_index = 0;
    HANDLE task = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);
    HANDLE audio_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    IMMDeviceEnumerator *en = NULL;
    if (FAILED(CoCreateInstance(&k_clsid_enumerator, NULL, CLSCTX_ALL, &k_iid_enumerator, (void **)&en)) || !en) {
        set_error(a, "Windows audio is not available.");
        WaitForSingleObject(a->stop_ev, INFINITE);
    } else {
        int registered = SUCCEEDED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(en, &a->nc));
        int soon_tries = 0;
        for (;;) {
            int r = run_session(a, en, audio_ev);
            if (r == SESSION_STOP) break;
            if (r == SESSION_RESTART) {
                soon_tries = 0;
                continue;
            }
            if (r == SESSION_RETRY_SOON && soon_tries++ < 10) {
                if (wait_retry(a, RETRY_SOON_MS)) break;
                continue;
            }
            if (r == SESSION_RETRY_SOON) set_error(a, "The sound output was disconnected. Waiting for one.");
            soon_tries = 0;
            if (wait_retry(a, RETRY_MS)) break;
        }
        if (registered) IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(en, &a->nc);
        IMMDeviceEnumerator_Release(en);
    }
    if (audio_ev) CloseHandle(audio_ev);
    if (task) AvRevertMmThreadCharacteristics(task);
    if (SUCCEEDED(init)) CoUninitialize();
    return 0;
}

rc_audio *rc_audio_start(rc_audio_fn fn, void *user) {
    rc_audio *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->nc.lpVtbl = &nc_vtbl;
    a->fn = fn;
    a->user = user;
    InitializeCriticalSection(&a->lock);
    a->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    a->wake_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (a->stop_ev && a->wake_ev) a->thread = CreateThread(NULL, 0, audio_thread, a, 0, NULL);
    if (!a->thread) {
        rc_audio_stop(a);
        return NULL;
    }
    return a;
}

void rc_audio_stop(rc_audio *a) {
    if (!a) return;
    if (a->thread) {
        SetEvent(a->stop_ev);
        WaitForSingleObject(a->thread, INFINITE);
        CloseHandle(a->thread);
    }
    if (a->stop_ev) CloseHandle(a->stop_ev);
    if (a->wake_ev) CloseHandle(a->wake_ev);
    DeleteCriticalSection(&a->lock);
    free(a->buf);
    free(a->rs);
    free(a->wire);
    free(a);
}

void rc_audio_status(rc_audio *a, char *err, size_t errlen, int *rate, int *channels) {
    EnterCriticalSection(&a->lock);
    if (err && errlen) snprintf(err, errlen, "%s", a->err);
    if (rate) *rate = a->rate;
    if (channels) *channels = a->channels;
    LeaveCriticalSection(&a->lock);
}
