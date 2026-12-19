/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Direct copies to each phone (ADR-0014): messages, cookie, source check, Opus frame combining and the
 * hub's table. Rules in docs/multicast.md "Direct copies to each phone". */
#include "net_proto.h"

#include <string.h>

#include "np_internal.h"

static const uint8_t magic[3] = {0x41, 0x43, 0x44}; /* "ACD" */

static bool phone_type(uint8_t t)
{
    return t >= NP_DIRECT_REQUEST && t <= NP_DIRECT_STOP;
}

static bool hub_type(uint8_t t)
{
    return t >= NP_DIRECT_COOKIE && t <= NP_DIRECT_STOPPED;
}

static void put_be64(uint8_t *p, uint64_t v)
{
    np_put_be32(p, (uint32_t)(v >> 32));
    np_put_be32(p + 4, (uint32_t)v);
}

static uint64_t get_be64(const uint8_t *p)
{
    return ((uint64_t)np_get_be32(p) << 32) | np_get_be32(p + 4);
}

/* ---------------- messages ---------------- */

int np_direct_build(const np_direct_msg_t *m, uint8_t *out, size_t cap)
{
    if (m == NULL || out == NULL) {
        return NP_ERR_INVALID;
    }
    size_t len = phone_type(m->type) ? NP_DIRECT_PHONE_LEN : hub_type(m->type) ? NP_DIRECT_HUB_LEN : 0;
    if (len == 0) {
        return NP_ERR_INVALID;
    }
    if (cap < len) {
        return NP_ERR_NOSPACE;
    }
    memset(out, 0, len);
    memcpy(out, magic, sizeof magic);
    out[3] = NP_DIRECT_VERSION;
    out[4] = m->type;
    out[5] = m->code;
    np_put_be16(&out[6], m->tag);
    np_put_be32(&out[8], m->group);
    np_put_be16(&out[12], m->port);
    out[14] = m->frames;
    out[15] = m->flags;
    put_be64(&out[16], m->cookie);
    out[34] = m->cc; /* added 2026-10-07 (ADR-0026): reserved 0 before */
    if (hub_type(m->type)) {
        np_put_be32(&out[24], m->ssrc);
        np_put_be16(&out[28], m->renew_ms);
        np_put_be16(&out[30], m->expiry_ms);
        np_put_be16(&out[32], m->retry_ms);
    }
    return (int)len;
}

