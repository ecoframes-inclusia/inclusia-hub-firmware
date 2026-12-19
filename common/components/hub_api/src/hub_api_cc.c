/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api_cc - captions on phones (control-api.md "Captions on phones", ADR-0026; the cue list's format:
 * multicast.md "Captions on phones"): the fields of caption_upload / _delete / _live, base64url, the cue list's
 * structure, the one unfinished upload, the rule that a list of the film that plays never changes during it, and
 * the timeline from the Show Player's report. Pure C, host-tested (test/test_cc.c).
 */
#include "hub_api.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Names                                                                      */
/* ------------------------------------------------------------------------- */

const char *hub_api_cc_kind_name(int kind)
{
    switch (kind) {
        case HUB_API_CC_SUBTITLES:
            return "subtitles";
        case HUB_API_CC_SDH:
            return "sdh";
        case HUB_API_CC_LIVE:
            return "live";
        case HUB_API_CC_AD:
            return "ad";
        default:
            return "?";
    }
}

const char *hub_api_cc_cue_kind_name(int kind)
{
    static const char *const names[] = {"dialogue", "sound", "music", "description"};
    return kind >= 0 && kind <= (int)HUB_API_CC_CUE_DESCRIPTION ? names[kind] : "?";
}

const char *hub_api_cc_air_name(int air)
{
    return air == 0 ? "waiting" : air == 1 ? "on_air" : "?";
}

const char *hub_api_cc_reason_name(int reason)
{
    static const char *const names[] = {"tick", "seek", "pause", "play", "film", "play_now", "stop"};
    return reason >= 0 && reason <= HUB_API_CC_STOP ? names[reason] : "?";
}

const char *hub_api_cc_state_name(int state)
{
    static const char *const names[] = {"stopped", "playing", "paused"};
    return state >= 0 && state < 3 ? names[state] : "?";
}

/* ------------------------------------------------------------------------- */
/* base64url                                                                  */
/* ------------------------------------------------------------------------- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int hub_api_b64url_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    const size_t need = (n / 3) * 4 + (n % 3 == 0 ? 0 : n % 3 + 1);
    if (cap < need + 1) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0u) |
                           (i + 2 < n ? (uint32_t)in[i + 2] : 0u);
        out[o++] = B64[(v >> 18) & 63u];
        out[o++] = B64[(v >> 12) & 63u];
        if (i + 1 < n) {
            out[o++] = B64[(v >> 6) & 63u];
        }
        if (i + 2 < n) {
            out[o++] = B64[v & 63u];
        }
    }
    out[o] = '\0';
    return (int)o;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '-' ? 62 : c == '_' ? 63 : -1;
}

int hub_api_b64url_decode(const char *s, uint8_t *out, size_t cap)
{
    const size_t n = strlen(s);
    if (n % 4 == 1) {
        return -1; /* one character holds no whole byte */
    }
    const size_t bytes = (n / 4) * 3 + (n % 4 == 0 ? 0 : n % 4 - 1);
    if (bytes > cap) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        uint32_t v = 0;
        const size_t k = n - i < 4 ? n - i : 4;
        for (size_t j = 0; j < 4; j++) {
            int d = 0;
            if (j < k) {
                d = b64_value(s[i + j]);
                if (d < 0) {
                    return -1;
                }
            }
            v = v << 6 | (uint32_t)d;
        }
        out[o++] = (uint8_t)(v >> 16);
        if (k > 2) {
            out[o++] = (uint8_t)(v >> 8);
        }
        if (k > 3) {
            out[o++] = (uint8_t)v;
        }
    }
    return (int)o;
}

/* ------------------------------------------------------------------------- */
/* The fields                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    hub_api_np_field_fn get;
    void *ctx;
    const char **field;
    char *msg;
    size_t len;
} cc_parse_t;

static hub_api_err_t bad(cc_parse_t *p, const char *field, const char *rule)
{
    if (p->field != NULL) {
        *p->field = field;
    }
    if (p->msg != NULL && p->len > 0) {
        snprintf(p->msg, p->len, "%s: %s", field, rule);
    }
    return HUB_API_ERR_BAD_ARG;
}

/* The field's value, NULL when it was not sent or is empty. */
static const char *value(cc_parse_t *p, const char *key)
{
    const char *v = p->get(p->ctx, key);
    return v != NULL && v[0] != '\0' ? v : NULL;
}

