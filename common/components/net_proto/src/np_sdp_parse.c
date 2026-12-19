/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* np_sdp_parse(): the SDP fields a receiver needs (RFC 4566); rules in docs/multicast.md. */
#include "net_proto.h"

#include <stddef.h>
#include <string.h>

enum { SEC_SESSION, SEC_AUDIO, SEC_OTHER };

/* Next space/tab-separated token of [*p, end); returns its length (0 at the end). */
static size_t next_tok(const char **p, const char *end, const char **tok)
{
    while (*p < end && (**p == ' ' || **p == '\t')) {
        (*p)++;
    }
    *tok = *p;
    while (*p < end && **p != ' ' && **p != '\t') {
        (*p)++;
    }
    return (size_t)(*p - *tok);
}

static bool tok_eq(const char *tok, size_t n, const char *lit)
{
    return n == strlen(lit) && memcmp(tok, lit, n) == 0;
}

/* All-digit unsigned decimal; false if empty, not digits, or above UINT64_MAX. */
static bool tok_u64(const char *tok, size_t n, uint64_t *out)
{
    if (n == 0 || n > 20) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (tok[i] < '0' || tok[i] > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(tok[i] - '0');
        if (v > (UINT64_MAX - d) / 10u) {
            return false;
        }
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

static bool tok_ipv4(const char *tok, size_t n, uint32_t *out)
{
    char buf[16];
    if (n == 0 || n >= sizeof buf) {
        return false;
    }
    memcpy(buf, tok, n);
    buf[n] = '\0';
    return np_ipv4_parse(buf, out);
}

/* Copy as a NUL-terminated string of at most cap - 1 bytes, not cutting a UTF-8 character. */
static void copy_text(char *dst, size_t cap, const char *src, size_t len)
{
    if (len >= cap) {
        len = cap - 1;
        while (len > 0 && ((unsigned char)src[len] & 0xC0u) == 0x80u) {
            len--; /* src[len] continues a character that does not fit: drop it with its lead byte */
        }
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* "IN IP4 <addr>[/<ttl>[/<n>]]" and nothing after it. ttl == NULL (o=): a '/' suffix is ignored. */
static bool parse_in_ip4(const char *p, const char *end, uint32_t *ip, uint8_t *ttl)
{
    const char *t;
    size_t n = next_tok(&p, end, &t);
    if (!tok_eq(t, n, "IN")) {
        return false;
    }
    n = next_tok(&p, end, &t);
    if (!tok_eq(t, n, "IP4")) {
        return false;
    }
    n = next_tok(&p, end, &t);
    const char *slash = memchr(t, '/', n);
    if (!tok_ipv4(t, slash != NULL ? (size_t)(slash - t) : n, ip)) {
        return false;
    }
    if (ttl != NULL) {
        *ttl = 0;
        if (slash != NULL) {
            const char *s0 = slash + 1;
            const char *s1 = memchr(s0, '/', (size_t)(t + n - s0));
            uint64_t v;
            if (s1 == NULL) {
                s1 = t + n;
            }
            if (!tok_u64(s0, (size_t)(s1 - s0), &v) || v > 255u) {
                return false;
            }
            *ttl = (uint8_t)v;
        }
    }
    return next_tok(&p, end, &t) == 0;
}

/* "o=<username> <sess-id> <sess-version> IN IP4 <address>" */
static bool parse_origin_fields(const char *p, const char *end, uint64_t *id, uint64_t *version, uint32_t *ip)
{
    const char *t;
    if (next_tok(&p, end, &t) == 0) {
        return false;
    }
    size_t n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, id)) {
        return false;
    }
    n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, version)) {
        return false;
    }
    return parse_in_ip4(p, end, ip, NULL);
}

static bool parse_origin(const char *p, const char *end, np_sdp_desc_t *out)
{
    return parse_origin_fields(p, end, &out->session_id, &out->session_version, &out->origin_ip);
}