int np_direct_parse(const uint8_t *in, size_t len, np_direct_msg_t *m)
{
    if (m == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(m, 0, sizeof *m);
    if (in == NULL || len < 5 || memcmp(in, magic, sizeof magic) != 0) {
        return NP_ERR_MALFORMED;
    }
    uint8_t type = in[4];
    size_t need = phone_type(type) ? NP_DIRECT_PHONE_LEN : hub_type(type) ? NP_DIRECT_HUB_LEN : 0;
    if (need == 0 || len < need) {
        return NP_ERR_MALFORMED;
    }
    m->version = in[3];
    m->type = type;
    m->code = in[5];
    m->tag = np_get_be16(&in[6]);
    m->group = np_get_be32(&in[8]);
    m->port = np_get_be16(&in[12]);
    m->frames = in[14];
    m->flags = in[15];
    m->cookie = get_be64(&in[16]);
    m->cc = in[34];
    if (hub_type(type)) {
        m->ssrc = np_get_be32(&in[24]);
        m->renew_ms = np_get_be16(&in[28]);
        m->expiry_ms = np_get_be16(&in[30]);
        m->retry_ms = np_get_be16(&in[32]);
    }
    return 0;
}

const char *np_direct_type_name(uint8_t type)
{
    switch (type) {
        case NP_DIRECT_REQUEST:
            return "request";
        case NP_DIRECT_RENEW:
            return "renew";
        case NP_DIRECT_STOP:
            return "stop";
        case NP_DIRECT_REPORT:
            return "report";
        case NP_DIRECT_COOKIE:
            return "cookie";
        case NP_DIRECT_ACCEPTED:
            return "accepted";
        case NP_DIRECT_REFUSED:
            return "refused";
        case NP_DIRECT_STOPPED:
            return "stopped";
        default:
            return NULL;
    }
}

const char *np_direct_code_name(uint8_t code)
{
    static const char *const names[] = {"none",    "full",       "not_local", "unknown_stream", "off",
                                        "version", "on_request", "expired",   "replaced"};
    return code < sizeof names / sizeof names[0] ? names[code] : NULL;
}

/* ---------------- REPORT (ADR-0034) ---------------- */

static bool report_app_ok(const char *s)
{
    size_t n = 0;
    for (; s[n] != '\0'; n++) {
        if (n >= NP_DIRECT_REPORT_APP_MAX || (uint8_t)s[n] < 0x20u || (uint8_t)s[n] > 0x7Eu) {
            return false;
        }
    }
    return true;
}

int np_direct_report_build(const np_direct_report_t *r, uint8_t *out, size_t cap)
{
    if (r == NULL || out == NULL || r->show_id == 0 || r->path > NP_DIRECT_PATH_DIRECT || !report_app_ok(r->app) ||
        r->report_version > NP_DIRECT_REPORT_VERSION_2) {
        return NP_ERR_INVALID;
    }
    /* version 2 (2026-10-28, ADR-0036): channels and wifi_band after the 64 bytes; 0 or 1: version 1 as before */
    const bool v2 = r->report_version == NP_DIRECT_REPORT_VERSION_2;
    if (v2 && (r->channels > 2 || r->wifi_band > NP_WIFI_BAND_6G)) {
        return NP_ERR_INVALID;
    }
    const size_t len = v2 ? NP_DIRECT_REPORT_LEN_V2 : NP_DIRECT_REPORT_LEN;
    if (cap < len) {
        return NP_ERR_NOSPACE;
    }
    memset(out, 0, len);
    memcpy(out, magic, sizeof magic);
    out[3] = NP_DIRECT_VERSION;
    out[4] = NP_DIRECT_REPORT;
    np_put_be16(&out[6], r->tag);
    np_put_be32(&out[8], r->group);
    np_put_be16(&out[12], r->port);
    out[14] = r->frames;
    out[16] = v2 ? NP_DIRECT_REPORT_VERSION_2 : NP_DIRECT_REPORT_VERSION;
    out[17] = r->path;
    out[18] = r->reason;
    out[19] = r->timing;
    out[20] = r->clock;
    out[21] = r->flags;
    np_put_be16(&out[22], r->window_ms);
    np_put_be32(&out[24], r->show_id);
    np_put_be32(&out[28], r->sdp_id);
    np_put_be16(&out[32], r->received);
    np_put_be16(&out[34], r->lost);
    np_put_be16(&out[36], r->concealed);
    np_put_be16(&out[38], r->late);
    np_put_be16(&out[40], (uint16_t)r->behind_ms);
    np_put_be16(&out[42], (uint16_t)r->output_ms);
    np_put_be16(&out[44], r->delay_ms);
    np_put_be16(&out[46], (uint16_t)r->clock_ppm10);
    memcpy(&out[48], r->app, strlen(r->app)); /* NUL-padded to byte 63 */
    if (v2) {
        out[64] = r->channels;
        out[65] = r->wifi_band;
    }
    return (int)len;
}

int np_direct_report_parse(const uint8_t *in, size_t len, np_direct_report_t *r)
{
    if (r == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(r, 0, sizeof *r);
    if (in == NULL || len < NP_DIRECT_REPORT_LEN || memcmp(in, magic, sizeof magic) != 0 || in[4] != NP_DIRECT_REPORT ||
        in[16] == 0 || np_get_be32(&in[24]) == 0) {
        return NP_ERR_MALFORMED;
    }
    r->version = in[3];
    r->tag = np_get_be16(&in[6]);
    r->group = np_get_be32(&in[8]);
    r->port = np_get_be16(&in[12]);
    r->frames = in[14];
    r->report_version = in[16];
    r->path = in[17];
    r->reason = in[18];
    r->timing = in[19];
    r->clock = in[20];
    r->flags = in[21];
    r->window_ms = np_get_be16(&in[22]);
    r->show_id = np_get_be32(&in[24]);
    r->sdp_id = np_get_be32(&in[28]);
    r->received = np_get_be16(&in[32]);
    r->lost = np_get_be16(&in[34]);
    r->concealed = np_get_be16(&in[36]);
    r->late = np_get_be16(&in[38]);
    r->behind_ms = (int16_t)np_get_be16(&in[40]);
    r->output_ms = (int16_t)np_get_be16(&in[42]);
    r->delay_ms = np_get_be16(&in[44]);
    r->clock_ppm10 = (int16_t)np_get_be16(&in[46]);
    for (size_t i = 0; i < NP_DIRECT_REPORT_APP_MAX && in[48 + i] != 0; i++) {
        uint8_t c = in[48 + i];
        r->app[i] = (char)(c >= 0x20u && c <= 0x7Eu ? c : '?');
    }
    if (r->report_version >= NP_DIRECT_REPORT_VERSION_2 && len >= NP_DIRECT_REPORT_LEN_V2) {
        r->channels = in[64];
        r->wifi_band = in[65];
    }
    return 0;
}

uint8_t np_wifi_band_of_mhz(unsigned mhz)
{
    if (mhz >= 2401u && mhz <= 2495u) {
        return NP_WIFI_BAND_2G4;
    }
    if (mhz >= 4900u && mhz <= 5900u) {
        return NP_WIFI_BAND_5G;
    }
    if (mhz >= 5925u && mhz <= 7125u) {
        return NP_WIFI_BAND_6G;
    }
    return NP_WIFI_BAND_UNKNOWN;
}

const char *np_wifi_band_name(uint8_t band)
{
    static const char *const names[] = {"unknown", "2.4ghz", "5ghz", "6ghz"};
    return band < sizeof names / sizeof names[0] ? names[band] : NULL;
}

const char *np_direct_reason_name(uint8_t reason)
{
    static const char *const own[] = {"no_offer", "app_off", "asking", "not_arriving", "no_answer"};
    if (reason >= NP_DIRECT_REASON_NO_OFFER) {
        unsigned i = reason - NP_DIRECT_REASON_NO_OFFER;
        return i < sizeof own / sizeof own[0] ? own[i] : NULL;
    }
    return np_direct_code_name(reason);
}

const char *np_direct_path_name(uint8_t path)
{
    static const char *const names[] = {"none", "multicast", "direct"};
    return path < sizeof names / sizeof names[0] ? names[path] : NULL;
}

const char *np_direct_timing_name(uint8_t timing)
{
    static const char *const names[] = {"off", "on_time", "late_wifi", "late_output", "measuring", "early"};
    return timing < sizeof names / sizeof names[0] ? names[timing] : NULL;
}

const char *np_direct_clock_name(uint8_t clock)
{
    static const char *const names[] = {"unknown", "ok", "off"};
    return clock < sizeof names / sizeof names[0] ? names[clock] : NULL;
}

/* ---------------- SipHash-2-4 and the cookie ---------------- */

static uint64_t get_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) {
        v = (v << 8) | p[i];
    }
    return v;
}

