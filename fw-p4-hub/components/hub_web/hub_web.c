/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_web - the operator web API on the P4's Ethernet (docs/control-api.md "HTTP", ADR-0013), and the
 * operator app's bundle from the same origin (docs/operator-app.md "The bundle in www/").
 *
 * esp_http_server on core 1 at priority 2 (below every audio, USB, link and multicast task), few
 * sockets, a rate limit. What to answer is web_core's (pure C, host-tested); the answers come from
 * hubctl's console_api_answer_as() for who asks ({HUB_API_FROM_LAN, X-Hub-Client, the client's
 * address}), the laptop cable's request logic, so the cable and the LAN answer alike and every action
 * goes through hub_ctl_do(). GET /api/v1/events is served by a second core-1 task: a status event
 * every 200 ms and right after each change, to at most two clients, and `event: now_playing` when
 * hub_ctl's now-playing change counter moved (the Show Player's film, its state or its sender changed,
 * or its reports went stale; ADR-0017). The player's once-a-second reports that only move the position
 * send no extra event.
 *
 * The PIN is hub_ctl's (control-api.md "Authentication": CONFIG_HUB_CTL_PIN, else /sdcard/control.ini):
 * before every POST and every GET /api/v1/profiles/<name> web_core calls hub_ctl_check_pin(), which
 * also keeps the lockout and journals wrong PINs; this file never sees the PIN. Without one the LAN
 * can read and every change is refused (PIN_NOT_SET), unless hub_ctl opens the control to the LAN
 * (ADR-0013: the admin phone app, no PIN, on the audience's open Wi-Fi): then its check passes and
 * info.needs_pin is false. CONFIG_HUB_WEB_ENABLE, on wherever multicast is built in (ADR-0013).
 */
#include "hub_web.h"

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_HUB_WEB_ENABLE

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console_api.h"
#include "console_hub.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hub_ctl.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "web_bundle.h"
#include "web_core.h"
#if CONFIG_HUB_MULTICAST
#include "net_mcast.h"
#endif

#define REQUEST_MAX     WEB_REQUEST_MAX /* a request line: profile_save's body holds an 8192-byte file URL-encoded */
#define ANSWER_BUF      WEB_ANSWER_MAX  /* the largest status (16 versions) and an event tick's frames */
#define LISTENERS_BUF   WEB_LISTENERS_ANSWER_MAX /* GET /api/v1/listeners?n=200, the server task's only */
#define HDR_MAX         2048           /* a browser's request headers */
#define SERVER_STACK    10240 /* console_api and hub_ctl_do() (hub_console's task: 8 KB), plus the server's frames */
#define EVENTS_STACK    8192  /* console_api's status and the snapshot's copies (about 1 KB), as hub_console */
#define TASK_PRIORITY   2 /* like hub_ctl's control task and hub_console: below audio, USB, links, multicast */
#define TASK_CORE       1 /* core 0 stays for USB audio, I2S and the links (study p.34) */
#define MAX_SOCKETS     5 /* two event streams and three requests; the least recently used goes first */
/* Connections waiting for accept (half-open ones count). Beyond it lwIP drops the SYN without a word and the
 * client sends it again after 1 s, then 2 s more: a now-playing POST behind one slow answer then took 3 s (the
 * soak and B run: 10 timeouts in 6 h). 4 (was 2) lets it wait for the server task instead; an address that
 * floods is refused at accept (web_admit()), not here. Each costs a PCB (PSRAM) until accepted. */
#define BACKLOG         4
#define MAX_STREAMS     2 /* control-api.md: at most 2 event streams */
#define EVENT_PERIOD_MS CONFIG_HUB_WEB_EVENT_PERIOD_MS
#define FRAME_MS        CONFIG_HUB_WEB_FRAME_MS /* an event's frame goes out within this, else the stream is dropped */
#define SWEEP_MS        500  /* idle and stuck connections are closed this often */
#define NET_POLL_MS     500
#define BUDGET_LOG_MS   60000 /* the budget line: once a minute while clients come */
#define SLOW_MS         1000  /* an answer or event frame that took this long gets a warning line ... */
#define SLOW_LOG_MS     10000 /* ... at most one per 10 s (the budget line counts them all) */

/* Every answer the cable gives fits (hubctl's console_api.h), and so does an event tick: the status plus
 * a copy of its now_playing, both event prefixes and their blank lines (web_event_frames()). */
_Static_assert(ANSWER_BUF >= CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD,
               "hub_web's answer must hold the largest status (console_api.h)");
_Static_assert(ANSWER_BUF >= CONSOLE_STATUS_JSON_MAX + CONSOLE_NOW_PLAYING_JSON_MAX + sizeof WEB_NP_EVENT_PREFIX +
                                 sizeof WEB_EVENT_PREFIX + 4,
               "hub_web's event buffer must hold the largest status and its now_playing event");

static const char *TAG = "hub_web";

static struct {
    httpd_handle_t httpd;
    web_t web;
    web_file_t files[WEB_BUNDLE_MAX_FILES];
    web_buf_t buf;               /* the server task's */
    char *body;                  /* a POST body */
    console_snapshot_t *snap;    /* console_api's scratch: one per task that calls it */
    SemaphoreHandle_t streams_lock;
    httpd_req_t *stream[MAX_STREAMS];
    web_stream_t stream_np[MAX_STREAMS]; /* what each stream last sent of now playing */
    web_buf_t ev_buf;            /* the events task's */
    console_snapshot_t *ev_snap;
    TaskHandle_t events_task;
    /* the budget line (bench: the web server's cost next to multicast and USB audio) */
    volatile uint32_t requests;        /* answered, since boot */
    volatile uint32_t server_stack_min; /* the server task's least stack headroom seen, bytes */
    /* Added 2026-10-26 (bench step 4 part A): the connections' deadlines and the budget's refusals */
    portMUX_TYPE conns_lock;
    web_conns_t conns;
    volatile uint32_t busy;    /* answered 503 BUSY (mostly the request budget), since boot */
    volatile uint32_t dropped; /* connections dropped past a deadline (slow client, slow stream reader) */
    volatile uint32_t idled;   /* connections closed by the sweep (idle for HUB_WEB_IDLE_MS, or stuck) */
    /* Added 2026-10-27 (bench step 4 part C and the soak): */
    char head[WEB_HEAD_MAX];   /* the server task's answer head (web_head()) */
    int64_t stream_since_us[MAX_STREAMS];
    volatile uint32_t refused; /* connections reset at accept (web_admit()), since boot */
    volatile uint32_t slow;    /* answers and event frames that took SLOW_MS or more, since boot */
    int64_t slow_log_us;       /* the last such warning line */
} s = {.conns_lock = portMUX_INITIALIZER_UNLOCKED};

/* The buffers (one request line and one 32 KB answer per task that answers, the server's and the events
 * task's, and their snapshots: over 115 KB; the server's 128 KB listeners answer besides) in PSRAM when the build has it, never in internal RAM then:
 * internal RAM is tight on the 16-channel builds (the noui variant exists for that), and the P4 does not
 * boot without its PSRAM. A build without PSRAM takes them from the internal heap. */
#if CONFIG_SPIRAM
#define BUF_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define BUF_RAM  "PSRAM"
#else
#define BUF_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define BUF_RAM  "internal RAM"
#endif

static void *alloc_buf(size_t n)
{
    return heap_caps_malloc(n, BUF_CAPS);
}

/* ------------------------------------------------------------------------- */
/* The backend: console_api and hub_ctl                                       */
/* ------------------------------------------------------------------------- */

/* console_hub() keeps no state and hub_ctl takes its own lock: the server task and the events task
 * may answer at the same time, each with its own snapshot. */
static int backend(void *ctx, const hub_api_who_t *who, char *line, char *out, size_t cap)
{
    console_snapshot_t *snap = xTaskGetCurrentTaskHandle() == s.events_task ? s.ev_snap : s.snap;
    return console_api_answer_as(console_hub(), who, snap, line, out, cap);
}

static hub_api_err_t pin_check(void *ctx, const hub_api_who_t *who, const char *given, hub_api_pin_result_t *r)
{
    return hub_ctl_check_pin(who, given, r);
}

static bool pin_set(void *ctx)
{
    return hub_ctl_pin_set();
}

/* hub_ctl's now-playing change counter (the event task and a POST of now_playing compare it). */
static bool np_changes(void *ctx, uint32_t *changes)
{
    hub_api_np_view_t v;
    hub_ctl_get_now_playing(&v); /* false (no report held) still fills changes */
    *changes = v.changes;
    return true;
}

/* A change web_core refused before console_api saw it: in the hub's journal as console_api's own. */
static void web_journal(void *ctx, const char *line)
{
    console_hub()->journal(line);
}

/* ------------------------------------------------------------------------- */
/* Connections: deadlines for slow clients, the idle limit (web_core's table)  */
/* ------------------------------------------------------------------------- */

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

/* The close that follows drops what the client has not read yet (a reset): a slow reader's unsent answer
 * would otherwise stay in lwIP's buffers, internal RAM the audio's DMA needs, until it is read. */
static void reset_on_close(int fd)
{
#if CONFIG_LWIP_SO_LINGER
    const struct linger l = {.l_onoff = 1, .l_linger = 0};
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
#endif
}

/* The bench saw clients that read or send a few bytes a second hold the server's one task: every recv
 * and send of a connection goes through these, and one past its deadline fails, which closes it quietly. */
static bool conn_io(int fd)
{
    taskENTER_CRITICAL(&s.conns_lock);
    const bool ok = web_conn_io(&s.conns, fd, now_ms());
    taskEXIT_CRITICAL(&s.conns_lock);
    if (!ok) {
        s.dropped++;
        reset_on_close(fd);
    }
    return ok;
}

/* How long the answer (or stream frame) took from its first byte, ms. */
static uint32_t conn_done(int fd)
{
    taskENTER_CRITICAL(&s.conns_lock);
    const uint32_t took = web_conn_done(&s.conns, fd, now_ms());
    taskEXIT_CRITICAL(&s.conns_lock);
    return took;
}

static void conn_peer(int fd, char *buf, size_t len)
{
    taskENTER_CRITICAL(&s.conns_lock);
    const bool have = web_conn_peer(&s.conns, fd, buf, len);
    taskEXIT_CRITICAL(&s.conns_lock);
    if (!have) {
        snprintf(buf, len, "?");
    }
}

/* A warning for an answer or event frame that took SLOW_MS or more (the bench saw 3-s now-playing POSTs with
 * no line in the hub's log), at most one per SLOW_LOG_MS; the budget line counts them all. */
static void note_slow(uint32_t took_ms, const char *what, const char *peer, uint32_t hub_ms)
{
    if (took_ms < SLOW_MS) {
        return;
    }
    s.slow++;
    const int64_t now = esp_timer_get_time();
    if (s.slow_log_us != 0 && now - s.slow_log_us < (int64_t)SLOW_LOG_MS * 1000) {
        return;
    }
    s.slow_log_us = now;
    ESP_LOGW(TAG, "slow: %s for %s took %" PRIu32 " ms from its first byte (%" PRIu32 " ms of it the hub's answer)",
             what, peer, took_ms, hub_ms);
}

/* As esp_http_server's own (httpd_txrx.c), without its warning line per error. */
static int sock_err(void)
{
    switch (errno) {
    case EAGAIN:
    case EINTR: return HTTPD_SOCK_ERR_TIMEOUT;
    case EINVAL:
    case EBADF:
    case EFAULT:
    case ENOTSOCK: return HTTPD_SOCK_ERR_INVALID;
    default: return HTTPD_SOCK_ERR_FAIL;
    }
}

static int conn_recv(httpd_handle_t hd, int fd, char *buf, size_t len, int flags)
{
    if (buf == NULL) {
        return HTTPD_SOCK_ERR_INVALID;
    }
    taskENTER_CRITICAL(&s.conns_lock);
    const bool refused = web_conn_refused(&s.conns, fd);
    taskEXIT_CRITICAL(&s.conns_lock);
    if (refused) {
        return HTTPD_SOCK_ERR_FAIL; /* refused at accept (conn_open()): closed unread, a reset */
    }
    if (!conn_io(fd)) {
        return HTTPD_SOCK_ERR_FAIL;
    }
    const int n = recv(fd, buf, len, flags);
    if (n < 0) {
        return sock_err();
    }
    taskENTER_CRITICAL(&s.conns_lock);
    web_conn_rx(&s.conns, fd, buf, (size_t)n);
    taskEXIT_CRITICAL(&s.conns_lock);
    return n;
}

static bool send_waited(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

/* esp_http_server's own answers (its 408 and 4xx refusals): a send that waited its 1 s is tried again until
 * the connection's deadline, as send_vec() does. */
static int conn_send(httpd_handle_t hd, int fd, const char *buf, size_t len, int flags)
{
    if (buf == NULL) {
        return HTTPD_SOCK_ERR_INVALID;
    }
    for (;;) {
        if (!conn_io(fd)) {
            return HTTPD_SOCK_ERR_FAIL;
        }
        const int n = send(fd, buf, len, flags);
        if (n >= 0 || !send_waited()) {
            return n < 0 ? sock_err() : n;
        }
    }
}

typedef enum {
    SENT = 0,
    LATE,   /* past the connection's deadline: conn_io() counted the drop and set the reset */
    BROKEN, /* the client went away (reset, closed) */
} sent_t;

/*
 * All of v[0..cnt) (modified) in as few calls as lwIP takes: one sendmsg() is one message to the tcpip task,
 * where esp_http_server's httpd_resp_send() makes one per status line, per header name, ": ", value and line
 * end, and per body (11-19 for an answer here, 3 per stream frame). A call that waited its 1 s (SO_SNDTIMEO:
 * a full send buffer, a lost segment waiting for lwIP's retransmission) is tried again until the
 * connection's deadline (conn_io()): on the bench such a wait was the end of the answer or the stream.
 * When this fails the connection is reset when closed, so its unsent bytes leave lwIP at once (part C: a
 * slow reader kept a status answer in lwIP for 600 s after a graceful close).
 */
static sent_t send_vec(int fd, struct iovec *v, int cnt)
{
    while (cnt > 0) {
        if (!conn_io(fd)) {
            return LATE;
        }
        struct msghdr m = {.msg_iov = v, .msg_iovlen = cnt};
        const ssize_t n = sendmsg(fd, &m, 0);
        if (n < 0) {
            if (send_waited()) {
                continue;
            }
            reset_on_close(fd);
            return BROKEN;
        }
        size_t k = (size_t)n;
        while (cnt > 0 && k >= v->iov_len) {
            k -= v->iov_len;
            v++;
            cnt--;
        }
        if (cnt > 0) {
            v->iov_base = (char *)v->iov_base + k;
            v->iov_len -= k;
        }
    }
    return SENT;
}

static void fd_peer(int fd, char *buf, size_t len)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    size_t n = 0;
    if (getpeername(fd, (struct sockaddr *)&ss, &sl) == 0) {
        if (ss.ss_family == AF_INET) {
            n = web_peer_text((const uint8_t *)&((struct sockaddr_in *)&ss)->sin_addr, 4, buf, len);
        }
#if CONFIG_LWIP_IPV6
        /* esp_http_server listens on IPv6 when lwIP has it: an IPv4 client is ::ffff:a.b.c.d (2026-10-27) */
        if (ss.ss_family == AF_INET6) {
            n = web_peer_text((const uint8_t *)&((struct sockaddr_in6 *)&ss)->sin6_addr, 16, buf, len);
        }
#endif
    }
    if (n == 0) {
        snprintf(buf, len, "?");
    }
}

/* In the server task (esp_http_server's accept). The client's address is read once here, for every request
 * of the connection. An address that does not wait as its 503 told it is reset before its request is read
 * (web_admit(): the bench measured that each connection costs the audio, even one answered 501): its first
 * recv fails (conn_recv()), so esp_http_server closes it with no answer and no log line. Failing here instead
 * would make it log an error and close the socket twice. */
static esp_err_t conn_open(httpd_handle_t hd, int fd)
{
    char peer[WEB_PEER_MAX + 1];
    fd_peer(fd, peer, sizeof peer);
    const uint64_t now = now_ms();
    const bool admit = web_admit(&s.web, peer, now);
    taskENTER_CRITICAL(&s.conns_lock);
    const bool ok = web_conn_open(&s.conns, fd, now);
    if (ok) {
        web_conn_set_peer(&s.conns, fd, peer);
        if (!admit) {
            web_conn_refuse(&s.conns, fd);
        }
    }
    taskEXIT_CRITICAL(&s.conns_lock);
    if (!ok) {
        reset_on_close(fd);
        return ESP_FAIL;
    }
    httpd_sess_set_recv_override(hd, fd, conn_recv);
    httpd_sess_set_send_override(hd, fd, conn_send);
    if (!admit) {
        s.refused++;
        reset_on_close(fd);
        return ESP_OK;
    }
    /* No TCP_NODELAY (round 2 set it; removed 2026-10-27, final show soak): without Nagle each bit of send
     * buffer an ACK frees goes out at once as a short segment, segments stop lining up with the MSS, and a
     * client that acknowledges every second segment (Windows) holds the odd one 200 ms while lwIP's 5.7 KB
     * buffer is full: the event stream fell from 65 to about 30 KB/s and 13 KB answers took 1-2 s. With
     * Nagle, as until 2026-10-26, only an answer's last short segment waits for an ACK. */
    return ESP_OK;
}

static void conn_close(httpd_handle_t hd, int fd)
{
    taskENTER_CRITICAL(&s.conns_lock);
    web_conn_closed(&s.conns, fd);
    taskEXIT_CRITICAL(&s.conns_lock);
    close(fd); /* with a close_fn, esp_http_server leaves the close to it */
}

/* In the server task (httpd_queue_work()): close what sat idle too long or stopped mid-request. */
static void sweep(void *arg)
{
    int fds[WEB_CONN_MAX];
    taskENTER_CRITICAL(&s.conns_lock);
    const uint64_t now = now_ms();
    const size_t n = web_conns_expired(&s.conns, now, fds, WEB_CONN_MAX);
    bool stuck[WEB_CONN_MAX];
    for (size_t i = 0; i < n; i++) {
        stuck[i] = web_conn_done(&s.conns, fds[i], now) != 0; /* listed once: the close follows */
    }
    taskEXIT_CRITICAL(&s.conns_lock);
    for (size_t i = 0; i < n; i++) {
        s.idled++;
        if (stuck[i]) {
            reset_on_close(fds[i]); /* stopped mid-request: nothing of it is worth a graceful close */
        }
        httpd_sess_trigger_close(s.httpd, fds[i]);
    }
}

/* ------------------------------------------------------------------------- */
/* Requests                                                                   */
/* ------------------------------------------------------------------------- */

/* A header's value into buf; NULL when absent. A value too long for buf is cut (never a valid PIN). */
static const char *header(httpd_req_t *req, const char *name, char *buf, size_t len)
{
    if (httpd_req_get_hdr_value_len(req, name) == 0) {
        return NULL;
    }
    const esp_err_t err = httpd_req_get_hdr_value_str(req, name, buf, len);
    return err == ESP_OK || err == ESP_ERR_HTTPD_RESULT_TRUNC ? buf : NULL;
}

/* The answer with esp_http_server's calls: only if its head does not fit WEB_HEAD_MAX (no answer here does). */
static esp_err_t send_answer(httpd_req_t *req, const web_resp_t *o)
{
    httpd_resp_set_status(req, web_status_text(o->status));
    httpd_resp_set_type(req, o->content_type);
    for (size_t i = 0; i < o->n_headers; i++) {
        httpd_resp_set_hdr(req, o->headers[i].name, o->headers[i].value);
    }
    return httpd_resp_send(req, o->body, (ssize_t)o->body_len);
}

/* The answer in one send (send_vec()): its head, then its body. Server task only (s.head). */
static esp_err_t reply(httpd_req_t *req, const web_resp_t *o)
{
    const size_t hl = web_head(o, s.head, sizeof s.head);
    if (hl == 0) {
        return send_answer(req, o);
    }
    struct iovec v[2] = {{s.head, hl}, {(void *)o->body, o->body_len}};
    return send_vec(httpd_req_to_sockfd(req), v, o->body_len > 0 ? 2 : 1) == SENT ? ESP_OK : ESP_FAIL;
}

static esp_err_t send_error(httpd_req_t *req, hub_api_err_t e, const char *msg)
{
    web_resp_t o;
    web_error(&s.buf, e, msg, &o);
    return reply(req, &o);
}

/* After an answer: the connection is idle again, or closed when the client asked (Connection: close,
 * HTTP/1.0 without keep-alive; web_core added `Connection: close` to the answer): esp_http_server itself
 * keeps every connection open. @return how long the request took from its first byte, ms */
static uint32_t answered(httpd_req_t *req, bool close_it)
{
    const int fd = httpd_req_to_sockfd(req);
    const uint32_t took = conn_done(fd);
    if (close_it) {
        httpd_sess_trigger_close(s.httpd, fd);
    }
    return took;
}

/* Read the body into s.body; false after an error answer. */
static bool read_body(httpd_req_t *req, size_t *len)
{
    const size_t n = req->content_len;
    if (n > WEB_BODY_MAX) {
        send_error(req, HUB_API_ERR_BAD_REQUEST, "The request is too long.");
        return false;
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < n) {
        const int k = httpd_req_recv(req, s.body + got, n - got);
        if (k == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue;
        }
        if (k <= 0) {
            return false; /* the client went away: no answer */
        }
        got += (size_t)k;
    }
    s.body[got] = '\0';
    *len = got;
    return true;
}

/* *started: the stream runs (the events task sends the rest); else an ordinary answer went out, or none. */
static esp_err_t start_stream(httpd_req_t *req, const web_resp_t *o, bool *started)
{
    *started = false;
    xSemaphoreTake(s.streams_lock, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (s.stream[i] == NULL) {
            slot = i;
            break;
        }
    }
    xSemaphoreGive(s.streams_lock);
    if (slot < 0) {
        return send_error(req, HUB_API_ERR_BUSY, "The hub serves two event streams at most: poll GET /api/v1/status.");
    }
    web_stream_t np;
    web_stream_start(&s.web, &np); /* before the first status: a change after it goes out at the next tick */
    const char *frame;
    size_t len;
    if (!web_event_frame(&s.web, &s.buf, &frame, &len)) {
        return send_error(req, HUB_API_ERR_BUSY, "The hub's control API gave no answer: retry.");
    }
    /* The first event goes out from here with the headers, in one send; the events task sends the rest. The
     * stream is chunked as esp_http_server's httpd_resp_send_chunk() wrote it until 2026-10-27. */
    const size_t hl = web_head(o, s.head, sizeof s.head);
    char ch[WEB_CHUNK_HEAD_MAX];
    struct iovec v[4] = {{s.head, hl}, {ch, web_chunk_head(len, ch, sizeof ch)}, {(void *)frame, len}, {"\r\n", 2}};
    if (hl == 0 || send_vec(httpd_req_to_sockfd(req), v, 4) != SENT) {
        return ESP_FAIL;
    }
    httpd_req_t *async = NULL;
    if (httpd_req_async_handler_begin(req, &async) != ESP_OK) {
        return ESP_FAIL;
    }
    taskENTER_CRITICAL(&s.conns_lock);
    web_conn_stream(&s.conns, httpd_req_to_sockfd(async));
    taskEXIT_CRITICAL(&s.conns_lock);
    xSemaphoreTake(s.streams_lock, portMAX_DELAY);
    s.stream[slot] = async;
    s.stream_np[slot] = np;
    s.stream_since_us[slot] = esp_timer_get_time();
    xSemaphoreGive(s.streams_lock);
    *started = true;
    return ESP_OK;
}

static esp_err_t handle(httpd_req_t *req)
{
    char host[96], origin[128], client[WEB_CLIENT_MAX + 1], pin[HUB_API_PIN_MAX + 2], peer[WEB_PEER_MAX + 1];
    char connection[48];
    web_req_t r = {
        .method = req->method == HTTP_GET    ? WEB_GET
                  : req->method == HTTP_POST ? WEB_POST
                  : req->method == HTTP_OPTIONS ? WEB_OPTIONS
                                                : WEB_OTHER,
        .target = req->uri,
        .host = header(req, "Host", host, sizeof host),
        .origin = header(req, "Origin", origin, sizeof origin),
        .client = header(req, "X-Hub-Client", client, sizeof client),
        .pin = header(req, "X-Hub-Pin", pin, sizeof pin),
        .now_ms = now_ms(),
        .connection = header(req, "Connection", connection, sizeof connection),
    };
    const int fd = httpd_req_to_sockfd(req);
    taskENTER_CRITICAL(&s.conns_lock);
    r.http10 = web_conn_http10(&s.conns, fd);
    const bool have_peer = web_conn_peer(&s.conns, fd, peer, sizeof peer); /* read at accept */
    taskEXIT_CRITICAL(&s.conns_lock);
    if (!have_peer) {
        fd_peer(fd, peer, sizeof peer);
    }
    r.peer = peer;
    if (r.method == WEB_POST && !read_body(req, &r.body_len)) {
        return ESP_FAIL;
    }
    r.body = s.body;

    web_resp_t o;
    const int64_t t0 = esp_timer_get_time();
    web_answer(&s.web, &r, &s.buf, &o);
    const uint32_t hub_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    s.requests++;
    if (o.status == 503) {
        s.busy++; /* the budget line says how often clients met the request budget */
    }
    const uint32_t headroom = (uint32_t)uxTaskGetStackHighWaterMark(NULL); /* bytes on ESP-IDF */
    if (s.server_stack_min == 0 || headroom < s.server_stack_min) {
        s.server_stack_min = headroom;
    }
    if (o.stream) {
        bool started;
        const esp_err_t err = start_stream(req, &o, &started);
        if (!started) {
            answered(req, false);
        }
        return err;
    }
    const esp_err_t err = reply(req, &o);
    /* a failed answer: esp_http_server closes the connection after this handler (reset: send_vec()) */
    const uint32_t took = answered(req, o.close && err == ESP_OK);
    if (took >= SLOW_MS) {
        char what[64];
        snprintf(what, sizeof what, "%s %.40s%s", r.method == WEB_POST ? "POST" : "GET", req->uri,
                 err == ESP_OK ? "" : " (not answered)");
        note_slow(took, what, peer, hub_ms);
    }
    if (o.changed && s.events_task != NULL) {
        xTaskNotifyGive(s.events_task); /* the change shows in the streams right away */
    }
    return err;
}

/* ------------------------------------------------------------------------- */
/* Event streams                                                              */
/* ------------------------------------------------------------------------- */

/* Once a minute while clients come: what the web server costs (bench, ADR-0013). */
static void budget_log(int streams)
{
    static int64_t last_us;
    static uint32_t last_requests;
    const int64_t now = esp_timer_get_time();
    if (now - last_us < (int64_t)BUDGET_LOG_MS * 1000 || (s.requests == last_requests && streams == 0)) {
        return;
    }
    static uint32_t last_busy, last_dropped, last_idled, last_refused, last_slow;
    taskENTER_CRITICAL(&s.conns_lock);
    const unsigned conns = (unsigned)web_conns_count(&s.conns);
    taskEXIT_CRITICAL(&s.conns_lock);
    /* the bench's scripts read this line: new fields go at its end (2026-10-27: refused at accept, slow) */
    ESP_LOGI(TAG, "%" PRIu32 " requests in %d s (%" PRIu32 " BUSY), %d event stream%s, %u connection%s (dropped %" PRIu32
                  ", idle-closed %" PRIu32 "); stack headroom server %" PRIu32
                  " B, events %u B; internal heap free %u B (lowest %u B), DMA %u B (lowest %u B); refused at "
                  "accept %" PRIu32 ", slow %" PRIu32,
             s.requests - last_requests, (int)((now - last_us) / 1000000), s.busy - last_busy, streams,
             streams == 1 ? "" : "s", conns, conns == 1 ? "" : "s", s.dropped - last_dropped, s.idled - last_idled,
             s.server_stack_min, (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DMA),
             s.refused - last_refused, s.slow - last_slow);
    last_us = now;
    last_requests = s.requests;
    last_busy = s.busy;
    last_dropped = s.dropped;
    last_idled = s.idled;
    last_refused = s.refused;
    last_slow = s.slow;
}

static void events_task(void *arg)
{
    int64_t last_sweep_us = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(EVENT_PERIOD_MS));
        if (esp_timer_get_time() - last_sweep_us >= (int64_t)SWEEP_MS * 1000) {
            last_sweep_us = esp_timer_get_time();
            httpd_queue_work(s.httpd, sweep, NULL);
        }
        httpd_req_t *live[MAX_STREAMS];
        int slot[MAX_STREAMS];
        int64_t since_us[MAX_STREAMS];
        int n = 0;
        xSemaphoreTake(s.streams_lock, portMAX_DELAY);
        for (int i = 0; i < MAX_STREAMS; i++) {
            if (s.stream[i] != NULL) {
                slot[n] = i;
                since_us[n] = s.stream_since_us[i];
                live[n++] = s.stream[i];
            }
        }
        xSemaphoreGive(s.streams_lock);
        budget_log(n);
        if (n == 0) {
            continue;
        }
        web_frames_t f;
        if (!web_event_frames(&s.web, &s.ev_buf, &f)) {
            continue;
        }
        for (int i = 0; i < n; i++) {
            /* Only this task sends on a stream once it started: stream_np[slot] is this task's. */
            const char *frame;
            size_t len;
            web_stream_next(&s.stream_np[slot[i]], &f, &frame, &len);
            const int fd = httpd_req_to_sockfd(live[i]);
            /* One chunk in one send. A frame waits for a full send buffer (a lost segment: lwIP retransmits
             * after 1.5 s or more) up to FRAME_MS; the other stream's frames wait meanwhile, then go on. */
            char ch[WEB_CHUNK_HEAD_MAX];
            struct iovec v[3] = {{ch, web_chunk_head(len, ch, sizeof ch)}, {(void *)frame, len}, {"\r\n", 2}};
            const sent_t sent = send_vec(fd, v, 3);
            const int err = errno;
            char peer[WEB_PEER_MAX + 1];
            conn_peer(fd, peer, sizeof peer);
            if (sent == SENT) {
                note_slow(conn_done(fd), "an event frame", peer, 0); /* the next frame starts its own deadline */
                continue;
            }
            const unsigned age_s = (unsigned)((esp_timer_get_time() - since_us[i]) / 1000000);
            if (sent == LATE) {
                ESP_LOGW(TAG, "event stream to %s dropped after %u s: a frame did not go out within %d ms", peer, age_s,
                         FRAME_MS);
            } else {
                ESP_LOGI(TAG, "event stream to %s ended after %u s (errno %d)", peer, age_s, err);
            }
            /* The client went away (or the server closed the socket for a newer one). */
            xSemaphoreTake(s.streams_lock, portMAX_DELAY);
            for (int k = 0; k < MAX_STREAMS; k++) {
                if (s.stream[k] == live[i]) {
                    s.stream[k] = NULL;
                }
            }
            xSemaphoreGive(s.streams_lock);
            httpd_req_async_handler_complete(live[i]);
            httpd_sess_trigger_close(s.httpd, fd); /* a reader too slow for its frames goes, not back to the pool */
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Start                                                                      */
/* ------------------------------------------------------------------------- */

/* Until hub_net owns Ethernet (eth-switch train), net_mcast brings it up while multicast is on. The
 * server starts once there is an address: lwIP is then set up, and nothing listens before it matters. */
static bool wait_for_network(void)
{
#if CONFIG_HUB_MULTICAST
    bool said = false;
    for (;;) {
        net_mcast_stats_t m;
        net_mcast_get_stats(&m);
        if (m.ip_ok) {
            return true;
        }
        if (!said) {
            ESP_LOGI(TAG, "waiting for an Ethernet address (multicast brings Ethernet up)");
            said = true;
        }
        vTaskDelay(pdMS_TO_TICKS(NET_POLL_MS));
    }
#else
    return false;
#endif
}

static void start_task(void *arg)
{
    s.events_task = xTaskGetCurrentTaskHandle(); /* this task stays as the events task */
    if (!wait_for_network()) {
        ESP_LOGW(TAG, "no Ethernet in this build (multicast off): operator web API not started");
        vTaskDelete(NULL);
        return;
    }
    esp_netif_init(); /* already done by whoever brought Ethernet up: returns at once */

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = CONFIG_HUB_WEB_PORT;
    cfg.core_id = TASK_CORE;
    cfg.task_priority = TASK_PRIORITY;
    cfg.stack_size = SERVER_STACK;
    cfg.max_open_sockets = MAX_SOCKETS;
    cfg.backlog_conn = BACKLOG;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 3;
    cfg.max_resp_headers = WEB_MAX_HEADERS;
    cfg.max_req_hdr_len = HDR_MAX;
    /* Each recv and send waits at most 1 s; conn_recv()/conn_send()/send_vec() hold a whole request and its
     * answer to HUB_WEB_REQUEST_MS (a client that trickles bytes passes every single wait), a stream frame to
     * FRAME_MS; a send that waited its 1 s is tried again within them (2026-10-27). */
    cfg.recv_wait_timeout = 1;
    cfg.send_wait_timeout = 1;
    cfg.open_fn = conn_open;
    cfg.close_fn = conn_close;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    if (httpd_start(&s.httpd, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server did not start: operator web API off");
        vTaskDelete(NULL);
        return;
    }
    static const httpd_method_t METHODS[] = {HTTP_GET, HTTP_POST, HTTP_OPTIONS};
    for (size_t i = 0; i < sizeof METHODS / sizeof METHODS[0]; i++) {
        const httpd_uri_t u = {.uri = "/*", .method = METHODS[i], .handler = handle};
        httpd_register_uri_handler(s.httpd, &u);
    }
    /* The PIN check asked with no PIN counts nothing: it says whether the LAN needs one (web_core). */
    const hub_api_who_t probe = {HUB_API_FROM_LAN, "hub_web", "boot"};
    const bool open = hub_ctl_check_pin(&probe, NULL, NULL) == HUB_API_OK;
    ESP_LOGI(TAG, "operator web API on port %d (%s, %u bundle file%s)", CONFIG_HUB_WEB_PORT,
             open ? "open to the LAN: no PIN (ADR-0013)" : hub_ctl_pin_set() ? "PIN set" : "no PIN: read only",
             (unsigned)s.web.cfg.n_files, s.web.cfg.n_files == 1 ? "" : "s");
    ESP_LOGI(TAG, "request budget %u/s (burst %u, %u kept for changes), %u/s per client (burst %u); %d sockets, "
                  "backlog %d, request %u ms, idle %u ms, events every %d ms; event frame %d ms, refused at accept "
                  "after %u requests in one Retry-After",
             (unsigned)s.web.cfg.rate_per_s, (unsigned)s.web.cfg.rate_burst, (unsigned)s.web.cfg.post_reserve,
             (unsigned)s.web.cfg.client_rate_per_s, (unsigned)s.web.cfg.client_burst, MAX_SOCKETS, BACKLOG,
             (unsigned)CONFIG_HUB_WEB_REQUEST_MS, (unsigned)CONFIG_HUB_WEB_IDLE_MS, EVENT_PERIOD_MS, FRAME_MS,
             (unsigned)s.web.cfg.admit_ignored);
    /* This task stays as the events task. */
    events_task(NULL);
}

esp_err_t hub_web_start(void)
{
    /* The server task's large answer: GET /api/v1/listeners?n=200 is about 90-100 KB. Without memory for it
     * the read still answers in ANSWER_BUF (503 BUSY past about 70 phones), so it is not a reason to stay off. */
    char *big = alloc_buf(LISTENERS_BUF);
    s.buf = (web_buf_t){alloc_buf(REQUEST_MAX), REQUEST_MAX, alloc_buf(ANSWER_BUF), ANSWER_BUF,
                        big, big != NULL ? LISTENERS_BUF : 0};
    s.ev_buf = (web_buf_t){alloc_buf(64), 64, alloc_buf(ANSWER_BUF), ANSWER_BUF, NULL, 0};
    s.body = alloc_buf(REQUEST_MAX);
    s.snap = alloc_buf(sizeof *s.snap);
    s.ev_snap = alloc_buf(sizeof *s.ev_snap);
    s.streams_lock = xSemaphoreCreateMutex();
    const size_t bytes = 2 * REQUEST_MAX + 64 + 2 * ANSWER_BUF + 2 * sizeof *s.snap;
    if (s.buf.line == NULL || s.buf.out == NULL || s.ev_buf.line == NULL || s.ev_buf.out == NULL || s.body == NULL ||
        s.snap == NULL || s.ev_snap == NULL || s.streams_lock == NULL) {
        ESP_LOGE(TAG, "no memory for the buffers (%u bytes, %s): operator web API off", (unsigned)bytes, BUF_RAM);
        return ESP_ERR_NO_MEM;
    }
    if (big == NULL) {
        ESP_LOGW(TAG, "no memory for the %u-byte listeners answer (%s): GET /api/v1/listeners answers in %u bytes",
                 (unsigned)LISTENERS_BUF, BUF_RAM, (unsigned)ANSWER_BUF);
    }
    ESP_LOGI(TAG, "buffers: %u bytes in %s (answers %u bytes each, listeners %u)",
             (unsigned)(bytes + (big != NULL ? LISTENERS_BUF : 0)), BUF_RAM, (unsigned)ANSWER_BUF,
             (unsigned)(big != NULL ? LISTENERS_BUF : 0));

    const web_config_t cfg = {
        .pin_check = pin_check,
        .pin_set = pin_set,
        .files = s.files,
        .n_files = web_bundle(s.files, WEB_BUNDLE_MAX_FILES),
        .events = true,
        .rate_per_s = CONFIG_HUB_WEB_RATE_PER_S,
        .rate_burst = CONFIG_HUB_WEB_RATE_BURST,
        .backend = backend,
        .journal = web_journal,
        .np_changes = np_changes,
        .client_rate_per_s = CONFIG_HUB_WEB_CLIENT_RATE_PER_S,
        .client_burst = CONFIG_HUB_WEB_CLIENT_BURST,
        .post_reserve = CONFIG_HUB_WEB_POST_RESERVE,
        .admit_ignored = CONFIG_HUB_WEB_REFUSE_AT_ACCEPT,
    };
    web_init(&s.web, &cfg);
    web_conns_init(&s.conns, CONFIG_HUB_WEB_REQUEST_MS, CONFIG_HUB_WEB_IDLE_MS, FRAME_MS);

    if (xTaskCreatePinnedToCore(start_task, "hub_web", EVENTS_STACK, NULL, TASK_PRIORITY, NULL, TASK_CORE) !=
        pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

#else /* !CONFIG_HUB_WEB_ENABLE */

esp_err_t hub_web_start(void)
{
    return ESP_OK;
}

#endif
