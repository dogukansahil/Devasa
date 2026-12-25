/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The Windows front end: one fixed-size window drawn entirely by this file
 * (double-buffered GDI, shapes as anti-aliased signed distance functions),
 * the join QR code, the notification area icon, the wiring of the media
 * pipeline to the server, single instance, the command line and autostart.
 */
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "core/icon.h"
#include "core/qr.h"
#include "engine/netif.h"
#include "engine/os.h"
#include "engine/server.h"
#include "pipeline.h"
#include "version.h"

#include "install.h"
#include "resource.h"
#include "settings.h"
#include "util.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#define DWMWA_CAPTION_COLOR_ 35
#define DWMWA_TEXT_COLOR_ 36

#define INSTANCE_MUTEX L"Local\\" RC_APP_NAME_W L".Instance"
#define VERSION_W L"" RC_VERSION_STR
#define URL_W L"" RC_URL
#define WM_APP_TRAY (WM_APP + 3)
#define TRAY_ID 1

#define TIMER_TICK 1
#define TICK_MS 250
#define STATUS_TICKS 2    /* status refresh, twice a second */
#define NET_SCAN_TICKS 20 /* about 5 s */
#define COPIED_MS 1500
#define WINDOW_STYLE (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX)

/* Window size in logical (96 DPI) pixels: a landscape window with the join
 * card on the left and the status and controls on the right. */
#define WIN_W 680
#define WIN_H 376

#define MAX_NETS 32

enum { C_MENU, C_NETWORK, C_COPY, C_AUTOSTART, C_HIDE, C_RETRY, C_COUNT };

enum {
    IDM_SHOW = 100,
    IDM_QUIT,
    IDM_INSTALL,
    IDM_UNINSTALL,
    IDM_WEBSITE,
    IDM_ABOUT,
    IDM_LIST_FIRST = 1000
};

typedef struct palette {
    COLORREF bg, surface, surface_hover, surface_press, border, text, muted, accent, error;
    COLORREF primary, primary_hover, primary_press, on_primary, knob_off;
} palette;

/* ------------------------------------------------------------------------ */
/* State (all owned by the UI thread)                                       */
/* ------------------------------------------------------------------------ */

static HINSTANCE g_inst;
static HWND g_hwnd;
static int g_dpi = 96;
static int g_dark;
static palette P;
static app_settings S;
static int g_launch_installed; /* hand over to the installed copy on exit */

static HFONT f_title, f_ver, f_label, f_body, f_btn, f_mono, f_mono_small, f_head, f_small;
static HBITMAP g_logo;
static int g_logo_size;

static RECT g_rc[C_COUNT];
static RECT rc_logo, rc_title, rc_port, rc_lbl_net, rc_card, rc_qr_area, rc_addr, rc_head, rc_peer, rc_stream,
    rc_error, rc_hint;
static int g_hot = -1, g_pressed = -1, g_focus = -1, g_focus_visible, g_open = -1, g_ignore_click = -1;
static int g_tracking;
static RECT g_paint; /* the area being repainted */

static rc_netif g_nets[MAX_NETS];
static int g_net_count, g_net_sel;
static WCHAR g_base[96];  /* "http://192.168.1.20:8770" shown under the code */
static char g_link[160];  /* the same with a closing "/": the QR code */
static rc_qr g_qr;
static int g_qr_ok;

static rc_pipeline *g_pipe;
static rc_server_host g_host; /* must live as long as the server */
static rc_server *g_server;
static char g_server_err[256];
static int g_autostart;

static int g_clients, g_prev_clients;
static WCHAR g_head[64], g_peer[200], g_stream[220], g_error[300];
static DWORD g_copied_at;
static int g_ticks;

static NOTIFYICONDATAW g_tray;
static int g_tray_ok;
static UINT g_msg_taskbar_created;

static int S_(int px) { return util_scale(px, g_dpi); }

/* ------------------------------------------------------------------------ */
/* Theme                                                                    */
/* ------------------------------------------------------------------------ */

static int system_prefers_dark(void)
{
    DWORD v = 1, size = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_SUCCESS)
        return v == 0;
    return 0;
}

/* Windows build number, read without the compatibility shims of GetVersionEx. */
static DWORD windows_build(void)
{
    typedef LONG(WINAPI * rtl_get_version_t)(OSVERSIONINFOW *);
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    rtl_get_version_t get = nt ? (rtl_get_version_t)(void *)GetProcAddress(nt, "RtlGetVersion") : NULL;
    OSVERSIONINFOW v;
    memset(&v, 0, sizeof v);
    v.dwOSVersionInfoSize = sizeof v;
    if (!get || get(&v) != 0) return 0;
    return v.dwBuildNumber;
}

/* Popup menus follow the theme through uxtheme's unnamed SetPreferredAppMode
 * (ordinal 135) and FlushMenuThemes (136). Before Windows 10 1903 ordinal
 * 135 meant something else, so older systems keep light menus. */
static void set_menu_theme(int dark)
{
    if (windows_build() < 18362) return;
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) ux = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    typedef int(WINAPI * set_mode_t)(int);
    typedef void(WINAPI * flush_t)(void);
    set_mode_t set_mode = (set_mode_t)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    flush_t flush = (flush_t)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (set_mode) set_mode(dark ? 2 : 3); /* force dark / force light */
    if (flush) flush();
}

static void apply_theme(void)
{
    if (g_dark) {
        P.bg = RGB(0x10, 0x14, 0x18);
        P.surface = RGB(0x19, 0x20, 0x26);
        P.surface_hover = RGB(0x21, 0x2A, 0x32);
        P.surface_press = RGB(0x29, 0x34, 0x3D);
        P.border = RGB(0x29, 0x34, 0x3D);
        P.text = RGB(0xE6, 0xEF, 0xF3);
        P.muted = RGB(0x8A, 0x99, 0xA6);
        P.accent = RGB(0x2D, 0xD4, 0xBF);
        P.error = RGB(0xF8, 0x71, 0x71);
        P.primary = RGB(0x0E, 0x8C, 0x82);
        P.primary_hover = RGB(0x10, 0xA0, 0x94);
        P.primary_press = RGB(0x0B, 0x72, 0x6A);
        P.knob_off = RGB(0x8A, 0x99, 0xA6);
    } else {
        P.bg = RGB(0xFF, 0xFF, 0xFF);
        P.surface = RGB(0xF0, 0xF5, 0xF6);
        P.surface_hover = RGB(0xE6, 0xEE, 0xF0);
        P.surface_press = RGB(0xDC, 0xE7, 0xE9);
        P.border = RGB(0xDC, 0xE7, 0xE9);
        P.text = RGB(0x0F, 0x1B, 0x24);
        P.muted = RGB(0x5C, 0x6F, 0x7B);
        P.accent = RGB(0x0F, 0x76, 0x6E);
        P.error = RGB(0xC6, 0x28, 0x28);
        P.primary = RGB(0x0F, 0x76, 0x6E);
        P.primary_hover = RGB(0x11, 0x5E, 0x59);
        P.primary_press = RGB(0x13, 0x4E, 0x4A);
        P.knob_off = RGB(0x7C, 0x8E, 0x99);
    }
    P.on_primary = RGB(0xFF, 0xFF, 0xFF);
    if (g_hwnd) {
        BOOL dark = g_dark;
        DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        COLORREF caption = P.bg, caption_text = P.text;
        DwmSetWindowAttribute(g_hwnd, DWMWA_CAPTION_COLOR_, &caption, sizeof caption); /* Windows 11 */
        DwmSetWindowAttribute(g_hwnd, DWMWA_TEXT_COLOR_, &caption_text, sizeof caption_text);
        InvalidateRect(g_hwnd, NULL, FALSE);
    }
    set_menu_theme(g_dark);
}

