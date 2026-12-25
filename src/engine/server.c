/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The server: one network thread with select() serves the page, the icon,
 * the manifest and the WebSocket. The media pipeline's threads only build
 * messages (MP4 fragments, PNG, sound chunks) and queue them under a short
 * lock, then wake the network thread through a loopback socket; every
 * socket operation happens on the network thread, so the pipeline never
 * waits for the network.
 *
 * Flow control works per page: every video frame and sound chunk put in a
 * page's output is remembered with the byte position where it ends. The
 * bytes the socket has taken tell how many of them are still unsent, so
 * the server knows each page's backlog in milliseconds and skips whole
 * frames (up to the next keyframe) instead of letting delay build up.
 */
#ifdef _WIN32
/* Room for the listening socket, the wake-up socket and every client. */
#define FD_SETSIZE 128
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define SEND_FLAGS 0
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/client_page.h"
#include "core/h264.h"
#include "core/http.h"
#include "core/icon.h"
#include "core/mp4.h"
#include "core/png.h"
#include "core/proto.h"
#include "core/rcbuf.h"
#include "core/ws.h"
#include "engine/os.h"
#include "engine/server.h"
#include "version.h"

#define MAX_CONNS 32          /* pages plus plain HTTP requests */
#define HANDSHAKE_MS 10000    /* a request (or the upgrade) must arrive by then */
#define PING_MS 5000          /* WebSocket ping when the page is quiet */
#define IDLE_MS 20000         /* nothing received from a page: it is gone */
#define CLOSE_LINGER_MS 2000  /* waiting for the peer after our close */
#define STOP_LINGER_MS 500    /* the same, while stopping */
#define SEND_BUFFER (256 * 1024) /* socket send buffer; what sits there counts as sent */
#define QUEUE_MAX_VIDEO 30    /* frames waiting for the network thread */
#define QUEUE_MAX_AUDIO 50    /* half a second of sound chunks */
#define AUDIO_MAX_BEHIND_MS 200
#define AUDIO_CHUNK_MS 10
#define TRACK_MAX 256         /* unsent frames and chunks remembered per page */
#define KEY_REQUEST_MS 300    /* least time between two keyframe requests of a page */
#define GARBAGE_MAX 64        /* invalid messages from a page before it is closed */
#define ICON_SIZE 192

static const char common_headers[] = "Referrer-Policy: no-referrer\r\n";
static const char page_headers[] =
    "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
    "img-src 'self' data: blob:; media-src 'self' blob: mediastream:; connect-src 'self' ws: wss:; "
    "manifest-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n"
    "Referrer-Policy: no-referrer\r\n"
    "X-Frame-Options: DENY\r\n";

/* ---- what the producers hand to the network thread --------------------- */

enum { Q_INIT, Q_FRAME, Q_AUDIO };

typedef struct qitem {
    struct qitem *next;
    int kind;
    uint32_t gen;
    int key;
    int fps;
    rc_buf data;   /* the binary message (type byte first) */
    rc_buf text;   /* Q_INIT: the "stream" JSON */
} qitem;

/* ---- connections ------------------------------------------------------- */

enum { C_HTTP, C_WS, C_CLOSING };
enum { T_VIDEO, T_AUDIO };

typedef struct track {
    uint64_t end;  /* byte position (of all bytes ever queued) where it ends */
    uint64_t t;    /* when it was queued */
    int kind;
} track;

typedef struct conn {
    sock_t fd;
    int state;
    int shut;          /* our sending side is shut down */
    rc_buf in, out;
    size_t out_off;    /* bytes of out already sent */
    uint64_t sent;     /* bytes sent since the connection opened */
    uint64_t t_start;  /* accepted, or last response on a kept-alive connection */
    uint64_t t_rx;     /* last byte received */
    uint64_t t_ping;   /* last ping sent */
    uint64_t t_close;  /* entered C_CLOSING */
    uint32_t addr;     /* peer IPv4, host order */

    /* Pages only. */
    int page;          /* counted as a page (handshake done, not refused) */
    int view_w, view_h;
    int audio;
    uint32_t gen;      /* generation whose init segment it has; 0 none */
    int need_key;      /* skipping frames until a keyframe */
    uint64_t t_key_req;
    int sent_input;
    int garbage;
    track tr[TRACK_MAX];
    int tr_head, tr_count;
    int n_video, n_audio; /* unsent frames and chunks among tr */
    int st_frames;     /* video frames sent this second, for "stats" */
    uint64_t st_bytes;
} conn;

struct rc_server {
    rc_thread *thread;
    sock_t listen_fd;
    sock_t wake_r, wake_w;
    char host[256];
    rc_server_host cb;
    rc_buf page;       /* the page with version and name filled in */
    rc_buf icon;       /* PNG */
    rc_buf manifest;

    /* Shared, under mu. */
    rc_mutex *mu;
    qitem *q_head, *q_tail;
    int q_video, q_audio;
    int wake_pending;
    int quit;
    rc_monitor *monitors;
    int n_monitors, cur_monitor;
    int monitors_changed;
    int pos_dirty;
    uint8_t pos_msg[6];
    int shape_dirty;
    rc_buf shape_msg;
    int key_wanted;    /* a producer needs a keyframe */
    int clients;
    int room;          /* some page can take another frame */
    int any_audio;
    double info_fps, info_kbps;
    char peer[64];

    /* Video producer side, under vmu (taken before mu). */
    rc_mutex *vmu;
    uint32_t v_gen;
    int v_w, v_h, v_fps, v_src_w, v_src_h, v_kbps;
    char v_encoder[96];
    int v_have_init;
    int v_skip_to_key;
    uint64_t v_index;  /* frames of this generation so far */
    rc_buf v_sample, v_seg;

    /* Sound producer side, under amu (taken before mu). */
    rc_mutex *amu;
    int16_t acc[RC_AUDIO_CHUNK_FRAMES * RC_AUDIO_CHANNELS];
    size_t acc_frames;

    /* Network thread only. */
    conn *conns[MAX_CONNS];
    int nconns;
    uint32_t cur_gen;
    int cur_fps;
    rc_buf cur_stream; /* "stream" JSON of cur_gen */
    rc_buf cur_init;   /* VIDEO_INIT message of cur_gen */
    rc_buf cur_shape;  /* last CURSOR_SHAPE message */
    uint8_t cur_pos[6];
    int have_pos;
    rc_monitor *net_monitors;
    int net_n_monitors, net_cur_monitor;
    int cfg_quality, cfg_monitor; /* -1: no page chose a monitor */
    rc_stream_req last_req;
    int req_sent;
    int last_clients;
    uint64_t sec_start;
    int sec_frames;
    uint64_t sec_bytes;
    rc_buf scratch;
};

static int wsa_started;

/* ---- sockets ------------------------------------------------------------ */

static int sock_error(void) {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static int would_block(int e) {
#ifdef _WIN32
    return e == WSAEWOULDBLOCK || e == WSAEINTR || e == WSAEINPROGRESS;
#else
    return e == EAGAIN || e == EWOULDBLOCK || e == EINTR;
#endif
}

static void sock_close(sock_t fd) {
    if (fd == BAD_SOCK) return;
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

static void sock_shutdown_send(sock_t fd) {
#ifdef _WIN32
    shutdown(fd, SD_SEND);
#else
    shutdown(fd, SHUT_WR);
#endif
}

/* Non-blocking, and not inherited by programs the window starts. */
static void sock_prepare(sock_t fd) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(fd, FIONBIO, &on);
    SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0);
#else
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
    {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
#endif
#endif
}

static long sock_send(sock_t fd, const unsigned char *p, size_t n) {
    int chunk = n > 262144 ? 262144 : (int)n;
    return (long)send(fd, (const char *)p, chunk, SEND_FLAGS);
}

static long sock_recv(sock_t fd, unsigned char *p, size_t n) {
    return (long)recv(fd, (char *)p, (int)n, 0);
}

/* A wake-up channel for select(): two connected UDP sockets on the
 * loopback address (Windows' select() takes sockets only; the same works
 * on POSIX). */
static int wake_open(rc_server *s) {
    struct sockaddr_in a, b;
#ifdef _WIN32
    int len = (int)sizeof a;
#else
    socklen_t len = sizeof a;
#endif
    s->wake_r = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    s->wake_w = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s->wake_r == BAD_SOCK || s->wake_w == BAD_SOCK) return 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    b = a;
    if (bind(s->wake_r, (struct sockaddr *)&a, sizeof a) != 0) return 0;
    if (getsockname(s->wake_r, (struct sockaddr *)&a, &len) != 0) return 0;
    if (bind(s->wake_w, (struct sockaddr *)&b, sizeof b) != 0) return 0;
    len = sizeof b;
    if (getsockname(s->wake_w, (struct sockaddr *)&b, &len) != 0) return 0;
    if (connect(s->wake_w, (struct sockaddr *)&a, sizeof a) != 0) return 0;
    if (connect(s->wake_r, (struct sockaddr *)&b, sizeof b) != 0) return 0;
    sock_prepare(s->wake_r);
    sock_prepare(s->wake_w);
    return 1;
}

