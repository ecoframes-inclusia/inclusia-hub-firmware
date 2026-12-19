/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * web_core - see web_core.h. Messages follow tools/api_sim/api_sim.py, so the operator app sees the
 * same answers from the simulation, the cable and the LAN.
 */
#include "web_core.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define API_PREFIX      "/api/"
#define EVENTS_PATH     "/api/v1/events"
#define INFO_PATH       "/api/v1/info"
#define PROFILES_PREFIX "/api/v1/profiles/"
#define ACTION_PREFIX   "/api/v1/action/"
#define NP_ACTION_PATH  ACTION_PREFIX "now_playing"
#define LISTENERS_PATH  "/api/v1/listeners"
#define REQUEST_MILLI   1000u /* a request costs one token */

/* The operator app is one self-contained page (docs/operator-app.md): inline script and styles, calls
 * to its own origin only. Blob URLs are the log download. */
#define BUNDLE_CSP                                                                                             \
    "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "                \
    "img-src 'self' data: blob:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; "                \
    "form-action 'none'"

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

static bool starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool starts_with_ci(const char *s, const char *prefix)
{
    for (; *prefix != '\0'; s++, prefix++) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) {
            return false;
        }
    }
    return true;
}

static bool ends_with_ci(const char *s, size_t n, const char *suffix)
{
    const size_t k = strlen(suffix);
    if (n < k) {
        return false;
    }
    for (size_t i = 0; i < k; i++) {
        if (tolower((unsigned char)s[n - k + i]) != tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static void add_header(web_resp_t *o, const char *name, const char *value)
{
    if (o->n_headers < WEB_MAX_HEADERS) {
        o->headers[o->n_headers++] = (web_header_t){name, value};
    }
}

static void journal(const web_t *w, const char *line)
{
    if (w->cfg.journal != NULL) {
        w->cfg.journal(w->cfg.ctx, line);
    }
}

/* Visible ASCII only: request lines of the cable carry no space, CR or LF (docs/hubctl.md). */
static bool visible_ascii(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)s[i] <= 0x20 || (unsigned char)s[i] >= 0x7f) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Answers                                                                    */
/* ------------------------------------------------------------------------- */

static void api_headers(web_resp_t *o)
{
    add_header(o, "Cache-Control", "no-store");
    add_header(o, "X-Content-Type-Options", "nosniff");
}

/* {"ok":false,"error":"<CODE>","message":"<msg>"[,"<key>":<value>]}. Messages are this file's own
 * texts (no quote or backslash), never a client's input. */
static void error_answer(const web_buf_t *b, hub_api_err_t e, const char *msg, const char *key, int64_t value,
                         web_resp_t *o)
{
    memset(o, 0, sizeof *o);
    int n;
    if (key != NULL) {
        n = snprintf(b->out, b->out_cap, "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\",\"%s\":%" PRId64 "}",
                     hub_api_err_name(e), msg, key, value);
    } else {
        n = snprintf(b->out, b->out_cap, "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}", hub_api_err_name(e),
                     msg);
    }
    o->status = hub_api_err_http(e);
    o->content_type = "application/json; charset=utf-8";
    o->body = b->out;
    o->body_len = n < 0 ? 0 : ((size_t)n < b->out_cap ? (size_t)n : b->out_cap - 1);
    api_headers(o);
}

void web_error(const web_buf_t *b, hub_api_err_t e, const char *message, web_resp_t *out)
{
    error_answer(b, e, message, NULL, 0, out);
}

const char *web_status_text(int status)
{
    switch (status) {
    case 200: return "200 OK";
    case 202: return "202 Accepted";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 405: return "405 Method Not Allowed";
    case 409: return "409 Conflict";
    case 413: return "413 Content Too Large";
    case 422: return "422 Unprocessable Content";
    case 429: return "429 Too Many Requests";
    case 501: return "501 Not Implemented";
    case 503: return "503 Service Unavailable";
    default: return status >= 500 ? "500 Internal Server Error" : status >= 400 ? "400 Bad Request" : "200 OK";
    }
}

const char *web_content_type(const char *name)
{
    static const struct {
        const char *ext;
        const char *type;
    } TYPES[] = {
        /* docs/operator-app.md "The bundle in www/" */
        {".html", "text/html; charset=utf-8"}, {".js", "text/javascript; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},   {".svg", "image/svg+xml"},
        {".png", "image/png"},                 {".ico", "image/x-icon"},
        {".json", "application/json"},         {".txt", "text/plain; charset=utf-8"},
    };
    size_t n = strlen(name);
    if (ends_with_ci(name, n, ".gz")) {
        n -= 3;
    }
    for (size_t i = 0; i < sizeof TYPES / sizeof TYPES[0]; i++) {
        if (ends_with_ci(name, n, TYPES[i].ext)) {
            return TYPES[i].type;
        }
    }
    return "application/octet-stream";
}

/* ------------------------------------------------------------------------- */
/* The PIN (control-api.md "Authentication": hub_ctl checks it)               */
/* ------------------------------------------------------------------------- */

/**
 * The PIN check of the request being answered. On a refusal the answer is in o and *counted says
 * whether the check counted a wrong PIN (it journaled that itself).
 */
static hub_api_err_t pin_check(web_t *w, const web_req_t *r, const web_buf_t *b, web_resp_t *o, bool *counted)
{
    hub_api_pin_result_t pr;
    memset(&pr, 0, sizeof pr);
    const hub_api_err_t e = w->cfg.pin_check != NULL ? w->cfg.pin_check(w->cfg.ctx, &w->who, r->pin, &pr)
                                                     : HUB_API_ERR_PIN_NOT_SET;
    *counted = pr.counted;
    switch (e) {
    case HUB_API_OK:
        break;
    case HUB_API_ERR_LOCKED_OUT:
        error_answer(b, e, hub_api_err_text(e), "retry_after_ms", (int64_t)pr.retry_after_ms, o);
        break;
    case HUB_API_ERR_PIN_WRONG:
        error_answer(b, e, hub_api_err_text(e), "attempts_left", (int64_t)pr.attempts_left, o);
        break;
    default:
        error_answer(b, e, hub_api_err_text(e), NULL, 0, o);
        break;
    }
    return e;
}

/**
 * info.needs_pin for who asks: the PIN check asked with no PIN (it counts nothing then). A hub whose
 * control is open to the LAN (ADR-0013, hub_ctl's setting) lets it pass; with a PIN, without one
 * (read only) or while locked out, the LAN needs one.
 */
static bool needs_pin(const web_t *w)
{
    hub_api_pin_result_t pr;
    memset(&pr, 0, sizeof pr);
    return w->cfg.pin_check == NULL || w->cfg.pin_check(w->cfg.ctx, &w->who, NULL, &pr) != HUB_API_OK;
}

/* A change refused here, before the backend (and hub_ctl's journal) saw it: `<who> <action> -> <CODE>`. */
static void journal_refusal(const web_t *w, const char *action, hub_api_err_t e, const char *why)
{
    char who[96], line[224];
    snprintf(line, sizeof line, "%s %.64s -> %s%s", hub_api_who_text(&w->who, who, sizeof who), action,
             hub_api_err_name(e), why);
    journal(w, line);
}

/* ------------------------------------------------------------------------- */
/* Host and Origin                                                            */
/* ------------------------------------------------------------------------- */

static bool is_ipv4(const char *s, size_t n)
{
    int parts = 0;
    size_t i = 0;
    while (i < n) {
        unsigned v = 0;
        size_t digits = 0;
        while (i < n && isdigit((unsigned char)s[i]) && digits < 4) {
            v = v * 10 + (unsigned)(s[i] - '0');
            i++;
            digits++;
        }
        if (digits == 0 || digits > 3 || v > 255) {
            return false;
        }
        parts++;
        if (i < n) {
            if (s[i] != '.' || parts == 4) {
                return false;
            }
            i++;
            if (i == n) {
                return false;
            }
        }
    }
    return parts == 4;
}

/**
 * The Host header names the hub by address, as `localhost`, or by an mDNS name (`*.local`). A browser
 * led to the hub's address through another site's DNS name (DNS rebinding) sends that name and is
 * refused, so a page from elsewhere cannot use the operator's session with the hub.
 */
static bool host_ok(const char *h)
{
    if (h[0] == '[') { /* an IPv6 literal */
        const char *end = strchr(h, ']');
        return end != NULL && (end[1] == '\0' || end[1] == ':');
    }
    const char *colon = strchr(h, ':');
    const size_t n = colon != NULL ? (size_t)(colon - h) : strlen(h);
    if (colon != NULL) {
        const char *p = colon + 1;
        if (*p == '\0' || strlen(p) > 5) {
            return false;
        }
        for (; *p != '\0'; p++) {
            if (!isdigit((unsigned char)*p)) {
                return false;
            }
        }
    }
    if (n == 0 || n > 253) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)h[i];
        if (!(isalnum(c) || c == '-' || c == '.')) {
            return false;
        }
    }
    if (is_ipv4(h, n)) {
        return true;
    }
    if (n == 9 && ends_with_ci(h, n, "localhost")) {
        return true;
    }
    return n > 6 && ends_with_ci(h, n, ".local");
}

/* A POST from a page carries its Origin: it must be this server (scheme://host[:port] = Host). */
static bool origin_ok(const char *origin, const char *host)
{
    const char *p = starts_with_ci(origin, "http://")    ? origin + 7
                    : starts_with_ci(origin, "https://") ? origin + 8
                                                         : NULL;
    if (p == NULL || host == NULL) {
        return false;
    }
    const size_t n = strlen(p);
    if (n != strlen(host)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)host[i])) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* The backend's answer                                                       */
