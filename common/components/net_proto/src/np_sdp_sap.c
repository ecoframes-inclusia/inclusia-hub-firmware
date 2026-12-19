/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "net_proto.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "np_internal.h"

/* ---------------- IPv4 ---------------- */

bool np_ipv4_parse(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    if (s == NULL || out == NULL) {
        return false;
    }
    for (int part = 0; part < 4; part++) {
        unsigned v = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (unsigned)(*s - '0');
            if (++digits > 3 || v > 255u) {
                return false;
            }
            s++;
        }
        if (digits == 0) {
            return false;
        }
        ip = (ip << 8) | v;
        if (part < 3) {
            if (*s != '.') {
                return false;
            }
            s++;
        }
    }
    if (*s != '\0') {
        return false;
    }
    *out = ip;
    return true;
}

int np_ipv4_format(uint32_t ip, char *out, size_t cap)
{
    if (out == NULL) {
        return NP_ERR_INVALID;
    }
    int n = snprintf(out, cap, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)((ip >> 16) & 0xFF),
                     (unsigned)((ip >> 8) & 0xFF), (unsigned)(ip & 0xFF));
    return (n < 0 || (size_t)n >= cap) ? NP_ERR_NOSPACE : n;
}

/* ---------------- SDP ---------------- */

static const struct {
    const char *iso3;
    const char *bcp47;
} lang_map[] = {
    {"ell", "el"}, {"eng", "en"}, {"fra", "fr"}, {"deu", "de"}, {"ita", "it"}, {"spa", "es"}, {"tur", "tr"},
    {"bul", "bg"}, {"ron", "ro"}, {"rus", "ru"}, {"ukr", "uk"}, {"ara", "ar"}, {"zho", "zh"},
};

const char *np_lang_bcp47(const char *iso639_3)
{
    if (iso639_3 == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof lang_map / sizeof lang_map[0]; i++) {
        if (strcmp(lang_map[i].iso3, iso639_3) == 0) {
            return lang_map[i].bcp47;
        }
    }
    return NULL;
}

typedef struct {
    char *p;
    size_t cap;
    size_t len;
    bool overflow;
} sb_t;

static void sb_printf(sb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void sb_printf(sb_t *b, const char *fmt, ...)
{
    if (b->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= b->cap - b->len) {
        b->overflow = true;
        return;
    }
    b->len += (size_t)n;
}

/* SDP text fields must not contain line breaks. */
static bool sdp_text_ok(const char *s)
{
    return s != NULL && strpbrk(s, "\r\n") == NULL;
}

/* ---------------- Venue details (ADR-0012) ---------------- */

/* Well-formed UTF-8 (RFC 3629) without control characters (U+0000-U+001F, U+007F-U+009F). */
static bool venue_text_ok(const unsigned char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned c = s[i];
        if (c < 0x80u) {
            if (c < 0x20u || c == 0x7Fu) {
                return false;
            }
            i++;
            continue;
        }
        size_t n;
        uint32_t cp, min;
        if (c >= 0xC2u && c <= 0xDFu) {
            n = 1, cp = c & 0x1Fu, min = 0x80u;
        } else if (c >= 0xE0u && c <= 0xEFu) {
            n = 2, cp = c & 0x0Fu, min = 0x800u;
        } else if (c >= 0xF0u && c <= 0xF4u) {
            n = 3, cp = c & 0x07u, min = 0x10000u;
        } else {
            return false; /* a continuation byte first, C0/C1 (overlong) or F5-FF */
        }
        if (len - i <= n) {
            return false;
        }
        for (size_t k = 1; k <= n; k++) {
            if ((s[i + k] & 0xC0u) != 0x80u) {
                return false;
            }
            cp = (cp << 6) | (s[i + k] & 0x3Fu);
        }
        if (cp < min || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu) || (cp >= 0x80u && cp <= 0x9Fu)) {
            return false; /* overlong, beyond Unicode, a surrogate, a C1 control */
        }
        i += n + 1;
    }
    return true;
}