/* Called with mu held. One datagram per batch is enough to end select(). */
static void wake_locked(rc_server *s) {
    char c = 1;
    if (s->wake_pending) return;
    s->wake_pending = 1;
    send(s->wake_w, &c, 1, 0);
}

static void wake_drain(rc_server *s) {
    char tmp[64];
    while (recv(s->wake_r, tmp, (int)sizeof tmp, 0) > 0) {
    }
}

/* ---- JSON ---------------------------------------------------------------- */

static void json_string(rc_buf *b, const char *str) {
    const unsigned char *p = (const unsigned char *)str;
    rc_buf_puts(b, "\"");
    for (; *p; p++) {
        switch (*p) {
        case '"': rc_buf_puts(b, "\\\""); break;
        case '\\': rc_buf_puts(b, "\\\\"); break;
        case '\n': rc_buf_puts(b, "\\n"); break;
        case '\r': rc_buf_puts(b, "\\r"); break;
        case '\t': rc_buf_puts(b, "\\t"); break;
        default:
            if (*p < 0x20) rc_buf_printf(b, "\\u%04x", (unsigned)*p);
            else rc_buf_put(b, p, 1); /* UTF-8 passes through */
        }
    }
    rc_buf_puts(b, "\"");
}

/* A small reader for the page's flat JSON objects. Values are found by
 * key at the top level; nested values are skipped whole. */
typedef struct jval {
    const char *p; /* the value's text */
    size_t n;
    int kind;      /* 's' string (p/n without quotes), 'n' number, 't' true, 'f' false, 'z' null, 'o' other */
} jval;

static size_t j_ws(const char *s, size_t n, size_t i) {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
    return i;
}

/* Index after the string that starts at s[i] == '"', or 0 on error. */
static size_t j_string_end(const char *s, size_t n, size_t i) {
    for (i++; i < n; i++) {
        if (s[i] == '\\') i++;
        else if (s[i] == '"') return i + 1;
        else if ((unsigned char)s[i] < 0x20) return 0;
    }
    return 0;
}