/* A whole number of digits only in [lo, hi]. */
static bool to_u64(const char *s, uint64_t lo, uint64_t hi, uint64_t *out)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    uint64_t v = 0;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9' || v > 1000000000000ULL) {
            return false;
        }
        v = v * 10u + (uint64_t)(*s - '0');
    }
    if (v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

/* Well-formed UTF-8 (no overlong forms, no surrogates, nothing above U+10FFFF) without control characters
 * (U+0000-U+001F, U+007F-U+009F, U+2028, U+2029): the cue list's text rules (multicast.md). */
static bool text_ok(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        const uint8_t c = s[i];
        uint32_t cp;
        size_t k;
        if (c < 0x80) {
            cp = c;
            k = 1;
        } else if (c >= 0xC2 && c <= 0xDF) {
            cp = c & 0x1Fu;
            k = 2;
        } else if (c >= 0xE0 && c <= 0xEF) {
            cp = c & 0x0Fu;
            k = 3;
        } else if (c >= 0xF0 && c <= 0xF4) {
            cp = c & 0x07u;
            k = 4;
        } else {
            return false;
        }
        if (i + k > n) {
            return false;
        }
        for (size_t j = 1; j < k; j++) {
            if ((s[i + j] & 0xC0u) != 0x80u) {
                return false;
            }
            cp = cp << 6 | (s[i + j] & 0x3Fu);
        }
        if ((k == 3 && cp < 0x800u) || (k == 4 && (cp < 0x10000u || cp > 0x10FFFFu)) ||
            (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || cp == 0x2028u || cp == 0x2029u) {
            return false;
        }
        i += k;
    }
    return true;
}

static hub_api_err_t text_field(cc_parse_t *p, const char *key, char *dst, size_t lo, size_t max, const char *rule)
{
    const char *v = p->get(p->ctx, key);
    const size_t n = v != NULL ? strlen(v) : 0;
    if (n < lo || n > max || (n != 0 && !text_ok((const uint8_t *)v, n))) {
        return bad(p, key, rule);
    }
    if (n != 0) {
        memcpy(dst, v, n);
    }
    dst[n] = '\0';
    return HUB_API_OK;
}

static bool is_lang(const char *s)
{
    return s != NULL && strlen(s) == 3 && s[0] >= 'a' && s[0] <= 'z' && s[1] >= 'a' && s[1] <= 'z' && s[2] >= 'a' &&
           s[2] <= 'z';
}

hub_api_err_t hub_api_cc_parse(hub_api_cmd_t cmd, hub_api_cc_req_t *out, uint8_t *buf, size_t cap,
                               hub_api_np_field_fn get, void *ctx, const char **field, char *msg, size_t len)
{
    cc_parse_t p = {get, ctx, field, msg, len};
    uint64_t v;
    hub_api_err_t e;
    memset(out, 0, sizeof *out);
    if (field != NULL) {
        *field = NULL;
    }
    if (msg != NULL && len > 0) {
        msg[0] = '\0';
    }
    if (cmd != HUB_API_CMD_CAPTION_UPLOAD && cmd != HUB_API_CMD_CAPTION_DELETE && cmd != HUB_API_CMD_CAPTION_LIVE) {
        return HUB_API_ERR_NOT_FOUND;
    }
    const char *s = value(&p, "session");
    if (cmd == HUB_API_CMD_CAPTION_DELETE && s != NULL && strcmp(s, "all") == 0) {
        out->session = 0;
        return HUB_API_OK;
    }
    if (!to_u64(s, 1, HUB_API_CC_SESSIONS, &v)) {
        return bad(&p, "session", cmd == HUB_API_CMD_CAPTION_DELETE ? "1..8 or all" : "1..8");
    }
    out->session = (uint8_t)v;
    if (cmd == HUB_API_CMD_CAPTION_DELETE) {
        return HUB_API_OK;
    }
    const bool upload = cmd == HUB_API_CMD_CAPTION_UPLOAD;
    if ((e = text_field(&p, "label", out->label, upload ? 1 : 0, HUB_API_CC_LABEL_MAX,
                        "1..64 bytes of UTF-8 text")) != HUB_API_OK) {
        return e;
    }
    if (upload) {
        if (!to_u64(value(&p, "size"), HUB_API_CC_LIST_HDR, HUB_API_CC_LIST_MAX, &v)) {
            return bad(&p, "size", "16..204800");
        }
        out->size = (uint32_t)v;
        s = value(&p, "hash");
        if (s == NULL || strlen(s) != 16) {
            return bad(&p, "hash", "16 hex digits");
        }
        uint64_t h = 0;
        for (int i = 0; i < 16; i++) {
            const char c = s[i];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) {
                return bad(&p, "hash", "16 hex digits");
            }
            h = h << 4 | (uint64_t)d;
        }
        if (h == 0) {
            return bad(&p, "hash", "16 hex digits");
        }
        out->hash = h;
        if (!to_u64(value(&p, "offset"), 0, HUB_API_CC_LIST_MAX - 1u, &v) || v % HUB_API_CC_CHUNK_MAX != 0) {
            return bad(&p, "offset", "a multiple of 8192 below size");
        }
        out->offset = (uint32_t)v;
        s = value(&p, "data");
        const int n = s != NULL ? hub_api_b64url_decode(s, buf, cap < HUB_API_CC_CHUNK_MAX ? cap : HUB_API_CC_CHUNK_MAX)
                                : -1;
        if (n <= 0) {
            return bad(&p, "data", "base64url, at most 8192 bytes");
        }
        out->data = buf;
        out->data_len = (size_t)n;
        return HUB_API_OK;
    }

    /* caption_live */
    s = value(&p, "lang");
    if (s != NULL) {
        if (!is_lang(s)) {
            return bad(&p, "lang", "3 lowercase letters (ISO 639-3)");
        }
        memcpy(out->lang, s, 4);
    }
    s = value(&p, "clear");
    if (s != NULL && strcmp(s, "0") != 0 && strcmp(s, "1") != 0) {
        return bad(&p, "clear", "0 or 1");
    }
    out->clear = s != NULL && s[0] == '1';
    if (out->clear) {
        return HUB_API_OK; /* no text */
    }
    if ((e = text_field(&p, "line1", out->line1, 1, HUB_API_CC_LINE_MAX, "1..200 bytes of UTF-8 text")) != HUB_API_OK ||
        (e = text_field(&p, "line2", out->line2, 0, HUB_API_CC_LINE_MAX, "0..200 bytes of UTF-8 text")) != HUB_API_OK ||
        (e = text_field(&p, "speaker", out->speaker, 0, HUB_API_CC_SPEAKER_MAX, "0..32 bytes of UTF-8 text")) !=
            HUB_API_OK) {
        return e;
    }
    s = value(&p, "kind");
    out->cue_kind = 0;
    if (s != NULL) {
        int k = -1;
        for (int i = 0; i < 3; i++) { /* no description: a live cue has no AD (control-api.md "Live cues") */
            if (strcmp(s, hub_api_cc_cue_kind_name(i)) == 0) {
                k = i;
            }
        }
        if (k < 0) {
            return bad(&p, "kind", "dialogue, sound or music");
        }
        out->cue_kind = (uint8_t)k;
    }
    s = value(&p, "show_ms");
    if (s != NULL) {
        if (!to_u64(s, 0, HUB_API_CC_SHOW_MS_MAX, &v)) {
            return bad(&p, "show_ms", "0..600000");
        }
        out->show_ms = (uint32_t)v;
    }
    return HUB_API_OK;
}

