/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The media pipeline (platform/win32/pipeline.h). One worker thread owns
 * capture, scaling and encoding and starts or stops the sound thread; the
 * server's callbacks (network thread) only record wishes and wake it, and
 * inject input directly.
 *
 * Scheduling (adapted from the author's DONC token bucket): tokens grow at
 * the frame rate. A new desktop image is encoded as soon as it arrives if
 * at least 0.75 of a token is there and a page has room for a frame. After
 * the last change the same image is encoded again at the frame interval
 * for REPEAT_MS (the encoder refines a still picture and the player shows
 * the final frame). With CONSTANT_CADENCE (the default) repeats never
 * stop, so the stream keeps the frame rate on a still screen.
 */
#include "platform/win32/pipeline.h"

#define COBJMACROS
#include <windows.h>
#include <avrt.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine/os.h"
#include "platform/win32/audio_wasapi.h"
#include "platform/win32/capture.h"
#include "platform/win32/inject.h"
#include "platform/win32/venc_mf.h"

#ifdef _MSC_VER
#pragma comment(lib, "winmm")
#pragma comment(lib, "avrt")
#endif

#define REPEAT_MS 300
/* Keep sending at the full frame rate even on a still screen. Safari's
 * Media Source player stops when its buffer runs dry and waits for a
 * larger buffer before it plays again, which shows as freezes; a steady
 * stream of (tiny) repeat frames keeps it playing at the live edge. */
#define CONSTANT_CADENCE 1
/* A keyframe at least this often: the page can then jump to the live edge
 * and drop what it has played (Safari evicts nothing otherwise). */
#define KEY_INTERVAL_MS 2000
#define IDLE_REPEAT_MS 1000
#define VIEW_DEBOUNCE_MS 500
#define CURSOR_MIN_US 4167 /* at most 240 pointer messages a second */
#define IDLE_WAIT_MS 20
#define RETRY_MS 500
#define RESET_TRY_MS 100

typedef struct target {
    WCHAR device[32];
    int mon_id;
    int mon_w, mon_h;
    int quality;
    int w, h, fps, kbps;
} target;

struct rc_pipeline {
    SRWLOCK srv_lock; /* shared while calling the server, exclusive in attach */
    rc_server *srv;

    CRITICAL_SECTION lock; /* everything below */
    rc_stream_req req;
    int have_req;
    int clients;
    rc_capture_monitor mons[RC_CAPTURE_MAX_MONITORS];
    int nmon, primary;
    int current_sent;      /* the "current" id last given to the server, -1 none */
    rc_pipeline_status st;

    HANDLE thread;
    HANDLE wake;
    volatile LONG quit;
    volatile LONG want_idr;
    rc_inject *inj;
};

/* ---- server calls (never with p->lock held) ----------------------------- */

static int srv_want_frame(rc_pipeline *p) {
    int r = 0;
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv) r = rc_server_want_frame(p->srv);
    ReleaseSRWLockShared(&p->srv_lock);
    return r;
}

static int srv_attached(rc_pipeline *p) {
    int r;
    AcquireSRWLockShared(&p->srv_lock);
    r = p->srv != NULL;
    ReleaseSRWLockShared(&p->srv_lock);
    return r;
}

static void srv_begin(rc_pipeline *p, const target *t, const char *enc) {
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv) rc_server_video_begin(p->srv, t->w, t->h, t->fps, t->mon_w, t->mon_h, t->kbps, enc);
    ReleaseSRWLockShared(&p->srv_lock);
}

static void srv_cursor_pos(rc_pipeline *p, int vis, int x, int y) {
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv) rc_server_cursor_pos(p->srv, vis, x, y);
    ReleaseSRWLockShared(&p->srv_lock);
}

static void srv_cursor_shape(rc_pipeline *p, const uint8_t *rgba, int w, int h, int hx, int hy) {
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv) rc_server_cursor_shape(p->srv, rgba, w, h, hx, hy);
    ReleaseSRWLockShared(&p->srv_lock);
}