/* "m=<media> <port>[/<n>] <proto> <fmt> ...": returns the new section, or -1 if malformed. */
static int parse_media(const char *p, const char *end, np_sdp_desc_t *out)
{
    const char *t;
    size_t n = next_tok(&p, end, &t);
    if (!tok_eq(t, n, "audio")) {
        return SEC_OTHER;
    }
    uint64_t port, fmt;
    n = next_tok(&p, end, &t);
    const char *slash = memchr(t, '/', n);
    if (!tok_u64(t, slash != NULL ? (size_t)(slash - t) : n, &port) || port == 0 || port > 65535u) {
        return -1;
    }
    n = next_tok(&p, end, &t);
    if (!tok_eq(t, n, "RTP/AVP")) {
        return SEC_OTHER; /* RTP/SAVP, udp, ...: not ours */
    }
    n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, &fmt) || fmt > 127u) {
        return -1;
    }
    out->port = (uint16_t)port;
    out->payload_type = (uint8_t)fmt;
    return SEC_AUDIO;
}

/* "a=rtpmap:<pt> <encoding>/<clock>[/<channels>]" for the audio format; a bad value is ignored. */
static void parse_rtpmap(const char *p, const char *end, np_sdp_desc_t *out)
{
    const char *t;
    uint64_t pt, clock, ch = 1;
    size_t n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, &pt) || pt != out->payload_type) {
        return;
    }
    n = next_tok(&p, end, &t);
    const char *s1 = memchr(t, '/', n);
    if (s1 == NULL || s1 == t) {
        return;
    }
    const char *c0 = s1 + 1;
    const char *s2 = memchr(c0, '/', (size_t)(t + n - c0));
    if (!tok_u64(c0, (size_t)((s2 != NULL ? s2 : t + n) - c0), &clock) || clock > UINT32_MAX) {
        return;
    }
    if (s2 != NULL && (!tok_u64(s2 + 1, (size_t)(t + n - s2 - 1), &ch) || ch == 0 || ch > 255u)) {
        return;
    }
    copy_text(out->encoding, sizeof out->encoding, t, (size_t)(s1 - t));
    out->clock_hz = (uint32_t)clock;
    out->channels = (uint8_t)ch;
}

/* "a=fmtp:<pt> <param>[;<param>...]" for the audio format (added 2026-10-28, ADR-0036): sprop-stereo=0|1 (RFC 7587);
 * parameters are split at ';' with spaces or tabs around them; any other parameter or value is ignored. */
static void parse_fmtp(const char *p, const char *end, np_sdp_desc_t *out)
{
    const char *t;
    uint64_t pt;
    size_t n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, &pt) || pt != out->payload_type) {
        return;
    }
    while (p < end) {
        const char *semi = memchr(p, ';', (size_t)(end - p));
        const char *pe = semi != NULL ? semi : end;
        while (p < pe && (*p == ' ' || *p == '\t')) {
            p++;
        }
        const char *q = pe;
        while (q > p && (q[-1] == ' ' || q[-1] == '\t')) {
            q--;
        }
        if (tok_eq(p, (size_t)(q - p), "sprop-stereo=1")) {
            out->sprop_stereo = true;
        } else if (tok_eq(p, (size_t)(q - p), "sprop-stereo=0")) {
            out->sprop_stereo = false;
        }
        p = semi != NULL ? semi + 1 : end;
    }
}

static bool has_prefix(const char *v, size_t vn, const char *lit, size_t *skip)
{
    size_t n = strlen(lit);
    *skip = n;
    return vn >= n && memcmp(v, lit, n) == 0;
}

