/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * mkcover: draws the 1280 x 640 repository cover (README banner and GitHub
 * social preview) and writes it as PNG. Everything in the picture is drawn
 * here from geometry: the logo comes from core/icon.c, the QR code from
 * core/qr.c, the window and tablet mock-ups are simple shapes, and the text
 * is set with fonts that ship with Windows. The PNG is written by
 * core/png.c, so no third-party code or artwork is involved.
 *
 * Windows only. Build and run with "build.bat cover", which writes
 * docs/images/cover.png.
 */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/icon.h"
#include "core/png.h"
#include "core/qr.h"
#include "core/rcbuf.h"
#include "version.h"

#define W 1280
#define H 640

static DWORD *g_px; /* 0x00RRGGBB, top-down */
static HDC g_dc;

/* ---- pixels ------------------------------------------------------------- */

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void blend(int x, int y, COLORREF c, double a)
{
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    if (a > 1) a = 1;
    DWORD *p = &g_px[y * W + x];
    double r0 = (double)((*p >> 16) & 255), g0 = (double)((*p >> 8) & 255), b0 = (double)(*p & 255);
    double r = r0 + ((double)GetRValue(c) - r0) * a;
    double g = g0 + ((double)GetGValue(c) - g0) * a;
    double b = b0 + ((double)GetBValue(c) - b0) * a;
    *p = ((DWORD)(r + 0.5) << 16) | ((DWORD)(g + 0.5) << 8) | (DWORD)(b + 0.5);
}

/* ---- shapes as signed distance functions ------------------------------- */

enum { SH_RRECT, SH_CIRCLE, SH_SEG };

typedef struct shape {
    int kind;
    double cx, cy, hw, hh, r; /* rounded rectangle / circle */
    double x1, y1, x2, y2;    /* segment (r = half thickness) */
} shape;

static double sd_shape(const shape *s, double x, double y)
{
    if (s->kind == SH_RRECT) return rc_sd_round_rect(x, y, s->cx, s->cy, s->hw, s->hh, s->r);
    if (s->kind == SH_CIRCLE) return sqrt((x - s->cx) * (x - s->cx) + (y - s->cy) * (y - s->cy)) - s->r;
    double dx = s->x2 - s->x1, dy = s->y2 - s->y1, px = x - s->x1, py = y - s->y1;
    double len2 = dx * dx + dy * dy, t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double ex = px - dx * t, ey = py - dy * t;
    return sqrt(ex * ex + ey * ey) - s->r;
}

/* Fills a shape; feather > 1 gives a soft edge (used for shadows). */
static void fill(const shape *s, COLORREF c, double alpha, double feather)
{
    double ext = (s->kind == SH_SEG ? s->r : 0) + feather + 2;
    double x0, y0, x1, y1;
    if (s->kind == SH_SEG) {
        x0 = fmin(s->x1, s->x2) - ext;
        x1 = fmax(s->x1, s->x2) + ext;
        y0 = fmin(s->y1, s->y2) - ext;
        y1 = fmax(s->y1, s->y2) + ext;
    } else {
        double hw = s->kind == SH_CIRCLE ? s->r : s->hw, hh = s->kind == SH_CIRCLE ? s->r : s->hh;
        x0 = s->cx - hw - ext;
        x1 = s->cx + hw + ext;
        y0 = s->cy - hh - ext;
        y1 = s->cy + hh + ext;
    }
    for (int y = (int)y0; y <= (int)y1; y++)
        for (int x = (int)x0; x <= (int)x1; x++) {
            double d = sd_shape(s, x + 0.5, y + 0.5);
            blend(x, y, c, alpha * clamp01(0.5 - d / feather));
        }
}

static void rrect(double x, double y, double w, double h, double r, COLORREF c, double a)
{
    shape s = {SH_RRECT, x + w / 2, y + h / 2, w / 2, h / 2, r, 0, 0, 0, 0};
    fill(&s, c, a, 1);
}

static void circle(double cx, double cy, double r, COLORREF c, double a)
{
    shape s = {SH_CIRCLE, cx, cy, 0, 0, r, 0, 0, 0, 0};
    fill(&s, c, a, 1);
}

static void line(double x1, double y1, double x2, double y2, double width, COLORREF c, double a)
{
    shape s = {SH_SEG, 0, 0, 0, 0, width / 2, x1, y1, x2, y2};
    fill(&s, c, a, 1);
}