static void srv_monitors(rc_pipeline *p, const rc_monitor *list, int n, int current) {
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv) rc_server_set_monitors(p->srv, list, n, current);
    ReleaseSRWLockShared(&p->srv_lock);
}

static void on_audio(void *user, const int16_t *frames, size_t count) {
    rc_pipeline *p = user;
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv) rc_server_audio(p->srv, frames, count);
    ReleaseSRWLockShared(&p->srv_lock);
}

/* ---- monitors ----------------------------------------------------------- */

static int same_list(const rc_capture_monitor *a, int na, const rc_capture_monitor *b, int nb) {
    if (na != nb) return 0;
    for (int i = 0; i < na; i++)
        if (wcscmp(a[i].device, b[i].device) || a[i].w != b[i].w || a[i].h != b[i].h || a[i].primary != b[i].primary ||
            a[i].x != b[i].x || a[i].y != b[i].y)
            return 0;
    return 1;
}

/* Lists the monitors again; tells the server when the list or the current
 * monitor changed (current < 0: keep the last one sent). */
static void refresh_monitors(rc_pipeline *p, int current, int force) {
    rc_capture_monitor list[RC_CAPTURE_MAX_MONITORS];
    rc_monitor out[RC_CAPTURE_MAX_MONITORS];
    int primary = 0, n = rc_capture_list(list, RC_CAPTURE_MAX_MONITORS, &primary), changed, cur;
    EnterCriticalSection(&p->lock);
    changed = !same_list(list, n, p->mons, p->nmon);
    memcpy(p->mons, list, sizeof list[0] * (size_t)n);
    p->nmon = n;
    p->primary = primary;
    cur = current >= 0 ? current : p->current_sent;
    if (cur < 0 || cur >= n) cur = primary;
    if (cur != p->current_sent) changed = 1;
    p->current_sent = cur;
    LeaveCriticalSection(&p->lock);
    if (!changed && !force) return;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].id = list[i].id;
        snprintf(out[i].name, sizeof out[i].name, "%s", list[i].name);
        out[i].w = list[i].w;
        out[i].h = list[i].h;
        out[i].primary = list[i].primary;
    }
    srv_monitors(p, out, n, cur);
}

/* ---- stream size (docs/PROTOCOL.md "Stream size") ------------------------ */

static void compute_size(int quality, int view_w, int view_h, int mw, int mh, int *w, int *h, int *fps, int *kbps) {
    int longest = mw > mh ? mw : mh, L;
    double bpp;
    switch (quality) {
    case RC_QUALITY_HIGH:
        L = longest < 2560 ? longest : 2560;
        *fps = 60;
        bpp = 0.12;
        break;
    case RC_QUALITY_MEDIUM:
        L = 1600;
        *fps = 60;
        bpp = 0.08;
        break;
    case RC_QUALITY_LOW:
        L = 1280;
        *fps = 30;
        bpp = 0.10;
        break;
    default:
        /* Fixed 1080p at 30 fps, whatever the page's size (owner's choice:
         * steady flow over sharpness on large views). */
        (void)view_w;
        (void)view_h;
        L = 1920;
        *fps = 30;
        bpp = 0.11; /* about 6.8 Mbit/s at 1080p30; VBR peaks go higher */
        break;
    }
    if (L > longest) L = longest;
    if (mw >= mh) {
        *w = L;
        *h = (int)((int64_t)mh * L / mw);
    } else {
        *h = L;
        *w = (int)((int64_t)mw * L / mh);
    }
    *w &= ~1;
    *h &= ~1;
    if (*w < 64) *w = 64;
    if (*h < 64) *h = 64;
    *kbps = (int)((double)*w * (double)*h * (double)*fps * bpp / 1000.0);
}