/* http:// or https://, a host, then only the characters RFC 3986 allows in a URI. */
static bool venue_url_ok(const char *s, size_t len)
{
    static const char allowed[] = "-._~:/?#[]@!$&'()*+,;=%";
    size_t skip;
    if (len >= 7 && memcmp(s, "http://", 7) == 0) {
        skip = 7;
    } else if (len >= 8 && memcmp(s, "https://", 8) == 0) {
        skip = 8;
    } else {
        return false;
    }
    if (len == skip || s[skip] == '/' || s[skip] == '?' || s[skip] == '#') {
        return false; /* no host */
    }
    for (size_t i = skip; i < len; i++) {
        char c = s[i];
        bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && (c == '\0' || strchr(allowed, c) == NULL)) {
            return false;
        }
    }
    return true;
}

bool np_venue_ok(np_venue_field_t field, const char *s, size_t len)
{
    if (s == NULL || len == 0) {
        return false;
    }
    switch (field) {
        case NP_VENUE_WIFI:
            return len <= NP_VENUE_WIFI_MAX && venue_text_ok((const unsigned char *)s, len);
        case NP_VENUE_NAME:
            return len <= NP_VENUE_NAME_MAX && venue_text_ok((const unsigned char *)s, len);
        case NP_VENUE_URL:
            return len <= NP_VENUE_URL_MAX && venue_url_ok(s, len);
    }
    return false;
}

/* NULL or "" = omit; otherwise it must pass np_venue_ok. */
static bool venue_param_ok(np_venue_field_t field, const char *s)
{
    return s == NULL || s[0] == '\0' || np_venue_ok(field, s, strlen(s));
}

/* ---------------- Film title (added 2026-10-02) ---------------- */

/* The UTF-8 character at s (n >= 1 bytes left): its length and code point; 0 for an ill-formed sequence, with *bad
 * = the length of its maximal subpart (Unicode 3.9, "U+FFFD substitution of maximal subparts"). */
static size_t utf8_next(const unsigned char *s, size_t n, uint32_t *cp, size_t *bad)
{
    unsigned c = s[0];
    if (c < 0x80u) {
        *cp = c;
        return 1;
    }
    size_t need;
    uint32_t v;
    unsigned lo = 0x80u, hi = 0xBFu; /* the second byte's range: narrower after E0, ED, F0, F4 */
    if (c >= 0xC2u && c <= 0xDFu) {
        need = 1, v = c & 0x1Fu;
    } else if (c >= 0xE0u && c <= 0xEFu) {
        need = 2, v = c & 0x0Fu;
        lo = c == 0xE0u ? 0xA0u : 0x80u; /* no overlong forms */
        hi = c == 0xEDu ? 0x9Fu : 0xBFu; /* no surrogates */
    } else if (c >= 0xF0u && c <= 0xF4u) {
        need = 3, v = c & 0x07u;
        lo = c == 0xF0u ? 0x90u : 0x80u; /* no overlong forms */
        hi = c == 0xF4u ? 0x8Fu : 0xBFu; /* nothing above U+10FFFF */
    } else {
        *bad = 1; /* a continuation byte first, C0/C1 or F5-FF */
        return 0;
    }
    size_t k = 1;
    for (; k <= need && k < n; k++) {
        if (s[k] < lo || s[k] > hi) {
            break;
        }
        v = (v << 6) | (s[k] & 0x3Fu);
        lo = 0x80u, hi = 0xBFu;
    }
    if (k <= need) {
        *bad = k; /* the lead byte and the continuation bytes that fitted */
        return 0;
    }
    *cp = v;
    return need + 1;
}

