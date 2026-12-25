/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Per-user settings under HKEY_CURRENT_USER\Software\<name>, and the
 * "Start with Windows" entry under ...\CurrentVersion\Run.
 */
#ifndef RC_WIN32_SETTINGS_H
#define RC_WIN32_SETTINGS_H

#include <windows.h>
#include "util.h"
#include "version.h"

#define SETTINGS_KEY L"Software\\" RC_APP_NAME_W
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE RC_APP_NAME_W

typedef struct app_settings {
    int port;                        /* "Port"; no window control, registry only */
    int hide_on_connect;             /* "HideOnConnect", default 1 */
    int no_install_prompt;           /* "NoInstallPrompt" */
    char iface_ip[48];               /* chosen network adapter, by address ... */
    char iface_name[128];            /* ... and by name (the address may change) */
} app_settings;

void settings_load(app_settings *s);
void settings_save(const app_settings *s);

/* Autostart. The command is "<exe>" --minimized. */
int autostart_enabled(void);
int autostart_set(const WCHAR *exe);
void autostart_remove(void);
/* Repoints an existing entry at exe when it names another file. */
void autostart_refresh(const WCHAR *exe);

#endif
