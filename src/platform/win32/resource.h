/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Identifiers shared by the resource script and the C sources.
 */
#ifndef RC_WIN32_RESOURCE_H
#define RC_WIN32_RESOURCE_H

#define IDI_APP 1
#define IDR_LICENSE 2

/* The main window: its class and the messages other processes post to it
 * (a second start shows it; the installer asks it to quit). */
#define RC_WINDOW_CLASS RC_APP_NAME_W L"Window"
#define RC_WM_SHOW_APP (WM_APP + 1)
#define RC_WM_QUIT_APP (WM_APP + 2)

#endif