/* The wished target from the request; 0 if there is no monitor. */
static int wished_target(rc_pipeline *p, const rc_stream_req *req, target *t) {
    const rc_capture_monitor *m;
    int id;
    EnterCriticalSection(&p->lock);
    if (p->nmon == 0) {
        LeaveCriticalSection(&p->lock);
        return 0;
    }
    id = req->monitor >= 0 && req->monitor < p->nmon ? req->monitor : p->primary;
    m = &p->mons[id];
    memset(t, 0, sizeof *t);
    wcsncpy_s(t->device, 32, m->device, _TRUNCATE);
    t->mon_id = id;
    t->mon_w = m->w;
    t->mon_h = m->h;
    t->quality = req->quality;
    LeaveCriticalSection(&p->lock);
    compute_size(req->quality, req->view_w, req->view_h, t->mon_w, t->mon_h, &t->w, &t->h, &t->fps, &t->kbps);
    return 1;
}

static int same_size(const target *a, const target *b) {
    return a->w == b->w && a->h == b->h && a->fps == b->fps && a->kbps == b->kbps;
}

/* ---- the worker --------------------------------------------------------- */

typedef struct session {
    rc_pipeline *p;
    rc_capture *cap;
    WCHAR cap_device[32];  /* the monitor being captured */
    rc_venc *enc;
    rc_audio *aud;
    target cur;            /* what the encoder runs with */
    target pending;        /* a view-driven change waiting for the debounce */
    uint64_t pending_since;
    int has_pending;
    int timer_period;      /* timeBeginPeriod active */
    /* scheduling */
    double tokens;
    uint64_t tok_prev_us;
    int dirty;
    uint64_t change_ms;    /* last desktop change */
    uint64_t present_ms;   /* capture time of the newest image */
    uint64_t encode_ms;    /* last encode */
    int idr_pending;
    uint64_t idr_ms;   /* when the last keyframe was encoded */
    uint64_t frame_capture_ms;
    /* pointer */
    int ptr_pending;
    uint64_t ptr_sent_us;
    unsigned shape_sent;
    uint32_t shape_hash;   /* the same image again is not sent twice */
    /* lost duplication */
    int lost;
    uint64_t reset_try_ms;
    int got_image;         /* the capture texture holds the desktop */
    uint64_t open_ms;
    /* errors and statistics */
    uint64_t retry_ms;
    int hw_failures;
    uint64_t hw_fail_ms;
    int allow_hw;
    double enc_sum;
    int enc_count;
    uint64_t stat_ms;
} session;

static uint64_t now_us(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart) * 1000000u + (uint64_t)((c.QuadPart % f.QuadPart) * 1000000 / f.QuadPart);
}

static void set_error(rc_pipeline *p, const char *msg) {
    EnterCriticalSection(&p->lock);
    snprintf(p->st.error, sizeof p->st.error, "%s", msg ? msg : "");
    LeaveCriticalSection(&p->lock);
}

static void close_encoder(session *s) {
    if (s->enc) rc_venc_close(s->enc);
    s->enc = NULL;
    s->has_pending = 0;
}

static void close_capture(session *s) {
    close_encoder(s);
    if (s->cap) rc_capture_close(s->cap);
    s->cap = NULL;
    s->lost = 0;
}

static void close_all(session *s) {
    rc_pipeline *p = s->p;
    close_capture(s);
    if (s->aud) rc_audio_stop(s->aud);
    s->aud = NULL;
    if (s->timer_period) timeEndPeriod(1);
    s->timer_period = 0;
    EnterCriticalSection(&p->lock);
    p->st.running = 0;
    p->st.enc_ms = 0;
    LeaveCriticalSection(&p->lock);
}

/* Runs inside rc_venc_encode, which encode_now calls with srv_lock held
 * shared (SRW locks must not be taken twice). */
static void on_frame(void *user, const uint8_t *au, size_t n, int key) {
    session *s = user;
    rc_pipeline *p = s->p;
    if (p->srv) rc_server_video_frame(p->srv, au, n, key, s->frame_capture_ms);
}

