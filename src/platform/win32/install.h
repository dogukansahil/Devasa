/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Self-installer. The program installs itself: it copies its one file to
 * Program Files, adds a Start menu shortcut and registers in "Installed
 * apps". No external installer technology is used.
 */
#ifndef RC_WIN32_INSTALL_H
#define RC_WIN32_INSTALL_H

#include <windows.h>
#include "settings.h"
#include "version.h"

#define RC_APP_ID L"Dogukan." RC_APP_NAME_W /* taskbar grouping (AppUserModelID) */

void inst_install_dir(WCHAR *out, size_t cap);
void inst_installed_exe(WCHAR *out, size_t cap);
int inst_running_installed(void);
/* Returns 1 when an installation is registered; copies its version. */
int inst_installed_version(WCHAR *version, size_t cap);
/* 1 when this version (or the running copy itself) is installed. */
int inst_is_installed(void);
/* The program autostart should run: the installed copy when there is one,
 * otherwise this executable. */
void inst_preferred_exe(WCHAR *out, size_t cap);
int inst_is_elevated(void);

/* Runs this executable elevated with args and waits (keeping the window
 * responsive). Returns 1 when the elevated process ran (its exit code is
 * stored), 0 if the user declined. */
int inst_run_elevated(HWND owner, const WCHAR *args, DWORD *exit_code);

/* Both require administrator rights. Return 0 on success. */
int inst_install(int quiet);
int inst_uninstall(int quiet);

/* Handles --install / --uninstall on the command line. Returns 1 when the
 * command line was handled and the process should exit with *exit_code. */
int inst_handle_command_line(int argc, WCHAR **argv, int *exit_code);

/* Offers to install when running a copy outside Program Files (unless the
 * offer was declined before). Returns 1 when the program was installed: the
 * caller should hand over to the installed copy (inst_launch_installed). */
int inst_startup_offer(app_settings *s);

/* Interactive install from the menu. Returns 1 when it succeeded. */
int inst_interactive_install(HWND owner);
/* Interactive uninstall. Returns 1 when the program was removed. */
int inst_interactive_uninstall(HWND owner);

/* Starts the installed copy with args (may be NULL). */
int inst_launch_installed(const WCHAR *args);

#endif