static uint64_t rotl(uint64_t x, int b)
{
    return (x << b) | (x >> (64 - b));
}

#define SIPROUND                                                                                                   \
    do {                                                                                                           \
        v0 += v1;                                                                                                  \
        v1 = rotl(v1, 13);                                                                                         \
        v1 ^= v0;                                                                                                  \
        v0 = rotl(v0, 32);                                                                                         \
        v2 += v3;                                                                                                  \
        v3 = rotl(v3, 16);                                                                                         \
        v3 ^= v2;                                                                                                  \
        v0 += v3;                                                                                                  \
        v3 = rotl(v3, 21);                                                                                         \
        v3 ^= v0;                                                                                                  \
        v2 += v1;                                                                                                  \
        v1 = rotl(v1, 17);                                                                                         \
        v1 ^= v2;                                                                                                  \
        v2 = rotl(v2, 32);                                                                                         \
    } while (0)

uint64_t np_siphash24(const uint8_t key[16], const uint8_t *m, size_t n)
{
    uint64_t k0 = get_le64(key), k1 = get_le64(key + 8);
    uint64_t v0 = 0x736f6d6570736575ull ^ k0;
    uint64_t v1 = 0x646f72616e646f6dull ^ k1;
    uint64_t v2 = 0x6c7967656e657261ull ^ k0;
    uint64_t v3 = 0x7465646279746573ull ^ k1;
    size_t full = n - n % 8;
    for (size_t i = 0; i < full; i += 8) {
        uint64_t mi = get_le64(m + i);
        v3 ^= mi;
        SIPROUND;
        SIPROUND;
        v0 ^= mi;
    }
    uint64_t b = (uint64_t)n << 56;
    for (size_t j = 0; j < n % 8; j++) {
        b |= (uint64_t)m[full + j] << (8 * j);
    }
    v3 ^= b;
    SIPROUND;
    SIPROUND;
    v0 ^= b;
    v2 ^= 0xff;
    SIPROUND;
    SIPROUND;
    SIPROUND;
    SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}