/* Session-level "a=x-venue-...:<value>" (ADR-0012): a value np_venue_ok refuses is ignored, never cut. */
static bool parse_venue(const char *v, size_t vn, np_sdp_desc_t *out)
{
    static const struct {
        const char *prefix;
        np_venue_field_t field;
        size_t off, cap;
    } attrs[] = {
        {"x-venue-wifi:", NP_VENUE_WIFI, offsetof(np_sdp_desc_t, venue_wifi), sizeof out->venue_wifi},
        {"x-venue-name:", NP_VENUE_NAME, offsetof(np_sdp_desc_t, venue_name), sizeof out->venue_name},
        {"x-venue-url:", NP_VENUE_URL, offsetof(np_sdp_desc_t, venue_url), sizeof out->venue_url},
    };
    size_t skip;
    for (size_t i = 0; i < sizeof attrs / sizeof attrs[0]; i++) {
        if (has_prefix(v, vn, attrs[i].prefix, &skip)) {
            if (np_venue_ok(attrs[i].field, v + skip, vn - skip) && vn - skip < attrs[i].cap) {
                char *dst = (char *)out + attrs[i].off;
                memcpy(dst, v + skip, vn - skip);
                dst[vn - skip] = '\0';
            }
            return true;
        }
    }
    return false;
}

/* Session-level "a=x-direct:<port>[ <reserved>...]" (ADR-0014): a bad port is ignored. */
static bool parse_direct(const char *v, size_t vn, np_sdp_desc_t *out)
{
    size_t skip;
    if (!has_prefix(v, vn, "x-direct:", &skip)) {
        return false;
    }
    const char *p = v + skip, *t;
    uint64_t port;
    size_t n = next_tok(&p, v + vn, &t);
    if (tok_u64(t, n, &port) && port >= 1u && port <= 65535u) {
        out->direct_port = (uint16_t)port;
    }
    return true;
}

/* Session-level "a=x-report:<port>[ <reserved>...]" (ADR-0034): a bad port is ignored. */
static bool parse_report(const char *v, size_t vn, np_sdp_desc_t *out)
{
    size_t skip;
    if (!has_prefix(v, vn, "x-report:", &skip)) {
        return false;
    }
    const char *p = v + skip, *t;
    uint64_t port;
    size_t n = next_tok(&p, v + vn, &t);
    if (tok_u64(t, n, &port) && port >= 1u && port <= 65535u) {
        out->report_port = (uint16_t)port;
    }
    return true;
}

/* Session-level "a=x-presentation:<ms>[ <reserved>...]" (ADR-0015): 0, above the limit or not a number is ignored. */
static bool parse_presentation(const char *v, size_t vn, np_sdp_desc_t *out)
{
    size_t skip;
    if (!has_prefix(v, vn, "x-presentation:", &skip)) {
        return false;
    }
    const char *p = v + skip, *t;
    uint64_t ms;
    size_t n = next_tok(&p, v + vn, &t);
    if (tok_u64(t, n, &ms) && ms >= 1u && ms <= NP_PRESENTATION_MAX_MS) {
        out->presentation_ms = (uint16_t)ms;
    }
    return true;
}

/* Session-level "a=x-title:<title>" (added 2026-10-02): cleaned as a hub would send it; a value that cleans to
 * nothing leaves an earlier title. */
static bool parse_title(const char *v, size_t vn, np_sdp_desc_t *out)
{
    size_t skip;
    if (!has_prefix(v, vn, "x-title:", &skip)) {
        return false;
    }
    char t[NP_TITLE_MAX + 1];
    if (np_title_clean(v + skip, vn - skip, t, sizeof t) > 0) {
        memcpy(out->title, t, sizeof t);
    }
    return true;
}

/* Session-level "a=x-phone-only" (added 2026-10-05, ADR-0019): the flag alone, or with ":<reserved>" after it. */
static bool parse_phone_only(const char *v, size_t vn, np_sdp_desc_t *out)
{
    static const char flag[] = "x-phone-only";
    const size_t n = sizeof flag - 1;
    if (vn < n || memcmp(v, flag, n) != 0 || (vn > n && v[n] != ':')) {
        return false;
    }
    out->phone_only = true;
    return true;
}

