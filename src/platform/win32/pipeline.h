/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The Windows media pipeline: captures the screen (DXGI Desktop
 * Duplication), encodes it (Media Foundation H.264, hardware first), feeds
 * the pointer and the sound (WASAPI loopback) to the server, and injects
 * the pages' input (SendInput). Capture and encoding run only while at
 * least one page is connected.
 *
 * The window (main.c) creates the server with rc_pipeline_host() as its
 * host, so the pipeline receives input and stream requests directly.
 */
#ifndef RC_PIPELINE_H
#define RC_PIPELINE_H

#include "engine/server.h"

typedef struct rc_pipeline rc_pipeline;

/* Creates the pipeline (no threads until a page connects). */
rc_pipeline *rc_pipeline_new(void);

/* The host callbacks to give rc_server_start(); they point at p. */
rc_server_host rc_pipeline_host(rc_pipeline *p);

/* Attaches the running server (after rc_server_start succeeded), lists
 * the monitors into it. NULL detaches (before rc_server_stop). */
void rc_pipeline_attach(rc_pipeline *p, rc_server *s);

/* Stops every thread, releases every key and button it pressed, frees. */
void rc_pipeline_free(rc_pipeline *p);

typedef struct rc_pipeline_status {
    int running;          /* capturing now */
    int width, height;    /* encoded size */
    int fps;              /* target */
    int kbps;             /* target */
    double enc_ms;        /* average encode time, last second */
    char encoder[96];     /* "NVIDIA H.264 Encoder MFT", "software" ... */
    char error[160];      /* last problem for the user, "" if none */
} rc_pipeline_status;

void rc_pipeline_status_get(rc_pipeline *p, rc_pipeline_status *out);

#endif