uint64_t np_direct_cookie(const uint8_t key[16], uint32_t ip, uint16_t port, uint32_t epoch)
{
    uint8_t msg[10];
    np_put_be32(msg, ip);
    np_put_be16(msg + 4, port);
    np_put_be32(msg + 6, epoch);
    uint64_t c = np_siphash24(key, msg, sizeof msg);
    return c != 0 ? c : 1;
}

bool np_direct_source_ok(uint32_t src_ip, uint16_t src_port, uint32_t hub_ip, uint32_t netmask)
{
    if (src_port == 0 || netmask == 0 || hub_ip == 0 || src_ip == 0 || src_ip == hub_ip) {
        return false;
    }
    if ((src_ip >> 24) == 127u || src_ip >= 0xE0000000u) {
        return false; /* loopback, multicast, class E, limited broadcast */
    }
    if ((src_ip & netmask) != (hub_ip & netmask)) {
        return false;
    }
    uint32_t host = src_ip & ~netmask;
    return ~netmask < 3u || (host != 0 && host != ~netmask); /* /31 and /32 have no network/broadcast address */
}

/* ---------------- Opus frames -> one packet (RFC 6716 3.2) ---------------- */

/* Frame duration of a TOC configuration in 0.1 ms. */
static unsigned opus_frame_tenth_ms(uint8_t toc)
{
    unsigned config = toc >> 3;
    if (config < 12) {
        static const unsigned silk[4] = {100, 200, 400, 600};
        return silk[config & 3u];
    }
    if (config < 16) {
        return (config & 1u) ? 200 : 100;
    }
    static const unsigned celt[4] = {25, 50, 100, 200};
    return celt[config & 3u];
}

int np_opus_combine(const uint8_t *const frames[], const uint16_t lens[], size_t n, uint8_t *out, size_t cap)
{
    if (frames == NULL || lens == NULL || out == NULL || n == 0 || n > NP_DIRECT_MAX_FRAMES) {
        return NP_ERR_INVALID;
    }
    uint8_t toc = frames[0] != NULL ? frames[0][0] : 0;
    bool equal = true;
    size_t data = 0;
    for (size_t i = 0; i < n; i++) {
        if (frames[i] == NULL || lens[i] < 1 || lens[i] > 1276 || (frames[i][0] & 0x03u) != 0 ||
            (frames[i][0] & 0xFCu) != (toc & 0xFCu)) {
            return NP_ERR_INVALID; /* not a single-frame packet, or another configuration / stereo bit */
        }
        equal = equal && lens[i] == lens[0];
        data += lens[i] - 1u;
    }
    if (opus_frame_tenth_ms(toc) * n > 1200u) {
        return NP_ERR_INVALID;
    }
    if (n == 1) {
        if (cap < lens[0]) {
            return NP_ERR_NOSPACE;
        }
        memcpy(out, frames[0], lens[0]);
        return lens[0];
    }
    size_t o = 0;
    uint8_t hdr[2 + 2 * NP_DIRECT_MAX_FRAMES];
    if (n == 2 && equal) {
        hdr[o++] = (uint8_t)((toc & 0xFCu) | 1u); /* code 1: two frames of equal size */
    } else {
        hdr[o++] = (uint8_t)((toc & 0xFCu) | 3u); /* code 3: M frames, CBR or VBR, no padding */
        hdr[o++] = (uint8_t)((equal ? 0x00u : 0x80u) | n);
        for (size_t i = 0; !equal && i + 1 < n; i++) {
            unsigned l = lens[i] - 1u;
            if (l < 252u) {
                hdr[o++] = (uint8_t)l;
            } else {
                hdr[o++] = (uint8_t)(252u + (l & 3u));
                hdr[o++] = (uint8_t)((l - (252u + (l & 3u))) >> 2);
            }
        }
    }
    if (cap < o + data) {
        return NP_ERR_NOSPACE;
    }
    memcpy(out, hdr, o);
    for (size_t i = 0; i < n; i++) {
        memcpy(out + o, frames[i] + 1, lens[i] - 1u);
        o += lens[i] - 1u;
    }
    return (int)o;
}