/* Session-level "a=x-role:<name>[ <reserved>...]" (added 2026-10-29): a name np_role_name knows, else unknown (0). */
static bool parse_role(const char *v, size_t vn, np_sdp_desc_t *out)
{
    size_t skip;
    if (!has_prefix(v, vn, "x-role:", &skip)) {
        return false;
    }
    const char *p = v + skip, *t;
    size_t n = next_tok(&p, v + vn, &t);
    out->role = NP_ROLE_UNKNOWN;
    for (uint8_t r = NP_ROLE_ORIGINAL; r <= NP_ROLE_MAX; r++) {
        if (tok_eq(t, n, np_role_name(r))) {
            out->role = r;
        }
    }
    return true;
}

/* Session-level "a=x-orig-lang:<lang3>" (added 2026-10-29): three letters a-z, else "". */
static bool parse_orig_lang(const char *v, size_t vn, np_sdp_desc_t *out)
{
    size_t skip;
    if (!has_prefix(v, vn, "x-orig-lang:", &skip)) {
        return false;
    }
    const char *p = v + skip, *t;
    size_t n = next_tok(&p, v + vn, &t);
    bool ok = n == 3;
    for (size_t i = 0; ok && i < 3; i++) {
        ok = t[i] >= 'a' && t[i] <= 'z';
    }
    if (ok) {
        memcpy(out->orig_lang, t, 3);
    }
    out->orig_lang[ok ? 3 : 0] = '\0';
    return true;
}

static int parse(const char *sdp, size_t len, np_sdp_desc_t *out)
{
    const char *p = sdp;
    const char *end = sdp + len;
    int sec = SEC_SESSION;
    bool have_v = false, have_o = false, have_c = false, have_audio = false, session_info = false;

    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        const char *next = eol != NULL ? eol + 1 : end;
        if (eol == NULL) {
            eol = end;
        }
        if (eol > p && eol[-1] == '\r') {
            eol--;
        }
        size_t ln = (size_t)(eol - p);
        if (ln == 0 || (ln == 1 && p[0] == '\0' && next == end)) { /* empty line, trailing NUL */
            p = next;
            continue;
        }
        if (ln < 2 || p[1] != '=' || p[0] < 'a' || p[0] > 'z') {
            return NP_ERR_MALFORMED;
        }
        char type = p[0];
        const char *v = p + 2;
        size_t vn = ln - 2, skip;
        if (!have_v && type != 'v') {
            return NP_ERR_MALFORMED; /* v=0 must come first */
        }
        switch (type) {
            case 'v':
                if (have_v || vn != 1 || v[0] != '0') {
                    return NP_ERR_MALFORMED;
                }
                have_v = true;
                break;
            case 'o':
                if (sec == SEC_SESSION) {
                    if (!parse_origin(v, eol, out)) {
                        return NP_ERR_MALFORMED;
                    }
                    have_o = true;
                }
                break;
            case 's':
                if (sec == SEC_SESSION) {
                    copy_text(out->name, sizeof out->name, v, vn);
                }
                break;
            case 'i':
                if (sec == SEC_SESSION || (sec == SEC_AUDIO && !session_info)) {
                    copy_text(out->info, sizeof out->info, v, vn);
                    session_info |= sec == SEC_SESSION;
                }
                break;
            case 'c':
                if (sec != SEC_OTHER) {
                    if (!parse_in_ip4(v, eol, &out->group, &out->ttl)) {
                        return NP_ERR_MALFORMED;
                    }
                    have_c = true;
                }
                break;
            case 'm':
                if (have_audio) {
                    sec = SEC_OTHER; /* only the first audio section counts */
                } else {
                    sec = parse_media(v, eol, out);
                    if (sec < 0) {
                        return NP_ERR_MALFORMED;
                    }
                    have_audio = sec == SEC_AUDIO;
                }
                break;
            case 'a':
                if (sec == SEC_OTHER || (sec == SEC_SESSION && (parse_venue(v, vn, out) || parse_direct(v, vn, out) ||
                                                                parse_presentation(v, vn, out) ||
                                                                parse_title(v, vn, out) ||
                                                                parse_phone_only(v, vn, out) ||
                                                                parse_report(v, vn, out) || parse_role(v, vn, out) ||
                                                                parse_orig_lang(v, vn, out)))) {
                    break;
                }
                if (has_prefix(v, vn, "lang:", &skip)) {
                    copy_text(out->lang, sizeof out->lang, v + skip, vn - skip);
                } else if (has_prefix(v, vn, "ptime:", &skip)) {
                    uint64_t ms;
                    if (tok_u64(v + skip, vn - skip, &ms) && ms <= 65535u) {
                        out->ptime_ms = (uint16_t)ms;
                    }
                } else if (sec == SEC_AUDIO && has_prefix(v, vn, "rtpmap:", &skip)) {
                    parse_rtpmap(v + skip, eol, out);
                } else if (sec == SEC_AUDIO && has_prefix(v, vn, "fmtp:", &skip)) {
                    parse_fmtp(v + skip, v + vn, out);
                }
                break;
            default:
                break;
        }
        p = next;
    }
    return have_v && have_o && have_c && have_audio ? 0 : NP_ERR_MALFORMED;
}

