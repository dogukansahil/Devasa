/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * SendInput injection (adapted from the author's DONC inject.c and its HID
 * key table).
 */
#include "inject.h"

#include <stdlib.h>
#include <string.h>

#include "core/hid_keys.h"
#include "core/proto.h"

#define EXT RC_KEY_EXT
#define VKF RC_KEY_VK
#define TEXT_INPUTS (RC_IN_TEXT_MAX * 2 + 8)

static uint16_t s_map[HID_KEY_COUNT];
static INIT_ONCE s_map_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK build_map(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    static const uint8_t letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
    int i;
    (void)once;
    (void)param;
    (void)ctx;
    for (i = 0; i < 26; i++) s_map[HID_KEY_A + i] = letters[i];
    for (i = 0; i < 9; i++) s_map[HID_KEY_1 + i] = (uint16_t)(0x02 + i);
    s_map[HID_KEY_0] = 0x0B;
    s_map[HID_KEY_RETURN] = 0x1C;
    s_map[HID_KEY_ESCAPE] = 0x01;
    s_map[HID_KEY_BACKSPACE] = 0x0E;
    s_map[HID_KEY_TAB] = 0x0F;
    s_map[HID_KEY_SPACE] = 0x39;
    s_map[HID_KEY_MINUS] = 0x0C;
    s_map[HID_KEY_EQUALS] = 0x0D;
    s_map[HID_KEY_LEFTBRACKET] = 0x1A;
    s_map[HID_KEY_RIGHTBRACKET] = 0x1B;
    s_map[HID_KEY_BACKSLASH] = 0x2B;
    s_map[HID_KEY_NONUSHASH] = 0x2B;
    s_map[HID_KEY_SEMICOLON] = 0x27;
    s_map[HID_KEY_APOSTROPHE] = 0x28;
    s_map[HID_KEY_GRAVE] = 0x29;
    s_map[HID_KEY_COMMA] = 0x33;
    s_map[HID_KEY_PERIOD] = 0x34;
    s_map[HID_KEY_SLASH] = 0x35;
    s_map[HID_KEY_CAPSLOCK] = 0x3A;
    for (i = 0; i < 10; i++) s_map[HID_KEY_F1 + i] = (uint16_t)(0x3B + i);
    s_map[HID_KEY_F11] = 0x57;
    s_map[HID_KEY_F12] = 0x58;
    for (i = 0; i < 11; i++) s_map[HID_KEY_F13 + i] = (uint16_t)(0x64 + i);
    s_map[HID_KEY_F24] = 0x76;
    s_map[HID_KEY_PRINTSCREEN] = VKF | VK_SNAPSHOT;
    s_map[HID_KEY_SCROLLLOCK] = 0x46;
    s_map[HID_KEY_PAUSE] = VKF | VK_PAUSE;
    s_map[HID_KEY_INSERT] = EXT | 0x52;
    s_map[HID_KEY_HOME] = EXT | 0x47;
    s_map[HID_KEY_PAGEUP] = EXT | 0x49;
    s_map[HID_KEY_DELETE] = EXT | 0x53;
    s_map[HID_KEY_END] = EXT | 0x4F;
    s_map[HID_KEY_PAGEDOWN] = EXT | 0x51;
    s_map[HID_KEY_RIGHT] = EXT | 0x4D;
    s_map[HID_KEY_LEFT] = EXT | 0x4B;
    s_map[HID_KEY_DOWN] = EXT | 0x50;
    s_map[HID_KEY_UP] = EXT | 0x48;
    s_map[HID_KEY_NUMLOCKCLEAR] = VKF | VK_NUMLOCK;
    s_map[HID_KEY_KP_DIVIDE] = EXT | 0x35;
    s_map[HID_KEY_KP_MULTIPLY] = 0x37;
    s_map[HID_KEY_KP_MINUS] = 0x4A;
    s_map[HID_KEY_KP_PLUS] = 0x4E;
    s_map[HID_KEY_KP_ENTER] = EXT | 0x1C;
    s_map[HID_KEY_KP_1] = 0x4F;
    s_map[HID_KEY_KP_2] = 0x50;
    s_map[HID_KEY_KP_3] = 0x51;
    s_map[HID_KEY_KP_4] = 0x4B;
    s_map[HID_KEY_KP_5] = 0x4C;
    s_map[HID_KEY_KP_6] = 0x4D;
    s_map[HID_KEY_KP_7] = 0x47;
    s_map[HID_KEY_KP_8] = 0x48;
    s_map[HID_KEY_KP_9] = 0x49;
    s_map[HID_KEY_KP_0] = 0x52;
    s_map[HID_KEY_KP_PERIOD] = 0x53;
    s_map[HID_KEY_KP_EQUALS] = 0x59;
    s_map[HID_KEY_KP_COMMA] = 0x7E;
    s_map[HID_KEY_NONUSBACKSLASH] = 0x56;
    s_map[HID_KEY_APPLICATION] = EXT | 0x5D;
    s_map[HID_KEY_MENU] = EXT | 0x5D;
    s_map[HID_KEY_INTERNATIONAL1] = 0x73;
    s_map[HID_KEY_INTERNATIONAL2] = 0x70;
    s_map[HID_KEY_INTERNATIONAL3] = 0x7D;
    s_map[HID_KEY_INTERNATIONAL4] = 0x79;
    s_map[HID_KEY_INTERNATIONAL5] = 0x7B;
    s_map[HID_KEY_LANG1] = EXT | 0x72;
    s_map[HID_KEY_LANG2] = EXT | 0x71;
    s_map[HID_KEY_LCTRL] = 0x1D;
    s_map[HID_KEY_LSHIFT] = 0x2A;
    s_map[HID_KEY_LALT] = 0x38;
    s_map[HID_KEY_LGUI] = EXT | 0x5B;
    s_map[HID_KEY_RCTRL] = EXT | 0x1D;
    s_map[HID_KEY_RSHIFT] = 0x36;
    s_map[HID_KEY_RALT] = EXT | 0x38;
    s_map[HID_KEY_RGUI] = EXT | 0x5C;
    s_map[HID_KEY_MUTE] = VKF | VK_VOLUME_MUTE;
    s_map[HID_KEY_AUDIOMUTE] = VKF | VK_VOLUME_MUTE;
    s_map[HID_KEY_VOLUMEUP] = VKF | VK_VOLUME_UP;
    s_map[HID_KEY_VOLUMEDOWN] = VKF | VK_VOLUME_DOWN;
    s_map[HID_KEY_AUDIONEXT] = VKF | VK_MEDIA_NEXT_TRACK;
    s_map[HID_KEY_AUDIOPREV] = VKF | VK_MEDIA_PREV_TRACK;
    s_map[HID_KEY_AUDIOSTOP] = VKF | VK_MEDIA_STOP;
    s_map[HID_KEY_AUDIOPLAY] = VKF | VK_MEDIA_PLAY_PAUSE;
    s_map[HID_KEY_MEDIASELECT] = VKF | VK_LAUNCH_MEDIA_SELECT;
    s_map[HID_KEY_MAIL] = VKF | VK_LAUNCH_MAIL;
    s_map[HID_KEY_CALCULATOR] = VKF | VK_LAUNCH_APP2;
    s_map[HID_KEY_COMPUTER] = VKF | VK_LAUNCH_APP1;
    s_map[HID_KEY_WWW] = VKF | VK_BROWSER_HOME;
    s_map[HID_KEY_AC_HOME] = VKF | VK_BROWSER_HOME;
    s_map[HID_KEY_AC_SEARCH] = VKF | VK_BROWSER_SEARCH;
    s_map[HID_KEY_AC_BACK] = VKF | VK_BROWSER_BACK;
    s_map[HID_KEY_AC_FORWARD] = VKF | VK_BROWSER_FORWARD;
    s_map[HID_KEY_AC_STOP] = VKF | VK_BROWSER_STOP;
    s_map[HID_KEY_AC_REFRESH] = VKF | VK_BROWSER_REFRESH;
    s_map[HID_KEY_AC_BOOKMARKS] = VKF | VK_BROWSER_FAVORITES;
    s_map[HID_KEY_SLEEP] = VKF | VK_SLEEP;
    s_map[HID_KEY_HELP] = VKF | VK_HELP;
    s_map[HID_KEY_SELECT] = VKF | VK_SELECT;
    s_map[HID_KEY_EXECUTE] = VKF | VK_EXECUTE;
    s_map[HID_KEY_CLEAR] = VKF | VK_CLEAR;
    return TRUE;
}