static COLORREF mix(COLORREF a, COLORREF b, double t)
{
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t + 0.5),
               (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t + 0.5),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t + 0.5));
}

static COLORREF brand(double t)
{
    return RGB((int)((rc_icon_top[0] + (rc_icon_bottom[0] - rc_icon_top[0]) * t) * 255 + 0.5),
               (int)((rc_icon_top[1] + (rc_icon_bottom[1] - rc_icon_top[1]) * t) * 255 + 0.5),
               (int)((rc_icon_top[2] + (rc_icon_bottom[2] - rc_icon_top[2]) * t) * 255 + 0.5));
}

/* A rounded rectangle with the brand gradient from top to bottom. */
static void brand_rrect(double x, double y, double w, double h, double r)
{
    for (int py = (int)y - 2; py <= (int)(y + h) + 2; py++)
        for (int px = (int)x - 2; px <= (int)(x + w) + 2; px++) {
            double d = rc_sd_round_rect(px + 0.5, py + 0.5, x + w / 2, y + h / 2, w / 2, h / 2, r);
            blend(px, py, brand(clamp01((py + 0.5 - y) / h)), clamp01(0.5 - d));
        }
}

/* A ring (touch ripple) around (cx, cy). */
static void ring(double cx, double cy, double r, double width, COLORREF c, double a)
{
    double ext = r + width + 2;
    for (int y = (int)(cy - ext); y <= (int)(cy + ext); y++)
        for (int x = (int)(cx - ext); x <= (int)(cx + ext); x++) {
            double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            double d = fabs(sqrt(dx * dx + dy * dy) - r) - width / 2;
            blend(x, y, c, a * clamp01(0.5 - d));
        }
}

/* ---- text (GDI on the same pixels) -------------------------------------- */
static HFONT make_font(const WCHAR *face, int px, int weight)
{
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
}

static void text(int x, int y, const WCHAR *t, const WCHAR *face, int px, int weight, COLORREF c)
{
    GdiFlush();
    HFONT f = make_font(face, px, weight);
    HGDIOBJ old = SelectObject(g_dc, f);
    SetBkMode(g_dc, TRANSPARENT);
    SetTextColor(g_dc, c);
    TextOutW(g_dc, x, y, t, (int)wcslen(t));
    SelectObject(g_dc, old);
    DeleteObject(f);
    GdiFlush();
}

static int text_width(const WCHAR *t, const WCHAR *face, int px, int weight)
{
    HFONT f = make_font(face, px, weight);
    HGDIOBJ old = SelectObject(g_dc, f);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(g_dc, t, (int)wcslen(t), &sz);
    SelectObject(g_dc, old);
    DeleteObject(f);
    return sz.cx;
}

static void text_center(int cx, int y, const WCHAR *t, const WCHAR *face, int px, int weight, COLORREF c)
{
    text(cx - text_width(t, face, px, weight) / 2, y, t, face, px, weight, c);
}

/* Largest size up to px that fits maxw. */
static int fit(const WCHAR *t, const WCHAR *face, int px, int weight, int maxw)
{
    while (px > 8 && text_width(t, face, px, weight) > maxw) px--;
    return px;
}

/* A rounded label with an outline. */
static int pill(int x, int y, const WCHAR *t, int fs)
{
    int w = text_width(t, L"Segoe UI", fs, FW_SEMIBOLD) + 30;
    rrect(x, y, w, 42, 21, RGB(94, 234, 212), 0.22);
    rrect(x + 1, y + 1, w - 2, 40, 20, RGB(16, 27, 40), 0.9);
    text(x + 15, (int)(y + 21 - fs * 0.68), t, L"Segoe UI", fs, FW_SEMIBOLD, RGB(214, 236, 240));
    return x + w + 12;
}

/* ---- the logo ----------------------------------------------------------- */

/* The logo from core/icon.c at any size, alpha blended onto the picture. */
static void logo(double x, double y, int size)
{
    unsigned char *rgba = (unsigned char *)rc_xcalloc((size_t)size * size, 4);
    rc_icon_render(size, 0, rgba);
    for (int py = 0; py < size; py++)
        for (int px = 0; px < size; px++) {
            const unsigned char *p = &rgba[((size_t)py * size + px) * 4];
            blend((int)x + px, (int)y + py, RGB(p[0], p[1], p[2]), p[3] / 255.0);
        }
    free(rgba);
}

