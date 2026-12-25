/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Per-user settings in the registry and the autostart entry.
 */
#include "settings.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

static int get_dword(HKEY k, const WCHAR *name, int def)
{
    DWORD v = 0, size = sizeof v, type = 0;
    if (RegQueryValueExW(k, name, NULL, &type, (BYTE *)&v, &size) == ERROR_SUCCESS && type == REG_DWORD)
        return (int)v;
    return def;
}

static void set_dword(HKEY k, const WCHAR *name, int v)
{
    DWORD d = (DWORD)v;
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&d, sizeof d);
}

/* Reads a REG_SZ value as UTF-8 into out ("" when missing). */
static void get_string(HKEY k, const WCHAR *name, char *out, size_t cap)
{
    WCHAR buf[1024];
    DWORD size = sizeof buf - sizeof(WCHAR), type = 0;
    out[0] = 0;
    if (RegQueryValueExW(k, name, NULL, &type, (BYTE *)buf, &size) != ERROR_SUCCESS || type != REG_SZ) return;
    buf[size / sizeof(WCHAR)] = 0;
    util_wide_to_buf(buf, out, cap);
}

static void set_string(HKEY k, const WCHAR *name, const char *value)
{
    WCHAR buf[1024];
    util_utf8_to_wbuf(value, buf, 1024);
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)buf, (DWORD)((wcslen(buf) + 1) * sizeof(WCHAR)));
}

void settings_load(app_settings *s)
{
    memset(s, 0, sizeof *s);
    s->port = RC_DEFAULT_PORT;
    s->hide_on_connect = 1;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SETTINGS_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    s->port = get_dword(k, L"Port", RC_DEFAULT_PORT);
    if (s->port < 1 || s->port > 65535) s->port = RC_DEFAULT_PORT;
    s->hide_on_connect = get_dword(k, L"HideOnConnect", 1) != 0;
    s->no_install_prompt = get_dword(k, L"NoInstallPrompt", 0) != 0;
    get_string(k, L"InterfaceIp", s->iface_ip, sizeof s->iface_ip);
    get_string(k, L"InterfaceName", s->iface_name, sizeof s->iface_name);
    RegCloseKey(k);
}

void settings_save(const app_settings *s)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SETTINGS_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS)
        return;
    set_dword(k, L"Port", s->port);
    RegDeleteValueW(k, L"Token"); /* left by older builds */
    set_dword(k, L"HideOnConnect", s->hide_on_connect);
    set_dword(k, L"NoInstallPrompt", s->no_install_prompt);
    set_string(k, L"InterfaceIp", s->iface_ip);
    set_string(k, L"InterfaceName", s->iface_name);
    RegCloseKey(k);
}

/* ------------------------------------------------------------------------ */
/* Autostart                                                                */
/* ------------------------------------------------------------------------ */

static int run_value_exists(const WCHAR *name, WCHAR *value, DWORD cap)
{
    HKEY k;
    int found = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    DWORD type = 0, size = value ? (cap - 1) * sizeof(WCHAR) : 0;
    LONG r = RegQueryValueExW(k, name, NULL, &type, (BYTE *)value, value ? &size : NULL);
    if (r == ERROR_SUCCESS || r == ERROR_MORE_DATA) {
        found = 1;
        if (value) value[r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) ? size / sizeof(WCHAR) : 0] = 0;
    }
    RegCloseKey(k);
    return found;
}

int autostart_enabled(void)
{
    return run_value_exists(RUN_VALUE, NULL, 0);
}

static void autostart_command(const WCHAR *exe, WCHAR *out, size_t cap)
{
    swprintf(out, cap, L"\"%s\" --minimized", exe);
}

int autostart_set(const WCHAR *exe)
{
    WCHAR cmd[RC_PATH_MAX + 32];
    HKEY k;
    if (!exe || !exe[0]) return 0;
    autostart_command(exe, cmd, RC_PATH_MAX + 32);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS)
        return 0;
    LONG r = RegSetValueExW(k, RUN_VALUE, 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(WCHAR)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static void run_value_delete(const WCHAR *name)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    RegDeleteValueW(k, name);
    RegCloseKey(k);
}

void autostart_remove(void)
{
    run_value_delete(RUN_VALUE);
}

void autostart_refresh(const WCHAR *exe)
{
    WCHAR current[RC_PATH_MAX + 32], want[RC_PATH_MAX + 32];
    if (!exe || !exe[0] || !run_value_exists(RUN_VALUE, current, RC_PATH_MAX + 32)) return;
    autostart_command(exe, want, RC_PATH_MAX + 32);
    if (CompareStringOrdinal(current, -1, want, -1, TRUE) != CSTR_EQUAL) autostart_set(exe);
}