static void ensure_map(void) { InitOnceExecuteOnce(&s_map_once, build_map, NULL, NULL); }

unsigned rc_hid_to_key(int hid) {
    ensure_map();
    if (hid <= 0 || hid >= HID_KEY_COUNT) return 0;
    return s_map[hid];
}

void rc_pixel_to_absolute(int px, int py, int vx, int vy, int vw, int vh, LONG *dx, LONG *dy) {
    /* The centre of the pixel: whether Windows maps back with
     * floor(d * w / 65536) or round(d * (w - 1) / 65535), it lands on px. */
    int64_t ax, ay;
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    if (px < vx) px = vx;
    if (py < vy) py = vy;
    if (px > vx + vw - 1) px = vx + vw - 1;
    if (py > vy + vh - 1) py = vy + vh - 1;
    ax = ((int64_t)(px - vx) * 65536 + 32768) / vw;
    ay = ((int64_t)(py - vy) * 65536 + 32768) / vh;
    *dx = (LONG)(ax > 65535 ? 65535 : ax);
    *dy = (LONG)(ay > 65535 ? 65535 : ay);
}

void rc_norm_to_pixel(int nx, int ny, int ax, int ay, int aw, int ah, int *px, int *py) {
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > 65535) nx = 65535;
    if (ny > 65535) ny = 65535;
    if (aw < 1) aw = 1;
    if (ah < 1) ah = 1;
    *px = ax + (int)(((int64_t)nx * (aw - 1) + 32767) / 65535);
    *py = ay + (int)(((int64_t)ny * (ah - 1) + 32767) / 65535);
}