/* Index after the value at s[i], or 0 on error. */
static size_t j_value_end(const char *s, size_t n, size_t i, int depth) {
    if (i >= n || depth > 8) return 0;
    if (s[i] == '"') return j_string_end(s, n, i);
    if (s[i] == '{' || s[i] == '[') {
        char close = s[i] == '{' ? '}' : ']';
        i = j_ws(s, n, i + 1);
        if (i < n && s[i] == close) return i + 1;
        for (;;) {
            if (close == '}') {
                if (i >= n || s[i] != '"') return 0;
                i = j_string_end(s, n, i);
                if (!i) return 0;
                i = j_ws(s, n, i);
                if (i >= n || s[i] != ':') return 0;
                i = j_ws(s, n, i + 1);
            }
            i = j_value_end(s, n, i, depth + 1);
            if (!i) return 0;
            i = j_ws(s, n, i);
            if (i < n && s[i] == ',') {
                i = j_ws(s, n, i + 1);
                continue;
            }
            if (i < n && s[i] == close) return i + 1;
            return 0;
        }
    }
    if ((s[i] >= '0' && s[i] <= '9') || s[i] == '-') {
        size_t st = i;
        while (i < n && ((s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '+' || s[i] == '.' ||
                         s[i] == 'e' || s[i] == 'E'))
            i++;
        return i > st ? i : 0;
    }
    if (n - i >= 4 && memcmp(s + i, "true", 4) == 0) return i + 4;
    if (n - i >= 5 && memcmp(s + i, "false", 5) == 0) return i + 5;
    if (n - i >= 4 && memcmp(s + i, "null", 4) == 0) return i + 4;
    return 0;
}

/* Checks that s is one JSON object; finds key's value (keys compared
 * as written, which is enough for the plain ASCII keys of the protocol).
 * Returns 1 if the object is valid and the key is there, 0 if absent,
 * -1 if the text is not an object. */
static int j_get(const char *s, size_t n, const char *key, jval *v) {
    size_t i = j_ws(s, n, 0), kl = strlen(key);
    int found = 0;
    if (i >= n || s[i] != '{') return -1;
    i = j_ws(s, n, i + 1);
    if (i < n && s[i] == '}') return j_ws(s, n, i + 1) == n ? 0 : -1;
    for (;;) {
        size_t ks, ke, vs, ve;
        if (i >= n || s[i] != '"') return -1;
        ks = i + 1;
        ke = j_string_end(s, n, i);
        if (!ke) return -1;
        i = j_ws(s, n, ke);
        if (i >= n || s[i] != ':') return -1;
        vs = j_ws(s, n, i + 1);
        ve = j_value_end(s, n, vs, 0);
        if (!ve) return -1;
        if (!found && ke - 1 - ks == kl && memcmp(s + ks, key, kl) == 0) {
            found = 1;
            v->p = s + vs;
            v->n = ve - vs;
            switch (s[vs]) {
            case '"':
                v->kind = 's';
                v->p++;
                v->n -= 2;
                break;
            case 't': v->kind = 't'; break;
            case 'f': v->kind = 'f'; break;
            case 'n': v->kind = 'z'; break;
            case '{':
            case '[': v->kind = 'o'; break;
            default: v->kind = 'n';
            }
        }
        i = j_ws(s, n, ve);
        if (i < n && s[i] == ',') {
            i = j_ws(s, n, i + 1);
            continue;
        }
        if (i < n && s[i] == '}') return j_ws(s, n, i + 1) == n ? found : -1;
        return -1;
    }
}

static int j_is(const jval *v, const char *str) {
    size_t l = strlen(str);
    return v->kind == 's' && v->n == l && memcmp(v->p, str, l) == 0;
}

/* An integer value, clamped to lo..hi; 0 if it is not a number. */
static int j_int(const jval *v, long lo, long hi, long *out) {
    char tmp[32];
    double d;
    if (v->kind != 'n' || v->n >= sizeof tmp) return 0;
    memcpy(tmp, v->p, v->n);
    tmp[v->n] = '\0';
    d = strtod(tmp, NULL);
    if (!(d == d)) return 0;
    if (d < (double)lo) d = (double)lo;
    if (d > (double)hi) d = (double)hi;
    *out = (long)d;
    return 1;
}

/* ---- queue ---------------------------------------------------------------- */

static qitem *item_new(int kind) {
    qitem *it = rc_xcalloc(1, sizeof *it);
    it->kind = kind;
    rc_buf_init(&it->data);
    rc_buf_init(&it->text);
    return it;
}

static void item_free(qitem *it) {
    rc_buf_free(&it->data);
    rc_buf_free(&it->text);
    free(it);
}

static void free_queue(qitem *it) {
    while (it) {
        qitem *next = it->next;
        item_free(it);
        it = next;
    }
}

/* Called with mu held. */
static void enqueue_locked(rc_server *s, qitem *it) {
    it->next = NULL;
    if (s->q_tail) s->q_tail->next = it;
    else s->q_head = it;
    s->q_tail = it;
    if (it->kind == Q_FRAME) s->q_video++;
    if (it->kind == Q_AUDIO) s->q_audio++;
    wake_locked(s);
}

/* ---- connections ---------------------------------------------------------- */

static conn *conn_new(sock_t fd, uint32_t addr, uint64_t now) {
    conn *c = rc_xcalloc(1, sizeof *c);
    c->fd = fd;
    c->state = C_HTTP;
    c->addr = addr;
    rc_buf_init(&c->in);
    rc_buf_init(&c->out);
    c->t_start = c->t_rx = c->t_ping = now;
    return c;
}

static void conn_free(conn *c) {
    sock_close(c->fd);
    rc_buf_free(&c->in);
    rc_buf_free(&c->out);
    free(c);
}

static void begin_close(conn *c, uint64_t now) {
    if (c->state == C_CLOSING) return;
    c->state = C_CLOSING;
    c->t_close = now;
    rc_buf_clear(&c->in);
}

static size_t pending_bytes(const conn *c) {
    return c->out.len - c->out_off;
}

/* Forgets the frames and chunks the socket has taken. */
static void track_update(conn *c) {
    while (c->tr_count > 0 && c->tr[c->tr_head].end <= c->sent) {
        if (c->tr[c->tr_head].kind == T_VIDEO) c->n_video--;
        else c->n_audio--;
        c->tr_head = (c->tr_head + 1) % TRACK_MAX;
        c->tr_count--;
    }
}

/* Remembers the message just appended to c->out. */
static void track_add(conn *c, int kind, uint64_t now) {
    track *t;
    if (c->tr_count >= TRACK_MAX) return; /* track_full() kept this from happening */
    t = &c->tr[(c->tr_head + c->tr_count) % TRACK_MAX];
    t->end = c->sent + pending_bytes(c);
    t->t = now;
    t->kind = kind;
    c->tr_count++;
    if (kind == T_VIDEO) c->n_video++;
    else c->n_audio++;
}

/* The page's unsent video in milliseconds: the larger of the frames'
 * nominal length and the age of the oldest one still waiting. */
static uint64_t video_backlog_ms(const conn *c, int fps, uint64_t now) {
    uint64_t nominal, age = 0;
    int i;
    if (c->n_video == 0) return 0;
    nominal = (uint64_t)c->n_video * 1000u / (uint64_t)(fps > 0 ? fps : 60);
    for (i = 0; i < c->tr_count; i++) {
        const track *t = &c->tr[(c->tr_head + i) % TRACK_MAX];
        if (t->kind == T_VIDEO) {
            age = now > t->t ? now - t->t : 0;
            break;
        }
    }
    return nominal > age ? nominal : age;
}

static void put_text(conn *c, const rc_buf *b) {
    rc_ws_frame(&c->out, RC_WS_TEXT, b->data, b->len);
}

static void put_text_str(conn *c, const char *str) {
    rc_ws_frame(&c->out, RC_WS_TEXT, str, strlen(str));
}

/* Sends what fits without blocking; returns 0 when the connection broke. */
static int conn_flush(conn *c) {
    while (c->out_off < c->out.len) {
        long n = sock_send(c->fd, c->out.data + c->out_off, c->out.len - c->out_off);
        if (n > 0) {
            c->out_off += (size_t)n;
            c->sent += (uint64_t)n;
        } else {
            if (!(n < 0 && would_block(sock_error()))) return 0;
            break;
        }
    }
    if (c->out_off == c->out.len) {
        rc_buf_clear(&c->out);
        c->out_off = 0;
    } else if (c->out_off >= 65536 && c->out_off >= c->out.len / 2) {
        rc_buf_consume(&c->out, c->out_off);
        c->out_off = 0;
    }
    track_update(c);
    return 1;
}

static int count_pages(const rc_server *s) {
    int i, n = 0;
    for (i = 0; i < s->nconns; i++) n += s->conns[i]->state == C_WS && s->conns[i]->page;
    return n;
}

/* ---- messages to pages -------------------------------------------------- */

static void monitors_json(rc_buf *b, const rc_monitor *m, int n) {
    int i;
    rc_buf_puts(b, "[");
    for (i = 0; i < n; i++) {
        rc_buf_printf(b, "%s{\"id\":%d,\"name\":", i ? "," : "", m[i].id);
        json_string(b, m[i].name);
        rc_buf_printf(b, ",\"w\":%d,\"h\":%d,\"primary\":%s}", m[i].w, m[i].h, m[i].primary ? "true" : "false");
    }
    rc_buf_puts(b, "]");
}

static void send_hello(rc_server *s, conn *c) {
    rc_buf *b = &s->scratch;
    rc_buf_clear(b);
    rc_buf_printf(b, "{\"type\":\"hello\",\"proto\":%d,\"version\":", RC_PROTO_VERSION);
    json_string(b, RC_VERSION_STR);
    rc_buf_puts(b, ",\"name\":");
    json_string(b, RC_APP_NAME);
    rc_buf_puts(b, ",\"host\":");
    json_string(b, s->host);
    rc_buf_puts(b, ",\"monitors\":");
    monitors_json(b, s->net_monitors, s->net_n_monitors);
    rc_buf_printf(b, ",\"monitor\":%d}", s->net_cur_monitor);
    put_text(c, b);
}

static void send_bye(conn *c, const char *reason, int code, uint64_t now) {
    char msg[64];
    snprintf(msg, sizeof msg, "{\"type\":\"bye\",\"reason\":\"%s\"}", reason);
    put_text_str(c, msg);
    rc_ws_close_frame(&c->out, code, reason);
    begin_close(c, now);
}

/* ---- the stream wishes -------------------------------------------------- */

static int monitor_exists(const rc_server *s, int id) {
    int i;
    for (i = 0; i < s->net_n_monitors; i++) {
        if (s->net_monitors[i].id == id) return 1;
    }
    return 0;
}

static void merged_request(const rc_server *s, rc_stream_req *r) {
    int i;
    long best = -1;
    memset(r, 0, sizeof *r);
    r->quality = s->cfg_quality;
    r->monitor = s->cfg_monitor >= 0 && monitor_exists(s, s->cfg_monitor) ? s->cfg_monitor : s->net_cur_monitor;
    for (i = 0; i < s->nconns; i++) {
        const conn *c = s->conns[i];
        if (c->state != C_WS || !c->page) continue;
        if ((long)c->view_w * c->view_h > best) {
            best = (long)c->view_w * c->view_h;
            r->view_w = c->view_w;
            r->view_h = c->view_h;
        }
        if (c->audio) r->audio = 1;
    }
}

/* Calls the host when the number of pages or the merged wishes changed.
 * Runs on the network thread with no lock held. */
static void update_host(rc_server *s) {
    int n = count_pages(s);
    rc_stream_req r;
    int first = n > 0 && s->last_clients == 0;
    if (n != s->last_clients) {
        s->last_clients = n;
        rc_mutex_lock(s->mu);
        s->clients = n;
        rc_mutex_unlock(s->mu);
        if (s->cb.clients) s->cb.clients(s->cb.user, n);
    }
    if (n == 0) {
        s->req_sent = 0;
        return;
    }
    merged_request(s, &r);
    rc_mutex_lock(s->mu);
    s->any_audio = r.audio;
    rc_mutex_unlock(s->mu);
    if (first || !s->req_sent || memcmp(&r, &s->last_req, sizeof r) != 0) {
        s->last_req = r;
        s->req_sent = 1;
        if (s->cb.stream_request) s->cb.stream_request(s->cb.user, &r);
    }
}

static void ask_keyframe(rc_server *s, conn *c, uint64_t now) {
    c->t_key_req = now;
    if (s->cb.keyframe) s->cb.keyframe(s->cb.user);
}

/* ---- HTTP ----------------------------------------------------------------- */

static void respond_error(conn *c, int status, const char *extra, uint64_t now) {
    char headers[256];
    char body[128];
    snprintf(body, sizeof body, "%d %s\n", status, rc_http_reason(status));
    snprintf(headers, sizeof headers, "%s%sConnection: close\r\n", common_headers, extra ? extra : "");
    rc_http_response(&c->out, status, "text/plain; charset=utf-8", body, strlen(body), headers);
    begin_close(c, now);
}

static void respond_file(conn *c, const rc_http_request *req, const char *type, const rc_buf *body,
                         const char *extra, uint64_t now) {
    char headers[1024];
    size_t before;
    snprintf(headers, sizeof headers, "%s%s", extra, req->keep_alive ? "" : "Connection: close\r\n");
    before = c->out.len;
    rc_http_response(&c->out, 200, type, body->data, body->len, headers);
    if (strcmp(req->method, "HEAD") == 0) c->out.len = before + (c->out.len - before - body->len);
    if (req->keep_alive) c->t_start = now;
    else begin_close(c, now);
}

static void handle_ws_bytes(rc_server *s, conn *c, uint64_t now);

static void open_page(rc_server *s, conn *c, uint64_t now) {
    char addr[32];
    c->state = C_WS;
    c->t_rx = c->t_ping = now;
    if (count_pages(s) >= RC_SERVER_MAX_CLIENTS) {
        send_bye(c, "full", 1013, now);
        return;
    }
    c->page = 1;
    send_hello(s, c);
    snprintf(addr, sizeof addr, "%u.%u.%u.%u", (unsigned)(c->addr >> 24), (unsigned)(c->addr >> 16) & 255u,
             (unsigned)(c->addr >> 8) & 255u, (unsigned)c->addr & 255u);
    rc_mutex_lock(s->mu);
    snprintf(s->peer, sizeof s->peer, "%s", addr);
    rc_mutex_unlock(s->mu);
    if (s->cur_gen && s->cur_init.len) {
        /* A late joiner gets the running generation and waits for its next keyframe. */
        put_text(c, &s->cur_stream);
        rc_ws_frame(&c->out, RC_WS_BINARY, s->cur_init.data, s->cur_init.len);
        c->gen = s->cur_gen;
        c->need_key = 1;
        ask_keyframe(s, c, now);
    }
    if (s->cur_shape.len) rc_ws_frame(&c->out, RC_WS_BINARY, s->cur_shape.data, s->cur_shape.len);
    if (s->have_pos) rc_ws_frame(&c->out, RC_WS_BINARY, s->cur_pos, sizeof s->cur_pos);
    update_host(s);
}

static void handle_http(rc_server *s, conn *c, uint64_t now) {
    while (c->state == C_HTTP && c->in.len > 0) {
        rc_http_request req;
        int head = rc_http_parse((const char *)c->in.data, c->in.len, &req);
        if (head == 0) return;
        if (head == -2) {
            respond_error(c, 431, NULL, now);
            return;
        }
        if (head < 0) {
            respond_error(c, 400, NULL, now);
            return;
        }
        if (strcmp(req.method, "GET") != 0 && strcmp(req.method, "HEAD") != 0) {
            respond_error(c, 405, "Allow: GET, HEAD\r\n", now);
        } else if (strcmp(req.path, "/") == 0 || strcmp(req.path, "/index.html") == 0) {
            respond_file(c, &req, "text/html; charset=utf-8", &s->page, page_headers, now);
        } else if (strcmp(req.path, "/icon.png") == 0) {
            respond_file(c, &req, "image/png", &s->icon, common_headers, now);
        } else if (strcmp(req.path, "/manifest.json") == 0) {
            respond_file(c, &req, "application/manifest+json", &s->manifest, common_headers, now);
        } else if (strcmp(req.path, "/ws") == 0) {
            if (strcmp(req.method, "GET") != 0 || !req.upgrade_websocket || !req.ws_key[0] ||
                       req.ws_version != 13) {
                respond_error(c, 426, "Upgrade: websocket\r\nSec-WebSocket-Version: 13\r\n", now);
            } else {
                rc_buf_consume(&c->in, (size_t)head);
                rc_ws_handshake_response(&c->out, req.ws_key);
                open_page(s, c, now);
                handle_ws_bytes(s, c, now); /* frames sent right behind the request */
                return;
            }
        } else {
            respond_error(c, 404, NULL, now);
        }
        if (c->state == C_HTTP) rc_buf_consume(&c->in, (size_t)head);
    }
}

/* ---- WebSocket ------------------------------------------------------------ */

/* The payload length a frame header declares, or 0 while incomplete;
 * tells "too big" (1009) apart from other protocol errors (1002). */
static unsigned long long declared_length(const unsigned char *b, size_t len) {
    unsigned long long n;
    int i;
    if (len < 2) return 0;
    n = b[1] & 0x7F;
    if (n == 126) {
        if (len < 4) return 0;
        return ((unsigned long long)b[2] << 8) | b[3];
    }
    if (n == 127) {
        if (len < 10) return 0;
        n = 0;
        for (i = 0; i < 8; i++) n = (n << 8) | b[2 + i];
    }
    return n;
}

static void garbage(conn *c, uint64_t now) {
    if (++c->garbage > GARBAGE_MAX && c->state == C_WS) {
        rc_ws_close_frame(&c->out, 1008, "Invalid messages");
        begin_close(c, now);
    }
}

static const char *const quality_names[] = {"auto", "high", "medium", "low"};

static void handle_text(rc_server *s, conn *c, const char *p, size_t n, uint64_t now) {
    jval type, v;
    long num;
    if (j_get(p, n, "type", &type) != 1 || type.kind != 's') {
        garbage(c, now);
        return;
    }
    if (j_is(&type, "view")) {
        long w = 0, h = 0;
        if (j_get(p, n, "w", &v) == 1 && j_int(&v, 0, 16384, &num)) w = num;
        if (j_get(p, n, "h", &v) == 1 && j_int(&v, 0, 16384, &num)) h = num;
        c->view_w = (int)w;
        c->view_h = (int)h;
        update_host(s);
    } else if (j_is(&type, "config")) {
        int i;
        if (j_get(p, n, "quality", &v) == 1) {
            for (i = 0; i < 4; i++) {
                if (j_is(&v, quality_names[i])) s->cfg_quality = i;
            }
        }
        if (j_get(p, n, "monitor", &v) == 1 && j_int(&v, 0, 1000000, &num) && monitor_exists(s, (int)num))
            s->cfg_monitor = (int)num;
        if (j_get(p, n, "audio", &v) == 1 && (v.kind == 't' || v.kind == 'f')) c->audio = v.kind == 't';
        update_host(s);
    } else if (j_is(&type, "keyframe")) {
        if (c->gen && c->gen == s->cur_gen) {
            c->need_key = 1;
            if (now - c->t_key_req >= KEY_REQUEST_MS / 2 || c->t_key_req == 0) ask_keyframe(s, c, now);
        }
    } else if (j_is(&type, "ping")) {
        char msg[96];
        char t[40] = "0";
        if (j_get(p, n, "t", &v) == 1 && v.kind == 'n' && v.n < sizeof t) {
            char *end;
            memcpy(t, v.p, v.n);
            t[v.n] = '\0';
            strtod(t, &end);
            if (end != t + v.n) memcpy(t, "0", 2); /* echoed as is, so it must be a valid number */
        }
        snprintf(msg, sizeof msg, "{\"type\":\"pong\",\"t\":%s,\"s\":%lu}", t,
                 (unsigned long)(rc_now_ms() & 0xFFFFFFFFu));
        put_text_str(c, msg);
    }
    /* Unknown types are ignored: a newer page may know more. */
}

static void handle_binary(rc_server *s, conn *c, const unsigned char *p, size_t n, uint64_t now) {
    rc_input in;
    if (!rc_input_parse(p, n, &in)) {
        garbage(c, now);
        return;
    }
    c->sent_input = 1;
    if (s->cb.input) s->cb.input(s->cb.user, p, n);
}

static void handle_ws_bytes(rc_server *s, conn *c, uint64_t now) {
    while (c->state == C_WS && c->in.len > 0) {
        rc_ws_frame_info f;
        long n = rc_ws_parse(c->in.data, c->in.len, &f);
        if (n == 0) return;
        if (n < 0) {
            int code = declared_length(c->in.data, c->in.len) > RC_WS_MAX_CLIENT_PAYLOAD ? 1009 : 1002;
            rc_ws_close_frame(&c->out, code, NULL);
            begin_close(c, now);
            return;
        }
        if (f.opcode == RC_WS_PING) {
            rc_ws_frame(&c->out, RC_WS_PONG, f.payload, f.payload_len);
        } else if (f.opcode == RC_WS_CLOSE) {
            /* Echo the status code, as RFC 6455 section 5.5.1 suggests. */
            rc_ws_frame(&c->out, RC_WS_CLOSE, f.payload, f.payload_len >= 2 ? 2 : 0);
            begin_close(c, now);
            return;
        } else if (c->page && f.fin && f.opcode == RC_WS_TEXT) {
            handle_text(s, c, (const char *)f.payload, f.payload_len, now);
        } else if (c->page && f.fin && f.opcode == RC_WS_BINARY) {
            handle_binary(s, c, f.payload, f.payload_len, now);
        } else if (f.opcode != RC_WS_PONG) {
            /* Fragmented messages: the page never sends them. */
            garbage(c, now);
        }
        if (c->state == C_WS) rc_buf_consume(&c->in, (size_t)n);
    }
}

/* ---- reading -------------------------------------------------------------- */

static void conn_read(rc_server *s, conn *c, uint64_t now, int *dead) {
    unsigned char tmp[8192];
    int rounds;
    for (rounds = 0; rounds < 16; rounds++) {
        long n = sock_recv(c->fd, tmp, sizeof tmp);
        if (n == 0) {
            *dead = 1;
            return;
        }
        if (n < 0) {
            if (!would_block(sock_error())) *dead = 1;
            return;
        }
        c->t_rx = now;
        if (c->state == C_CLOSING) continue; /* discarded while closing */
        rc_buf_put(&c->in, tmp, (size_t)n);
        if (c->state == C_HTTP) handle_http(s, c, now);
        else if (c->state == C_WS) handle_ws_bytes(s, c, now);
        if ((size_t)n < sizeof tmp) return;
    }
}

static void accept_new(rc_server *s, uint64_t now) {
    for (;;) {
        struct sockaddr_in addr;
#ifdef _WIN32
        int alen = (int)sizeof addr;
#else
        socklen_t alen = sizeof addr;
#endif
        int one = 1, sndbuf = SEND_BUFFER;
        sock_t fd = accept(s->listen_fd, (struct sockaddr *)&addr, &alen);
        if (fd == BAD_SOCK) return;
#ifndef _WIN32
        if (fd >= FD_SETSIZE) { /* select() cannot watch it */
            close(fd);
            continue;
        }
#endif
        if (s->nconns >= MAX_CONNS) {
            sock_close(fd);
            continue;
        }
        sock_prepare(fd);
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char *)&sndbuf, sizeof sndbuf);
        s->conns[s->nconns++] = conn_new(fd, ntohl(addr.sin_addr.s_addr), now);
    }
}