/* ------------------------------------------------------------------------ */
/* Fonts, logo and layout (all depend on the DPI)                           */
/* ------------------------------------------------------------------------ */

static HFONT make_font(const WCHAR *face, int px, int weight)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = -S_(px);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    return CreateFontIndirectW(&lf);
}

static void free_fonts(void)
{
    HFONT *all[] = {&f_title, &f_ver, &f_label, &f_body, &f_btn, &f_mono, &f_mono_small, &f_head, &f_small};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) DeleteObject(*all[i]);
        *all[i] = NULL;
    }
}

static void make_fonts(void)
{
    free_fonts();
    f_title = make_font(L"Segoe UI", 18, FW_SEMIBOLD);
    f_ver = make_font(L"Segoe UI", 12, FW_NORMAL);
    f_label = make_font(L"Segoe UI", 12, FW_SEMIBOLD);
    f_body = make_font(L"Segoe UI", 14, FW_NORMAL);
    f_btn = make_font(L"Segoe UI", 14, FW_SEMIBOLD);
    f_mono = make_font(L"Consolas", 14, FW_NORMAL);
    f_mono_small = make_font(L"Consolas", 12, FW_NORMAL); /* long addresses in the narrow card */
    f_head = make_font(L"Segoe UI", 18, FW_SEMIBOLD);
    f_small = make_font(L"Segoe UI", 12, FW_NORMAL);
}

/* The logo, rendered by core/icon.c at the exact pixel size for this DPI. */
static void make_logo(void)
{
    int size = S_(28);
    if (g_logo && g_logo_size == size) return;
    if (g_logo) DeleteObject(g_logo);
    g_logo = NULL;
    g_logo_size = size;
    unsigned char *rgba = (unsigned char *)malloc((size_t)size * size * 4);
    if (!rgba) return;
    rc_icon_render(size, 0, rgba);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    g_logo = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (g_logo && bits) {
        DWORD *px = (DWORD *)bits;
        for (int i = 0; i < size * size; i++) {
            unsigned r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
            /* AlphaBlend wants premultiplied BGRA */
            px[i] = (a << 24) | ((r * a + 127) / 255 << 16) | ((g * a + 127) / 255 << 8) | ((b * a + 127) / 255);
        }
    }
    free(rgba);
}

static void set_rect(RECT *r, int x, int y, int w, int h)
{
    r->left = S_(x);
    r->top = S_(y);
    r->right = S_(x + w);
    r->bottom = S_(y + h);
}

static void layout(void)
{
    const int m = 20, gap = 20;
    const int top = 60, bottom = WIN_H - m; /* the two columns */

    /* header row across the full width */
    set_rect(&rc_logo, m, 12, 28, 28);
    set_rect(&rc_title, m + 38, 10, 240, 32);
    set_rect(&rc_port, WIN_W - m - 32 - 130, 10, 120, 32);
    set_rect(&g_rc[C_MENU], WIN_W - m - 36 + 4, 8, 36, 36);

    /* left column: the join card, the copy button anchored to its bottom
     * and the QR code centred in the space above the address */
    const int cw = 212, pad = 16, qr = 180;
    set_rect(&rc_card, m, top, cw, bottom - top);
    int btn_y = bottom - pad - 36, addr_y = btn_y - 8 - 20;
    set_rect(&g_rc[C_COPY], m + pad, btn_y, cw - 2 * pad, 36);
    set_rect(&rc_addr, m + 4, addr_y, cw - 8, 20);
    set_rect(&rc_qr_area, m + (cw - qr) / 2, top + (addr_y - top - qr) / 2, qr, qr);

    /* right column: network, status, switches, hint */
    const int x = m + cw + gap, w = WIN_W - m - x;
    set_rect(&rc_lbl_net, x, top, w, 16);
    set_rect(&g_rc[C_NETWORK], x, top + 18, w, 36);
    set_rect(&rc_head, x, top + 68, w, 26);
    set_rect(&g_rc[C_RETRY], x + w - 76, top + 66, 76, 28);
    set_rect(&rc_peer, x, top + 96, w, 18);
    set_rect(&rc_stream, x, top + 116, w, 18);
    set_rect(&rc_error, x, top + 138, w, 34);
    set_rect(&g_rc[C_AUTOSTART], x, top + 180, 260, 28);
    set_rect(&g_rc[C_HIDE], x, top + 212, 260, 28);
    set_rect(&rc_hint, x, bottom - 40, w, 40);
}

static void window_size_for_dpi(int dpi, int *w, int *h)
{
    RECT r = {0, 0, util_scale(WIN_W, dpi), util_scale(WIN_H, dpi)};
    AdjustWindowRectExForDpi(&r, WINDOW_STYLE, FALSE, 0, (UINT)dpi);
    *w = r.right - r.left;
    *h = r.bottom - r.top;
}

static HICON load_app_icon(int metric_x, int metric_y)
{
    return (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                             GetSystemMetricsForDpi(metric_x, (UINT)g_dpi), GetSystemMetricsForDpi(metric_y, (UINT)g_dpi), 0);
}

static void set_window_icons(void)
{
    HICON big = load_app_icon(SM_CXICON, SM_CYICON);
    HICON little = load_app_icon(SM_CXSMICON, SM_CYSMICON);
    HICON old;
    if (big && (old = (HICON)SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)big)) != NULL) DestroyIcon(old);
    if (little && (old = (HICON)SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)little)) != NULL) DestroyIcon(old);
}

static void dpi_changed(void)
{
    make_fonts();
    make_logo();
    layout();
    set_window_icons();
}

/* ------------------------------------------------------------------------ */
/* Drawing primitives                                                       */
/* ------------------------------------------------------------------------ */

typedef float (*sdf_fn)(float x, float y, const void *ctx);
typedef struct rrect_t { float cx, cy, hw, hh, r; } rrect_t;
typedef struct seg_t { float ax, ay, bx, by, r; } seg_t;
typedef struct icon_t { int kind; float cx, cy, s; } icon_t;
enum { ICON_MENU, ICON_CHEVRON };