int np_title_clean(const char *in, size_t len, char *out, size_t cap)
{
    static const char fffd[] = "\xEF\xBF\xBD", ellipsis[] = "\xE2\x80\xA6"; /* U+FFFD, U+2026 */
    if (out == NULL || cap < NP_TITLE_MAX + 1) {
        return NP_ERR_NOSPACE;
    }
    const unsigned char *s = (const unsigned char *)in;
    size_t o = 0, fit = 0; /* fit: the length after the last character that leaves room for the ellipsis */
    bool space = false, cut = false;
    for (size_t i = 0; s != NULL && i < len;) {
        uint32_t cp = 0;
        size_t bad = 0, n = utf8_next(s + i, len - i, &cp, &bad);
        const char *bytes = (const char *)s + i;
        if (n == 0) {
            bytes = fffd, n = 3, cp = 0xFFFDu;
            i += bad;
        } else {
            i += n;
        }
        if (cp <= 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || cp == 0x2028u || cp == 0x2029u) {
            space = o > 0; /* a control character is a space; none at the start */
            continue;
        }
        size_t need = n + (space ? 1u : 0u);
        if (o + need > NP_TITLE_MAX) {
            cut = true;
            break;
        }
        if (space) {
            out[o++] = ' ';
            space = false;
        }
        memcpy(out + o, bytes, n);
        o += n;
        if (o + sizeof ellipsis - 1 <= NP_TITLE_MAX) {
            fit = o;
        }
    }
    if (cut) {
        memcpy(out + fit, ellipsis, sizeof ellipsis - 1);
        o = fit + sizeof ellipsis - 1;
    }
    out[o] = '\0';
    return (int)o;
}

bool np_title_ok(const char *s, size_t len)
{
    char clean[NP_TITLE_MAX + 1];
    return s != NULL && len >= 1 && len <= NP_TITLE_MAX && np_title_clean(s, len, clean, sizeof clean) == (int)len &&
           memcmp(clean, s, len) == 0;
}

/* ---------------- SDP build ---------------- */

/* The version's role (added 2026-10-29): media's audio_roles, in np_role_t order. */
const char *np_role_name(uint8_t role)
{
    static const char *const n[] = {"unknown", "original", "dub", "ad", "hoh", "kids", "easy", "commentary", "spoken"};
    return role < sizeof n / sizeof n[0] ? n[role] : NULL;
}

int np_sdp_build(const np_sdp_params_t *p, char *out, size_t cap)
{
    if (p == NULL || out == NULL || cap == 0 || !sdp_text_ok(p->name) || p->name[0] == '\0' ||
        (p->info != NULL && !sdp_text_ok(p->info)) || p->payload_type > 127 || p->port == 0 ||
        p->presentation_ms > NP_PRESENTATION_MAX_MS || p->channels > 2 || p->role > NP_ROLE_MAX) {
        return NP_ERR_INVALID;
    }
    const bool orig = p->orig_lang != NULL && p->orig_lang[0] != '\0';
    if (orig && strlen(p->orig_lang) != 3) {
        return NP_ERR_INVALID;
    }
    for (int i = 0; orig && i < 3; i++) {
        if (p->orig_lang[i] < 'a' || p->orig_lang[i] > 'z') {
            return NP_ERR_INVALID;
        }
    }
    if (!venue_param_ok(NP_VENUE_WIFI, p->venue_wifi) || !venue_param_ok(NP_VENUE_NAME, p->venue_name) ||
        !venue_param_ok(NP_VENUE_URL, p->venue_url) ||
        (p->title != NULL && p->title[0] != '\0' && !np_title_ok(p->title, strlen(p->title)))) {
        return NP_ERR_INVALID;
    }
    const char *lang = NULL;
    if (p->language != NULL) {
        lang = np_lang_bcp47(p->language);
        if (lang == NULL) {
            return NP_ERR_INVALID;
        }
    }
    char origin[16], group[16];
    np_ipv4_format(p->origin_ip, origin, sizeof origin);
    np_ipv4_format(p->group, group, sizeof group);

    sb_t b = {.p = out, .cap = cap};
    sb_printf(&b, "v=0\r\n");
    sb_printf(&b, "o=- %" PRIu32 " %" PRIu32 " IN IP4 %s\r\n", p->session_id, p->session_version, origin);
    sb_printf(&b, "s=%s\r\n", p->name);
    if (p->info != NULL && p->info[0] != '\0') {
        sb_printf(&b, "i=%s\r\n", p->info);
    }
    sb_printf(&b, "c=IN IP4 %s/%u\r\n", group, (unsigned)p->ttl);
    sb_printf(&b, "t=0 0\r\n");
    sb_printf(&b, "a=recvonly\r\n");
    if (lang != NULL) {
        sb_printf(&b, "a=lang:%s\r\n", lang);
    }
    if (p->phone_only) {
        sb_printf(&b, "a=x-phone-only\r\n"); /* ADR-0019: no Auracast broadcast carries this stream */
    }
    if (p->venue_wifi != NULL && p->venue_wifi[0] != '\0') {
        sb_printf(&b, "a=x-venue-wifi:%s\r\n", p->venue_wifi);
    }
    if (p->venue_name != NULL && p->venue_name[0] != '\0') {
        sb_printf(&b, "a=x-venue-name:%s\r\n", p->venue_name);
    }
    if (p->venue_url != NULL && p->venue_url[0] != '\0') {
        sb_printf(&b, "a=x-venue-url:%s\r\n", p->venue_url);
    }
    if (p->direct_port != 0) {
        sb_printf(&b, "a=x-direct:%u\r\n", (unsigned)p->direct_port);
    }
    if (p->report_port != 0) {
        sb_printf(&b, "a=x-report:%u\r\n", (unsigned)p->report_port); /* ADR-0034: the phones' REPORTs */
    }
    if (p->presentation_ms != 0) {
        sb_printf(&b, "a=x-presentation:%u\r\n", (unsigned)p->presentation_ms);
    }
    if (p->title != NULL && p->title[0] != '\0') {
        sb_printf(&b, "a=x-title:%s\r\n", p->title);
    }
    if (p->role != NP_ROLE_UNKNOWN) {
        sb_printf(&b, "a=x-role:%s\r\n", np_role_name(p->role)); /* "The version's role" */
    }
    if (orig) {
        sb_printf(&b, "a=x-orig-lang:%s\r\n", p->orig_lang);
    }
    sb_printf(&b, "m=audio %u RTP/AVP %u\r\n", (unsigned)p->port, (unsigned)p->payload_type);
    sb_printf(&b, "a=rtpmap:%u opus/48000/2\r\n", (unsigned)p->payload_type);
    /* ADR-0036: sprop-stereo=1 for a stereo stream; the rtpmap is opus/48000/2 for both (RFC 7587) */
    sb_printf(&b, "a=fmtp:%u sprop-stereo=%u; cbr=1\r\n", (unsigned)p->payload_type, p->channels == 2 ? 1u : 0u);
    if (p->ptime_ms != 0) {
        sb_printf(&b, "a=ptime:%u\r\n", (unsigned)p->ptime_ms);
    }
    return b.overflow ? NP_ERR_NOSPACE : (int)b.len;
}