/* ---- media to the pages --------------------------------------------------- */

static int watching(const rc_server *s, const conn *c) {
    return c->state == C_WS && c->page && c->gen != 0 && c->gen == s->cur_gen;
}

static void deliver_init(rc_server *s, qitem *it) {
    int i;
    s->cur_gen = it->gen;
    s->cur_fps = it->fps;
    rc_buf_clear(&s->cur_stream);
    rc_buf_put(&s->cur_stream, it->text.data, it->text.len);
    rc_buf_clear(&s->cur_init);
    rc_buf_put(&s->cur_init, it->data.data, it->data.len);
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state != C_WS || !c->page) continue;
        put_text(c, &s->cur_stream);
        rc_ws_frame(&c->out, RC_WS_BINARY, s->cur_init.data, s->cur_init.len);
        c->gen = s->cur_gen;
        c->need_key = 1; /* the first frame of a generation is the keyframe */
    }
}

static void deliver_frame(rc_server *s, qitem *it, uint64_t now) {
    int i, delivered = 0;
    if (it->gen != s->cur_gen) return; /* an older generation */
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        uint64_t backlog;
        if (!watching(s, c)) continue;
        if (c->need_key && !it->key) continue;
        backlog = video_backlog_ms(c, s->cur_fps, now);
        if (backlog > RC_SERVER_MAX_BACKLOG_MS || c->tr_count >= TRACK_MAX) {
            /* Behind: drop until a keyframe arrives after the backlog drained.
             * The keyframe is asked for once the page has caught up. */
            c->need_key = 1;
            continue;
        }
        c->need_key = 0;
        rc_ws_frame(&c->out, RC_WS_BINARY, it->data.data, it->data.len);
        track_add(c, T_VIDEO, now);
        c->st_frames++;
        c->st_bytes += it->data.len;
        delivered = 1;
    }
    if (delivered) {
        s->sec_frames++;
        s->sec_bytes += it->data.len;
    }
}

