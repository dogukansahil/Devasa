/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The web page that phones, tablets and laptops open. Its source is
 * web/client.html; the build turns it into a C array with tools/embed.c
 * (build/<os>/gen/client_page.c), so the program carries it inside and
 * serves it without any file next to it. The page contains the text
 * "@VERSION@", which the engine replaces with RC_VERSION_STR (and "@NAME@" with RC_APP_NAME).
 */
#ifndef RC_CLIENT_PAGE_H
#define RC_CLIENT_PAGE_H

#include <stddef.h>

extern const unsigned char rc_client_page[];
extern const size_t rc_client_page_len;

#endif
