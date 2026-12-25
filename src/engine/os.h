/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The few operating system services the engine shares between Windows and
 * POSIX: threads, a mutex, a monotonic clock, the computer's name.
 * Implemented in os.c with Win32 or pthreads.
 */
#ifndef RC_OS_H
#define RC_OS_H

#include <stddef.h>
#include <stdint.h>

typedef struct rc_mutex rc_mutex;
typedef struct rc_thread rc_thread;

rc_mutex *rc_mutex_new(void);
void rc_mutex_lock(rc_mutex *m);
void rc_mutex_unlock(rc_mutex *m);
void rc_mutex_free(rc_mutex *m);

/* Starts fn(arg) on a new thread; NULL on failure. */
rc_thread *rc_thread_start(void (*fn)(void *), void *arg);
void rc_thread_join(rc_thread *t); /* waits and frees */

uint64_t rc_now_ms(void); /* monotonic milliseconds */
void rc_sleep_ms(int ms);

/* The computer's name as UTF-8 ("DESKTOP-1234", "debian"); "PC" if
 * unknown. */
void rc_host_name(char *out, size_t n);

#endif