/* ------------------------------------------------------------------------- */

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

/**
 * {"status":N,"body":<X>} in b->out -> X moved to the start of b->out. Returns the status, or 0 when
 * the answer is not one.
 */
static int unwrap(const web_buf_t *b, size_t *len)
{
    const char *p = b->out;
    if (!starts_with(p, "{\"status\":")) {
        return 0;
    }
    p = skip_ws(p + 10);
    int status = 0;
    int digits = 0;
    while (isdigit((unsigned char)*p) && digits < 3) {
        status = status * 10 + (*p++ - '0');
        digits++;
    }
    if (digits != 3 || status < 100 || status > 599) {
        return 0;
    }
    p = skip_ws(p);
    if (*p++ != ',') {
        return 0;
    }
    p = skip_ws(p);
    if (!starts_with(p, "\"body\":")) {
        return 0;
    }
    p = skip_ws(p + 7);
    size_t n = strlen(p);
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == '\t')) {
        n--;
    }
    if (n < 2 || p[n - 1] != '}') {
        return 0;
    }
    n--; /* the answer's closing brace */
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t')) {
        n--;
    }
    if (n == 0) {
        return 0;
    }
    memmove(b->out, p, n);
    b->out[n] = '\0';
    *len = n;
    return status;
}

static unsigned hex4(const char *p, bool *ok)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= (unsigned)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v |= (unsigned)(c - 'A' + 10);
        } else {
            *ok = false;
            return 0;
        }
    }
    return v;
}

