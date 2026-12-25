/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Screen capture with DXGI Desktop Duplication, one monitor at a time. The
 * frame stays on the GPU: every desktop update is copied into one D3D11
 * texture that the encoder reads. The mouse pointer is NOT drawn into the
 * frame; its position and its shape (converted to straight-alpha RGBA) are
 * kept apart so the page can draw it on top of the video.
 *
 * All coordinates are physical pixels (the process is per-monitor DPI
 * aware).
 */
#ifndef RC_CAPTURE_H
#define RC_CAPTURE_H

#define COBJMACROS
#include <windows.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4201) /* nameless struct/union in the SDK headers */
#endif
#include <d3d11.h>
#include <dxgi1_2.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <stdint.h>
#include <stddef.h>

#define RC_CAPTURE_MAX_MONITORS 16

typedef struct rc_capture_monitor {
    int id;           /* index in the list */
    char name[64];    /* "Display 1 (2560 x 1440)" */
    int x, y, w, h;   /* desktop rectangle, physical pixels, as the user sees it */
    int primary;
    int number;       /* N of \\.\DISPLAYN, 0 if unknown */
    LUID adapter;     /* the GPU that drives it */
    WCHAR device[32]; /* \\.\DISPLAYN */
} rc_capture_monitor;

/* Lists the monitors attached to the desktop over every adapter, sorted by
 * display number (stable while the configuration does not change).
 * Returns the count; *primary gets the id of the primary monitor. */
int rc_capture_list(rc_capture_monitor *out, int max, int *primary);

typedef struct rc_capture rc_capture;

/* Opens duplication of the monitor with this device name (from the list).
 * On failure returns NULL and writes a message for the user. */
rc_capture *rc_capture_open(const rc_capture_monitor *mon, char *err, size_t errlen);
void rc_capture_close(rc_capture *c);

/* The D3D11 device the frame lives on (multithread protected). */
ID3D11Device *rc_capture_device(rc_capture *c);
LUID rc_capture_adapter(rc_capture *c);

/* The texture with the newest desktop image, BGRA, tex_w x tex_h, in the
 * display's native (unrotated) orientation. Valid until close. */
ID3D11Texture2D *rc_capture_texture(rc_capture *c, int *tex_w, int *tex_h);

/* The desktop rectangle as the user sees it (rotation applied). */
void rc_capture_rect(rc_capture *c, int *x, int *y, int *w, int *h);

/* DXGI_MODE_ROTATION_* of the output (1 identity, 2 = 90, 3 = 180, 4 = 270). */
int rc_capture_rotation(rc_capture *c);

enum {
    RC_CAP_TIMEOUT = 0,  /* nothing new */
    RC_CAP_DESKTOP = 1,  /* the picture changed (bit) */
    RC_CAP_POINTER = 2,  /* pointer position or visibility changed (bit) */
    RC_CAP_SHAPE = 4,    /* pointer shape changed (bit) */
    RC_CAP_LOST = -1,    /* duplication lost (mode change, secure desktop...): call rc_capture_reset */
    RC_CAP_FAILED = -2   /* device problem: close and open again */
};

/* Waits up to timeout_ms for the next update. Returns RC_CAP_* bits or a
 * negative code. *present_ms gets the time of the last present on the
 * desktop update (rc_now_ms clock), or 0. */
int rc_capture_next(rc_capture *c, int timeout_ms, uint64_t *present_ms);

/* After RC_CAP_LOST: tries to duplicate the output again on the same
 * device. Returns 1 when it works and the size and rotation are unchanged,
 * 0 when it is not possible right now (try again later), -1 when the
 * capture must be closed and opened again (size, rotation or device changed). */
int rc_capture_reset(rc_capture *c);

/* Pointer: visible on this monitor, hot spot position normalized to 0..65535
 * over the desktop rectangle. */
void rc_capture_pointer(rc_capture *c, int *visible, int *nx, int *ny);

/* Pointer shape as straight-alpha RGBA. Returns a serial that changes with
 * every new shape (0: none yet). The buffer stays valid until the next
 * rc_capture_next. */
unsigned rc_capture_shape(rc_capture *c, const uint8_t **rgba, int *w, int *h, int *hot_x,
                          int *hot_y);

/* DXGI_OUTDUPL_POINTER_SHAPE_TYPE_* of the last shape (1 mono, 2 color, 4 masked), 0 if none. */
int rc_capture_shape_type(rc_capture *c);

/* Pure conversion of a DXGI pointer shape buffer to RGBA (exposed for
 * tests). type: DXGI_OUTDUPL_POINTER_SHAPE_TYPE_*; for monochrome, h is
 * the full buffer height (AND mask on top of XOR mask) and the output has
 * h / 2 rows. out holds w * out_h * 4 bytes. Returns out_h, 0 on bad input. */
int rc_pointer_to_rgba(int type, const uint8_t *src, int w, int h, int pitch, uint8_t *out);

/* Normalizes a pixel offset inside a span of n pixels to 0..65535. */
int rc_norm_coord(int pos, int n);

#endif
