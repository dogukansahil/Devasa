/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Input from the pages, injected with SendInput: pointer moves (absolute on
 * the streamed monitor, or relative), buttons, the wheel, keys by USB HID
 * code and Unicode text. Every key and button it presses is remembered so
 * it can be released again (RELEASE_ALL, a page leaving, shutdown).
 *
 * Called on the network thread; every call is short.
 */
#ifndef RC_INJECT_H
#define RC_INJECT_H

#include <windows.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rc_inject rc_inject;

rc_inject *rc_inject_new(void);
void rc_inject_free(rc_inject *in); /* releases what it pressed */

/* The streamed monitor's desktop rectangle in physical pixels. */
void rc_inject_set_area(rc_inject *in, int x, int y, int w, int h);

/* One binary input message (core/proto.h). */
void rc_inject_message(rc_inject *in, const uint8_t *msg, size_t n);

void rc_inject_release_all(rc_inject *in);

/* For tests: replaces SendInput and GetCursorPos. */
typedef UINT (*rc_send_input_fn)(UINT n, INPUT *inputs, int size);
typedef BOOL (*rc_cursor_pos_fn)(POINT *p);
void rc_inject_set_hooks(rc_inject *in, rc_send_input_fn send, rc_cursor_pos_fn cursor);

/* ---- pure helpers (exposed for tests) ---- */

#define RC_KEY_EXT 0x100  /* E0-prefixed scan code */
#define RC_KEY_VK 0x8000  /* low byte is a virtual-key code, not a scan code */

/* USB HID usage -> scan code | RC_KEY_EXT, or RC_KEY_VK | vk; 0 if unmapped. */
unsigned rc_hid_to_key(int hid);

/* Absolute SendInput coordinates (MOUSEEVENTF_VIRTUALDESK, 0..65535) for a
 * pixel of the virtual desktop vx, vy, vw, vh. */
void rc_pixel_to_absolute(int px, int py, int vx, int vy, int vw, int vh, LONG *dx, LONG *dy);

/* 0..65535 over the area -> pixel of the area (last pixel for 65535). */
void rc_norm_to_pixel(int nx, int ny, int ax, int ay, int aw, int ah, int *px, int *py);

/* UTF-8 -> UTF-16 (invalid bytes become U+FFFD). Returns units written,
 * at most cap. */
size_t rc_utf8_to_utf16(const char *s, size_t n, uint16_t *out, size_t cap);

#endif