/* ---- the mock-ups ------------------------------------------------------- */

static const COLORREF C_BG = RGB(16, 20, 24), C_SURF = RGB(25, 32, 38), C_BORDER = RGB(41, 52, 61);
static const COLORREF C_TEXT = RGB(230, 239, 243), C_MUTED = RGB(138, 153, 166), C_ACCENT = RGB(45, 212, 191);

static void window_mock(int x, int y, int w, int h)
{
    const WCHAR *ui = L"Segoe UI";
    shape shadow = {SH_RRECT, x + w / 2.0, y + h / 2.0 + 22, w / 2.0, h / 2.0, 14, 0, 0, 0, 0};
    fill(&shadow, RGB(0, 0, 0), 0.6, 46);
    rrect(x - 1, y - 1, w + 2, h + 2, 13, C_BORDER, 1);
    rrect(x, y, w, h, 12, C_BG, 1);
    logo(x + 16, y + 14, 24);
    text(x + 48, y + 14, RC_APP_NAME_W, ui, 17, FW_SEMIBOLD, C_TEXT);

    /* join card with a real QR code */
    rrect(x + 16, y + 52, 168, h - 68, 10, C_SURF, 1);
    static const char link[] = "http://192.168.1.20:8770/";
    rc_qr q;
    if (rc_qr_encode((const unsigned char *)link, sizeof link - 1, &q)) {
        int mod = 148 / (q.size + 8), side = (q.size + 8) * mod;
        int qx = x + 16 + (168 - side) / 2, qy = y + 64;
        rrect(qx, qy, side, side, 8, RGB(255, 255, 255), 1);
        for (int my = 0; my < q.size; my++)
            for (int mx = 0; mx < q.size; mx++)
                if (rc_qr_dark(&q, mx, my))
                    rrect(qx + (mx + 4) * mod, qy + (my + 4) * mod, mod, mod, 0, RGB(15, 23, 42), 1);
    }
    text_center(x + 100, y + 226, L"192.168.1.20:8770", L"Consolas", 13, FW_NORMAL, C_TEXT);

    int cx = x + 204;
    text(cx, y + 56, L"1 device connected", ui, 19, FW_SEMIBOLD, C_ACCENT);
    text(cx, y + 90, L"1920x1080  30 fps  7 Mbps", ui, 13, FW_NORMAL, C_MUTED);
    text(cx, y + 110, L"Hardware H.264", ui, 13, FW_NORMAL, C_MUTED);
    for (int i = 0; i < 2; i++) {
        int sy = y + 148 + i * 32;
        rrect(cx, sy, 36, 20, 10, RGB(14, 140, 130), 1);
        circle(cx + 26, sy + 10, 7, RGB(255, 255, 255), 1);
        text(cx + 46, sy, i ? L"Hide when a device connects" : L"Start with Windows", ui, 13, FW_NORMAL, C_TEXT);
    }
    text(cx, y + h - 44, L"Scan the code with a phone or tablet.", ui, 13, FW_NORMAL, C_MUTED);
}

/* A tablet showing the PC's desktop, with a finger tap on it. */
static void tablet_mock(int x, int y, int w, int h)
{
    shape shadow = {SH_RRECT, x + w / 2.0, y + h / 2.0 + 22, w / 2.0, h / 2.0, 26, 0, 0, 0, 0};
    fill(&shadow, RGB(0, 0, 0), 0.65, 44);
    rrect(x, y, w, h, 28, RGB(76, 90, 104), 1);
    rrect(x + 2, y + 2, w - 4, h - 4, 26, RGB(9, 12, 15), 1);
    int sx = x + 16, sy = y + 16, sw = w - 32, sh = h - 32;
    brand_rrect(sx, sy, sw, sh, 10); /* the desktop's wallpaper */

    /* a document window on the desktop */
    rrect(sx + 28, sy + 24, sw * 0.56, sh * 0.62, 8, RGB(244, 248, 250), 1);
    rrect(sx + 28, sy + 24, sw * 0.56, 22, 8, RGB(214, 224, 230), 1);
    for (int i = 0; i < 3; i++) circle(sx + 40 + i * 12, sy + 35, 3.5, RGB(120, 140, 154), 1);
    for (int i = 0; i < 6; i++)
        rrect(sx + 44, sy + 62 + i * 17, sw * (i % 3 == 2 ? 0.30 : 0.46), 7, 3, RGB(170, 186, 196), 1);
    /* the taskbar */
    rrect(sx + 6, sy + sh - 32, sw - 12, 26, 8, RGB(12, 18, 30), 0.72);
    for (int i = 0; i < 6; i++) rrect(sx + sw / 2.0 - 78 + i * 27, sy + sh - 27, 16, 16, 4, RGB(214, 236, 240), 0.85);

    /* the touch */
    double tx = sx + sw * 0.73, ty = sy + sh * 0.56;
    circle(tx, ty, 13, RGB(255, 255, 255), 0.95);
    ring(tx, ty, 28, 4, RGB(255, 255, 255), 0.75);
    ring(tx, ty, 46, 3, RGB(255, 255, 255), 0.45);
    ring(tx, ty, 66, 2, RGB(255, 255, 255), 0.22);
}

