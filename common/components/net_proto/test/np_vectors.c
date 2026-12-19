/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The net_proto byte vectors (vectors/vectors.json), written from the C implementation itself: every
 * byte string and every expected result below is what net_proto produces or returns. Receivers and
 * other senders (tools/mcast_sim, app-listener, tools/sim/sap_listen.py) check themselves against the
 * file; the host test keeps the file equal to this output. Format: docs/multicast.md "Byte vectors".
 */
#include "np_vectors.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net_proto.h"

/* ---------------- a small JSON writer ---------------- */

#define JB_DEPTH 10

typedef struct {
    char *p;
    size_t len, cap;
    int depth;
    bool first[JB_DEPTH];
    bool inl[JB_DEPTH]; /* one line: items separated by ", " */
    bool bad;           /* out of memory, too deep, or a net_proto call failed */
} jb_t;

static void jb_raw(jb_t *b, const char *s, size_t n)
{
    if (b->bad) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap != 0 ? b->cap : 16384;
        while (b->len + n + 1 > cap) {
            cap *= 2;
        }
        char *q = realloc(b->p, cap);
        if (q == NULL) {
            b->bad = true;
            return;
        }
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

static void jb_printf(jb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void jb_printf(jb_t *b, const char *fmt, ...)
{
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof tmp) {
        b->bad = true;
        return;
    }
    jb_raw(b, tmp, (size_t)n);
}

/* A JSON string; bytes >= 0x80 (UTF-8) are written as they are. */
static void jb_quote(jb_t *b, const char *s, size_t n)
{
    jb_raw(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            char e[2] = {'\\', (char)c};
            jb_raw(b, e, 2);
        } else if (c == '\r') {
            jb_raw(b, "\\r", 2);
        } else if (c == '\n') {
            jb_raw(b, "\\n", 2);
        } else if (c < 0x20) {
            jb_printf(b, "\\u%04x", c);
        } else {
            jb_raw(b, (const char *)&s[i], 1);
        }
    }
    jb_raw(b, "\"", 1);
}

/* Separator, line break and key before the next value. */
static void jb_item(jb_t *b, const char *key)
{
    int d = b->depth;
    if (d > 0) {
        if (!b->first[d]) {
            jb_raw(b, b->inl[d] ? ", " : ",", b->inl[d] ? 2 : 1);
        }
        if (!b->inl[d]) {
            jb_raw(b, "\n", 1);
            for (int i = 0; i < d; i++) {
                jb_raw(b, "  ", 2);
            }
        }
    }
    b->first[d] = false;
    if (key != NULL) {
        jb_quote(b, key, strlen(key));
        jb_raw(b, ": ", 2);
    }
}

static void jb_open(jb_t *b, const char *key, char bracket, bool inl)
{
    jb_item(b, key);
    jb_raw(b, &bracket, 1);
    if (b->depth + 1 >= JB_DEPTH) {
        b->bad = true;
        return;
    }
    b->depth++;
    b->first[b->depth] = true;
    b->inl[b->depth] = inl || b->inl[b->depth - 1];
}

static void jb_close(jb_t *b, char bracket)
{
    int d = b->depth;
    if (d <= 0) {
        b->bad = true;
        return;
    }
    b->depth--;
    if (!b->inl[d] && !b->first[d]) {
        jb_raw(b, "\n", 1);
        for (int i = 0; i < b->depth; i++) {
            jb_raw(b, "  ", 2);
        }
    }
    jb_raw(b, &bracket, 1);
}

static void jb_str(jb_t *b, const char *key, const char *s)
{
    jb_item(b, key);
    if (s == NULL) {
        jb_raw(b, "null", 4);
    } else {
        jb_quote(b, s, strlen(s));
    }
}

static void jb_strn(jb_t *b, const char *key, const char *s, size_t n)
{
    jb_item(b, key);
    jb_quote(b, s, n);
}

static void jb_uint(jb_t *b, const char *key, uint64_t v)
{
    jb_item(b, key);
    jb_printf(b, "%" PRIu64, v);
}

static void jb_bool(jb_t *b, const char *key, bool v)
{
    jb_item(b, key);
    jb_raw(b, v ? "true" : "false", v ? 4 : 5);
}

static void jb_hex(jb_t *b, const char *key, const uint8_t *p, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    jb_item(b, key);
    jb_raw(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        char h[2] = {digits[p[i] >> 4], digits[p[i] & 0x0F]};
        jb_raw(b, h, 2);
    }
    jb_raw(b, "\"", 1);
}

static void jb_ip(jb_t *b, const char *key, uint32_t ip)
{
    char s[16];
    if (np_ipv4_format(ip, s, sizeof s) < 0) {
        b->bad = true;
        return;
    }
    jb_str(b, key, s);
}

static void jb_check(jb_t *b, bool ok)
{
    if (!ok) {
        b->bad = true;
    }
}

static const char *err_name(int err)
{
    switch (err) {
        case NP_ERR_NOSPACE:
            return "nospace";
        case NP_ERR_INVALID:
            return "invalid";
        case NP_ERR_MALFORMED:
            return "malformed";
        case NP_ERR_TAG: /* only in the laptop key (added 2026-10-06) */
            return "tag";
        default:
            return "unknown";
    }
}

static const char *status_name(np_mcast_status_t st)
{
    switch (st) {
        case NP_MCAST_OK:
            return "ok";
        case NP_MCAST_NOT_MULTICAST:
            return "not_multicast";
        case NP_MCAST_MAC_COLLISION:
            return "mac_collision";
        case NP_MCAST_NOT_LOCAL_SCOPE:
            return "not_local_scope";
        case NP_MCAST_RESERVED_SAP:
            return "reserved_sap";
        case NP_MCAST_ODD_PORT:
            return "odd_port";
        case NP_MCAST_DUPLICATE:
            return "duplicate";
    }
    return "unknown";
}

/* ---------------- RTP ---------------- */