/* ------------------------------------------------------------------------- */
/* The cue list                                                               */
/* ------------------------------------------------------------------------- */

static uint32_t be32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static const char *list_err(size_t *err_off, size_t off, const char *name)
{
    if (err_off != NULL) {
        *err_off = off;
    }
    return name;
}

const char *hub_api_cc_list_info(const uint8_t *list, size_t len, hub_api_cc_info_t *out, size_t *err_off)
{
    hub_api_cc_info_t info;
    memset(&info, 0, sizeof info);
    if (err_off != NULL) {
        *err_off = 0;
    }
    if (len < HUB_API_CC_LIST_HDR || len > HUB_API_CC_LIST_MAX) {
        return list_err(err_off, 0, "size");
    }
    if (list[0] != 'A' || list[1] != 'C' || list[2] != 'U' || list[3] != 1) {
        return list_err(err_off, 0, "header");
    }
    for (int i = 0; i < 3; i++) {
        if (list[4 + i] < 'a' || list[4 + i] > 'z') {
            return list_err(err_off, 4, "header");
        }
        info.lang[i] = (char)list[4 + i];
    }
    info.kind = list[7];
    info.film = be32(list + 8);
    if ((info.kind != HUB_API_CC_SUBTITLES && info.kind != HUB_API_CC_SDH && info.kind != HUB_API_CC_AD) ||
        info.film == 0) {
        return list_err(err_off, info.film == 0 ? 8 : 7, "header");
    }
    const uint32_t count = be32(list + 12);
    size_t off = HUB_API_CC_LIST_HDR;
    uint32_t last_start = 0;
    /* description cues only in an AD list: phones without AD refuse a subtitles list that has one */
    const uint8_t cue_kind_max = info.kind == HUB_API_CC_AD ? (uint8_t)HUB_API_CC_CUE_DESCRIPTION : 2u;
    for (uint32_t c = 0; c < count; c++) {
        if (off + HUB_API_CC_CUE_HDR > len) {
            return list_err(err_off, off, "truncated");
        }
        const uint8_t *q = list + off;
        const uint32_t start = be32(q), end = be32(q + 4);
        const size_t sp = q[9], l1 = q[10], l2 = q[11];
        if (end <= start) {
            return list_err(err_off, off, "times");
        }
        if (c > 0 && start < last_start) {
            return list_err(err_off, off, "order");
        }
        if (q[8] > cue_kind_max) {
            return list_err(err_off, off + 8, "kind");
        }
        if (sp > HUB_API_CC_SPEAKER_MAX || l1 == 0 || l1 > HUB_API_CC_LINE_MAX || l2 > HUB_API_CC_LINE_MAX) {
            return list_err(err_off, off + 9, "text");
        }
        if (off + HUB_API_CC_CUE_HDR + sp + l1 + l2 > len) {
            return list_err(err_off, off, "truncated");
        }
        const uint8_t *t = q + HUB_API_CC_CUE_HDR;
        if (!text_ok(t, sp) || !text_ok(t + sp, l1) || !text_ok(t + sp + l1, l2)) {
            return list_err(err_off, off + HUB_API_CC_CUE_HDR, "text");
        }
        if (c == 0) {
            info.first_ms = start;
        }
        if (end > info.last_ms) {
            info.last_ms = end;
        }
        last_start = start;
        off += HUB_API_CC_CUE_HDR + sp + l1 + l2;
    }
    if (off != len) {
        return list_err(err_off, off, "trailing");
    }
    info.cues = count;
    if (out != NULL) {
        *out = info;
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* The upload                                                                 */
/* ------------------------------------------------------------------------- */

static hub_api_err_t chunk_bad(const char **field, char *msg, size_t len, const char *f, const char *fmt,
                               unsigned long n)
{
    if (field != NULL) {
        *field = f;
    }
    if (msg != NULL && len > 0) {
        char rule[64];
        snprintf(rule, sizeof rule, fmt, n);
        snprintf(msg, len, "%s: %s", f, rule);
    }
    return HUB_API_ERR_BAD_ARG;
}

hub_api_err_t hub_api_cc_upload_chunk(hub_api_cc_upload_t *u, const hub_api_cc_req_t *rq, hub_api_cc_chunk_t *res,
                                      const char **field, char *msg, size_t len)
{
    *res = HUB_API_CC_CHUNK_TAKEN;
    if (field != NULL) {
        *field = NULL;
    }
    if (msg != NULL && len > 0) {
        msg[0] = '\0';
    }
    if (rq->size < HUB_API_CC_LIST_HDR || rq->size > HUB_API_CC_LIST_MAX || rq->size > u->cap || u->buf == NULL) {
        return chunk_bad(field, msg, len, "size", "16..%lu", (unsigned long)HUB_API_CC_LIST_MAX);
    }
    if (rq->offset % HUB_API_CC_CHUNK_MAX != 0 || rq->offset >= rq->size) {
        return chunk_bad(field, msg, len, "offset", "a multiple of %lu below size", (unsigned long)HUB_API_CC_CHUNK_MAX);
    }
    const uint32_t want_len = rq->size - rq->offset < HUB_API_CC_CHUNK_MAX ? rq->size - rq->offset : HUB_API_CC_CHUNK_MAX;
    if (rq->data == NULL || rq->data_len != want_len) {
        return chunk_bad(field, msg, len, "data", "%lu bytes, the last chunk the rest", (unsigned long)HUB_API_CC_CHUNK_MAX);
    }
    if (rq->offset == 0) {
        u->active = true;
        u->session = rq->session;
        memcpy(u->label, rq->label, sizeof u->label);
        u->size = rq->size;
        u->hash = rq->hash;
        u->received = 0;
    } else {
        if (!u->active) {
            return chunk_bad(field, msg, len, "offset", "%lu (no upload: start at 0)", 0ul);
        }
        if (rq->session != u->session) {
            return chunk_bad(field, msg, len, "session", "%lu, as at offset 0", (unsigned long)u->session);
        }
        if (rq->size != u->size || rq->hash != u->hash || strcmp(rq->label, u->label) != 0) {
            const char *f = rq->size != u->size ? "size" : rq->hash != u->hash ? "hash" : "label";
            return chunk_bad(field, msg, len, f, "as at offset %lu", 0ul);
        }
        if (u->received > 0 && rq->offset == u->last_offset && rq->data_len == u->last_len &&
            memcmp(u->buf + rq->offset, rq->data, rq->data_len) == 0) {
            *res = HUB_API_CC_CHUNK_REPEAT; /* a retry after a lost answer */
            return HUB_API_OK;
        }
        if (rq->offset != u->received) {
            return chunk_bad(field, msg, len, "offset", "%lu", (unsigned long)u->received);
        }
    }
    memcpy(u->buf + rq->offset, rq->data, rq->data_len);
    u->received = rq->offset + (uint32_t)rq->data_len;
    u->last_offset = rq->offset;
    u->last_len = (uint32_t)rq->data_len;
    if (u->received == u->size) {
        *res = HUB_API_CC_CHUNK_COMPLETE;
        u->active = false; /* the list stays in u->buf until the caller took it */
    }
    return HUB_API_OK;
}

/* ------------------------------------------------------------------------- */
/* The rule and the timeline                                                  */
/* ------------------------------------------------------------------------- */

/* A film plays or starts within 10 s by the Show Player's last report (stale or not): the film rule of the
 * names between films (hub_api_show_names_check()). */
static bool film_plays(const hub_api_np_view_t *v)
{
    switch (v->r.state) {
        case HUB_API_NP_PLAYING:
        case HUB_API_NP_PAUSED:
        case HUB_API_NP_BLACKOUT:
            return true;
        case HUB_API_NP_ARMED:
            return v->r.countdown_ms < HUB_API_SHOW_ARMED_MIN_MS;
        default:
            return false;
    }
}

hub_api_err_t hub_api_cc_change_check(const hub_api_np_t *np, uint64_t now_ms, uint32_t old_film, uint32_t new_film)
{
    hub_api_np_view_t v;
    if ((old_film == 0 && new_film == 0) || np == NULL || !hub_api_np_view(np, now_ms, &v) || !film_plays(&v)) {
        return HUB_API_OK;
    }
    const uint32_t f = v.r.film;
    if (f != 0 && f != old_film && f != new_film) {
        return HUB_API_OK; /* neither list is the film that plays: the next film's lists */
    }
    return HUB_API_ERR_FILM_PLAYING;
}

bool hub_api_cc_timeline(const hub_api_np_t *np, uint64_t now_ms, hub_api_cc_timeline_t *out)
{
    hub_api_np_view_t v;
    memset(out, 0, sizeof *out);
    if (np == NULL || !hub_api_np_view(np, now_ms, &v)) {
        return false;
    }
    const uint8_t st = v.r.state;
    out->state = st == HUB_API_NP_PLAYING || st == HUB_API_NP_BLACKOUT ? 1 : st == HUB_API_NP_PAUSED ? 2 : 0;
    out->film = out->state == 0 ? 0 : v.r.film;
    out->position_ms = out->state == 0 ? 0 : v.r.position_ms;
    out->rate = out->state == 1 ? v.r.rate : 0;
    out->approx = v.r.epoch == 0;
    out->stale = v.stale;
    out->reason = v.r.reason;
    out->epoch = v.r.epoch;
    out->usb_pos = v.r.usb_pos;
    return true;
}
