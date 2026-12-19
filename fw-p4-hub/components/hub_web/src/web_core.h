/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * web_core - the HTTP side of docs/control-api.md for the LAN (part p4-web), in pure C.
 *
 * Everything hub_web decides about a request lives here, so it is host-tested and the same code runs
 * in the PC stand-in server (host/web_host.c) that tools/api_sim/contract_test.py checks:
 *   - who asks: {HUB_API_FROM_LAN, X-Hub-Client, the client's address} (hub_api_who_t) for the PIN
 *     check, the backend and the journal;
 *   - the PIN: X-Hub-Pin on every POST and on reading a profile file goes to the PIN check
 *     (hub_ctl_check_pin() on the hub: the PIN, its lockout and the journal of wrong PINs are
 *     hub_ctl's; web_core never sees the PIN), and its refusals become the answers of
 *     control-api.md "Authentication" (LOCKED_OUT with retry_after_ms, PIN_WRONG with attempts_left);
 *     when hub_ctl lets the LAN change without a PIN (ADR-0013) its check passes and info.needs_pin
 *     is false, with nothing else changed here;
 *   - X-Hub-Client on every POST; no CORS (OPTIONS is refused, no Access-Control header is ever sent);
 *   - a Host check against DNS rebinding and an Origin check on POSTs;
 *   - a request rate limit;
 *   - the operator app's bundle (www/files.txt: <name>.gz served at /<name>, index.html also at /);
 *   - the event stream's frames: `event: status` every 200 ms and after a change, `event: now_playing`
 *     when the hub's now-playing change counter moved (control-api.md "Events, RAM and the journal").
 * The answers themselves come from a backend that speaks the laptop cable's request lines
 * (`<METHOD> <path>[?query] [<form body>]` in, `{"status":N,"body":...}` out) for who asks: hubctl's
 * console_api_answer_as() on the hub, which sends every action through hub_ctl_do(), so the cable and
 * the LAN give the same answers; hubctl's cable_sim (api_sim) on the PC.
 * Error names, HTTP statuses and default texts are hub_api's.
 *
 * Not thread-safe: one caller at a time per web_t (the server task). web_event_frame(),
 * web_event_frames() and web_stream_start() touch no web_t state and may run in another task when the
 * backend and np_changes allow two callers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEB_CLIENT_MAX     40 /* X-Hub-Client as passed on (the journal cuts it to 40 bytes too) */
#define WEB_PEER_MAX       47 /* the client's address */
/* A request line: a profile's 8192 bytes URL-encoded (up to 3 bytes each) in profile_save's body, as
 * hubctl's console takes it (25599 bytes). The body may take all but 256 bytes of it. */
#define WEB_REQUEST_MAX    25600
#define WEB_BODY_MAX       (WEB_REQUEST_MAX - 256)
/* The backend's answer, as the cable's (32 KB since 2026-10-08): any status, at least hubctl's
 * CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD (console_api.h; the largest 16-version status with
 * status.audio and status.load: about 23 KB escaped, 28 KB with every text at its limit), and an event
 * tick's frames (that status plus a copy of its now_playing, CONSOLE_NOW_PLAYING_JSON_MAX); hub_web.c
 * checks both at build time. A smaller one answers such a status 503 BUSY. Was 20480 (an 8192-byte
 * profile JSON-escaped). */
#define WEB_ANSWER_MAX     32768
/* GET /api/v1/listeners with n=200 (control-api.md "Listeners", ADR-0034): about 90 KB (200 phones of about
 * 390 bytes, 16 streams with their worst phones, the totals; p4-ctl's request said about 100 KB) in one
 * answer, so a read of it goes into web_buf_t.big when the caller has one. 128 KB holds it with a third to
 * spare. */
#define WEB_LISTENERS_ANSWER_MAX 131072
#define WEB_MAX_HEADERS    8
#define WEB_EVENT_PREFIX   "event: status\ndata: "
#define WEB_NP_EVENT_PREFIX "event: now_playing\ndata: " /* added 2026-10-02 (now playing, ADR-0017) */

typedef enum {
    WEB_GET = 0,
    WEB_POST,
    WEB_OPTIONS,
    WEB_OTHER, /* any other method */
} web_method_t;

/** One file of the operator app's bundle, as listed in www/files.txt (name ends in .gz). */
typedef struct {
    const char *name;
    const uint8_t *data;
    size_t len;
} web_file_t;

/**
 * The backend: answer one request line for `who` as the laptop cable does (console_api_answer_as()).
 * @param who   the LAN client ({HUB_API_FROM_LAN, X-Hub-Client, address}); NULL for the server's own
 *              reads (the event stream's status)
 * @param line  `<METHOD> <path>[?query] [<form body>]`, writable (parsed in place)
 * @param out   the whole answer {"status":N,"body":...}, NUL-terminated
 * @return the HTTP status
 */
typedef int (*web_backend_fn)(void *ctx, const hub_api_who_t *who, char *line, char *out, size_t cap);

/**
 * The PIN check of one request (hub_ctl_check_pin()): `given` is X-Hub-Pin (NULL = absent). Returns
 * HUB_API_OK, PIN_NOT_SET, PIN_REQUIRED, PIN_WRONG (r->attempts_left) or LOCKED_OUT
 * (r->retry_after_ms); it journals the wrong PINs and lockouts it counts (r->counted). Asked with
 * given NULL it must count and journal nothing: web_core also asks that way for info.needs_pin
 * (HUB_API_OK there = the hub's control is open to the LAN, ADR-0013: info.needs_pin false).
 */
typedef hub_api_err_t (*web_pin_check_fn)(void *ctx, const hub_api_who_t *who, const char *given,
                                          hub_api_pin_result_t *r);

/** The hub has a PIN for the LAN (info.pin_set; hub_ctl_pin_set()). */
typedef bool (*web_pin_set_fn)(void *ctx);

/**
 * The hub's now-playing change counter (hub_api_np_view_t.changes from hub_ctl_get_now_playing()): it
 * moves on every change that sends `event: now_playing` (the film, its state or its sender; going
 * stale; off), never for a report that only moves the position. Added 2026-10-02 (ADR-0017).
 * @return false when there is none (no now_playing events, and a now_playing POST sends no extra
 *         status event)
 */
typedef bool (*web_np_changes_fn)(void *ctx, uint32_t *changes);

/** One journal line of the web layer itself: a change it refused before the backend saw it. */
typedef void (*web_journal_fn)(void *ctx, const char *line);

typedef struct {
    web_pin_check_fn pin_check; /* NULL: every PIN check answers PIN_NOT_SET */
    web_pin_set_fn pin_set;     /* NULL: info.pin_set false */
    const web_file_t *files;
    size_t n_files;
    bool events;              /* this server streams GET /api/v1/events */
    uint32_t rate_per_s;      /* requests per second on average (0 = no limit) */
    uint32_t rate_burst;      /* and in one burst */
    web_backend_fn backend;
    web_journal_fn journal;   /* may be NULL */
    void *ctx;                /* for backend, journal and the callbacks */
    /* Added 2026-10-02 (now playing, ADR-0017): */
    web_np_changes_fn np_changes; /* NULL: no now_playing events */
    /* Added 2026-10-26 (bench step 4 part A: about 25 answers a second cost the audio): */
    uint32_t client_rate_per_s; /* one client (by address) per second on average; 0 = no limit per client */
    uint32_t client_burst;      /* and in one burst */
    uint32_t post_reserve;      /* requests of the shared budget only changes (POST) may take: a read leaves
                                 * them, so an operator's STOP still passes while phones poll the budget empty;
                                 * since 2026-10-27 also of each client's own budget (at most client_burst - 1),
                                 * so a client's reads never refuse its own changes (the Show Player's now
                                 * playing reports next to its status polls) */
    /* Added 2026-10-27 (bench step 4 part C: a refused connection still costs the audio): */
    uint32_t admit_ignored;     /* an address that asked this many times during one Retry-After wait of its own
                                 * budget is refused at accept (web_admit()) until that wait ends; 0 = never */
} web_config_t;

/* One client of the per-client budget (added 2026-10-26). */
typedef struct {
    char peer[WEB_PEER_MAX + 1]; /* "" = free */
    uint64_t tokens;             /* thousandths of a request */
    uint64_t ms;                 /* last refill */
    /* Added 2026-10-27: its last refusal by its own budget */
    uint64_t wait_until;         /* when the Retry-After it was sent ends */
    uint32_t ignored;            /* requests refused before then (the first one included) */
} web_rate_client_t;

#define WEB_RATE_CLIENTS 8 /* clients the per-client budget follows; the least recently seen goes first */

typedef struct {
    web_config_t cfg;
    /* rate limit: a token bucket, in thousandths of a request */
    uint64_t tokens;
    uint64_t rate_ms;
    bool rate_started;
    /* the request being answered */
    char client[WEB_CLIENT_MAX + 1]; /* X-Hub-Client, visible ASCII ("" when absent) */
    char peer[WEB_PEER_MAX + 1];
    hub_api_who_t who;               /* {HUB_API_FROM_LAN, client, peer} */
    /* Added 2026-10-26: the per-client budget and the last refusal's Retry-After (an answer header). */
    web_rate_client_t clients[WEB_RATE_CLIENTS];
    char retry_after[12];
} web_t;

typedef struct {
    web_method_t method;
    const char *target; /* the request target as received: path[?query] */
    const char *host;   /* header values; NULL = absent */
    const char *origin;
    const char *client; /* X-Hub-Client */
    const char *pin;    /* X-Hub-Pin */
    const char *body;   /* the POST body (URL-encoded form fields) */
    size_t body_len;
    const char *peer;   /* the client's address, for the journal */
    uint64_t now_ms;
    /* Added 2026-10-26: */
    const char *connection; /* the Connection header; NULL = absent */
    bool http10;            /* the request line says HTTP/1.0 (web_conn_http10()) */
} web_req_t;

typedef struct {
    const char *name;
    const char *value;
} web_header_t;

typedef struct {
    int status;
    const char *content_type;
    const char *body; /* into the buffers or a file; body_len bytes */
    size_t body_len;
    web_header_t headers[WEB_MAX_HEADERS];
    size_t n_headers;
    bool stream;  /* GET /api/v1/events: start an event stream (status, type and headers set, no body) */
    bool changed; /* a change reached the hub: send an event now (a now_playing report only when the
                   * counter moved: the once-a-second position reports send no extra status event) */
    /* Added 2026-10-26: */
    bool close;   /* close the connection after this answer (it carries `Connection: close`): the client
                   * asked (web_wants_close()); never for a stream */
} web_resp_t;

/** One tick of an event stream (web_event_frames()): both events, one after the other in the buffer. */
typedef struct {
    const char *np;     /* WEB_NP_EVENT_PREFIX <status.now_playing, null when absent> "\n\n" */
    size_t np_len;
    const char *status; /* WEB_EVENT_PREFIX <the status snapshot> "\n\n", right after np */
    size_t status_len;
    bool np_have;       /* the hub has a now-playing counter: np_changes is its value before the snapshot */
    uint32_t np_changes;
} web_frames_t;

/** What one event stream sent last (web_stream_*()). */
typedef struct {
    bool np_have;
    uint32_t np_sent; /* the counter when this stream started or last sent `event: now_playing` */
} web_stream_t;

/** Scratch space of one caller: the request line and the backend's answer (the answer's body ends here). */
typedef struct {
    char *line;
    size_t line_cap;
    char *out;
    size_t out_cap;
    /* Added 2026-10-20 (the phones' reports, ADR-0034): a larger answer buffer for GET /api/v1/listeners
     * alone (WEB_LISTENERS_ANSWER_MAX); NULL = that read answers in `out` like every other (and 503 BUSY
     * when it does not fit). The events task has none. */
    char *big;
    size_t big_cap;
} web_buf_t;

/** Set up w from cfg (copied). */
void web_init(web_t *w, const web_config_t *cfg);

/** Answer one request. The answer may point into b and into w's files. */
void web_answer(web_t *w, const web_req_t *r, const web_buf_t *b, web_resp_t *out);

/** An error answer {"ok":false,"error","message"} in b->out, for the server's own refusals. */
void web_error(const web_buf_t *b, hub_api_err_t e, const char *message, web_resp_t *out);

/**
 * One event of the stream: `event: status\ndata: <the status snapshot>\n\n` in b->out.
 * @return false when the backend gave no status
 */
bool web_event_frame(const web_t *w, const web_buf_t *b, const char **frame, size_t *len);

/**
 * One tick of the event stream in b->out (added 2026-10-02): the hub's now-playing counter is read
 * first, then the status snapshot; f->np is the `event: now_playing` frame with the snapshot's
 * now_playing member (null when absent), directly followed by the `event: status` frame (f->status).
 * Send web_stream_next()'s bytes from f->np or f->status.
 * @return false when the backend gave no status
 */
bool web_event_frames(const web_t *w, const web_buf_t *b, web_frames_t *f);

/** A new stream: the counter now is what it has seen (no now_playing event at its start, as api_sim). */
void web_stream_start(const web_t *w, web_stream_t *st);

/**
 * What this tick sends to one stream: both events (from f->np) when the counter differs from the one
 * this stream last sent, else the status event alone (from f->status). Updates st.
 */
void web_stream_next(web_stream_t *st, const web_frames_t *f, const char **data, size_t *len);

/**
 * The value of the top-level member `key` of the JSON object json[0..len) (strings with escapes,
 * nested objects and arrays skipped as JSON): *val and *vlen, without the spaces around it.
 * @return false when json is no object or has no such member
 */
bool web_json_member(const char *json, size_t len, const char *key, const char **val, size_t *vlen);

/**
 * Whether the server closes the connection after its answer (added 2026-10-26): the Connection header
 * (NULL = absent) has the token `close`, or the request is HTTP/1.0 without the token `keep-alive`.
 * Tokens are a comma-separated list, matched without case.
 */
bool web_wants_close(const char *connection, bool http10);

/**
 * Whether a new connection from `peer` is served (added 2026-10-27): false while that address is in a
 * Retry-After wait of its own budget and has asked cfg.admit_ignored times or more during it (a client
 * that does not wait). Such a connection is reset at once, before its request is read: a refusal then
 * costs the hub an accept and a reset, not a request, a 503 answer and a close. A client that waits as
 * told is never refused here, and neither is any address while admit_ignored is 0.
 */
bool web_admit(web_t *w, const char *peer, uint64_t now_ms);

/* ------------------------------------------------------------------------- */
/* The answer on the wire (added 2026-10-27)                                  */
/* ------------------------------------------------------------------------- */

#define WEB_HEAD_MAX       1024 /* the status line and headers of any answer (web_head()) */
#define WEB_CHUNK_HEAD_MAX 20   /* a chunk's size line (web_chunk_head()) */

/**
 * The status line and headers of answer o, ending in the blank line, as esp_http_server writes them
 * (`HTTP/1.1 <status>`, Content-Type, then Content-Length or, for a stream, `Transfer-Encoding: chunked`,
 * then o's headers): hub_web sends them with the body in one call instead of one call per piece.
 * @return the length, 0 when it does not fit in cap (send an error instead)
 */
size_t web_head(const web_resp_t *o, char *out, size_t cap);

/** A chunk's size line `<hex>\r\n` (the chunk's data and `\r\n` follow). @return its length */
size_t web_chunk_head(size_t len, char *out, size_t cap);

/**
 * A client's address as text (added 2026-10-27, round2-fix): `addr` is 4 bytes (IPv4) or 16 (IPv6), in
 * network order. esp_http_server listens on IPv6 when lwIP has it, so an IPv4 client comes as an
 * IPv4-mapped address (::ffff:a.b.c.d): that one is written as a.b.c.d, the address operators know. Until
 * then every client was "?", which made all of them one client for the per-client budget, web_admit() and
 * the journal. @return the length, 0 for another addr_len or a cap too small
 */
size_t web_peer_text(const uint8_t *addr, size_t addr_len, char *out, size_t cap);

/* ------------------------------------------------------------------------- */
/* Connections (added 2026-10-26, bench step 4 part A)                        */
/* ------------------------------------------------------------------------- */

/*
 * What a slow or idle client may hold. A request must be read and answered within request_ms of its
 * first byte (a client that sends or reads a few bytes a second is dropped then, quietly: the server has
 * one task and would wait for it); an event stream's frame must go out within frame_ms; a kept-alive
 * connection with no request for idle_ms is closed. The caller locks (the server task and the events task
 * both use it) and calls these around every recv and send of a connection.
 */
#define WEB_CONN_MAX 8 /* at least the server's sockets */

typedef struct {
    int fd;           /* -1 = free */
    bool stream;      /* an event stream: no idle limit, each frame within frame_ms */
    bool http10;      /* the request line read last says HTTP/1.0 */
    uint8_t line;     /* the request line: 0 = not begun, 1 = in it, 2 = read */
    char tail[10];    /* its last bytes so far, NUL-terminated */
    uint64_t busy_ms; /* when the request being read and answered (or the stream frame) began; 0 = idle */
    uint64_t last_ms; /* when the last one ended, or the connection opened */
    /* Added 2026-10-27: */
    char peer[WEB_PEER_MAX + 1]; /* the client's address, read once at accept ("" = unknown) */
    bool refused;                /* web_admit() said no: reset at its first recv, its request unread */
} web_conn_t;

typedef struct {
    web_conn_t c[WEB_CONN_MAX];
    uint32_t request_ms;
    uint32_t idle_ms;
    uint32_t frame_ms;
} web_conns_t;

void web_conns_init(web_conns_t *t, uint32_t request_ms, uint32_t idle_ms, uint32_t frame_ms);

/** A new connection; false when the table is full (refuse it). */
bool web_conn_open(web_conns_t *t, int fd, uint64_t now_ms);

/** The connection is gone. */
void web_conn_closed(web_conns_t *t, int fd);

/**
 * Before a recv or send on fd: false when its request (or stream frame) is past its deadline: drop the
 * connection. On an idle connection this starts the deadline. An unknown fd passes.
 */
bool web_conn_io(web_conns_t *t, int fd, uint64_t now_ms);

/** Bytes received on fd: the request line's HTTP version is noted (web_conn_http10()). */
void web_conn_rx(web_conns_t *t, int fd, const char *data, size_t n);

/** The request read on fd says HTTP/1.0. */
bool web_conn_http10(const web_conns_t *t, int fd);

/**
 * The answer (or a stream frame) went out: fd is idle; its next request starts a new deadline.
 * @return how long it took from its first byte, in ms (0 when fd was idle or is unknown; added 2026-10-27)
 */
uint32_t web_conn_done(web_conns_t *t, int fd, uint64_t now_ms);

/** Note fd's client address (added 2026-10-27; cut to WEB_PEER_MAX). */
void web_conn_set_peer(web_conns_t *t, int fd, const char *peer);

/** fd's client address into out (cap bytes); false when unknown (added 2026-10-27). */
bool web_conn_peer(const web_conns_t *t, int fd, char *out, size_t cap);

/** fd is refused (web_admit()): its next recv fails (added 2026-10-27). */
void web_conn_refuse(web_conns_t *t, int fd);

/** fd was refused at accept. */
bool web_conn_refused(const web_conns_t *t, int fd);

/** fd now carries an event stream. */
void web_conn_stream(web_conns_t *t, int fd);

/**
 * The connections to close now (at most max into fds): idle (no request) for idle_ms or more, or a
 * request begun request_ms or more ago that is not being served (the client stopped sending). Streams are
 * never listed: their sender drops them when a frame misses its deadline.
 */
size_t web_conns_expired(const web_conns_t *t, uint64_t now_ms, int *fds, size_t max);

/** Open connections, streams included. */
size_t web_conns_count(const web_conns_t *t);

/** "200 OK" etc. for a status line. */
const char *web_status_text(int status);

/** The Content-Type for a bundle file's name (the extension before .gz). */
const char *web_content_type(const char *name);

#ifdef __cplusplus
}
#endif
