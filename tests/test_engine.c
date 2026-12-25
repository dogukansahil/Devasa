/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Engine tests: the server over real sockets on 127.0.0.1 (routes,
 * headers, handshake, hello, wishes, input, video order, late joiners,
 * backlog skipping, sound, pointer, limits, stop), plus the small OS and network interface helpers. Every
 * receive has a timeout, so a broken server fails the checks instead of
 * hanging.
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET tsock;
#define TBAD INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int tsock;
#define TBAD (-1)
#endif

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "core/proto.h"
#include "core/rcbuf.h"
#include "engine/netif.h"
#include "engine/os.h"
#include "engine/server.h"

static void tclose(tsock s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static tsock tconnect(int port) {
    struct sockaddr_in a;
    tsock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == TBAD) return TBAD;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((unsigned short)port);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
        tclose(s);
        return TBAD;
    }
    return s;
}

static void tsend(tsock s, const void *p, size_t n) {
    const char *c = p;
    while (n > 0) {
        int k = (int)send(s, c, (int)n, 0);
        if (k <= 0) return;
        c += k;
        n -= (size_t)k;
    }
}

/* Receives what is there within timeout_ms; returns bytes, 0 on end of
 * stream, -1 on timeout or error. */
static long trecv(tsock s, unsigned char *p, size_t n, int timeout_ms) {
    fd_set rd;
    struct timeval tv;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (select((int)s + 1, &rd, NULL, NULL, &tv) <= 0) return -1;
    return (long)recv(s, (char *)p, (int)n, 0);
}

/* Reads into b until it holds at least want bytes; 0 on timeout or close. */
static int fill(tsock s, rc_buf *b, size_t want, int timeout_ms) {
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    unsigned char tmp[8192];
    while (b->len < want) {
        uint64_t now = rc_now_ms();
        long n;
        if (now >= end) return 0;
        n = trecv(s, tmp, sizeof tmp, (int)(end - now));
        if (n <= 0) return 0;
        rc_buf_put(b, tmp, (size_t)n);
    }
    return 1;
}

static const char *find_bytes(const rc_buf *b, const char *needle) {
    size_t n = strlen(needle), i;
    if (b->len < n) return NULL;
    for (i = 0; i + n <= b->len; i++) {
        if (memcmp(b->data + i, needle, n) == 0) return (const char *)b->data + i;
    }
    return NULL;
}

typedef struct http_reply {
    int status;
    char head[4096];
    rc_buf body;
} http_reply;

/* Sends a request on a new connection and reads one response. */
static int http_request(int port, const char *request, http_reply *r) {
    tsock s = tconnect(port);
    rc_buf b;
    const char *end, *cl;
    size_t head_len, body_len = 0;
    int ok = 0, is_head = strncmp(request, "HEAD ", 5) == 0;
    memset(r, 0, sizeof *r);
    rc_buf_init(&r->body);
    if (s == TBAD) return 0;
    rc_buf_init(&b);
    tsend(s, request, strlen(request));
    for (;;) {
        unsigned char tmp[8192];
        long n;
        rc_buf_put(&b, "", 1);
        b.len--;
        end = strstr((const char *)b.data, "\r\n\r\n");
        if (end) break;
        n = trecv(s, tmp, sizeof tmp, 2000);
        if (n <= 0) goto done;
        rc_buf_put(&b, tmp, (size_t)n);
    }
    head_len = (size_t)(end - (const char *)b.data) + 4;
    memcpy(r->head, b.data, head_len < sizeof r->head ? head_len : sizeof r->head - 1);
    r->status = atoi(r->head + 9);
    cl = strstr(r->head, "Content-Length: ");
    if (cl && !is_head) body_len = (size_t)strtoul(cl + 16, NULL, 10);
    if (!fill(s, &b, head_len + body_len, 2000)) goto done;
    rc_buf_put(&r->body, b.data + head_len, body_len);
    if (is_head) {
        unsigned char tmp[16];
        long n = trecv(s, tmp, sizeof tmp, 200);
        ok = b.len == head_len && n <= 0;
    } else {
        ok = 1;
    }
done:
    rc_buf_free(&b);
    tclose(s);
    return ok;
}

/* ---- WebSocket client side ------------------------------------------------- */

typedef struct wsc {
    tsock s;
    rc_buf in;
} wsc;

typedef struct wsmsg {
    int opcode;
    rc_buf data;
} wsmsg;

/* Opens /ws; head receives the response head. Returns 1 when a head
 * arrived (whatever its status). */