static float sd_rrect(float x, float y, const rrect_t *b)
{
    float qx = fabsf(x - b->cx) - (b->hw - b->r);
    float qy = fabsf(y - b->cy) - (b->hh - b->r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float inside = qx > qy ? qx : qy;
    if (inside > 0) inside = 0;
    return sqrtf(ox * ox + oy * oy) + inside - b->r;
}

static float sd_seg(float x, float y, const seg_t *s)
{
    float px = x - s->ax, py = y - s->ay, dx = s->bx - s->ax, dy = s->by - s->ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float ex = px - dx * t, ey = py - dy * t;
    return sqrtf(ex * ex + ey * ey) - s->r;
}

static float sdf_rrect(float x, float y, const void *c) { return sd_rrect(x, y, (const rrect_t *)c); }

static float sdf_icon(float x, float y, const void *c)
{
    const icon_t *ic = (const icon_t *)c;
    float s = ic->s, cx = ic->cx, cy = ic->cy, d = 1e9f;
    if (ic->kind == ICON_MENU) {
        for (int i = -1; i <= 1; i++) {
            seg_t line = {cx - s * 0.42f, cy + (float)i * s * 0.3f, cx + s * 0.42f, cy + (float)i * s * 0.3f, s * 0.06f};
            float e = sd_seg(x, y, &line);
            if (e < d) d = e;
        }
        return d;
    }
    /* ICON_CHEVRON: pointing down */
    seg_t a = {cx - s * 0.32f, cy - s * 0.15f, cx, cy + s * 0.17f, s * 0.07f};
    seg_t b = {cx, cy + s * 0.17f, cx + s * 0.32f, cy - s * 0.15f, s * 0.07f};
    float da = sd_seg(x, y, &a), db = sd_seg(x, y, &b);
    return da < db ? da : db;
}

static int visible(const RECT *r)
{
    RECT t;
    return IntersectRect(&t, r, &g_paint);
}

/* Fills the coverage of a signed distance shape (evaluated at absolute
 * pixel centres) inside box with col, anti-aliased over one pixel. */
static void aa_draw(HDC dc, const RECT *box, sdf_fn f, const void *ctx, COLORREF col)
{
    int w = box->right - box->left, h = box->bottom - box->top;
    if (w <= 0 || h <= 0) return;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        return;
    }
    HDC mdc = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mdc, bmp);
    DWORD *px = (DWORD *)bits;
    unsigned r = GetRValue(col), g = GetGValue(col), b = GetBValue(col);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float d = f((float)(box->left + x) + 0.5f, (float)(box->top + y) + 0.5f, ctx);
            float cov = 0.5f - d;
            if (cov < 0) cov = 0;
            if (cov > 1) cov = 1;
            unsigned a = (unsigned)(cov * 255.0f + 0.5f);
            px[y * w + x] = (a << 24) | ((r * a / 255) << 16) | ((g * a / 255) << 8) | (b * a / 255);
        }
    }
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    AlphaBlend(dc, box->left, box->top, w, h, mdc, 0, 0, w, h, bf);
    SelectObject(mdc, old);
    DeleteDC(mdc);
    DeleteObject(bmp);
}

static void fill_rect(HDC dc, const RECT *r, COLORREF col)
{
    HBRUSH b = CreateSolidBrush(col);
    FillRect(dc, r, b);
    DeleteObject(b);
}

/* A rounded rectangle: the straight parts as plain fills, only the four
 * corners through the distance function. */
static void fill_round(HDC dc, const RECT *r, int radius, COLORREF col)
{
    int w = r->right - r->left, h = r->bottom - r->top;
    if (w <= 0 || h <= 0) return;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    rrect_t s = {(float)(r->left + r->right) / 2, (float)(r->top + r->bottom) / 2, (float)w / 2, (float)h / 2,
                 (float)radius};
    RECT mid = {r->left + radius, r->top, r->right - radius, r->bottom};
    RECT side = {r->left, r->top + radius, r->right, r->bottom - radius};
    fill_rect(dc, &mid, col);
    fill_rect(dc, &side, col);
    RECT c[4] = {{r->left, r->top, r->left + radius, r->top + radius},
                 {r->right - radius, r->top, r->right, r->top + radius},
                 {r->left, r->bottom - radius, r->left + radius, r->bottom},
                 {r->right - radius, r->bottom - radius, r->right, r->bottom}};
    for (int i = 0; i < 4; i++) aa_draw(dc, &c[i], sdf_rrect, &s, col);
}

/* Rounded rectangle with a border of one logical pixel. */
static void box_round(HDC dc, const RECT *r, int radius, COLORREF fill, COLORREF border)
{
    int bw = S_(1) > 0 ? S_(1) : 1;
    fill_round(dc, r, radius, border);
    RECT in = {r->left + bw, r->top + bw, r->right - bw, r->bottom - bw};
    fill_round(dc, &in, radius - bw, fill);
}

static void draw_icon(HDC dc, const RECT *r, int kind, float size, COLORREF col)
{
    icon_t ic = {kind, (float)(r->left + r->right) / 2, (float)(r->top + r->bottom) / 2, size};
    aa_draw(dc, r, sdf_icon, &ic, col);
}