/* Captions (added 2026-10-07, ADR-0026): a caption session's SDP, docs/multicast.md "Caption sessions". */
int np_caption_sdp_build(const np_caption_sdp_params_t *p, char *out, size_t cap)
{
    if (p == NULL || out == NULL || cap == 0 || p->session < 1 || p->session > NP_CAPTION_MAX_SESSIONS ||
        p->label == NULL || strlen(p->label) > NP_CAPTION_LABEL_MAX || !np_title_ok(p->label, strlen(p->label)) ||
        p->port == 0 || p->lang == NULL || strlen(p->lang) != 3 || np_caption_kind_name(p->kind) == NULL) {
        return NP_ERR_INVALID;
    }
    for (int i = 0; i < 3; i++) {
        if (p->lang[i] < 'a' || p->lang[i] > 'z') {
            return NP_ERR_INVALID;
        }
    }
    if (p->kind == NP_CAPTION_KIND_LIVE ? p->film != 0 || p->hash != 0 || p->size != 0
                                        : p->film == 0 || p->hash == 0 || p->size < NP_CAPTION_LIST_HDR ||
                                              p->size > NP_CAPTION_LIST_MAX) {
        return NP_ERR_INVALID;
    }
    const char *tag = np_lang_bcp47(p->lang);
    char origin[16], group[16];
    np_ipv4_format(p->origin_ip, origin, sizeof origin);
    np_ipv4_format(p->group, group, sizeof group);

    sb_t b = {.p = out, .cap = cap};
    sb_printf(&b, "v=0\r\n");
    sb_printf(&b, "o=- %" PRIu32 " %" PRIu32 " IN IP4 %s\r\n", (uint32_t)(NP_CAPTION_SESSION_ID_BASE + p->session),
              p->session_version, origin);
    sb_printf(&b, "s=%s\r\n", p->label);
    sb_printf(&b, "c=IN IP4 %s/%u\r\n", group, (unsigned)p->ttl);
    sb_printf(&b, "t=0 0\r\n");
    sb_printf(&b, "a=recvonly\r\n");
    if (tag != NULL) {
        sb_printf(&b, "a=lang:%s\r\n", tag);
    }
    if (p->direct_port != 0) {
        sb_printf(&b, "a=x-direct:%u\r\n", (unsigned)p->direct_port);
    }
    sb_printf(&b, "a=x-cc:%s %s %" PRIu32 " %016" PRIx64 " %" PRIu32 " %u\r\n", np_caption_kind_name(p->kind), p->lang,
              p->film, p->hash, p->size, (unsigned)np_caption_pieces(p->size));
    sb_printf(&b, "m=text %u UDP/ACC acc\r\n", (unsigned)p->port);
    return b.overflow ? NP_ERR_NOSPACE : (int)b.len;
}