static void deliver_audio(rc_server *s, qitem *it, uint64_t now) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state != C_WS || !c->page || !c->audio) continue;
        if (c->n_audio * AUDIO_CHUNK_MS > AUDIO_MAX_BEHIND_MS || c->tr_count >= TRACK_MAX) continue;
        rc_ws_frame(&c->out, RC_WS_BINARY, it->data.data, it->data.len);
        track_add(c, T_AUDIO, now);
    }
}

static void broadcast_binary(rc_server *s, const void *p, size_t n) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state == C_WS && c->page) rc_ws_frame(&c->out, RC_WS_BINARY, p, n);
    }
}

/* Takes what the producers queued and hands it to the pages. */
static void take_queue(rc_server *s, uint64_t now) {
    qitem *it, *list;
    int monitors_changed, pos_dirty, shape_dirty, key_wanted, i;
    uint8_t pos[6];

    rc_mutex_lock(s->mu);
    list = s->q_head;
    s->q_head = s->q_tail = NULL;
    s->q_video = s->q_audio = 0;
    s->wake_pending = 0;
    monitors_changed = s->monitors_changed;
    s->monitors_changed = 0;
    if (monitors_changed) {
        free(s->net_monitors);
        s->net_monitors = NULL;
        s->net_n_monitors = s->n_monitors;
        if (s->n_monitors > 0) {
            s->net_monitors = rc_xmalloc((size_t)s->n_monitors * sizeof *s->net_monitors);
            memcpy(s->net_monitors, s->monitors, (size_t)s->n_monitors * sizeof *s->net_monitors);
        }
        s->net_cur_monitor = s->cur_monitor;
    }
    pos_dirty = s->pos_dirty;
    s->pos_dirty = 0;
    memcpy(pos, s->pos_msg, sizeof pos);
    shape_dirty = s->shape_dirty;
    s->shape_dirty = 0;
    if (shape_dirty) {
        rc_buf_clear(&s->cur_shape);
        rc_buf_put(&s->cur_shape, s->shape_msg.data, s->shape_msg.len);
    }
    key_wanted = s->key_wanted;
    s->key_wanted = 0;
    rc_mutex_unlock(s->mu);

    if (monitors_changed) {
        rc_buf *b = &s->scratch;
        rc_buf_clear(b);
        rc_buf_puts(b, "{\"type\":\"monitors\",\"monitors\":");
        monitors_json(b, s->net_monitors, s->net_n_monitors);
        rc_buf_printf(b, ",\"monitor\":%d}", s->net_cur_monitor);
        for (i = 0; i < s->nconns; i++) {
            conn *c = s->conns[i];
            if (c->state == C_WS && c->page) put_text(c, b);
        }
    }
    if (shape_dirty && s->cur_shape.len) broadcast_binary(s, s->cur_shape.data, s->cur_shape.len);

    for (it = list; it; it = it->next) {
        if (it->kind == Q_INIT) deliver_init(s, it);
        else if (it->kind == Q_FRAME) deliver_frame(s, it, now);
        else deliver_audio(s, it, now);
    }
    free_queue(list);

    if (pos_dirty) {
        memcpy(s->cur_pos, pos, sizeof pos);
        s->have_pos = 1;
        broadcast_binary(s, pos, sizeof pos);
    }
    if (key_wanted && s->cb.keyframe) s->cb.keyframe(s->cb.user);
}