/* ---------------- the hub's table ---------------- */

static void hub_send(np_direct_hub_t *h, uint32_t ip, uint16_t port, const np_direct_msg_t *m)
{
    uint8_t buf[NP_DIRECT_HUB_LEN];
    int n = np_direct_build(m, buf, sizeof buf);
    if (n > 0 && h->send != NULL) {
        h->send(h->send_ctx, ip, port, buf, (size_t)n);
    }
}

/* An answer to req: its tag, group and port echoed. */
static np_direct_msg_t answer_to(const np_direct_msg_t *req, uint8_t type, uint8_t code)
{
    np_direct_msg_t a = {
        .type = type, .code = code, .tag = req->tag, .group = req->group, .port = req->port};
    return a;
}

static void refuse(np_direct_hub_t *h, uint32_t ip, uint16_t port, const np_direct_msg_t *req, uint8_t code,
                   uint32_t *counter)
{
    np_direct_msg_t a = answer_to(req, NP_DIRECT_REFUSED, code);
    if (code == NP_DIRECT_FULL) {
        a.retry_ms = NP_DIRECT_RETRY_FULL_MS;
    }
    (*counter)++;
    hub_send(h, ip, port, &a);
}

/* Remove slot i; notify = send STOPPED code to the phone (tag 0). */
static void remove_sub(np_direct_hub_t *h, uint16_t i, uint8_t code, bool notify)
{
    np_direct_sub_t *s = &h->subs[i];
    if (notify) {
        np_direct_msg_t a = {.type = NP_DIRECT_STOPPED, .code = code, .cookie = s->cookie};
        if (s->stream < h->n_streams) {
            a.group = h->streams[s->stream].group;
            a.port = h->streams[s->stream].port;
        }
        hub_send(h, s->ip, s->port, &a);
    }
    if (s->stream < NP_DIRECT_MAX_STREAMS && h->cnt.per_stream[s->stream] > 0) {
        h->cnt.per_stream[s->stream]--;
    }
    h->cnt.copies--;
    memset(s, 0, sizeof *s);
}

void np_direct_hub_init(np_direct_hub_t *h, np_direct_sub_t *subs, uint16_t cap, const uint8_t key[16],
                        np_direct_send_fn send, void *ctx)
{
    memset(h, 0, sizeof *h);
    memset(subs, 0, (size_t)cap * sizeof *subs);
    h->subs = subs;
    h->cap = cap;
    h->max_copies = cap;
    h->per_address = 1;
    h->frames_max = 1;
    h->on = true;
    memcpy(h->key, key, sizeof h->key);
    h->send = send;
    h->send_ctx = ctx;
}

void np_direct_hub_set_net(np_direct_hub_t *h, uint32_t hub_ip, uint32_t netmask)
{
    h->hub_ip = hub_ip;
    h->netmask = netmask;
}

static int find_stream(const np_direct_stream_t *streams, uint8_t n, uint32_t group, uint16_t port)
{
    for (uint8_t i = 0; i < n; i++) {
        if (streams[i].group == group && streams[i].port == port) {
            return i;
        }
    }
    return -1;
}

void np_direct_hub_set_streams(np_direct_hub_t *h, const np_direct_stream_t *streams, uint8_t n)
{
    if (n > NP_DIRECT_MAX_STREAMS) {
        n = NP_DIRECT_MAX_STREAMS;
    }
    for (uint16_t i = 0; i < h->cap; i++) {
        np_direct_sub_t *s = &h->subs[i];
        if (s->ip == 0) {
            continue;
        }
        int ns = s->stream < h->n_streams
                     ? find_stream(streams, n, h->streams[s->stream].group, h->streams[s->stream].port)
                     : -1;
        if (ns < 0) {
            h->cnt.stream_gone++;
            remove_sub(h, i, NP_DIRECT_UNKNOWN_STREAM, true);
        } else {
            s->stream = (uint8_t)ns;
        }
    }
    memset(h->streams, 0, sizeof h->streams);
    memcpy(h->streams, streams, (size_t)n * sizeof *streams);
    h->n_streams = n;
    memset(h->cnt.per_stream, 0, sizeof h->cnt.per_stream);
    for (uint16_t i = 0; i < h->cap; i++) {
        if (h->subs[i].ip != 0) {
            h->cnt.per_stream[h->subs[i].stream]++;
        }
    }
}