static int open_capture(session *s, const target *t) {
    rc_pipeline *p = s->p;
    rc_capture_monitor mon;
    char err[160];
    int found = 0, x, y, w, h;
    EnterCriticalSection(&p->lock);
    for (int i = 0; i < p->nmon; i++)
        if (!wcscmp(p->mons[i].device, t->device)) {
            mon = p->mons[i];
            found = 1;
        }
    LeaveCriticalSection(&p->lock);
    if (!found) return 0;
    s->cap = rc_capture_open(&mon, err, sizeof err);
    if (!s->cap) {
        set_error(p, err);
        return 0;
    }
    wcsncpy_s(s->cap_device, 32, t->device, _TRUNCATE);
    rc_capture_rect(s->cap, &x, &y, &w, &h);
    rc_inject_set_area(p->inj, x, y, w, h);
    /* the first desktop image comes with the first AcquireNextFrame; until
     * then the texture is black and nothing is encoded */
    s->got_image = 0;
    s->open_ms = rc_now_ms();
    s->dirty = 0;
    s->change_ms = s->open_ms;
    s->present_ms = 0;
    s->shape_sent = 0;
    s->ptr_pending = 1;
    s->lost = 0;
    return 1;
}

static int open_encoder(session *s, const target *t) {
    rc_pipeline *p = s->p;
    rc_venc_cfg cfg;
    char err[200];
    int tw, th;
    const target real = *t;
    memset(&cfg, 0, sizeof cfg);
    cfg.dev = rc_capture_device(s->cap);
    cfg.src = rc_capture_texture(s->cap, &tw, &th);
    cfg.src_w = tw;
    cfg.src_h = th;
    cfg.rotation = rc_capture_rotation(s->cap);
    cfg.w = real.w;
    cfg.h = real.h;
    cfg.fps = real.fps;
    cfg.kbps = real.kbps;
    cfg.allow_hw = s->allow_hw;
    s->enc = rc_venc_open(&cfg, err, sizeof err);
    if (!s->enc) {
        set_error(p, err);
        return 0;
    }
    s->cur = real; /* compared against later wishes */
    s->has_pending = 0;
    s->tokens = 1.0;
    s->tok_prev_us = now_us();
    s->idr_pending = 1;
    s->dirty = 1;
    s->change_ms = rc_now_ms();
    s->enc_sum = 0;
    s->enc_count = 0;
    srv_begin(p, &real, rc_venc_name(s->enc));
    EnterCriticalSection(&p->lock);
    p->st.running = 1;
    p->st.width = real.w;
    p->st.height = real.h;
    p->st.fps = real.fps;
    p->st.kbps = real.kbps;
    snprintf(p->st.encoder, sizeof p->st.encoder, "%s", rc_venc_name(s->enc));
    p->st.error[0] = 0;
    LeaveCriticalSection(&p->lock);
    return 1;
}

static void push_pointer(session *s, int force) {
    uint64_t t = now_us();
    int vis, x, y;
    const uint8_t *rgba;
    int w, h, hx, hy;
    unsigned serial = rc_capture_shape(s->cap, &rgba, &w, &h, &hx, &hy);
    if (serial && serial != s->shape_sent) {
        uint32_t hash = 2166136261u; /* FNV-1a over the size, hot spot and pixels */
        int head[4];
        head[0] = w;
        head[1] = h;
        head[2] = hx;
        head[3] = hy;
        for (size_t i = 0; i < sizeof head; i++) hash = (hash ^ ((const uint8_t *)head)[i]) * 16777619u;
        for (size_t i = 0; rgba && i < (size_t)w * (size_t)h * 4; i++) hash = (hash ^ rgba[i]) * 16777619u;
        if (hash != s->shape_hash || !s->shape_sent) srv_cursor_shape(s->p, rgba, w, h, hx, hy);
        s->shape_sent = serial;
        s->shape_hash = hash;
    }
    if (!s->ptr_pending) return;
    if (!force && t - s->ptr_sent_us < CURSOR_MIN_US) return;
    rc_capture_pointer(s->cap, &vis, &x, &y);
    srv_cursor_pos(s->p, vis, x, y);
    s->ptr_sent_us = t;
    s->ptr_pending = 0;
}