static int ws_open(wsc *c, int port, char *head, size_t headn) {
    char req[512];
    uint64_t end = rc_now_ms() + 2000;
    snprintf(req, sizeof req,
             "GET /ws?x=1 HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
    rc_buf_init(&c->in);
    head[0] = '\0';
    c->s = tconnect(port);
    if (c->s == TBAD) return 0;
    tsend(c->s, req, strlen(req));
    while (rc_now_ms() < end) {
        unsigned char tmp[4096];
        const char *e;
        long n = trecv(c->s, tmp, sizeof tmp, 200);
        if (n == 0) return 0;
        if (n > 0) rc_buf_put(&c->in, tmp, (size_t)n);
        rc_buf_put(&c->in, "", 1);
        c->in.len--;
        e = c->in.len ? strstr((const char *)c->in.data, "\r\n\r\n") : NULL;
        if (e) {
            size_t hl = (size_t)(e - (const char *)c->in.data) + 4;
            size_t copy = hl < headn ? hl : headn - 1;
            memcpy(head, c->in.data, copy);
            head[copy] = '\0';
            rc_buf_consume(&c->in, hl);
            return 1;
        }
    }
    return 0;
}

static void ws_close_socket(wsc *c) {
    if (c->s != TBAD) tclose(c->s);
    c->s = TBAD;
    rc_buf_free(&c->in);
}

/* Reads the next server frame (unmasked) within timeout_ms. */
static int ws_read(wsc *c, wsmsg *m, int timeout_ms) {
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        unsigned char *b = c->in.data;
        size_t hl = 2, plen = 0;
        if (c->in.len >= 2) {
            plen = b[1] & 0x7F;
            if (plen == 126) {
                hl = 4;
                if (c->in.len >= 4) plen = ((size_t)b[2] << 8) | b[3];
            } else if (plen == 127) {
                int i;
                hl = 10;
                if (c->in.len >= 10)
                    for (plen = 0, i = 2; i < 10; i++) plen = (plen << 8) | b[i];
            }
            if (c->in.len >= hl && c->in.len >= hl + plen) {
                m->opcode = b[0] & 0x0F;
                rc_buf_clear(&m->data);
                rc_buf_put(&m->data, b + hl, plen);
                rc_buf_consume(&c->in, hl + plen);
                return 1;
            }
        }
        {
            unsigned char tmp[65536];
            uint64_t now = rc_now_ms();
            long n;
            if (now >= end) return 0;
            n = trecv(c->s, tmp, sizeof tmp, (int)(end - now));
            if (n <= 0) return 0;
            rc_buf_put(&c->in, tmp, (size_t)n);
        }
    }
}

/* Skips frames until one with the opcode arrives (pings are skipped too). */
static int ws_read_op(wsc *c, wsmsg *m, int opcode, int timeout_ms) {
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t now = rc_now_ms();
        if (now >= end || !ws_read(c, m, (int)(end - now))) return 0;
        if (m->opcode == opcode) return 1;
    }
}

/* The next text message whose "type" is the given one. */
static int ws_read_type(wsc *c, wsmsg *m, const char *type, int timeout_ms) {
    char want[64];
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    snprintf(want, sizeof want, "\"type\":\"%s\"", type);
    for (;;) {
        uint64_t now = rc_now_ms();
        if (now >= end || !ws_read_op(c, m, 1, (int)(end - now))) return 0;
        rc_buf_put(&m->data, "", 1);
        m->data.len--;
        if (strstr((const char *)m->data.data, want)) return 1;
    }
}

/* The next binary message with the type byte. */
static int ws_read_bin(wsc *c, wsmsg *m, int type, int timeout_ms) {
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t now = rc_now_ms();
        if (now >= end || !ws_read_op(c, m, 2, (int)(end - now))) return 0;
        if (m->data.len > 0 && m->data.data[0] == type) return 1;
    }
}

static void ws_send(wsc *c, int opcode, const void *pv, size_t n) {
    unsigned char *f = malloc(n + 14);
    const unsigned char *p = pv;
    static const unsigned char mask[4] = {0x12, 0x34, 0x56, 0x78};
    size_t i, hl;
    f[0] = (unsigned char)(0x80 | opcode);
    if (n < 126) {
        f[1] = (unsigned char)(0x80 | n);
        hl = 2;
    } else {
        f[1] = 0x80 | 126;
        f[2] = (unsigned char)(n >> 8);
        f[3] = (unsigned char)n;
        hl = 4;
    }
    memcpy(f + hl, mask, 4);
    for (i = 0; i < n; i++) f[hl + 4 + i] = (unsigned char)(p[i] ^ mask[i & 3]);
    tsend(c->s, f, hl + 4 + n);
    free(f);
}

static void ws_text(wsc *c, const char *s) {
    ws_send(c, 1, s, strlen(s));
}

static int msg_has(wsmsg *m, const char *s) {
    rc_buf_put(&m->data, "", 1);
    m->data.len--;
    return strstr((const char *)m->data.data, s) != NULL;
}

/* ---- a host that records the callbacks ------------------------------------ */

typedef struct thost {
    rc_mutex *mu;
    int inputs;
    unsigned char last_input[1100];
    size_t last_input_len;
    int keyframes;
    int requests;
    rc_stream_req req;
    int clients;
    int clients_calls;
} thost;

static thost H;

static void h_input(void *u, const uint8_t *msg, size_t n) {
    thost *h = u;
    rc_mutex_lock(h->mu);
    h->inputs++;
    h->last_input_len = n < sizeof h->last_input ? n : sizeof h->last_input;
    memcpy(h->last_input, msg, h->last_input_len);
    rc_mutex_unlock(h->mu);
}