void np_direct_hub_set_on(np_direct_hub_t *h, bool on)
{
    if (!on) {
        for (uint16_t i = 0; i < h->cap; i++) {
            if (h->subs[i].ip != 0) {
                h->cnt.turned_off++;
                remove_sub(h, i, NP_DIRECT_OFF, true);
            }
        }
    }
    h->on = on;
}

void np_direct_hub_tick(np_direct_hub_t *h, uint32_t now_ms)
{
    for (uint16_t i = 0; i < h->cap; i++) {
        if (h->subs[i].ip != 0 && now_ms - h->subs[i].last_ms >= NP_DIRECT_EXPIRY_MS) {
            h->cnt.expired++;
            remove_sub(h, i, NP_DIRECT_EXPIRED, true);
        }
    }
}

/* Token bucket in milli-messages: rate per s, burst messages. */
static bool bucket_take(uint32_t *tokens, uint32_t *ms, uint32_t now, uint32_t rate, uint32_t burst)
{
    uint64_t t = *tokens + (uint64_t)(now - *ms) * rate;
    *ms = now;
    if (t > burst * 1000ull) {
        t = burst * 1000ull;
    }
    if (t < 1000u) {
        *tokens = (uint32_t)t;
        return false;
    }
    *tokens = (uint32_t)(t - 1000u);
    return true;
}

static bool cookie_valid(const np_direct_hub_t *h, const np_direct_sub_t *sub, uint32_t ip, uint16_t port,
                         uint64_t cookie, uint32_t now_ms)
{
    if (cookie == 0) {
        return false;
    }
    if (sub != NULL && sub->cookie == cookie) {
        return true;
    }
    uint32_t epoch = now_ms / NP_DIRECT_EPOCH_MS;
    return cookie == np_direct_cookie(h->key, ip, port, epoch) || cookie == np_direct_cookie(h->key, ip, port, epoch - 1u);
}

/* The caption bits granted to a copy (ADR-0026): NP_DIRECT_FLAG_CC with _CC_PIECES / _NO_AUDIO as asked, when it asked
 * a caption session that exists (cc_mask); else 0. */
static uint8_t cc_granted(const np_direct_hub_t *h, const np_direct_sub_t *s)
{
    if (!(s->cc_flags & NP_DIRECT_FLAG_CC) || s->cc < 1 || s->cc > NP_CAPTION_MAX_SESSIONS ||
        !((h->cc_mask >> (s->cc - 1)) & 1u)) {
        return 0;
    }
    return s->cc_flags;
}

/* A REPORT (after the rate limits): never answered, whatever it holds; it starts, renews or stops no copy. Taken
 * also while direct copies are off. */
static void hub_report(np_direct_hub_t *h, const uint8_t *in, size_t len, uint32_t src_ip, uint16_t src_port,
                       uint32_t now_ms)
{
    np_direct_report_t r;
    if (np_direct_report_parse(in, len, &r) != 0) {
        h->cnt.malformed++;
        return;
    }
    if (r.version != NP_DIRECT_VERSION || !np_direct_source_ok(src_ip, src_port, h->hub_ip, h->netmask)) {
        h->cnt.reports_dropped++;
        return;
    }
    bool has_copy = false;
    for (uint16_t i = 0; i < h->cap && !has_copy; i++) {
        has_copy = h->subs[i].ip == src_ip && h->subs[i].port == src_port;
    }
    h->cnt.reports++;
    h->report(h->report_ctx, &r, find_stream(h->streams, h->n_streams, r.group, r.port), has_copy, now_ms);
}