size_t rc_utf8_to_utf16(const char *str, size_t n, uint16_t *out, size_t cap) {
    const unsigned char *s = (const unsigned char *)str;
    size_t i = 0, o = 0;
    while (i < n && o < cap) {
        uint32_t c = s[i], cp = 0xFFFD;
        size_t len = 1, k;
        uint32_t min = 0;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1F;
            min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0F;
            min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07;
            min = 0x10000;
        } else {
            len = 0; /* stray continuation or invalid lead byte */
        }
        if (len > 1) {
            int ok = i + len <= n;
            for (k = 1; ok && k < len; k++) {
                if ((s[i + k] & 0xC0) != 0x80) ok = 0;
                else cp = (cp << 6) | (s[i + k] & 0x3F);
            }
            if (!ok || cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                cp = 0xFFFD;
                len = 1;
            }
        } else if (len == 0) {
            cp = 0xFFFD;
            len = 1;
        }
        i += len;
        if (cp >= 0x10000) {
            if (o + 2 > cap) break;
            cp -= 0x10000;
            out[o++] = (uint16_t)(0xD800 + (cp >> 10));
            out[o++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else {
            out[o++] = (uint16_t)cp;
        }
    }
    return o;
}

/* ---- the injector ------------------------------------------------------- */

struct rc_inject {
    CRITICAL_SECTION lock;
    int ax, ay, aw, ah;
    uint8_t keys[HID_KEY_COUNT];
    uint8_t buttons[5];
    rc_send_input_fn send;
    rc_cursor_pos_fn cursor;
    INPUT *text;     /* TEXT_INPUTS entries */
    uint16_t *units; /* RC_IN_TEXT_MAX + 2 */
    uint64_t last_warn;
};

static UINT WINAPI_send(UINT n, INPUT *in, int size) { return SendInput(n, in, size); }
static BOOL WINAPI_cursor(POINT *p) { return GetCursorPos(p); }

rc_inject *rc_inject_new(void) {
    rc_inject *in = calloc(1, sizeof *in);
    ensure_map();
    if (!in) return NULL;
    InitializeCriticalSection(&in->lock);
    in->send = WINAPI_send;
    in->cursor = WINAPI_cursor;
    in->text = calloc(TEXT_INPUTS, sizeof(INPUT));
    in->units = calloc(RC_IN_TEXT_MAX + 2, sizeof(uint16_t));
    in->aw = GetSystemMetrics(SM_CXSCREEN);
    in->ah = GetSystemMetrics(SM_CYSCREEN);
    return in;
}

void rc_inject_set_hooks(rc_inject *in, rc_send_input_fn send, rc_cursor_pos_fn cursor) {
    EnterCriticalSection(&in->lock);
    in->send = send ? send : WINAPI_send;
    in->cursor = cursor ? cursor : WINAPI_cursor;
    LeaveCriticalSection(&in->lock);
}

void rc_inject_set_area(rc_inject *in, int x, int y, int w, int h) {
    EnterCriticalSection(&in->lock);
    in->ax = x;
    in->ay = y;
    in->aw = w;
    in->ah = h;
    LeaveCriticalSection(&in->lock);
}

static void send_n(rc_inject *in, INPUT *ip, UINT n) {
    if (n == 0) return;
    if (in->send(n, ip, (int)sizeof(INPUT)) != n) {
        /* Blocked by UIPI (an elevated window has the focus) or the secure
         * desktop; nothing to do but keep going. */
        in->last_warn = GetTickCount64();
    }
}

static void fill_key(INPUT *ip, unsigned m, int down) {
    memset(ip, 0, sizeof *ip);
    ip->type = INPUT_KEYBOARD;
    if (m & VKF) {
        WORD vk = (WORD)(m & 0xFF);
        ip->ki.wVk = vk;
        ip->ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        ip->ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
        if (vk == VK_NUMLOCK || vk == VK_SNAPSHOT || (vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2))
            ip->ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    } else {
        ip->ki.wScan = (WORD)(m & 0xFF);
        ip->ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP) | ((m & EXT) ? KEYEVENTF_EXTENDEDKEY : 0);
    }
}