/* ---- the network thread --------------------------------------------------- */

static void timers(rc_server *s, uint64_t now) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state == C_HTTP && now - c->t_start >= HANDSHAKE_MS) {
            begin_close(c, now);
        } else if (c->state == C_WS) {
            if (now - c->t_rx >= IDLE_MS) {
                rc_ws_close_frame(&c->out, 1001, "Timeout");
                begin_close(c, now);
            } else if (now - c->t_ping >= PING_MS) {
                rc_ws_frame(&c->out, RC_WS_PING, NULL, 0);
                c->t_ping = now;
            }
        }
    }
    if (now - s->sec_start >= 1000) {
        double secs = (double)(now - s->sec_start) / 1000.0;
        double fps = s->sec_frames / secs, kbps = (double)s->sec_bytes * 8.0 / 1000.0 / secs;
        for (i = 0; i < s->nconns; i++) {
            conn *c = s->conns[i];
            if (c->state == C_WS && c->page && c->st_frames > 0) {
                char msg[96];
                snprintf(msg, sizeof msg, "{\"type\":\"stats\",\"fps\":%.1f,\"kbps\":%.0f}", c->st_frames / secs,
                         (double)c->st_bytes * 8.0 / 1000.0 / secs);
                put_text_str(c, msg);
            }
            c->st_frames = 0;
            c->st_bytes = 0;
        }
        rc_mutex_lock(s->mu);
        s->info_fps = fps;
        s->info_kbps = kbps;
        rc_mutex_unlock(s->mu);
        s->sec_start = now;
        s->sec_frames = 0;
        s->sec_bytes = 0;
    }
}

/* Pages that skipped frames ask for a keyframe once their backlog drained. */
static void key_requests(rc_server *s, uint64_t now) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (!watching(s, c) || !c->need_key) continue;
        if (video_backlog_ms(c, s->cur_fps, now) > RC_SERVER_MAX_BACKLOG_MS / 2) continue;
        if (now - c->t_key_req >= KEY_REQUEST_MS) ask_keyframe(s, c, now);
    }
}

/* Whether some page can take another frame now. */
static void publish_room(rc_server *s, uint64_t now) {
    int i, room = 0;
    for (i = 0; i < s->nconns && !room; i++) {
        const conn *c = s->conns[i];
        if (c->state != C_WS || !c->page) continue;
        if (c->gen != s->cur_gen) {
            room = 1; /* waiting for its first frames */
        } else if (c->tr_count < TRACK_MAX - 8 &&
                   video_backlog_ms(c, s->cur_fps, now) + 1000u / (unsigned)(s->cur_fps > 0 ? s->cur_fps : 60) <=
                       RC_SERVER_MAX_BACKLOG_MS) {
            room = 1;
        }
    }
    rc_mutex_lock(s->mu);
    s->room = room;
    rc_mutex_unlock(s->mu);
}

/* A page that goes away lets go of every key and button it held. */
static void page_gone(rc_server *s, conn *c) {
    if (c->page && c->sent_input && s->cb.input) {
        uint8_t msg = RC_IN_RELEASE_ALL;
        s->cb.input(s->cb.user, &msg, 1);
    }
    c->page = 0;
}

/* Removes closed connections; a closing one goes once its output is sent
 * and the peer has finished, or after the linger time. */
static void reap(rc_server *s, uint64_t now, int linger) {
    int i = 0, changed = 0;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if ((c->fd == BAD_SOCK || c->state == C_CLOSING) && c->page) {
            page_gone(s, c);
            changed = 1;
        }
    }
    i = 0;
    while (i < s->nconns) {
        conn *c = s->conns[i];
        int drop = c->fd == BAD_SOCK;
        if (!drop && c->state == C_CLOSING) {
            if (pending_bytes(c) == 0 && !c->shut) {
                sock_shutdown_send(c->fd);
                c->shut = 1;
            }
            if (now - c->t_close >= (uint64_t)linger) drop = 1;
        }
        if (drop) {
            conn_free(c);
            s->conns[i] = s->conns[--s->nconns];
        } else {
            i++;
        }
    }
    if (changed) update_host(s);
}

static void flush_all(rc_server *s) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        if (s->conns[i]->fd != BAD_SOCK && !conn_flush(s->conns[i])) {
            sock_close(s->conns[i]->fd);
            s->conns[i]->fd = BAD_SOCK;
        }
    }
}

static void net_thread(void *arg) {
    rc_server *s = arg;
    int stopping = 0;
    uint64_t stop_at = 0;
    s->sec_start = rc_now_ms();

    for (;;) {
        fd_set rd, wr;
        struct timeval tv;
        int i, quit;
        long wait_ms = 100;
        uint64_t now = rc_now_ms();
#ifndef _WIN32
        int maxfd;
#endif

        rc_mutex_lock(s->mu);
        quit = s->quit;
        rc_mutex_unlock(s->mu);
        if (quit && !stopping) {
            stopping = 1;
            stop_at = now;
            sock_close(s->listen_fd);
            s->listen_fd = BAD_SOCK;
            for (i = 0; i < s->nconns; i++) {
                conn *c = s->conns[i];
                if (c->state == C_WS) {
                    if (c->page) {
                        put_text_str(c, "{\"type\":\"bye\",\"reason\":\"quit\"}");
                        page_gone(s, c);
                    }
                    rc_ws_close_frame(&c->out, 1001, "Going away");
                }
                begin_close(c, now);
            }
        }
        if (stopping) {
            flush_all(s);
            reap(s, now, STOP_LINGER_MS);
            if (s->nconns == 0 || now - stop_at >= STOP_LINGER_MS) break;
            wait_ms = 20;
        } else {
            take_queue(s, now);
            timers(s, now);
            flush_all(s);
            key_requests(s, now);
            reap(s, now, CLOSE_LINGER_MS);
            publish_room(s, now);
        }

        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(s->wake_r, &rd);
#ifndef _WIN32
        maxfd = s->wake_r;
#endif
        if (s->listen_fd != BAD_SOCK) {
            FD_SET(s->listen_fd, &rd);
#ifndef _WIN32
            if (s->listen_fd > maxfd) maxfd = s->listen_fd;
#endif
        }
        for (i = 0; i < s->nconns; i++) {
            conn *c = s->conns[i];
            FD_SET(c->fd, &rd);
            if (pending_bytes(c) > 0) FD_SET(c->fd, &wr);
#ifndef _WIN32
            if (c->fd > maxfd) maxfd = c->fd;
#endif
        }
        tv.tv_sec = wait_ms / 1000;
        tv.tv_usec = (wait_ms % 1000) * 1000;
#ifdef _WIN32
        if (select(0, &rd, &wr, NULL, &tv) <= 0) continue;
#else
        if (select(maxfd + 1, &rd, &wr, NULL, &tv) <= 0) continue;
#endif

        now = rc_now_ms();
        if (FD_ISSET(s->wake_r, &rd)) wake_drain(s);
        if (s->listen_fd != BAD_SOCK && FD_ISSET(s->listen_fd, &rd)) accept_new(s, now);
        for (i = 0; i < s->nconns; i++) {
            conn *c = s->conns[i];
            int dead = 0;
            if (c->fd != BAD_SOCK && FD_ISSET(c->fd, &rd)) conn_read(s, c, now, &dead);
            if (dead) {
                sock_close(c->fd);
                c->fd = BAD_SOCK;
            }
        }
        /* Writable sockets are flushed at the top of the loop. */
    }

    while (s->nconns > 0) conn_free(s->conns[--s->nconns]);
    update_host(s);
}