void np_direct_hub_rx(np_direct_hub_t *h, const uint8_t *in, size_t len, uint32_t src_ip, uint16_t src_port,
                      uint32_t now_ms)
{
    h->cnt.rx++;
    uint32_t rate_source = h->rate_source != 0 ? h->rate_source : NP_DIRECT_RATE_SOURCE;
    uint32_t burst_source = h->burst_source != 0 ? h->burst_source : NP_DIRECT_BURST_SOURCE;
    if (!h->clock_started) {
        h->clock_started = true;
        h->all_tokens = NP_DIRECT_BURST_ALL * 1000u;
        h->all_ms = now_ms;
        for (int i = 0; i < NP_DIRECT_BUCKETS; i++) {
            h->bucket[i].tokens = burst_source * 1000u;
            h->bucket[i].ms = now_ms;
        }
    }
    /* 1-2: the address's bucket first, so one flooding address does not use up everyone's rate */
    uint32_t b = (uint32_t)(src_ip * 2654435761u) >> 24;
    if (!bucket_take(&h->bucket[b].tokens, &h->bucket[b].ms, now_ms, rate_source, burst_source) ||
        !bucket_take(&h->all_tokens, &h->all_ms, now_ms, NP_DIRECT_RATE_ALL, NP_DIRECT_BURST_ALL)) {
        h->cnt.rate_limited++;
        return;
    }
    if (h->report != NULL && in != NULL && len >= 5 && in[4] == NP_DIRECT_REPORT) {
        hub_report(h, in, len, src_ip, src_port, now_ms); /* ADR-0034; without the callback: malformed, as before */
        return;
    }
    np_direct_msg_t m;
    if (np_direct_parse(in, len, &m) != 0 || !phone_type(m.type)) { /* 3 */
        h->cnt.malformed++;
        return;
    }
    if (m.version != NP_DIRECT_VERSION) { /* 4 */
        refuse(h, src_ip, src_port, &m, NP_DIRECT_BAD_VERSION, &h->cnt.refused_version);
        return;
    }
    if (!h->on) { /* 5 */
        refuse(h, src_ip, src_port, &m, NP_DIRECT_OFF, &h->cnt.refused_off);
        return;
    }
    if (!np_direct_source_ok(src_ip, src_port, h->hub_ip, h->netmask)) { /* 6 */
        refuse(h, src_ip, src_port, &m, NP_DIRECT_NOT_LOCAL, &h->cnt.refused_not_local);
        return;
    }
    int si = -1;
    for (uint16_t i = 0; i < h->cap; i++) {
        if (h->subs[i].ip == src_ip && h->subs[i].port == src_port) {
            si = i;
            break;
        }
    }
    np_direct_sub_t *sub = si >= 0 ? &h->subs[si] : NULL;
    bool cookie_ok = cookie_valid(h, sub, src_ip, src_port, m.cookie, now_ms);

    if (m.type == NP_DIRECT_STOP) { /* 7 */
        if (!cookie_ok) {
            h->cnt.bad_cookie++;
            return;
        }
        if (sub != NULL) {
            remove_sub(h, (uint16_t)si, NP_DIRECT_ON_REQUEST, false);
        }
        h->cnt.stopped++;
        np_direct_msg_t a = answer_to(&m, NP_DIRECT_STOPPED, NP_DIRECT_ON_REQUEST);
        a.cookie = m.cookie;
        hub_send(h, src_ip, src_port, &a);
        return;
    }
    int st = find_stream(h->streams, h->n_streams, m.group, m.port);
    if (st < 0) { /* 8 */
        refuse(h, src_ip, src_port, &m, NP_DIRECT_UNKNOWN_STREAM, &h->cnt.refused_unknown);
        return;
    }
    if (!cookie_ok) { /* 9 */
        np_direct_msg_t a = answer_to(&m, NP_DIRECT_COOKIE, NP_DIRECT_CODE_NONE);
        a.cookie = np_direct_cookie(h->key, src_ip, src_port, now_ms / NP_DIRECT_EPOCH_MS);
        h->cnt.cookies++;
        hub_send(h, src_ip, src_port, &a);
        return;
    }
    uint8_t frames = m.frames == 0 ? 1 : m.frames > NP_DIRECT_MAX_FRAMES ? NP_DIRECT_MAX_FRAMES : m.frames;
    uint8_t fmax = h->frames_max < 1 ? 1 : h->frames_max > NP_DIRECT_MAX_FRAMES ? NP_DIRECT_MAX_FRAMES : h->frames_max;
    if (frames > fmax) {
        frames = fmax;
    }
    if (sub == NULL) {
        uint8_t per = h->per_address < 1 ? 1 : h->per_address;
        for (;;) { /* 11: one copy per address (per_address): the oldest one of this address stops */
            unsigned n = 0;
            int oldest = -1;
            for (uint16_t i = 0; i < h->cap; i++) {
                if (h->subs[i].ip == src_ip) {
                    n++;
                    if (oldest < 0 || now_ms - h->subs[i].start_ms > now_ms - h->subs[oldest].start_ms) {
                        oldest = i;
                    }
                }
            }
            if (n < per) {
                break;
            }
            h->cnt.replaced++;
            remove_sub(h, (uint16_t)oldest, NP_DIRECT_REPLACED, true);
        }
        for (uint16_t i = 0; h->cnt.copies < h->max_copies && i < h->cap; i++) {
            if (h->subs[i].ip == 0) {
                si = i;
                break;
            }
        }
        if (si < 0) { /* 12 */
            refuse(h, src_ip, src_port, &m, NP_DIRECT_FULL, &h->cnt.refused_full);
            return;
        }
        sub = &h->subs[si]; /* 13 */
        sub->ip = src_ip;
        sub->port = src_port;
        sub->stream = (uint8_t)st;
        sub->frames = frames;
        sub->start_ms = now_ms;
        h->cnt.copies++;
        h->cnt.per_stream[st]++;
        if (h->cnt.copies > h->cnt.peak) {
            h->cnt.peak = h->cnt.copies;
        }
        h->cnt.accepted++;
    } else if (sub->stream != st || sub->frames != frames) { /* 10 */
        h->cnt.per_stream[sub->stream]--;
        h->cnt.per_stream[st]++;
        sub->stream = (uint8_t)st;
        sub->frames = frames;
        h->cnt.switched++;
    } else {
        h->cnt.renewed++;
    }
    sub->tag = m.tag;
    sub->cookie = m.cookie;
    sub->last_ms = now_ms;
    sub->flags = m.flags & NP_DIRECT_FLAG_ANNOUNCE; /* as in the latest REQUEST / RENEW */
    sub->cc_flags = m.flags & (NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES | NP_DIRECT_FLAG_NO_AUDIO);
    sub->cc = (m.flags & NP_DIRECT_FLAG_CC) ? m.cc : 0;
    np_direct_msg_t a = answer_to(&m, NP_DIRECT_ACCEPTED, NP_DIRECT_CODE_NONE);
    a.frames = frames;
    a.cookie = sub->cookie;
    a.ssrc = h->streams[st].ssrc[frames - 1];
    a.renew_ms = NP_DIRECT_RENEW_MS;
    a.expiry_ms = NP_DIRECT_EXPIRY_MS;
    a.flags = (uint8_t)((h->announce ? sub->flags : 0) | cc_granted(h, sub)); /* "this copy gets the announcements" */
    a.cc = cc_granted(h, sub) ? sub->cc : 0;
    hub_send(h, src_ip, src_port, &a);
}