static size_t put_utf8(char *o, unsigned cp)
{
    if (cp < 0x80) {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* A JSON string (a text answer: a profile file, the log as text) decoded in place; false if malformed. */
static bool unescape_string(char *s, size_t *len)
{
    size_t n = *len;
    if (n < 2 || s[0] != '"' || s[n - 1] != '"') {
        return false;
    }
    size_t o = 0;
    for (size_t i = 1; i < n - 1; i++) {
        char c = s[i];
        if (c != '\\') {
            s[o++] = c;
            continue;
        }
        if (++i >= n - 1) {
            return false;
        }
        c = s[i];
        switch (c) {
        case '"': s[o++] = '"'; break;
        case '\\': s[o++] = '\\'; break;
        case '/': s[o++] = '/'; break;
        case 'b': s[o++] = '\b'; break;
        case 'f': s[o++] = '\f'; break;
        case 'n': s[o++] = '\n'; break;
        case 'r': s[o++] = '\r'; break;
        case 't': s[o++] = '\t'; break;
        case 'u': {
            bool ok = true;
            if (i + 4 > n - 2) { /* four hex digits before the closing quote */
                return false;
            }
            unsigned cp = hex4(s + i + 1, &ok);
            i += 4;
            if (cp >= 0xD800 && cp < 0xDC00) { /* a surrogate pair */
                if (i + 6 > n - 2 || s[i + 1] != '\\' || s[i + 2] != 'u') {
                    return false;
                }
                const unsigned lo = hex4(s + i + 3, &ok);
                if (lo < 0xDC00 || lo >= 0xE000) {
                    return false;
                }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
            }
            if (!ok) {
                return false;
            }
            /* The escape takes 6 or 12 bytes, its UTF-8 at most 4: the output never overtakes the input. */
            o += put_utf8(s + o, cp);
            break;
        }
        default: return false;
        }
    }
    s[o] = '\0';
    *len = o;
    return true;
}

/* Set `"key":<bool>` in the JSON text s (the first occurrence); len and the text grow by at most 1. */
static void set_bool(char *s, size_t *len, size_t cap, const char *key, bool v)
{
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    char *p = strstr(s, pat);
    if (p == NULL) {
        return;
    }
    p = (char *)skip_ws(p + strlen(pat));
    const size_t old = starts_with(p, "true") ? 4 : starts_with(p, "false") ? 5 : 0;
    const size_t now = v ? 4 : 5;
    if (old == 0 || *len - old + now + 1 > cap) {
        return;
    }
    const size_t tail = *len - (size_t)(p + old - s);
    memmove(p + now, p + old, tail + 1);
    memcpy(p, v ? "true" : "false", now);
    *len = *len - old + now;
}

/* The hub's now-playing change counter; false when the config has none. */
static bool np_changes(const web_t *w, uint32_t *changes)
{
    *changes = 0;
    return w->cfg.np_changes != NULL && w->cfg.np_changes(w->cfg.ctx, changes);
}

/* Forward the request to the backend as a cable request line; the answer's body into o. */
static void forward(web_t *w, const web_req_t *r, const web_buf_t *caller, const char *path, web_resp_t *o)
{
    /* The phones' reports can be about 100 KB: that read (and its refusals) use the large buffer. */
    web_buf_t big = *caller;
    if (r->method == WEB_GET && caller->big != NULL && strcmp(path, LISTENERS_PATH) == 0) {
        big.out = caller->big;
        big.out_cap = caller->big_cap;
    }
    const web_buf_t *b = &big;
    const char *method = r->method == WEB_POST ? "POST" : "GET";
    const size_t tl = strlen(r->target);
    const size_t need = strlen(method) + 1 + tl + (r->method == WEB_POST ? 1 + r->body_len : 0) + 1;
    if (need > b->line_cap) {
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "The request is too long.", NULL, 0, o);
        return;
    }
    size_t n = (size_t)snprintf(b->line, b->line_cap, "%s %s", method, r->target);
    if (r->method == WEB_POST && r->body_len > 0) {
        b->line[n++] = ' ';
        memcpy(b->line + n, r->body, r->body_len);
        n += r->body_len;
        b->line[n] = '\0';
    }
    /* The Show Player reports about once a second: only a report that changed the film, its state or
     * its sender sends a status event at once (control-api.md "Events, RAM and the journal"). The
     * counter is hub_ctl's, the one the event streams compare to send event: now_playing. */
    const bool np = r->method == WEB_POST && strcmp(path, NP_ACTION_PATH) == 0;
    uint32_t np_before = 0, np_after = 0;
    const bool np_counted = np && np_changes(w, &np_before);
    b->out[0] = '\0';
    w->cfg.backend(w->cfg.ctx, &w->who, b->line, b->out, b->out_cap);
    const bool np_moved = np_counted && np_changes(w, &np_after) && np_after != np_before;

    size_t len = 0;
    const int status = unwrap(b, &len);
    if (status == 0) {
        error_answer(b, HUB_API_ERR_BUSY, "The hub's control API gave no answer: retry.", NULL, 0, o);
        return;
    }
    memset(o, 0, sizeof *o);
    o->status = status;
    o->content_type = "application/json; charset=utf-8";
    if (b->out[0] == '"') {
        if (!unescape_string(b->out, &len)) {
            error_answer(b, HUB_API_ERR_BUSY, "The hub's control API gave no answer: retry.", NULL, 0, o);
            return;
        }
        o->content_type = "text/plain; charset=utf-8";
    } else if (status == 200 && r->method == WEB_GET && strcmp(path, INFO_PATH) == 0) {
        /* console_api writes the cable's info: whether the LAN needs the PIN is hub_ctl's, and this
         * server has the stream. */
        set_bool(b->out, &len, b->out_cap, "needs_pin", needs_pin(w));
        set_bool(b->out, &len, b->out_cap, "pin_set", w->cfg.pin_set != NULL && w->cfg.pin_set(w->cfg.ctx));
        set_bool(b->out, &len, b->out_cap, "events", w->cfg.events);
    }
    o->body = b->out;
    o->body_len = len;
    o->changed = np ? np_moved : r->method == WEB_POST;
    api_headers(o);
}

/* ------------------------------------------------------------------------- */
/* The bundle                                                                 */
/* ------------------------------------------------------------------------- */

static void serve_file(const web_t *w, const web_buf_t *b, const char *path, size_t path_len, web_resp_t *o)
{
    char name[96];
    if (path_len <= 1) {
        snprintf(name, sizeof name, "index.html.gz");
    } else if (path_len - 1 + 4 <= sizeof name) {
        memcpy(name, path + 1, path_len - 1);
        memcpy(name + path_len - 1, ".gz", 4);
    } else {
        name[0] = '\0';
    }
    for (size_t i = 0; name[0] != '\0' && i < w->cfg.n_files; i++) {
        if (strcmp(w->cfg.files[i].name, name) == 0) {
            memset(o, 0, sizeof *o);
            o->status = 200;
            o->content_type = web_content_type(name);
            o->body = (const char *)w->cfg.files[i].data;
            o->body_len = w->cfg.files[i].len;
            add_header(o, "Content-Encoding", "gzip");
            add_header(o, "Cache-Control", "no-cache");
            add_header(o, "X-Content-Type-Options", "nosniff");
            add_header(o, "X-Frame-Options", "DENY");
            add_header(o, "Referrer-Policy", "no-referrer");
            add_header(o, "Content-Security-Policy", BUNDLE_CSP);
            return;
        }
    }
    error_answer(b, HUB_API_ERR_NOT_FOUND, "No such file.", NULL, 0, o);
}

/* ------------------------------------------------------------------------- */
/* Requests                                                                   */
/* ------------------------------------------------------------------------- */

void web_init(web_t *w, const web_config_t *cfg)
{
    memset(w, 0, sizeof *w);
    w->cfg = *cfg;
    if (w->cfg.rate_burst != 0 && w->cfg.post_reserve >= w->cfg.rate_burst) {
        w->cfg.post_reserve = w->cfg.rate_burst - 1; /* a read still passes on a full budget */
    }
}

/* Refill a bucket of cap thousandths at rate requests a second (= rate thousandths a millisecond). */
static void refill(uint64_t *tokens, uint64_t *ms, uint64_t now, uint32_t rate, uint64_t cap)
{
    if (now > *ms) {
        const uint64_t add = (now - *ms) * rate;
        *tokens = *tokens + add > cap ? cap : *tokens + add;
    }
    *ms = now;
}

/* Milliseconds until a bucket filling at rate requests a second holds need thousandths. */
static uint32_t wait_ms(uint64_t tokens, uint64_t need, uint32_t rate)
{
    return tokens >= need ? 0 : (uint32_t)((need - tokens + rate - 1) / rate);
}

/* The per-client bucket of who asks (w->peer): a new client starts full and takes the place of the one
 * seen least recently. */
static web_rate_client_t *rate_client(web_t *w, uint64_t now)
{
    web_rate_client_t *oldest = &w->clients[0];
    for (size_t i = 0; i < WEB_RATE_CLIENTS; i++) {
        web_rate_client_t *c = &w->clients[i];
        if (c->peer[0] != '\0' && strcmp(c->peer, w->peer) == 0) {
            return c;
        }
        if (c->peer[0] == '\0' || (oldest->peer[0] != '\0' && c->ms < oldest->ms)) {
            oldest = c;
        }
    }
    snprintf(oldest->peer, sizeof oldest->peer, "%s", w->peer);
    oldest->tokens = (uint64_t)w->cfg.client_burst * REQUEST_MILLI;
    oldest->ms = now;
    return oldest;
}

/* Retry-After in whole seconds, at least 1 (control-api.md "Rate limit"). */
static uint32_t retry_s(uint32_t retry_ms)
{
    return retry_ms < 1000 ? 1u : (retry_ms + 999) / 1000;
}

/* What a read leaves in a client's own bucket for its changes: post_reserve, at most its burst - 1. */
static uint64_t client_reserve(const web_t *w)
{
    const uint32_t most = w->cfg.client_burst > 0 ? w->cfg.client_burst - 1 : 0;
    return (uint64_t)(w->cfg.post_reserve < most ? w->cfg.post_reserve : most) * REQUEST_MILLI;
}

/**
 * The request budget: one request from who asks' own bucket (client_rate_per_s) and from the shared one
 * (rate_per_s); in both a read leaves post_reserve requests to the changes. Nothing is taken from either
 * when one refuses. On a refusal *retry_ms is the wait until this request would pass.
 */
static bool rate_take(web_t *w, const web_req_t *r, uint32_t *retry_ms)
{
    const uint64_t now = r->now_ms;
    *retry_ms = 0;
    web_rate_client_t *c = NULL;
    if (w->cfg.client_rate_per_s != 0) {
        c = rate_client(w, now);
        refill(&c->tokens, &c->ms, now, w->cfg.client_rate_per_s, (uint64_t)w->cfg.client_burst * REQUEST_MILLI);
        const uint64_t need = REQUEST_MILLI + (r->method == WEB_POST ? 0 : client_reserve(w));
        if (c->tokens < need) {
            *retry_ms = wait_ms(c->tokens, need, w->cfg.client_rate_per_s);
            /* the wait it is told (web_admit()): a request within it did not wait */
            c->ignored = now < c->wait_until ? c->ignored + 1 : 1;
            const uint64_t until = now + (uint64_t)retry_s(*retry_ms) * 1000;
            if (until > c->wait_until) {
                c->wait_until = until;
            }
            return false;
        }
    }
    if (w->cfg.rate_per_s != 0) {
        const uint64_t cap = (uint64_t)w->cfg.rate_burst * REQUEST_MILLI;
        if (!w->rate_started) {
            w->rate_started = true;
            w->tokens = cap;
            w->rate_ms = now;
        } else {
            refill(&w->tokens, &w->rate_ms, now, w->cfg.rate_per_s, cap);
        }
        const uint64_t need = REQUEST_MILLI + (r->method == WEB_POST ? 0 : (uint64_t)w->cfg.post_reserve * REQUEST_MILLI);
        if (w->tokens < need) {
            *retry_ms = wait_ms(w->tokens, need, w->cfg.rate_per_s);
            return false;
        }
        w->tokens -= REQUEST_MILLI;
    }
    if (c != NULL) {
        c->tokens -= REQUEST_MILLI;
    }
    return true;
}

/* Visible ASCII, cut to cap - 1 bytes; anything else becomes '_'. */
static void copy_visible(char *out, size_t cap, const char *in)
{
    size_t n = 0;
    for (; in != NULL && in[n] != '\0' && n + 1 < cap; n++) {
        const unsigned char c = (unsigned char)in[n];
        out[n] = c > 0x20 && c < 0x7f ? (char)c : '_';
    }
    out[n] = '\0';
}

/* Who asks: {HUB_API_FROM_LAN, X-Hub-Client, the client's address}. */
static void set_who(web_t *w, const web_req_t *r)
{
    copy_visible(w->client, sizeof w->client, r->client);
    copy_visible(w->peer, sizeof w->peer, r->peer != NULL && r->peer[0] != '\0' ? r->peer : "?");
    w->who = (hub_api_who_t){HUB_API_FROM_LAN, w->client, w->peer};
}

bool web_admit(web_t *w, const char *peer, uint64_t now_ms)
{
    if (w->cfg.admit_ignored == 0 || w->cfg.client_rate_per_s == 0 || peer == NULL || peer[0] == '\0') {
        return true;
    }
    char p[WEB_PEER_MAX + 1];
    copy_visible(p, sizeof p, peer); /* as set_who() keeps it */
    for (size_t i = 0; i < WEB_RATE_CLIENTS; i++) {
        const web_rate_client_t *c = &w->clients[i];
        if (c->peer[0] != '\0' && strcmp(c->peer, p) == 0) {
            return !(now_ms < c->wait_until && c->ignored >= w->cfg.admit_ignored);
        }
    }
    return true;
}

static void answer(web_t *w, const web_req_t *r, const web_buf_t *b, web_resp_t *out)
{
    set_who(w, r);
    uint32_t retry_ms;
    if (!rate_take(w, r, &retry_ms)) {
        /* control-api.md "Rate limit": this message (clients repeat a change only after it) and
         * Retry-After in whole seconds, at least 1. */
        error_answer(b, HUB_API_ERR_BUSY, "Too many requests: slow down.", NULL, 0, out);
        snprintf(w->retry_after, sizeof w->retry_after, "%" PRIu32, retry_s(retry_ms));
        add_header(out, "Retry-After", w->retry_after);
        return;
    }
    if (r->method == WEB_OPTIONS || r->method == WEB_OTHER) {
        /* No CORS on the hub (control-api.md "HTTP"): a preflight is never granted. */
        error_answer(b, HUB_API_ERR_BAD_REQUEST,
                     r->method == WEB_OPTIONS ? "No CORS on the hub." : "Only GET and POST.", NULL, 0, out);
        out->status = 405;
        return;
    }
    const size_t tl = r->target != NULL ? strlen(r->target) : 0;
    if (tl == 0 || r->target[0] != '/' || !visible_ascii(r->target, tl)) {
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "Malformed request target.", NULL, 0, out);
        return;
    }
    if (r->host != NULL && !host_ok(r->host)) {
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "Use the hub by its address (the Host header names another site).",
                     NULL, 0, out);
        return;
    }
    const char *q = strchr(r->target, '?');
    const size_t path_len = q != NULL ? (size_t)(q - r->target) : tl;
    if (memchr(r->target, '%', path_len) != NULL) {
        /* No path here needs an escape, and the backend decodes them: /api/v1/%70rofiles/... would
         * reach a profile file past the PIN check below. */
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "Malformed request target.", NULL, 0, out);
        return;
    }
    char path[64]; /* API paths are short; a longer one is no API request */
    snprintf(path, sizeof path, "%.*s", (int)(path_len < sizeof path ? path_len : sizeof path - 1), r->target);

    if (!starts_with(r->target, API_PREFIX)) {
        if (r->method != WEB_GET) {
            error_answer(b, HUB_API_ERR_NOT_FOUND, "Changes go to /api/v1/action/<name>.", NULL, 0, out);
            return;
        }
        serve_file(w, b, r->target, path_len, out);
        return;
    }

    if (r->method == WEB_GET) {
        if (strcmp(path, EVENTS_PATH) == 0) {
            if (!w->cfg.events) {
                error_answer(b, HUB_API_ERR_NOT_SUPPORTED, "No event stream: poll GET /api/v1/status.", NULL, 0, out);
                return;
            }
            memset(out, 0, sizeof *out);
            out->status = 200;
            out->content_type = "text/event-stream";
            out->stream = true;
            api_headers(out);
            return;
        }
        if (starts_with(path, PROFILES_PREFIX)) {
            /* A profile file may hold a broadcast code: reading one needs the PIN. */
            bool counted;
            if (pin_check(w, r, b, out, &counted) != HUB_API_OK) {
                return;
            }
        }
        forward(w, r, b, path, out);
        return;
    }

    /* POST: a change. */
    const char *action = starts_with(path, ACTION_PREFIX) ? path + strlen(ACTION_PREFIX) : path;
    if (w->client[0] == '\0') {
        journal_refusal(w, action, HUB_API_ERR_BAD_REQUEST, " (no X-Hub-Client)");
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "Every change needs the header X-Hub-Client.", NULL, 0, out);
        return;
    }
    if (r->origin != NULL && !origin_ok(r->origin, r->host)) {
        journal_refusal(w, action, HUB_API_ERR_BAD_REQUEST, " (a page of another origin)");
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "A page from another site cannot change the hub.", NULL, 0, out);
        return;
    }
    bool counted = false;
    const hub_api_err_t e = pin_check(w, r, b, out, &counted);
    if (e != HUB_API_OK) {
        if (!counted) { /* a wrong PIN (and the lockout it starts) is journaled by the PIN check */
            journal_refusal(w, action, e, "");
        }
        return;
    }
    if (r->body_len > 0 && (r->body == NULL || !visible_ascii(r->body, r->body_len))) {
        error_answer(b, HUB_API_ERR_BAD_REQUEST, "The body must be URL-encoded form fields.", NULL, 0, out);
        return;
    }
    forward(w, r, b, path, out);
}