static void encode_now(session *s, int repeat) {
    rc_pipeline *p = s->p;
    uint64_t t0 = now_us(), t1;
    uint64_t ms = rc_now_ms();
    int idr = s->idr_pending || ms - s->idr_ms >= KEY_INTERVAL_MS;
    if (idr) s->idr_ms = ms;
    s->frame_capture_ms = (!repeat && s->present_ms) ? s->present_ms : ms;
    if (s->frame_capture_ms > ms) s->frame_capture_ms = ms;
    AcquireSRWLockShared(&p->srv_lock);
    if (p->srv && rc_venc_encode(s->enc, idr, on_frame, s) < 0) {
        ReleaseSRWLockShared(&p->srv_lock);
        /* reopen; after repeated hardware failures use the software encoder */
        if (rc_venc_is_hw(s->enc)) {
            if (ms - s->hw_fail_ms > 10000) s->hw_failures = 0;
            s->hw_fail_ms = ms;
            if (++s->hw_failures >= 3) s->allow_hw = 0;
        }
        close_encoder(s);
        return;
    }
    ReleaseSRWLockShared(&p->srv_lock);
    t1 = now_us();
    s->idr_pending = 0;
    s->dirty = 0;
    s->encode_ms = ms;
    s->present_ms = 0;
    s->tokens -= 1.0;
    if (s->tokens < -0.5) s->tokens = -0.5;
    s->enc_sum += (double)(t1 - t0) / 1000.0;
    s->enc_count++;
}

/* One round of waiting and encoding. */
static void stream_step(session *s) {
    rc_pipeline *p = s->p;
    uint64_t t_us = now_us(), ms;
    double fps = (double)s->cur.fps;
    int repeat_window, idle_due, wait_ms = IDLE_WAIT_MS, r;
    uint64_t present = 0;

    s->tokens += (double)(t_us - s->tok_prev_us) * fps / 1e6;
    if (s->tokens > 1.5) s->tokens = 1.5;
    s->tok_prev_us = t_us;
    if (InterlockedExchange(&p->want_idr, 0)) s->idr_pending = 1;
    ms = rc_now_ms();
    repeat_window = CONSTANT_CADENCE || ms - s->change_ms < REPEAT_MS;
    idle_due = ms - s->encode_ms >= IDLE_REPEAT_MS;
    if (!s->got_image && ms - s->open_ms >= 250) s->got_image = 1; /* give up waiting: send what there is */

    /* encode now? */
    if (s->got_image && ((s->dirty && s->tokens >= 0.75) || ((repeat_window || idle_due || s->idr_pending) && s->tokens >= 1.0))) {
        if (srv_want_frame(p)) {
            encode_now(s, !s->dirty);
            if (!s->enc) return;
            ms = rc_now_ms();
            repeat_window = CONSTANT_CADENCE || ms - s->change_ms < REPEAT_MS;
        } else {
            wait_ms = 4; /* no page has room: look again soon */
        }
    }
    if (!s->got_image) wait_ms = 10;
    /* how long to wait for the next desktop update */
    if (wait_ms > 4) {
        if (s->dirty || repeat_window || s->idr_pending) {
            double need = (s->dirty ? 0.75 : 1.0) - s->tokens;
            wait_ms = need <= 0 ? 1 : (int)(need * 1000.0 / fps) + 1;
        } else {
            uint64_t left = s->encode_ms + IDLE_REPEAT_MS > ms ? s->encode_ms + IDLE_REPEAT_MS - ms : 0;
            if ((uint64_t)wait_ms > left) wait_ms = (int)left;
        }
    }
    if (s->ptr_pending) {
        uint64_t since = now_us() - s->ptr_sent_us;
        int left = since >= CURSOR_MIN_US ? 0 : (int)((CURSOR_MIN_US - since) / 1000) + 1;
        if (left < wait_ms) wait_ms = left;
    }
    if (wait_ms < 0) wait_ms = 0;

    r = rc_capture_next(s->cap, wait_ms, &present);
    ms = rc_now_ms();
    if (r == RC_CAP_LOST) {
        if (!s->lost) {
            s->lost = 1;
            s->reset_try_ms = 0;
        }
        if (ms - s->reset_try_ms >= RESET_TRY_MS) {
            int rr = rc_capture_reset(s->cap);
            s->reset_try_ms = ms;
            if (rr == 1) {
                s->lost = 0;
                s->dirty = 1;
                s->change_ms = ms;
                set_error(p, "");
            } else if (rr < 0) {
                close_capture(s); /* the size or the device changed: open again */
                refresh_monitors(p, -1, 0);
            } else {
                set_error(p, "The screen cannot be captured right now (a secure screen such as UAC or the lock screen is shown).");
            }
        }
        return;
    }
    if (r == RC_CAP_FAILED) {
        close_capture(s);
        refresh_monitors(p, -1, 0);
        return;
    }
    if (r > 0) {
        if (r & RC_CAP_DESKTOP) {
            s->got_image = 1;
            s->dirty = 1;
            s->change_ms = ms;
            if (present) s->present_ms = present;
        }
        if (r & (RC_CAP_POINTER | RC_CAP_SHAPE)) s->ptr_pending = 1;
    }
    push_pointer(s, 0);

    if (ms - s->stat_ms >= 1000) {
        EnterCriticalSection(&p->lock);
        p->st.enc_ms = s->enc_count ? s->enc_sum / s->enc_count : 0.0;
        LeaveCriticalSection(&p->lock);
        s->enc_sum = 0;
        s->enc_count = 0;
        s->stat_ms = ms;
    }
}