static void draw_text(HDC dc, const WCHAR *t, const RECT *r, HFONT font, COLORREF col, UINT flags)
{
    RECT rr = *r;
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, t, -1, &rr, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

static int text_width(HDC dc, const WCHAR *t, HFONT font)
{
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

static int has_focus_ring(int c)
{
    return g_focus == c && g_focus_visible && GetFocus() == g_hwnd;
}

static void draw_focus_ring(HDC dc, const RECT *r, int radius, COLORREF behind)
{
    RECT o = *r, i = *r;
    InflateRect(&o, S_(3), S_(3));
    InflateRect(&i, S_(1), S_(1));
    fill_round(dc, &o, radius + S_(3), P.accent);
    fill_round(dc, &i, radius + S_(1), behind);
}

/* ------------------------------------------------------------------------ */
/* Painting                                                                 */
/* ------------------------------------------------------------------------ */

static void network_label(int i, WCHAR *out, size_t cap)
{
    WCHAR name[128], ip[48];
    if (i < 0 || i >= g_net_count) {
        swprintf(out, cap, L"No network");
        return;
    }
    util_utf8_to_wbuf(g_nets[i].name, name, 128);
    util_utf8_to_wbuf(g_nets[i].ip, ip, 48);
    swprintf(out, cap, L"%s  \x00B7  %s", name, ip);
}

static void paint_selector(HDC dc, int c, const WCHAR *text)
{
    const RECT *r = &g_rc[c];
    if (!visible(r)) return;
    COLORREF fill = g_open == c || g_pressed == c ? P.surface_press : g_hot == c ? P.surface_hover : P.surface;
    if (has_focus_ring(c)) draw_focus_ring(dc, r, S_(8), P.bg);
    box_round(dc, r, S_(8), fill, P.border);
    RECT t = {r->left + S_(12), r->top, r->right - S_(36), r->bottom};
    draw_text(dc, text, &t, f_body, P.text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    RECT ch = {r->right - S_(32), r->top + (r->bottom - r->top - S_(20)) / 2, r->right - S_(12),
               r->top + (r->bottom - r->top - S_(20)) / 2 + S_(20)};
    draw_icon(dc, &ch, ICON_CHEVRON, (float)S_(14), P.muted);
}

static int control_enabled(int c)
{
    if (c == C_RETRY) return g_server == NULL;
    if (c == C_COPY) return g_server != NULL;
    return 1;
}

static void paint_button(HDC dc, int c, const WCHAR *text, int primary, COLORREF behind)
{
    const RECT *r = &g_rc[c];
    if (!visible(r)) return;
    int down = g_pressed == c && g_hot == c;
    if (has_focus_ring(c)) draw_focus_ring(dc, r, S_(8), behind);
    COLORREF fg;
    if (!control_enabled(c)) {
        box_round(dc, r, S_(8), behind, P.border);
        fg = P.muted;
    } else if (primary) {
        COLORREF fill = down ? P.primary_press : g_hot == c ? P.primary_hover : P.primary;
        fill_round(dc, r, S_(8), fill);
        fg = P.on_primary;
    } else {
        /* on a surface coloured card the resting fill is the window colour, so the button still stands out */
        COLORREF rest = behind == P.surface ? P.bg : P.surface;
        COLORREF fill = down ? P.surface_press : g_hot == c ? P.surface_hover : rest;
        box_round(dc, r, S_(8), fill, P.border);
        fg = P.text;
    }
    draw_text(dc, text, r, f_btn, fg, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
}

/* A switch with its label to the right; the whole row is the control. */
static void paint_switch(HDC dc, int c, const WCHAR *text, int on)
{
    const RECT *r = &g_rc[c];
    if (!visible(r)) return;
    int mid = (r->top + r->bottom) / 2;
    RECT track = {r->left, mid - S_(10), r->left + S_(36), mid + S_(10)};
    if (has_focus_ring(c)) draw_focus_ring(dc, &track, S_(10), P.bg);
    if (on) fill_round(dc, &track, S_(10), g_hot == c ? P.primary_hover : P.primary);
    else box_round(dc, &track, S_(10), g_hot == c ? P.surface_hover : P.surface, P.knob_off);
    int kx = on ? track.right - S_(17) : track.left + S_(3);
    RECT knob = {kx, mid - S_(7), kx + S_(14), mid + S_(7)};
    fill_round(dc, &knob, S_(7), on ? P.on_primary : P.knob_off);
    RECT t = {track.right + S_(10), r->top, r->right, r->bottom};
    draw_text(dc, text, &t, f_body, P.text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
}

static void paint_header(HDC dc)
{
    if (g_logo && visible(&rc_logo)) {
        HDC mdc = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mdc, g_logo);
        BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        AlphaBlend(dc, rc_logo.left, rc_logo.top, g_logo_size, g_logo_size, mdc, 0, 0, g_logo_size, g_logo_size, bf);
        SelectObject(mdc, old);
        DeleteDC(mdc);
    }
    if (visible(&rc_title)) {
        draw_text(dc, RC_APP_NAME_W, &rc_title, f_title, P.text, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        int tw = text_width(dc, RC_APP_NAME_W, f_title);
        RECT v = {rc_title.left + tw + S_(8), rc_title.top + S_(3), rc_title.right, rc_title.bottom};
        draw_text(dc, VERSION_W, &v, f_ver, P.muted, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    }
    if (visible(&rc_port)) {
        WCHAR port[24];
        swprintf(port, 24, L"Port %d", S.port);
        draw_text(dc, port, &rc_port, f_small, P.muted, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    }
    const RECT *m = &g_rc[C_MENU];
    if (visible(m)) {
        if (has_focus_ring(C_MENU)) draw_focus_ring(dc, m, S_(8), P.bg);
        if (g_open == C_MENU || g_pressed == C_MENU) fill_round(dc, m, S_(8), P.surface_press);
        else if (g_hot == C_MENU) fill_round(dc, m, S_(8), P.surface_hover);
        else fill_round(dc, m, S_(8), P.bg);
        draw_icon(dc, m, ICON_MENU, (float)S_(18), P.text);
    }
}

static void paint_qr(HDC dc)
{
    if (!visible(&rc_qr_area)) return;
    if (!g_server || !g_qr_ok) {
        /* no code while nothing is listening: scanning it would not work */
        box_round(dc, &rc_qr_area, S_(8), P.bg, P.border);
        draw_text(dc, L"No code", &rc_qr_area, f_body, P.muted, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        return;
    }
    int total = g_qr.size + 8; /* four modules of quiet zone on each side */
    int area = rc_qr_area.right - rc_qr_area.left;
    int mod = area / total;
    if (mod < 1) mod = 1;
    int tile = total * mod;
    int x0 = rc_qr_area.left + (area - tile) / 2, y0 = rc_qr_area.top + (area - tile) / 2;
    RECT t = {x0, y0, x0 + tile, y0 + tile};
    fill_round(dc, &t, S_(8), RGB(255, 255, 255));
    HBRUSH dark = CreateSolidBrush(RGB(0x0F, 0x17, 0x2A));
    for (int y = 0; y < g_qr.size; y++) {
        int x = 0;
        while (x < g_qr.size) {
            if (!rc_qr_dark(&g_qr, x, y)) {
                x++;
                continue;
            }
            int run = x;
            while (run < g_qr.size && rc_qr_dark(&g_qr, run, y)) run++;
            RECT m = {x0 + (x + 4) * mod, y0 + (y + 4) * mod, x0 + (run + 4) * mod, y0 + (y + 5) * mod};
            FillRect(dc, &m, dark);
            x = run;
        }
    }
    DeleteObject(dark);
}

static void paint_status(HDC dc)
{
    const UINT one = DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS;
    if (visible(&rc_head)) {
        RECT hr = rc_head;
        if (!g_server) hr.right = g_rc[C_RETRY].left - S_(8);
        COLORREF col = !g_server ? P.error : g_clients ? P.accent : P.text;
        draw_text(dc, g_head, &hr, f_head, col, one);
    }
    if (!g_server) paint_button(dc, C_RETRY, L"Retry", 0, P.bg);
    if (visible(&rc_peer)) draw_text(dc, g_peer, &rc_peer, f_small, P.muted, one);
    if (visible(&rc_stream)) draw_text(dc, g_stream, &rc_stream, f_small, P.muted, one);
    if (visible(&rc_error))
        draw_text(dc, g_error, &rc_error, f_small, P.error, DT_WORDBREAK | DT_LEFT | DT_END_ELLIPSIS | DT_EDITCONTROL);
}

static void paint(HDC dc)
{
    fill_rect(dc, &g_paint, P.bg);
    paint_header(dc);

    if (visible(&rc_card)) {
        /* the card is drawn whole when any part of it changes */
        box_round(dc, &rc_card, S_(12), P.surface, P.border);
        paint_qr(dc);
        HFONT mono = text_width(dc, g_base, f_mono) <= rc_addr.right - rc_addr.left ? f_mono : f_mono_small;
        draw_text(dc, g_base, &rc_addr, mono, P.text, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
        int copied = g_copied_at && GetTickCount() - g_copied_at < COPIED_MS;
        paint_button(dc, C_COPY, copied ? L"Copied" : L"Copy link", 0, P.surface);
    }

    if (visible(&rc_lbl_net)) draw_text(dc, L"Network", &rc_lbl_net, f_label, P.muted, DT_SINGLELINE | DT_VCENTER);
    WCHAR text[300];
    network_label(g_net_sel, text, 300);
    paint_selector(dc, C_NETWORK, text);
    paint_status(dc);
    paint_switch(dc, C_AUTOSTART, L"Start with Windows", g_autostart);
    paint_switch(dc, C_HIDE, L"Hide when a device connects", S.hide_on_connect);
    if (visible(&rc_hint)) {
        const WCHAR *hint = L"Scan the code with a phone or tablet on the same network.";
        const UINT flags = DT_WORDBREAK | DT_LEFT | DT_EDITCONTROL;
        RECT fr = rc_hint;
        HGDIOBJ old = SelectObject(dc, f_small);
        DrawTextW(dc, hint, -1, &fr, flags | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(dc, old);
        int h = fr.bottom - fr.top, room = rc_hint.bottom - rc_hint.top;
        if (h > room) h = room;
        fr = rc_hint;
        fr.top += (room - h) / 2;
        draw_text(dc, hint, &fr, f_small, P.muted, flags);
    }
}

static void on_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    int w = client.right, h = client.bottom;
    if (w > 0 && h > 0) {
        HDC mdc = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
        HGDIOBJ old = SelectObject(mdc, bmp);
        g_paint = ps.rcPaint;
        IntersectClipRect(mdc, g_paint.left, g_paint.top, g_paint.right, g_paint.bottom);
        paint(mdc);
        BitBlt(dc, g_paint.left, g_paint.top, g_paint.right - g_paint.left, g_paint.bottom - g_paint.top, mdc,
               g_paint.left, g_paint.top, SRCCOPY);
        SelectObject(mdc, old);
        DeleteObject(bmp);
        DeleteDC(mdc);
    }
    EndPaint(hwnd, &ps);
}

/* WM_PRINTCLIENT: the whole window into a given DC (PrintWindow, previews). */
static void on_print(HDC dc)
{
    GetClientRect(g_hwnd, &g_paint);
    paint(dc);
}

static void invalidate(const RECT *r)
{
    if (g_hwnd) InvalidateRect(g_hwnd, r, FALSE);
}

static void invalidate_control(int c)
{
    if (c < 0 || c >= C_COUNT) return;
    RECT r = g_rc[c];
    InflateRect(&r, S_(4), S_(4)); /* the focus ring */
    invalidate(&r);
}

/* ------------------------------------------------------------------------ */
/* Join address and server                                                  */
/* ------------------------------------------------------------------------ */

static void update_address(void)
{
    char link[160];
    const char *ip = g_net_sel >= 0 && g_net_sel < g_net_count ? g_nets[g_net_sel].ip : "127.0.0.1";
    snprintf(link, sizeof link, "http://%s:%d/", ip, S.port);
    if (strcmp(link, g_link) == 0 && g_qr_ok) return;
    strcpy(g_link, link);
    swprintf(g_base, 96, L"http://%hs:%d", ip, S.port);
    g_qr_ok = rc_qr_encode((const unsigned char *)link, strlen(link), &g_qr);
    invalidate(&rc_card);
}

static int pick_network(void)
{
    if (!S.iface_ip[0] && !S.iface_name[0]) return 0;
    for (int i = 0; i < g_net_count; i++)
        if (strcmp(g_nets[i].ip, S.iface_ip) == 0 && strcmp(g_nets[i].name, S.iface_name) == 0) return i;
    for (int i = 0; i < g_net_count; i++) /* the address changed (DHCP) */
        if (S.iface_name[0] && strcmp(g_nets[i].name, S.iface_name) == 0) return i;
    for (int i = 0; i < g_net_count; i++) /* the adapter was renamed */
        if (S.iface_ip[0] && strcmp(g_nets[i].ip, S.iface_ip) == 0) return i;
    return 0; /* the default route; the choice is kept for when it returns */
}

static void scan_networks(int force)
{
    rc_netif list[MAX_NETS];
    memset(list, 0, sizeof list);
    int n = rc_netif_list(list, MAX_NETS);
    if (n < 0) n = 0;
    if (!force && n == g_net_count && memcmp(list, g_nets, (size_t)n * sizeof list[0]) == 0) return;
    memcpy(g_nets, list, (size_t)n * sizeof list[0]);
    g_net_count = n;
    g_net_sel = n ? pick_network() : -1;
    update_address();
    invalidate(&g_rc[C_NETWORK]);
}

static void start_server(void)
{
    char host[256];
    if (g_server) return;
    g_server_err[0] = 0;
    if (!g_pipe) {
        snprintf(g_server_err, sizeof g_server_err, "The screen capture could not be set up.");
    } else {
        rc_host_name(host, sizeof host);
        g_host = rc_pipeline_host(g_pipe);
        g_server = rc_server_start(S.port, host, &g_host, g_server_err, sizeof g_server_err);
        if (g_server) rc_pipeline_attach(g_pipe, g_server);
        else if (!g_server_err[0])
            snprintf(g_server_err, sizeof g_server_err, "Port %d could not be opened.", S.port);
    }
    invalidate(NULL);
}

/* Detach first, so the pipeline stops handing frames to the server. */
static void shutdown_all(void)
{
    if (g_server) {
        rc_pipeline_attach(g_pipe, NULL);
        rc_server_stop(g_server);
        g_server = NULL;
    }
    if (g_pipe) {
        rc_pipeline_free(g_pipe);
        g_pipe = NULL;
    }
}

/* ------------------------------------------------------------------------ */
/* Tray icon                                                                */
/* ------------------------------------------------------------------------ */

static void tray_text(WCHAR *out, size_t cap)
{
    if (!g_server) swprintf(out, cap, L"%s: not running", RC_APP_NAME_W);
    else if (g_clients == 0) swprintf(out, cap, L"%s: waiting for a device", RC_APP_NAME_W);
    else swprintf(out, cap, L"%s: %d %s connected", RC_APP_NAME_W, g_clients, g_clients == 1 ? L"device" : L"devices");
}

static void tray_add(void)
{
    if (g_tray.hIcon) DestroyIcon(g_tray.hIcon);
    memset(&g_tray, 0, sizeof g_tray);
    g_tray.cbSize = sizeof g_tray;
    g_tray.hWnd = g_hwnd;
    g_tray.uID = TRAY_ID;
    g_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    g_tray.uCallbackMessage = WM_APP_TRAY;
    g_tray.hIcon = load_app_icon(SM_CXSMICON, SM_CYSMICON);
    tray_text(g_tray.szTip, sizeof g_tray.szTip / sizeof(WCHAR));
    g_tray_ok = Shell_NotifyIconW(NIM_ADD, &g_tray) != 0;
    g_tray.uVersion = NOTIFYICON_VERSION_4;
    if (g_tray_ok) Shell_NotifyIconW(NIM_SETVERSION, &g_tray);
}

static void tray_update(void)
{
    WCHAR tip[128];
    if (!g_tray_ok) return;
    tray_text(tip, 128);
    if (wcscmp(tip, g_tray.szTip) == 0) return;
    wcscpy(g_tray.szTip, tip);
    Shell_NotifyIconW(NIM_MODIFY, &g_tray);
}

static void tray_remove(void)
{
    if (g_tray_ok) Shell_NotifyIconW(NIM_DELETE, &g_tray);
    g_tray_ok = 0;
    if (g_tray.hIcon) DestroyIcon(g_tray.hIcon);
    g_tray.hIcon = NULL;
}

static void show_window(void)
{
    ShowWindow(g_hwnd, IsIconic(g_hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_hwnd);
}

/* ------------------------------------------------------------------------ */
/* Status (the timer)                                                       */
/* ------------------------------------------------------------------------ */

/* "NVIDIA H.264 Encoder MFT" reads better as "NVIDIA H.264". */
static void short_encoder(const char *name, WCHAR *out, size_t cap)
{
    util_utf8_to_wbuf(name, out, cap);
    static const WCHAR *const tails[] = {L" Encoder MFT", L" MFT", L" Encoder"};
    for (size_t i = 0; i < sizeof tails / sizeof tails[0]; i++) {
        size_t n = wcslen(out), t = wcslen(tails[i]);
        if (n > t && _wcsicmp(out + n - t, tails[i]) == 0) out[n - t] = 0;
    }
}

static void format_mbps(double kbps, WCHAR *out, size_t cap)
{
    swprintf(out, cap, kbps >= 9950.0 ? L"%.0f Mbps" : L"%.1f Mbps", kbps / 1000.0);
}

static void set_line(WCHAR *line, size_t cap, const WCHAR *value, const RECT *r)
{
    if (wcscmp(line, value) == 0) return;
    wcsncpy(line, value, cap - 1);
    line[cap - 1] = 0;
    invalidate(r);
}

static void update_status(void)
{
    rc_server_info info;
    rc_pipeline_status st;
    memset(&info, 0, sizeof info);
    memset(&st, 0, sizeof st);
    if (g_server) rc_server_get_info(g_server, &info);
    if (g_pipe) rc_pipeline_status_get(g_pipe, &st);

    g_clients = info.clients;
    if (g_clients != g_prev_clients) {
        if (g_prev_clients == 0 && g_clients > 0 && S.hide_on_connect && g_tray_ok && IsWindowVisible(g_hwnd) &&
            IsWindowEnabled(g_hwnd) && g_open < 0)
            ShowWindow(g_hwnd, SW_HIDE);
        g_prev_clients = g_clients;
        invalidate(&rc_head);
    }
    tray_update();

    WCHAR head[64], peer[200], stream[220], error[300], enc[96], rate[24];
    peer[0] = stream[0] = error[0] = 0;
    if (!g_server) {
        swprintf(head, 64, L"Not running");
        util_utf8_to_wbuf(g_server_err, error, 300);
    } else {
        if (g_clients == 0) swprintf(head, 64, L"Waiting for a device");
        else swprintf(head, 64, L"%d %s connected", g_clients, g_clients == 1 ? L"device" : L"devices");
        if (g_clients > 0 && info.peer[0]) {
            WCHAR addr[64];
            util_utf8_to_wbuf(info.peer, addr, 64);
            format_mbps(info.kbps, rate, 24);
            swprintf(peer, 200, L"Latest: %s  \x00B7  sending %.0f fps, %s", addr, info.fps, rate);
        } else {
            swprintf(peer, 200, L"Screen capture starts when a device connects.");
        }
        if (st.running && st.width > 0) {
            short_encoder(st.encoder, enc, 96);
            format_mbps((double)st.kbps, rate, 24);
            swprintf(stream, 220, L"%dx%d %d fps %s, %s", st.width, st.height, st.fps, rate, enc);
        }
        util_utf8_to_wbuf(st.error, error, 300);
    }
    set_line(g_head, 64, head, &rc_head);
    set_line(g_peer, 200, peer, &rc_peer);
    set_line(g_stream, 220, stream, &rc_stream);
    set_line(g_error, 300, error, &rc_error);
}

static void on_tick(void)
{
    g_ticks++;
    if (g_ticks % STATUS_TICKS == 0) update_status();
    if (g_copied_at && GetTickCount() - g_copied_at >= COPIED_MS) {
        g_copied_at = 0;
        invalidate(&g_rc[C_COPY]);
    }
    if (g_ticks % NET_SCAN_TICKS == 0) scan_networks(0);
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

/* Copies the link the code holds. */
static void copy_link(void)
{
    WCHAR link[160];
    util_utf8_to_wbuf(g_link, link, 160);
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    size_t bytes = (wcslen(link) + 1) * sizeof(WCHAR);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        void *p = GlobalLock(mem);
        if (p) {
            memcpy(p, link, bytes);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    g_copied_at = GetTickCount();
    if (!g_copied_at) g_copied_at = 1;
    invalidate(&g_rc[C_COPY]);
}

static void toggle_autostart(void)
{
    if (autostart_enabled()) {
        autostart_remove();
    } else {
        WCHAR exe[RC_PATH_MAX];
        inst_preferred_exe(exe, RC_PATH_MAX);
        autostart_set(exe);
    }
    g_autostart = autostart_enabled();
    invalidate_control(C_AUTOSTART);
}

/* Opens a popup list under control c and returns the chosen command (0 for none). */
static int popup_under(int c, HMENU m, int right_align)
{
    RECT r = g_rc[c];
    POINT pt = {right_align ? r.right : r.left, r.bottom + S_(4)};
    ClientToScreen(g_hwnd, &pt);
    RECT ex = r;
    MapWindowPoints(g_hwnd, NULL, (POINT *)&ex, 2);
    TPMPARAMS tp;
    tp.cbSize = sizeof tp;
    tp.rcExclude = ex;
    g_open = c;
    invalidate_control(c);
    UpdateWindow(g_hwnd);
    int cmd = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_VERTICAL | (right_align ? TPM_RIGHTALIGN : TPM_LEFTALIGN),
                                    pt.x, pt.y, g_hwnd, &tp);
    g_open = -1;
    invalidate_control(c);
    /* The click that closed the list on this very control must not open it again. */
    POINT cur;
    GetCursorPos(&cur);
    ScreenToClient(g_hwnd, &cur);
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) && PtInRect(&r, cur)) g_ignore_click = c;
    return cmd;
}

static void choose_network(void)
{
    scan_networks(0);
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < g_net_count; i++) {
        WCHAR label[300];
        network_label(i, label, 300);
        AppendMenuW(m, MF_STRING | (i == g_net_sel ? MF_CHECKED : 0), (UINT_PTR)(IDM_LIST_FIRST + i), label);
    }
    if (!g_net_count) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"No network");
    int cmd = popup_under(C_NETWORK, m, 0);
    DestroyMenu(m);
    int i = cmd - IDM_LIST_FIRST;
    if (cmd < IDM_LIST_FIRST || i >= g_net_count) return;
    g_net_sel = i;
    snprintf(S.iface_ip, sizeof S.iface_ip, "%s", g_nets[i].ip);
    snprintf(S.iface_name, sizeof S.iface_name, "%s", g_nets[i].name);
    settings_save(&S);
    update_address();
    invalidate(&g_rc[C_NETWORK]);
}

static HRESULT CALLBACK about_cb(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LONG_PTR data)
{
    (void)wp;
    (void)data;
    if (msg == TDN_HYPERLINK_CLICKED) ShellExecuteW(hwnd, L"open", (const WCHAR *)lp, NULL, NULL, SW_SHOWNORMAL);
    return S_OK;
}

static void show_about(void)
{
    TASKDIALOGCONFIG tc;
    memset(&tc, 0, sizeof tc);
    tc.cbSize = sizeof tc;
    tc.hwndParent = g_hwnd;
    tc.hInstance = g_inst;
    tc.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.pszWindowTitle = L"About " RC_APP_NAME_W;
    tc.pszMainIcon = MAKEINTRESOURCEW(IDI_APP);
    tc.pszMainInstruction = RC_APP_NAME_W L" " VERSION_W;
    tc.pszContent = L"Control your PC from a phone or tablet browser.\n\n"
                    L"Copyright (C) 2026 Dogukan Sahil and " RC_APP_NAME_W L" contributors\n"
                    L"Free software under the GNU General Public License, version 3 (GPL-3.0-only).\n\n"
                    L"<a href=\"" URL_W L"\">" URL_W L"</a>";
    tc.dwCommonButtons = TDCBF_OK_BUTTON;
    tc.pfCallback = about_cb;
    TaskDialogIndirect(&tc, NULL, NULL, NULL);
}

static void do_install(void)
{
    if (!inst_interactive_install(g_hwnd)) return;
    /* Hand over: this copy closes (freeing the port and the single
     * instance mutex) and the installed one starts. */
    WCHAR exe[RC_PATH_MAX];
    inst_installed_exe(exe, RC_PATH_MAX);
    autostart_refresh(exe);
    g_launch_installed = 1;
    DestroyWindow(g_hwnd);
}

static void do_uninstall(void)
{
    int running_installed = inst_running_installed();
    if (!inst_interactive_uninstall(g_hwnd)) return;
    /* The uninstaller closes the installed copy itself; a portable copy
     * keeps running. */
    if (running_installed && IsWindow(g_hwnd)) DestroyWindow(g_hwnd);
}

static void show_menu(void)
{
    HMENU m = CreatePopupMenu();
    if (inst_is_installed()) AppendMenuW(m, MF_STRING, IDM_UNINSTALL, L"Uninstall " RC_APP_NAME_W);
    else AppendMenuW(m, MF_STRING, IDM_INSTALL, L"Install " RC_APP_NAME_W L" on This PC");
    AppendMenuW(m, MF_STRING, IDM_WEBSITE, L"Open project page");
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"About " RC_APP_NAME_W);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_QUIT, L"Quit");
    int cmd = popup_under(C_MENU, m, 1);
    DestroyMenu(m);
    switch (cmd) {
    case IDM_INSTALL: do_install(); break;
    case IDM_UNINSTALL: do_uninstall(); break;
    case IDM_WEBSITE: ShellExecuteW(g_hwnd, L"open", URL_W, NULL, NULL, SW_SHOWNORMAL); break;
    case IDM_ABOUT: show_about(); break;
    case IDM_QUIT: DestroyWindow(g_hwnd); break;
    default: break;
    }
}

static void tray_menu(int x, int y)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_SHOW, L"Show");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_QUIT, L"Quit");
    SetMenuDefaultItem(m, IDM_SHOW, FALSE);
    SetForegroundWindow(g_hwnd); /* so that a click elsewhere closes the menu */
    int cmd = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, g_hwnd, NULL);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (cmd == IDM_SHOW) show_window();
    else if (cmd == IDM_QUIT) DestroyWindow(g_hwnd);
}

static void activate(int c)
{
    switch (c) {
    case C_MENU: show_menu(); break;
    case C_NETWORK: choose_network(); break;
    case C_COPY: copy_link(); break;
    case C_AUTOSTART: toggle_autostart(); break;
    case C_HIDE:
        S.hide_on_connect = !S.hide_on_connect;
        settings_save(&S);
        invalidate_control(C_HIDE);
        break;
    case C_RETRY:
        start_server();
        if (g_focus == C_RETRY && g_server) g_focus = C_COPY;
        update_status();
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------------ */
/* Input                                                                    */
/* ------------------------------------------------------------------------ */

static int hit_test(int x, int y)
{
    POINT pt = {x, y};
    for (int c = 0; c < C_COUNT; c++)
        if (control_enabled(c) && PtInRect(&g_rc[c], pt)) return c;
    return -1;
}

static void set_hot(int c)
{
    if (c == g_hot) return;
    invalidate_control(g_hot);
    g_hot = c;
    invalidate_control(g_hot);
}

static void move_focus(int dir)
{
    int c = g_focus;
    for (int i = 0; i < C_COUNT; i++) {
        c = c < 0 ? (dir > 0 ? 0 : C_COUNT - 1) : (c + dir + C_COUNT) % C_COUNT;
        if (control_enabled(c)) break;
    }
    invalidate_control(g_focus);
    g_focus = c;
    g_focus_visible = 1;
    invalidate_control(g_focus);
}

static void on_key(WPARAM vk, LPARAM lp)
{
    int repeat = (lp & (1 << 30)) != 0;
    if (vk == VK_TAB) {
        move_focus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
    } else if ((vk == VK_RETURN || vk == VK_SPACE) && !repeat) {
        if (g_focus >= 0 && control_enabled(g_focus)) activate(g_focus);
    } else if (vk == 'C' && GetKeyState(VK_CONTROL) < 0 && !repeat) {
        copy_link();
    } else if ((vk == VK_DOWN || vk == VK_F4) && g_focus == C_NETWORK && !repeat) {
        activate(g_focus);
    }
}

/* ------------------------------------------------------------------------ */
/* Window procedure                                                         */
/* ------------------------------------------------------------------------ */

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_msg_taskbar_created && msg != 0) { /* Explorer restarted */
        tray_add();
        return 0;
    }
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_dpi = (int)GetDpiForWindow(hwnd);
        apply_theme();
        dpi_changed();
        SetTimer(hwnd, TIMER_TICK, TICK_MS, NULL);
        return 0;
    case WM_PAINT: on_paint(hwnd); return 0;
    case WM_PRINTCLIENT: on_print((HDC)wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        if (wp == TIMER_TICK) on_tick();
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        dpi_changed();
        const RECT *s = (const RECT *)lp;
        int w, h;
        window_size_for_dpi(g_dpi, &w, &h);
        SetWindowPos(hwnd, NULL, s->left, s->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        invalidate(NULL);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && wcscmp((const WCHAR *)lp, L"ImmersiveColorSet") == 0) {
            int dark = system_prefers_dark();
            if (dark != g_dark) {
                g_dark = dark;
                apply_theme();
            }
        }
        return 0;
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&t);
            g_tracking = 1;
        }
        set_hot(hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = 0;
        set_hot(-1);
        return 0;
    case WM_LBUTTONDOWN: {
        int c = hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (g_focus_visible) {
            g_focus_visible = 0;
            invalidate_control(g_focus);
        }
        if (c < 0) return 0;
        if (g_ignore_click == c) {
            g_ignore_click = -1;
            return 0;
        }
        g_ignore_click = -1;
        g_focus = c;
        if (c == C_MENU || c == C_NETWORK) { /* lists open on press */
            activate(c);
            return 0;
        }
        g_pressed = c;
        SetCapture(hwnd);
        invalidate_control(c);
        return 0;
    }
    case WM_LBUTTONUP: {
        int c = g_pressed;
        g_ignore_click = -1;
        if (c < 0) return 0;
        g_pressed = -1;
        ReleaseCapture();
        invalidate_control(c);
        if (hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)) == c) activate(c);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_pressed >= 0) {
            invalidate_control(g_pressed);
            g_pressed = -1;
        }
        return 0;
    case WM_KEYDOWN: on_key(wp, lp); return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: invalidate_control(g_focus); return 0;
    case WM_APP_TRAY:
        switch (LOWORD(lp)) {
        case NIN_SELECT:
        case NIN_KEYSELECT: show_window(); break;
        case WM_CONTEXTMENU: tray_menu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp)); break;
        default: break;
        }
        return 0;
    case RC_WM_SHOW_APP: show_window(); return 0;
    case RC_WM_QUIT_APP: DestroyWindow(hwnd); return 0;
    case WM_CLOSE:
        /* keep serving from the notification area; "Quit" really exits */
        if (g_tray_ok) ShowWindow(hwnd, SW_HIDE);
        else DestroyWindow(hwnd);
        return 0;
    case WM_ENDSESSION:
        if (wp) shutdown_all(); /* releases any key or button a page holds */
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_TICK);
        tray_remove();
        shutdown_all();
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------------ */
/* Start-up                                                                 */
/* ------------------------------------------------------------------------ */