/* ---- public interface ----------------------------------------------------- */

static void fill_page(rc_buf *b) {
    static const char vmark[] = "@VERSION@", nmark[] = "@NAME@";
    size_t vl = sizeof vmark - 1, nl = sizeof nmark - 1, i = 0;
    rc_buf_init(b);
    rc_buf_reserve(b, rc_client_page_len + 64);
    while (i < rc_client_page_len) {
        if (rc_client_page[i] == '@' && i + vl <= rc_client_page_len && memcmp(rc_client_page + i, vmark, vl) == 0) {
            rc_buf_puts(b, RC_VERSION_STR);
            i += vl;
        } else if (rc_client_page[i] == '@' && i + nl <= rc_client_page_len &&
                   memcmp(rc_client_page + i, nmark, nl) == 0) {
            rc_buf_puts(b, RC_APP_NAME);
            i += nl;
        } else {
            rc_buf_put(b, rc_client_page + i, 1);
            i++;
        }
    }
}

static void fill_manifest(rc_buf *b) {
    rc_buf_init(b);
    rc_buf_puts(b, "{\"name\":");
    json_string(b, RC_APP_NAME);
    rc_buf_puts(b, ",\"short_name\":");
    json_string(b, RC_APP_NAME);
    rc_buf_printf(b, ",\"display\":\"standalone\",\"background_color\":\"#000000\",\"theme_color\":\"#000000\","
                     "\"icons\":[{\"src\":\"/icon.png\",\"sizes\":\"%dx%d\",\"type\":\"image/png\"}]}",
                  ICON_SIZE, ICON_SIZE);
}

static void bind_error(int port, int e, char *err, size_t errlen) {
#ifdef _WIN32
    int in_use = e == WSAEADDRINUSE;
    int denied = e == WSAEACCES;
#else
    int in_use = e == EADDRINUSE;
    int denied = e == EACCES;
#endif
    if (!err || !errlen) return;
    if (in_use) snprintf(err, errlen, "Port %d is in use by another program.", port);
    else if (denied) snprintf(err, errlen, "Port %d cannot be used: access denied.", port);
    else snprintf(err, errlen, "Could not open port %d (error %d).", port, e);
}

static void free_server(rc_server *s) {
    sock_close(s->listen_fd);
    sock_close(s->wake_r);
    sock_close(s->wake_w);
    free_queue(s->q_head);
    rc_buf_free(&s->page);
    rc_buf_free(&s->icon);
    rc_buf_free(&s->manifest);
    rc_buf_free(&s->shape_msg);
    rc_buf_free(&s->v_sample);
    rc_buf_free(&s->v_seg);
    rc_buf_free(&s->cur_stream);
    rc_buf_free(&s->cur_init);
    rc_buf_free(&s->cur_shape);
    rc_buf_free(&s->scratch);
    free(s->monitors);
    free(s->net_monitors);
    rc_mutex_free(s->mu);
    rc_mutex_free(s->vmu);
    rc_mutex_free(s->amu);
    free(s);
}

rc_server *rc_server_start(int port, const char *host_name, const rc_server_host *host, char *err, size_t errlen) {
    rc_server *s;
    struct sockaddr_in addr;
    unsigned char *rgba;
    int one = 1, e;

    if (err && errlen) err[0] = '\0';
#ifdef _WIN32
    if (!wsa_started) {
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
            if (err && errlen) snprintf(err, errlen, "Networking is not available.");
            return NULL;
        }
        wsa_started = 1;
    }
#else
    (void)wsa_started;
#endif
    if (port <= 0 || port > 65535) {
        if (err && errlen) snprintf(err, errlen, "Port %d is not valid.", port);
        return NULL;
    }

    s = rc_xcalloc(1, sizeof *s);
    s->listen_fd = BAD_SOCK;
    s->wake_r = s->wake_w = BAD_SOCK;
    s->mu = rc_mutex_new();
    s->vmu = rc_mutex_new();
    s->amu = rc_mutex_new();
    if (host) s->cb = *host;
    snprintf(s->host, sizeof s->host, "%s", host_name ? host_name : "PC");
    s->cfg_quality = RC_QUALITY_AUTO;
    s->cfg_monitor = -1;
    rc_buf_init(&s->shape_msg);
    rc_buf_init(&s->v_sample);
    rc_buf_init(&s->v_seg);
    rc_buf_init(&s->cur_stream);
    rc_buf_init(&s->cur_init);
    rc_buf_init(&s->cur_shape);
    rc_buf_init(&s->scratch);
    rc_buf_init(&s->page);
    rc_buf_init(&s->icon);
    rc_buf_init(&s->manifest);

    s->listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s->listen_fd == BAD_SOCK) {
        bind_error(port, sock_error(), err, errlen);
        free_server(s);
        return NULL;
    }
#ifdef _WIN32
    /* Nobody else may bind the port while we hold it, not even with
     * SO_REUSEADDR (which on Windows would let them take it over). */
    setsockopt(s->listen_fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof one);
#else
    /* Restarting right away must not fail on connections in TIME_WAIT. */
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);
    if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(s->listen_fd, 16) != 0) {
        e = sock_error();
        bind_error(port, e, err, errlen);
        free_server(s);
        return NULL;
    }
    sock_prepare(s->listen_fd);
    if (!wake_open(s)) {
        bind_error(port, sock_error(), err, errlen);
        free_server(s);
        return NULL;
    }

    rc_buf_free(&s->page);
    fill_page(&s->page);
    rc_buf_free(&s->manifest);
    fill_manifest(&s->manifest);
    rgba = rc_xmalloc((size_t)ICON_SIZE * ICON_SIZE * 4);
    rc_icon_render(ICON_SIZE, 0, rgba);
    rc_png_rgba(&s->icon, rgba, ICON_SIZE, ICON_SIZE);
    free(rgba);

    s->thread = rc_thread_start(net_thread, s);
    if (!s->thread) {
        if (err && errlen) snprintf(err, errlen, "Could not start the network thread.");
        free_server(s);
        return NULL;
    }
    return s;
}

void rc_server_stop(rc_server *s) {
    if (!s) return;
    rc_mutex_lock(s->mu);
    s->quit = 1;
    wake_locked(s);
    rc_mutex_unlock(s->mu);
    rc_thread_join(s->thread);
    free_server(s);
}

void rc_server_set_monitors(rc_server *s, const rc_monitor *list, int count, int current) {
    if (!s) return;
    if (count < 0 || !list) count = 0;
    rc_mutex_lock(s->mu);
    free(s->monitors);
    s->monitors = NULL;
    if (count > 0) {
        int i;
        s->monitors = rc_xmalloc((size_t)count * sizeof *s->monitors);
        memcpy(s->monitors, list, (size_t)count * sizeof *s->monitors);
        for (i = 0; i < count; i++) s->monitors[i].name[sizeof s->monitors[i].name - 1] = '\0';
    }
    s->n_monitors = count;
    s->cur_monitor = current;
    s->monitors_changed = 1;
    wake_locked(s);
    rc_mutex_unlock(s->mu);
}

void rc_server_video_begin(rc_server *s, int w, int h, int fps, int src_w, int src_h,
                           int kbps, const char *encoder_name) {
    if (!s) return;
    rc_mutex_lock(s->vmu);
    s->v_gen++;
    if (s->v_gen == 0) s->v_gen = 1; /* 0 means "none" */
    s->v_w = w;
    s->v_h = h;
    s->v_fps = fps > 0 && fps <= 240 ? fps : 60;
    s->v_src_w = src_w;
    s->v_src_h = src_h;
    s->v_kbps = kbps;
    snprintf(s->v_encoder, sizeof s->v_encoder, "%s", encoder_name ? encoder_name : "");
    s->v_have_init = 0;
    s->v_skip_to_key = 0;
    s->v_index = 0;
    rc_mutex_unlock(s->vmu);
}