static void key(rc_inject *in, int hid, int down) {
    unsigned m;
    INPUT ip;
    if (hid <= 0 || hid >= HID_KEY_COUNT) return;
    m = s_map[hid];
    if (!m) return;
    in->keys[hid] = (uint8_t)(down != 0);
    fill_key(&ip, m, down);
    send_n(in, &ip, 1);
}

static void fill_button(INPUT *ip, int b, int down) {
    memset(ip, 0, sizeof *ip);
    ip->type = INPUT_MOUSE;
    switch (b) {
    case RC_BTN_LEFT: ip->mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
    case RC_BTN_RIGHT: ip->mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
    case RC_BTN_MIDDLE: ip->mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
    default:
        ip->mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        ip->mi.mouseData = b == RC_BTN_BACK ? XBUTTON1 : XBUTTON2;
        break;
    }
}

static void button(rc_inject *in, int b, int down) {
    INPUT ip;
    if (b < 0 || b > 4) return;
    in->buttons[b] = (uint8_t)(down != 0);
    fill_button(&ip, b, down);
    send_n(in, &ip, 1);
}

static void move_to_pixel(rc_inject *in, int px, int py) {
    INPUT ip;
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    memset(&ip, 0, sizeof ip);
    ip.type = INPUT_MOUSE;
    rc_pixel_to_absolute(px, py, vx, vy, vw, vh, &ip.mi.dx, &ip.mi.dy);
    ip.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    send_n(in, &ip, 1);
}

