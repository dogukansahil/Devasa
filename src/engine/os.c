/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Threads, mutexes, the monotonic clock and the computer's name, with
 * Win32 on Windows and POSIX threads elsewhere.
 */
#include "engine/os.h"

#include <stdlib.h>
#include <string.h>

#include "core/rcbuf.h"

#ifdef _WIN32

#include <windows.h>

struct rc_mutex {
    CRITICAL_SECTION cs;
};

struct rc_thread {
    HANDLE handle;
    void (*fn)(void *);
    void *arg;
};

rc_mutex *rc_mutex_new(void) {
    rc_mutex *m = rc_xcalloc(1, sizeof *m);
    InitializeCriticalSection(&m->cs);
    return m;
}

void rc_mutex_lock(rc_mutex *m) { EnterCriticalSection(&m->cs); }
void rc_mutex_unlock(rc_mutex *m) { LeaveCriticalSection(&m->cs); }

void rc_mutex_free(rc_mutex *m) {
    if (!m) return;
    DeleteCriticalSection(&m->cs);
    free(m);
}

static DWORD WINAPI thread_main(LPVOID p) {
    rc_thread *t = p;
    t->fn(t->arg);
    return 0;
}

rc_thread *rc_thread_start(void (*fn)(void *), void *arg) {
    rc_thread *t = rc_xcalloc(1, sizeof *t);
    t->fn = fn;
    t->arg = arg;
    t->handle = CreateThread(NULL, 0, thread_main, t, 0, NULL);
    if (!t->handle) {
        free(t);
        return NULL;
    }
    return t;
}

void rc_thread_join(rc_thread *t) {
    if (!t) return;
    WaitForSingleObject(t->handle, INFINITE);
    CloseHandle(t->handle);
    free(t);
}

uint64_t rc_now_ms(void) {
    /* QueryPerformanceCounter rather than GetTickCount64: the tick count
     * moves in 15.6 ms steps, too coarse for pacing 20 ms chunks. */
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (uint64_t)(now.QuadPart / freq.QuadPart) * 1000u +
           (uint64_t)((now.QuadPart % freq.QuadPart) * 1000 / freq.QuadPart);
}

void rc_sleep_ms(int ms) {
    Sleep(ms > 0 ? (DWORD)ms : 0);
}

void rc_host_name(char *out, size_t n) {
    wchar_t w[256];
    DWORD len = (DWORD)(sizeof w / sizeof w[0]);
    if (!n) return;
    if (GetComputerNameExW(ComputerNameDnsHostname, w, &len) && len > 0 &&
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) > 0) {
        return;
    }
    len = (DWORD)(sizeof w / sizeof w[0]);
    if (GetComputerNameW(w, &len) && len > 0 &&
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) > 0) {
        return;
    }
    strncpy(out, "PC", n - 1);
    out[n - 1] = '\0';
}

#else /* POSIX */

#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

struct rc_mutex {
    pthread_mutex_t mu;
};

struct rc_thread {
    pthread_t id;
    void (*fn)(void *);
    void *arg;
};

rc_mutex *rc_mutex_new(void) {
    rc_mutex *m = rc_xcalloc(1, sizeof *m);
    pthread_mutex_init(&m->mu, NULL);
    return m;
}

void rc_mutex_lock(rc_mutex *m) { pthread_mutex_lock(&m->mu); }
void rc_mutex_unlock(rc_mutex *m) { pthread_mutex_unlock(&m->mu); }

void rc_mutex_free(rc_mutex *m) {
    if (!m) return;
    pthread_mutex_destroy(&m->mu);
    free(m);
}

static void *thread_main(void *p) {
    rc_thread *t = p;
    t->fn(t->arg);
    return NULL;
}

rc_thread *rc_thread_start(void (*fn)(void *), void *arg) {
    rc_thread *t = rc_xcalloc(1, sizeof *t);
    t->fn = fn;
    t->arg = arg;
    if (pthread_create(&t->id, NULL, thread_main, t) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

void rc_thread_join(rc_thread *t) {
    if (!t) return;
    pthread_join(t->id, NULL);
    free(t);
}

uint64_t rc_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

void rc_sleep_ms(int ms) {
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

void rc_host_name(char *out, size_t n) {
    if (!n) return;
    if (gethostname(out, n) == 0) {
        out[n - 1] = '\0';
        if (out[0]) return;
    }
    strncpy(out, "PC", n - 1);
    out[n - 1] = '\0';
}

#endif