static int has_flag(int argc, WCHAR **argv, const WCHAR *flag)
{
    for (int i = 1; i < argc; i++)
        if (CompareStringOrdinal(argv[i], -1, flag, -1, TRUE) == CSTR_EQUAL) return 1;
    return 0;
}

/* A second start brings the running window forward and ends. */
static void forward_to_running(int minimized)
{
    HWND w = FindWindowW(RC_WINDOW_CLASS, NULL);
    if (!w || minimized) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    AllowSetForegroundWindow(pid);
    PostMessageW(w, RC_WM_SHOW_APP, 0, 0);
}

static void center_on_monitor(HWND hwnd)
{
    RECT wr;
    GetWindowRect(hwnd, &wr);
    MONITORINFO mi = {sizeof mi};
    POINT pt;
    GetCursorPos(&pt);
    if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2;
    int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - h) / 2;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
    SetWindowPos(hwnd, NULL, x, y, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
}

int WINAPI wWinMain(_In_ HINSTANCE inst, _In_opt_ HINSTANCE prev, _In_ PWSTR cmdline, _In_ int show)
{
    (void)prev;
    (void)cmdline;
    g_inst = inst;
    SetCurrentProcessExplicitAppUserModelID(RC_APP_ID);

    int argc = 0;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int exit_code = 0;
    if (argv && inst_handle_command_line(argc, argv, &exit_code)) {
        LocalFree(argv);
        return exit_code;
    }
    int portable = argv && has_flag(argc, argv, L"--portable");
    int minimized = argv && has_flag(argc, argv, L"--minimized");
    if (argv) LocalFree(argv);

    HANDLE mutex = CreateMutexW(NULL, FALSE, INSTANCE_MUTEX);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        forward_to_running(minimized);
        CloseHandle(mutex);
        return 0;
    }

    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    settings_load(&S);
    WCHAR exe[RC_PATH_MAX];
    inst_preferred_exe(exe, RC_PATH_MAX);
    autostart_refresh(exe);

    if (!portable && !minimized && inst_startup_offer(&S)) {
        if (mutex) CloseHandle(mutex);
        inst_launch_installed(NULL);
        if (SUCCEEDED(com)) CoUninitialize();
        return 0;
    }

    g_autostart = autostart_enabled();
    g_dark = system_prefers_dark();
    g_msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = RC_WINDOW_CLASS;
    RegisterClassExW(&wc);

    int w, h;
    window_size_for_dpi((int)GetDpiForSystem(), &w, &h);
    HWND hwnd = CreateWindowExW(0, RC_WINDOW_CLASS, RC_APP_NAME_W, WINDOW_STYLE, CW_USEDEFAULT, CW_USEDEFAULT, w, h,
                                NULL, NULL, inst, NULL);
    if (!hwnd) return 1;
    window_size_for_dpi(g_dpi, &w, &h); /* the window may sit on a monitor with another DPI */
    SetWindowPos(hwnd, NULL, 0, 0, w, h, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    center_on_monitor(hwnd);

    g_pipe = rc_pipeline_new();
    scan_networks(1);
    start_server();
    tray_add();
    update_status();

    if (!minimized) {
        ShowWindow(hwnd, show);
        UpdateWindow(hwnd);
    } else if (!g_tray_ok) {
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    free_fonts();
    if (g_logo) DeleteObject(g_logo);
    if (mutex) CloseHandle(mutex);
    if (g_launch_installed) inst_launch_installed(NULL);
    if (SUCCEEDED(com)) CoUninitialize();
    return (int)msg.wParam;
}