static void h_stream(void *u, const rc_stream_req *r) {
    thost *h = u;
    rc_mutex_lock(h->mu);
    h->requests++;
    h->req = *r;
    rc_mutex_unlock(h->mu);
}

static void h_key(void *u) {
    thost *h = u;
    rc_mutex_lock(h->mu);
    h->keyframes++;
    rc_mutex_unlock(h->mu);
}

static void h_clients(void *u, int n) {
    thost *h = u;
    rc_mutex_lock(h->mu);
    h->clients = n;
    h->clients_calls++;
    rc_mutex_unlock(h->mu);
}

static int h_get(const int *field) {
    int v;
    rc_mutex_lock(H.mu);
    v = *field;
    rc_mutex_unlock(H.mu);
    return v;
}

static rc_stream_req h_req(void) {
    rc_stream_req r;
    rc_mutex_lock(H.mu);
    r = H.req;
    rc_mutex_unlock(H.mu);
    return r;
}

/* Waits until *field reaches at least want. */
static int h_wait(const int *field, int want, int timeout_ms) {
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        if (h_get(field) >= want) return 1;
        if (rc_now_ms() >= end) return 0;
        rc_sleep_ms(2);
    }
}

static int wait_clients(rc_server *s, int want, int timeout_ms) {
    uint64_t end = rc_now_ms() + (uint64_t)timeout_ms;
    rc_server_info info;
    for (;;) {
        rc_server_get_info(s, &info);
        if (info.clients == want && h_get(&H.clients) == want) return 1;
        if (rc_now_ms() >= end) return 0;
        rc_sleep_ms(2);
    }
}

/* ---- H.264 test access units ---------------------------------------------- */

static const unsigned char t_sps[] = {0x67, 0x64, 0x00, 0x20, 0xac, 0xb2, 0x00, 0xa0, 0x0b, 0x76, 0x02, 0x20,
                                      0x00, 0x00, 0x03, 0x00, 0x20, 0x00, 0x00, 0x0f, 0x11, 0xe3, 0x06, 0x49};
static const unsigned char t_pps[] = {0x68, 0xeb, 0xc3, 0xcb, 0x22, 0xc0};

/* An access unit with a slice of size bytes (content is not decoded). */
static void make_au(rc_buf *b, int key, size_t size) {
    static const unsigned char sc[4] = {0, 0, 0, 1};
    size_t i;
    rc_buf_clear(b);
    rc_buf_put(b, sc, 4);
    rc_buf_put(b, "\x09\xf0", 2);
    if (key) {
        rc_buf_put(b, sc, 4);
        rc_buf_put(b, t_sps, sizeof t_sps);
        rc_buf_put(b, sc, 4);
        rc_buf_put(b, t_pps, sizeof t_pps);
    }
    rc_buf_put(b, sc + 1, 3);
    rc_buf_put(b, key ? "\x65" : "\x41", 1);
    rc_buf_reserve(b, size);
    for (i = 1; i < size; i++) {
        unsigned char v = (unsigned char)(i % 251 + 1); /* never a start code */
        rc_buf_put(b, &v, 1);
    }
}

static void send_au(rc_server *s, rc_buf *b, int key, size_t size) {
    make_au(b, key, size);
    rc_server_video_frame(s, b->data, b->len, key, rc_now_ms());
}

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* mfhd sequence number of a VIDEO_FRAME message. */
static uint32_t frame_seq(const wsmsg *m) {
    return m->data.len > 40 ? be32(m->data.data + RC_VIDEO_FRAME_HEADER + 20) : 0;
}

/* tfdt (version 1, low 32 bits) of a VIDEO_FRAME message: moof(8) mfhd(16) traf(8) tfhd(16) tfdt hdr(12) */
static uint32_t frame_tfdt(const wsmsg *m) {
    return m->data.len > 80 ? be32(m->data.data + RC_VIDEO_FRAME_HEADER + 8 + 16 + 8 + 16 + 12 + 4) : 0;
}

/* ---- tests ---------------------------------------------------------------- */

static int counter;
static void bump(void *arg) {
    rc_mutex *m = arg;
    int i;
    for (i = 0; i < 1000; i++) {
        rc_mutex_lock(m);
        counter++;
        rc_mutex_unlock(m);
    }
}

static void test_os(void) {
    char name[256];
    uint64_t t0 = rc_now_ms(), t1;
    rc_mutex *m = rc_mutex_new();
    rc_thread *a = rc_thread_start(bump, m), *b = rc_thread_start(bump, m);
    CHECK(a != NULL && b != NULL);
    rc_thread_join(a);
    rc_thread_join(b);
    CHECK(counter == 2000);
    rc_mutex_free(m);
    rc_sleep_ms(20);
    t1 = rc_now_ms();
    CHECK(t1 >= t0 + 15 && t1 < t0 + 1000);
    rc_host_name(name, sizeof name);
    CHECK(name[0] != '\0');
}