void web_answer(web_t *w, const web_req_t *r, const web_buf_t *b, web_resp_t *out)
{
    answer(w, r, b, out);
    out->close = !out->stream && web_wants_close(r->connection, r->http10);
    if (out->close) {
        add_header(out, "Connection", "close");
    }
}

/* Whether the comma-separated list s has the token tok (without case). */
static bool has_token(const char *s, const char *tok)
{
    const size_t k = strlen(tok);
    while (s != NULL && *s != '\0') {
        while (*s == ' ' || *s == '\t' || *s == ',') {
            s++;
        }
        const char *e = s;
        while (*e != '\0' && *e != ',') {
            e++;
        }
        size_t n = (size_t)(e - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) {
            n--;
        }
        if (n == k && starts_with_ci(s, tok)) {
            return true;
        }
        s = e;
    }
    return false;
}

bool web_wants_close(const char *connection, bool http10)
{
    if (has_token(connection, "close")) {
        return true;
    }
    return http10 && !has_token(connection, "keep-alive");
}

/* Append to out[*at..cap); false when it does not fit. */
static bool put(char *out, size_t cap, size_t *at, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static bool put(char *out, size_t cap, size_t *at, const char *fmt, ...)
{
    if (*at >= cap) {
        return false;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + *at, cap - *at, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *at) {
        return false;
    }
    *at += (size_t)n;
    return true;
}

size_t web_head(const web_resp_t *o, char *out, size_t cap)
{
    size_t at = 0;
    bool ok = put(out, cap, &at, "HTTP/1.1 %s\r\nContent-Type: %s\r\n", web_status_text(o->status),
                  o->content_type != NULL ? o->content_type : "text/plain");
    ok = ok && (o->stream ? put(out, cap, &at, "Transfer-Encoding: chunked\r\n")
                          : put(out, cap, &at, "Content-Length: %lu\r\n", (unsigned long)o->body_len));
    for (size_t i = 0; ok && i < o->n_headers; i++) {
        ok = put(out, cap, &at, "%s: %s\r\n", o->headers[i].name, o->headers[i].value);
    }
    ok = ok && put(out, cap, &at, "\r\n");
    return ok ? at : 0;
}

size_t web_chunk_head(size_t len, char *out, size_t cap)
{
    size_t at = 0;
    return put(out, cap, &at, "%lx\r\n", (unsigned long)len) ? at : 0;
}

size_t web_peer_text(const uint8_t *addr, size_t addr_len, char *out, size_t cap)
{
    static const uint8_t MAPPED[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    size_t at = 0;
    if (addr == NULL || out == NULL || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (addr_len == 16 && memcmp(addr, MAPPED, sizeof MAPPED) == 0) {
        addr += 12;
        addr_len = 4;
    }
    if (addr_len == 4) {
        if (!put(out, cap, &at, "%u.%u.%u.%u", addr[0], addr[1], addr[2], addr[3])) {
            out[0] = '\0';
            return 0;
        }
        return at;
    }
    if (addr_len != 16) {
        return 0;
    }
    for (int i = 0; i < 8; i++) { /* every group, uncompressed: at most 39 characters */
        if (!put(out, cap, &at, i == 0 ? "%x" : ":%x", (unsigned)(addr[2 * i] << 8 | addr[2 * i + 1]))) {
            out[0] = '\0';
            return 0;
        }
    }
    return at;
}

bool web_event_frame(const web_t *w, const web_buf_t *b, const char **frame, size_t *len)
{
    static const char PREFIX[] = WEB_EVENT_PREFIX;
    const size_t pl = sizeof PREFIX - 1;
    snprintf(b->line, b->line_cap, "GET /api/v1/status");
    b->out[0] = '\0';
    w->cfg.backend(w->cfg.ctx, NULL, b->line, b->out, b->out_cap);
    size_t n = 0;
    if (unwrap(b, &n) != 200 || b->out[0] != '{' || n + pl + 3 > b->out_cap) {
        return false;
    }
    memmove(b->out + pl, b->out, n);
    memcpy(b->out, PREFIX, pl);
    memcpy(b->out + pl + n, "\n\n", 3);
    *frame = b->out;
    *len = pl + n + 2;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Now playing on the event stream (added 2026-10-02, ADR-0017)               */
/* ------------------------------------------------------------------------- */

static const char *json_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

/* Past one JSON string at p (p at its quote); NULL when it does not end before end. */
static const char *json_skip_string(const char *p, const char *end)
{
    for (p++; p < end; p++) {
        if (*p == '\\') {
            p++;
        } else if (*p == '"') {
            return p + 1;
        }
    }
    return NULL;
}

/* Past one JSON value at p; NULL when it does not end before end. Only strings and nesting are checked. */
static const char *json_skip_value(const char *p, const char *end)
{
    if (p >= end) {
        return NULL;
    }
    if (*p == '"') {
        return json_skip_string(p, end);
    }
    if (*p != '{' && *p != '[') { /* a number, true, false or null */
        const char *q = p;
        while (q < end && *q != ',' && *q != '}' && *q != ']' && *q != ' ' && *q != '\t' && *q != '\r' &&
               *q != '\n') {
            q++;
        }
        return q > p ? q : NULL;
    }
    int depth = 0;
    while (p < end) {
        if (*p == '"') {
            p = json_skip_string(p, end);
            if (p == NULL) {
                return NULL;
            }
            continue;
        }
        if (*p == '{' || *p == '[') {
            depth++;
        } else if (*p == '}' || *p == ']') {
            if (--depth == 0) {
                return p + 1;
            }
        }
        p++;
    }
    return NULL;
}

bool web_json_member(const char *json, size_t len, const char *key, const char **val, size_t *vlen)
{
    const char *end = json + len;
    const size_t kl = strlen(key);
    const char *p = json_ws(json, end);
    if (p >= end || *p != '{') {
        return false;
    }
    p = json_ws(p + 1, end);
    while (p < end && *p == '"') {
        const char *k = p + 1;
        const char *ke = json_skip_string(p, end); /* past the closing quote */
        if (ke == NULL) {
            return false;
        }
        p = json_ws(ke, end);
        if (p >= end || *p != ':') {
            return false;
        }
        const char *v = json_ws(p + 1, end);
        const char *ve = json_skip_value(v, end);
        if (ve == NULL) {
            return false;
        }
        if ((size_t)(ke - 1 - k) == kl && memcmp(k, key, kl) == 0) {
            *val = v;
            *vlen = (size_t)(ve - v);
            return true;
        }
        p = json_ws(ve, end);
        if (p >= end || *p != ',') {
            return false;
        }
        p = json_ws(p + 1, end);
    }
    return false;
}

bool web_event_frames(const web_t *w, const web_buf_t *b, web_frames_t *f)
{
    static const char NP_PREFIX[] = WEB_NP_EVENT_PREFIX;
    static const char ST_PREFIX[] = WEB_EVENT_PREFIX;
    const size_t npl = sizeof NP_PREFIX - 1, stl = sizeof ST_PREFIX - 1;
    memset(f, 0, sizeof *f);
    /* The counter before the snapshot: a change between the two shows in this snapshot and once more
     * at the next tick (the same data twice at worst, never a change left out). */
    f->np_have = np_changes(w, &f->np_changes);
    snprintf(b->line, b->line_cap, "GET /api/v1/status");
    b->out[0] = '\0';
    w->cfg.backend(w->cfg.ctx, NULL, b->line, b->out, b->out_cap);
    size_t n = 0;
    if (unwrap(b, &n) != 200 || b->out[0] != '{') {
        return false;
    }
    const char *v = NULL;
    size_t vl = 0;
    const bool in_status = web_json_member(b->out, n, "now_playing", &v, &vl);
    const size_t v_at = in_status ? (size_t)(v - b->out) : 0;
    if (!in_status) {
        v = "null"; /* absent: clients read absent and null alike */
        vl = 4;
    }
    /* the now_playing frame | the status prefix | the snapshot | "\n\n" */
    const size_t np_len = npl + vl + 2;
    const size_t at = np_len + stl;
    if (at + n + 3 > b->out_cap) {
        return false;
    }
    memmove(b->out + at, b->out, n);
    memcpy(b->out, NP_PREFIX, npl);
    memcpy(b->out + npl, in_status ? b->out + at + v_at : v, vl); /* the value now lies past at: no overlap */
    memcpy(b->out + npl + vl, "\n\n", 2);
    memcpy(b->out + np_len, ST_PREFIX, stl);
    memcpy(b->out + at + n, "\n\n", 3);
    f->np = b->out;
    f->np_len = np_len;
    f->status = b->out + np_len;
    f->status_len = stl + n + 2;
    return true;
}

void web_stream_start(const web_t *w, web_stream_t *st)
{
    st->np_have = np_changes(w, &st->np_sent);
}

void web_stream_next(web_stream_t *st, const web_frames_t *f, const char **data, size_t *len)
{
    if (f->np_have && (!st->np_have || f->np_changes != st->np_sent)) {
        st->np_have = true;
        st->np_sent = f->np_changes;
        *data = f->np;
        *len = f->np_len + f->status_len;
        return;
    }
    *data = f->status;
    *len = f->status_len;
}

/* ------------------------------------------------------------------------- */
/* Connections (added 2026-10-26, bench step 4 part A)                        */
/* ------------------------------------------------------------------------- */

void web_conns_init(web_conns_t *t, uint32_t request_ms, uint32_t idle_ms, uint32_t frame_ms)
{
    memset(t, 0, sizeof *t);
    for (size_t i = 0; i < WEB_CONN_MAX; i++) {
        t->c[i].fd = -1;
    }
    t->request_ms = request_ms;
    t->idle_ms = idle_ms;
    t->frame_ms = frame_ms;
}

static web_conn_t *conn_find(const web_conns_t *t, int fd)
{
    for (size_t i = 0; fd >= 0 && i < WEB_CONN_MAX; i++) {
        if (t->c[i].fd == fd) {
            return (web_conn_t *)&t->c[i];
        }
    }
    return NULL;
}

bool web_conn_open(web_conns_t *t, int fd, uint64_t now_ms)
{
    web_conn_t *c = conn_find(t, fd); /* a number used again before its close was seen */
    for (size_t i = 0; c == NULL && i < WEB_CONN_MAX; i++) {
        if (t->c[i].fd < 0) {
            c = &t->c[i];
        }
    }
    if (c == NULL) {
        return false;
    }
    memset(c, 0, sizeof *c);
    c->fd = fd;
    c->last_ms = now_ms;
    return true;
}

void web_conn_closed(web_conns_t *t, int fd)
{
    web_conn_t *c = conn_find(t, fd);
    if (c != NULL) {
        memset(c, 0, sizeof *c);
        c->fd = -1;
    }
}

bool web_conn_io(web_conns_t *t, int fd, uint64_t now_ms)
{
    web_conn_t *c = conn_find(t, fd);
    if (c == NULL) {
        return true;
    }
    if (c->busy_ms == 0) {
        c->busy_ms = now_ms != 0 ? now_ms : 1; /* 0 means idle */
        return true;
    }
    const uint32_t limit = c->stream ? t->frame_ms : t->request_ms;
    return limit == 0 || now_ms < c->busy_ms || now_ms - c->busy_ms < limit;
}

void web_conn_rx(web_conns_t *t, int fd, const char *data, size_t n)
{
    web_conn_t *c = conn_find(t, fd);
    if (c == NULL || c->stream) {
        return;
    }
    for (size_t i = 0; i < n && c->line < 2; i++) {
        const char ch = data[i];
        if (c->line == 0 && (ch == '\r' || ch == '\n')) {
            continue; /* empty lines before a request (RFC 9112 2.2) */
        }
        if (ch == '\n') {
            size_t k = strlen(c->tail);
            if (k > 0 && c->tail[k - 1] == '\r') {
                c->tail[--k] = '\0';
            }
            c->http10 = k >= 8 && strcmp(c->tail + k - 8, "HTTP/1.0") == 0;
            c->line = 2;
            break;
        }
        c->line = 1;
        size_t k = strlen(c->tail);
        if (k + 1 >= sizeof c->tail) { /* keep the last bytes: the version ends the line */
            memmove(c->tail, c->tail + 1, k);
            k--;
        }
        c->tail[k] = ch;
        c->tail[k + 1] = '\0';
    }
}

bool web_conn_http10(const web_conns_t *t, int fd)
{
    const web_conn_t *c = conn_find(t, fd);
    return c != NULL && c->http10;
}

uint32_t web_conn_done(web_conns_t *t, int fd, uint64_t now_ms)
{
    web_conn_t *c = conn_find(t, fd);
    if (c == NULL) {
        return 0;
    }
    const uint64_t took = c->busy_ms != 0 && now_ms > c->busy_ms ? now_ms - c->busy_ms : 0;
    c->busy_ms = 0;
    c->last_ms = now_ms;
    c->line = 0;
    c->http10 = false;
    c->tail[0] = '\0';
    return took > UINT32_MAX ? UINT32_MAX : (uint32_t)took;
}

void web_conn_set_peer(web_conns_t *t, int fd, const char *peer)
{
    web_conn_t *c = conn_find(t, fd);
    if (c != NULL) {
        snprintf(c->peer, sizeof c->peer, "%s", peer != NULL ? peer : "");
    }
}

bool web_conn_peer(const web_conns_t *t, int fd, char *out, size_t cap)
{
    const web_conn_t *c = conn_find(t, fd);
    if (c == NULL || c->peer[0] == '\0' || cap == 0) {
        return false;
    }
    snprintf(out, cap, "%s", c->peer);
    return true;
}

void web_conn_refuse(web_conns_t *t, int fd)
{
    web_conn_t *c = conn_find(t, fd);
    if (c != NULL) {
        c->refused = true;
    }
}

bool web_conn_refused(const web_conns_t *t, int fd)
{
    const web_conn_t *c = conn_find(t, fd);
    return c != NULL && c->refused;
}

void web_conn_stream(web_conns_t *t, int fd)
{
    web_conn_t *c = conn_find(t, fd);
    if (c != NULL) {
        c->stream = true;
        c->busy_ms = 0; /* each frame starts its own deadline */
    }
}

size_t web_conns_expired(const web_conns_t *t, uint64_t now_ms, int *fds, size_t max)
{
    size_t n = 0;
    for (size_t i = 0; i < WEB_CONN_MAX && n < max; i++) {
        const web_conn_t *c = &t->c[i];
        if (c->fd < 0 || c->stream) {
            continue;
        }
        const bool idle = c->busy_ms == 0 && t->idle_ms != 0 && now_ms >= c->last_ms && now_ms - c->last_ms >= t->idle_ms;
        const bool stuck =
            c->busy_ms != 0 && t->request_ms != 0 && now_ms >= c->busy_ms && now_ms - c->busy_ms >= t->request_ms;
        if (idle || stuck) {
            fds[n++] = c->fd;
        }
    }
    return n;
}

size_t web_conns_count(const web_conns_t *t)
{
    size_t n = 0;
    for (size_t i = 0; i < WEB_CONN_MAX; i++) {
        n += t->c[i].fd >= 0;
    }
    return n;
}