static void worker_loop(rc_pipeline *p) {
    session s;
    memset(&s, 0, sizeof s);
    s.p = p;
    s.allow_hw = 1;
    while (!p->quit) {
        rc_stream_req req;
        int clients, have_req, active;
        target want;
        uint64_t ms = rc_now_ms();
        EnterCriticalSection(&p->lock);
        req = p->req;
        clients = p->clients;
        have_req = p->have_req;
        LeaveCriticalSection(&p->lock);
        active = clients > 0 && have_req && srv_attached(p);
        if (!active) {
            if (s.cap || s.aud || s.timer_period) close_all(&s);
            WaitForSingleObject(p->wake, 1000);
            continue;
        }
        if (!s.timer_period) s.timer_period = timeBeginPeriod(1) == TIMERR_NOERROR;
        /* sound only while some page wants it */
        if (req.audio && !s.aud) s.aud = rc_audio_start(on_audio, p);
        if (!req.audio && s.aud) {
            rc_audio_stop(s.aud);
            s.aud = NULL;
        }
        if (!wished_target(p, &req, &want)) {
            refresh_monitors(p, -1, 0);
            set_error(p, "No display was found.");
            WaitForSingleObject(p->wake, RETRY_MS);
            continue;
        }
        /* monitor switch: open the capture again */
        if (s.cap && wcscmp(s.cap_device, want.device)) close_capture(&s);
        if (!s.cap) {
            if (ms < s.retry_ms) {
                WaitForSingleObject(p->wake, (DWORD)(s.retry_ms - ms));
                continue;
            }
            if (!open_capture(&s, &want)) {
                s.retry_ms = rc_now_ms() + RETRY_MS;
                refresh_monitors(p, -1, 0);
                continue;
            }
            refresh_monitors(p, want.mon_id, 0);
        }
        {
            /* the capture's real size wins over the listed one */
            int x, y, w, h;
            rc_capture_rect(s.cap, &x, &y, &w, &h);
            if (w != want.mon_w || h != want.mon_h) {
                want.mon_w = w;
                want.mon_h = h;
                compute_size(want.quality, req.view_w, req.view_h, w, h, &want.w, &want.h, &want.fps, &want.kbps);
            }
        }
        /* size changes: quality now, view changes after a quiet moment */
        if (s.enc && !same_size(&want, &s.cur)) {
            int view_only = want.quality == s.cur.quality && !wcscmp(want.device, s.cur.device);
            if (!view_only) {
                close_encoder(&s);
            } else {
                if (!s.has_pending || !same_size(&want, &s.pending)) {
                    s.pending = want;
                    s.pending_since = ms;
                    s.has_pending = 1;
                } else if (ms - s.pending_since >= VIEW_DEBOUNCE_MS) {
                    close_encoder(&s);
                }
            }
        } else {
            s.has_pending = 0;
        }
        if (!s.enc) {
            if (ms < s.retry_ms) {
                WaitForSingleObject(p->wake, (DWORD)(s.retry_ms - ms));
                continue;
            }
            if (!open_encoder(&s, &want)) {
                s.retry_ms = rc_now_ms() + RETRY_MS;
                continue;
            }
        }
        stream_step(&s);
    }
    close_all(&s);
}