static void test_netif(void) {
    rc_netif list[32];
    int n = rc_netif_list(list, 32), i, ordered = 1;
    CHECK(n >= 1);
    for (i = 0; i < n; i++) {
        CHECK(list[i].ip[0] != '\0' && list[i].name[0] != '\0');
        CHECK(strncmp(list[i].ip, "169.254.", 8) != 0);
        if (list[i].is_default && i > 0 && !list[i - 1].is_default) ordered = 0;
        if (i > 0 && list[i - 1].kind == RC_NETIF_VIRTUAL && !list[i].is_default && list[i].kind != RC_NETIF_VIRTUAL)
            ordered = 0;
    }
    CHECK(ordered);
}

static void check_common_headers(const http_reply *r) {
    CHECK(strstr(r->head, "Cache-Control: no-store\r\n") != NULL);
    CHECK(strstr(r->head, "X-Content-Type-Options: nosniff\r\n") != NULL);
    CHECK(strstr(r->head, "Referrer-Policy: no-referrer\r\n") != NULL);
}

static void test_http(int port) {
    http_reply r;
    const unsigned char *p;

    CHECK(http_request(port, "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", &r));
    CHECK(r.status == 200);
    CHECK(strstr(r.head, "Content-Type: text/html; charset=utf-8\r\n") != NULL);
    CHECK(strstr(r.head, "Content-Security-Policy: default-src 'none';") != NULL);
    check_common_headers(&r);
    CHECK(find_bytes(&r.body, "1.0.0") != NULL); /* @VERSION@ filled in */
    CHECK(find_bytes(&r.body, "<title>Devasa</title>") != NULL);
    CHECK(find_bytes(&r.body, "@VERSION@") == NULL && find_bytes(&r.body, "@NAME@") == NULL);
    rc_buf_free(&r.body);

    CHECK(http_request(port, "HEAD / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", &r));
    CHECK(r.status == 200 && r.body.len == 0);
    rc_buf_free(&r.body);

    CHECK(http_request(port, "GET /icon.png HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 200);
    CHECK(strstr(r.head, "Content-Type: image/png\r\n") != NULL);
    check_common_headers(&r);
    p = r.body.data;
    CHECK(r.body.len > 33 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0);
    if (r.body.len > 33) CHECK(p[19] == 192 && p[23] == 192);
    rc_buf_free(&r.body);

    CHECK(http_request(port, "GET /manifest.json HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 200);
    CHECK(strstr(r.head, "Content-Type: application/manifest+json\r\n") != NULL);
    check_common_headers(&r);
    CHECK(find_bytes(&r.body, "\"name\":\"Devasa\"") != NULL);
    CHECK(find_bytes(&r.body, "\"display\":\"standalone\"") != NULL);
    CHECK(find_bytes(&r.body, "\"src\":\"/icon.png\",\"sizes\":\"192x192\"") != NULL);
    rc_buf_free(&r.body);

    CHECK(http_request(port, "GET /nope HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 404);
    check_common_headers(&r);
    rc_buf_free(&r.body);
    CHECK(http_request(port, "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n", &r));
    CHECK(r.status == 405);
    rc_buf_free(&r.body);
    /* /ws without the upgrade; an old link's query changes nothing */
    CHECK(http_request(port, "GET /ws HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 426);
    check_common_headers(&r);
    rc_buf_free(&r.body);
    CHECK(http_request(port, "GET /ws?t=AAAAAAAAAAAAAAAAAAAAAA HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 426);
    rc_buf_free(&r.body);
    CHECK(http_request(port, "BROKEN\r\n\r\n", &r));
    CHECK(r.status == 400);
    rc_buf_free(&r.body);
    /* keep-alive: two requests on one connection */
    {
        tsock s = tconnect(port);
        rc_buf b;
        static const char two[] = "GET /manifest.json HTTP/1.1\r\nHost: x\r\n\r\nGET /nope HTTP/1.1\r\nHost: x\r\n\r\n";
        rc_buf_init(&b);
        tsend(s, two, sizeof two - 1);
        fill(s, &b, 1, 2000);
        {
            uint64_t end = rc_now_ms() + 1000;
            while (!find_bytes(&b, "404 Not Found") && rc_now_ms() < end) {
                unsigned char tmp[4096];
                long n = trecv(s, tmp, sizeof tmp, 100);
                if (n > 0) rc_buf_put(&b, tmp, (size_t)n);
                if (n == 0) break;
            }
        }
        CHECK(find_bytes(&b, "HTTP/1.1 200 OK") != NULL && find_bytes(&b, "HTTP/1.1 404 Not Found") != NULL);
        rc_buf_free(&b);
        tclose(s);
    }
}

static void test_pages(rc_server *srv, int port) {
    char head[1024];
    wsc a, b, c;
    wsmsg m;
    rc_buf au;
    rc_stream_req r;
    rc_monitor mons[2];
    int req0, in0, key0, i, ok;
    unsigned char pcm[4800 * 4];

    rc_buf_init(&m.data);
    rc_buf_init(&au);

    /* ---- page A: handshake and hello */
    req0 = h_get(&H.requests);
    CHECK(ws_open(&a, port, head, sizeof head));
    CHECK(strncmp(head, "HTTP/1.1 101", 12) == 0);
    CHECK(strstr(head, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") != NULL);
    CHECK(ws_read(&a, &m, 1000) && m.opcode == 1);
    CHECK(msg_has(&m, "{\"type\":\"hello\",\"proto\":1,\"version\":\"1.0.0\",\"name\":\"Devasa\",\"host\":\"Test\\\\host\""));
    CHECK(msg_has(&m, "\"monitors\":[],\"monitor\":0}"));
    CHECK(wait_clients(srv, 1, 1000));
    CHECK(h_wait(&H.requests, req0 + 1, 1000)); /* the first page arrived */
    {
        rc_server_info info;
        rc_server_get_info(srv, &info);
        CHECK_STR(info.peer, "127.0.0.1");
    }

    /* ---- monitors, wishes */
    memset(mons, 0, sizeof mons);
    mons[0].id = 0;
    snprintf(mons[0].name, sizeof mons[0].name, "Display 1 (2560 x 1440)");
    mons[0].w = 2560;
    mons[0].h = 1440;
    mons[0].primary = 1;
    mons[1].id = 1;
    snprintf(mons[1].name, sizeof mons[1].name, "Display \"2\"");
    mons[1].w = 1920;
    mons[1].h = 1080;
    rc_server_set_monitors(srv, mons, 2, 0);
    CHECK(ws_read_type(&a, &m, "monitors", 1000));
    CHECK(msg_has(&m, "{\"id\":0,\"name\":\"Display 1 (2560 x 1440)\",\"w\":2560,\"h\":1440,\"primary\":true}"));
    CHECK(msg_has(&m, "{\"id\":1,\"name\":\"Display \\\"2\\\"\",\"w\":1920,\"h\":1080,\"primary\":false}],\"monitor\":0"));

    req0 = h_get(&H.requests);
    ws_text(&a, "{\"type\":\"view\",\"w\":1920.0,\"h\":1080}");
    CHECK(h_wait(&H.requests, req0 + 1, 1000));
    r = h_req();
    CHECK(r.view_w == 1920 && r.view_h == 1080 && r.quality == RC_QUALITY_AUTO && r.monitor == 0 && r.audio == 0);
    req0 = h_get(&H.requests);
    ws_text(&a, " { \"type\" : \"config\", \"quality\":\"low\", \"monitor\":1, \"audio\":true, \"extra\":{\"a\":[1,2]} } ");
    CHECK(h_wait(&H.requests, req0 + 1, 1000));
    r = h_req();
    CHECK(r.quality == RC_QUALITY_LOW && r.monitor == 1 && r.audio == 1 && r.view_w == 1920);
    /* a monitor that does not exist and an unknown quality change nothing;
     * the same view again does not call the host */
    req0 = h_get(&H.requests);
    ws_text(&a, "{\"type\":\"config\",\"quality\":\"ultra\",\"monitor\":7}");
    ws_text(&a, "{\"type\":\"view\",\"w\":1920,\"h\":1080}");
    ws_text(&a, "{\"type\":\"ping\",\"t\":1234.5}");
    CHECK(ws_read_type(&a, &m, "pong", 1000));
    CHECK(msg_has(&m, "{\"type\":\"pong\",\"t\":1234.5,\"s\":"));
    CHECK(h_get(&H.requests) == req0);
    ws_text(&a, "{\"type\":\"ping\",\"t\":\"x\"}");
    CHECK(ws_read_type(&a, &m, "pong", 1000) && msg_has(&m, "\"t\":0,"));

    /* ---- input: valid messages reach the host byte for byte, invalid ones do not */
    in0 = h_get(&H.inputs);
    {
        static const unsigned char bad1[] = {0x10, 1, 2, 3};
        static const unsigned char bad2[] = {0x15, 0xC0, 0x80};
        static const unsigned char bad3[] = {0x99};
        static const unsigned char good[] = {0x10, 0x00, 0x80, 0xFF, 0x7F};
        static const unsigned char text[] = {0x15, 'h', 0xC3, 0xBC};
        ws_send(&a, 2, bad1, sizeof bad1);
        ws_send(&a, 2, bad2, sizeof bad2);
        ws_send(&a, 2, bad3, sizeof bad3);
        ws_text(&a, "not json");
        ws_text(&a, "{\"type\":");
        ws_send(&a, 2, good, sizeof good);
        CHECK(h_wait(&H.inputs, in0 + 1, 1000));
        rc_sleep_ms(30);
        CHECK(h_get(&H.inputs) == in0 + 1);
        rc_mutex_lock(H.mu);
        CHECK(H.last_input_len == sizeof good && memcmp(H.last_input, good, sizeof good) == 0);
        rc_mutex_unlock(H.mu);
        ws_send(&a, 2, text, sizeof text);
        CHECK(h_wait(&H.inputs, in0 + 2, 1000));
        rc_mutex_lock(H.mu);
        CHECK(H.last_input_len == sizeof text && memcmp(H.last_input, text, sizeof text) == 0);
        rc_mutex_unlock(H.mu);
    }

    /* ---- video: nothing before the first keyframe, then stream, init, frames in order */
    rc_server_video_begin(srv, 1280, 720, 60, 2560, 1440, 4000, "Test \"encoder\"");
    CHECK(rc_server_want_frame(srv) == 1);
    key0 = h_get(&H.keyframes);
    send_au(srv, &au, 0, 500); /* no init yet: dropped, a keyframe is asked for */
    CHECK(h_wait(&H.keyframes, key0 + 1, 1000));
    send_au(srv, &au, 1, 3000);
    CHECK(ws_read_op(&a, &m, 1, 1000));
    CHECK(msg_has(&m, "{\"type\":\"stream\",\"gen\":1,\"codec\":\"avc1.640020\",\"w\":1280,\"h\":720,\"fps\":60,"
                      "\"srcW\":2560,\"srcH\":1440,\"kbps\":4000,\"encoder\":\"Test \\\"encoder\\\"\"}"));
    CHECK(ws_read_op(&a, &m, 2, 1000));
    CHECK(m.data.len > 40 && m.data.data[0] == RC_MSG_VIDEO_INIT && le32(m.data.data + 1) == 1);
    CHECK(m.data.len > 40 && memcmp(m.data.data + 9, "ftyp", 4) == 0);
    CHECK(ws_read_bin(&a, &m, RC_MSG_VIDEO_FRAME, 1000));
    CHECK(le32(m.data.data + 1) == 1 && m.data.data[5] == RC_VIDEO_FLAG_KEY);
    CHECK(frame_seq(&m) == 1 && frame_tfdt(&m) == 0);
    for (i = 0; i < 3; i++) send_au(srv, &au, 0, 800);
    ok = 1;
    for (i = 0; i < 3; i++) {
        if (!ws_read_bin(&a, &m, RC_MSG_VIDEO_FRAME, 1000)) ok = 0;
        else if (m.data.data[5] != 0 || frame_seq(&m) != (uint32_t)i + 2 || frame_tfdt(&m) != 1500u * (uint32_t)(i + 1))
            ok = 0;
    }
    CHECK(ok);

    /* ---- pointer */
    {
        unsigned char rgba[4 * 4 * 4];
        memset(rgba, 0x80, sizeof rgba);
        rc_server_cursor_shape(srv, rgba, 4, 4, 1, 2);
        rc_server_cursor_pos(srv, 1, 100, 200);
        rc_server_cursor_pos(srv, 1, 30000, 40000); /* the latest position wins */
        CHECK(ws_read_bin(&a, &m, RC_MSG_CURSOR_SHAPE, 1000));
        CHECK(m.data.len > 20 && m.data.data[1] == 1 && m.data.data[3] == 2 && m.data.data[5] == 4 &&
              m.data.data[7] == 4 && memcmp(m.data.data + 9, "\x89PNG", 4) == 0);
        CHECK(ws_read_bin(&a, &m, RC_MSG_CURSOR_POS, 1000));
        if (m.data.len == 6 && m.data.data[2] == 100) CHECK(ws_read_bin(&a, &m, RC_MSG_CURSOR_POS, 1000));
        CHECK(m.data.len == 6 && m.data.data[1] == 1 && (m.data.data[2] | m.data.data[3] << 8) == 30000 &&
              (m.data.data[4] | m.data.data[5] << 8) == 40000);
    }

    /* ---- page B joins late: stream + init, pointer, then waits for a keyframe */
    key0 = h_get(&H.keyframes);
    CHECK(ws_open(&b, port, head, sizeof head) && strncmp(head, "HTTP/1.1 101", 12) == 0);
    CHECK(ws_read_type(&b, &m, "hello", 1000));
    CHECK(msg_has(&m, "\"name\":\"Display 1 (2560 x 1440)\"") && msg_has(&m, "\"monitor\":0}"));
    CHECK(ws_read_type(&b, &m, "stream", 1000) && msg_has(&m, "\"gen\":1,"));
    CHECK(ws_read_op(&b, &m, 2, 1000) && m.data.data[0] == RC_MSG_VIDEO_INIT);
    CHECK(ws_read_op(&b, &m, 2, 1000) && m.data.data[0] == RC_MSG_CURSOR_SHAPE);
    CHECK(ws_read_op(&b, &m, 2, 1000) && m.data.data[0] == RC_MSG_CURSOR_POS);
    CHECK(h_wait(&H.keyframes, key0 + 1, 1000));
    CHECK(wait_clients(srv, 2, 1000));
    send_au(srv, &au, 0, 700);
    CHECK(ws_read_bin(&a, &m, RC_MSG_VIDEO_FRAME, 1000) && m.data.data[5] == 0 && frame_seq(&m) == 5);
    send_au(srv, &au, 1, 2000);
    CHECK(ws_read_bin(&a, &m, RC_MSG_VIDEO_FRAME, 1000) && m.data.data[5] == 1 && frame_seq(&m) == 6);
    CHECK(ws_read_bin(&b, &m, RC_MSG_VIDEO_FRAME, 1000) && m.data.data[5] == 1 && frame_seq(&m) == 6);

    /* ---- sound: only A asked for it */
    for (i = 0; i < 4800 * 2; i++) {
        int16_t v = (int16_t)(i * 7 - 30000);
        pcm[i * 2] = (unsigned char)(v & 0xFF);
        pcm[i * 2 + 1] = (unsigned char)((v >> 8) & 0xFF);
    }
    {
        int16_t frames[4800 * 2];
        int got = 0, content_ok = 1;
        for (i = 0; i < 4800 * 2; i++) frames[i] = (int16_t)(pcm[i * 2] | (pcm[i * 2 + 1] << 8));
        rc_server_audio(srv, frames, 1000);
        rc_server_audio(srv, frames + 2000, 3800);
        while (got < 10 && ws_read_bin(&a, &m, RC_MSG_AUDIO, 1000)) {
            if (m.data.len != 1 + RC_AUDIO_CHUNK_FRAMES * 4 ||
                memcmp(m.data.data + 1, pcm + (size_t)got * RC_AUDIO_CHUNK_FRAMES * 4, RC_AUDIO_CHUNK_FRAMES * 4) != 0)
                content_ok = 0;
            got++;
        }
        CHECK(got == 10 && content_ok);
        CHECK(!ws_read_bin(&b, &m, RC_MSG_AUDIO, 300));
    }

    /* ---- stats arrive once a second while video flows */
    send_au(srv, &au, 0, 600);
    CHECK(ws_read_type(&a, &m, "stats", 1500) && msg_has(&m, "\"fps\":") && msg_has(&m, "\"kbps\":"));
    CHECK(ws_read_bin(&b, &m, RC_MSG_VIDEO_FRAME, 1000) && m.data.data[5] == 0 && frame_seq(&m) == 7);

    /* ---- the page's own keyframe request */
    key0 = h_get(&H.keyframes);
    ws_text(&b, "{\"type\":\"keyframe\"}");
    CHECK(h_wait(&H.keyframes, key0 + 1, 1000));
    send_au(srv, &au, 0, 600);
    send_au(srv, &au, 1, 600);
    CHECK(ws_read_bin(&b, &m, RC_MSG_VIDEO_FRAME, 1000) && m.data.data[5] == 1); /* the delta was skipped */

    /* ---- WebSocket ping and close from B */
    ws_send(&b, 0x9, "hi", 2);
    CHECK(ws_read_op(&b, &m, 0xA, 1000) && m.data.len == 2 && memcmp(m.data.data, "hi", 2) == 0);
    {
        unsigned char cp[2] = {0x03, 0xE8};
        ws_send(&b, 0x8, cp, 2);
        CHECK(ws_read_op(&b, &m, 0x8, 1000) && m.data.len == 2 && m.data.data[1] == 0xE8);
    }
    ws_close_socket(&b);
    CHECK(wait_clients(srv, 1, 1000));

    /* ---- A goes away without a word: its keys and buttons are released */
    in0 = h_get(&H.inputs);
    ws_close_socket(&a);
    CHECK(wait_clients(srv, 0, 1000));
    CHECK(h_wait(&H.inputs, in0 + 1, 1000));
    rc_mutex_lock(H.mu);
    CHECK(H.last_input_len == 1 && H.last_input[0] == RC_IN_RELEASE_ALL);
    rc_mutex_unlock(H.mu);

    /* ---- backlog: page C does not read; the server stops wanting frames,
     * skips to a keyframe and asks for one once C has caught up */
    {
        int sent = 0, received = 0, gap_ok = 1, saw_gap = 0, key1, frames_after = 0;
        uint32_t last_seq = 0;
        uint64_t end;
        CHECK(ws_open(&c, port, head, sizeof head) && strncmp(head, "HTTP/1.1 101", 12) == 0);
        CHECK(wait_clients(srv, 1, 1000));
        rc_server_video_begin(srv, 1280, 720, 60, 1280, 720, 4000, "x");
        send_au(srv, &au, 1, 200000);
        sent++;
        end = rc_now_ms() + 4000;
        while (rc_now_ms() < end && sent < 400) {
            if (!rc_server_want_frame(srv)) break;
            send_au(srv, &au, 0, 200000);
            sent++;
            rc_sleep_ms(4);
        }
        CHECK(rc_server_want_frame(srv) == 0); /* nobody has room */
        rc_sleep_ms(300);                      /* the backlog is now old */
        key1 = h_get(&H.keyframes);
        for (i = 0; i < 5; i++) send_au(srv, &au, 0, 1000); /* skipped */
        sent += 5;
        /* read everything */
        end = rc_now_ms() + 8000;
        while (rc_now_ms() < end) {
            if (!ws_read_op(&c, &m, 2, 400)) break;
            if (m.data.data[0] != RC_MSG_VIDEO_FRAME) continue;
            received++;
            if (frame_seq(&m) != last_seq + 1) {
                saw_gap = 1;
                if (m.data.data[5] != 1) gap_ok = 0;
            }
            last_seq = frame_seq(&m);
        }
        CHECK(received > 0 && received < sent);
        CHECK(h_wait(&H.keyframes, key1 + 1, 1500)); /* caught up: a keyframe is asked for */
        CHECK(rc_server_want_frame(srv) == 1);
        send_au(srv, &au, 0, 1000); /* still waiting for a keyframe: skipped */
        send_au(srv, &au, 1, 1000);
        sent += 2;
        while (ws_read_op(&c, &m, 2, 500)) {
            if (m.data.data[0] != RC_MSG_VIDEO_FRAME) continue;
            frames_after++;
            if (frame_seq(&m) != last_seq + 1) {
                saw_gap = 1;
                if (m.data.data[5] != 1) gap_ok = 0;
            }
            last_seq = frame_seq(&m);
        }
        CHECK(frames_after == 1 && last_seq == (uint32_t)sent);
        CHECK(saw_gap && gap_ok);
        printf("backlog test: %d frames of 200 KB pushed before the server stopped wanting more, %d delivered, "
               "%d skipped\n",
               sent - 7, received, sent - received - frames_after);
    }

    /* ---- at most RC_SERVER_MAX_CLIENTS pages */
    {
        wsc more[RC_SERVER_MAX_CLIENTS];
        int opened = 0;
        for (i = 0; i < RC_SERVER_MAX_CLIENTS - 1; i++) {
            if (ws_open(&more[i], port, head, sizeof head) && strncmp(head, "HTTP/1.1 101", 12) == 0) opened++;
        }
        CHECK(opened == RC_SERVER_MAX_CLIENTS - 1);
        CHECK(wait_clients(srv, RC_SERVER_MAX_CLIENTS, 1000));
        CHECK(ws_open(&more[RC_SERVER_MAX_CLIENTS - 1], port, head, sizeof head));
        CHECK(ws_read_type(&more[RC_SERVER_MAX_CLIENTS - 1], &m, "bye", 1000) && msg_has(&m, "\"reason\":\"full\""));
        CHECK(ws_read_op(&more[RC_SERVER_MAX_CLIENTS - 1], &m, 8, 1000) && m.data.len >= 2 &&
              m.data.data[0] * 256 + m.data.data[1] == 1013);
        CHECK(wait_clients(srv, RC_SERVER_MAX_CLIENTS, 500));
        for (i = 0; i < RC_SERVER_MAX_CLIENTS; i++) ws_close_socket(&more[i]);
        ws_close_socket(&c);
        CHECK(wait_clients(srv, 0, 1000));
    }

    rc_buf_free(&au);
    rc_buf_free(&m.data);
}

static void test_stop(rc_server *srv, int port) {
    char head[1024];
    wsc c;
    wsmsg m;
    int got = 0;
    rc_buf_init(&m.data);
    CHECK(ws_open(&c, port, head, sizeof head));
    CHECK(wait_clients(srv, 1, 1000));
    rc_server_stop(srv);
    CHECK(ws_read_type(&c, &m, "bye", 1000) && msg_has(&m, "\"reason\":\"quit\""));
    if (ws_read_op(&c, &m, 0x8, 1000) && m.data.len >= 2) got = m.data.data[0] * 256 + m.data.data[1];
    CHECK(got == 1001);
    CHECK(h_get(&H.clients) == 0);
    ws_close_socket(&c);
    rc_buf_free(&m.data);
}

void test_engine(void) {
    char err[256] = "";
    rc_server *srv = NULL, *again;
    rc_server_host host;
    int port = 0, p;
    uint64_t t0 = rc_now_ms();

#ifdef _WIN32
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
#endif
    test_os();
    test_netif();

    memset(&H, 0, sizeof H);
    H.mu = rc_mutex_new();
    host.user = &H;
    host.input = h_input;
    host.stream_request = h_stream;
    host.keyframe = h_key;
    host.clients = h_clients;

    CHECK(rc_server_start(0, "x", &host, err, sizeof err) == NULL);
    for (p = 28770; p < 28870 && !srv; p++) {
        srv = rc_server_start(p, "Test\\host", &host, err, sizeof err);
        if (srv) port = p;
    }
    CHECK(srv != NULL);
    if (!srv) return;

    again = rc_server_start(port, "x", &host, err, sizeof err);
    CHECK(again == NULL);
    CHECK(strstr(err, "is in use by another program.") != NULL);
    if (again) rc_server_stop(again);

    test_http(port);
    test_pages(srv, port);
    test_stop(srv, port);
    rc_mutex_free(H.mu);
    printf("engine tests took %lu ms\n", (unsigned long)(rc_now_ms() - t0));
}
