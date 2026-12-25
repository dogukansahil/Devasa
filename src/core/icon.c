/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The logo as geometry (see icon.h). Everything is a signed distance test,
 * so the logo needs no font and no image.
 */
#include "icon.h"

#include <math.h>
#include <stddef.h>

const double rc_icon_top[3] = {0.05, 0.71, 0.65};
const double rc_icon_bottom[3] = {0.22, 0.22, 0.60};
const double rc_icon_radius = 0.23;

/* The mark's proportions, unit square. The small set keeps every stroke at
 * about one pixel or more at 16 px. */
typedef struct mark_geo {
    double hw, hh, corner, frame; /* screen outline: half sizes, corner, stroke */
    double dot;                   /* fingertip radius */
    double ring1, width1;         /* inner ripple: centre line radius, stroke */
    double ring2, width2;         /* outer ripple; width 0 = none */
} mark_geo;

static const mark_geo geo_large = {0.355, 0.275, 0.080, 0.050, 0.050, 0.108, 0.033, 0.180, 0.022};
static const mark_geo geo_small = {0.406, 0.344, 0.094, 0.0625, 0.094, 0.219, 0.0625, 0.0, 0.0};

double rc_sd_round_rect(double x, double y, double cx, double cy, double hw, double hh, double r)
{
    double qx = fabs(x - cx) - (hw - r);
    double qy = fabs(y - cy) - (hh - r);
    double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    double outside = sqrt(ox * ox + oy * oy);
    double inside = (qx > qy ? qx : qy);
    if (inside > 0) inside = 0;
    return outside + inside - r;
}

double rc_icon_mark(double x, double y, int tiny)
{
    const mark_geo *g = tiny ? &geo_small : &geo_large;
    double dx = x - 0.5, dy = y - 0.5;
    double len = sqrt(dx * dx + dy * dy);
    /* the screen: a stroke centred on the rounded rectangle */
    if (fabs(rc_sd_round_rect(x, y, 0.5, 0.5, g->hw, g->hh, g->corner)) <= g->frame * 0.5) return 1.0;
    /* the touch: a dot with ripples spreading from it */
    if (len <= g->dot) return 1.0;
    if (fabs(len - g->ring1) <= g->width1 * 0.5) return 1.0;
    if (g->width2 > 0 && fabs(len - g->ring2) <= g->width2 * 0.5) return 1.0;
    return 0.0;
}

void rc_icon_render(int size, double margin, unsigned char *rgba)
{
    const int ss = size <= 64 ? 8 : 4; /* supersampling per axis */
    const int tiny = size <= 32;
    int px, py, sx, sy;
    for (py = 0; py < size; py++) {
        double t = (double)py / (size - 1 > 0 ? size - 1 : 1);
        double base[3];
        int c;
        for (c = 0; c < 3; c++) base[c] = rc_icon_top[c] + (rc_icon_bottom[c] - rc_icon_top[c]) * t;
        for (px = 0; px < size; px++) {
            double bg = 0, fg = 0, k;
            unsigned char *p = rgba + ((size_t)py * (size_t)size + (size_t)px) * 4;
            for (sy = 0; sy < ss; sy++) {
                for (sx = 0; sx < ss; sx++) {
                    double x = (px + (sx + 0.5) / ss) / size;
                    double y = (py + (sy + 0.5) / ss) / size;
                    /* the tile is scaled by margin; the mark stays inside it */
                    if (rc_sd_round_rect(x, y, 0.5, 0.5, 0.5 - margin, 0.5 - margin, rc_icon_radius) <= 0) {
                        double u = 0.5 + (x - 0.5) / (1.0 - 2.0 * margin);
                        double v = 0.5 + (y - 0.5) / (1.0 - 2.0 * margin);
                        bg += 1;
                        fg += rc_icon_mark(u, v, tiny);
                    }
                }
            }
            bg /= ss * ss;
            fg /= ss * ss;
            k = bg > 0 ? fg / bg : 0; /* the mark lies inside the tile */
            for (c = 0; c < 3; c++) p[c] = (unsigned char)((base[c] * (1 - k) + k) * 255.0 + 0.5);
            p[3] = (unsigned char)(bg * 255.0 + 0.5);
        }
    }
}