/* Called with vmu held: the init item for the generation, from a keyframe. */
static qitem *make_init(rc_server *s, const rc_nal *nals, size_t count) {
    const rc_nal *sps = NULL, *pps = NULL;
    rc_sps_info info;
    char codec[16];
    uint8_t hdr[RC_VIDEO_INIT_HEADER];
    qitem *it;
    size_t i;
    for (i = 0; i < count; i++) {
        if (nals[i].type == RC_NAL_SPS && !sps) sps = &nals[i];
        if (nals[i].type == RC_NAL_PPS && !pps) pps = &nals[i];
    }
    if (!sps || !pps || !rc_h264_parse_sps(sps->data, sps->len, &info)) return NULL;
    if (sps->len > 65535 || pps->len > 65535) return NULL;
    rc_h264_codec_string(&info, codec);
    it = item_new(Q_INIT);
    it->gen = s->v_gen;
    it->fps = s->v_fps;
    rc_buf_printf(&it->text,
                  "{\"type\":\"stream\",\"gen\":%lu,\"codec\":\"%s\",\"w\":%d,\"h\":%d,\"fps\":%d,\"srcW\":%d,"
                  "\"srcH\":%d,\"kbps\":%d,\"encoder\":",
                  (unsigned long)s->v_gen, codec, info.width, info.height, s->v_fps, s->v_src_w, s->v_src_h,
                  s->v_kbps);
    json_string(&it->text, s->v_encoder);
    rc_buf_puts(&it->text, "}");
    rc_put_video_init_header(hdr, s->v_gen);
    rc_buf_put(&it->data, hdr, sizeof hdr);
    rc_mp4_init_segment(&it->data, sps->data, sps->len, pps->data, pps->len, info.width, info.height);
    return it;
}

void rc_server_video_frame(rc_server *s, const uint8_t *annexb, size_t n, int keyframe,
                           uint64_t capture_ms) {
    rc_nal local[32], *nals = local;
    size_t count;
    qitem *init = NULL, *it;
    uint8_t hdr[RC_VIDEO_FRAME_HEADER];
    uint64_t t0, t1;
    int want_key = 0;

    if (!s || !annexb || n == 0) return;
    count = rc_h264_split(annexb, n, local, 32);
    if (count > 32) {
        nals = rc_xmalloc(count * sizeof *nals);
        rc_h264_split(annexb, n, nals, count);
    }
    rc_mutex_lock(s->vmu);
    if (s->v_gen == 0) goto done; /* no generation began */
    if (!s->v_have_init) {
        if (!keyframe || !(init = make_init(s, nals, count))) {
            want_key = 1;
            goto done;
        }
        s->v_have_init = 1;
    }
    if (s->v_skip_to_key) {
        if (!keyframe) {
            want_key = 1;
            goto done;
        }
        s->v_skip_to_key = 0;
    }
    rc_buf_clear(&s->v_sample);
    if (rc_h264_to_sample(nals, count, &s->v_sample) == 0) goto done;
    t0 = s->v_index * RC_MP4_TIMESCALE / (uint64_t)s->v_fps;
    t1 = (s->v_index + 1) * RC_MP4_TIMESCALE / (uint64_t)s->v_fps;
    it = item_new(Q_FRAME);
    it->gen = s->v_gen;
    it->key = keyframe ? 1 : 0;
    rc_put_video_frame_header(hdr, s->v_gen, keyframe, (uint32_t)capture_ms);
    rc_buf_reserve(&it->data, sizeof hdr + 120 + s->v_sample.len);
    rc_buf_put(&it->data, hdr, sizeof hdr);
    rc_mp4_media_segment(&it->data, (uint32_t)(s->v_index + 1), t0, (uint32_t)(t1 - t0), keyframe,
                         s->v_sample.data, s->v_sample.len);
    s->v_index++;

    rc_mutex_lock(s->mu);
    if (init) {
        enqueue_locked(s, init);
        init = NULL;
    }
    if (s->q_video >= QUEUE_MAX_VIDEO) {
        /* The network thread is stalled: start again at a keyframe. */
        item_free(it);
        s->v_skip_to_key = 1;
        s->key_wanted = 1;
        wake_locked(s);
    } else {
        enqueue_locked(s, it);
    }
    rc_mutex_unlock(s->mu);
done:
    if (init) item_free(init);
    rc_mutex_unlock(s->vmu);
    if (want_key) {
        rc_mutex_lock(s->mu);
        s->key_wanted = 1;
        wake_locked(s);
        rc_mutex_unlock(s->mu);
    }
    if (nals != local) free(nals);
}

int rc_server_want_frame(rc_server *s) {
    int r;
    if (!s) return 0;
    rc_mutex_lock(s->mu);
    r = s->clients > 0 && s->room && s->q_video < 3;
    rc_mutex_unlock(s->mu);
    return r;
}

void rc_server_cursor_pos(rc_server *s, int visible, int x, int y) {
    if (!s) return;
    rc_mutex_lock(s->mu);
    rc_put_cursor_pos(s->pos_msg, visible, x, y);
    s->pos_dirty = 1;
    wake_locked(s);
    rc_mutex_unlock(s->mu);
}

void rc_server_cursor_shape(rc_server *s, const uint8_t *rgba, int w, int h, int hot_x, int hot_y) {
    rc_buf msg;
    uint8_t hdr[RC_CURSOR_SHAPE_HEADER];
    if (!s || !rgba || w <= 0 || h <= 0 || w > 1024 || h > 1024) return;
    rc_buf_init(&msg);
    rc_put_cursor_shape_header(hdr, hot_x, hot_y, w, h);
    rc_buf_put(&msg, hdr, sizeof hdr);
    rc_png_rgba(&msg, rgba, w, h);
    rc_mutex_lock(s->mu);
    rc_buf_free(&s->shape_msg);
    s->shape_msg = msg;
    s->shape_dirty = 1;
    wake_locked(s);
    rc_mutex_unlock(s->mu);
}

void rc_server_audio(rc_server *s, const int16_t *frames, size_t count) {
    if (!s || !frames) return;
    rc_mutex_lock(s->amu);
    while (count > 0) {
        size_t take = RC_AUDIO_CHUNK_FRAMES - s->acc_frames;
        if (take > count) take = count;
        memcpy(s->acc + s->acc_frames * RC_AUDIO_CHANNELS, frames, take * RC_AUDIO_CHANNELS * sizeof *frames);
        s->acc_frames += take;
        frames += take * RC_AUDIO_CHANNELS;
        count -= take;
        if (s->acc_frames == RC_AUDIO_CHUNK_FRAMES) {
            int want;
            s->acc_frames = 0;
            rc_mutex_lock(s->mu);
            want = s->any_audio && s->q_audio < QUEUE_MAX_AUDIO;
            rc_mutex_unlock(s->mu);
            if (want) {
                qitem *it = item_new(Q_AUDIO);
                uint8_t type = RC_MSG_AUDIO;
                size_t i;
                rc_buf_reserve(&it->data, 1 + sizeof s->acc);
                rc_buf_put(&it->data, &type, 1);
                for (i = 0; i < RC_AUDIO_CHUNK_FRAMES * RC_AUDIO_CHANNELS; i++) {
                    uint8_t le[2];
                    uint16_t v = (uint16_t)s->acc[i];
                    le[0] = (uint8_t)v;
                    le[1] = (uint8_t)(v >> 8);
                    rc_buf_put(&it->data, le, 2);
                }
                rc_mutex_lock(s->mu);
                enqueue_locked(s, it);
                rc_mutex_unlock(s->mu);
            }
        }
    }
    rc_mutex_unlock(s->amu);
}

void rc_server_get_info(rc_server *s, rc_server_info *out) {
    memset(out, 0, sizeof *out);
    if (!s) return;
    rc_mutex_lock(s->mu);
    out->clients = s->clients;
    out->fps = s->info_fps;
    out->kbps = s->info_kbps;
    snprintf(out->peer, sizeof out->peer, "%s", s->peer);
    rc_mutex_unlock(s->mu);
}
