/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The logo as geometry: a rounded square with a teal to indigo gradient and
 * a white mark, a tablet outline with a fingertip dot and two touch ripples
 * around it. One source for the application icon (tools/mkicon.c), the cover
 * image (tools/mkcover.c), the window and the /icon.png the engine serves.
 * Portable C, no I/O.
 */
#ifndef RC_ICON_H
#define RC_ICON_H

/* Brand colours, 0..1 per channel: the gradient from top to bottom. */
extern const double rc_icon_top[3];
extern const double rc_icon_bottom[3];
extern const double rc_icon_radius; /* corner radius of the tile, unit square */

/* 1 when the white mark covers unit coordinates (x, y), y grows downwards,
 * else 0. tiny selects the bolder drawing with one ripple for tiny sizes. */
double rc_icon_mark(double x, double y, int tiny);

/* Signed distance to a rounded rectangle centred at (cx, cy) with half
 * sizes hw, hh and corner radius r; negative inside. */
double rc_sd_round_rect(double x, double y, double cx, double cy, double hw, double hh, double r);

/* Renders the icon at size x size pixels into rgba (rows top-down, 4 bytes
 * per pixel, straight alpha), antialiased by supersampling. margin is the
 * empty border as a fraction of the size (0 for none). */
void rc_icon_render(int size, double margin, unsigned char *rgba);

#endif