/* ---- PNG ---------------------------------------------------------------- */

static int save_png(const char *path)
{
    unsigned char *rgba = (unsigned char *)rc_xmalloc((size_t)W * H * 4);
    for (size_t i = 0; i < (size_t)W * H; i++) {
        DWORD p = g_px[i];
        rgba[i * 4] = (unsigned char)(p >> 16);
        rgba[i * 4 + 1] = (unsigned char)(p >> 8);
        rgba[i * 4 + 2] = (unsigned char)p;
        rgba[i * 4 + 3] = 255;
    }
    rc_buf out;
    rc_buf_init(&out);
    rc_png_rgba(&out, rgba, W, H);
    free(rgba);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(out.data, 1, out.len, f) == out.len;
    if (f && fclose(f) != 0) ok = 0;
    rc_buf_free(&out);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: mkcover <output.png>\n");
        return 2;
    }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_dc = CreateCompatibleDC(NULL);
    HBITMAP dib = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, (void **)&g_px, NULL, 0);
    if (!dib || !g_px) return 1;
    SelectObject(g_dc, dib);

    /* background: deep navy, lighter towards the bottom right, a teal glow
     * behind the mock-ups and a faint dot grid */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            double t = (x / (double)W) * 0.55 + (y / (double)H) * 0.45;
            double r = 9 + 14 * t, g = 17 + 14 * t, b = 28 + 40 * t;
            double gx = (x - 980) / 600.0, gy = (y - 300) / 420.0;
            double glow = 1 - sqrt(gx * gx + gy * gy);
            if (glow > 0) {
                glow = glow * glow * 0.45;
                r += (26 - r) * glow;
                g += (150 - g) * glow;
                b += (150 - b) * glow;
            }
            g_px[y * W + x] = ((DWORD)r << 16) | ((DWORD)g << 8) | (DWORD)b;
        }
    for (int y = 20; y < H; y += 32)
        for (int x = 20; x < W; x += 32) circle(x, y, 1.3, RGB(255, 255, 255), 0.05);

    /* right side: the program's window and the tablet controlling the PC */
    window_mock(668, 34, 520, 262);
    tablet_mock(790, 318, 440, 290);

    /* left column */
    logo(88, 96, 112);
    text(224, 90, RC_APP_NAME_W, L"Segoe UI", 104, FW_SEMIBOLD, RGB(245, 250, 252));
    const WCHAR *head = L"Your PC, at your fingertips";
    text(90, 250, head, L"Segoe UI", fit(head, L"Segoe UI", 42, FW_SEMIBOLD, 560), FW_SEMIBOLD, RGB(230, 240, 246));
    text(90, 314, L"See the screen live and control it from a phone", L"Segoe UI", 24, FW_NORMAL, RGB(152, 176, 192));
    text(90, 346, L"or tablet. Scan a code. Written in plain C.", L"Segoe UI", 24, FW_NORMAL, RGB(152, 176, 192));
    int px = 90;
    px = pill(px, 420, L"No app to install", 18);
    px = pill(px, 420, L"Touch and keyboard", 18);
    pill(px, 420, L"PC sound", 18);
    text(92, 522, L"Windows 10 and 11   \x00B7   one program file   \x00B7   GPL-3.0", L"Segoe UI", 19, FW_NORMAL,
         RGB(120, 148, 164));

    int ok = save_png(argv[1]);
    DeleteObject(dib);
    DeleteDC(g_dc);
    if (!ok) {
        fprintf(stderr, "mkcover: could not write %s\n", argv[1]);
        return 1;
    }
    return 0;
}