/* ---------------- SAP ---------------- */

uint16_t np_sap_msg_id_hash(const char *sdp, size_t len)
{
    /* CRC-16/CCITT-FALSE over the SDP text; 0 is mapped away (a zero hash means "no hash"). */
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; sdp != NULL && i < len; i++) {
        crc ^= (uint16_t)((uint8_t)sdp[i] << 8);
        for (int k = 0; k < 8; k++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc != 0 ? crc : 0x0001u;
}

int np_sap_build(const np_sap_header_t *h, const char *sdp, size_t sdp_len, uint8_t *out, size_t cap)
{
    static const char mime[] = NP_SAP_MIME_SDP; /* includes the terminating NUL */
    if (h == NULL || sdp == NULL || out == NULL || sdp_len == 0) {
        return NP_ERR_INVALID;
    }
    size_t total = NP_SAP_HEADER_LEN + sizeof mime + sdp_len;
    if (total > cap) {
        return NP_ERR_NOSPACE;
    }
    /* V=1 (bits 7-5), A=0 IPv4, R=0, T=delete?, E=0, C=0 */
    out[0] = (uint8_t)(0x20u | (h->is_delete ? 0x04u : 0x00u));
    out[1] = 0; /* authentication length */
    np_put_be16(&out[2], h->msg_id_hash);
    np_put_be32(&out[4], h->origin_ip);
    memcpy(&out[NP_SAP_HEADER_LEN], mime, sizeof mime);
    memcpy(&out[NP_SAP_HEADER_LEN + sizeof mime], sdp, sdp_len);
    return (int)total;
}

int np_sap_parse(const uint8_t *in, size_t len, np_sap_header_t *h, const char **sdp, size_t *sdp_len)
{
    if (in == NULL || h == NULL || sdp == NULL || sdp_len == NULL || len < NP_SAP_HEADER_LEN) {
        return NP_ERR_MALFORMED;
    }
    uint8_t flags = in[0];
    if ((flags >> 5) != 1 || (flags & 0x10u) /* IPv6 */ || (flags & 0x03u) /* encrypted/compressed */) {
        return NP_ERR_MALFORMED;
    }
    size_t off = NP_SAP_HEADER_LEN + 4u * in[1]; /* skip authentication data */
    if (off > len) {
        return NP_ERR_MALFORMED;
    }
    h->is_delete = (flags & 0x04u) != 0;
    h->msg_id_hash = np_get_be16(&in[2]);
    h->origin_ip = np_get_be32(&in[4]);

    /* Optional payload type: absent when the payload starts directly with "v=0". */
    if (!(len - off >= 3 && memcmp(&in[off], "v=0", 3) == 0)) {
        const uint8_t *nul = memchr(&in[off], '\0', len - off);
        if (nul == NULL) {
            return NP_ERR_MALFORMED;
        }
        size_t type_len = (size_t)(nul - &in[off]);
        if (type_len != strlen(NP_SAP_MIME_SDP) || memcmp(&in[off], NP_SAP_MIME_SDP, type_len) != 0) {
            return NP_ERR_MALFORMED;
        }
        off += type_len + 1;
    }
    *sdp = (const char *)&in[off];
    *sdp_len = len - off;
    return 0;
}
