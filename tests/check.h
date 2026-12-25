/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * A tiny test harness shared by the test files.
 */
#ifndef RC_CHECK_H
#define RC_CHECK_H

#include <stdio.h>
#include <string.h>

extern int rc_checks, rc_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        rc_checks++;                                                             \
        if (!(cond)) {                                                           \
            rc_failures++;                                                       \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

#define CHECK_STR(a, b)                                                                  \
    do {                                                                                 \
        const char *rc_a_ = (a), *rc_b_ = (b);                                           \
        rc_checks++;                                                                     \
        if (strcmp(rc_a_, rc_b_) != 0) {                                                 \
            rc_failures++;                                                               \
            fprintf(stderr, "%s:%d: expected \"%s\", got \"%s\"\n", __FILE__, __LINE__, rc_b_, rc_a_); \
        }                                                                                \
    } while (0)

/* Each test file provides one of these; tests/test_main.c calls them. */
void test_core(void);   /* tests/test_core.c: buffers, base64, SHA-1, HTTP, WebSocket, PCM, PNG, icon */
void test_qr(void);     /* tests/test_qr.c */
void test_engine(void); /* tests/test_engine.c: server over a real loopback socket */

#endif