int np_sdp_parse(const char *sdp, size_t len, np_sdp_desc_t *out)
{
    if (out == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(out, 0, sizeof *out);
    if (sdp == NULL) {
        return NP_ERR_MALFORMED;
    }
    int r = parse(sdp, len, out);
    if (r != 0) {
        memset(out, 0, sizeof *out);
    }
    return r;
}

/* ---------------- caption sessions (added 2026-10-07, ADR-0026) ---------------- */

/* "a=x-cc:<kind> <lang> <film> <hash> <size> <pieces>[ <reserved>...]": false (ignored) unless every value is valid
 * and consistent (docs/multicast.md "Caption sessions"). */
static bool parse_cc_attr(const char *p, const char *end, np_caption_desc_t *out)
{
    const char *t;
    size_t n = next_tok(&p, end, &t);
    uint8_t kind = 0;
    for (uint8_t k = NP_CAPTION_KIND_SUBTITLES; k <= NP_CAPTION_KIND_AD; k++) {
        if (tok_eq(t, n, np_caption_kind_name(k))) {
            kind = k;
        }
    }
    const char *lang;
    size_t ln = next_tok(&p, end, &lang);
    if (kind == 0 || ln != 3) {
        return false;
    }
    for (size_t i = 0; i < 3; i++) {
        if (lang[i] < 'a' || lang[i] > 'z') {
            return false;
        }
    }
    uint64_t film, size, pieces, hash = 0;
    n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, &film) || film > UINT32_MAX) {
        return false;
    }
    n = next_tok(&p, end, &t);
    if (n != 16) {
        return false;
    }
    for (size_t i = 0; i < 16; i++) {
        char c = t[i];
        unsigned d = c >= '0' && c <= '9' ? (unsigned)(c - '0') : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10) : 16;
        if (d > 15) {
            return false;
        }
        hash = hash << 4 | d;
    }
    n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, &size) || size > NP_CAPTION_LIST_MAX) {
        return false;
    }
    n = next_tok(&p, end, &t);
    if (!tok_u64(t, n, &pieces) || pieces != np_caption_pieces((uint32_t)size)) {
        return false;
    }
    if (kind == NP_CAPTION_KIND_LIVE ? film != 0 || hash != 0 || size != 0
                                     : film == 0 || hash == 0 || size < NP_CAPTION_LIST_HDR) {
        return false;
    }
    out->kind = kind;
    memcpy(out->lang, lang, 3);
    out->lang[3] = '\0';
    out->film = (uint32_t)film;
    out->hash = hash;
    out->size = (uint32_t)size;
    out->pieces = (uint16_t)pieces;
    return true;
}

