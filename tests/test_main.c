/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Runs every test. Exit code 0 when all checks pass.
 */
#include "check.h"

int rc_checks, rc_failures;

int main(void) {
    test_core();
    test_engine();
    if (rc_failures) {
        fprintf(stderr, "%d of %d checks failed\n", rc_failures, rc_checks);
        return 1;
    }
    printf("All %d checks passed.\n", rc_checks);
    return 0;
}