static void rtp_header_vectors(jb_t *b)
{
    static const struct {
        const char *name;
        np_rtp_header_t h;
    } cases[] = {
        {"marker, PT 96 (net_proto test)", {true, 96, 0xABCD, 0x01020304u, 0xDEADBEEFu}},
        {"no marker, zero fields", {false, 96, 0, 0, 0}},
        {"maximum field values", {true, 127, 0xFFFF, 0xFFFFFFFFu, 0xFFFFFFFFu}},
        {"PT 0, one 20 ms step", {false, 0, 1, 960, 0x12345678u}},
    };
    jb_open(b, "rtp_header", '[', false);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t buf[NP_RTP_HEADER_LEN];
        np_rtp_header_t back;
        size_t off = 0;
        jb_check(b, np_rtp_pack(&cases[i].h, buf, sizeof buf) == NP_RTP_HEADER_LEN);
        jb_check(b, np_rtp_parse(buf, sizeof buf, &back, &off) == 0 && off == NP_RTP_HEADER_LEN &&
                        back.seq == cases[i].h.seq && back.timestamp == cases[i].h.timestamp);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", cases[i].name);
        jb_bool(b, "marker", cases[i].h.marker);
        jb_uint(b, "payload_type", cases[i].h.payload_type);
        jb_uint(b, "seq", cases[i].h.seq);
        jb_uint(b, "timestamp", cases[i].h.timestamp);
        jb_uint(b, "ssrc", cases[i].h.ssrc);
        jb_hex(b, "hex", buf, sizeof buf);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void rtp_parse_vectors(jb_t *b)
{
    static const uint8_t csrc_ext[] = {0x91, 0x60, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03,
                                       0xAA, 0xAA, 0xAA, 0xAA, 0xBE, 0xDE, 0x00, 0x01, 0x01, 0x02, 0x03, 0x04,
                                       0x55};
    static const uint8_t opus[] = {0x80, 0xE0, 0x12, 0x34, 0x00, 0x00, 0x03, 0xC0, 0x0A, 0x1B, 0x2C, 0x3D,
                                   0xF8, 0x4E, 0x50, 0x00};
    static const uint8_t v1[] = {0x40, 0x60, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3};
    static const uint8_t cc15[] = {0x8F, 0x60, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3};
    static const uint8_t ext_cut[] = {0x90, 0x60, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0xBE, 0xDE};
    static const uint8_t ext_long[] = {0x90, 0x60, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0xBE, 0xDE, 0x00, 0x02, 1, 2, 3, 4};
    static const struct {
        const char *name;
        const uint8_t *p;
        size_t n;
    } cases[] = {
        {"payload after a 12-byte header", opus, sizeof opus},
        {"header only (empty payload)", opus, 12},
        {"CSRC and header extension skipped", csrc_ext, sizeof csrc_ext},
        {"version 1", v1, sizeof v1},
        {"11 bytes", opus, 11},
        {"CSRC count beyond the packet", cc15, sizeof cc15},
        {"extension header cut short", ext_cut, sizeof ext_cut},
        {"extension length beyond the packet", ext_long, sizeof ext_long},
    };
    jb_open(b, "rtp_parse", '[', false);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        np_rtp_header_t h;
        size_t off = 0;
        int r = np_rtp_parse(cases[i].p, cases[i].n, &h, &off);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", cases[i].name);
        jb_hex(b, "hex", cases[i].p, cases[i].n);
        jb_bool(b, "ok", r == 0);
        if (r == 0) {
            jb_bool(b, "marker", h.marker);
            jb_uint(b, "payload_type", h.payload_type);
            jb_uint(b, "seq", h.seq);
            jb_uint(b, "timestamp", h.timestamp);
            jb_uint(b, "ssrc", h.ssrc);
            jb_uint(b, "payload_offset", off);
        } else {
            jb_str(b, "error", err_name(r));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void rtp_seq_newer_vectors(jb_t *b)
{
    static const uint16_t pairs[][2] = {
        {2, 1}, {1, 2}, {5, 5}, {0, 0xFFFF}, {0xFFFF, 0}, {0x7FFF, 0}, {0x8000, 0}, {0, 0x8000}, {0x8001, 0},
    };
    jb_open(b, "rtp_seq_newer", '[', false);
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "a", pairs[i][0]);
        jb_uint(b, "b", pairs[i][1]);
        jb_bool(b, "newer", np_rtp_seq_newer(pairs[i][0], pairs[i][1]));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* The stream vector: 10 frame periods of one stream as net_mcast sends it with double send on. */
#define ST_FRAMES   10
#define ST_SKIPPED  6    /* the sender skips this frame (late or link down): ts jumps, seq does not */
#define ST_SSRC     0x0A1B2C3Du
#define ST_SEQ0     0xFFFCu      /* sequence number wraps after 4 packets */
#define ST_TS0      0xFFFFF100u  /* timestamp wraps after 4 packets (0x100000000 - 4 * 960) */
#define ST_PAYLOAD  4
#define ST_PKT      (NP_RTP_HEADER_LEN + ST_PAYLOAD)
#define ST_MAX_WIRE (2 * ST_FRAMES)

typedef struct {
    uint32_t t_ms;
    uint8_t copy;  /* 1 = first copy, 2 = the repeat 20 ms later */
    uint8_t pkt[ST_PKT];
} wire_t;

static uint32_t list_rng(void *ctx)
{
    const uint32_t **p = ctx;
    return *(*p)++;
}

static size_t make_stream(jb_t *b, wire_t *w)
{
    static const uint32_t rng_values[3] = {ST_SSRC, ST_SEQ0, ST_TS0}; /* np_rtp_stream_init order */
    const uint32_t *rp = rng_values;
    np_rtp_stream_t s;
    uint8_t prev[ST_PKT];
    bool have_prev = false;
    size_t n = 0;

    np_rtp_stream_init(&s, NP_RTP_PT_OPUS, NP_OPUS_TS_STEP_20MS, list_rng, &rp);
    for (uint32_t k = 0; k < ST_FRAMES; k++) {
        if (k == ST_SKIPPED) {
            np_rtp_stream_skip(&s, 1);
            have_prev = false; /* net_mcast: after a skip the previous packet is not repeated */
            continue;
        }
        wire_t *cur = &w[n++];
        cur->t_ms = k * 20u;
        cur->copy = 1;
        jb_check(b, np_rtp_stream_next(&s, cur->pkt, sizeof cur->pkt) == NP_RTP_HEADER_LEN);
        /* Opaque stand-in for the Opus frame: TOC 0xF8 (CELT FB 20 ms mono), "NP", frame number. */
        cur->pkt[12] = 0xF8;
        cur->pkt[13] = 'N';
        cur->pkt[14] = 'P';
        cur->pkt[15] = (uint8_t)k;
        if (have_prev) {
            wire_t *rep = &w[n++];
            rep->t_ms = k * 20u;
            rep->copy = 2;
            memcpy(rep->pkt, prev, sizeof prev);
        }
        memcpy(prev, cur->pkt, sizeof prev);
        have_prev = true;
    }
    return n;
}

/* Reference receiver: duplicates by sequence number, loss = expected - distinct (RFC 3550 6.4.1). */
static void receive(jb_t *b, const wire_t *w, size_t n, const size_t *drop, size_t n_drop, uint32_t *distinct,
                    uint32_t *dups, uint32_t *lost)
{
    bool seen[ST_MAX_WIRE] = {false};
    int lo = -1, hi = -1;
    *distinct = *dups = 0;
    for (size_t i = 0; i < n; i++) {
        bool dropped = false;
        for (size_t j = 0; j < n_drop; j++) {
            dropped |= drop[j] == i;
        }
        np_rtp_header_t h;
        if (dropped || np_rtp_parse(w[i].pkt, ST_PKT, &h, NULL) != 0) {
            continue;
        }
        int idx = (uint16_t)(h.seq - ST_SEQ0);
        jb_check(b, idx < ST_MAX_WIRE);
        if (idx >= ST_MAX_WIRE) {
            continue;
        }
        if (seen[idx]) {
            (*dups)++;
            continue;
        }
        seen[idx] = true;
        (*distinct)++;
        lo = (lo < 0 || idx < lo) ? idx : lo;
        hi = idx > hi ? idx : hi;
    }
    *lost = lo < 0 ? 0 : (uint32_t)(hi - lo + 1) - *distinct;
}

static void rtp_stream_vector(jb_t *b)
{
    wire_t w[ST_MAX_WIRE];
    size_t n = make_stream(b, w);

    jb_open(b, "rtp_stream", '{', false);
    jb_str(b, "about", "One stream as net_mcast sends it with double send on: each 20 ms period sends the new packet, "
                       "then the previous one again (same bytes). The sender skips frame period 6 (late or link "
                       "down): the timestamp advances by 1920, the sequence number by 1, and the packet of period 5 "
                       "is not repeated. Sequence number and timestamp wrap after 4 packets. The payload is an "
                       "opaque 4-byte stand-in for an Opus frame (f8 'N' 'P' period).");
    jb_uint(b, "ssrc", ST_SSRC);
    jb_uint(b, "first_seq", ST_SEQ0);
    jb_uint(b, "first_timestamp", ST_TS0);
    jb_uint(b, "payload_type", NP_RTP_PT_OPUS);
    jb_uint(b, "ts_step", NP_OPUS_TS_STEP_20MS);
    jb_open(b, "skipped_periods", '[', true);
    jb_uint(b, NULL, ST_SKIPPED);
    jb_close(b, ']');
    jb_open(b, "packets", '[', false);
    for (size_t i = 0; i < n; i++) {
        np_rtp_header_t h;
        jb_check(b, np_rtp_parse(w[i].pkt, ST_PKT, &h, NULL) == 0);
        jb_open(b, NULL, '{', true);
        jb_uint(b, "t_ms", w[i].t_ms);
        jb_uint(b, "copy", w[i].copy);
        jb_uint(b, "seq", h.seq);
        jb_uint(b, "timestamp", h.timestamp);
        jb_bool(b, "marker", h.marker);
        jb_hex(b, "hex", w[i].pkt, ST_PKT);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* Receive cases: indexes into "packets" that never arrive. */
    size_t first_copy_2 = 0, both_3[2] = {0, 0}, only_5 = 0, nb = 0;
    for (size_t i = 0; i < n; i++) {
        uint16_t seq = (uint16_t)((w[i].pkt[2] << 8) | w[i].pkt[3]);
        int idx = (uint16_t)(seq - ST_SEQ0);
        if (idx == 2 && w[i].copy == 1) {
            first_copy_2 = i;
        }
        if (idx == 3 && nb < 2) {
            both_3[nb++] = i;
        }
        if (idx == 5) {
            only_5 = i;
        }
    }
    const struct {
        const char *name;
        const size_t *drop;
        size_t n_drop;
    } cases[] = {
        {"every packet arrives", NULL, 0},
        {"first copy of the 3rd packet lost: its repeat saves it", &first_copy_2, 1},
        {"both copies of the 4th packet lost", both_3, 2},
        {"the 6th packet (single copy before the skip) lost", &only_5, 1},
    };
    jb_open(b, "receive", '[', false);
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        uint32_t distinct, dups, lost;
        receive(b, w, n, cases[c].drop, cases[c].n_drop, &distinct, &dups, &lost);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", cases[c].name);
        jb_open(b, "drop", '[', true);
        for (size_t j = 0; j < cases[c].n_drop; j++) {
            jb_uint(b, NULL, cases[c].drop[j]);
        }
        jb_close(b, ']');
        jb_uint(b, "distinct", distinct);
        jb_uint(b, "duplicates", dups);
        jb_uint(b, "lost", lost);
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_close(b, '}');
}

/* ---------------- SDP ---------------- */

#define ORIGIN NP_IPV4(192, 168, 50, 10)

/* The built-in default profile (show_profile_default, venue "Cinema") as net_mcast announces it:
 * session id 1001-1004, version 1, TTL 1, PT 96, ptime 20. */
static const struct {
    const char *name, *info, *lang;
} default_profile[NP_DEFAULT_STREAM_COUNT] = {
    {"Cinema INT", "International", "eng"},
    {"Cinema EL", "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC", "ell"},
    {"Cinema AD",
     "\xCE\x91\xCE\xBA\xCE\xBF\xCF\x85\xCF\x83\xCF\x84\xCE\xB9\xCE\xBA\xCE\xAE "
     "\xCF\x80\xCE\xB5\xCF\x81\xCE\xB9\xCE\xB3\xCF\x81\xCE\xB1\xCF\x86\xCE\xAE",
     "ell"},
    {"Cinema KIDS",
     "\xCE\xA0\xCE\xB1\xCE\xB9\xCE\xB4\xCE\xB9\xCE\xBA\xCE\xAE "
     "\xCE\xB5\xCE\xBA\xCE\xB4\xCE\xBF\xCF\x87\xCE\xAE",
     "ell"},
};

static np_sdp_params_t study_params(void)
{
    np_sdp_params_t p = {
        .session_id = 1002,
        .session_version = 1,
        .origin_ip = ORIGIN,
        .name = "\xC2\xAB\xCE\xA7\xCF\x8E\xCF\x81\xCE\xBF\xCF\x82\xC2\xBB EL", /* «Χώρος» EL */
        .info = "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAE "      /* Ελληνική */
                "\xCE\xBC\xCE\xB5\xCF\x84\xCE\xB1\xCE\xB3\xCE\xBB\xCF\x8E\xCF\x84\xCF\x84" /* μεταγλώττ */
                "\xCE\xB9\xCF\x83\xCE\xB7",                                                /* ιση */
        .group = NP_IPV4(239, 255, 10, 2),
        .ttl = 1,
        .language = "ell",
        .port = 5006,
        .payload_type = NP_RTP_PT_OPUS,
        .ptime_ms = 20,
    };
    return p;
}

static np_sdp_params_t default_params(int i)
{
    np_sdp_params_t p = {
        .session_id = 1001u + (uint32_t)i,
        .session_version = 1,
        .origin_ip = ORIGIN,
        .name = default_profile[i].name,
        .info = default_profile[i].info,
        .group = np_default_streams[i].group,
        .ttl = 1,
        .language = default_profile[i].lang,
        .port = np_default_streams[i].port,
        .payload_type = NP_RTP_PT_OPUS,
        .ptime_ms = 20,
    };
    return p;
}

static void sdp_params_json(jb_t *b, const np_sdp_params_t *p)
{
    jb_open(b, "params", '{', true);
    jb_uint(b, "session_id", p->session_id);
    jb_uint(b, "session_version", p->session_version);
    jb_ip(b, "origin", p->origin_ip);
    jb_str(b, "name", p->name);
    jb_str(b, "info", p->info);
    jb_ip(b, "group", p->group);
    jb_uint(b, "ttl", p->ttl);
    jb_str(b, "language", p->language);
    jb_uint(b, "port", p->port);
    jb_uint(b, "payload_type", p->payload_type);
    jb_uint(b, "ptime_ms", p->ptime_ms);
    if (p->venue_wifi != NULL || p->venue_name != NULL || p->venue_url != NULL) { /* only in the venue key */
        jb_str(b, "venue_wifi", p->venue_wifi);
        jb_str(b, "venue_name", p->venue_name);
        jb_str(b, "venue_url", p->venue_url);
    }
    if (p->direct_port != 0) { /* only in the direct key */
        jb_uint(b, "direct_port", p->direct_port);
    }
    if (p->presentation_ms != 0) { /* only in the presentation key */
        jb_uint(b, "presentation_ms", p->presentation_ms);
    }
    if (p->title != NULL) { /* only in the title key */
        jb_str(b, "title", p->title);
    }
    if (p->phone_only) { /* only in the phone_streams key */
        jb_bool(b, "phone_only", true);
    }
    if (p->channels != 0) { /* only in the stereo key */
        jb_uint(b, "channels", p->channels);
    }
    if (p->role != 0) { /* only in the ad key */
        jb_str(b, "role", np_role_name(p->role));
    }
    if (p->orig_lang != NULL) { /* only in the ad key */
        jb_str(b, "orig_lang", p->orig_lang);
    }
    jb_close(b, '}');
}

typedef struct {
    const char *name;
    np_sdp_params_t p;
} sdp_case_t;

static size_t sdp_cases(sdp_case_t *c)
{
    static const char *names[NP_DEFAULT_STREAM_COUNT] = {
        "default profile INT", "default profile EL", "default profile AD", "default profile KIDS"};
    size_t n = 0;
    c[n++] = (sdp_case_t){"study p.35 EL", study_params()};
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        c[n++] = (sdp_case_t){names[i], default_params(i)};
    }
    c[n] = (sdp_case_t){"study p.35 EL, session_version 2", study_params()};
    c[n++].p.session_version = 2;
    c[n] = (sdp_case_t){"minimal: no i=, a=lang, a=ptime", study_params()};
    c[n].p.name = "Stream";
    c[n].p.info = NULL;
    c[n].p.language = NULL;
    c[n++].p.ptime_ms = 0;
    return n;
}

static void sdp_vectors(jb_t *b)
{
    sdp_case_t c[8];
    size_t n = sdp_cases(c);
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < n; i++) {
        char text[512];
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &c[i].p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* What a sender must refuse (np_sdp_build returns NP_ERR_INVALID). */
    const struct {
        const char *name;
        int field;
    } bad[] = {
        {"unknown language xxx", 0}, {"CR LF in the name", 1}, {"empty name", 2}, {"CR in the info", 3},
        {"port 0", 4},               {"payload type 128", 5},
    };
    jb_open(b, "sdp_build_errors", '[', false);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_sdp_params_t p = study_params();
        switch (bad[i].field) {
            case 0: p.language = "xxx"; break;
            case 1: p.name = "bad\r\nname"; break;
            case 2: p.name = ""; break;
            case 3: p.info = "bad\rinfo"; break;
            case 4: p.port = 0; break;
            default: p.payload_type = 128; break;
        }
        char text[512];
        int r = np_sdp_build(&p, text, sizeof text);
        jb_check(b, r < 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", bad[i].name);
        sdp_params_json(b, &p);
        jb_str(b, "error", err_name(r));
        jb_close(b, '}');
    }
    jb_close(b, ']');

    static const char *codes[] = {"ell", "eng", "fra", "deu", "ita", "spa", "tur", "bul", "ron",
                                  "rus", "ukr", "ara", "zho", "gre", "el",  "ELL", "xxx"};
    jb_open(b, "lang_bcp47", '[', false);
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_str(b, "iso639_3", codes[i]);
        jb_str(b, "bcp47", np_lang_bcp47(codes[i]));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* ---------------- SAP ---------------- */

static void sap_vectors(jb_t *b)
{
    static const uint8_t check[] = "123456789";
    static const uint8_t check_crc[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9', 0x29, 0xB1};
    jb_open(b, "sap_hash", '[', false);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", "CRC-16/CCITT-FALSE check value");
    jb_hex(b, "hex", check, 9);
    jb_uint(b, "hash", np_sap_msg_id_hash((const char *)check, 9));
    jb_close(b, '}');
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", "CRC 0 is sent as 1");
    jb_hex(b, "hex", check_crc, sizeof check_crc);
    jb_uint(b, "hash", np_sap_msg_id_hash((const char *)check_crc, sizeof check_crc));
    jb_close(b, '}');
    jb_close(b, ']');

    sdp_case_t c[8];
    sdp_cases(c);
    const struct {
        const char *name;
        const sdp_case_t *sdp;
        bool is_delete;
    } cases[] = {
        {"announce, study p.35 EL", &c[0], false},
        {"delete, study p.35 EL", &c[0], true},
        {"announce, default profile EL", &c[2], false},
    };
    jb_open(b, "sap", '[', false);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char text[512];
        uint8_t pkt[600];
        int len = np_sdp_build(&cases[i].sdp->p, text, sizeof text);
        jb_check(b, len > 0);
        if (len <= 0) {
            continue;
        }
        np_sap_header_t h = {.is_delete = cases[i].is_delete,
                             .msg_id_hash = np_sap_msg_id_hash(text, (size_t)len),
                             .origin_ip = cases[i].sdp->p.origin_ip};
        int n = np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt);
        jb_check(b, n > 0);
        if (n <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", cases[i].name);
        jb_str(b, "sdp", cases[i].sdp->name);
        jb_bool(b, "delete", h.is_delete);
        jb_uint(b, "msg_id_hash", h.msg_id_hash);
        jb_ip(b, "origin", h.origin_ip);
        jb_hex(b, "hex", pkt, (size_t)n);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    static const uint8_t no_type[] = {0x20, 0x01, 0x12, 0x34, 10, 0, 0, 1, 0x0A, 0x0B, 0x0C, 0x0D,
                                      'v',  '=',  '0',  '\r', '\n'};
    static const uint8_t with_type[] = {0x24, 0x00, 0xBE, 0xEF, 192, 168, 1, 37, 'a', 'p', 'p', 'l', 'i', 'c', 'a',
                                        't',  'i',  'o',  'n',  '/', 's', 'd', 'p', 0,   'v', '=', '0', '\r', '\n'};
    static const uint8_t ipv6[] = {0x30, 0x00, 0x12, 0x34, 10, 0, 0, 1, 'v', '=', '0'};
    static const uint8_t encrypted[] = {0x22, 0x00, 0x12, 0x34, 10, 0, 0, 1, 'v', '=', '0'};
    static const uint8_t compressed[] = {0x21, 0x00, 0x12, 0x34, 10, 0, 0, 1, 'v', '=', '0'};
    static const uint8_t version2[] = {0x40, 0x00, 0x12, 0x34, 10, 0, 0, 1, 'v', '=', '0'};
    static const uint8_t wrong_type[] = {0x20, 0, 0, 1, 1, 2, 3, 4, 't', 'e', 'x', 't', 0, 'v', '=', '0'};
    static const uint8_t no_nul[] = {0x20, 0, 0, 1, 1, 2, 3, 4, 'a', 'p', 'p', 'l', 'i', 'c', 'a', 't', 'i', 'o', 'n'};
    static const uint8_t auth_long[] = {0x20, 0x03, 0x12, 0x34, 10, 0, 0, 1, 1, 2, 3, 4, 'v', '=', '0'};
    static const struct {
        const char *name;
        const uint8_t *p;
        size_t n;
    } pc[] = {
        {"no payload-type field, one word of authentication data", no_type, sizeof no_type},
        {"delete with application/sdp payload type", with_type, sizeof with_type},
        {"IPv6 origin", ipv6, sizeof ipv6},
        {"encrypted", encrypted, sizeof encrypted},
        {"compressed", compressed, sizeof compressed},
        {"version 2", version2, sizeof version2},
        {"payload type text", wrong_type, sizeof wrong_type},
        {"payload type without NUL", no_nul, sizeof no_nul},
        {"authentication data beyond the packet", auth_long, sizeof auth_long},
        {"7 bytes", no_type, 7},
    };
    jb_open(b, "sap_parse", '[', false);
    for (size_t i = 0; i < sizeof pc / sizeof pc[0]; i++) {
        np_sap_header_t h;
        const char *sdp = NULL;
        size_t sdp_len = 0;
        int r = np_sap_parse(pc[i].p, pc[i].n, &h, &sdp, &sdp_len);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", pc[i].name);
        jb_hex(b, "hex", pc[i].p, pc[i].n);
        jb_bool(b, "ok", r == 0);
        if (r == 0) {
            jb_bool(b, "delete", h.is_delete);
            jb_uint(b, "msg_id_hash", h.msg_id_hash);
            jb_ip(b, "origin", h.origin_ip);
            jb_uint(b, "sdp_offset", (size_t)((const uint8_t *)sdp - pc[i].p));
            jb_strn(b, "sdp", sdp, sdp_len);
        } else {
            jb_str(b, "error", err_name(r));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* ---------------- multicast plan ---------------- */

static void plan_vectors(jb_t *b)
{
    jb_open(b, "default_streams", '[', false);
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        uint8_t mac[6];
        np_mcast_mac(np_default_streams[i].group, mac);
        jb_open(b, NULL, '{', true);
        jb_str(b, "tag", np_default_streams[i].tag);
        jb_ip(b, "group", np_default_streams[i].group);
        jb_uint(b, "port", np_default_streams[i].port);
        jb_hex(b, "mac", mac, sizeof mac);
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_open(b, "sap_group", '{', true);
    jb_ip(b, "group", NP_SAP_GROUP);
    jb_uint(b, "port", NP_SAP_PORT);
    jb_close(b, '}');

    static const struct {
        uint32_t group;
        uint16_t port;
    } sc[] = {
        {NP_IPV4(239, 255, 10, 1), 5004}, {NP_IPV4(239, 255, 0, 1), 6000},   {NP_IPV4(192, 168, 1, 1), 5004},
        {NP_IPV4(240, 0, 0, 1), 5004},    {NP_IPV4(224, 0, 0, 251), 5004},   {NP_IPV4(239, 0, 0, 5), 5004},
        {NP_IPV4(239, 128, 0, 9), 5004},  {NP_IPV4(225, 128, 0, 1), 5004},   {NP_IPV4(239, 1, 2, 3), 5004},
        {NP_IPV4(233, 255, 0, 1), 5004},  {NP_IPV4(239, 255, 255, 255), 5004}, {NP_IPV4(239, 255, 10, 1), 5005},
        {NP_IPV4(239, 255, 10, 1), 0},
    };
    jb_open(b, "stream_checks", '[', false);
    for (size_t i = 0; i < sizeof sc / sizeof sc[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_ip(b, "group", sc[i].group);
        jb_uint(b, "port", sc[i].port);
        jb_str(b, "status", status_name(np_mcast_check_stream(sc[i].group, sc[i].port)));
        jb_close(b, '}');
    }
    jb_close(b, ']');

    static const np_mcast_stream_t dup_port[2] = {{"A", NP_IPV4(239, 255, 10, 1), 5004},
                                                  {"B", NP_IPV4(239, 255, 10, 2), 5004}};
    static const np_mcast_stream_t dup_group[2] = {{"A", NP_IPV4(239, 255, 10, 1), 5004},
                                                   {"B", NP_IPV4(239, 255, 10, 1), 5006}};
    const struct {
        const char *name;
        const np_mcast_stream_t *s;
        size_t n;
    } pl[] = {
        {"default plan", np_default_streams, NP_DEFAULT_STREAM_COUNT},
        {"two streams on one port", dup_port, 2},
        {"two streams on one group", dup_group, 2},
    };
    jb_open(b, "plan_checks", '[', false);
    for (size_t i = 0; i < sizeof pl / sizeof pl[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", pl[i].name);
        jb_open(b, "streams", '[', true);
        for (size_t j = 0; j < pl[i].n; j++) {
            jb_open(b, NULL, '{', true);
            jb_ip(b, "group", pl[i].s[j].group);
            jb_uint(b, "port", pl[i].s[j].port);
            jb_close(b, '}');
        }
        jb_close(b, ']');
        jb_str(b, "status", status_name(np_mcast_check_plan(pl[i].s, pl[i].n)));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* ---------------- SDP reading (np_sdp_parse, added 2026-09-28) ---------------- */

#define DESC_VENUE  1 /* the venue fields: in the venue and direct keys */
#define DESC_DIRECT 2 /* direct_port: in the direct key */
#define DESC_PRESENTATION 4 /* presentation_ms: in the presentation key */
#define DESC_TITLE 8 /* title: in the title key */
#define DESC_PHONE 16 /* phone_only: in the phone_streams key */
#define DESC_STEREO 32 /* sprop_stereo: in the stereo key */
#define DESC_ROLE 64 /* role, orig_lang: in the ad key */

/* np_sdp_desc_t as JSON; the later fields only in the keys added with them (older entries stay as they were). */
static void desc_json(jb_t *b, const np_sdp_desc_t *d, int fields)
{
    jb_open(b, "desc", '{', true);
    jb_uint(b, "session_id", d->session_id);
    jb_uint(b, "session_version", d->session_version);
    jb_ip(b, "origin", d->origin_ip);
    jb_str(b, "name", d->name);
    jb_str(b, "info", d->info);
    jb_str(b, "lang", d->lang);
    jb_ip(b, "group", d->group);
    jb_uint(b, "ttl", d->ttl);
    jb_uint(b, "port", d->port);
    jb_uint(b, "payload_type", d->payload_type);
    jb_str(b, "encoding", d->encoding);
    jb_uint(b, "clock_hz", d->clock_hz);
    jb_uint(b, "channels", d->channels);
    jb_uint(b, "ptime_ms", d->ptime_ms);
    if (fields & DESC_VENUE) {
        jb_str(b, "venue_wifi", d->venue_wifi);
        jb_str(b, "venue_name", d->venue_name);
        jb_str(b, "venue_url", d->venue_url);
    }
    if (fields & DESC_DIRECT) {
        jb_uint(b, "direct_port", d->direct_port);
    }
    if (fields & DESC_PRESENTATION) {
        jb_uint(b, "presentation_ms", d->presentation_ms);
    }
    if (fields & DESC_TITLE) {
        jb_str(b, "title", d->title);
    }
    if (fields & DESC_PHONE) {
        jb_bool(b, "phone_only", d->phone_only);
    }
    if (fields & DESC_STEREO) {
        jb_bool(b, "sprop_stereo", d->sprop_stereo);
    }
    if (fields & DESC_ROLE) {
        jb_str(b, "role", np_role_name(d->role));
        jb_str(b, "orig_lang", d->orig_lang);
    }
    jb_close(b, '}');
}

static void sdp_parse_entry(jb_t *b, const char *name, const char *text, size_t len)
{
    np_sdp_desc_t d;
    int r = np_sdp_parse(text, len, &d);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", name);
    jb_strn(b, "text", text, len);
    jb_bool(b, "ok", r == 0);
    if (r == 0) {
        desc_json(b, &d, 0);
    } else {
        jb_str(b, "error", err_name(r));
    }
    jb_close(b, '}');
}

static void sdp_parse_vectors(jb_t *b)
{
    static const struct {
        const char *name, *text;
    } other[] = {
        {"LF line ends, media-level c= and a=lang, two formats, 64-bit session id",
         "v=0\no=user 3908236800123456789 3908236800 IN IP4 10.1.2.3\ns=X\ni=session info\n"
         "c=IN IP4 239.255.1.1/16\nt=0 0\na=lang:en\na=ptime:40\n"
         "m=audio 5008/2 RTP/AVP 97 96\ni=media info\nc=IN IP4 239.255.10.3/1/2\na=lang:el\n"
         "a=rtpmap:96 opus/48000/2\na=rtpmap:97 L16/44100\n"},
        {"video and RTP/SAVP sections first, a second audio section after",
         "v=0\r\no=- 7 8 IN IP4 10.0.0.9\r\ns=Multi\r\nt=0 0\r\n"
         "m=video 6000 RTP/AVP 98\r\nc=IN IP4 239.255.20.1/1\r\ni=video\r\na=lang:fr\r\na=rtpmap:98 H264/90000\r\n"
         "m=audio 6002 RTP/SAVP 96\r\nc=IN IP4 239.255.20.2/1\r\na=lang:de\r\n"
         "m=audio 6004 RTP/AVP 96\r\nc=IN IP4 239.255.20.3/2\r\ni=audio\r\na=rtpmap:96 opus/48000/2\r\n"
         "a=ptime:20\r\nm=audio 6006 RTP/AVP 0\r\nc=IN IP4 239.255.20.4/1\r\na=lang:it\r\na=ptime:10\r\n"},
        {"no s=, no TTL, only bad rtpmap and ptime values",
         "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 0\r\n"
         "a=rtpmap:0 PCMU\r\na=rtpmap:0 /8000\r\na=rtpmap:0 PCMU/x\r\na=rtpmap:0 PCMU/8000/0\r\na=ptime:abc\r\n"},
        {"rtpmap without channels", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n"
                                    "m=audio 5004 RTP/AVP 0\r\na=rtpmap:0 PCMU/8000\r\n"},
        {"v= not first", "o=- 1 1 IN IP4 1.2.3.4\r\nv=0\r\n"},
        {"no c=", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\ns=x\r\nm=audio 5004 RTP/AVP 96\r\n"},
        {"c= only in a video section", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nm=video 5000 RTP/AVP 96\r\n"
                                       "c=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n"},
        {"only an RTP/SAVP audio section", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\n"
                                           "m=audio 5004 RTP/SAVP 96\r\n"},
        {"IPv6 origin", "v=0\r\no=- 1 1 IN IP6 ::1\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n"},
        {"TTL 256", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/256\r\nm=audio 5004 RTP/AVP 96\r\n"},
        {"port 70000", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 70000 RTP/AVP 96\r\n"},
        {"format 128", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 128\r\n"},
        {"a line without =", "v=0\r\nbogus\r\n"},
    };
    sdp_case_t c[8];
    size_t n = sdp_cases(c);
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < n; i++) {
        char text[512];
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0);
        if (len > 0) {
            sdp_parse_entry(b, c[i].name, text, (size_t)len);
        }
    }
    for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
        sdp_parse_entry(b, other[i].name, other[i].text, strlen(other[i].text));
    }
    jb_close(b, ']');
}

/* ---------------- Venue details (ADR-0012, added 2026-09-29) ---------------- */

#define ALPHA "\xCE\xB1" /* α: 2 bytes */
#define A4    ALPHA ALPHA ALPHA ALPHA
#define W8    "WWWWWWWW"
#define N16   "NNNNNNNNNNNNNNNN"
#define U8    "uuuuuuuu"
#define URL_MAX_LEN "https://" U8 U8 U8 U8 U8 U8 U8 U8 U8 U8 U8 U8 U8 U8 U8 /* 8 + 120 = 128 bytes */

static const char *field_name(np_venue_field_t f)
{
    return f == NP_VENUE_WIFI ? "wifi" : f == NP_VENUE_NAME ? "name" : "url";
}

static void venue_checks(jb_t *b)
{
    static const struct {
        np_venue_field_t field;
        const char *name, *s;
        size_t len;  /* 0 = strlen */
        bool binary; /* not UTF-8: hex only, "text" null */
    } c[] = {
        {NP_VENUE_WIFI, "the default", NP_VENUE_WIFI_DEFAULT, 0, false},
        {NP_VENUE_WIFI, "32 bytes", W8 W8 W8 W8, 0, false},
        {NP_VENUE_WIFI, "33 bytes", W8 W8 W8 W8 "W", 0, false},
        {NP_VENUE_WIFI, "16 Greek letters = 32 bytes", A4 A4 A4 A4, 0, false},
        {NP_VENUE_WIFI, "17 Greek letters = 34 bytes", A4 A4 A4 A4 ALPHA, 0, false},
        {NP_VENUE_WIFI, "Greek and a 4-byte character", "\xCE\xA3\xCE\xB9\xCE\xBD\xCE\xB5\xCE\xBC\xCE\xAC \xF0\x9F\x8E\xAC",
         0, false},
        {NP_VENUE_WIFI, "spaces are kept", " Cinema ", 0, false},
        {NP_VENUE_WIFI, "empty", "", 0, false},
        {NP_VENUE_WIFI, "a tab", "Cinema\tWi-Fi", 0, false},
        {NP_VENUE_WIFI, "DEL", "Cinema\x7f", 0, false},
        {NP_VENUE_WIFI, "a NUL inside", "a\0b", 3, false},
        {NP_VENUE_WIFI, "C1 control U+0085", "Cinema \xC2\x85", 0, false},
        {NP_VENUE_WIFI, "cut inside a character", "Cinema \xCE", 0, true},
        {NP_VENUE_WIFI, "overlong /", "\xC0\xAF", 0, true},
        {NP_VENUE_WIFI, "a surrogate", "\xED\xA0\x80", 0, true},
        {NP_VENUE_WIFI, "above U+10FFFF", "\xF4\x90\x80\x80", 0, true},
        {NP_VENUE_WIFI, "a lone continuation byte", "\x80", 0, true},
        {NP_VENUE_NAME, "the default", NP_VENUE_NAME_DEFAULT, 0, false},
        {NP_VENUE_NAME, "Greek", "\xCE\xA6\xCE\xB5\xCF\x83\xCF\x84\xCE\xB9\xCE\xB2\xCE\xAC\xCE\xBB EcoFrames", 0, false},
        {NP_VENUE_NAME, "64 bytes", N16 N16 N16 N16, 0, false},
        {NP_VENUE_NAME, "65 bytes", N16 N16 N16 N16 "N", 0, false},
        {NP_VENUE_NAME, "a URL is a valid name", "HTTP://not a page", 0, false},
        {NP_VENUE_NAME, "CR LF", "Eco\r\nFrames", 0, false},
        {NP_VENUE_URL, "the default", NP_VENUE_URL_DEFAULT, 0, false},
        {NP_VENUE_URL, "https, path, query, fragment", "https://ecoframes.gr/el/program?day=3#films", 0, false},
        {NP_VENUE_URL, "an address and a port", "http://192.168.1.10:8080/", 0, false},
        {NP_VENUE_URL, "an IPv6 address", "http://[fe80::1]/", 0, false},
        {NP_VENUE_URL, "a Greek domain in its xn-- form", "https://xn--hxajbheg2az3al.xn--qxam/", 0, false},
        {NP_VENUE_URL, "percent-encoded", "https://ecoframes.gr/%CE%B1", 0, false},
        {NP_VENUE_URL, "every other RFC 3986 character", "http://user@host/~x;a=1,b=2!$&'()*+_-.", 0, false},
        {NP_VENUE_URL, "128 bytes", URL_MAX_LEN, 0, false},
        {NP_VENUE_URL, "129 bytes", URL_MAX_LEN "u", 0, false},
        {NP_VENUE_URL, "empty", "", 0, false},
        {NP_VENUE_URL, "no scheme", "ecoframes.gr", 0, false},
        {NP_VENUE_URL, "uppercase scheme", "HTTP://ecoframes.gr", 0, false},
        {NP_VENUE_URL, "ftp", "ftp://ecoframes.gr", 0, false},
        {NP_VENUE_URL, "javascript", "javascript:alert(1)", 0, false},
        {NP_VENUE_URL, "file", "file:///etc/passwd", 0, false},
        {NP_VENUE_URL, "intent", "intent://x#Intent;end", 0, false},
        {NP_VENUE_URL, "no host", "http://", 0, false},
        {NP_VENUE_URL, "no host, a path", "http:///path", 0, false},
        {NP_VENUE_URL, "no host, a query", "https://?q", 0, false},
        {NP_VENUE_URL, "one slash", "http:/ecoframes.gr", 0, false},
        {NP_VENUE_URL, "a space", "http://eco frames.gr", 0, false},
        {NP_VENUE_URL, "a Greek letter", "http://ecoframes.gr/" ALPHA, 0, false},
        {NP_VENUE_URL, "angle brackets", "http://ecoframes.gr/<script>", 0, false},
        {NP_VENUE_URL, "a quote", "http://ecoframes.gr/\"", 0, false},
        {NP_VENUE_URL, "a backslash", "http://ecoframes.gr\\@evil", 0, false},
        {NP_VENUE_URL, "braces, bar, caret, backquote", "http://x/{|^`}", 0, false},
    };
    jb_open(b, "checks", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        size_t len = c[i].len != 0 ? c[i].len : strlen(c[i].s);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_str(b, "field", field_name(c[i].field));
        jb_hex(b, "hex", (const uint8_t *)c[i].s, len);
        if (c[i].binary) {
            jb_str(b, "text", NULL);
        } else {
            jb_strn(b, "text", c[i].s, len);
        }
        jb_bool(b, "ok", np_venue_ok(c[i].field, c[i].s, len));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* The largest SDP net_mcast can write: Broadcast Name 32 bytes, Program_Info 63, a 10-digit version. */
static np_sdp_params_t largest_params(void)
{
    np_sdp_params_t p = {
        .session_id = 1004,
        .session_version = 4294967295u,
        .origin_ip = NP_IPV4(255, 255, 255, 255),
        .name = W8 W8 W8 W8,
        .info = N16 N16 N16 "NNNNNNNNNNNNNNN",
        .group = NP_IPV4(239, 255, 255, 254),
        .ttl = 255,
        .language = "ell",
        .port = 65534,
        .payload_type = 127,
        .ptime_ms = 65535,
        .venue_wifi = W8 W8 W8 W8,
        .venue_name = N16 N16 N16 N16,
        .venue_url = URL_MAX_LEN,
    };
    return p;
}

static size_t venue_sdp_cases(sdp_case_t *c)
{
    static const char *names[NP_DEFAULT_STREAM_COUNT] = {
        "default profile INT, default venue", "default profile EL, default venue", "default profile AD, default venue",
        "default profile KIDS, default venue"};
    size_t n = 0;
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        c[n] = (sdp_case_t){names[i], default_params(i)};
        c[n].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
        c[n].p.venue_name = NP_VENUE_NAME_DEFAULT;
        c[n++].p.venue_url = NP_VENUE_URL_DEFAULT;
    }
    c[n] = (sdp_case_t){"study p.35 EL, a Greek venue", study_params()};
    c[n].p.venue_wifi = "\xCE\x91\xCE\xAF\xCE\xB3\xCE\xBB\xCE\xB7 Cinema";                     /* Αίγλη Cinema */
    c[n].p.venue_name = "\xCE\x98\xCE\xB5\xCF\x81\xCE\xB9\xCE\xBD\xCF\x8C\xCF\x82 \xC2\xAB\xCE\x91\xCE\xAF\xCE\xB3"
                        "\xCE\xBB\xCE\xB7\xC2\xBB";                                            /* Θερινός «Αίγλη» */
    c[n++].p.venue_url = "https://ecoframes.gr/el/";
    c[n] = (sdp_case_t){"study p.35 EL, only the Wi-Fi name", study_params()};
    c[n++].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
    c[n++] = (sdp_case_t){"largest SDP net_mcast can write", largest_params()};
    return n;
}

static void venue_sdp(jb_t *b)
{
    sdp_case_t c[8];
    size_t n = venue_sdp_cases(c);
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < n; i++) {
        char text[768];
        np_sdp_desc_t d;
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &c[i].p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* SAP packets: the default profile's EL stream and the largest SDP (within NP_SAP_MAX_LEN). */
    jb_open(b, "sap", '[', false);
    for (size_t i = 0; i < n; i++) {
        if (i != 1 && i != n - 1) {
            continue;
        }
        char text[768];
        uint8_t pkt[NP_SAP_MAX_LEN];
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(text, (size_t)len), .origin_ip = c[i].p.origin_ip};
        int plen = len > 0 ? np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt) : NP_ERR_INVALID;
        jb_check(b, plen > 0);
        if (plen <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_str(b, "sdp", c[i].name);
        jb_ip(b, "origin", h.origin_ip);
        jb_uint(b, "msg_id_hash", h.msg_id_hash);
        jb_bool(b, "delete", false);
        jb_uint(b, "len", (uint64_t)plen);
        jb_hex(b, "hex", pkt, (size_t)plen);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* Venue values a sender must refuse (np_sdp_build returns NP_ERR_INVALID). */
    const char *bad[][3] = {
        {"Wi-Fi name of 33 bytes", W8 W8 W8 W8 "W", NULL},
        {"CR LF in the Wi-Fi name", "Cinema\r\nWi-Fi", NULL},
        {"venue name of 65 bytes", NULL, N16 N16 N16 N16 "N"},
        {"a control character in the venue name", NULL, "Eco\x01" "Frames"},
        {"page without a scheme", NULL, NULL},
        {"javascript page", NULL, NULL},
        {"uppercase scheme", NULL, NULL},
        {"a space in the page", NULL, NULL},
    };
    static const char *bad_url[] = {"ecoframes.gr", "javascript:alert(1)", "HTTPS://ecoframes.gr", "https://eco frames.gr"};
    jb_open(b, "sdp_build_errors", '[', false);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_sdp_params_t p = study_params();
        p.venue_wifi = i == 0 || i == 1 ? bad[i][1] : NP_VENUE_WIFI_DEFAULT;
        p.venue_name = i == 2 || i == 3 ? bad[i][2] : NP_VENUE_NAME_DEFAULT;
        p.venue_url = i >= 4 ? bad_url[i - 4] : NP_VENUE_URL_DEFAULT;
        char text[768];
        int r = np_sdp_build(&p, text, sizeof text);
        jb_check(b, r < 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", bad[i][0]);
        sdp_params_json(b, &p);
        jb_str(b, "error", err_name(r));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void venue_parse(jb_t *b)
{
#define HEAD "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\ns=x\r\nc=IN IP4 239.255.10.1/1\r\n"
#define MLINE "m=audio 5004 RTP/AVP 96\r\n"
    static const struct {
        const char *name, *text;
    } c[] = {
        {"all three at session level", HEAD "a=x-venue-wifi:Cinema Wi-Fi\r\na=x-venue-name:EcoFrames\r\n"
                                            "a=x-venue-url:http://ecoframes.gr\r\n" MLINE},
        {"none: all absent", HEAD MLINE},
        {"media level only: ignored", HEAD MLINE "a=x-venue-wifi:Cinema Wi-Fi\r\na=x-venue-name:EcoFrames\r\n"
                                                 "a=x-venue-url:http://ecoframes.gr\r\n"},
        {"a later valid line replaces an earlier one, an invalid one does not",
         HEAD "a=x-venue-wifi:First\r\na=x-venue-wifi:Second\r\na=x-venue-wifi:\r\n"
              "a=x-venue-url:https://one.example\r\na=x-venue-url:https://two.example\r\n"
              "a=x-venue-url:javascript:alert(1)\r\n" MLINE},
        {"empty values", HEAD "a=x-venue-wifi:\r\na=x-venue-name:\r\na=x-venue-url:\r\n" MLINE},
        {"too long: ignored, not cut", HEAD "a=x-venue-wifi:" W8 W8 W8 W8 "W\r\na=x-venue-name:" N16 N16 N16 N16
                                            "N\r\na=x-venue-url:" URL_MAX_LEN "u\r\n" MLINE},
        {"at the limits", HEAD "a=x-venue-wifi:" W8 W8 W8 W8 "\r\na=x-venue-name:" N16 N16 N16 N16
                               "\r\na=x-venue-url:" URL_MAX_LEN "\r\n" MLINE},
        {"uppercase scheme, file scheme, a space", HEAD "a=x-venue-url:HTTP://ecoframes.gr\r\n"
                                                        "a=x-venue-url:file:///sdcard/x\r\n"
                                                        "a=x-venue-url:http://eco frames.gr\r\n" MLINE},
        {"attribute names in another case, no colon", HEAD "a=X-Venue-Wifi:Cinema\r\na=x-venue-name EcoFrames\r\n"
                                                           "a=x-venue-names:EcoFrames\r\n" MLINE},
        {"LF line ends, a value ending in a space, a colon in the value",
         "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=x-venue-wifi:Cinema \n"
         "a=x-venue-name:Venue: Summer Cinema\na=x-venue-url:http://ecoframes.gr:80/\nm=audio 5004 RTP/AVP 96\n"},
        {"a malformed SDP with venue lines", "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\na=x-venue-wifi:Cinema Wi-Fi\r\n"},
    };
#undef HEAD
#undef MLINE
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_desc_t d;
        size_t len = strlen(c[i].text);
        int r = np_sdp_parse(c[i].text, len, &d);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", c[i].text, len);
        jb_bool(b, "ok", r == 0);
        if (r == 0) {
            jb_open(b, "venue", '{', true);
            jb_str(b, "venue_wifi", d.venue_wifi);
            jb_str(b, "venue_name", d.venue_name);
            jb_str(b, "venue_url", d.venue_url);
            jb_close(b, '}');
        } else {
            jb_str(b, "error", err_name(r));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void venue_vectors(jb_t *b)
{
    jb_open(b, "venue", '{', false);
    jb_open(b, "defaults", '{', true);
    jb_str(b, "wifi", NP_VENUE_WIFI_DEFAULT);
    jb_str(b, "name", NP_VENUE_NAME_DEFAULT);
    jb_str(b, "url", NP_VENUE_URL_DEFAULT);
    jb_close(b, '}');
    jb_open(b, "limits", '{', true);
    jb_uint(b, "wifi_max", NP_VENUE_WIFI_MAX);
    jb_uint(b, "name_max", NP_VENUE_NAME_MAX);
    jb_uint(b, "url_max", NP_VENUE_URL_MAX);
    jb_uint(b, "sap_max", NP_SAP_MAX_LEN);
    jb_close(b, '}');
    venue_checks(b);
    venue_sdp(b);
    venue_parse(b);
    jb_close(b, '}');
}

/* ---------------- Direct copies to each phone (added 2026-09-29, ADR-0014) ---------------- */

static void jb_u64hex(jb_t *b, const char *key, uint64_t v)
{
    uint8_t be[8];
    for (int i = 0; i < 8; i++) {
        be[i] = (uint8_t)(v >> (56 - 8 * i));
    }
    jb_hex(b, key, be, sizeof be);
}

static void jb_name(jb_t *b, const char *key, const char *name)
{
    jb_check(b, name != NULL);
    jb_str(b, key, name != NULL ? name : "");
}

/* Every field of a message; the cookie as 16 hex digits (64 bits do not fit a JSON number exactly). */
static void direct_msg_json(jb_t *b, const char *key, const np_direct_msg_t *m)
{
    jb_open(b, key, '{', true);
    jb_uint(b, "version", m->version);
    jb_name(b, "type", np_direct_type_name(m->type));
    jb_name(b, "code", np_direct_code_name(m->code));
    jb_uint(b, "tag", m->tag);
    jb_ip(b, "group", m->group);
    jb_uint(b, "port", m->port);
    jb_uint(b, "frames", m->frames);
    jb_u64hex(b, "cookie", m->cookie);
    jb_uint(b, "ssrc", m->ssrc);
    jb_uint(b, "renew_ms", m->renew_ms);
    jb_uint(b, "expiry_ms", m->expiry_ms);
    jb_uint(b, "retry_ms", m->retry_ms);
    if (m->flags != 0) { /* only in the title key (added 2026-10-02) */
        jb_uint(b, "flags", m->flags);
    }
    if (m->cc != 0) { /* only in the captions key (added 2026-10-07) */
        jb_uint(b, "cc", m->cc);
    }
    jb_close(b, '}');
}

static void direct_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "version", NP_DIRECT_VERSION);
    jb_hex(b, "magic", (const uint8_t *)"ACD", 3);
    jb_uint(b, "port_default", NP_DIRECT_PORT_DEFAULT);
    jb_uint(b, "phone_len", NP_DIRECT_PHONE_LEN);
    jb_uint(b, "hub_len", NP_DIRECT_HUB_LEN);
    jb_uint(b, "renew_ms", NP_DIRECT_RENEW_MS);
    jb_uint(b, "expiry_ms", NP_DIRECT_EXPIRY_MS);
    jb_uint(b, "retry_full_ms", NP_DIRECT_RETRY_FULL_MS);
    jb_uint(b, "epoch_ms", NP_DIRECT_EPOCH_MS);
    jb_uint(b, "max_frames", NP_DIRECT_MAX_FRAMES);
    jb_uint(b, "rate_all", NP_DIRECT_RATE_ALL);
    jb_uint(b, "burst_all", NP_DIRECT_BURST_ALL);
    jb_uint(b, "rate_source", NP_DIRECT_RATE_SOURCE);
    jb_uint(b, "burst_source", NP_DIRECT_BURST_SOURCE);
    jb_uint(b, "buckets", NP_DIRECT_BUCKETS);
    jb_open(b, "types", '{', true);
    static const uint8_t types[] = {NP_DIRECT_REQUEST,  NP_DIRECT_RENEW,    NP_DIRECT_STOP,   NP_DIRECT_COOKIE,
                                    NP_DIRECT_ACCEPTED, NP_DIRECT_REFUSED, NP_DIRECT_STOPPED};
    for (size_t i = 0; i < sizeof types; i++) {
        jb_uint(b, np_direct_type_name(types[i]), types[i]);
    }
    jb_close(b, '}');
    jb_open(b, "codes", '{', true);
    for (uint8_t c = 0; np_direct_code_name(c) != NULL; c++) {
        jb_uint(b, np_direct_code_name(c), c);
    }
    jb_close(b, '}');
    jb_close(b, '}');
}

#define D_EL   NP_IPV4(239, 255, 10, 2)
#define D_INT  NP_IPV4(239, 255, 10, 1)
#define D_COOK 0x8b2c5d0e4a1f3726ull

static void direct_messages(jb_t *b)
{
    static const struct {
        const char *name;
        np_direct_msg_t m;
    } c[] = {
        {"request, first (no cookie)", {.type = NP_DIRECT_REQUEST, .tag = 1, .group = D_EL, .port = 5006, .frames = 1}},
        {"request with the cookie, 60 ms packets taken",
         {.type = NP_DIRECT_REQUEST, .tag = 2, .group = D_EL, .port = 5006, .frames = 3, .cookie = D_COOK}},
        {"renew", {.type = NP_DIRECT_RENEW, .tag = 3, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK}},
        {"stop", {.type = NP_DIRECT_STOP, .tag = 4, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK}},
        {"cookie", {.type = NP_DIRECT_COOKIE, .tag = 1, .group = D_EL, .port = 5006, .cookie = D_COOK}},
        {"accepted, 20 ms: the multicast packets",
         {.type = NP_DIRECT_ACCEPTED, .tag = 2, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK,
          .ssrc = 0x0A1B2C3D, .renew_ms = NP_DIRECT_RENEW_MS, .expiry_ms = NP_DIRECT_EXPIRY_MS}},
        {"accepted, 60 ms packets",
         {.type = NP_DIRECT_ACCEPTED, .tag = 2, .group = D_EL, .port = 5006, .frames = 3, .cookie = D_COOK,
          .ssrc = 0x5E6F7A8B, .renew_ms = NP_DIRECT_RENEW_MS, .expiry_ms = NP_DIRECT_EXPIRY_MS}},
        {"refused full",
         {.type = NP_DIRECT_REFUSED, .code = NP_DIRECT_FULL, .tag = 2, .group = D_EL, .port = 5006,
          .retry_ms = NP_DIRECT_RETRY_FULL_MS}},
        {"refused not_local", {.type = NP_DIRECT_REFUSED, .code = NP_DIRECT_NOT_LOCAL, .tag = 1, .group = D_EL, .port = 5006}},
        {"refused unknown_stream",
         {.type = NP_DIRECT_REFUSED, .code = NP_DIRECT_UNKNOWN_STREAM, .tag = 1, .group = NP_IPV4(239, 255, 10, 9),
          .port = 5020}},
        {"refused off", {.type = NP_DIRECT_REFUSED, .code = NP_DIRECT_OFF, .tag = 1, .group = D_EL, .port = 5006}},
        {"refused version", {.type = NP_DIRECT_REFUSED, .code = NP_DIRECT_BAD_VERSION, .tag = 1, .group = D_EL, .port = 5006}},
        {"stopped on_request",
         {.type = NP_DIRECT_STOPPED, .code = NP_DIRECT_ON_REQUEST, .tag = 4, .group = D_EL, .port = 5006, .cookie = D_COOK}},
        {"stopped expired (sent by the hub itself: tag 0)",
         {.type = NP_DIRECT_STOPPED, .code = NP_DIRECT_EXPIRED, .group = D_EL, .port = 5006, .cookie = D_COOK}},
        {"stopped replaced",
         {.type = NP_DIRECT_STOPPED, .code = NP_DIRECT_REPLACED, .group = D_INT, .port = 5004, .cookie = D_COOK}},
        {"stopped off", {.type = NP_DIRECT_STOPPED, .code = NP_DIRECT_OFF, .group = D_EL, .port = 5006, .cookie = D_COOK}},
        {"stopped unknown_stream (the stream is gone)",
         {.type = NP_DIRECT_STOPPED, .code = NP_DIRECT_UNKNOWN_STREAM, .group = D_EL, .port = 5006, .cookie = D_COOK}},
    };
    jb_open(b, "messages", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint8_t buf[NP_DIRECT_PHONE_LEN];
        np_direct_msg_t m = c[i].m;
        m.version = NP_DIRECT_VERSION;
        int n = np_direct_build(&m, buf, sizeof buf);
        jb_check(b, n > 0);
        if (n <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        direct_msg_json(b, "msg", &m);
        jb_uint(b, "len", (uint64_t)n);
        jb_hex(b, "hex", buf, (size_t)n);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void direct_parse_entry(jb_t *b, const char *name, const uint8_t *p, size_t n)
{
    np_direct_msg_t m;
    int r = np_direct_parse(p, n, &m);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", name);
    jb_hex(b, "hex", p, n);
    jb_bool(b, "ok", r == 0);
    if (r == 0) {
        direct_msg_json(b, "msg", &m);
    } else {
        jb_str(b, "error", err_name(r));
    }
    jb_close(b, '}');
}

static void direct_parse(jb_t *b)
{
    uint8_t req[64], hub[48];
    np_direct_msg_t rq = {.type = NP_DIRECT_RENEW, .tag = 3, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK};
    np_direct_msg_t ac = {.type = NP_DIRECT_ACCEPTED, .tag = 3, .group = D_EL, .port = 5006, .frames = 1,
                          .cookie = D_COOK, .ssrc = 0x0A1B2C3D, .renew_ms = 2000, .expiry_ms = 8000};
    jb_check(b, np_direct_build(&rq, req, sizeof req) == NP_DIRECT_PHONE_LEN);
    jb_check(b, np_direct_build(&ac, hub, sizeof hub) == NP_DIRECT_HUB_LEN);
    for (size_t i = NP_DIRECT_PHONE_LEN; i < sizeof req; i++) {
        req[i] = (uint8_t)(0xA0 + i); /* a later version's extra fields */
    }
    for (size_t i = NP_DIRECT_HUB_LEN; i < sizeof hub; i++) {
        hub[i] = (uint8_t)(0xB0 + i);
    }
    jb_open(b, "parse", '[', false);
    direct_parse_entry(b, "renew, 48 bytes", req, NP_DIRECT_PHONE_LEN);
    direct_parse_entry(b, "renew with 16 more bytes (a later version's fields): read", req, sizeof req);
    direct_parse_entry(b, "accepted, 36 bytes", hub, NP_DIRECT_HUB_LEN);
    direct_parse_entry(b, "accepted with 12 more bytes: read", hub, sizeof hub);
    direct_parse_entry(b, "renew of 47 bytes (padding cut): malformed", req, NP_DIRECT_PHONE_LEN - 1);
    direct_parse_entry(b, "accepted of 35 bytes: malformed", hub, NP_DIRECT_HUB_LEN - 1);
    direct_parse_entry(b, "4 bytes: malformed", req, 4);
    uint8_t t[64];
    memcpy(t, req, NP_DIRECT_PHONE_LEN);
    t[3] = 2;
    direct_parse_entry(b, "version 2: read with the version-1 layout (a hub answers refused version)", t,
                       NP_DIRECT_PHONE_LEN);
    t[3] = 1;
    t[2] = 'E';
    direct_parse_entry(b, "another magic: malformed", t, NP_DIRECT_PHONE_LEN);
    t[2] = 'D';
    t[4] = 4;
    direct_parse_entry(b, "type 4: malformed", t, NP_DIRECT_PHONE_LEN);
    t[4] = 0;
    direct_parse_entry(b, "type 0: malformed", t, NP_DIRECT_PHONE_LEN);
    t[4] = 20;
    direct_parse_entry(b, "type 20: malformed", t, NP_DIRECT_PHONE_LEN);
    uint8_t rtp[NP_DIRECT_PHONE_LEN] = {0};
    np_rtp_header_t h = {.payload_type = 96, .seq = 1, .timestamp = 960, .ssrc = 0x0A1B2C3D};
    np_rtp_pack(&h, rtp, sizeof rtp);
    direct_parse_entry(b, "an RTP packet (first byte 0x80): malformed", rtp, sizeof rtp);
    jb_close(b, ']');
}

static const uint8_t vkey[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static void direct_siphash(jb_t *b)
{
    uint8_t m[64];
    for (int i = 0; i < 64; i++) {
        m[i] = (uint8_t)i;
    }
    jb_open(b, "siphash", '[', false);
    static const size_t lens[] = {0, 1, 7, 8, 9, 10, 15, 16, 63};
    for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_hex(b, "key", vkey, sizeof vkey);
        jb_hex(b, "msg", m, lens[i]);
        jb_u64hex(b, "value", np_siphash24(vkey, m, lens[i]));
        jb_close(b, '}');
    }
    jb_close(b, ']');

    static const struct {
        uint32_t ip;
        uint16_t port;
        uint32_t epoch;
    } c[] = {
        {NP_IPV4(192, 168, 50, 21), 5006, 0},
        {NP_IPV4(192, 168, 50, 21), 5006, 1},
        {NP_IPV4(192, 168, 50, 21), 5004, 0},
        {NP_IPV4(192, 168, 50, 22), 5006, 0},
        {NP_IPV4(10, 0, 3, 7), 40000, 0xFFFFFFFFu},
    };
    jb_open(b, "cookies", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint8_t in[10] = {(uint8_t)(c[i].ip >> 24), (uint8_t)(c[i].ip >> 16), (uint8_t)(c[i].ip >> 8), (uint8_t)c[i].ip,
                          (uint8_t)(c[i].port >> 8), (uint8_t)c[i].port, (uint8_t)(c[i].epoch >> 24),
                          (uint8_t)(c[i].epoch >> 16), (uint8_t)(c[i].epoch >> 8), (uint8_t)c[i].epoch};
        jb_open(b, NULL, '{', true);
        jb_hex(b, "key", vkey, sizeof vkey);
        jb_ip(b, "ip", c[i].ip);
        jb_uint(b, "port", c[i].port);
        jb_uint(b, "epoch", c[i].epoch);
        jb_hex(b, "input", in, sizeof in);
        jb_u64hex(b, "cookie", np_direct_cookie(vkey, c[i].ip, c[i].port, c[i].epoch));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void direct_source_checks(jb_t *b)
{
    const uint32_t hub = NP_IPV4(192, 168, 50, 10), m24 = NP_IPV4(255, 255, 255, 0);
    static const struct {
        const char *name;
        uint32_t src;
        uint16_t port;
        uint32_t hub, mask;
    } c[] = {
        {"a phone on the hub's /24", NP_IPV4(192, 168, 50, 21), 5006, 0, 0},
        {"the router", NP_IPV4(192, 168, 50, 1), 40000, 0, 0},
        {"another subnet", NP_IPV4(192, 168, 51, 21), 5006, 0, 0},
        {"the subnet's own address", NP_IPV4(192, 168, 50, 0), 5006, 0, 0},
        {"the subnet's broadcast address", NP_IPV4(192, 168, 50, 255), 5006, 0, 0},
        {"the hub itself", NP_IPV4(192, 168, 50, 10), 5006, 0, 0},
        {"source port 0", NP_IPV4(192, 168, 50, 21), 0, 0, 0},
        {"0.0.0.0", 0, 5006, 0, 0},
        {"a multicast source", NP_IPV4(239, 255, 10, 2), 5006, 0, 0},
        {"255.255.255.255", 0xFFFFFFFFu, 5006, 0, 0},
        {"loopback on a 127/8 hub", NP_IPV4(127, 0, 0, 1), 5006, NP_IPV4(127, 0, 0, 2), NP_IPV4(255, 0, 0, 0)},
        {"no hub address yet (netmask 0)", NP_IPV4(192, 168, 50, 21), 5006, NP_IPV4(192, 168, 50, 10), 1},
        {"a /16 network", NP_IPV4(10, 0, 3, 7), 5004, NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 0, 0)},
        {"a /31 link: both addresses are hosts", NP_IPV4(10, 0, 0, 0), 5004, NP_IPV4(10, 0, 0, 1), 0xFFFFFFFEu},
    };
    jb_open(b, "source_checks", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint32_t h = c[i].hub ? c[i].hub : hub;
        uint32_t mk = c[i].mask == 1 ? 0 : c[i].mask ? c[i].mask : m24;
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_ip(b, "src", c[i].src);
        jb_uint(b, "port", c[i].port);
        jb_ip(b, "hub", h);
        jb_ip(b, "netmask", mk);
        jb_bool(b, "ok", np_direct_source_ok(c[i].src, c[i].port, h, mk));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void direct_opus(jb_t *b)
{
    static uint8_t f1[161], f2[161], f3[161], f4[40], big[301], other[5], stereo[5], two[5], silk[4];
    for (int i = 1; i < 161; i++) {
        f1[i] = (uint8_t)i, f2[i] = (uint8_t)(i + 1), f3[i] = (uint8_t)(i + 2);
    }
    f1[0] = f2[0] = f3[0] = f4[0] = big[0] = 0xF8; /* CELT fullband 20 ms, mono, code 0 (64 kbit/s CBR: 161 bytes) */
    for (int i = 1; i < 40; i++) {
        f4[i] = (uint8_t)(0x40 + i);
    }
    for (int i = 1; i < 301; i++) {
        big[i] = (uint8_t)(i * 3);
    }
    other[0] = 0xF0; /* CELT fullband 10 ms */
    stereo[0] = 0xFC;
    two[0] = 0xF9; /* already two frames */
    silk[0] = 3u << 3; /* SILK narrowband 60 ms */
    static const struct {
        const char *name;
        const uint8_t *f[3];
        uint16_t l[3];
        size_t n;
    } c[] = {
        {"one frame: unchanged", {f1}, {161}, 1},
        {"two equal frames: code 1 (40 ms)", {f1, f2}, {161, 161}, 2},
        {"three equal frames: code 3 CBR (60 ms)", {f1, f2, f3}, {161, 161, 161}, 3},
        {"two frames of different size: code 3 VBR", {f1, f4}, {161, 40}, 2},
        {"three frames, one of 300 bytes: code 3 VBR, two-byte length", {big, f1, f4}, {301, 161, 40}, 3},
        {"another frame duration: invalid (send one by one)", {f1, other}, {161, 5}, 2},
        {"another stereo bit: invalid", {f1, stereo}, {161, 5}, 2},
        {"a packet that is not one frame: invalid", {two, two}, {5, 5}, 2},
        {"3 x 60 ms = 180 ms: invalid", {silk, silk, silk}, {4, 4, 4}, 3},
        {"2 x 60 ms = 120 ms: code 1", {silk, silk}, {4, 4}, 2},
    };
    jb_open(b, "opus_combine", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint8_t out[1024];
        int r = np_opus_combine(c[i].f, c[i].l, c[i].n, out, sizeof out);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "frames", '[', true);
        for (size_t k = 0; k < c[i].n; k++) {
            jb_hex(b, NULL, c[i].f[k], c[i].l[k]);
        }
        jb_close(b, ']');
        jb_bool(b, "ok", r > 0);
        if (r > 0) {
            jb_hex(b, "hex", out, (size_t)r);
        } else {
            jb_str(b, "error", err_name(r));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void direct_sdp(jb_t *b)
{
    jb_open(b, "sdp", '[', false);
    for (int i = 0; i < 2; i++) {
        np_sdp_params_t p = default_params(1);
        p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
        p.venue_name = NP_VENUE_NAME_DEFAULT;
        p.venue_url = NP_VENUE_URL_DEFAULT;
        p.direct_port = i == 0 ? (uint16_t)NP_DIRECT_PORT_DEFAULT : 0;
        p.session_version = i == 0 ? 2 : 3; /* turned on, then off again on air: version + 1 each time */
        char text[768];
        np_sdp_desc_t d;
        int len = np_sdp_build(&p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", i == 0 ? "default profile EL, default venue, direct copies on (port 5000)"
                                 : "the same with direct copies off again: no a=x-direct");
        sdp_params_json(b, &p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE | DESC_DIRECT);
        jb_close(b, '}');
    }
    jb_close(b, ']');

#define HEAD  "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n"
#define MLINE "m=audio 5004 RTP/AVP 96\r\n"
    static const struct {
        const char *name, *text;
    } c[] = {
        {"session level", HEAD "a=x-direct:5000\r\n" MLINE},
        {"absent: 0", HEAD MLINE},
        {"media level: ignored", HEAD MLINE "a=x-direct:5000\r\n"},
        {"later tokens are reserved", HEAD "a=x-direct:5000 v2 more\r\n" MLINE},
        {"a space after the colon", HEAD "a=x-direct: 5002\r\n" MLINE},
        {"port 0: ignored", HEAD "a=x-direct:0\r\n" MLINE},
        {"port 65536: ignored", HEAD "a=x-direct:65536\r\n" MLINE},
        {"not a number: ignored", HEAD "a=x-direct:50a0\r\n" MLINE},
        {"empty: ignored", HEAD "a=x-direct:\r\n" MLINE},
        {"another case: ignored", HEAD "a=X-Direct:5000\r\n" MLINE},
        {"a later valid line replaces an earlier one", HEAD "a=x-direct:5000\r\na=x-direct:6000\r\n" MLINE},
        {"an invalid later line does not", HEAD "a=x-direct:5000\r\na=x-direct:bad\r\n" MLINE},
        {"LF line ends", "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=x-direct:5000\nm=audio 5004 RTP/AVP 96\n"},
    };
#undef HEAD
#undef MLINE
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_desc_t d;
        size_t len = strlen(c[i].text);
        int r = np_sdp_parse(c[i].text, len, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", c[i].text, len);
        jb_uint(b, "direct_port", d.direct_port);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* ---- the scripted hub ---- */

#define S_HUB  NP_IPV4(192, 168, 50, 10)
#define S_MASK NP_IPV4(255, 255, 255, 0)
#define S_A    NP_IPV4(192, 168, 50, 21)
#define S_B    NP_IPV4(192, 168, 50, 22)
#define S_C    NP_IPV4(192, 168, 50, 23)
#define S_D    NP_IPV4(192, 168, 50, 24)
#define S_E    NP_IPV4(192, 168, 50, 25)
#define S_X    NP_IPV4(192, 168, 60, 5)

typedef struct {
    jb_t *b;
    np_direct_msg_t last; /* the last answer, for the script to echo cookies */
    size_t n;
} out_log_t;

static void session_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len)
{
    out_log_t *o = ctx;
    np_direct_msg_t m;
    jb_check(o->b, np_direct_parse(msg, len, &m) == 0);
    o->last = m;
    o->n++;
    jb_open(o->b, NULL, '{', true);
    jb_ip(o->b, "to", ip);
    jb_uint(o->b, "port", port);
    jb_name(o->b, "type", np_direct_type_name(m.type));
    jb_name(o->b, "code", np_direct_code_name(m.code));
    jb_hex(o->b, "hex", msg, len);
    jb_close(o->b, '}');
}

static void session_streams_json(jb_t *b, const np_direct_stream_t *st, uint8_t n)
{
    jb_open(b, "streams", '[', false);
    for (uint8_t i = 0; i < n; i++) {
        jb_open(b, NULL, '{', true);
        jb_ip(b, "group", st[i].group);
        jb_uint(b, "port", st[i].port);
        jb_open(b, "ssrc", '[', true);
        for (int k = 0; k < NP_DIRECT_MAX_FRAMES; k++) {
            jb_uint(b, NULL, st[i].ssrc[k]);
        }
        jb_close(b, ']');
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* One scripted step: a message (from ip:port, received `times` times) or an action; logs the answers. */
typedef enum { ST_MSG, ST_RAW, ST_TICK, ST_OFF, ST_ON, ST_STREAMS } step_kind_t;

static void session_step(jb_t *b, np_direct_hub_t *h, step_kind_t kind, const char *what, uint32_t t,
                         uint32_t ip, uint16_t port, const np_direct_msg_t *m, const uint8_t *raw, size_t raw_len,
                         unsigned times, const np_direct_stream_t *st, uint8_t n_st)
{
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    size_t len = 0;
    jb_open(b, NULL, '{', true);
    jb_str(b, "what", what);
    jb_uint(b, "t_ms", t);
    switch (kind) {
        case ST_MSG:
        case ST_RAW:
            if (kind == ST_MSG) {
                int r = np_direct_build(m, buf, sizeof buf);
                jb_check(b, r > 0);
                len = r > 0 ? (size_t)r : 0;
                raw = buf;
            } else {
                len = raw_len;
            }
            jb_str(b, "do", "rx");
            jb_ip(b, "from", ip);
            jb_uint(b, "port", port);
            jb_uint(b, "times", times);
            jb_hex(b, "hex", raw, len);
            break;
        case ST_TICK:
            jb_str(b, "do", "tick");
            break;
        case ST_OFF:
            jb_str(b, "do", "off");
            break;
        case ST_ON:
            jb_str(b, "do", "on");
            break;
        case ST_STREAMS:
            jb_str(b, "do", "streams");
            session_streams_json(b, st, n_st);
            break;
    }
    jb_open(b, "out", '[', false);
    switch (kind) {
        case ST_MSG:
        case ST_RAW:
            for (unsigned i = 0; i < times; i++) {
                np_direct_hub_rx(h, raw, len, ip, port, t);
            }
            break;
        case ST_TICK:
            np_direct_hub_tick(h, t);
            break;
        case ST_OFF:
            np_direct_hub_set_on(h, false);
            break;
        case ST_ON:
            np_direct_hub_set_on(h, true);
            break;
        case ST_STREAMS:
            np_direct_hub_set_streams(h, st, n_st);
            break;
    }
    jb_close(b, ']');
    jb_uint(b, "copies", h->cnt.copies);
    jb_close(b, '}');
}

static void direct_session(jb_t *b)
{
    static np_direct_sub_t subs[4];
    np_direct_hub_t h;
    out_log_t o = {.b = b};
    np_direct_hub_init(&h, subs, 4, vkey, session_send, &o);
    np_direct_hub_set_net(&h, S_HUB, S_MASK);
    h.max_copies = 2;
    h.per_address = 1;
    h.frames_max = 3;
    np_direct_stream_t st[NP_DEFAULT_STREAM_COUNT];
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        st[i] = (np_direct_stream_t){.group = np_default_streams[i].group, .port = np_default_streams[i].port,
                                     .ssrc = {0x5A000000u + (uint32_t)i, 0x5A000100u + (uint32_t)i,
                                              0x5A000200u + (uint32_t)i}};
    }
    np_direct_hub_set_streams(&h, st, NP_DEFAULT_STREAM_COUNT);

    jb_open(b, "session", '{', false);
    jb_open(b, "hub", '{', true);
    jb_hex(b, "key", vkey, sizeof vkey);
    jb_ip(b, "ip", S_HUB);
    jb_ip(b, "netmask", S_MASK);
    jb_uint(b, "table", 4);
    jb_uint(b, "max_copies", h.max_copies);
    jb_uint(b, "per_address", h.per_address);
    jb_uint(b, "frames_max", h.frames_max);
    jb_close(b, '}');
    session_streams_json(b, st, NP_DEFAULT_STREAM_COUNT);
    jb_open(b, "steps", '[', false);

#define RX(what, t, ip, port, ...)                                                                                 \
    do {                                                                                                           \
        np_direct_msg_t m_ = {__VA_ARGS__};                                                                        \
        session_step(b, &h, ST_MSG, what, t, ip, port, &m_, NULL, 0, 1, NULL, 0);                              \
    } while (0)
#define EL   .group = np_default_streams[1].group, .port = 5006
#define INT  .group = np_default_streams[0].group, .port = 5004
#define AD   .group = np_default_streams[2].group, .port = 5008
#define KIDS .group = np_default_streams[3].group, .port = 5010

    RX("A asks for EL without a cookie: cookie", 1000, S_A, 5006, .type = NP_DIRECT_REQUEST, .tag = 1, EL, .frames = 1);
    uint64_t ca = o.last.cookie;
    RX("A echoes the cookie: accepted, the multicast packets (frames 1)", 1010, S_A, 5006, .type = NP_DIRECT_REQUEST,
       .tag = 2, EL, .frames = 1, .cookie = ca);
    RX("A renews: accepted", 3010, S_A, 5006, .type = NP_DIRECT_RENEW, .tag = 3, EL, .frames = 1, .cookie = ca);
    RX("A switches to INT and takes 60 ms packets: accepted, frames 3, the INT 60 ms SSRC", 3500, S_A, 5006,
       .type = NP_DIRECT_REQUEST, .tag = 4, INT, .frames = 3, .cookie = ca);
    RX("B asks for INT: cookie", 4000, S_B, 5004, .type = NP_DIRECT_REQUEST, .tag = 1, INT, .frames = 1);
    uint64_t cb = o.last.cookie;
    RX("B echoes: accepted (2 copies = the cap)", 4010, S_B, 5004, .type = NP_DIRECT_REQUEST, .tag = 2, INT,
       .frames = 2, .cookie = cb);
    RX("C asks for AD: cookie (the cookie comes before the cap)", 4100, S_C, 5008, .type = NP_DIRECT_REQUEST, .tag = 1,
       AD, .frames = 1);
    uint64_t cc = o.last.cookie;
    RX("C echoes: refused full, retry after 15 s", 4110, S_C, 5008, .type = NP_DIRECT_REQUEST, .tag = 2, AD,
       .frames = 1, .cookie = cc);
    RX("X from another subnet: refused not_local", 4200, S_X, 5004, .type = NP_DIRECT_REQUEST, .tag = 1, INT,
       .frames = 1);
    RX("C asks for a stream the hub does not send: refused unknown_stream", 4300, S_C, 5020,
       .type = NP_DIRECT_REQUEST, .tag = 3, .group = NP_IPV4(239, 255, 10, 9), .port = 5020, .frames = 1);
    {
        uint8_t v2[NP_DIRECT_PHONE_LEN];
        np_direct_msg_t m = {.type = NP_DIRECT_REQUEST, .tag = 4, AD, .frames = 1};
        np_direct_build(&m, v2, sizeof v2);
        v2[3] = 2;
        session_step(b, &h, ST_RAW, "C sends version 2: refused version", 4400, S_C, 5008, NULL, v2, sizeof v2, 1,
                     NULL, 0);
    }
    RX("C sends STOP with a wrong cookie: no answer", 4500, S_C, 5008, .type = NP_DIRECT_STOP, .tag = 5, AD,
       .frames = 1, .cookie = cc ^ 1u);
    RX("A from another socket (port 5010) asks for KIDS: cookie", 4600, S_A, 5010, .type = NP_DIRECT_REQUEST,
       .tag = 1, KIDS, .frames = 1);
    uint64_t ca2 = o.last.cookie;
    RX("A:5010 echoes: the copy to A:5006 stops (replaced), A:5010 accepted", 4610, S_A, 5010,
       .type = NP_DIRECT_REQUEST, .tag = 2, KIDS, .frames = 1, .cookie = ca2);
    RX("B stops: stopped on_request", 5000, S_B, 5004, .type = NP_DIRECT_STOP, .tag = 3, INT, .frames = 2,
       .cookie = cb);
    RX("C asks again with its cookie (same epoch): accepted", 5100, S_C, 5008, .type = NP_DIRECT_REQUEST, .tag = 6, AD,
       .frames = 1, .cookie = cc);
    session_step(b, &h, ST_TICK, "tick 8 s after A:5010's last request: stopped expired", 12610, 0, 0, NULL, NULL,
                 0, 0, NULL, 0);
    RX("C renews: accepted", 13000, S_C, 5008, .type = NP_DIRECT_RENEW, .tag = 7, AD, .frames = 1, .cookie = cc);
    RX("B asks for EL with its old cookie (same epoch): accepted", 13100, S_B, 5004, .type = NP_DIRECT_REQUEST,
       .tag = 4, EL, .frames = 1, .cookie = cb);
    {
        np_direct_stream_t two[2] = {st[0], st[2]};
        session_step(b, &h, ST_STREAMS, "the hub now sends INT and AD only: B (EL) stopped unknown_stream", 13200,
                     0, 0, NULL, NULL, 0, 0, two, 2);
    }
    session_step(b, &h, ST_OFF, "direct copies turned off: C stopped off", 13300, 0, 0, NULL, NULL, 0, 0, NULL, 0);
    RX("C renews: refused off", 14000, S_C, 5008, .type = NP_DIRECT_RENEW, .tag = 8, AD, .frames = 1, .cookie = cc);
    session_step(b, &h, ST_ON, "turned on again", 14050, 0, 0, NULL, NULL, 0, 0, NULL, 0);
    RX("C renews with its cookie (epoch 0 still valid): accepted, a new copy", 14100, S_C, 5008,
       .type = NP_DIRECT_RENEW, .tag = 9, AD, .frames = 1, .cookie = cc);
    RX("C renews (epoch 1)", 20000, S_C, 5008, .type = NP_DIRECT_RENEW, .tag = 10, AD, .frames = 1, .cookie = cc);
    RX("C renews (epoch 1)", 26000, S_C, 5008, .type = NP_DIRECT_RENEW, .tag = 11, AD, .frames = 1, .cookie = cc);
    RX("C renews in epoch 2: the cookie of epoch 0 is valid as its copy's cookie", 32100, S_C, 5008,
       .type = NP_DIRECT_RENEW, .tag = 12, AD, .frames = 1, .cookie = cc);
    {
        uint8_t req[NP_DIRECT_PHONE_LEN];
        np_direct_msg_t m = {.type = NP_DIRECT_REQUEST, .tag = 1, INT, .frames = 1};
        np_direct_build(&m, req, sizeof req);
        session_step(b, &h, ST_RAW, "D sends 12 requests in the same ms: 10 cookies, then the rate limit", 34100,
                     S_D, 5004, NULL, req, sizeof req, 12, NULL, 0);
        session_step(b, &h, ST_RAW, "D 200 ms later: one more message allowed (5 per s)", 34300, S_D, 5004, NULL,
                     req, sizeof req, 2, NULL, 0);
        session_step(b, &h, ST_RAW, "E sends 40 bytes: malformed, no answer", 34400, S_E, 5004, NULL, req, 40, 1,
                     NULL, 0);
    }
    RX("C stops: stopped on_request", 35000, S_C, 5008, .type = NP_DIRECT_STOP, .tag = 13, AD, .frames = 1,
       .cookie = cc);
#undef RX
#undef EL
#undef INT
#undef AD
#undef KIDS
    jb_close(b, ']');

    const np_direct_counters_t *k = &h.cnt;
    jb_open(b, "counters", '{', true);
    jb_uint(b, "rx", k->rx);
    jb_uint(b, "rate_limited", k->rate_limited);
    jb_uint(b, "malformed", k->malformed);
    jb_uint(b, "refused_version", k->refused_version);
    jb_uint(b, "refused_off", k->refused_off);
    jb_uint(b, "refused_not_local", k->refused_not_local);
    jb_uint(b, "refused_unknown", k->refused_unknown);
    jb_uint(b, "refused_full", k->refused_full);
    jb_uint(b, "bad_cookie", k->bad_cookie);
    jb_uint(b, "cookies", k->cookies);
    jb_uint(b, "accepted", k->accepted);
    jb_uint(b, "renewed", k->renewed);
    jb_uint(b, "switched", k->switched);
    jb_uint(b, "replaced", k->replaced);
    jb_uint(b, "stopped", k->stopped);
    jb_uint(b, "expired", k->expired);
    jb_uint(b, "stream_gone", k->stream_gone);
    jb_uint(b, "turned_off", k->turned_off);
    jb_uint(b, "copies", k->copies);
    jb_uint(b, "peak", k->peak);
    jb_close(b, '}');
    jb_close(b, '}');
}

static void direct_vectors(jb_t *b)
{
    jb_open(b, "direct", '{', false);
    direct_constants(b);
    direct_messages(b);
    direct_parse(b);
    direct_siphash(b);
    direct_source_checks(b);
    direct_opus(b);
    direct_sdp(b);
    direct_session(b);
    jb_close(b, '}');
}

/* ---------------- Presentation time (ADR-0015, added 2026-09-30) ---------------- */

static size_t presentation_sdp_cases(sdp_case_t *c)
{
    size_t n = 0;
    for (int i = 0; i < 4; i++) {
        c[n] = (sdp_case_t){NULL, default_params(1)};
        c[n].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
        c[n].p.venue_name = NP_VENUE_NAME_DEFAULT;
        c[n].p.venue_url = NP_VENUE_URL_DEFAULT;
        c[n].p.session_version = 2;
        c[n++].p.presentation_ms = 468; /* T 500 minus a send offset of 32 ms */
    }
    c[0].name = "default profile EL, default venue, P 468";
    c[1].name = "the same with direct copies on";
    c[1].p.direct_port = (uint16_t)NP_DIRECT_PORT_DEFAULT;
    c[2].name = "P 1 (the smallest)";
    c[2].p.presentation_ms = 1;
    c[3].name = "P 5000 (the largest)";
    c[3].p.presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS;
    c[n] = (sdp_case_t){"largest SDP net_mcast can write", largest_params()};
    c[n].p.direct_port = 65535;
    c[n++].p.presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS;
    return n;
}

static void presentation_sdp(jb_t *b)
{
    sdp_case_t c[8];
    size_t n = presentation_sdp_cases(c);
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < n; i++) {
        char text[768];
        np_sdp_desc_t d;
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &c[i].p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE | DESC_DIRECT | DESC_PRESENTATION);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* The SAP packet of the largest SDP (within NP_SAP_MAX_LEN). */
    jb_open(b, "sap", '[', false);
    const sdp_case_t *l = &c[n - 1];
    char text[768];
    uint8_t pkt[NP_SAP_MAX_LEN];
    int len = np_sdp_build(&l->p, text, sizeof text);
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(text, len > 0 ? (size_t)len : 0), .origin_ip = l->p.origin_ip};
    int plen = len > 0 ? np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt) : NP_ERR_INVALID;
    jb_check(b, plen > 0);
    if (plen > 0) {
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", l->name);
        jb_str(b, "sdp", l->name);
        jb_ip(b, "origin", h.origin_ip);
        jb_uint(b, "msg_id_hash", h.msg_id_hash);
        jb_bool(b, "delete", false);
        jb_uint(b, "len", (uint64_t)plen);
        jb_hex(b, "hex", pkt, (size_t)plen);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* Values a sender must refuse (np_sdp_build returns NP_ERR_INVALID). */
    static const struct {
        const char *name;
        uint16_t ms;
    } bad[] = {{"P 5001", 5001}, {"P 65535", 65535}};
    jb_open(b, "sdp_build_errors", '[', false);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_sdp_params_t p = default_params(1);
        p.presentation_ms = bad[i].ms;
        int r = np_sdp_build(&p, text, sizeof text);
        jb_check(b, r < 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", bad[i].name);
        sdp_params_json(b, &p);
        jb_str(b, "error", err_name(r));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void presentation_parse(jb_t *b)
{
#define HEAD  "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n"
#define MLINE "m=audio 5004 RTP/AVP 96\r\n"
    static const struct {
        const char *name, *text;
    } c[] = {
        {"session level", HEAD "a=x-presentation:468\r\n" MLINE},
        {"absent: 0", HEAD MLINE},
        {"media level: ignored", HEAD MLINE "a=x-presentation:468\r\n"},
        {"after a=x-direct", HEAD "a=x-direct:5000\r\na=x-presentation:500\r\n" MLINE},
        {"the smallest, 1", HEAD "a=x-presentation:1\r\n" MLINE},
        {"the largest, 5000", HEAD "a=x-presentation:5000\r\n" MLINE},
        {"0: ignored", HEAD "a=x-presentation:0\r\n" MLINE},
        {"5001: ignored", HEAD "a=x-presentation:5001\r\n" MLINE},
        {"65536: ignored", HEAD "a=x-presentation:65536\r\n" MLINE},
        {"leading zeros", HEAD "a=x-presentation:0468\r\n" MLINE},
        {"later tokens are reserved", HEAD "a=x-presentation:468 v2 more\r\n" MLINE},
        {"a space after the colon", HEAD "a=x-presentation: 480\r\n" MLINE},
        {"a sign: ignored", HEAD "a=x-presentation:+468\r\n" MLINE},
        {"a negative value: ignored", HEAD "a=x-presentation:-20\r\n" MLINE},
        {"a unit: ignored", HEAD "a=x-presentation:468ms\r\n" MLINE},
        {"a fraction: ignored", HEAD "a=x-presentation:468.5\r\n" MLINE},
        {"empty: ignored", HEAD "a=x-presentation:\r\n" MLINE},
        {"no colon: ignored", HEAD "a=x-presentation 468\r\n" MLINE},
        {"another case: ignored", HEAD "a=X-Presentation:468\r\n" MLINE},
        {"a later valid line replaces an earlier one", HEAD "a=x-presentation:400\r\na=x-presentation:468\r\n" MLINE},
        {"an invalid later line does not", HEAD "a=x-presentation:468\r\na=x-presentation:0\r\n" MLINE},
        {"LF line ends", "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=x-presentation:468\nm=audio 5004 RTP/AVP 96\n"},
    };
#undef HEAD
#undef MLINE
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_desc_t d;
        size_t len = strlen(c[i].text);
        int r = np_sdp_parse(c[i].text, len, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", c[i].text, len);
        jb_uint(b, "presentation_ms", d.presentation_ms);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void presentation_vectors(jb_t *b)
{
    jb_open(b, "presentation", '{', false);
    jb_open(b, "constants", '{', true);
    jb_uint(b, "max_ms", NP_PRESENTATION_MAX_MS);
    jb_close(b, '}');
    presentation_sdp(b);
    presentation_parse(b);
    jb_close(b, '}');
}

/* ---------------- Film title (added 2026-10-02) ---------------- */

/* "Το Μεγάλο Πράσινο Τείχος" (The Great Green Wall) */
#define T_GREEK                                                                                                    \
    "\xCE\xA4\xCE\xBF \xCE\x9C\xCE\xB5\xCE\xB3\xCE\xAC\xCE\xBB\xCE\xBF \xCE\xA0\xCF\x81\xCE\xAC\xCF\x83\xCE\xB9\xCE\xBD" \
    "\xCE\xBF \xCE\xA4\xCE\xB5\xCE\xAF\xCF\x87\xCE\xBF\xCF\x82"
#define T_BILINGUAL T_GREEK " / The Great Green Wall"
#define T16 "TTTTTTTTTTTTTTTT"
#define T160 T16 T16 T16 T16 T16 T16 T16 T16 T16 T16

/* Well-formed UTF-8 (the vectors' "text" is given only for those). */
static bool utf8_ok(const char *s, size_t n)
{
    const unsigned char *u = (const unsigned char *)s;
    for (size_t i = 0; i < n;) {
        unsigned c = u[i], lo = 0x80u, hi = 0xBFu;
        size_t k;
        if (c < 0x80u) {
            i++;
            continue;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            k = 1;
        } else if (c >= 0xE0u && c <= 0xEFu) {
            k = 2, lo = c == 0xE0u ? 0xA0u : 0x80u, hi = c == 0xEDu ? 0x9Fu : 0xBFu;
        } else if (c >= 0xF0u && c <= 0xF4u) {
            k = 3, lo = c == 0xF0u ? 0x90u : 0x80u, hi = c == 0xF4u ? 0x8Fu : 0xBFu;
        } else {
            return false;
        }
        if (n - i <= k) {
            return false;
        }
        for (size_t j = 1; j <= k; j++) {
            if (u[i + j] < lo || u[i + j] > hi) {
                return false;
            }
            lo = 0x80u, hi = 0xBFu;
        }
        i += k + 1;
    }
    return true;
}

static void title_clean_vectors(jb_t *b)
{
    static char a161[162], greek81[163], euro54[163], clap41[165], space157[162];
    memset(a161, 'a', 161);
    for (int i = 0; i < 81; i++) {
        memcpy(greek81 + 2 * i, "\xCE\xB1", 2);
    }
    for (int i = 0; i < 54; i++) {
        memcpy(euro54 + 3 * i, "\xE2\x82\xAC", 3);
    }
    for (int i = 0; i < 41; i++) {
        memcpy(clap41 + 4 * i, "\xF0\x9F\x8E\xAC", 4);
    }
    memset(space157, 'a', 161);
    space157[156] = ' '; /* the cut would fall right after it */
    static const struct {
        const char *name, *s;
        size_t len; /* 0 = strlen */
    } fixed[] = {
        {"a title as it is", "The Great Green Wall", 0},
        {"Greek", T_GREEK, 0},
        {"Greek and English", T_BILINGUAL, 0},
        {"a 4-byte character", "\xF0\x9F\x8E\xAC Film", 0},
        {"spaces at the start and the end", "  Film  ", 0},
        {"a run of spaces", "A   B", 0},
        {"CR LF", "A\r\nB", 0},
        {"a lone CR, a lone LF", "A\rB\nC", 0},
        {"TAB", "A\tB", 0},
        {"NUL", "A\0B", 3},
        {"other C0 controls", "A\x01\x1b[31mB", 0},
        {"DEL", "A\x7f" "B", 0},
        {"NEL (U+0085, a C1 control)", "A\xC2\x85" "B", 0},
        {"U+2028 and U+2029", "A\xE2\x80\xA8" "B\xE2\x80\xA9" "C", 0},
        {"no-break spaces are kept", "A\xC2\xA0" "B", 0},
        {"U+FFFD itself is kept", "A\xEF\xBF\xBD" "B", 0},
        {"Latin-1 bytes (not UTF-8)", "Caf\xE9 au lait", 0},
        {"a cut-off 3-byte sequence", "\xE2\x82" "A", 0},
        {"a cut-off 4-byte sequence at the end", "Film \xF0\x9F\x8E", 0},
        {"an overlong form", "\xC0\xAF", 0},
        {"an overlong 3-byte form", "\xE0\x80\xAF", 0},
        {"a surrogate", "\xED\xA0\x80" "x", 0},
        {"above U+10FFFF", "\xF4\x90\x80\x80", 0},
        {"a stray continuation byte and FF", "\x80" "A\xFF", 0},
        {"empty: no title", "", 0},
        {"only spaces and controls: no title", " \r\n\t ", 0},
        {"160 bytes: kept", T160, 0},
        {"161 ASCII bytes: cut, 157 + the ellipsis", NULL, 0},
        {"81 Greek letters (162 bytes): cut", NULL, 0},
        {"54 euro signs (162 bytes): cut", NULL, 0},
        {"41 clappers (164 bytes): cut", NULL, 0},
        {"a space right before the cut is removed", NULL, 0},
    };
    jb_open(b, "clean", '[', false);
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++) {
        const char *s = fixed[i].s;
        size_t len = fixed[i].len != 0 ? fixed[i].len : s != NULL ? strlen(s) : 0;
        if (s == NULL) {
            static const struct {
                const char *s;
                size_t len;
            } gen[] = {{a161, 161}, {greek81, 162}, {euro54, 162}, {clap41, 164}, {space157, 161}};
            size_t g = i - (sizeof fixed / sizeof fixed[0] - 5);
            s = gen[g].s, len = gen[g].len;
        }
        char out[NP_TITLE_MAX + 1];
        int r = np_title_clean(s, len, out, sizeof out);
        jb_check(b, r >= 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", fixed[i].name);
        jb_hex(b, "hex", (const uint8_t *)s, len);
        if (utf8_ok(s, len)) {
            jb_strn(b, "text", s, len);
        } else {
            jb_str(b, "text", NULL);
        }
        jb_bool(b, "ok", np_title_ok(s, len));
        jb_strn(b, "clean", out, r > 0 ? (size_t)r : 0);
        jb_uint(b, "len", r > 0 ? (uint64_t)r : 0);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static size_t title_sdp_cases(sdp_case_t *c)
{
    static const char *names[NP_DEFAULT_STREAM_COUNT] = {
        "default profile INT, default venue, a Greek title", "default profile EL, default venue, a Greek title",
        "default profile AD, default venue, a Greek title", "default profile KIDS, default venue, a Greek title"};
    size_t n = 0;
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        c[n] = (sdp_case_t){names[i], default_params(i)};
        c[n].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
        c[n].p.venue_name = NP_VENUE_NAME_DEFAULT;
        c[n].p.venue_url = NP_VENUE_URL_DEFAULT;
        c[n].p.session_version = 2;
        c[n++].p.title = T_GREEK;
    }
    for (int v = 0; v < 3; v++) {
        static const char *vn[3] = {"EL: the title set (version 2)", "EL: the title changed (version 3)",
                                    "EL: the title cleared (version 4)"};
        c[n] = (sdp_case_t){vn[v], default_params(1)};
        c[n].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
        c[n].p.venue_name = NP_VENUE_NAME_DEFAULT;
        c[n].p.venue_url = NP_VENUE_URL_DEFAULT;
        c[n].p.session_version = 2u + (uint32_t)v;
        c[n++].p.title = v == 0 ? "The Great Green Wall" : v == 1 ? T_BILINGUAL : NULL;
    }
    c[n] = (sdp_case_t){"EL with a=x-direct and a=x-presentation", default_params(1)};
    c[n].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
    c[n].p.venue_name = NP_VENUE_NAME_DEFAULT;
    c[n].p.venue_url = NP_VENUE_URL_DEFAULT;
    c[n].p.session_version = 5;
    c[n].p.direct_port = (uint16_t)NP_DIRECT_PORT_DEFAULT;
    c[n].p.presentation_ms = 468;
    c[n++].p.title = T_GREEK;
    c[n] = (sdp_case_t){"study p.35 EL with a title, nothing else added", study_params()};
    c[n++].p.title = "Film";
    c[n] = (sdp_case_t){"largest SDP net_mcast can write", largest_params()};
    c[n].p.direct_port = 65535;
    c[n].p.presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS;
    c[n++].p.title = T160;
    return n;
}

static void title_sdp(jb_t *b)
{
    sdp_case_t c[12];
    size_t n = title_sdp_cases(c);
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < n; i++) {
        char text[NP_SAP_MAX_LEN];
        np_sdp_desc_t d;
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &c[i].p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE | DESC_DIRECT | DESC_PRESENTATION | DESC_TITLE);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* SAP packets: the default profile's EL stream with its title, and the largest SDP (within NP_SAP_MAX_LEN). */
    jb_open(b, "sap", '[', false);
    for (size_t i = 0; i < n; i++) {
        if (i != 1 && i != n - 1) {
            continue;
        }
        char text[NP_SAP_MAX_LEN];
        uint8_t pkt[NP_SAP_MAX_LEN];
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(text, len > 0 ? (size_t)len : 0),
                             .origin_ip = c[i].p.origin_ip};
        int plen = len > 0 ? np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt) : NP_ERR_INVALID;
        jb_check(b, plen > 0);
        if (plen <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_str(b, "sdp", c[i].name);
        jb_ip(b, "origin", h.origin_ip);
        jb_uint(b, "msg_id_hash", h.msg_id_hash);
        jb_bool(b, "delete", false);
        jb_uint(b, "len", (uint64_t)plen);
        jb_hex(b, "hex", pkt, (size_t)plen);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* Titles a sender must refuse: it cleans them first (np_sdp_build returns NP_ERR_INVALID). */
    static const struct {
        const char *name, *title;
    } bad[] = {
        {"CR LF in the title", "A\r\nB"},
        {"a TAB", "A\tB"},
        {"a space at the start", " Film"},
        {"a space at the end", "Film "},
        {"two spaces", "A  B"},
        {"not UTF-8", "Caf\xE9"},
        {"161 bytes", T160 "T"},
    };
    jb_open(b, "sdp_build_errors", '[', false);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_sdp_params_t p = default_params(1);
        p.title = bad[i].title;
        char text[NP_SAP_MAX_LEN];
        int r = np_sdp_build(&p, text, sizeof text);
        jb_check(b, r < 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", bad[i].name);
        np_sdp_params_t base = p;
        base.title = NULL;
        sdp_params_json(b, &base);
        jb_hex(b, "title_hex", (const uint8_t *)p.title, strlen(p.title)); /* hex: not every one is UTF-8 */
        jb_str(b, "error", err_name(r));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void title_parse(jb_t *b)
{
#define HEAD  "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n"
#define MLINE "m=audio 5004 RTP/AVP 96\r\n"
    static char longest[300];
    memcpy(longest, HEAD "a=x-title:", strlen(HEAD "a=x-title:"));
    size_t k = strlen(HEAD "a=x-title:");
    memset(longest + k, 'L', 200);
    memcpy(longest + k + 200, "\r\n" MLINE, strlen("\r\n" MLINE) + 1);
    static const struct {
        const char *name, *text;
        size_t len; /* 0 = strlen */
    } c[] = {
        {"session level", HEAD "a=x-title:The Great Green Wall\r\n" MLINE, 0},
        {"Greek", HEAD "a=x-title:" T_GREEK "\r\n" MLINE, 0},
        {"absent: no title", HEAD MLINE, 0},
        {"media level: ignored", HEAD MLINE "a=x-title:Film\r\n", 0},
        {"after a=x-direct and a=x-presentation", HEAD "a=x-direct:5000\r\na=x-presentation:468\r\na=x-title:Film\r\n" MLINE, 0},
        {"untidy: cleaned", HEAD "a=x-title:  Film \t one  \r\n" MLINE, 0},
        {"not UTF-8: U+FFFD", HEAD "a=x-title:Caf\xE9\r\n" MLINE, 0},
        {"a NUL inside: a space", HEAD "a=x-title:A\0B\r\n" MLINE, sizeof(HEAD "a=x-title:A\0B\r\n" MLINE) - 1},
        {"too long: cut with the ellipsis", NULL, 0},
        {"empty: no title", HEAD "a=x-title:\r\n" MLINE, 0},
        {"only spaces: no title", HEAD "a=x-title:   \r\n" MLINE, 0},
        {"no colon: ignored", HEAD "a=x-title Film\r\n" MLINE, 0},
        {"another case: ignored", HEAD "a=X-Title:Film\r\n" MLINE, 0},
        {"a longer name: ignored", HEAD "a=x-titles:Film\r\n" MLINE, 0},
        {"everything after the first colon", HEAD "a=x-title:Part 2: The Return\r\n" MLINE, 0},
        {"a later line replaces an earlier one", HEAD "a=x-title:One\r\na=x-title:Two\r\n" MLINE, 0},
        {"a later empty line does not", HEAD "a=x-title:One\r\na=x-title: \r\n" MLINE, 0},
        {"LF line ends", "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=x-title:Film\nm=audio 5004 RTP/AVP 96\n", 0},
    };
#undef HEAD
#undef MLINE
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        const char *text = c[i].text != NULL ? c[i].text : longest;
        size_t len = c[i].len != 0 ? c[i].len : strlen(text);
        np_sdp_desc_t d;
        int r = np_sdp_parse(text, len, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        if (utf8_ok(text, len)) {
            jb_strn(b, "text", text, len);
        } else {
            jb_str(b, "text", NULL);
        }
        jb_hex(b, "hex", (const uint8_t *)text, len);
        jb_str(b, "title", d.title);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void title_direct_messages(jb_t *b)
{
    static const struct {
        const char *name;
        np_direct_msg_t m;
    } c[] = {
        {"request asking for the announcements",
         {.type = NP_DIRECT_REQUEST, .tag = 2, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK,
          .flags = NP_DIRECT_FLAG_ANNOUNCE}},
        {"renew asking for the announcements",
         {.type = NP_DIRECT_RENEW, .tag = 3, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK,
          .flags = NP_DIRECT_FLAG_ANNOUNCE}},
        {"accepted: this copy gets the announcements",
         {.type = NP_DIRECT_ACCEPTED, .tag = 3, .group = D_EL, .port = 5006, .frames = 1, .cookie = D_COOK,
          .ssrc = 0x0A1B2C3D, .renew_ms = NP_DIRECT_RENEW_MS, .expiry_ms = NP_DIRECT_EXPIRY_MS,
          .flags = NP_DIRECT_FLAG_ANNOUNCE}},
    };
    jb_open(b, "direct_messages", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint8_t buf[NP_DIRECT_PHONE_LEN];
        np_direct_msg_t m = c[i].m;
        m.version = NP_DIRECT_VERSION;
        int n = np_direct_build(&m, buf, sizeof buf);
        jb_check(b, n > 0);
        if (n <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        direct_msg_json(b, "msg", &m);
        jb_uint(b, "len", (uint64_t)n);
        jb_hex(b, "hex", buf, (size_t)n);
        jb_close(b, '}');
    }
    /* Reserved bits are read as sent; a hub looks at bit 0 only. */
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = NP_DIRECT_RENEW, .tag = 3, .group = D_EL, .port = 5006, .frames = 1,
                         .cookie = D_COOK, .flags = 0x81};
    jb_check(b, np_direct_build(&m, buf, sizeof buf) == NP_DIRECT_PHONE_LEN);
    jb_close(b, ']');
    jb_open(b, "direct_parse", '[', false);
    direct_parse_entry(b, "renew with flags 0x81 (bit 7 reserved): read as sent", buf, sizeof buf);
    jb_close(b, ']');
}

typedef struct {
    jb_t *b;
} ann_out_t;

static void title_announce_out(void *ctx, uint32_t ip, uint16_t port, uint8_t stream)
{
    ann_out_t *o = ctx;
    jb_open(o->b, NULL, '{', true);
    jb_ip(o->b, "to", ip);
    jb_uint(o->b, "port", port);
    jb_uint(o->b, "stream", stream);
    jb_close(o->b, '}');
}

/* One "announce" step: the copies np_direct_hub_announce names in this cycle. */
static void announce_step(jb_t *b, np_direct_hub_t *h, const char *what, uint32_t t, uint32_t cycle, uint32_t period)
{
    ann_out_t o = {.b = b};
    jb_open(b, NULL, '{', true);
    jb_str(b, "what", what);
    jb_uint(b, "t_ms", t);
    jb_str(b, "do", "announce");
    jb_uint(b, "cycle", cycle);
    jb_uint(b, "period", period);
    jb_open(b, "out", '[', false);
    np_direct_hub_announce(h, cycle, period, title_announce_out, &o);
    jb_close(b, ']');
    jb_uint(b, "copies", h->cnt.copies);
    jb_close(b, '}');
}

static void title_direct_session(jb_t *b)
{
    static np_direct_sub_t subs[4];
    np_direct_hub_t h;
    out_log_t o = {.b = b};
    np_direct_hub_init(&h, subs, 4, vkey, session_send, &o);
    np_direct_hub_set_net(&h, S_HUB, S_MASK);
    h.announce = true;
    np_direct_stream_t st[NP_DEFAULT_STREAM_COUNT];
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        st[i] = (np_direct_stream_t){.group = np_default_streams[i].group, .port = np_default_streams[i].port,
                                     .ssrc = {0x5A000000u + (uint32_t)i, 0x5A000100u + (uint32_t)i,
                                              0x5A000200u + (uint32_t)i}};
    }
    np_direct_hub_set_streams(&h, st, NP_DEFAULT_STREAM_COUNT);

    jb_open(b, "direct_session", '{', false);
    jb_open(b, "hub", '{', true);
    jb_hex(b, "key", vkey, sizeof vkey);
    jb_ip(b, "ip", S_HUB);
    jb_ip(b, "netmask", S_MASK);
    jb_uint(b, "table", 4);
    jb_uint(b, "max_copies", h.max_copies);
    jb_uint(b, "per_address", h.per_address);
    jb_uint(b, "frames_max", h.frames_max);
    jb_bool(b, "announce", h.announce);
    jb_close(b, '}');
    session_streams_json(b, st, NP_DEFAULT_STREAM_COUNT);
    jb_open(b, "steps", '[', false);

#define RX(what, t, ip, port, ...)                                                                                 \
    do {                                                                                                           \
        np_direct_msg_t m_ = {__VA_ARGS__};                                                                        \
        session_step(b, &h, ST_MSG, what, t, ip, port, &m_, NULL, 0, 1, NULL, 0);                              \
    } while (0)
#define EL   .group = np_default_streams[1].group, .port = 5006
#define INT  .group = np_default_streams[0].group, .port = 5004
#define AD   .group = np_default_streams[2].group, .port = 5008
#define KIDS .group = np_default_streams[3].group, .port = 5010
#define ANN  .flags = NP_DIRECT_FLAG_ANNOUNCE

    RX("A asks for EL and the announcements, no cookie: cookie (no flags)", 1000, S_A, 5006,
       .type = NP_DIRECT_REQUEST, .tag = 1, EL, .frames = 1, ANN);
    uint64_t ca = o.last.cookie;
    RX("A echoes the cookie: accepted, flags 1", 1010, S_A, 5006, .type = NP_DIRECT_REQUEST, .tag = 2, EL,
       .frames = 1, .cookie = ca, ANN);
    RX("B (an older app) asks for INT: cookie", 1100, S_B, 5004, .type = NP_DIRECT_REQUEST, .tag = 1, INT, .frames = 1);
    uint64_t cb = o.last.cookie;
    RX("B echoes: accepted, flags 0", 1110, S_B, 5004, .type = NP_DIRECT_REQUEST, .tag = 2, INT, .frames = 1,
       .cookie = cb);
    RX("C asks for AD and the announcements: cookie", 1200, S_C, 5008, .type = NP_DIRECT_REQUEST, .tag = 1, AD,
       .frames = 1, ANN);
    uint64_t cc = o.last.cookie;
    RX("C echoes: accepted, flags 1", 1210, S_C, 5008, .type = NP_DIRECT_REQUEST, .tag = 2, AD, .frames = 1,
       .cookie = cc, ANN);
    announce_step(b, &h, "cycle 100 (period 100 = 2 s of 20 ms cycles): slot 0, A gets EL's announcement", 2000, 100,
                  100);
    announce_step(b, &h, "cycle 101: slot 1 is B, which did not ask: none", 2020, 101, 100);
    announce_step(b, &h, "cycle 102: slot 2, C gets AD's", 2040, 102, 100);
    announce_step(b, &h, "cycle 103: slot 3 is free: none", 2060, 103, 100);
    RX("A renews without the flag: accepted, flags 0", 3010, S_A, 5006, .type = NP_DIRECT_RENEW, .tag = 3, EL,
       .frames = 1, .cookie = ca);
    announce_step(b, &h, "cycle 200: A no longer asks: none", 4000, 200, 100);
    RX("A renews with the flag again: accepted, flags 1", 5010, S_A, 5006, .type = NP_DIRECT_RENEW, .tag = 4, EL,
       .frames = 1, .cookie = ca, ANN);
    RX("A switches to KIDS: accepted, flags 1", 5500, S_A, 5006, .type = NP_DIRECT_REQUEST, .tag = 5, KIDS,
       .frames = 1, .cookie = ca, ANN);
    announce_step(b, &h, "cycle 300: A gets KIDS's announcement now", 6000, 300, 100);
    RX("B asks for the announcements too: accepted, flags 1", 7110, S_B, 5004, .type = NP_DIRECT_RENEW, .tag = 3, INT,
       .frames = 1, .cookie = cb, ANN);
    announce_step(b, &h, "cycle 301: B gets INT's", 8020, 301, 100);
    session_step(b, &h, ST_OFF, "direct copies turned off: every copy stopped off", 9000, 0, 0, NULL, NULL, 0, 0,
                 NULL, 0);
    announce_step(b, &h, "cycle 400: no copies, none", 10000, 400, 100);
    announce_step(b, &h, "cycle 402: none", 10040, 402, 100);
#undef RX
#undef EL
#undef INT
#undef AD
#undef KIDS
#undef ANN
    jb_close(b, ']');
    jb_close(b, '}');
}

static void title_vectors(jb_t *b)
{
    jb_open(b, "title", '{', false);
    jb_open(b, "constants", '{', true);
    jb_uint(b, "max", NP_TITLE_MAX);
    jb_uint(b, "flag_announce", NP_DIRECT_FLAG_ANNOUNCE);
    jb_hex(b, "ellipsis", (const uint8_t *)"\xE2\x80\xA6", 3);
    jb_hex(b, "replacement", (const uint8_t *)"\xEF\xBF\xBD", 3);
    jb_close(b, '}');
    title_clean_vectors(b);
    title_sdp(b);
    title_parse(b);
    title_direct_messages(b);
    title_direct_session(b);
    jb_close(b, '}');
}

/* ---------------- Phone-only streams (ADR-0019, added 2026-10-05) ---------------- */

/* Four phone-only versions as a film plan might name them (streams 5..8). */
static const struct {
    const char *name, *info, *lang;
} phone_profile[NP_DEFAULT_PHONE_STREAM_COUNT] = {
    {"Cinema CLEAR",
     "\xCE\x9A\xCE\xB1\xCE\xB8\xCE\xB1\xCF\x81\xCE\xBF\xCE\xAF "                  /* Καθαροί */
     "\xCE\xB4\xCE\xB9\xCE\xAC\xCE\xBB\xCE\xBF\xCE\xB3\xCE\xBF\xCE\xB9",           /* διάλογοι */
     "ell"},
    {"Cinema FRA", "Version fran\xC3\xA7" "aise", "fra"},
    {"Cinema DEU", "Deutsche Fassung", "deu"},
    {"Cinema COMM", "Director's commentary", "eng"},
};

static np_sdp_params_t phone_params(int i)
{
    np_sdp_params_t p = {
        .session_id = 1005u + (uint32_t)i,
        .session_version = 1,
        .origin_ip = ORIGIN,
        .name = phone_profile[i].name,
        .info = phone_profile[i].info,
        .group = np_default_phone_streams[i].group,
        .ttl = 1,
        .language = phone_profile[i].lang,
        .port = np_default_phone_streams[i].port,
        .payload_type = NP_RTP_PT_OPUS,
        .ptime_ms = 20,
        .venue_wifi = NP_VENUE_WIFI_DEFAULT,
        .venue_name = NP_VENUE_NAME_DEFAULT,
        .venue_url = NP_VENUE_URL_DEFAULT,
        .phone_only = true,
    };
    return p;
}

static void phone_plan_vectors(jb_t *b)
{
    jb_open(b, "default_streams", '[', false);
    for (int i = 0; i < NP_DEFAULT_PHONE_STREAM_COUNT; i++) {
        uint8_t mac[6];
        np_mcast_mac(np_default_phone_streams[i].group, mac);
        jb_open(b, NULL, '{', true);
        jb_str(b, "tag", np_default_phone_streams[i].tag);
        jb_ip(b, "group", np_default_phone_streams[i].group);
        jb_uint(b, "port", np_default_phone_streams[i].port);
        jb_hex(b, "mac", mac, sizeof mac);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* Plans of the four default broadcasts followed by phone-only streams. */
    enum { CASES = 6 };
    static const char *names[CASES] = {
        "the eight defaults",
        "a phone stream on a broadcast's group",
        "a phone stream on a broadcast's port",
        "a phone stream outside 239.255/16",
        "a phone stream on the SAP group",
        "a phone stream on an odd port",
    };
    np_mcast_stream_t pl[CASES][8];
    size_t pn[CASES];
    for (int c = 0; c < CASES; c++) {
        memcpy(pl[c], np_default_streams, sizeof np_default_streams);
        memcpy(pl[c] + NP_DEFAULT_STREAM_COUNT, np_default_phone_streams, sizeof np_default_phone_streams);
        pn[c] = c == 0 ? 8 : 5;
    }
    pl[1][4].group = np_default_streams[1].group;
    pl[2][4].port = np_default_streams[3].port;
    pl[3][4].group = NP_IPV4(239, 127, 10, 5); /* in 239.255/16 a shared MAC is the same group */
    pl[4][4].group = NP_SAP_GROUP;
    pl[5][4].port = 5013;
    jb_open(b, "plan_checks", '[', false);
    for (int c = 0; c < CASES; c++) {
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[c]);
        jb_open(b, "streams", '[', true);
        for (size_t j = 0; j < pn[c]; j++) {
            jb_open(b, NULL, '{', true);
            jb_ip(b, "group", pl[c][j].group);
            jb_uint(b, "port", pl[c][j].port);
            jb_close(b, '}');
        }
        jb_close(b, ']');
        jb_str(b, "status", status_name(np_mcast_check_plan(pl[c], pn[c])));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static size_t phone_sdp_cases(sdp_case_t *c)
{
    static const char *names[NP_DEFAULT_PHONE_STREAM_COUNT] = {
        "stream 5 (phone.1), default venue", "stream 6 (phone.2), default venue", "stream 7 (phone.3), default venue",
        "stream 8 (phone.4), default venue"};
    size_t n = 0;
    for (int i = 0; i < NP_DEFAULT_PHONE_STREAM_COUNT; i++) {
        c[n++] = (sdp_case_t){names[i], phone_params(i)};
    }
    c[n] = (sdp_case_t){"stream 5 with a=x-direct, P 468 and a title", phone_params(0)};
    c[n].p.session_version = 3;
    c[n].p.direct_port = (uint16_t)NP_DIRECT_PORT_DEFAULT;
    c[n].p.presentation_ms = 468;
    c[n++].p.title = T_GREEK;
    c[n] = (sdp_case_t){"stream 5 renamed (version 2)", phone_params(0)};
    c[n].p.session_version = 2;
    c[n].p.name = "Cinema HI";
    c[n++].p.info = "Hard of hearing";
    c[n] = (sdp_case_t){"stream 5 without a language", phone_params(0)};
    c[n++].p.language = NULL;
    c[n] = (sdp_case_t){"default profile EL as before: no line", default_params(1)};
    c[n].p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
    c[n].p.venue_name = NP_VENUE_NAME_DEFAULT;
    c[n++].p.venue_url = NP_VENUE_URL_DEFAULT;
    c[n] = (sdp_case_t){"largest SDP net_mcast can write", largest_params()};
    c[n].p.direct_port = 65535;
    c[n].p.presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS;
    c[n].p.title = T160;
    c[n++].p.phone_only = true;
    return n;
}

static void phone_sdp(jb_t *b)
{
    sdp_case_t c[12];
    size_t n = phone_sdp_cases(c);
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < n; i++) {
        char text[NP_SAP_MAX_LEN];
        np_sdp_desc_t d;
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0 && d.phone_only == c[i].p.phone_only);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &c[i].p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE | DESC_DIRECT | DESC_PRESENTATION | DESC_TITLE | DESC_PHONE);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* SAP packets: stream 5, and the largest SDP (within NP_SAP_MAX_LEN). */
    jb_open(b, "sap", '[', false);
    for (size_t i = 0; i < n; i++) {
        if (i != 0 && i != n - 1) {
            continue;
        }
        char text[NP_SAP_MAX_LEN];
        uint8_t pkt[NP_SAP_MAX_LEN];
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(text, len > 0 ? (size_t)len : 0),
                             .origin_ip = c[i].p.origin_ip};
        int plen = len > 0 ? np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt) : NP_ERR_INVALID;
        jb_check(b, plen > 0);
        if (plen <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_str(b, "sdp", c[i].name);
        jb_ip(b, "origin", h.origin_ip);
        jb_uint(b, "msg_id_hash", h.msg_id_hash);
        jb_bool(b, "delete", false);
        jb_uint(b, "len", (uint64_t)plen);
        jb_hex(b, "hex", pkt, (size_t)plen);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void phone_parse(jb_t *b)
{
#define HEAD  "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.5/1\r\n"
#define MLINE "m=audio 5012 RTP/AVP 96\r\n"
    static const struct {
        const char *name, *text;
    } c[] = {
        {"session level", HEAD "a=lang:el\r\na=x-phone-only\r\n" MLINE},
        {"absent: false", HEAD "a=lang:el\r\n" MLINE},
        {"without a=lang", HEAD "a=recvonly\r\na=x-phone-only\r\n" MLINE},
        {"after the venue lines", HEAD "a=x-venue-wifi:Cinema Wi-Fi\r\na=x-phone-only\r\n" MLINE},
        {"a reserved value after a colon", HEAD "a=x-phone-only:v2 more\r\n" MLINE},
        {"an empty value after a colon", HEAD "a=x-phone-only:\r\n" MLINE},
        {"media level: ignored", HEAD MLINE "a=x-phone-only\r\n"},
        {"another case: ignored", HEAD "a=X-Phone-Only\r\n" MLINE},
        {"a longer name: ignored", HEAD "a=x-phone-onlyx\r\n" MLINE},
        {"a longer name with a dash: ignored", HEAD "a=x-phone-only-x\r\n" MLINE},
        {"a space before the end: ignored", HEAD "a=x-phone-only \r\n" MLINE},
        {"a prefix only: ignored", HEAD "a=x-phone\r\n" MLINE},
        {"LF line ends", "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.5\na=x-phone-only\nm=audio 5012 RTP/AVP 96\n"},
    };
#undef HEAD
#undef MLINE
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_desc_t d;
        size_t len = strlen(c[i].text);
        int r = np_sdp_parse(c[i].text, len, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", c[i].text, len);
        jb_bool(b, "phone_only", d.phone_only);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void phone_vectors(jb_t *b)
{
    jb_open(b, "phone_streams", '{', false);
    phone_plan_vectors(b);
    phone_sdp(b);
    phone_parse(b);
    jb_close(b, '}');
}

/* ---------------- Laptop-encoded streams (added 2026-10-06, ADR-0023) ---------------- */

static void laptop_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "version", NP_LAPTOP_VERSION);
    jb_hex(b, "magic", (const uint8_t *)"ACL", 3);
    jb_uint(b, "port_default", NP_LAPTOP_PORT_DEFAULT);
    jb_uint(b, "max_streams", NP_LAPTOP_MAX_STREAMS);
    jb_uint(b, "tag_len", NP_LAPTOP_TAG_LEN);
    jb_uint(b, "audio_hdr", NP_LAPTOP_AUDIO_HDR);
    jb_uint(b, "payload_max", NP_LAPTOP_PAYLOAD_MAX);
    jb_uint(b, "msg_len", NP_LAPTOP_MSG_LEN);
    jb_uint(b, "name_max", NP_LAPTOP_NAME_MAX);
    jb_uint(b, "frame", NP_LAPTOP_FRAME);
    jb_uint(b, "lookahead_max", NP_LAPTOP_LOOKAHEAD_MAX);
    jb_uint(b, "hello_ms", NP_LAPTOP_HELLO_MS);
    jb_uint(b, "gone_ms", NP_LAPTOP_GONE_MS);
    jb_uint(b, "timeout_ms", NP_LAPTOP_TIMEOUT_MS);
    jb_uint(b, "codec_opus", NP_LAPTOP_CODEC_OPUS);
    jb_uint(b, "flag_standby", NP_LAPTOP_FLAG_STANDBY);
    jb_open(b, "types", '{', true);
    static const uint8_t types[] = {NP_LAPTOP_AUDIO, NP_LAPTOP_HELLO, NP_LAPTOP_BYE, NP_LAPTOP_STATUS};
    for (size_t i = 0; i < sizeof types; i++) {
        jb_uint(b, np_laptop_type_name(types[i]), types[i]);
    }
    jb_close(b, '}');
    jb_open(b, "codes", '{', true);
    for (uint8_t c = 0; np_laptop_code_name(c) != NULL; c++) {
        jb_uint(b, np_laptop_code_name(c), c);
    }
    jb_close(b, '}');
    jb_open(b, "sources", '{', true);
    for (uint8_t c = 0; c <= NP_LAPTOP_SRC_NONE; c++) { /* the wire's values (ENCODER is status only: key encoder) */
        jb_uint(b, np_laptop_source_name(c), c);
    }
    jb_close(b, '}');
    jb_open(b, "health", '{', true);
    for (uint8_t c = 0; np_laptop_health_name(c) != NULL; c++) {
        jb_uint(b, np_laptop_health_name(c), c);
    }
    jb_close(b, '}');
    jb_hex(b, "key", vkey, sizeof vkey);
    jb_close(b, '}');
}

/* Every field of a message as its type has it; the position as a number when it fits 2^53, else 16 hex digits. */
static void laptop_msg_json(jb_t *b, const char *key, const np_laptop_msg_t *m)
{
    jb_open(b, key, '{', true);
    jb_uint(b, "version", m->version);
    jb_name(b, "type", np_laptop_type_name(m->type));
    if (m->type == NP_LAPTOP_AUDIO) {
        jb_uint(b, "stream", m->stream);
        jb_uint(b, "codec", m->codec);
        jb_uint(b, "flags", m->flags);
        jb_uint(b, "epoch", m->epoch);
        jb_u64hex(b, "position", m->position);
        jb_uint(b, "seq", m->seq);
        jb_uint(b, "lookahead", m->lookahead);
        jb_hex(b, "payload", m->payload, m->payload_len);
    } else if (m->type == NP_LAPTOP_HELLO || m->type == NP_LAPTOP_BYE) {
        jb_uint(b, "flags", m->flags);
        jb_uint(b, "codec", m->codec);
        jb_uint(b, "epoch", m->epoch);
        jb_u64hex(b, "position", m->position);
        jb_uint(b, "streams", m->streams);
        jb_uint(b, "lookahead", m->lookahead);
        jb_str(b, "name", m->name);
    } else {
        jb_name(b, "code", np_laptop_code_name(m->code));
        jb_uint(b, "flags", m->flags);
        jb_uint(b, "hub_encode_max", m->hub_encode_max);
        jb_uint(b, "epoch", m->epoch);
        jb_uint(b, "offset_us", m->offset_us);
        jb_uint(b, "want", m->want);
        jb_uint(b, "standby", m->standby);
        jb_uint(b, "timeout_ms", m->timeout_ms);
        jb_uint(b, "streams_max", m->streams_max);
        jb_uint(b, "capacity", m->capacity);
        jb_open(b, "source", '[', true);
        for (int s = 0; s < NP_LAPTOP_MAX_STREAMS; s++) {
            jb_name(b, NULL, np_laptop_source_name(m->source[s]));
        }
        jb_close(b, ']');
        jb_open(b, "health", '[', true);
        for (int s = 0; s < NP_LAPTOP_MAX_STREAMS; s++) {
            jb_name(b, NULL, np_laptop_health_name(m->health[s]));
        }
        jb_close(b, ']');
    }
    jb_close(b, '}');
}

/* A CELT 20 ms mono frame (TOC config 31, code 0) of n bytes: a stand-in, not real audio. */
static void laptop_frame(uint8_t *p, size_t n, uint8_t seed)
{
    p[0] = 31u << 3;
    for (size_t i = 1; i < n; i++) {
        p[i] = (uint8_t)(seed + i * 13u);
    }
}

/* The hub of the vectors: K 4, eight streams, 1..4 from the hub, 5..7 from the laptop, 8 missing. */
static np_laptop_msg_t laptop_status(uint8_t code)
{
    np_laptop_msg_t s = {.type = NP_LAPTOP_STATUS, .code = code, .flags = NP_LAPTOP_FLAG_STANDBY, .hub_encode_max = 4,
                         .epoch = 0x5EED0001, .offset_us = 32000, .want = 0xF0, .standby = 0x0F,
                         .timeout_ms = NP_LAPTOP_TIMEOUT_MS, .streams_max = 8, .capacity = 6};
    for (int i = 0; i < 4; i++) {
        s.source[i] = NP_LAPTOP_SRC_HUB;
        s.source[4 + i] = NP_LAPTOP_SRC_LAPTOP;
    }
    s.source[7] = NP_LAPTOP_SRC_NONE;
    s.health[7] = NP_LAPTOP_HEALTH_MISSING;
    return s;
}

static void laptop_messages(jb_t *b)
{
    static uint8_t f1[160], f2[160], f3[40];
    laptop_frame(f1, sizeof f1, 1);
    laptop_frame(f2, sizeof f2, 2);
    laptop_frame(f3, sizeof f3, 3);
    np_laptop_msg_t c[11];
    const char *names[11];
    size_t n = 0;
    names[n] = "audio: stream 5, frame at position 0 (the card stream's first frame), AUDIO lookahead 312";
    c[n++] = (np_laptop_msg_t){.type = NP_LAPTOP_AUDIO, .stream = 5, .codec = NP_LAPTOP_CODEC_OPUS,
                               .epoch = 0x5EED0001, .position = 0, .seq = 0, .lookahead = 312, .payload = f1,
                               .payload_len = sizeof f1};
    names[n] = "audio: stream 5, the next frame (+960)";
    c[n++] = (np_laptop_msg_t){.type = NP_LAPTOP_AUDIO, .stream = 5, .codec = NP_LAPTOP_CODEC_OPUS,
                               .epoch = 0x5EED0001, .position = 960, .seq = 1, .lookahead = 312, .payload = f2,
                               .payload_len = sizeof f2};
    names[n] = "audio: stream 16, two hours in (position 345600000), RESTRICTED_LOWDELAY lookahead 120";
    c[n++] = (np_laptop_msg_t){.type = NP_LAPTOP_AUDIO, .stream = 16, .codec = NP_LAPTOP_CODEC_OPUS,
                               .epoch = 0x5EED0001, .position = 345600000ull, .seq = 360000, .lookahead = 120,
                               .payload = f3, .payload_len = sizeof f3};
    names[n] = "hello: streams 5..8, standby for 1..4";
    c[n] = (np_laptop_msg_t){.type = NP_LAPTOP_HELLO, .flags = NP_LAPTOP_FLAG_STANDBY, .codec = NP_LAPTOP_CODEC_OPUS,
                             .epoch = 0x5EED0001, .position = 48000, .streams = 0xFF, .lookahead = 312};
    strcpy(c[n++].name, "Inclusia Player 0.29.0");
    names[n] = "hello: streams 5..8 only, no standby";
    c[n] = (np_laptop_msg_t){.type = NP_LAPTOP_HELLO, .codec = NP_LAPTOP_CODEC_OPUS, .epoch = 0x5EED0001,
                             .position = 96000, .streams = 0xF0, .lookahead = 312};
    strcpy(c[n++].name, "Inclusia Player 0.29.0");
    names[n] = "bye";
    c[n] = (np_laptop_msg_t){.type = NP_LAPTOP_BYE, .codec = NP_LAPTOP_CODEC_OPUS, .epoch = 0x5EED0001,
                             .position = 144000};
    strcpy(c[n++].name, "Inclusia Player 0.29.0");
    names[n] = "status ok: K 4, streams 5..7 from the laptop, 8 missing";
    c[n++] = laptop_status(NP_LAPTOP_CODE_OK);
    names[n] = "status off: the hub encodes everything itself";
    c[n] = (np_laptop_msg_t){.type = NP_LAPTOP_STATUS, .code = NP_LAPTOP_CODE_OFF, .epoch = 0x5EED0001,
                             .offset_us = 32000, .timeout_ms = NP_LAPTOP_TIMEOUT_MS, .streams_max = 8, .capacity = 6};
    for (int i = 0; i < 8; i++) {
        c[n].source[i] = NP_LAPTOP_SRC_HUB;
    }
    n++;
    names[n] = "status bad_key: no tag";
    c[n++] = (np_laptop_msg_t){.type = NP_LAPTOP_STATUS, .code = NP_LAPTOP_CODE_BAD_KEY, .epoch = 0x5EED0001};
    names[n] = "status bad_codec";
    c[n] = laptop_status(NP_LAPTOP_CODE_BAD_CODEC);
    c[n].want = 0;
    n++;
    jb_open(b, "messages", '[', false);
    for (size_t i = 0; i < n; i++) {
        uint8_t buf[NP_LAPTOP_AUDIO_HDR + 160 + NP_LAPTOP_TAG_LEN];
        c[i].version = NP_LAPTOP_VERSION;
        int len = np_laptop_build(&c[i], vkey, buf, sizeof buf);
        jb_check(b, len > 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[i]);
        laptop_msg_json(b, "msg", &c[i]);
        jb_uint(b, "len", (uint64_t)len);
        jb_hex(b, "hex", buf, (size_t)len);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void laptop_parse_entry(jb_t *b, const char *name, const uint8_t *p, size_t n, const uint8_t *k)
{
    np_laptop_msg_t m;
    int r = np_laptop_parse(p, n, k, &m);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", name);
    jb_hex(b, "hex", p, n);
    jb_bool(b, "vector_key", k == vkey);
    jb_bool(b, "ok", r == 0);
    if (r == 0) {
        jb_bool(b, "authentic", m.authentic);
        laptop_msg_json(b, "msg", &m);
    } else {
        jb_str(b, "error", err_name(r));
    }
    jb_close(b, '}');
}

/* An AUDIO message of stream 5 with this TOC byte, built (and so tagged) with the vector key. */
static size_t laptop_audio_toc(uint8_t toc, uint8_t *out, size_t cap)
{
    uint8_t f[20];
    laptop_frame(f, sizeof f, 9);
    f[0] = toc;
    np_laptop_msg_t m = {.type = NP_LAPTOP_AUDIO, .stream = 5, .codec = NP_LAPTOP_CODEC_OPUS, .epoch = 7,
                         .position = 960, .seq = 1, .lookahead = 312, .payload = f, .payload_len = sizeof f};
    int n = np_laptop_build(&m, vkey, out, cap);
    return n > 0 ? (size_t)n : 0;
}

static void laptop_parse(jb_t *b)
{
    static const uint8_t other[16] = {15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
    uint8_t a[64], t[80], h[NP_LAPTOP_MSG_LEN + 8], s[NP_LAPTOP_MSG_LEN];
    size_t an = laptop_audio_toc(31u << 3, a, sizeof a);
    jb_check(b, an == NP_LAPTOP_AUDIO_HDR + 20 + NP_LAPTOP_TAG_LEN);
    np_laptop_msg_t hm = {.type = NP_LAPTOP_HELLO, .codec = NP_LAPTOP_CODEC_OPUS, .epoch = 7, .streams = 0xF0,
                          .lookahead = 312};
    jb_check(b, np_laptop_build(&hm, vkey, h, sizeof h) == NP_LAPTOP_MSG_LEN);
    for (size_t i = NP_LAPTOP_MSG_LEN; i < sizeof h; i++) {
        h[i] = (uint8_t)(0xA0 + i);
    }
    np_laptop_msg_t bk = {.type = NP_LAPTOP_STATUS, .code = NP_LAPTOP_CODE_BAD_KEY, .epoch = 7};
    jb_check(b, np_laptop_build(&bk, NULL, s, sizeof s) == NP_LAPTOP_MSG_LEN);

    jb_open(b, "parse", '[', false);
    laptop_parse_entry(b, "audio, CELT 20 ms", a, an, vkey);
    laptop_parse_entry(b, "audio with another key: tag", a, an, other);
    memcpy(t, a, an);
    t[an - 1] ^= 1;
    laptop_parse_entry(b, "audio, last tag bit changed: tag", t, an, vkey);
    memcpy(t, a, an);
    t[12 + 7] ^= 1; /* the position's low byte */
    laptop_parse_entry(b, "audio, position changed after tagging: tag", t, an, vkey);
    laptop_parse_entry(b, "audio one byte short: malformed", a, an - 1, vkey);
    memcpy(t, a, an);
    t[an] = 0;
    laptop_parse_entry(b, "audio with one byte more than its payload length says: malformed", t, an + 1, vkey);
    memcpy(t, a, an);
    t[5] = 0;
    laptop_parse_entry(b, "audio stream 0: malformed", t, an, vkey);
    t[5] = 17;
    laptop_parse_entry(b, "audio stream 17: malformed", t, an, vkey);
    memcpy(t, a, an);
    memset(&t[8], 0, 4);
    laptop_parse_entry(b, "audio epoch 0: malformed", t, an, vkey);
    static const struct {
        uint8_t toc;
        const char *name;
    } tocs[] = {
        {(31u << 3) | 0x04u, "audio, stereo frame: malformed"},
        {(31u << 3) | 0x01u, "audio, two frames (code 1): malformed"},
        {30u << 3, "audio, CELT 10 ms: malformed"},
        {3u << 3, "audio, SILK 60 ms: malformed"},
        {1u << 3, "audio, SILK 20 ms: read"},
        {15u << 3, "audio, hybrid 20 ms: read"},
    };
    for (size_t i = 0; i < sizeof tocs / sizeof tocs[0]; i++) {
        size_t n = laptop_audio_toc(tocs[i].toc, t, sizeof t);
        laptop_parse_entry(b, tocs[i].name, t, n, vkey);
    }
    laptop_parse_entry(b, "hello, 68 bytes", h, NP_LAPTOP_MSG_LEN, vkey);
    laptop_parse_entry(b, "hello with 8 more bytes (a later version's fields): read", h, sizeof h, vkey);
    laptop_parse_entry(b, "hello of 67 bytes: malformed", h, NP_LAPTOP_MSG_LEN - 1, vkey);
    memcpy(t, h, NP_LAPTOP_MSG_LEN);
    t[3] = 2;
    laptop_parse_entry(b, "hello version 2, re-tagged: read with the version-1 layout (the hub answers version)", t,
                       NP_LAPTOP_MSG_LEN, vkey);
    memcpy(t, h, NP_LAPTOP_MSG_LEN);
    t[2] = 'D';
    laptop_parse_entry(b, "another magic (a direct-copy message): malformed", t, NP_LAPTOP_MSG_LEN, vkey);
    memcpy(t, h, NP_LAPTOP_MSG_LEN);
    t[4] = 17;
    laptop_parse_entry(b, "type 17: malformed", t, NP_LAPTOP_MSG_LEN, vkey);
    laptop_parse_entry(b, "status bad_key without a tag, read with another key: read, not authentic", s, sizeof s, other);
    memcpy(t, s, sizeof s);
    t[5] = NP_LAPTOP_CODE_OK;
    laptop_parse_entry(b, "status ok without a tag: tag", t, sizeof s, vkey);
    jb_close(b, ']');
}

static void laptop_vectors(jb_t *b)
{
    jb_open(b, "laptop", '{', false);
    laptop_constants(b);
    laptop_messages(b);
    laptop_parse(b);
    jb_open(b, "opus_frame_samples", '[', false);
    static const uint8_t tocs[] = {0u << 3,  1u << 3,  2u << 3,  3u << 3,  12u << 3, 13u << 3, 16u << 3,
                                   17u << 3, 18u << 3, 19u << 3, 31u << 3, (31u << 3) | 0x04u, (31u << 3) | 0x01u,
                                   (31u << 3) | 0x02u, (31u << 3) | 0x03u};
    for (size_t i = 0; i < sizeof tocs; i++) {
        jb_open(b, NULL, '{', true);
        jb_hex(b, "toc", &tocs[i], 1);
        jb_uint(b, "samples", np_opus_frame_samples(&tocs[i], 1));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_close(b, '}');
}

/* ---------------- Film audio plan (added 2026-10-07, ADR-0025) ---------------- */

static void plan16_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "max_streams", NP_MAX_STREAMS);
    jb_uint(b, "session_id_base", NP_SESSION_ID_BASE);
    jb_uint(b, "kbps_high", NP_QUALITY_KBPS_HIGH);
    jb_uint(b, "kbps_mid", NP_QUALITY_KBPS_MID);
    jb_uint(b, "kbps_low", NP_QUALITY_KBPS_LOW);
    jb_uint(b, "high_max", NP_QUALITY_HIGH_MAX);
    jb_uint(b, "mid_max", NP_QUALITY_MID_MAX);
    jb_uint(b, "laptop_kbps", NP_QUALITY_LAPTOP_KBPS);
    jb_uint(b, "quality_auto", NP_QUALITY_AUTO);
    jb_uint(b, "limit_default", NP_AIRTIME_LIMIT_DEFAULT);
    jb_uint(b, "cycle_us", NP_AIRTIME_CYCLE_US);
    jb_uint(b, "kbps_max", NP_AIRTIME_KBPS_MAX);
    jb_uint(b, "air_rate_default", NP_AIR_RATE_DEFAULT_MBPS); /* added 2026-10-25 */
    jb_open(b, "reasons", '{', true);
    for (uint8_t r = 0; np_quality_reason_name(r) != NULL; r++) {
        jb_uint(b, np_quality_reason_name(r), r);
    }
    jb_close(b, '}');
    jb_close(b, '}');
}

static void plan16_streams(jb_t *b)
{
    jb_open(b, "default_streams", '[', false);
    for (int i = 0; i < NP_DEFAULT_PHONE_STREAM_COUNT_ALL; i++) {
        uint8_t mac[6];
        np_mcast_mac(np_default_phone_streams_all[i].group, mac);
        jb_open(b, NULL, '{', true);
        jb_str(b, "tag", np_default_phone_streams_all[i].tag);
        jb_uint(b, "stream", 5u + (unsigned)i);
        jb_ip(b, "group", np_default_phone_streams_all[i].group);
        jb_uint(b, "port", np_default_phone_streams_all[i].port);
        jb_hex(b, "mac", mac, sizeof mac);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    enum { CASES = 3, ALL16 = NP_DEFAULT_STREAM_COUNT + NP_DEFAULT_PHONE_STREAM_COUNT_ALL };
    static const char *names[CASES] = {"the sixteen defaults", "P5 (stream 9) on a broadcast's port",
                                       "P12 (stream 16) on P5's group"};
    np_mcast_stream_t pl[CASES][ALL16];
    for (int c = 0; c < CASES; c++) {
        memcpy(pl[c], np_default_streams, sizeof np_default_streams);
        memcpy(pl[c] + NP_DEFAULT_STREAM_COUNT, np_default_phone_streams_all, sizeof np_default_phone_streams_all);
    }
    pl[1][8].port = np_default_streams[0].port;
    pl[2][15].group = np_default_phone_streams_all[4].group;
    jb_open(b, "plan_checks", '[', false);
    for (int c = 0; c < CASES; c++) {
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[c]);
        jb_open(b, "streams", '[', true);
        for (size_t j = 0; j < ALL16; j++) {
            jb_open(b, NULL, '{', true);
            jb_ip(b, "group", pl[c][j].group);
            jb_uint(b, "port", pl[c][j].port);
            jb_close(b, '}');
        }
        jb_close(b, ']');
        jb_str(b, "status", status_name(np_mcast_check_plan(pl[c], ALL16)));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void plan16_steps(jb_t *b)
{
    jb_open(b, "auto_kbps", '[', false);
    for (unsigned n = 0; n <= NP_MAX_STREAMS; n++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "hub_encoded", n);
        jb_uint(b, "kbps", np_quality_auto_kbps(n));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    static const unsigned steps[] = {128, 96, 64, 160, 112, 80, 48, 0};
    jb_open(b, "step_down", '[', false);
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "kbps", steps[i]);
        jb_bool(b, "step", np_quality_kbps_ok(steps[i]));
        jb_uint(b, "down", np_quality_step_down(steps[i]));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    static const unsigned rates[] = {64, 96, 128, 32, 160, 510, 0, 511};
    jb_open(b, "airtime_us", '[', false);
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "kbps", rates[i]);
        jb_uint(b, "us", np_airtime_packet_us(rates[i]));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void plan16_plans(jb_t *b)
{
    static const struct {
        const char *name;
        np_quality_in_t in;
    } c[] = {
        {"4 by the hub (the four broadcasts)", {4, 0, true, 0, 0, 0, 0, 0}},
        {"5 by the hub", {5, 0, true, 0, 0, 0, 0, 0}},
        {"6 by the hub", {6, 0, true, 0, 0, 0, 0, 0}},
        {"8 by the hub", {8, 0, true, 0, 0, 0, 0, 0}},
        {"4 by the hub, 5 by the laptop", {4, 5, true, 0, 0, 0, 0, 0}},
        {"8 by the hub, 8 by the laptop", {8, 8, true, 0, 0, 0, 0, 0}},
        {"4 by the hub, 12 by the laptop", {4, 12, true, 0, 0, 0, 0, 0}},
        {"quality 128, 8 by the hub", {8, 0, true, 128, 0, 0, 0, 0}},
        {"quality 128, 4 by the hub, 6 by the laptop", {4, 6, true, 128, 0, 0, 0, 0}},
        {"quality 64, 4 by the hub", {4, 0, true, 64, 0, 0, 0, 0}},
        {"6 by the hub, double send off in the profile", {6, 0, false, 0, 0, 0, 0, 0}},
        {"limit 250, 4 by the hub", {4, 0, true, 0, 250, 0, 0, 0}},
        {"the guard off (limit 1000), 8 by the hub, 8 by the laptop", {8, 8, true, 0, 1000, 0, 0, 0}},
        {"only the laptop: 4 streams", {0, 4, true, 0, 0, 0, 0, 0}},
        {"no streams", {0, 0, true, 0, 0, 0, 0, 0}},
        {"17 streams: invalid", {8, 9, true, 0, 0, 0, 0, 0}},
        {"quality 100: invalid", {4, 0, true, 100, 0, 0, 0, 0}},
    };
    jb_open(b, "plans", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_quality_t q;
        const int r = np_quality_plan(&c[i].in, &q);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "in", '{', true);
        jb_uint(b, "hub_streams", c[i].in.hub_streams);
        jb_uint(b, "laptop_streams", c[i].in.laptop_streams);
        jb_bool(b, "double_send", c[i].in.double_send);
        jb_uint(b, "quality_kbps", c[i].in.quality_kbps);
        jb_uint(b, "limit_permille", c[i].in.limit_permille);
        jb_close(b, '}');
        if (r != 0) {
            jb_bool(b, "ok", false);
            jb_str(b, "error", err_name(r));
        } else {
            jb_open(b, "out", '{', true);
            jb_uint(b, "hub_kbps", q.hub_kbps);
            jb_uint(b, "laptop_kbps", q.laptop_kbps);
            jb_uint(b, "hub_step_kbps", q.hub_step_kbps);
            jb_uint(b, "laptop_step_kbps", q.laptop_step_kbps);
            jb_bool(b, "single_send", q.single_send);
            jb_bool(b, "over", q.over);
            jb_str(b, "reason", np_quality_reason_name(q.reason));
            jb_uint(b, "limit_permille", q.limit_permille);
            jb_uint(b, "airtime_step_permille", q.airtime_step_permille);
            jb_uint(b, "airtime_permille", q.airtime_permille);
            jb_close(b, '}');
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static np_sdp_params_t plan16_params(unsigned stream, const char *name, const char *info, const char *lang)
{
    const np_mcast_stream_t *g = &np_default_phone_streams_all[stream - 5u];
    np_sdp_params_t p = {
        .session_id = NP_SESSION_ID_BASE + stream,
        .session_version = 1,
        .origin_ip = ORIGIN,
        .name = name,
        .info = info,
        .group = g->group,
        .ttl = 1,
        .language = lang,
        .port = g->port,
        .payload_type = NP_RTP_PT_OPUS,
        .ptime_ms = 20,
        .venue_wifi = NP_VENUE_WIFI_DEFAULT,
        .venue_name = NP_VENUE_NAME_DEFAULT,
        .venue_url = NP_VENUE_URL_DEFAULT,
        .phone_only = true,
    };
    return p;
}

static void plan16_sdp(jb_t *b)
{
    sdp_case_t c[2] = {
        {"stream 9 (phone.5), default venue", plan16_params(9, "Cinema ITA", "Versione italiana", "ita")},
        {"stream 16 (phone.12), default venue", plan16_params(16, "Cinema UKR", "Ukrainian version", "ukr")},
    };
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < 2; i++) {
        char text[NP_SAP_MAX_LEN];
        np_sdp_desc_t d;
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0 && d.phone_only);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &c[i].p);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE | DESC_DIRECT | DESC_PRESENTATION | DESC_TITLE | DESC_PHONE);
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_open(b, "sap", '[', false);
    for (size_t i = 0; i < 2; i++) {
        char text[NP_SAP_MAX_LEN];
        uint8_t pkt[NP_SAP_MAX_LEN];
        int len = np_sdp_build(&c[i].p, text, sizeof text);
        np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(text, len > 0 ? (size_t)len : 0),
                             .origin_ip = c[i].p.origin_ip};
        int plen = len > 0 ? np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt) : NP_ERR_INVALID;
        jb_check(b, plen > 0);
        if (plen <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_str(b, "sdp", c[i].name);
        jb_ip(b, "origin", h.origin_ip);
        jb_uint(b, "msg_id_hash", h.msg_id_hash);
        jb_bool(b, "delete", false);
        jb_uint(b, "len", (uint64_t)plen);
        jb_hex(b, "hex", pkt, (size_t)plen);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* The access points' multicast rate (added 2026-10-25): which rates, the packet at each, plans at a rate. New keys
 * only: "plans" stays as it was (6 Mbit/s), so a reader of 2026-10-07 reads the same list. */
static void plan16_rates(jb_t *b)
{
    static const unsigned rates[] = {0, 1, 5, 6, 9, 11, 12, 18, 24, 36, 48, 54, 72};
    jb_open(b, "air_rates", '[', false);
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "mbps", rates[i]);
        jb_bool(b, "ok", np_air_rate_ok(rates[i]));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    static const unsigned kbps[] = {64, 96, 128, 510, 0, 511};
    static const unsigned at[] = {0, 6, 9, 12, 18, 24, 36, 48, 54, 11};
    jb_open(b, "airtime_us_at", '[', false);
    for (size_t r = 0; r < sizeof at / sizeof at[0]; r++) {
        for (size_t k = 0; k < sizeof kbps / sizeof kbps[0]; k++) {
            jb_open(b, NULL, '{', true);
            jb_uint(b, "kbps", kbps[k]);
            jb_uint(b, "rate_mbps", at[r]);
            jb_uint(b, "us", np_airtime_packet_us_at(kbps[k], at[r]));
            jb_close(b, '}');
        }
    }
    jb_close(b, ']');
    static const struct {
        const char *name;
        np_quality_in_t in;
    } c[] = {
        {"16 from the card at 6 Mbit/s", {0, 16, true, 0, 0, 6, 0, 0}},
        {"16 from the card at 12 Mbit/s", {0, 16, true, 0, 0, 12, 0, 0}},
        {"16 from the card at 18 Mbit/s", {0, 16, true, 0, 0, 18, 0, 0}},
        {"16 from the card at 24 Mbit/s", {0, 16, true, 0, 0, 24, 0, 0}},
        {"16 from the card at 24 Mbit/s, double send off", {0, 16, false, 0, 0, 24, 0, 0}},
        {"4 by the hub at 24 Mbit/s", {4, 0, true, 0, 0, 24, 0, 0}},
        {"8 by the hub, 8 by the laptop at 0 (= 6 Mbit/s)", {8, 8, true, 0, 0, 0, 0, 0}},
        {"8 by the hub, 8 by the laptop at 12 Mbit/s", {8, 8, true, 0, 0, 12, 0, 0}},
        {"4 by the hub, 12 by the laptop at 24 Mbit/s", {4, 12, true, 0, 0, 24, 0, 0}},
        {"quality 128, 16 from the card at 9 Mbit/s", {0, 16, true, 128, 0, 9, 0, 0}},
        {"limit 250, 16 from the card at 24 Mbit/s", {0, 16, true, 0, 250, 24, 0, 0}},
        {"rate 11: invalid", {4, 0, true, 0, 0, 11, 0, 0}},
    };
    jb_open(b, "rate_plans", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_quality_t q;
        const int r = np_quality_plan(&c[i].in, &q);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "in", '{', true);
        jb_uint(b, "hub_streams", c[i].in.hub_streams);
        jb_uint(b, "laptop_streams", c[i].in.laptop_streams);
        jb_bool(b, "double_send", c[i].in.double_send);
        jb_uint(b, "quality_kbps", c[i].in.quality_kbps);
        jb_uint(b, "limit_permille", c[i].in.limit_permille);
        jb_uint(b, "air_rate_mbps", c[i].in.air_rate_mbps);
        jb_close(b, '}');
        if (r != 0) {
            jb_bool(b, "ok", false);
            jb_str(b, "error", err_name(r));
        } else {
            jb_open(b, "out", '{', true);
            jb_uint(b, "hub_kbps", q.hub_kbps);
            jb_uint(b, "laptop_kbps", q.laptop_kbps);
            jb_uint(b, "hub_step_kbps", q.hub_step_kbps);
            jb_uint(b, "laptop_step_kbps", q.laptop_step_kbps);
            jb_bool(b, "single_send", q.single_send);
            jb_bool(b, "over", q.over);
            jb_str(b, "reason", np_quality_reason_name(q.reason));
            jb_uint(b, "limit_permille", q.limit_permille);
            jb_uint(b, "airtime_step_permille", q.airtime_step_permille);
            jb_uint(b, "airtime_permille", q.airtime_permille);
            jb_close(b, '}');
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void plan16_vectors(jb_t *b)
{
    jb_open(b, "plan", '{', false);
    plan16_constants(b);
    plan16_streams(b);
    plan16_steps(b);
    plan16_plans(b);
    plan16_sdp(b);
    plan16_rates(b);
    jb_close(b, '}');
}

/* ---------------- Captions (added 2026-10-07, ADR-0026) ---------------- */

static void jb_int(jb_t *b, const char *key, int64_t v)
{
    jb_item(b, key);
    jb_printf(b, "%" PRId64, v);
}

static void cc_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "version", NP_CAPTION_VERSION);
    jb_hex(b, "list_magic", (const uint8_t *)"ACU", 3);
    jb_hex(b, "msg_magic", (const uint8_t *)"ACC", 3);
    jb_uint(b, "max_sessions", NP_CAPTION_MAX_SESSIONS);
    jb_uint(b, "session_id_base", NP_CAPTION_SESSION_ID_BASE);
    jb_uint(b, "list_max", NP_CAPTION_LIST_MAX);
    jb_uint(b, "list_hdr", NP_CAPTION_LIST_HDR);
    jb_uint(b, "cue_hdr", NP_CAPTION_CUE_HDR);
    jb_uint(b, "speaker_max", NP_CAPTION_SPEAKER_MAX);
    jb_uint(b, "line_max", NP_CAPTION_LINE_MAX);
    jb_uint(b, "label_max", NP_CAPTION_LABEL_MAX);
    jb_uint(b, "check_len", NP_CAPTION_CHECK_LEN);
    jb_uint(b, "piece_hdr", NP_CAPTION_PIECE_HDR);
    jb_uint(b, "piece_data", NP_CAPTION_PIECE_DATA);
    jb_uint(b, "piece_max_len", NP_CAPTION_PIECE_MAX_LEN);
    jb_uint(b, "pieces_max", NP_CAPTION_PIECES_MAX);
    jb_uint(b, "timeline_hdr", NP_CAPTION_TIMELINE_HDR);
    jb_uint(b, "timeline_entry", NP_CAPTION_TIMELINE_ENTRY);
    jb_uint(b, "timeline_max_len", NP_CAPTION_TIMELINE_MAX_LEN);
    jb_uint(b, "live_hdr", NP_CAPTION_LIVE_HDR);
    jb_uint(b, "live_max_len", NP_CAPTION_LIVE_MAX_LEN);
    jb_uint(b, "live_show_max_ms", NP_CAPTION_LIVE_SHOW_MAX_MS);
    jb_uint(b, "rate_one", NP_CAPTION_RATE_ONE);
    jb_uint(b, "rate_max", NP_CAPTION_RATE_MAX);
    jb_uint(b, "timeline_ms", NP_CAPTION_TIMELINE_MS);
    jb_uint(b, "repeat_ms", NP_CAPTION_REPEAT_MS);
    jb_uint(b, "sends", NP_CAPTION_SENDS);
    jb_uint(b, "stale_ms", NP_CAPTION_STALE_MS);
    jb_uint(b, "pieces_per_s", NP_CAPTION_PIECES_PER_S);
    jb_uint(b, "push_per_s", NP_CAPTION_PUSH_PER_S);
    jb_uint(b, "push_all_per_s", NP_CAPTION_PUSH_ALL_PER_S);
    jb_uint(b, "flag_approx", NP_CAPTION_FLAG_APPROX);
    jb_uint(b, "flag_stale", NP_CAPTION_FLAG_STALE);
    jb_uint(b, "flag_clear", NP_CAPTION_FLAG_CLEAR);
    jb_uint(b, "direct_flag_cc", NP_DIRECT_FLAG_CC);
    jb_uint(b, "direct_flag_cc_pieces", NP_DIRECT_FLAG_CC_PIECES);
    jb_uint(b, "direct_flag_no_audio", NP_DIRECT_FLAG_NO_AUDIO);
    struct {
        const char *key;
        const char *(*name)(uint8_t);
        uint8_t first, last; /* kinds and cue_kinds as in 2026-10-07: the ad ones are in the ad key */
    } enums[] = {{"kinds", np_caption_kind_name, 1, NP_CAPTION_KIND_LIVE},
                 {"cue_kinds", np_caption_cue_kind_name, 0, NP_CAPTION_CUE_MUSIC},
                 {"types", np_caption_type_name, 1, UINT8_MAX},   {"states", np_caption_state_name, 0, UINT8_MAX},
                 {"reasons", np_caption_reason_name, 0, UINT8_MAX}, {"errors", np_caption_error_name, 0, UINT8_MAX}};
    for (size_t e = 0; e < sizeof enums / sizeof enums[0]; e++) {
        jb_open(b, enums[e].key, '{', true);
        for (uint8_t v = enums[e].first; v <= enums[e].last && enums[e].name(v) != NULL; v++) {
            jb_uint(b, enums[e].name(v), v);
        }
        jb_close(b, '}');
    }
    jb_close(b, '}');
}

static void cc_default_sessions(jb_t *b)
{
    jb_open(b, "default_sessions", '[', false);
    for (int i = 0; i < NP_CAPTION_MAX_SESSIONS; i++) {
        uint8_t mac[6];
        np_mcast_mac(np_default_caption_sessions[i].group, mac);
        jb_open(b, NULL, '{', true);
        jb_str(b, "tag", np_default_caption_sessions[i].tag);
        jb_uint(b, "session", 1u + (unsigned)i);
        jb_uint(b, "session_id", NP_CAPTION_SESSION_ID_BASE + 1u + (unsigned)i);
        jb_ip(b, "group", np_default_caption_sessions[i].group);
        jb_uint(b, "port", np_default_caption_sessions[i].port);
        jb_hex(b, "mac", mac, sizeof mac);
        jb_close(b, '}');
    }
    jb_close(b, ']');
    enum { ALL = NP_DEFAULT_STREAM_COUNT + NP_DEFAULT_PHONE_STREAM_COUNT_ALL + NP_CAPTION_MAX_SESSIONS };
    np_mcast_stream_t pl[ALL];
    memcpy(pl, np_default_streams, sizeof np_default_streams);
    memcpy(pl + NP_DEFAULT_STREAM_COUNT, np_default_phone_streams_all, sizeof np_default_phone_streams_all);
    memcpy(pl + NP_DEFAULT_STREAM_COUNT + NP_DEFAULT_PHONE_STREAM_COUNT_ALL, np_default_caption_sessions,
           sizeof np_default_caption_sessions);
    jb_str(b, "plan_check_24", status_name(np_mcast_check_plan(pl, ALL)));
}

static void cc_crc32(jb_t *b)
{
    static const struct {
        const char *text;
        size_t n;
    } c[] = {{"", 0}, {"123456789", 9}, {"\0", 1}, {"ACC", 3}, {"The quick brown fox jumps over the lazy dog", 43}};
    jb_open(b, "crc32", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_hex(b, "hex", (const uint8_t *)c[i].text, c[i].n);
        jb_uint(b, "crc32", np_crc32((const uint8_t *)c[i].text, c[i].n));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static np_caption_cue_t cc_cue(uint32_t start, uint32_t end, uint8_t kind, const char *speaker, const char *l1,
                               const char *l2)
{
    np_caption_cue_t c = {.start_ms = start, .end_ms = end, .kind = kind, .speaker = speaker, .line1 = l1,
                          .line2 = l2};
    c.speaker_len = (uint8_t)(speaker != NULL ? strlen(speaker) : 0);
    c.line1_len = (uint8_t)(l1 != NULL ? strlen(l1) : 0);
    c.line2_len = (uint8_t)(l2 != NULL ? strlen(l2) : 0);
    return c;
}

static void cc_cue_json(jb_t *b, const np_caption_cue_t *c, bool times)
{
    jb_open(b, NULL, '{', true);
    if (times) {
        jb_uint(b, "start_ms", c->start_ms);
        jb_uint(b, "end_ms", c->end_ms);
    }
    jb_name(b, "kind", np_caption_cue_kind_name(c->kind));
    jb_strn(b, "speaker", c->speaker != NULL ? c->speaker : "", c->speaker_len);
    jb_strn(b, "line1", c->line1 != NULL ? c->line1 : "", c->line1_len);
    jb_strn(b, "line2", c->line2 != NULL ? c->line2 : "", c->line2_len);
    jb_close(b, '}');
}

/* The lists of the vectors: [0] Greek subtitles of three cues, [1] English SDH, [2] no cues, [3] 60 cues (4 pieces). */
#define CC_LISTS 4
static uint8_t cc_list_buf[CC_LISTS][4096];
static size_t cc_list_len[CC_LISTS];

static void cc_make_lists(jb_t *b)
{
    static np_caption_cue_t big[60];
    const np_caption_cue_t el[3] = {
        cc_cue(1000, 3500, NP_CAPTION_CUE_DIALOGUE, "Μαρία", "Πού πας;", "Περίμενε λίγο!"),
        cc_cue(4000, 5000, NP_CAPTION_CUE_SOUND, NULL, "[πόρτα κλείνει]", NULL),
        cc_cue(4000, 9000, NP_CAPTION_CUE_MUSIC, NULL, "♪ ήσυχη μουσική ♪", NULL),
    };
    const np_caption_cue_t en[2] = {
        cc_cue(61000, 62500, NP_CAPTION_CUE_DIALOGUE, "NARRATOR", "The forest is listening.", NULL),
        cc_cue(3599000, 3605000, NP_CAPTION_CUE_SOUND, NULL, "[thunder]", NULL),
    };
    for (unsigned i = 0; i < 60; i++) {
        big[i] = cc_cue(i * 2000u, i * 2000u + 1500u, 0, NULL, "The quick brown fox jumps over it.", "Line 2");
    }
    const np_caption_list_t hdr[CC_LISTS] = {{.lang = "ell", .kind = NP_CAPTION_KIND_SUBTITLES, .film = 7},
                                             {.lang = "eng", .kind = NP_CAPTION_KIND_SDH, .film = 7},
                                             {.lang = "ita", .kind = NP_CAPTION_KIND_SUBTITLES, .film = 4294967295u},
                                             {.lang = "eng", .kind = NP_CAPTION_KIND_SUBTITLES, .film = 8}};
    const np_caption_cue_t *cues[CC_LISTS] = {el, en, NULL, big};
    const size_t n[CC_LISTS] = {3, 2, 0, 60};
    for (int i = 0; i < CC_LISTS; i++) {
        int len = np_caption_list_build(&hdr[i], cues[i], n[i], cc_list_buf[i], sizeof cc_list_buf[i]);
        jb_check(b, len > 0);
        cc_list_len[i] = len > 0 ? (size_t)len : 0;
    }
}

static void cc_lists(jb_t *b)
{
    static const char *names[CC_LISTS] = {"Greek subtitles, three cues (speaker, two lines, a sound, music)",
                                          "English SDH, two cues", "no cues", "60 cues: 3136 bytes, 4 pieces"};
    jb_open(b, "lists", '[', false);
    for (int i = 0; i < CC_LISTS; i++) {
        np_caption_list_t info;
        jb_check(b, np_caption_list_check(cc_list_buf[i], cc_list_len[i], &info) == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[i]);
        jb_str(b, "lang", info.lang);
        jb_name(b, "kind", np_caption_kind_name(info.kind));
        jb_uint(b, "film", info.film);
        if (i != 3) { /* the 60 cues of list 3 are all the same line */
            jb_open(b, "cues", '[', true);
            size_t off = NP_CAPTION_LIST_HDR;
            np_caption_cue_t c;
            while (np_caption_cue_next(cc_list_buf[i], cc_list_len[i], &off, &c) == 1) {
                cc_cue_json(b, &c, true);
            }
            jb_close(b, ']');
        }
        jb_uint(b, "count", info.count);
        jb_uint(b, "len", info.size);
        jb_u64hex(b, "hash", info.hash);
        jb_uint(b, "pieces", info.pieces);
        jb_uint(b, "first_ms", info.first_ms);
        jb_uint(b, "last_ms", info.last_ms);
        jb_hex(b, "hex", cc_list_buf[i], cc_list_len[i]);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void cc_check_entry(jb_t *b, const char *name, const uint8_t *p, size_t n)
{
    np_caption_list_t info;
    int r = np_caption_list_check(p, n, &info);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", name);
    jb_hex(b, "hex", p, n);
    jb_bool(b, "ok", r == 0);
    jb_name(b, "error", np_caption_error_name(info.error));
    jb_uint(b, "offset", info.bad_offset);
    jb_close(b, '}');
}

static void cc_list_checks(jb_t *b)
{
    const uint8_t *g = cc_list_buf[0];
    const size_t n = cc_list_len[0];
    size_t c2 = NP_CAPTION_LIST_HDR, c3; /* where cue 2 and cue 3 of the Greek list start */
    np_caption_cue_t cue;
    jb_check(b, np_caption_cue_next(g, n, &c2, &cue) == 1);
    c3 = c2;
    jb_check(b, np_caption_cue_next(g, n, &c3, &cue) == 1);
    enum { SAME = 0, SHORT15, CUT1, EXTRA1, EMPTY };
    const struct {
        const char *name;
        size_t at; /* SIZE_MAX: no byte changed */
        uint8_t value;
        int len;
    } cases[] = {
        {"the Greek list", SIZE_MAX, 0, SAME},
        {"no cues: 16 bytes", SIZE_MAX, 0, EMPTY},
        {"15 bytes", SIZE_MAX, 0, SHORT15},
        {"magic", 0, 'X', SAME},
        {"version 2", 3, 2, SAME},
        {"lang not lowercase", 4, 'E', SAME},
        {"kind 3 (live) in a list", 7, 3, SAME},
        {"film 0", 11, 0, SAME},
        {"count 4 of 3 cues", 15, 4, SAME},
        {"count 2 of 3 cues", 15, 2, SAME},
        {"cue 3: end 9000 -> 3880, before its start 4000", c3 + 6, 0x0F, SAME},
        {"cue 3: start 4000 -> 3840, before the cue before (4000)", c3 + 3, 0x00, SAME},
        {"cue 2: kind 3", c2 + 8, 3, SAME},
        {"cue 2: speaker of 33 bytes", c2 + 9, 33, SAME},
        {"cue 2: line 1 empty", c2 + 10, 0, SAME},
        {"cue 2: a line feed in the text", c2 + 12, '\n', SAME},
        {"cue 2: a stray continuation byte", c2 + 12, 0x80, SAME},
        {"cut in the last cue", SIZE_MAX, 0, CUT1},
        {"a byte after the last cue", SIZE_MAX, 0, EXTRA1},
    };
    jb_open(b, "list_checks", '[', false);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t buf[512] = {0};
        const bool empty = cases[i].len == EMPTY;
        memcpy(buf, empty ? cc_list_buf[2] : g, empty ? cc_list_len[2] : n);
        size_t len = empty ? cc_list_len[2] : cases[i].len == SHORT15 ? 15 : cases[i].len == CUT1 ? n - 1
                     : cases[i].len == EXTRA1 ? n + 1 : n;
        if (cases[i].at != SIZE_MAX) {
            buf[cases[i].at] = cases[i].value;
        }
        cc_check_entry(b, cases[i].name, buf, len);
    }
    jb_close(b, ']');
}

static void cc_desc_json(jb_t *b, const np_caption_desc_t *d)
{
    jb_open(b, "desc", '{', true);
    jb_uint(b, "session_id", d->session_id);
    jb_uint(b, "session_version", d->session_version);
    jb_ip(b, "origin", d->origin_ip);
    jb_str(b, "label", d->label);
    jb_str(b, "lang_tag", d->lang_tag);
    jb_ip(b, "group", d->group);
    jb_uint(b, "ttl", d->ttl);
    jb_uint(b, "port", d->port);
    jb_uint(b, "direct_port", d->direct_port);
    jb_name(b, "kind", np_caption_kind_name(d->kind));
    jb_str(b, "lang", d->lang);
    jb_uint(b, "film", d->film);
    jb_u64hex(b, "hash", d->hash);
    jb_uint(b, "size", d->size);
    jb_uint(b, "pieces", d->pieces);
    jb_close(b, '}');
}

static void cc_sdp(jb_t *b)
{
    static char label64[NP_CAPTION_LABEL_MAX + 1];
    memset(label64, 'L', NP_CAPTION_LABEL_MAX);
    label64[NP_CAPTION_LABEL_MAX] = '\0';
    np_caption_list_t l0, l1;
    jb_check(b, np_caption_list_check(cc_list_buf[0], cc_list_len[0], &l0) == 0);
    jb_check(b, np_caption_list_check(cc_list_buf[1], cc_list_len[1], &l1) == 0);
    struct {
        const char *name;
        np_caption_sdp_params_t p;
    } c[5] = {
        {"the example of docs/multicast.md",
         {.session = 1, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10), .label = "Ελληνικά",
          .group = np_default_caption_sessions[0].group, .ttl = 1, .port = np_default_caption_sessions[0].port,
          .direct_port = 5000, .kind = NP_CAPTION_KIND_SUBTITLES, .lang = "ell", .film = 7,
          .hash = 0x1f2e3d4c5b6a7980ull, .size = 85320}},
        {"session 1: the Greek list of `lists`, no direct copies",
         {.session = 1, .session_version = 3, .origin_ip = NP_IPV4(192, 168, 50, 10), .label = "Ελληνικά",
          .group = np_default_caption_sessions[0].group, .ttl = 1, .port = np_default_caption_sessions[0].port,
          .kind = NP_CAPTION_KIND_SUBTITLES, .lang = "ell", .film = l0.film, .hash = l0.hash, .size = l0.size}},
        {"session 2: the English SDH list of `lists`",
         {.session = 2, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10), .label = "English SDH",
          .group = np_default_caption_sessions[1].group, .ttl = 1, .port = np_default_caption_sessions[1].port,
          .direct_port = 5000, .kind = NP_CAPTION_KIND_SDH, .lang = "eng", .film = l1.film, .hash = l1.hash,
          .size = l1.size}},
        {"session 8: live only, Portuguese (no a=lang: not in the map)",
         {.session = 8, .session_version = 2, .origin_ip = NP_IPV4(192, 168, 50, 10), .label = "Q&A PT-BR",
          .group = np_default_caption_sessions[7].group, .ttl = 1, .port = np_default_caption_sessions[7].port,
          .direct_port = 5000, .kind = NP_CAPTION_KIND_LIVE, .lang = "por"}},
        {"the largest caption SDP",
         {.session = 1, .session_version = UINT32_MAX, .origin_ip = NP_IPV4(255, 255, 255, 254), .label = label64,
          .group = NP_IPV4(239, 255, 255, 254), .ttl = 255, .port = 65534, .direct_port = 65535,
          .kind = NP_CAPTION_KIND_SUBTITLES, .lang = "ell", .film = UINT32_MAX, .hash = UINT64_MAX,
          .size = NP_CAPTION_LIST_MAX}},
    };
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < 5; i++) {
        char text[NP_SAP_MAX_LEN];
        uint8_t pkt[NP_SAP_MAX_LEN];
        np_caption_desc_t d;
        np_sdp_desc_t audio;
        int len = np_caption_sdp_build(&c[i].p, text, sizeof text);
        jb_check(b, len > 0 && np_caption_sdp_parse(text, (size_t)len, &d) == 0);
        if (len <= 0) {
            continue;
        }
        np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(text, (size_t)len), .origin_ip = c[i].p.origin_ip};
        int plen = np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt);
        jb_check(b, plen > 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "params", '{', true);
        jb_uint(b, "session", c[i].p.session);
        jb_uint(b, "session_version", c[i].p.session_version);
        jb_ip(b, "origin", c[i].p.origin_ip);
        jb_str(b, "label", c[i].p.label);
        jb_ip(b, "group", c[i].p.group);
        jb_uint(b, "ttl", c[i].p.ttl);
        jb_uint(b, "port", c[i].p.port);
        jb_uint(b, "direct_port", c[i].p.direct_port);
        jb_name(b, "kind", np_caption_kind_name(c[i].p.kind));
        jb_str(b, "lang", c[i].p.lang);
        jb_uint(b, "film", c[i].p.film);
        jb_u64hex(b, "hash", c[i].p.hash);
        jb_uint(b, "size", c[i].p.size);
        jb_close(b, '}');
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "len", (uint64_t)len);
        jb_uint(b, "sap_hash", h.msg_id_hash);
        jb_uint(b, "sap_len", (uint64_t)(plen > 0 ? plen : 0));
        jb_hex(b, "sap", pkt, plen > 0 ? (size_t)plen : 0);
        cc_desc_json(b, &d);
        jb_str(b, "np_sdp_parse", err_name(np_sdp_parse(text, (size_t)len, &audio)));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void cc_sdp_parse(jb_t *b)
{
    static const char head[] = "v=0\r\no=- 1102 4 IN IP4 192.168.50.10\r\ns=English\r\nc=IN IP4 239.255.10.18/1\r\n"
                               "t=0 0\r\n";
    static const struct {
        const char *name;
        const char *rest;
    } c[] = {
        {"LF line ends, a=lang in the media section", "a=x-cc:sdh eng 9 00000000000000ff 993 2\nm=text 5038 UDP/ACC acc\n"
                                                      "a=lang:en\n"},
        {"later tokens of a=x-cc are reserved", "a=x-cc:subtitles eng 9 00000000000000ff 993 2 x y\r\n"
                                                "m=text 5038 UDP/ACC acc\r\n"},
        {"an audio section before the caption section", "a=x-cc:subtitles eng 9 00000000000000ff 993 2\r\n"
                                                        "m=audio 5006 RTP/AVP 96\r\nm=text 5038 UDP/ACC acc\r\n"},
        {"a bad a=x-cc after a good one is ignored", "a=x-cc:subtitles eng 9 00000000000000ff 993 2\r\na=x-cc:bad\r\n"
                                                     "m=text 5038 UDP/ACC acc\r\n"},
        {"pieces that do not match the size", "a=x-cc:subtitles eng 9 00000000000000ff 993 3\r\n"
                                              "m=text 5038 UDP/ACC acc\r\n"},
        {"hash in capitals", "a=x-cc:subtitles eng 9 00000000000000FF 993 2\r\nm=text 5038 UDP/ACC acc\r\n"},
        {"an unknown kind", "a=x-cc:forced eng 9 00000000000000ff 993 2\r\nm=text 5038 UDP/ACC acc\r\n"},
        {"a two-letter language", "a=x-cc:subtitles en 9 00000000000000ff 993 2\r\nm=text 5038 UDP/ACC acc\r\n"},
        {"subtitles of film 0", "a=x-cc:subtitles eng 0 00000000000000ff 993 2\r\nm=text 5038 UDP/ACC acc\r\n"},
        {"live with a list's numbers", "a=x-cc:live eng 9 00000000000000ff 993 2\r\nm=text 5038 UDP/ACC acc\r\n"},
        {"a=x-cc in the media section only", "m=text 5038 UDP/ACC acc\r\n"
                                             "a=x-cc:subtitles eng 9 00000000000000ff 993 2\r\n"},
        {"m=text with RTP/AVP", "a=x-cc:subtitles eng 9 00000000000000ff 993 2\r\nm=text 5038 RTP/AVP 96\r\n"},
        {"m=application", "a=x-cc:subtitles eng 9 00000000000000ff 993 2\r\nm=application 5038 UDP/ACC acc\r\n"},
        {"port 0", "a=x-cc:subtitles eng 9 00000000000000ff 993 2\r\nm=text 0 UDP/ACC acc\r\n"},
    };
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char text[512];
        int len = snprintf(text, sizeof text, "%s%s", head, c[i].rest);
        np_caption_desc_t d;
        int r = np_caption_sdp_parse(text, (size_t)len, &d);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", text, (size_t)len);
        jb_bool(b, "ok", r == 0);
        if (r == 0) {
            cc_desc_json(b, &d);
        } else {
            jb_str(b, "error", err_name(r));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void cc_msg_json(jb_t *b, const np_caption_msg_t *m)
{
    jb_open(b, "msg", '{', true);
    jb_uint(b, "version", m->version);
    jb_name(b, "type", np_caption_type_name(m->type));
    jb_uint(b, "session", m->session);
    if (m->type == NP_CAPTION_PIECE) {
        jb_u64hex(b, "hash", m->hash);
        jb_uint(b, "size", m->size);
        jb_uint(b, "index", m->index);
        jb_uint(b, "count", m->count);
        jb_uint(b, "data_len", m->data_len);
    } else if (m->type == NP_CAPTION_TIMELINE) {
        jb_name(b, "state", np_caption_state_name(m->state));
        jb_uint(b, "flags", m->flags);
        jb_name(b, "reason", np_caption_reason_name(m->reason));
        jb_uint(b, "film", m->film);
        jb_uint(b, "seq", m->seq);
        jb_uint(b, "position_ms", m->position_ms);
        jb_uint(b, "rate", m->rate);
        jb_open(b, "streams", '[', true);
        for (unsigned i = 0; i < m->n; i++) {
            jb_open(b, NULL, '{', true);
            jb_uint(b, "stream", m->stream[i]);
            jb_uint(b, "rtp_ts", m->rtp_ts[i]);
            jb_close(b, '}');
        }
        jb_close(b, ']');
    } else {
        jb_uint(b, "flags", m->flags);
        jb_uint(b, "id", m->id);
        jb_uint(b, "show_ms", m->show_ms);
        jb_open(b, "cue", '[', true);
        cc_cue_json(b, &m->cue, false);
        jb_close(b, ']');
    }
    jb_close(b, '}');
}

static np_caption_msg_t cc_timeline(uint8_t state, uint8_t reason, uint8_t flags, unsigned n)
{
    np_caption_msg_t m = {.type = NP_CAPTION_TIMELINE, .session = 1, .state = state, .flags = flags, .reason = reason,
                          .n = (uint8_t)n, .film = state == NP_CAPTION_STOPPED ? 0 : 7, .seq = 0x6B8B4567u,
                          .position_ms = state == NP_CAPTION_STOPPED ? 0 : 754321u, .rate = NP_CAPTION_RATE_ONE};
    for (unsigned i = 0; i < n; i++) {
        m.stream[i] = (uint8_t)(i + 1);
        m.rtp_ts[i] = 0x9E3779B9u * (i + 1) + 312u; /* each stream's random offset; + L */
    }
    return m;
}

static void cc_messages(jb_t *b)
{
    np_caption_msg_t c[16];
    const char *names[16];
    size_t n = 0;
    const uint8_t *l3 = cc_list_buf[3];
    const size_t len3 = cc_list_len[3];
    const uint64_t h3 = np_caption_list_hash(l3, len3);
    static char piece_names[4][48];
    for (uint16_t i = 0; i < 4; i++) {
        size_t off = (size_t)i * NP_CAPTION_PIECE_DATA;
        snprintf(piece_names[i], sizeof piece_names[i], "piece %u of 4 of the 60-cue list (session 2)", i + 1u);
        names[n] = piece_names[i];
        c[n++] = (np_caption_msg_t){.type = NP_CAPTION_PIECE, .session = 2, .hash = h3, .size = (uint32_t)len3,
                                    .index = i, .count = 4, .data = l3 + off,
                                    .data_len = (uint16_t)(i < 3 ? NP_CAPTION_PIECE_DATA : len3 - off)};
    }
    names[n] = "piece 1 of 1: the Greek list (session 1)";
    c[n++] = (np_caption_msg_t){.type = NP_CAPTION_PIECE, .session = 1, .hash = np_caption_list_hash(cc_list_buf[0],
                                                                                                     cc_list_len[0]),
                                .size = (uint32_t)cc_list_len[0], .index = 0, .count = 1, .data = cc_list_buf[0],
                                .data_len = (uint16_t)cc_list_len[0]};
    names[n] = "timeline: playing, a tick, streams 1..4";
    c[n++] = cc_timeline(NP_CAPTION_PLAYING, NP_CAPTION_REASON_TICK, 0, 4);
    names[n] = "timeline: a seek, sixteen streams";
    c[n++] = cc_timeline(NP_CAPTION_PLAYING, NP_CAPTION_REASON_SEEK, 0, 16);
    names[n] = "timeline: paused";
    c[n++] = cc_timeline(NP_CAPTION_PAUSED, NP_CAPTION_REASON_PAUSE, 0, 4);
    names[n] = "timeline: playing, placed by arrival, stale, rate 25/24";
    c[n] = cc_timeline(NP_CAPTION_PLAYING, NP_CAPTION_REASON_PLAY, NP_CAPTION_FLAG_APPROX | NP_CAPTION_FLAG_STALE, 2);
    c[n++].rate = 68267; /* 65536 * 25 / 24, rounded */
    names[n] = "timeline: stopped, no streams";
    c[n++] = cc_timeline(NP_CAPTION_STOPPED, NP_CAPTION_REASON_STOP, 0, 0);
    names[n] = "live: speaker and two lines, 8 s";
    c[n++] = (np_caption_msg_t){.type = NP_CAPTION_LIVE, .session = 3, .id = 42, .show_ms = 8000,
                                .cue = cc_cue(0, 0, NP_CAPTION_CUE_DIALOGUE, "Director", "Welcome to EcoFrames!",
                                              "Καλώς ήρθατε!")};
    names[n] = "live: music, until the next";
    c[n++] = (np_caption_msg_t){.type = NP_CAPTION_LIVE, .session = 3, .id = 43,
                                .cue = cc_cue(0, 0, NP_CAPTION_CUE_MUSIC, NULL, "♪ live music ♪", NULL)};
    names[n] = "live: clear";
    c[n++] = (np_caption_msg_t){.type = NP_CAPTION_LIVE, .session = 3, .id = 44, .flags = NP_CAPTION_FLAG_CLEAR};
    jb_open(b, "messages", '[', false);
    for (size_t i = 0; i < n; i++) {
        uint8_t buf[NP_CAPTION_PIECE_MAX_LEN];
        c[i].version = NP_CAPTION_VERSION;
        int len = np_caption_msg_build(&c[i], buf, sizeof buf);
        np_caption_msg_t r;
        jb_check(b, len > 0 && np_caption_msg_parse(buf, (size_t)len, &r) == 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[i]);
        cc_msg_json(b, &c[i]);
        jb_uint(b, "len", (uint64_t)len);
        jb_hex(b, "hex", buf, (size_t)len);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void cc_parse_entry(jb_t *b, const char *name, const uint8_t *p, size_t n)
{
    np_caption_msg_t m;
    int r = np_caption_msg_parse(p, n, &m);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", name);
    jb_hex(b, "hex", p, n);
    jb_bool(b, "ok", r == 0);
    if (r == 0) {
        cc_msg_json(b, &m);
    } else {
        jb_str(b, "error", err_name(r));
    }
    jb_close(b, '}');
}

/* Rewrite the check after a change by hand. */
static void cc_recheck(uint8_t *p, size_t n)
{
    uint32_t crc = np_crc32(p, n - 4);
    p[n - 4] = (uint8_t)(crc >> 24), p[n - 3] = (uint8_t)(crc >> 16), p[n - 2] = (uint8_t)(crc >> 8);
    p[n - 1] = (uint8_t)crc;
}

static void cc_parse(jb_t *b)
{
    uint8_t t[64], l[64], s[64];
    np_caption_msg_t tl = cc_timeline(NP_CAPTION_PLAYING, NP_CAPTION_REASON_TICK, 0, 2);
    size_t tn = (size_t)np_caption_msg_build(&tl, t, sizeof t);
    np_caption_msg_t lv = {.type = NP_CAPTION_LIVE, .session = 3, .id = 9, .cue = cc_cue(0, 0, 0, NULL, "Hi", NULL)};
    size_t ln = (size_t)np_caption_msg_build(&lv, l, sizeof l);
    jb_open(b, "parse", '[', false);
    cc_parse_entry(b, "timeline: two streams", t, tn);
    cc_parse_entry(b, "live: one line", l, ln);
    struct {
        const char *name;
        const uint8_t *src;
        size_t len;
        size_t at;
        uint8_t value;
        bool recheck;
    } c[] = {
        {"a bit flipped (the check fails)", t, tn, 20, 0x01, false},
        {"the check itself changed", t, tn, tn - 1, 0x01, false},
        {"another magic", t, tn, 2, 'D', true},
        {"session 0", t, tn, 5, 0, true},
        {"session 9", t, tn, 5, 9, true},
        {"type 4", t, tn, 4, 4, true},
        {"n 3 in a message of 2 entries", t, tn, 9, 3, true},
        {"state 3", t, tn, 6, 3, true},
        {"streams not ascending", t, tn, 40, 1, true},
        {"stream 17", t, tn, 40, 17, true},
        {"flags bit 2", t, tn, 7, 4, true},
        {"rate above 8.0", t, tn, 24, 0x01, true},
        {"version 2 (read with the version-1 layout)", t, tn, 3, 2, true},
        {"reserved bytes not 0 (ignored)", t, tn, 28, 0xAA, true},
        {"live: id 0", l, ln, 11, 0, true},
        {"live: line 1 longer than the message", l, ln, 17, 3, true},
        {"live: a line feed in the text", l, ln, 20, '\n', true},
        {"live: clear with text", l, ln, 7, 1, true},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        memcpy(s, c[i].src, c[i].len);
        if (c[i].recheck) {
            s[c[i].at] = c[i].value; /* a field changed, the check made again */
            cc_recheck(s, c[i].len);
        } else {
            s[c[i].at] ^= c[i].value; /* a bit flipped on the way */
        }
        cc_parse_entry(b, c[i].name, s, c[i].len);
    }
    cc_parse_entry(b, "short", t, 9);
    jb_close(b, ']');
}

static void cc_film_ms(jb_t *b)
{
    np_caption_msg_t t = cc_timeline(NP_CAPTION_PLAYING, NP_CAPTION_REASON_TICK, 0, 4);
    const uint32_t r2 = t.rtp_ts[1];
    struct {
        const char *name;
        uint8_t state;
        uint32_t rate;
        uint8_t stream;
        uint32_t ts;
    } c[] = {
        {"at R", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 2, r2},
        {"one second later", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 2, r2 + 48000u},
        {"47 samples later: the same ms", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 2, r2 + 47u},
        {"one sample before: floor", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 2, r2 - 1u},
        {"an hour later (172800000 samples)", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 2, r2 + 172800000u},
        {"ten seconds before", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 2, r2 - 480000u},
        {"rate 25/24, one second later", NP_CAPTION_PLAYING, 68267, 2, r2 + 48000u},
        {"rate 2.0, one second later", NP_CAPTION_PLAYING, 2 * NP_CAPTION_RATE_ONE, 2, r2 + 48000u},
        {"paused: the position whatever the timestamp", NP_CAPTION_PAUSED, NP_CAPTION_RATE_ONE, 2, r2 + 999999u},
        {"stream 4", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 4, t.rtp_ts[3] + 4800u},
        {"a stream without an entry", NP_CAPTION_PLAYING, NP_CAPTION_RATE_ONE, 9, r2},
        {"stopped", NP_CAPTION_STOPPED, NP_CAPTION_RATE_ONE, 2, r2},
    };
    jb_open(b, "film_ms", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_caption_msg_t x = t;
        x.state = c[i].state;
        x.rate = c[i].rate;
        int64_t ms = 0;
        bool ok = np_caption_film_ms(&x, c[i].stream, c[i].ts, &ms);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_name(b, "state", np_caption_state_name(x.state));
        jb_uint(b, "position_ms", x.position_ms);
        jb_uint(b, "rate", x.rate);
        jb_uint(b, "stream", c[i].stream);
        jb_uint(b, "rtp_ts_of_stream", c[i].stream <= 4 ? x.rtp_ts[c[i].stream - 1] : 0);
        jb_uint(b, "ts", c[i].ts);
        jb_bool(b, "ok", ok);
        if (ok) {
            jb_int(b, "film_ms", ms);
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

typedef struct {
    jb_t *b;
} cc_session_t;

static void cc_session_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len)
{
    cc_session_t *s = ctx;
    np_direct_msg_t m;
    jb_check(s->b, np_direct_parse(msg, len, &m) == 0);
    jb_open(s->b, NULL, '{', true);
    jb_ip(s->b, "to", ip);
    jb_uint(s->b, "port", port);
    direct_msg_json(s->b, "msg", &m);
    jb_hex(s->b, "hex", msg, len);
    jb_close(s->b, '}');
}

static void cc_push_out(void *ctx, uint32_t ip, uint16_t port, uint16_t slot)
{
    cc_session_t *s = ctx;
    jb_open(s->b, NULL, '{', true);
    jb_ip(s->b, "to", ip);
    jb_uint(s->b, "port", port);
    jb_uint(s->b, "slot", slot);
    jb_close(s->b, '}');
}

static void cc_direct(jb_t *b)
{
    /* the phone and hub messages with the caption bits and byte 34 */
    const np_direct_msg_t msgs[3] = {
        {.type = NP_DIRECT_RENEW, .tag = 77, .group = NP_IPV4(239, 255, 10, 2), .port = 5006, .frames = 1,
         .cookie = 0x0123456789abcdefull, .flags = NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES, .cc = 1},
        {.type = NP_DIRECT_REQUEST, .tag = 78, .group = NP_IPV4(239, 255, 10, 2), .port = 5006, .frames = 1,
         .cookie = 0x0123456789abcdefull,
         .flags = NP_DIRECT_FLAG_ANNOUNCE | NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_NO_AUDIO, .cc = 2},
        {.type = NP_DIRECT_ACCEPTED, .tag = 77, .group = NP_IPV4(239, 255, 10, 2), .port = 5006, .frames = 1,
         .cookie = 0x0123456789abcdefull, .ssrc = 0x22, .renew_ms = NP_DIRECT_RENEW_MS,
         .expiry_ms = NP_DIRECT_EXPIRY_MS, .flags = NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES, .cc = 1},
    };
    static const char *mnames[3] = {"renew: session 1's timelines, live cues and pieces",
                                    "request: announcements, session 2's timelines and live cues, captions only",
                                    "accepted: both caption bits granted for session 1"};
    jb_open(b, "direct", '{', false);
    jb_open(b, "messages", '[', false);
    for (int i = 0; i < 3; i++) {
        uint8_t buf[NP_DIRECT_PHONE_LEN];
        np_direct_msg_t m = msgs[i];
        m.version = NP_DIRECT_VERSION;
        int len = np_direct_build(&m, buf, sizeof buf);
        jb_check(b, len > 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", mnames[i]);
        direct_msg_json(b, "msg", &m);
        jb_hex(b, "hex", buf, len > 0 ? (size_t)len : 0);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    /* a scripted hub: cc_mask 0, then sessions 1 and 2; four phones ask */
    static np_direct_sub_t subs[8];
    np_direct_hub_t h;
    cc_session_t ctx = {.b = b};
    np_direct_hub_init(&h, subs, 8, vkey, cc_session_send, &ctx);
    np_direct_hub_set_net(&h, NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0));
    np_direct_stream_t st[2] = {{.group = NP_IPV4(239, 255, 10, 1), .port = 5004, .ssrc = {0x11}},
                                {.group = NP_IPV4(239, 255, 10, 2), .port = 5006, .ssrc = {0x22}}};
    np_direct_hub_set_streams(&h, st, 2);
    h.announce = true;
    struct {
        const char *what;
        uint8_t mask; /* cc_mask before the message */
        unsigned phone;
        uint8_t flags, cc;
        uint32_t t;
    } steps[] = {
        {"cc_mask 0 (the hub of before): no caption bit granted", 0x00, 1, 0x0E, 1, 1000},
        {"sessions 1 and 2: all three bits for session 1", 0x03, 1, 0x0E, 1, 2000},
        {"timelines only, session 2", 0x03, 2, 0x02, 2, 2100},
        {"captions only, session 2, with announcements", 0x03, 3, 0x0B, 2, 2200},
        {"session 5 does not exist", 0x03, 4, 0x02, 5, 2300},
        {"pieces and no audio without the CC bit: none", 0x03, 5, 0x0C, 2, 2400},
        {"session 1 is gone: the copy is an audio copy again", 0x02, 1, 0x0E, 1, 4000},
    };
    jb_open(b, "session", '[', false);
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        const uint32_t ip = NP_IPV4(192, 168, 50, 100 + steps[i].phone);
        np_direct_msg_t m = {.version = NP_DIRECT_VERSION, .type = NP_DIRECT_REQUEST, .tag = (uint16_t)(i + 1),
                             .group = NP_IPV4(239, 255, 10, 2), .port = 5006, .frames = 1,
                             .cookie = np_direct_cookie(vkey, ip, 5006, steps[i].t / NP_DIRECT_EPOCH_MS),
                             .flags = steps[i].flags, .cc = steps[i].cc};
        uint8_t buf[NP_DIRECT_PHONE_LEN];
        np_direct_build(&m, buf, sizeof buf);
        h.cc_mask = steps[i].mask;
        jb_open(b, NULL, '{', true);
        jb_str(b, "what", steps[i].what);
        jb_uint(b, "t", steps[i].t);
        jb_uint(b, "cc_mask", steps[i].mask);
        jb_ip(b, "from", ip);
        jb_uint(b, "from_port", 5006);
        jb_hex(b, "rx", buf, sizeof buf);
        jb_open(b, "tx", '[', true);
        np_direct_hub_rx(&h, buf, sizeof buf, ip, 5006, steps[i].t);
        jb_close(b, ']');
        jb_open(b, "audio", '[', true); /* np_direct_hub_copy_audio per copy */
        for (int k = 0; k < 8; k++) {
            if (subs[k].ip != 0) {
                jb_bool(b, NULL, np_direct_hub_copy_audio(&h, &subs[k]));
            }
        }
        jb_close(b, ']');
        for (uint8_t s = 1; s <= 2; s++) {
            char key[24];
            snprintf(key, sizeof key, "push_s%u", s);
            jb_open(b, key, '[', true);
            np_direct_hub_captions(&h, s, NP_DIRECT_FLAG_CC, cc_push_out, &ctx);
            jb_close(b, ']');
            snprintf(key, sizeof key, "push_pieces_s%u", s);
            jb_open(b, key, '[', true);
            np_direct_hub_captions(&h, s, NP_DIRECT_FLAG_CC_PIECES, cc_push_out, &ctx);
            jb_close(b, ']');
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_close(b, '}');
}

static void caption_vectors(jb_t *b)
{
    jb_open(b, "captions", '{', false);
    cc_make_lists(b);
    cc_constants(b);
    cc_default_sessions(b);
    cc_crc32(b);
    cc_lists(b);
    cc_list_checks(b);
    cc_sdp(b);
    cc_sdp_parse(b);
    cc_messages(b);
    cc_parse(b);
    cc_film_ms(b);
    cc_direct(b);
    jb_close(b, '}');
}

/* ---------------- Reports from the phones (ADR-0034, added 2026-10-18) ---------------- */

static void report_json(jb_t *b, const char *key, const np_direct_report_t *r)
{
    jb_open(b, key, '{', true);
    jb_uint(b, "version", r->version);
    jb_uint(b, "tag", r->tag);
    jb_ip(b, "group", r->group);
    jb_uint(b, "port", r->port);
    jb_uint(b, "frames", r->frames);
    jb_uint(b, "report_version", r->report_version);
    jb_uint(b, "path", r->path);
    jb_uint(b, "reason", r->reason);
    jb_uint(b, "timing", r->timing);
    jb_uint(b, "clock", r->clock);
    jb_uint(b, "flags", r->flags);
    jb_uint(b, "window_ms", r->window_ms);
    jb_uint(b, "show_id", r->show_id);
    jb_uint(b, "sdp_id", r->sdp_id);
    jb_uint(b, "received", r->received);
    jb_uint(b, "lost", r->lost);
    jb_uint(b, "concealed", r->concealed);
    jb_uint(b, "late", r->late);
    jb_int(b, "behind_ms", r->behind_ms);
    jb_int(b, "output_ms", r->output_ms);
    jb_uint(b, "delay_ms", r->delay_ms);
    jb_int(b, "clock_ppm10", r->clock_ppm10);
    jb_str(b, "app", r->app);
    jb_close(b, '}');
}

static void report_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "type", NP_DIRECT_REPORT);
    jb_uint(b, "len", NP_DIRECT_REPORT_LEN);
    jb_uint(b, "report_version", NP_DIRECT_REPORT_VERSION);
    jb_uint(b, "report_ms", NP_DIRECT_REPORT_MS);
    jb_uint(b, "gap_ms", NP_DIRECT_REPORT_GAP_MS);
    jb_uint(b, "silent_ms", NP_DIRECT_REPORT_SILENT_MS);
    jb_uint(b, "forget_ms", NP_DIRECT_REPORT_FORGET_MS);
    jb_uint(b, "id_idle_ms", NP_DIRECT_REPORT_ID_IDLE_MS);
    jb_uint(b, "app_max", NP_DIRECT_REPORT_APP_MAX);
    jb_int(b, "ppm_unknown", NP_DIRECT_REPORT_PPM_UNKNOWN);
    jb_uint(b, "port_default", NP_DIRECT_PORT_DEFAULT);
    jb_open(b, "flags", '{', true);
    jb_uint(b, "captions", NP_DIRECT_REPORT_F_CAPTIONS);
    jb_uint(b, "read_aloud", NP_DIRECT_REPORT_F_READ_ALOUD);
    jb_uint(b, "last", NP_DIRECT_REPORT_F_LAST);
    jb_uint(b, "screen_off", NP_DIRECT_REPORT_F_SCREEN_OFF);
    jb_close(b, '}');
    jb_open(b, "paths", '{', true);
    for (uint8_t i = 0; np_direct_path_name(i) != NULL; i++) {
        jb_uint(b, np_direct_path_name(i), i);
    }
    jb_close(b, '}');
    jb_open(b, "reasons", '{', true);
    for (unsigned i = 0; i < 256; i++) {
        if (np_direct_reason_name((uint8_t)i) != NULL) {
            jb_uint(b, np_direct_reason_name((uint8_t)i), i);
        }
    }
    jb_close(b, '}');
    jb_open(b, "timings", '{', true);
    for (uint8_t i = 0; np_direct_timing_name(i) != NULL; i++) {
        jb_uint(b, np_direct_timing_name(i), i);
    }
    jb_close(b, '}');
    jb_open(b, "clocks", '{', true);
    for (uint8_t i = 0; np_direct_clock_name(i) != NULL; i++) {
        jb_uint(b, np_direct_clock_name(i), i);
    }
    jb_close(b, '}');
    jb_close(b, '}');
}

#define R_ID  0x5EC0A11Du
#define R_APP "1.14.0+52"

/* A phone playing EL (stream 2 of the default profile) for 10 s. */
static np_direct_report_t report_base(void)
{
    np_direct_report_t r = {.tag = 1, .group = np_default_streams[1].group, .port = np_default_streams[1].port,
                            .path = NP_DIRECT_PATH_MULTICAST, .timing = NP_DIRECT_TIMING_ON_TIME,
                            .clock = NP_DIRECT_CLOCK_OK, .window_ms = 10000, .show_id = R_ID, .sdp_id = 1002,
                            .received = 500, .output_ms = 40, .delay_ms = 428, .clock_ppm10 = 12, .app = R_APP};
    return r;
}

static size_t report_cases(np_direct_report_t *c, const char **names)
{
    size_t n = 0;
    names[n] = "direct copy, screen on, on time";
    c[n] = report_base();
    c[n].tag = 7;
    c[n].frames = 1;
    c[n].path = NP_DIRECT_PATH_DIRECT;
    c[n].received = 499;
    c[n++].lost = 1;
    names[n] = "direct copy, screen off, captions shown, 12 ms late on the Wi-Fi";
    c[n] = report_base();
    c[n].tag = 8;
    c[n].frames = 1;
    c[n].path = NP_DIRECT_PATH_DIRECT;
    c[n].flags = NP_DIRECT_REPORT_F_CAPTIONS | NP_DIRECT_REPORT_F_SCREEN_OFF;
    c[n].timing = NP_DIRECT_TIMING_LATE_WIFI;
    c[n].behind_ms = 12;
    c[n].delay_ms = 440;
    c[n].lost = 2;
    c[n].concealed = 3;
    c[n++].late = 1;
    names[n] = "multicast: the SDP offers no copy (no_offer); captions read aloud";
    c[n] = report_base();
    c[n].reason = NP_DIRECT_REASON_NO_OFFER;
    c[n++].flags = NP_DIRECT_REPORT_F_CAPTIONS | NP_DIRECT_REPORT_F_READ_ALOUD;
    names[n] = "multicast after REFUSED full";
    c[n] = report_base();
    c[n].reason = NP_DIRECT_FULL;
    c[n].received = 480;
    c[n].lost = 20;
    c[n++].concealed = 20;
    names[n] = "multicast: the copy is not arriving; plays early (P beyond the phone)";
    c[n] = report_base();
    c[n].reason = NP_DIRECT_REASON_NOT_ARRIVING;
    c[n].timing = NP_DIRECT_TIMING_EARLY;
    c[n++].behind_ms = -500;
    names[n] = "no presentation time, output latency not measured, clock not measured yet";
    c[n] = report_base();
    c[n].reason = NP_DIRECT_REASON_NO_ANSWER;
    c[n].timing = NP_DIRECT_TIMING_OFF;
    c[n].clock = NP_DIRECT_CLOCK_UNKNOWN;
    c[n].output_ms = -1;
    c[n].delay_ms = 300;
    c[n++].clock_ppm10 = NP_DIRECT_REPORT_PPM_UNKNOWN;
    names[n] = "the hub's clock is off (beyond what the phone follows)";
    c[n] = report_base();
    c[n].reason = NP_DIRECT_REASON_ASKING;
    c[n].clock = NP_DIRECT_CLOCK_OFF;
    c[n++].clock_ppm10 = -12345;
    names[n] = "the last REPORT: the phone stopped after 3.2 s more";
    c[n] = report_base();
    c[n].tag = 9;
    c[n].frames = 1;
    c[n].path = NP_DIRECT_PATH_DIRECT;
    c[n].flags = NP_DIRECT_REPORT_F_LAST;
    c[n].window_ms = 3200;
    c[n++].received = 160;
    names[n] = "the largest counts and the longest app version";
    c[n] = report_base();
    c[n].tag = 65535;
    c[n].window_ms = 65535;
    c[n].show_id = 0xFFFFFFFFu;
    c[n].sdp_id = 0xFFFFFFFFu;
    c[n].received = c[n].lost = c[n].concealed = c[n].late = 65535;
    c[n].behind_ms = 32767;
    c[n].output_ms = 1000;
    c[n].delay_ms = 2000;
    memcpy(c[n].app, "123456789012345", NP_DIRECT_REPORT_APP_MAX + 1);
    n++;
    names[n] = "no app version";
    c[n] = report_base();
    c[n++].app[0] = '\0';
    return n;
}

static void report_messages(jb_t *b)
{
    np_direct_report_t c[12];
    const char *names[12];
    size_t n = report_cases(c, names);
    jb_open(b, "messages", '[', false);
    for (size_t i = 0; i < n; i++) {
        uint8_t buf[NP_DIRECT_REPORT_LEN];
        np_direct_report_t r = c[i], back;
        int len = np_direct_report_build(&r, buf, sizeof buf);
        jb_check(b, len == NP_DIRECT_REPORT_LEN && np_direct_report_parse(buf, (size_t)len, &back) == 0);
        if (len <= 0) {
            continue;
        }
        r.version = NP_DIRECT_VERSION;
        r.report_version = NP_DIRECT_REPORT_VERSION;
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[i]);
        report_json(b, "report", &r);
        jb_uint(b, "len", (uint64_t)len);
        jb_hex(b, "hex", buf, (size_t)len);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void report_parse_entry(jb_t *b, const char *name, const uint8_t *p, size_t n)
{
    np_direct_report_t r;
    int e = np_direct_report_parse(p, n, &r);
    jb_open(b, NULL, '{', true);
    jb_str(b, "name", name);
    jb_hex(b, "hex", p, n);
    jb_bool(b, "ok", e == 0);
    if (e == 0) {
        report_json(b, "report", &r);
    } else {
        jb_str(b, "error", err_name(e));
    }
    jb_close(b, '}');
}

static void report_parse(jb_t *b)
{
    uint8_t m[80], t[80];
    np_direct_report_t r = report_base();
    jb_check(b, np_direct_report_build(&r, m, sizeof m) == NP_DIRECT_REPORT_LEN);
    for (size_t i = NP_DIRECT_REPORT_LEN; i < sizeof m; i++) {
        m[i] = (uint8_t)(0xA0 + i); /* a later version's extra fields */
    }
    jb_open(b, "parse", '[', false);
    report_parse_entry(b, "64 bytes", m, NP_DIRECT_REPORT_LEN);
    report_parse_entry(b, "with 16 more bytes (a later version's fields): read", m, sizeof m);
    report_parse_entry(b, "63 bytes: malformed", m, NP_DIRECT_REPORT_LEN - 1);
    report_parse_entry(b, "48 bytes (a REQUEST's length): malformed", m, NP_DIRECT_PHONE_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    t[3] = 2;
    report_parse_entry(b, "version 2: read with the version-1 layout (a hub drops it)", t, NP_DIRECT_REPORT_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    t[16] = 2;
    report_parse_entry(b, "report_version 2: read with the version-1 layout", t, NP_DIRECT_REPORT_LEN);
    t[16] = 0;
    report_parse_entry(b, "report_version 0: malformed", t, NP_DIRECT_REPORT_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    memset(t + 24, 0, 4);
    report_parse_entry(b, "show id 0: malformed", t, NP_DIRECT_REPORT_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    t[4] = NP_DIRECT_RENEW;
    report_parse_entry(b, "type 2: malformed (not a REPORT)", t, NP_DIRECT_REPORT_LEN);
    t[4] = NP_DIRECT_REPORT;
    t[2] = 'E';
    report_parse_entry(b, "another magic: malformed", t, NP_DIRECT_REPORT_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    memcpy(t + 48, "0123456789abcdef", 16);
    report_parse_entry(b, "app version of 16 bytes without a NUL: the first 15", t, NP_DIRECT_REPORT_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    memcpy(t + 48, "1.0\x01\xce\xbb", 6);
    report_parse_entry(b, "a control byte and UTF-8 in the app version: '?' each", t, NP_DIRECT_REPORT_LEN);
    memcpy(t, m, NP_DIRECT_REPORT_LEN);
    t[17] = 9;
    t[18] = 99;
    t[19] = 9;
    t[20] = 9;
    t[21] = 0xF0;
    t[5] = 0x77;
    t[15] = 0x77;
    report_parse_entry(b, "unknown path, reason, timing, clock and flag bits: read as they are; bytes 5 and 15 ignored",
                       t, NP_DIRECT_REPORT_LEN);
    jb_close(b, ']');

    static const struct {
        const char *name;
        int what;
    } bad[] = {{"show id 0", 0}, {"path 3", 1}, {"app version of 16 bytes", 2}, {"a line feed in the app version", 3}};
    jb_open(b, "build_errors", '[', false);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_direct_report_t x = report_base();
        if (bad[i].what == 0) {
            x.show_id = 0;
        } else if (bad[i].what == 1) {
            x.path = 3;
        } else if (bad[i].what == 2) {
            memcpy(x.app, "0123456789abcdef", 16);
        } else {
            memcpy(x.app, "1.0\n", 5);
        }
        int e = np_direct_report_build(&x, t, sizeof t);
        jb_check(b, e < 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", bad[i].name);
        jb_str(b, "error", err_name(e));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void report_sdp(jb_t *b)
{
    jb_open(b, "sdp", '[', false);
    for (int i = 0; i < 2; i++) {
        np_sdp_params_t p = default_params(1);
        p.venue_wifi = NP_VENUE_WIFI_DEFAULT;
        p.venue_name = NP_VENUE_NAME_DEFAULT;
        p.venue_url = NP_VENUE_URL_DEFAULT;
        p.direct_port = i == 0 ? (uint16_t)NP_DIRECT_PORT_DEFAULT : 0;
        p.report_port = (uint16_t)NP_DIRECT_PORT_DEFAULT;
        p.presentation_ms = 468;
        p.session_version = 2;
        char text[768];
        np_sdp_desc_t d;
        int len = np_sdp_build(&p, text, sizeof text);
        jb_check(b, len > 0 && np_sdp_parse(text, (size_t)len, &d) == 0);
        if (len <= 0) {
            continue;
        }
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", i == 0 ? "default profile EL, direct copies and reports on (port 5000)"
                                 : "direct copies off, reports on: a=x-report alone");
        sdp_params_json(b, &p);
        jb_uint(b, "report_port", p.report_port);
        jb_strn(b, "text", text, (size_t)len);
        jb_uint(b, "sap_hash", np_sap_msg_id_hash(text, (size_t)len));
        desc_json(b, &d, DESC_VENUE | DESC_DIRECT | DESC_PRESENTATION);
        jb_uint(b, "desc_report_port", d.report_port);
        jb_close(b, '}');
    }
    jb_close(b, ']');

#define HEAD  "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n"
#define MLINE "m=audio 5004 RTP/AVP 96\r\n"
    static const struct {
        const char *name, *text;
    } c[] = {
        {"session level", HEAD "a=x-report:5000\r\n" MLINE},
        {"absent: 0 (send no REPORT)", HEAD MLINE},
        {"after a=x-direct", HEAD "a=x-direct:5000\r\na=x-report:5000\r\n" MLINE},
        {"media level: ignored", HEAD MLINE "a=x-report:5000\r\n"},
        {"later tokens are reserved", HEAD "a=x-report:5000 v2 more\r\n" MLINE},
        {"a space after the colon", HEAD "a=x-report: 5002\r\n" MLINE},
        {"port 0: ignored", HEAD "a=x-report:0\r\n" MLINE},
        {"port 65536: ignored", HEAD "a=x-report:65536\r\n" MLINE},
        {"not a number: ignored", HEAD "a=x-report:50a0\r\n" MLINE},
        {"empty: ignored", HEAD "a=x-report:\r\n" MLINE},
        {"another case: ignored", HEAD "a=X-Report:5000\r\n" MLINE},
        {"a later valid line replaces an earlier one", HEAD "a=x-report:5000\r\na=x-report:6000\r\n" MLINE},
        {"an invalid later line does not", HEAD "a=x-report:5000\r\na=x-report:bad\r\n" MLINE},
        {"LF line ends", "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=x-report:5000\nm=audio 5004 RTP/AVP 96\n"},
    };
#undef HEAD
#undef MLINE
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_desc_t d;
        size_t len = strlen(c[i].text);
        int r = np_sdp_parse(c[i].text, len, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", c[i].text, len);
        jb_uint(b, "report_port", d.report_port);
        jb_uint(b, "direct_port", d.direct_port);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* The hub's report callback in the scripted sessions: one "report" entry in the step's "out". */
static void report_out(void *ctx, const np_direct_report_t *r, int stream, bool has_copy, uint32_t now_ms)
{
    jb_t *b = ctx;
    (void)now_ms;
    jb_open(b, NULL, '{', true);
    jb_str(b, "type", "report");
    jb_int(b, "stream", stream);
    jb_bool(b, "has_copy", has_copy);
    jb_uint(b, "show_id", r->show_id);
    jb_uint(b, "tag", r->tag);
    jb_close(b, '}');
}

static void report_hub_json(jb_t *b, const np_direct_hub_t *h, uint16_t table, const np_direct_stream_t *st)
{
    jb_open(b, "hub", '{', true);
    jb_hex(b, "key", vkey, sizeof vkey);
    jb_ip(b, "ip", S_HUB);
    jb_ip(b, "netmask", S_MASK);
    jb_uint(b, "table", table);
    jb_uint(b, "max_copies", h->max_copies);
    jb_bool(b, "reports", h->report != NULL);
    jb_close(b, '}');
    session_streams_json(b, st, NP_DEFAULT_STREAM_COUNT);
}

static void report_counters_json(jb_t *b, const np_direct_hub_t *h)
{
    jb_open(b, "counters", '{', true);
    jb_uint(b, "rx", h->cnt.rx);
    jb_uint(b, "rate_limited", h->cnt.rate_limited);
    jb_uint(b, "malformed", h->cnt.malformed);
    jb_uint(b, "reports", h->cnt.reports);
    jb_uint(b, "reports_dropped", h->cnt.reports_dropped);
    jb_uint(b, "accepted", h->cnt.accepted);
    jb_uint(b, "turned_off", h->cnt.turned_off);
    jb_uint(b, "copies", h->cnt.copies);
    jb_close(b, '}');
}

static void report_session(jb_t *b)
{
    np_direct_stream_t st[NP_DEFAULT_STREAM_COUNT];
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        st[i] = (np_direct_stream_t){.group = np_default_streams[i].group, .port = np_default_streams[i].port,
                                     .ssrc = {0x5A000000u + (uint32_t)i, 0x5A000100u + (uint32_t)i,
                                              0x5A000200u + (uint32_t)i}};
    }
    uint8_t rep[NP_DIRECT_REPORT_LEN];
    np_direct_report_t r = report_base();
    jb_check(b, np_direct_report_build(&r, rep, sizeof rep) == NP_DIRECT_REPORT_LEN);

    /* A hub before 2026-10-18 (no report callback): what an older hub does with a REPORT. */
    {
        static np_direct_sub_t subs[4];
        np_direct_hub_t h;
        out_log_t o = {.b = b};
        np_direct_hub_init(&h, subs, 4, vkey, session_send, &o);
        np_direct_hub_set_net(&h, S_HUB, S_MASK);
        np_direct_hub_set_streams(&h, st, NP_DEFAULT_STREAM_COUNT);
        jb_open(b, "older_hub", '{', false);
        report_hub_json(b, &h, 4, st);
        jb_open(b, "steps", '[', false);
        session_step(b, &h, ST_RAW, "A reports: malformed, no answer", 1000, S_A, 5006, NULL, rep, sizeof rep, 1, NULL,
                     0);
        jb_close(b, ']');
        report_counters_json(b, &h);
        jb_close(b, '}');
    }

    static np_direct_sub_t subs[4];
    np_direct_hub_t h;
    out_log_t o = {.b = b};
    np_direct_hub_init(&h, subs, 4, vkey, session_send, &o);
    np_direct_hub_set_net(&h, S_HUB, S_MASK);
    np_direct_hub_set_streams(&h, st, NP_DEFAULT_STREAM_COUNT);
    h.report = report_out;
    h.report_ctx = b;
    jb_open(b, "session", '{', false);
    report_hub_json(b, &h, 4, st);
    jb_open(b, "steps", '[', false);
#define RREP(what, t, ip, port, ...)                                                                               \
    do {                                                                                                           \
        np_direct_report_t r_ = report_base();                                                                     \
        __VA_ARGS__;                                                                                               \
        uint8_t raw_[NP_DIRECT_REPORT_LEN];                                                                        \
        jb_check(b, np_direct_report_build(&r_, raw_, sizeof raw_) == NP_DIRECT_REPORT_LEN);                       \
        session_step(b, &h, ST_RAW, what, t, ip, port, NULL, raw_, sizeof raw_, 1, NULL, 0);                       \
    } while (0)
#define EL .group = np_default_streams[1].group, .port = 5006
    RREP("A on the multicast reports (no_offer): handed on, stream 1, no copy, no answer", 1000, S_A, 5006,
         r_.reason = NP_DIRECT_REASON_NO_OFFER);
    {
        np_direct_msg_t m = {.version = NP_DIRECT_VERSION, .type = NP_DIRECT_REQUEST, .tag = 1, EL, .frames = 1};
        session_step(b, &h, ST_MSG, "A asks for EL: cookie", 1100, S_A, 5006, &m, NULL, 0, 1, NULL, 0);
        m.tag = 2;
        m.cookie = o.last.cookie;
        session_step(b, &h, ST_MSG, "A echoes: accepted", 1110, S_A, 5006, &m, NULL, 0, 1, NULL, 0);
    }
    RREP("A reports from the copy's socket: has_copy", 11000, S_A, 5006, r_.tag = 2, r_.path = NP_DIRECT_PATH_DIRECT,
         r_.frames = 1);
    RREP("A reports from another socket: no copy there", 11100, S_A, 5010, r_.tag = 3);
    RREP("X from another subnet: dropped, no answer", 11200, S_X, 5006, (void)0);
    RREP("B reports for a stream the hub does not send (its last REPORT): handed on as stream -1", 11300, S_B, 5020,
         r_.group = NP_IPV4(239, 255, 10, 9), r_.port = 5020, r_.flags = NP_DIRECT_REPORT_F_LAST,
         r_.show_id = 0x0B0B0B0Bu);
    {
        uint8_t v2[NP_DIRECT_REPORT_LEN];
        memcpy(v2, rep, sizeof v2);
        v2[3] = 2;
        session_step(b, &h, ST_RAW, "C sends a REPORT with version 2: dropped, no answer (never REFUSED)", 11400, S_C,
                     5008, NULL, v2, sizeof v2, 1, NULL, 0);
        session_step(b, &h, ST_RAW, "C sends 63 bytes of a REPORT: malformed, no answer", 11500, S_C, 5008, NULL, rep,
                     sizeof rep - 1, 1, NULL, 0);
    }
    session_step(b, &h, ST_OFF, "direct copies turned off: A stopped off", 12000, 0, 0, NULL, NULL, 0, 0, NULL, 0);
    RREP("A reports (multicast, off) while copies are off: handed on", 12100, S_A, 5006, r_.tag = 4,
         r_.reason = NP_DIRECT_OFF);
    session_step(b, &h, ST_RAW, "D sends 12 REPORTs in the same ms: 10 handed on, then the rate limit", 20000, S_D,
                 5006, NULL, rep, sizeof rep, 12, NULL, 0);
#undef RREP
#undef EL
    jb_close(b, ']');
    report_counters_json(b, &h);
    jb_close(b, '}');
}

static void report_vectors(jb_t *b)
{
    jb_open(b, "report", '{', false);
    report_constants(b);
    report_messages(b);
    report_parse(b);
    report_sdp(b);
    report_session(b);
    jb_close(b, '}');
}


/* ---------------- Encoder-card streams (added 2026-10-25, ADR-0035) ---------------- */

static void encsrc_names(jb_t *b, const char *key, const uint8_t *src)
{
    jb_open(b, key, '[', true);
    for (int i = 0; i < NP_MAX_STREAMS; i++) {
        jb_name(b, NULL, np_laptop_source_name(src[i]));
    }
    jb_close(b, ']');
}

#define EALL {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4}

static void encoder_vectors(jb_t *b)
{
    /* now[]: 0 off, 1 hub, 2 laptop, 3 none (quiet), 4 encoder */
    static const struct {
        const char *name;
        np_encsrc_in_t in;
    } c[] = {
        {"plan, card adopted: every stream from the card", {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, true, 0, {0}, 0, 0, false}},
        {"plan, card adopted, laptop on, K 2: K not used", {0x0F3F, 0x00FF, 0xFFFF, 2, true, true, true, 0, {0}, 0, 0, false}},
        {"plan, 8-wide card, laptop on: 9..16 the laptop's", {0xFFFF, 0x00FF, 0x00FF, 4, true, true, true, 0, {0}, 0, 0, false}},
        {"plan, no card, laptop off: today's rule (9..16 end)",
         {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, false, 0, {0}, 0, 0, false}},
        {"plan, no card, laptop on, K 4: today's rule", {0xFFFF, 0x00FF, 0xFFFF, 4, true, false, false, 0, {0}, 0, 0, false}},
        {"lost, laptop off: the hub takes 1..8, 9..16 end", {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, false, 1, EALL, 0, 0, false}},
        {"lost, laptop on but absent, K 4: the hub takes 1..8, 9..16 end",
         {0xFFFF, 0x00FF, 0xFFFF, 4, true, false, false, 1, EALL, 0, 0, false}},
        {"lost, laptop present, K 8: 1..8 hub, 9..16 laptop", {0xFFFF, 0x00FF, 0xFFFF, 8, true, true, false, 1, EALL, 0, 0, false}},
        {"lost, 8-wide card: the laptop's 9..16 kept",
         {0xFFFF, 0x00FF, 0x00FF, 0, true, false, false, 1, {4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 2, 2, 2, 2, 2, 2}, 0, 0, false}},
        {"back mid-film: idle roles only (ended 9..16, not the hub's 1..8)",
         {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, true, 2, {1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0}, 0, 0, false}},
        {"back mid-film: a quiet laptop stream is idle, a sounding one is not",
         {0xFFFF, 0x00FF, 0xFFFF, 4, true, true, true, 2, {1, 1, 1, 1, 2, 2, 2, 2, 3, 2, 3, 2, 3, 2, 3, 2}, 0, 0, false}},
        {"plan after it came back: every stream from the card",
         {0xFFFF, 0x00FF, 0xFFFF, 4, true, true, true, 0, {1, 1, 1, 1, 2, 2, 2, 2, 4, 2, 4, 2, 4, 2, 4, 2}, 0, 0, false}},
        {"moment 3: invalid", {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, true, 3, {0}, 0, 0, false}},
    };
    jb_open(b, "encoder", '{', false);
    jb_open(b, "constants", '{', false);
    jb_uint(b, "source_encoder", NP_LAPTOP_SRC_ENCODER);
    jb_open(b, "sources", '{', true);
    for (uint8_t v = 0; np_laptop_source_name(v) != NULL; v++) {
        jb_uint(b, np_laptop_source_name(v), v);
    }
    jb_close(b, '}');
    jb_open(b, "moments", '{', true);
    for (uint8_t v = 0; np_encsrc_moment_name(v) != NULL; v++) {
        jb_uint(b, np_encsrc_moment_name(v), v);
    }
    jb_close(b, '}');
    jb_close(b, '}');
    jb_open(b, "rules", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_encsrc_t o;
        const int r = np_encsrc_rule(&c[i].in, &o);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "in", '{', true);
        jb_uint(b, "sent", c[i].in.sent);
        jb_uint(b, "hub_feeds", c[i].in.hub_feeds);
        jb_uint(b, "enc_feeds", c[i].in.enc_feeds);
        jb_uint(b, "k", c[i].in.k);
        jb_bool(b, "laptop_on", c[i].in.laptop_on);
        jb_bool(b, "laptop_present", c[i].in.laptop_present);
        jb_bool(b, "encoder", c[i].in.encoder);
        jb_uint(b, "moment", c[i].in.moment);
        encsrc_names(b, "now", c[i].in.now);
        jb_close(b, '}');
        if (r != 0) {
            jb_bool(b, "ok", false);
            jb_str(b, "error", err_name(r));
        } else {
            jb_open(b, "out", '{', true);
            encsrc_names(b, "source", o.source);
            jb_uint(b, "encoder", o.encoder);
            jb_uint(b, "hub", o.hub);
            jb_uint(b, "laptop", o.laptop);
            jb_uint(b, "ended", o.ended);
            jb_uint(b, "changed", o.changed);
            jb_close(b, '}');
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
    /* The card's streams count as the laptop's in np_quality_plan (128 kbit/s auto, the same airtime). */
    static const struct {
        const char *name;
        np_quality_in_t in;
    } q[] = {
        {"16 from the card", {0, 16, true, 0, 0, 0, 0, 0}},
        {"9 from the card", {0, 9, true, 0, 0, 0, 0, 0}},
        {"8 from the card", {0, 8, true, 0, 0, 0, 0, 0}},
        {"4 from the card", {0, 4, true, 0, 0, 0, 0, 0}},
        {"the card lost: 8 by the hub", {8, 0, true, 0, 0, 0, 0, 0}},
        {"16 from the card, the guard off (limit 1000)", {0, 16, true, 0, 1000, 0, 0, 0}},
    };
    jb_open(b, "quality", '[', false);
    for (size_t i = 0; i < sizeof q / sizeof q[0]; i++) {
        np_quality_t o;
        jb_check(b, np_quality_plan(&q[i].in, &o) == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", q[i].name);
        jb_uint(b, "hub_streams", q[i].in.hub_streams);
        jb_uint(b, "card_streams", q[i].in.laptop_streams);
        jb_uint(b, "limit_permille", q[i].in.limit_permille);
        jb_uint(b, "hub_kbps", o.hub_kbps);
        jb_uint(b, "card_kbps", o.laptop_kbps);
        jb_bool(b, "single_send", o.single_send);
        jb_bool(b, "over", o.over);
        jb_uint(b, "airtime_permille", o.airtime_permille);
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_close(b, '}');
}

/* The hub's address (added 2026-10-26, docs/multicast.md "The hub's address"): np_hub_addr_fault() on the cases of
 * hub_storage's test_hub_addr_rules (the same rule for control.ini), plus every prefix length. */
static void hub_addr_vectors(jb_t *b)
{
    static const struct {
        uint32_t ip, mask, gw;
    } c[] = {
        /* usable addresses in a /24 */
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(1, 0, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(126, 255, 255, 254), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(128, 0, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(169, 253, 1, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(169, 255, 1, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(172, 16, 0, 5), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(223, 255, 255, 254), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(192, 168, 1, 254), NP_IPV4(255, 255, 255, 0), 0},
        /* refused addresses */
        {0, NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(0, 1, 2, 3), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(127, 0, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(127, 255, 255, 254), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(169, 254, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(169, 254, 9, 9), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(224, 0, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(239, 255, 255, 250), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(240, 0, 0, 1), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(255, 255, 255, 254), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(192, 168, 1, 0), NP_IPV4(255, 255, 255, 0), 0},
        {NP_IPV4(192, 168, 1, 255), NP_IPV4(255, 255, 255, 0), 0},
        /* refused masks */
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 0, 255, 0), 0},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 253), 0},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(0, 255, 255, 255), 0},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 0, 255), 0},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(128, 0, 0, 0), 0},
        /* /30, /8, /16 */
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 252), NP_IPV4(10, 0, 0, 2)},
        {NP_IPV4(10, 0, 0, 3), NP_IPV4(255, 255, 255, 252), 0},
        {NP_IPV4(10, 0, 0, 0), NP_IPV4(255, 0, 0, 0), 0},
        {NP_IPV4(10, 0, 1, 0), NP_IPV4(255, 255, 0, 0), 0},
        /* gateways */
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(192, 168, 50, 1)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(192, 168, 50, 254)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(192, 168, 50, 10)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(192, 168, 50, 0)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(192, 168, 50, 255)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(192, 168, 51, 1)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(10, 0, 0, 1)},
        {NP_IPV4(192, 168, 50, 10), NP_IPV4(255, 255, 255, 0), NP_IPV4(255, 255, 255, 255)},
        {NP_IPV4(169, 1, 1, 1), NP_IPV4(255, 0, 0, 0), NP_IPV4(169, 254, 0, 1)},
        /* the order of the checks: a refused address before a refused mask, a mask before the gateway */
        {NP_IPV4(127, 0, 0, 1), NP_IPV4(255, 0, 255, 0), NP_IPV4(1, 2, 3, 4)},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 0, 255, 0), NP_IPV4(1, 2, 3, 4)},
        {NP_IPV4(10, 0, 0, 255), NP_IPV4(255, 255, 255, 0), NP_IPV4(1, 2, 3, 4)},
    };
    jb_open(b, "hub_address", '{', false);
    jb_str(b, "about", "np_hub_addr_fault(ip, netmask, gateway): the rule of a fixed hub address (control.ini [venue] "
                       "hub_address, hub_netmask, hub_gateway; gateway 0.0.0.0 = none). fault: ok, ip, netmask, "
                       "gateway (the first rule broken, in that order; a network or broadcast address is ip's)");
    jb_open(b, "checks", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        const np_hub_addr_fault_t f = np_hub_addr_fault(c[i].ip, c[i].mask, c[i].gw);
        jb_open(b, NULL, '{', true);
        jb_ip(b, "ip", c[i].ip);
        jb_ip(b, "netmask", c[i].mask);
        jb_ip(b, "gateway", c[i].gw);
        jb_bool(b, "ok", np_hub_addr_ok(c[i].ip, c[i].mask, c[i].gw));
        jb_str(b, "fault", np_hub_addr_fault_name((uint8_t)f));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_open(b, "prefixes", '[', false); /* 10.0.0.1 with every prefix length: /8 .. /30 only */
    for (unsigned prefix = 0; prefix <= 32; prefix++) {
        const uint32_t mask = prefix == 0 ? 0u : 0xFFFFFFFFu << (32u - prefix);
        jb_open(b, NULL, '{', true);
        jb_uint(b, "prefix", prefix);
        jb_ip(b, "netmask", mask);
        jb_bool(b, "ok", np_hub_addr_ok(NP_IPV4(10, 0, 0, 1), mask, 0));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    jb_close(b, '}');
}

#undef EALL

/* ---------------- Stereo (added 2026-10-28, ADR-0036; docs/multicast.md "Stereo streams") ---------------- */

static void stereo_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "laptop_codec_opus", NP_LAPTOP_CODEC_OPUS);
    jb_uint(b, "laptop_codec_opus_stereo", NP_LAPTOP_CODEC_OPUS_STEREO);
    jb_uint(b, "toc_stereo", NP_OPUS_TOC_STEREO);
    jb_uint(b, "toc_silence_mono", NP_OPUS_TOC_SILENCE_MONO);
    jb_uint(b, "toc_silence_stereo", NP_OPUS_TOC_SILENCE_STEREO);
    jb_uint(b, "stereo_cost_x10_default", NP_STEREO_COST_X10_DEFAULT);
    jb_uint(b, "stereo_cost_x10_min", NP_STEREO_COST_X10_MIN);
    jb_uint(b, "stereo_cost_x10_max", NP_STEREO_COST_X10_MAX);
    jb_uint(b, "report_version_2", NP_DIRECT_REPORT_VERSION_2);
    jb_uint(b, "report_len_v2", NP_DIRECT_REPORT_LEN_V2);
    jb_uint(b, "report_flag_mono", NP_DIRECT_REPORT_F_MONO);
    jb_open(b, "wifi_bands", '{', true);
    for (uint8_t v = 0; np_wifi_band_name(v) != NULL; v++) {
        jb_uint(b, np_wifi_band_name(v), v);
    }
    jb_close(b, '}');
    jb_close(b, '}');
}

/* The study's EL stream mono and stereo (only the fmtp line differs), and what each reads as. */
static void stereo_sdp(jb_t *b)
{
    static const struct {
        const char *name;
        uint8_t channels;
    } c[] = {{"mono (channels 0: today's bytes)", 0}, {"mono (channels 1)", 1}, {"stereo (channels 2)", 2},
             {"channels 3: invalid", 3}};
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_params_t p = study_params();
        p.channels = c[i].channels;
        char sdp[NP_SAP_MAX_LEN];
        int n = np_sdp_build(&p, sdp, sizeof sdp);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &p);
        jb_bool(b, "ok", n > 0);
        if (n > 0) {
            np_sdp_desc_t d;
            jb_check(b, np_sdp_parse(sdp, (size_t)n, &d) == 0 && d.sprop_stereo == (c[i].channels == 2));
            jb_strn(b, "text", sdp, (size_t)n);
            jb_uint(b, "hash", np_sap_msg_id_hash(sdp, (size_t)n));
            desc_json(b, &d, DESC_STEREO);
        } else {
            jb_str(b, "error", err_name(n));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void stereo_parse(jb_t *b)
{
    static const struct {
        const char *name, *fmtp;
    } c[] = {
        {"sprop-stereo=1; cbr=1 (the hub's stereo)", "a=fmtp:96 sprop-stereo=1; cbr=1\r\n"},
        {"sprop-stereo=0; cbr=1 (the hub's mono)", "a=fmtp:96 sprop-stereo=0; cbr=1\r\n"},
        {"no fmtp: mono (RFC 7587 default)", ""},
        {"other order, no spaces", "a=fmtp:96 cbr=1;sprop-stereo=1\r\n"},
        {"spaces and tabs around parameters", "a=fmtp:96 minptime=10 ;\tsprop-stereo=1 \r\n"},
        {"another format's fmtp: not read", "a=fmtp:97 sprop-stereo=1\r\n"},
        {"stereo=1 (the receiver's wish): not read", "a=fmtp:96 stereo=1\r\n"},
        {"sprop-stereo=2: not valid", "a=fmtp:96 sprop-stereo=2\r\n"},
        {"two fmtp lines: the last says", "a=fmtp:96 sprop-stereo=1\r\na=fmtp:96 sprop-stereo=0\r\n"},
    };
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char sdp[512];
        int n = snprintf(sdp, sizeof sdp,
                         "v=0\r\no=- 1002 1 IN IP4 192.168.50.10\r\ns=Cinema EL\r\nc=IN IP4 239.255.10.2/1\r\nt=0 0\r\n"
                         "m=audio 5006 RTP/AVP 96 97\r\na=rtpmap:96 opus/48000/2\r\n%sa=ptime:20\r\n",
                         c[i].fmtp);
        np_sdp_desc_t d;
        int r = np_sdp_parse(sdp, (size_t)n, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", sdp, (size_t)n);
        jb_bool(b, "sprop_stereo", d.sprop_stereo);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* Codec 2 AUDIO messages (stream 5, the vector key) and the TOC helpers. */
static void stereo_laptop(jb_t *b)
{
    static const struct {
        const char *name;
        uint8_t codec, toc;
    } c[] = {
        {"codec 2, CELT FB 20 ms stereo: read", NP_LAPTOP_CODEC_OPUS_STEREO, NP_OPUS_TOC_SILENCE_STEREO},
        {"codec 2, CELT NB 20 ms stereo: read", NP_LAPTOP_CODEC_OPUS_STEREO, (19u << 3) | NP_OPUS_TOC_STEREO},
        {"codec 2, a mono frame: malformed", NP_LAPTOP_CODEC_OPUS_STEREO, NP_OPUS_TOC_SILENCE_MONO},
        {"codec 2, CELT 10 ms stereo: malformed", NP_LAPTOP_CODEC_OPUS_STEREO, (30u << 3) | NP_OPUS_TOC_STEREO},
        {"codec 2, two stereo frames (code 1): malformed", NP_LAPTOP_CODEC_OPUS_STEREO,
         NP_OPUS_TOC_SILENCE_STEREO | 1u},
        {"codec 1, a stereo frame: malformed (as before)", NP_LAPTOP_CODEC_OPUS, NP_OPUS_TOC_SILENCE_STEREO},
    };
    jb_open(b, "laptop", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint8_t f[160], out[NP_LAPTOP_AUDIO_HDR + sizeof f + NP_LAPTOP_TAG_LEN];
        laptop_frame(f, sizeof f, 11);
        f[0] = c[i].toc;
        np_laptop_msg_t m = {.type = NP_LAPTOP_AUDIO, .stream = 5, .codec = c[i].codec, .epoch = 7,
                             .position = 960, .seq = 1, .lookahead = 312, .payload = f, .payload_len = sizeof f};
        int n = np_laptop_build(&m, vkey, out, sizeof out);
        jb_check(b, n == (int)sizeof out);
        laptop_parse_entry(b, c[i].name, out, n > 0 ? (size_t)n : 0, vkey);
    }
    np_laptop_msg_t h = {.type = NP_LAPTOP_HELLO, .codec = NP_LAPTOP_CODEC_OPUS_STEREO, .epoch = 7, .streams = 0x30,
                         .lookahead = 312};
    memcpy(h.name, "Inclusia Player", 15);
    uint8_t hb[NP_LAPTOP_MSG_LEN];
    int hn = np_laptop_build(&h, vkey, hb, sizeof hb);
    jb_check(b, hn == NP_LAPTOP_MSG_LEN);
    laptop_parse_entry(b, "HELLO codec 2 (streams 5, 6): read; a hub without stereo answers bad_codec", hb,
                       hn > 0 ? (size_t)hn : 0, vkey);
    jb_close(b, ']');

    static const uint8_t tocs[] = {0xf8, 0xfc, 0x98, 0x9c, 0x08, 0x0c, 0x68, 0x6c, 0xf0, 0xf4, 0xf9, 0xfd};
    jb_open(b, "toc", '[', false);
    for (size_t i = 0; i < sizeof tocs; i++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "toc", tocs[i]);
        jb_uint(b, "channels", np_opus_channels(&tocs[i], 1));
        jb_uint(b, "samples_mono", np_opus_frame_samples_ch(&tocs[i], 1, 1));
        jb_uint(b, "samples_stereo", np_opus_frame_samples_ch(&tocs[i], 1, 2));
        jb_close(b, '}');
    }
    jb_close(b, ']');
    static const uint16_t kbps[] = {64, 96, 128};
    jb_open(b, "silence", '[', false);
    for (size_t i = 0; i < sizeof kbps / sizeof kbps[0]; i++) {
        for (uint8_t ch = 1; ch <= 2; ch++) {
            uint8_t s[320] = {ch == 2 ? NP_OPUS_TOC_SILENCE_STEREO : NP_OPUS_TOC_SILENCE_MONO};
            const uint16_t len = np_opus_cbr_bytes(kbps[i]);
            jb_check(b, np_opus_silence_ok(s, len, kbps[i], ch) && !np_opus_silence_ok(s, len, kbps[i], 3 - ch));
            jb_open(b, NULL, '{', true);
            jb_uint(b, "kbps", kbps[i]);
            jb_uint(b, "channels", ch);
            jb_uint(b, "toc", s[0]);
            jb_uint(b, "len", len);
            jb_close(b, '}');
        }
    }
    jb_close(b, ']');
}

/* np_quality_plan with stereo streams by the hub: the table's step for the encode units, the airtime unchanged. */
static void stereo_plans(jb_t *b)
{
    static const struct {
        const char *name;
        np_quality_in_t in;
    } c[] = {
        {"4 by the hub, none stereo", {4, 0, true, 0, 0, 0, 0, 0}},
        {"4 by the hub, 1 stereo (5 encodes)", {4, 0, true, 0, 0, 0, 1, 0}},
        {"4 by the hub, 2 stereo (6 encodes)", {4, 0, true, 0, 0, 0, 2, 0}},
        {"4 by the hub, 4 stereo (8 encodes)", {4, 0, true, 0, 0, 0, 4, 0}},
        {"4 by the hub, 2 stereo at a measured 1.5 (5 encodes)", {4, 0, true, 0, 0, 0, 2, 15}},
        {"4 by the hub, 4 stereo at 1.0 (4 encodes)", {4, 0, true, 0, 0, 0, 4, 10}},
        {"8 by the hub, 2 stereo, 8 by the laptop", {8, 8, true, 0, 0, 0, 2, 0}},
        {"quality 128 forced, 4 stereo", {4, 0, true, 128, 0, 0, 4, 0}},
        {"3 stereo of 2 by the hub: invalid", {2, 0, true, 0, 0, 0, 3, 0}},
        {"cost 0.9: invalid", {4, 0, true, 0, 0, 0, 1, 9}},
    };
    jb_open(b, "plans", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_quality_t q;
        const int r = np_quality_plan(&c[i].in, &q);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "in", '{', true);
        jb_uint(b, "hub_streams", c[i].in.hub_streams);
        jb_uint(b, "laptop_streams", c[i].in.laptop_streams);
        jb_bool(b, "double_send", c[i].in.double_send);
        jb_uint(b, "quality_kbps", c[i].in.quality_kbps);
        jb_uint(b, "hub_stereo", c[i].in.hub_stereo);
        jb_uint(b, "stereo_cost_x10", c[i].in.stereo_cost_x10);
        jb_close(b, '}');
        if (r != 0) {
            jb_bool(b, "ok", false);
            jb_str(b, "error", err_name(r));
        } else {
            jb_open(b, "out", '{', true);
            jb_uint(b, "hub_units_x10", q.hub_units_x10);
            jb_uint(b, "stereo_cost_x10", q.stereo_cost_x10);
            jb_uint(b, "hub_step_kbps", q.hub_step_kbps);
            jb_uint(b, "hub_kbps", q.hub_kbps);
            jb_uint(b, "laptop_kbps", q.laptop_kbps);
            jb_bool(b, "single_send", q.single_send);
            jb_str(b, "reason", np_quality_reason_name(q.reason));
            jb_uint(b, "airtime_permille", q.airtime_permille);
            jb_close(b, '}');
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* np_encsrc_rule with stereo streams: the sources as without, stereo_sent and as_mono. */
static void stereo_encoder(jb_t *b)
{
    static const struct {
        const char *name;
        np_encsrc_in_t in;
    } c[] = {
        {"plan, card adopted with every pair: 1, 3, 9 stereo",
         {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, true, 0, {0}, 0x0105, 0xFFFF, false}},
        {"plan, card with the pairs of 1..8 only: 9 mono",
         {0xFFFF, 0x00FF, 0xFFFF, 4, false, false, true, 0, {0}, 0x0105, 0x00FF, false}},
        {"plan, no card, laptop on with codec 2, K 4: 1, 3 mono by the hub, 9 stereo by the laptop",
         {0xFFFF, 0x00FF, 0xFFFF, 4, true, true, false, 0, {0}, 0x0105, 0, true}},
        {"lost, laptop present without codec 2: every stereo stream mono",
         {0xFFFF, 0x00FF, 0xFFFF, 8, true, true, false, 1, {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4}, 0x0105, 0xFFFF, false}},
        {"lost, laptop present with codec 2: 9 stays stereo",
         {0xFFFF, 0x00FF, 0xFFFF, 8, true, true, false, 1, {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4}, 0x0105, 0xFFFF, true}},
        {"plan, stereo streams not sent: neither", {0x00FF, 0x00FF, 0xFFFF, 0, false, false, false, 0, {0}, 0x0300,
                                                    0xFFFF, true}},
    };
    jb_open(b, "encoder", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_encsrc_t o;
        jb_check(b, np_encsrc_rule(&c[i].in, &o) == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_open(b, "in", '{', true);
        jb_uint(b, "sent", c[i].in.sent);
        jb_uint(b, "hub_feeds", c[i].in.hub_feeds);
        jb_uint(b, "enc_feeds", c[i].in.enc_feeds);
        jb_uint(b, "k", c[i].in.k);
        jb_bool(b, "laptop_on", c[i].in.laptop_on);
        jb_bool(b, "laptop_present", c[i].in.laptop_present);
        jb_bool(b, "encoder", c[i].in.encoder);
        jb_uint(b, "moment", c[i].in.moment);
        encsrc_names(b, "now", c[i].in.now);
        jb_uint(b, "stereo", c[i].in.stereo);
        jb_uint(b, "enc_stereo", c[i].in.enc_stereo);
        jb_bool(b, "laptop_stereo", c[i].in.laptop_stereo);
        jb_close(b, '}');
        jb_open(b, "out", '{', true);
        encsrc_names(b, "source", o.source);
        jb_uint(b, "encoder", o.encoder);
        jb_uint(b, "hub", o.hub);
        jb_uint(b, "laptop", o.laptop);
        jb_uint(b, "stereo_sent", o.stereo_sent);
        jb_uint(b, "as_mono", o.as_mono);
        jb_close(b, '}');
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* Version-2 REPORTs: built, read, and the band of a frequency. */
static void stereo_report(jb_t *b)
{
    static const struct {
        const char *name;
        uint8_t channels, band, flags;
    } c[] = {
        {"stereo stream, 5 GHz", 2, NP_WIFI_BAND_5G, 0},
        {"stereo stream, the Mono switch on, 2.4 GHz", 2, NP_WIFI_BAND_2G4, NP_DIRECT_REPORT_F_MONO},
        {"mono stream, 6 GHz", 1, NP_WIFI_BAND_6G, 0},
        {"not known yet, band unknown", 0, NP_WIFI_BAND_UNKNOWN, 0},
    };
    jb_open(b, "report_messages", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_direct_report_t r = report_base(), back;
        r.report_version = NP_DIRECT_REPORT_VERSION_2;
        r.channels = c[i].channels;
        r.wifi_band = c[i].band;
        r.flags = c[i].flags;
        uint8_t buf[NP_DIRECT_REPORT_LEN_V2];
        int len = np_direct_report_build(&r, buf, sizeof buf);
        jb_check(b, len == NP_DIRECT_REPORT_LEN_V2 && np_direct_report_parse(buf, (size_t)len, &back) == 0 &&
                        back.channels == r.channels && back.wifi_band == r.wifi_band);
        r.version = NP_DIRECT_VERSION;
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        report_json(b, "report", &r);
        jb_uint(b, "channels", r.channels);
        jb_str(b, "wifi_band", np_wifi_band_name(r.wifi_band));
        jb_uint(b, "len", len > 0 ? (uint64_t)len : 0);
        jb_hex(b, "hex", buf, len > 0 ? (size_t)len : 0);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    np_direct_report_t r = report_base();
    r.report_version = NP_DIRECT_REPORT_VERSION_2;
    r.channels = 2;
    r.wifi_band = NP_WIFI_BAND_2G4;
    uint8_t m[72];
    jb_check(b, np_direct_report_build(&r, m, sizeof m) == NP_DIRECT_REPORT_LEN_V2);
    m[66] = 0xAB; /* a later version's fields */
    m[67] = 0xCD;
    static const struct {
        const char *name;
        size_t len;
        uint8_t report_version;
    } p[] = {
        {"66 bytes, report_version 2: channels and band read", NP_DIRECT_REPORT_LEN_V2, 2},
        {"64 bytes (today's hub buffer): version-1 fields only", NP_DIRECT_REPORT_LEN, 2},
        {"65 bytes: version-1 fields only", NP_DIRECT_REPORT_LEN + 1, 2},
        {"68 bytes, report_version 3: the two read, the rest ignored", 68, 3},
        {"66 bytes, report_version 1: not read", NP_DIRECT_REPORT_LEN_V2, 1},
    };
    jb_open(b, "report_parse", '[', false);
    for (size_t i = 0; i < sizeof p / sizeof p[0]; i++) {
        uint8_t t[72];
        memcpy(t, m, sizeof t);
        t[16] = p[i].report_version;
        np_direct_report_t o;
        jb_check(b, np_direct_report_parse(t, p[i].len, &o) == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", p[i].name);
        jb_hex(b, "hex", t, p[i].len);
        jb_uint(b, "report_version", o.report_version);
        jb_uint(b, "channels", o.channels);
        jb_uint(b, "wifi_band", o.wifi_band);
        jb_uint(b, "received", o.received);
        jb_close(b, '}');
    }
    jb_close(b, ']');

    static const uint16_t mhz[] = {0, 2400, 2412, 2437, 2472, 2484, 2496, 4899, 4920, 5180, 5500, 5825, 5885, 5900,
                                   5901, 5924, 5925, 5935, 5955, 6415, 7115, 7125, 7126, 58320};
    jb_open(b, "wifi_band_of_mhz", '[', false);
    for (size_t i = 0; i < sizeof mhz / sizeof mhz[0]; i++) {
        jb_open(b, NULL, '{', true);
        jb_uint(b, "mhz", mhz[i]);
        jb_str(b, "band", np_wifi_band_name(np_wifi_band_of_mhz(mhz[i])));
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void stereo_vectors(jb_t *b)
{
    jb_open(b, "stereo", '{', false);
    stereo_constants(b);
    stereo_sdp(b);
    stereo_parse(b);
    stereo_laptop(b);
    stereo_plans(b);
    stereo_encoder(b);
    stereo_report(b);
    jb_close(b, '}');
}

/* ---------------- Audio description as text, the version's role (added 2026-10-29) ---------------- */

/* [0] Greek AD of three descriptions (an .ad.srt), [1] an English AD list mixed with the dialogue (deaf-blind). */
static uint8_t ad_list_buf[2][1024];
static size_t ad_list_len[2];

static void ad_make_lists(jb_t *b)
{
    const np_caption_cue_t el[3] = {
        cc_cue(2000, 5500, NP_CAPTION_CUE_DESCRIPTION, NULL, "Αυγή. Ένα ψαροκάικο βγαίνει από το λιμάνι.", NULL),
        cc_cue(9000, 12000, NP_CAPTION_CUE_DESCRIPTION, NULL, "Ο Νίκος, γύρω στα εξήντα, μαζεύει τα δίχτυα.", NULL),
        cc_cue(20000, 23500, NP_CAPTION_CUE_DESCRIPTION, NULL, "Στο βάθος, ένα δελφίνι.", "Ο Νίκος χαμογελά."),
    };
    const np_caption_cue_t en[3] = {
        cc_cue(1000, 3500, NP_CAPTION_CUE_DIALOGUE, "NICOS", "Pull, pull!", NULL),
        cc_cue(3500, 6000, NP_CAPTION_CUE_DESCRIPTION, NULL, "He hauls the net onto the deck.", NULL),
        cc_cue(6000, 7000, NP_CAPTION_CUE_SOUND, NULL, "[gulls cry]", NULL),
    };
    const np_caption_list_t hdr[2] = {{.lang = "ell", .kind = NP_CAPTION_KIND_AD, .film = 7},
                                      {.lang = "eng", .kind = NP_CAPTION_KIND_AD, .film = 7}};
    const np_caption_cue_t *cues[2] = {el, en};
    for (int i = 0; i < 2; i++) {
        int len = np_caption_list_build(&hdr[i], cues[i], 3, ad_list_buf[i], sizeof ad_list_buf[i]);
        jb_check(b, len > 0);
        ad_list_len[i] = len > 0 ? (size_t)len : 0;
    }
}

static void ad_constants(jb_t *b)
{
    jb_open(b, "constants", '{', false);
    jb_uint(b, "kind_ad", NP_CAPTION_KIND_AD);
    jb_uint(b, "cue_description", NP_CAPTION_CUE_DESCRIPTION);
    jb_uint(b, "role_max", NP_ROLE_MAX);
    jb_open(b, "kinds", '{', true);
    for (uint8_t v = 1; np_caption_kind_name(v) != NULL; v++) {
        jb_uint(b, np_caption_kind_name(v), v);
    }
    jb_close(b, '}');
    jb_open(b, "cue_kinds", '{', true);
    for (uint8_t v = 0; np_caption_cue_kind_name(v) != NULL; v++) {
        jb_uint(b, np_caption_cue_kind_name(v), v);
    }
    jb_close(b, '}');
    jb_open(b, "roles", '{', true);
    for (uint8_t v = 0; np_role_name(v) != NULL; v++) {
        jb_uint(b, np_role_name(v), v);
    }
    jb_close(b, '}');
    jb_close(b, '}');
}

static void ad_lists(jb_t *b)
{
    static const char *names[2] = {"Greek AD, three descriptions (an .ad.srt)",
                                   "English AD with the dialogue and a sound (for braille: deaf-blind)"};
    jb_open(b, "lists", '[', false);
    for (int i = 0; i < 2; i++) {
        np_caption_list_t info;
        jb_check(b, np_caption_list_check(ad_list_buf[i], ad_list_len[i], &info) == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", names[i]);
        jb_str(b, "lang", info.lang);
        jb_name(b, "kind", np_caption_kind_name(info.kind));
        jb_uint(b, "film", info.film);
        jb_open(b, "cues", '[', true);
        size_t off = NP_CAPTION_LIST_HDR;
        np_caption_cue_t c;
        while (np_caption_cue_next(ad_list_buf[i], ad_list_len[i], &off, &c) == 1) {
            cc_cue_json(b, &c, true);
        }
        jb_close(b, ']');
        jb_uint(b, "count", info.count);
        jb_uint(b, "len", info.size);
        jb_u64hex(b, "hash", info.hash);
        jb_uint(b, "pieces", info.pieces);
        jb_uint(b, "first_ms", info.first_ms);
        jb_uint(b, "last_ms", info.last_ms);
        jb_hex(b, "hex", ad_list_buf[i], ad_list_len[i]);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void ad_list_checks(jb_t *b)
{
    const struct {
        const char *name;
        const uint8_t *list;
        size_t len;
        size_t at; /* SIZE_MAX: no byte changed */
        uint8_t value;
    } cases[] = {
        {"the Greek AD list", ad_list_buf[0], ad_list_len[0], SIZE_MAX, 0},
        {"the mixed English AD list", ad_list_buf[1], ad_list_len[1], SIZE_MAX, 0},
        {"list kind 5 (unknown)", ad_list_buf[0], ad_list_len[0], 7, 5},
        {"AD list, cue 1: kind 4 (unknown)", ad_list_buf[0], ad_list_len[0], NP_CAPTION_LIST_HDR + 8, 4},
        {"AD list, cue 1: kind 0 (dialogue) is allowed", ad_list_buf[0], ad_list_len[0], NP_CAPTION_LIST_HDR + 8, 0},
        {"SDH list, cue 1: a description outside an AD list", cc_list_buf[1], cc_list_len[1],
         NP_CAPTION_LIST_HDR + 8, NP_CAPTION_CUE_DESCRIPTION},
        {"the mixed list as subtitles: its description is refused", ad_list_buf[1], ad_list_len[1], 7,
         NP_CAPTION_KIND_SUBTITLES},
    };
    jb_open(b, "list_checks", '[', false);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t buf[1024] = {0};
        memcpy(buf, cases[i].list, cases[i].len);
        if (cases[i].at != SIZE_MAX) {
            buf[cases[i].at] = cases[i].value;
        }
        cc_check_entry(b, cases[i].name, buf, cases[i].len);
    }
    jb_close(b, ']');
}

/* Session 3 "EL AD" of the Greek AD list: the SDP, its SAP and what each reader makes of it; then the piece. */
static void ad_session(jb_t *b)
{
    np_caption_list_t l;
    jb_check(b, np_caption_list_check(ad_list_buf[0], ad_list_len[0], &l) == 0);
    np_caption_sdp_params_t p = {.session = 3, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10),
                                 .label = "EL AD", .group = np_default_caption_sessions[2].group, .ttl = 1,
                                 .port = np_default_caption_sessions[2].port, .direct_port = 5000,
                                 .kind = NP_CAPTION_KIND_AD, .lang = "ell", .film = l.film, .hash = l.hash,
                                 .size = l.size};
    char text[NP_SAP_MAX_LEN];
    uint8_t pkt[NP_SAP_MAX_LEN];
    np_caption_desc_t d;
    np_sdp_desc_t audio;
    int len = np_caption_sdp_build(&p, text, sizeof text);
    jb_check(b, len > 0 && np_caption_sdp_parse(text, (size_t)len, &d) == 0);
    np_sap_header_t h = {.msg_id_hash = len > 0 ? np_sap_msg_id_hash(text, (size_t)len) : 0, .origin_ip = p.origin_ip};
    int plen = len > 0 ? np_sap_build(&h, text, (size_t)len, pkt, sizeof pkt) : 0;
    jb_check(b, plen > 0);
    jb_open(b, "session", '{', false);
    jb_str(b, "name", "session 3: the Greek AD list, label EL AD");
    jb_strn(b, "text", text, len > 0 ? (size_t)len : 0);
    jb_uint(b, "len", (uint64_t)(len > 0 ? len : 0));
    jb_uint(b, "sap_hash", h.msg_id_hash);
    jb_hex(b, "sap", pkt, plen > 0 ? (size_t)plen : 0);
    cc_desc_json(b, &d);
    jb_str(b, "np_sdp_parse", err_name(np_sdp_parse(text, (size_t)(len > 0 ? len : 0), &audio)));
    np_caption_msg_t m = {.version = NP_CAPTION_VERSION, .type = NP_CAPTION_PIECE, .session = 3, .hash = l.hash,
                          .size = l.size, .index = 0, .count = 1, .data = ad_list_buf[0],
                          .data_len = (uint16_t)ad_list_len[0]};
    uint8_t piece[NP_CAPTION_PIECE_MAX_LEN];
    int n = np_caption_msg_build(&m, piece, sizeof piece);
    jb_check(b, n > 0);
    jb_open(b, "piece", '{', true);
    cc_msg_json(b, &m);
    jb_uint(b, "len", (uint64_t)(n > 0 ? n : 0));
    jb_hex(b, "hex", piece, n > 0 ? (size_t)n : 0);
    jb_close(b, '}');
    jb_close(b, '}');
}

/* a=x-cc with the kind ad: what np_caption_sdp_parse reads (an older reader refuses every one: unknown kind). */
static void ad_sdp_parse(jb_t *b)
{
    static const char head[] = "v=0\r\no=- 1103 1 IN IP4 192.168.50.10\r\ns=EL AD\r\nc=IN IP4 239.255.10.19/1\r\n"
                               "t=0 0\r\n";
    static const struct {
        const char *name;
        const char *rest;
    } c[] = {
        {"an AD session", "a=lang:el\r\na=x-cc:ad ell 7 00000000000000ff 993 2\r\nm=text 5040 UDP/ACC acc\r\n"},
        {"AD in capitals: an unknown kind", "a=x-cc:AD ell 7 00000000000000ff 993 2\r\nm=text 5040 UDP/ACC acc\r\n"},
        {"AD of film 0", "a=x-cc:ad ell 0 00000000000000ff 993 2\r\nm=text 5040 UDP/ACC acc\r\n"},
        {"AD without a list (size 0)", "a=x-cc:ad ell 7 0000000000000000 0 0\r\nm=text 5040 UDP/ACC acc\r\n"},
    };
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char text[512];
        int len = snprintf(text, sizeof text, "%s%s", head, c[i].rest);
        np_caption_desc_t d;
        int r = np_caption_sdp_parse(text, (size_t)len, &d);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", text, (size_t)len);
        jb_bool(b, "ok", r == 0);
        if (r == 0) {
            cc_desc_json(b, &d);
        } else {
            jb_str(b, "error", err_name(r));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* The study's EL stream with a role and the film's original language; the values a sender may not write. */
static void ad_audio_sdp(jb_t *b)
{
    static const struct {
        const char *name;
        uint8_t role;
        const char *orig;
    } c[] = {
        {"AD in Greek of an English film (pairs with session 3 EL AD)", NP_ROLE_AD, "eng"},
        {"the original, Greek", NP_ROLE_ORIGINAL, "ell"},
        {"a dub, original language not known", NP_ROLE_DUB, NULL},
        {"clear dialogue (hoh)", NP_ROLE_HOH, "ell"},
        {"kids", NP_ROLE_KIDS, NULL},
        {"easy language", NP_ROLE_EASY, NULL},
        {"commentary", NP_ROLE_COMMENTARY, NULL},
        {"spoken subtitles", NP_ROLE_SPOKEN, "eng"},
        {"no role, only the original language", NP_ROLE_UNKNOWN, "eng"},
        {"role 9: invalid", NP_ROLE_MAX + 1, NULL},
        {"original language en (two letters): invalid", NP_ROLE_AD, "en"},
        {"original language Eng: invalid", NP_ROLE_AD, "Eng"},
    };
    jb_open(b, "sdp", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_params_t p = study_params();
        p.role = c[i].role;
        p.orig_lang = c[i].orig;
        char sdp[NP_SAP_MAX_LEN];
        int n = np_sdp_build(&p, sdp, sizeof sdp);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        sdp_params_json(b, &p);
        jb_bool(b, "ok", n > 0);
        if (n > 0) {
            np_sdp_desc_t d;
            jb_check(b, np_sdp_parse(sdp, (size_t)n, &d) == 0 && d.role == c[i].role);
            jb_strn(b, "text", sdp, (size_t)n);
            jb_uint(b, "hash", np_sap_msg_id_hash(sdp, (size_t)n));
            desc_json(b, &d, DESC_ROLE);
        } else {
            jb_str(b, "error", err_name(n));
        }
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

static void ad_audio_parse(jb_t *b)
{
    static const struct {
        const char *name, *session, *media;
    } c[] = {
        {"role ad, original eng", "a=x-role:ad\r\na=x-orig-lang:eng\r\n", ""},
        {"no lines: unknown, \"\"", "", ""},
        {"AD in capitals: unknown", "a=x-role:AD\r\n", ""},
        {"a role not in the list: unknown", "a=x-role:forced\r\n", ""},
        {"later tokens are reserved", "a=x-role:kids x y\r\n", ""},
        {"two lines: the last says", "a=x-role:dub\r\na=x-role:original\r\n", ""},
        {"a known role, then an unknown one: unknown", "a=x-role:ad\r\na=x-role:forced\r\n", ""},
        {"in the media section: ignored", "", "a=x-role:ad\r\na=x-orig-lang:eng\r\n"},
        {"original en (two letters): \"\"", "a=x-orig-lang:en\r\n", ""},
        {"original ENG: \"\"", "a=x-orig-lang:ENG\r\n", ""},
        {"x-role-x and x-rolex: not the line", "a=x-role-x:ad\r\na=x-rolex:ad\r\n", ""},
    };
    jb_open(b, "sdp_parse", '[', false);
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char sdp[512];
        int n = snprintf(sdp, sizeof sdp,
                         "v=0\r\no=- 1002 1 IN IP4 192.168.50.10\r\ns=Cinema AD EL\r\nc=IN IP4 239.255.10.2/1\r\n"
                         "t=0 0\r\na=lang:el\r\n%sm=audio 5006 RTP/AVP 96\r\na=rtpmap:96 opus/48000/2\r\n%s"
                         "a=ptime:20\r\n",
                         c[i].session, c[i].media);
        np_sdp_desc_t d;
        int r = np_sdp_parse(sdp, (size_t)n, &d);
        jb_check(b, r == 0);
        jb_open(b, NULL, '{', true);
        jb_str(b, "name", c[i].name);
        jb_strn(b, "text", sdp, (size_t)n);
        jb_name(b, "role", np_role_name(d.role));
        jb_str(b, "orig_lang", d.orig_lang);
        jb_close(b, '}');
    }
    jb_close(b, ']');
}

/* The largest audio SDP with every addition so far (a phone-only stereo stream, venue, copies, reports, P, title,
 * role commentary, the original language): it still fits one SAP packet. */
static void ad_largest(jb_t *b)
{
    static char name[33], info[64], wifi[NP_VENUE_WIFI_MAX + 1], vname[NP_VENUE_NAME_MAX + 1],
        url[NP_VENUE_URL_MAX + 1], title[NP_TITLE_MAX + 1];
    memset(name, 'B', 32), name[32] = '\0';
    memset(info, 'P', 63), info[63] = '\0';
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(vname, 'N', NP_VENUE_NAME_MAX), vname[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    memset(title, 'T', NP_TITLE_MAX), title[NP_TITLE_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1016, .session_version = 4294967295u, .origin_ip = NP_IPV4(255, 255, 255, 255),
                         .name = name, .info = info, .group = NP_IPV4(239, 255, 255, 254), .ttl = 255,
                         .language = "ell", .port = 65534, .payload_type = 127, .ptime_ms = 65535,
                         .venue_wifi = wifi, .venue_name = vname, .venue_url = url, .direct_port = 65535,
                         .presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS, .title = title, .phone_only = true,
                         .report_port = 65535, .channels = 2, .role = NP_ROLE_COMMENTARY, .orig_lang = "ell"};
    char sdp[NP_SAP_MAX_LEN];
    uint8_t sap[NP_SAP_MAX_LEN];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    jb_check(b, n > 0);
    np_sap_header_t h = {.msg_id_hash = n > 0 ? np_sap_msg_id_hash(sdp, (size_t)n) : 0, .origin_ip = p.origin_ip};
    int plen = n > 0 ? np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap) : 0;
    jb_check(b, plen > 0 && plen <= NP_SAP_MAX_LEN);
    jb_open(b, "largest", '{', true);
    jb_uint(b, "len", (uint64_t)(n > 0 ? n : 0));
    jb_uint(b, "sap_len", (uint64_t)(plen > 0 ? plen : 0));
    jb_close(b, '}');
}

static void ad_vectors(jb_t *b)
{
    jb_open(b, "ad", '{', false);
    ad_make_lists(b);
    ad_constants(b);
    ad_lists(b);
    ad_list_checks(b);
    ad_session(b);
    ad_sdp_parse(b);
    jb_open(b, "audio", '{', false);
    ad_audio_sdp(b);
    ad_audio_parse(b);
    ad_largest(b);
    jb_close(b, '}');
    jb_close(b, '}');
}

char *np_vectors_json(size_t *len)
{
    jb_t b = {0};
    jb_open(&b, NULL, '{', false);
    jb_str(&b, "about", "net_proto byte vectors (multicast-wire-format contract, docs/multicast.md \"Byte vectors\"). "
                        "Written from the C implementation by common/components/net_proto/vectors/regen.ps1; "
                        "do not edit by hand. Bytes are lowercase hex, addresses dotted quads, text UTF-8.");
    jb_uint(&b, "version", 1);
    rtp_header_vectors(&b);
    rtp_parse_vectors(&b);
    rtp_seq_newer_vectors(&b);
    rtp_stream_vector(&b);
    sdp_vectors(&b);
    sap_vectors(&b);
    plan_vectors(&b);
    sdp_parse_vectors(&b);
    venue_vectors(&b);
    direct_vectors(&b);
    presentation_vectors(&b);
    title_vectors(&b);
    phone_vectors(&b);
    laptop_vectors(&b);
    plan16_vectors(&b);
    caption_vectors(&b);
    report_vectors(&b);
    encoder_vectors(&b);
    hub_addr_vectors(&b);
    stereo_vectors(&b);
    ad_vectors(&b); /* additions go at the end */
    jb_close(&b, '}');
    jb_raw(&b, "\n", 1);
    if (b.bad || b.depth != 0) {
        free(b.p);
        return NULL;
    }
    if (len != NULL) {
        *len = b.len;
    }
    return b.p;
}