unsigned np_direct_hub_announce(const np_direct_hub_t *h, uint32_t cycle, uint32_t period, np_direct_announce_fn fn,
                                void *ctx)
{
    if (h == NULL || !h->on || !h->announce || period == 0 || fn == NULL) {
        return 0;
    }
    unsigned n = 0;
    for (uint32_t i = cycle % period; i < h->cap; i += period) {
        const np_direct_sub_t *s = &h->subs[i];
        if (s->ip != 0 && (s->flags & NP_DIRECT_FLAG_ANNOUNCE) && s->stream < h->n_streams) {
            fn(ctx, s->ip, s->port, s->stream);
            n++;
        }
    }
    return n;
}

unsigned np_direct_hub_captions(const np_direct_hub_t *h, uint8_t session, uint8_t need, np_direct_cc_fn fn,
                                void *ctx)
{
    if (h == NULL || !h->on || fn == NULL) {
        return 0;
    }
    need |= NP_DIRECT_FLAG_CC;
    unsigned n = 0;
    for (uint16_t i = 0; i < h->cap; i++) {
        const np_direct_sub_t *s = &h->subs[i];
        if (s->ip != 0 && s->cc == session && (cc_granted(h, s) & need) == need) {
            fn(ctx, s->ip, s->port, i);
            n++;
        }
    }
    return n;
}

bool np_direct_hub_copy_audio(const np_direct_hub_t *h, const np_direct_sub_t *sub)
{
    return h == NULL || sub == NULL || !(cc_granted(h, sub) & NP_DIRECT_FLAG_NO_AUDIO);
}