static DWORD WINAPI worker(void *arg) {
    rc_pipeline *p = arg;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD task_index = 0;
    HANDLE task = AvSetMmThreadCharacteristicsW(L"Capture", &task_index);
    if (!task) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    worker_loop(p);
    if (task) AvRevertMmThreadCharacteristics(task);
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

/* ---- host callbacks (network thread) ------------------------------------ */

static void host_input(void *user, const uint8_t *msg, size_t n) {
    rc_pipeline *p = user;
    rc_inject_message(p->inj, msg, n);
}

static void host_stream_request(void *user, const rc_stream_req *req) {
    rc_pipeline *p = user;
    EnterCriticalSection(&p->lock);
    p->req = *req;
    p->have_req = 1;
    LeaveCriticalSection(&p->lock);
    SetEvent(p->wake);
}

static void host_keyframe(void *user) {
    rc_pipeline *p = user;
    InterlockedExchange(&p->want_idr, 1);
}

static void host_clients(void *user, int count) {
    rc_pipeline *p = user;
    int start;
    EnterCriticalSection(&p->lock);
    p->clients = count;
    start = count > 0 && !p->thread;
    if (start) p->thread = CreateThread(NULL, 0, worker, p, 0, NULL);
    LeaveCriticalSection(&p->lock);
    if (count == 0) rc_inject_release_all(p->inj);
    SetEvent(p->wake);
}

/* ---- interface ---------------------------------------------------------- */

rc_pipeline *rc_pipeline_new(void) {
    rc_pipeline *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    InitializeSRWLock(&p->srv_lock);
    InitializeCriticalSection(&p->lock);
    p->current_sent = -1;
    p->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    p->inj = rc_inject_new();
    if (!p->wake || !p->inj) {
        rc_pipeline_free(p);
        return NULL;
    }
    snprintf(p->st.encoder, sizeof p->st.encoder, "none");
    return p;
}

rc_server_host rc_pipeline_host(rc_pipeline *p) {
    rc_server_host h;
    memset(&h, 0, sizeof h);
    h.user = p;
    h.input = host_input;
    h.stream_request = host_stream_request;
    h.keyframe = host_keyframe;
    h.clients = host_clients;
    return h;
}

void rc_pipeline_attach(rc_pipeline *p, rc_server *s) {
    AcquireSRWLockExclusive(&p->srv_lock);
    p->srv = s;
    ReleaseSRWLockExclusive(&p->srv_lock);
    if (s) refresh_monitors(p, -1, 1);
    SetEvent(p->wake);
}

void rc_pipeline_free(rc_pipeline *p) {
    if (!p) return;
    InterlockedExchange(&p->quit, 1);
    if (p->wake) SetEvent(p->wake);
    if (p->thread) {
        WaitForSingleObject(p->thread, INFINITE);
        CloseHandle(p->thread);
    }
    if (p->inj) rc_inject_free(p->inj);
    if (p->wake) CloseHandle(p->wake);
    DeleteCriticalSection(&p->lock);
    free(p);
}

void rc_pipeline_status_get(rc_pipeline *p, rc_pipeline_status *out) {
    EnterCriticalSection(&p->lock);
    *out = p->st;
    LeaveCriticalSection(&p->lock);
}