static int parse_cc(const char *sdp, size_t len, np_caption_desc_t *out)
{
    const char *p = sdp;
    const char *end = sdp + len;
    int sec = SEC_SESSION; /* SEC_AUDIO stands for the caption section here */
    bool have_v = false, have_o = false, have_c = false, have_cc = false, have_media = false;

    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        const char *next = eol != NULL ? eol + 1 : end;
        if (eol == NULL) {
            eol = end;
        }
        if (eol > p && eol[-1] == '\r') {
            eol--;
        }
        size_t ln = (size_t)(eol - p);
        if (ln == 0 || (ln == 1 && p[0] == '\0' && next == end)) {
            p = next;
            continue;
        }
        if (ln < 2 || p[1] != '=' || p[0] < 'a' || p[0] > 'z') {
            return NP_ERR_MALFORMED;
        }
        char type = p[0];
        const char *v = p + 2;
        size_t vn = ln - 2, skip;
        if (!have_v && type != 'v') {
            return NP_ERR_MALFORMED;
        }
        switch (type) {
            case 'v':
                if (have_v || vn != 1 || v[0] != '0') {
                    return NP_ERR_MALFORMED;
                }
                have_v = true;
                break;
            case 'o':
                if (sec == SEC_SESSION) {
                    if (!parse_origin_fields(v, eol, &out->session_id, &out->session_version, &out->origin_ip)) {
                        return NP_ERR_MALFORMED;
                    }
                    have_o = true;
                }
                break;
            case 's':
                if (sec == SEC_SESSION) {
                    copy_text(out->label, sizeof out->label, v, vn);
                }
                break;
            case 'c':
                if (sec != SEC_OTHER) {
                    if (!parse_in_ip4(v, eol, &out->group, &out->ttl)) {
                        return NP_ERR_MALFORMED;
                    }
                    have_c = true;
                }
                break;
            case 'm': {
                sec = SEC_OTHER;
                if (have_media) {
                    break; /* only the first caption section counts */
                }
                const char *q = v, *t;
                uint64_t port;
                size_t n = next_tok(&q, eol, &t);
                if (!tok_eq(t, n, "text")) {
                    break;
                }
                n = next_tok(&q, eol, &t);
                const char *slash = memchr(t, '/', n);
                bool port_ok = tok_u64(t, slash != NULL ? (size_t)(slash - t) : n, &port) && port >= 1u &&
                               port <= 65535u;
                n = next_tok(&q, eol, &t);
                if (!tok_eq(t, n, "UDP/ACC")) {
                    break;
                }
                if (!port_ok) {
                    return NP_ERR_MALFORMED;
                }
                out->port = (uint16_t)port;
                have_media = true;
                sec = SEC_AUDIO;
                break;
            }
            case 'a':
                if (sec == SEC_OTHER) {
                    break;
                }
                if (sec == SEC_SESSION && has_prefix(v, vn, "x-cc:", &skip)) {
                    have_cc |= parse_cc_attr(v + skip, eol, out);
                } else if (sec == SEC_SESSION && has_prefix(v, vn, "x-direct:", &skip)) {
                    const char *q = v + skip, *t;
                    uint64_t port;
                    size_t n = next_tok(&q, eol, &t);
                    if (tok_u64(t, n, &port) && port >= 1u && port <= 65535u) {
                        out->direct_port = (uint16_t)port;
                    }
                } else if (has_prefix(v, vn, "lang:", &skip)) {
                    copy_text(out->lang_tag, sizeof out->lang_tag, v + skip, vn - skip);
                }
                break;
            default:
                break;
        }
        p = next;
    }
    return have_v && have_o && have_c && have_cc && have_media ? 0 : NP_ERR_MALFORMED;
}

int np_caption_sdp_parse(const char *sdp, size_t len, np_caption_desc_t *out)
{
    if (out == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(out, 0, sizeof *out);
    if (sdp == NULL) {
        return NP_ERR_MALFORMED;
    }
    int r = parse_cc(sdp, len, out);
    if (r != 0) {
        memset(out, 0, sizeof *out);
    }
    return r;
}