static void wheel(rc_inject *in, int dy, int dx) {
    INPUT ip[2];
    UINT n = 0;
    if (dy) {
        memset(&ip[n], 0, sizeof ip[n]);
        ip[n].type = INPUT_MOUSE;
        ip[n].mi.dwFlags = MOUSEEVENTF_WHEEL;
        ip[n].mi.mouseData = (DWORD)(LONG)dy;
        n++;
    }
    if (dx) {
        memset(&ip[n], 0, sizeof ip[n]);
        ip[n].type = INPUT_MOUSE;
        ip[n].mi.dwFlags = MOUSEEVENTF_HWHEEL;
        ip[n].mi.mouseData = (DWORD)(LONG)dx;
        n++;
    }
    send_n(in, ip, n);
}

static UINT add_vk(INPUT *ip, UINT n, WORD vk) {
    fill_key(&ip[n++], VKF | vk, 1);
    fill_key(&ip[n++], VKF | vk, 0);
    return n;
}

static void text(rc_inject *in, const char *s, size_t len) {
    size_t units, i;
    UINT n = 0;
    if (!in->text || !in->units) return;
    units = rc_utf8_to_utf16(s, len, in->units, RC_IN_TEXT_MAX + 2);
    for (i = 0; i < units && n + 2 <= TEXT_INPUTS; i++) {
        uint16_t u = in->units[i];
        if (u == '\r') {
            n = add_vk(in->text, n, VK_RETURN);
            if (i + 1 < units && in->units[i + 1] == '\n') i++;
        } else if (u == '\n') {
            n = add_vk(in->text, n, VK_RETURN);
        } else if (u == '\t') {
            n = add_vk(in->text, n, VK_TAB);
        } else if (u < 0x20 || u == 0x7F) {
            continue; /* other control characters are not typed */
        } else {
            INPUT *d = &in->text[n++], *up = &in->text[n++];
            memset(d, 0, sizeof *d);
            d->type = INPUT_KEYBOARD;
            d->ki.wScan = u;
            d->ki.dwFlags = KEYEVENTF_UNICODE;
            *up = *d;
            up->ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        }
    }
    send_n(in, in->text, n);
}

static void release_all_locked(rc_inject *in) {
    for (int i = 1; i < HID_KEY_COUNT; i++)
        if (in->keys[i]) key(in, i, 0);
    for (int b = 0; b < 5; b++)
        if (in->buttons[b]) button(in, b, 0);
}

void rc_inject_message(rc_inject *in, const uint8_t *msg, size_t n) {
    rc_input ev;
    if (!in || !rc_input_parse(msg, n, &ev)) return;
    EnterCriticalSection(&in->lock);
    switch (ev.type) {
    case RC_IN_MOVE_ABS: {
        int px, py;
        rc_norm_to_pixel(ev.x, ev.y, in->ax, in->ay, in->aw, in->ah, &px, &py);
        move_to_pixel(in, px, py);
        break;
    }
    case RC_IN_MOVE_REL: {
        POINT p;
        if (in->cursor(&p)) {
            /* move_to_pixel clamps to the virtual desktop; an absolute move
             * is not changed by the pointer acceleration setting */
            move_to_pixel(in, (int)p.x + ev.x, (int)p.y + ev.y);
        }
        break;
    }
    case RC_IN_BUTTON: button(in, ev.button, ev.down); break;
    case RC_IN_WHEEL: wheel(in, ev.wheel_dy, ev.wheel_dx); break;
    case RC_IN_KEY: key(in, ev.hid, ev.down); break;
    case RC_IN_TEXT: text(in, ev.text, ev.text_len); break;
    case RC_IN_RELEASE_ALL: release_all_locked(in); break;
    default: break;
    }
    LeaveCriticalSection(&in->lock);
}

void rc_inject_release_all(rc_inject *in) {
    if (!in) return;
    EnterCriticalSection(&in->lock);
    release_all_locked(in);
    LeaveCriticalSection(&in->lock);
}

void rc_inject_free(rc_inject *in) {
    if (!in) return;
    rc_inject_release_all(in);
    DeleteCriticalSection(&in->lock);
    free(in->text);
    free(in->units);
    free(in);
}
