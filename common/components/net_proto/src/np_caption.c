/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Captions (ADR-0026): the cue list (ACU), the messages on a caption group (ACC: PIECE, TIMELINE, LIVE) with their
 * CRC-32 check, the film clock and a phone's assembler. Rules in docs/multicast.md "Captions on phones". The caption
 * SDP is in np_sdp_sap.c (writing) and np_sdp_parse.c (reading). */
#include "net_proto.h"

#include <string.h>

#include "np_internal.h"

static const uint8_t list_magic[3] = {0x41, 0x43, 0x55}; /* "ACU" */
static const uint8_t msg_magic[3] = {0x41, 0x43, 0x43};  /* "ACC" */
static const uint8_t zero_key[16];

const np_mcast_stream_t np_default_caption_sessions[NP_CAPTION_MAX_SESSIONS] = {
    {"C1", NP_IPV4(239, 255, 10, 17), 5036}, {"C2", NP_IPV4(239, 255, 10, 18), 5038},
    {"C3", NP_IPV4(239, 255, 10, 19), 5040}, {"C4", NP_IPV4(239, 255, 10, 20), 5042},
    {"C5", NP_IPV4(239, 255, 10, 21), 5044}, {"C6", NP_IPV4(239, 255, 10, 22), 5046},
    {"C7", NP_IPV4(239, 255, 10, 23), 5048}, {"C8", NP_IPV4(239, 255, 10, 24), 5050},
};

static void put_be64(uint8_t *p, uint64_t v)
{
    np_put_be32(p, (uint32_t)(v >> 32));
    np_put_be32(p + 4, (uint32_t)v);
}

static uint64_t get_be64(const uint8_t *p)
{
    return ((uint64_t)np_get_be32(p) << 32) | np_get_be32(p + 4);
}

uint32_t np_crc32(const uint8_t *p, size_t n)
{
    static const uint32_t nib[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                     0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                     0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; p != NULL && i < n; i++) {
        c ^= p[i];
        c = (c >> 4) ^ nib[c & 0x0Fu];
        c = (c >> 4) ^ nib[c & 0x0Fu];
    }
    return c ^ 0xFFFFFFFFu;
}

uint64_t np_caption_list_hash(const uint8_t *list, size_t len)
{
    uint64_t h = np_siphash24(zero_key, list, list != NULL ? len : 0);
    return h != 0 ? h : 1;
}

uint16_t np_caption_pieces(uint32_t size)
{
    return (uint16_t)((size + (NP_CAPTION_PIECE_DATA - 1u)) / NP_CAPTION_PIECE_DATA);
}

/* ---------------- text ---------------- */

/* Well-formed UTF-8 (Unicode Table 3-7) without C0 / C1 controls, DEL, U+2028 or U+2029. */
static bool text_ok(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t b = s[i];
        if (b < 0x80u) {
            if (b < 0x20u || b == 0x7Fu) {
                return false;
            }
            i++;
            continue;
        }
        size_t k;
        uint32_t cp;
        uint8_t lo = 0x80u, hi = 0xBFu;
        if (b >= 0xC2u && b <= 0xDFu) {
            k = 1;
            cp = b & 0x1Fu;
        } else if (b >= 0xE0u && b <= 0xEFu) {
            k = 2;
            cp = b & 0x0Fu;
            lo = b == 0xE0u ? 0xA0u : 0x80u; /* no overlong forms */
            hi = b == 0xEDu ? 0x9Fu : 0xBFu; /* no surrogates */
        } else if (b >= 0xF0u && b <= 0xF4u) {
            k = 3;
            cp = b & 0x07u;
            lo = b == 0xF0u ? 0x90u : 0x80u;
            hi = b == 0xF4u ? 0x8Fu : 0xBFu; /* nothing above U+10FFFF */
        } else {
            return false;
        }
        if (n - i <= k) {
            return false;
        }
        for (size_t j = 1; j <= k; j++) {
            uint8_t c = s[i + j];
            if (c < (j == 1 ? lo : 0x80u) || c > (j == 1 ? hi : 0xBFu)) {
                return false;
            }
            cp = (cp << 6) | (c & 0x3Fu);
        }
        if (cp <= 0x9Fu || cp == 0x2028u || cp == 0x2029u) {
            return false; /* C1 controls (U+0080..U+009F), the line and paragraph separators */
        }
        i += k + 1;
    }
    return true;
}

/* A cue's or live cue's text fields: speaker 0..32, line 1 1..200, line 2 0..200, each text_ok. */
static bool cue_text_ok(const np_caption_cue_t *c)
{
    return c->speaker_len <= NP_CAPTION_SPEAKER_MAX && c->line1_len >= 1 && c->line1_len <= NP_CAPTION_LINE_MAX &&
           c->line2_len <= NP_CAPTION_LINE_MAX && (c->speaker_len == 0 || c->speaker != NULL) &&
           c->line1 != NULL && (c->line2_len == 0 || c->line2 != NULL) &&
           text_ok((const uint8_t *)c->speaker, c->speaker_len) && text_ok((const uint8_t *)c->line1, c->line1_len) &&
           text_ok((const uint8_t *)c->line2, c->line2_len);
}

static bool lang_ok(const char *l)
{
    for (int i = 0; i < 3; i++) {
        if (l[i] < 'a' || l[i] > 'z') {
            return false;
        }
    }
    return true;
}

static size_t put_text(uint8_t *out, const np_caption_cue_t *c)
{
    size_t o = 0;
    if (c->speaker_len != 0) {
        memcpy(out + o, c->speaker, c->speaker_len);
    }
    o += c->speaker_len;
    memcpy(out + o, c->line1, c->line1_len);
    o += c->line1_len;
    if (c->line2_len != 0) {
        memcpy(out + o, c->line2, c->line2_len);
    }
    return o + c->line2_len;
}

/* A list's kinds (header byte 7): subtitles, sdh, ad (added 2026-10-29). */
static bool list_kind_ok(uint8_t kind)
{
    return kind == NP_CAPTION_KIND_SUBTITLES || kind == NP_CAPTION_KIND_SDH || kind == NP_CAPTION_KIND_AD;
}

/* A cue's kind in a list of list_kind: dialogue, sound, music in every list; description only in an ad list (a reader
 * of an older net_proto refuses a list with it, and it never fetches an ad list). */
static bool cue_kind_ok(uint8_t list_kind, uint8_t kind)
{
    return kind <= NP_CAPTION_CUE_MUSIC || (kind == NP_CAPTION_CUE_DESCRIPTION && list_kind == NP_CAPTION_KIND_AD);
}

/* ---------------- the cue list ---------------- */

int np_caption_list_build(const np_caption_list_t *hdr, const np_caption_cue_t *cues, size_t n, uint8_t *out,
                          size_t cap)
{
    if (hdr == NULL || out == NULL || (n != 0 && cues == NULL) || n > UINT32_MAX || !lang_ok(hdr->lang) ||
        !list_kind_ok(hdr->kind) || hdr->film == 0) {
        return NP_ERR_INVALID;
    }
    size_t len = NP_CAPTION_LIST_HDR;
    for (size_t i = 0; i < n; i++) {
        const np_caption_cue_t *c = &cues[i];
        if (c->end_ms <= c->start_ms || !cue_kind_ok(hdr->kind, c->kind) || !cue_text_ok(c) ||
            (i > 0 && c->start_ms < cues[i - 1].start_ms)) {
            return NP_ERR_INVALID;
        }
        len += NP_CAPTION_CUE_HDR + c->speaker_len + c->line1_len + c->line2_len;
        if (len > NP_CAPTION_LIST_MAX) {
            return NP_ERR_INVALID;
        }
    }
    if (cap < len) {
        return NP_ERR_NOSPACE;
    }
    memcpy(out, list_magic, sizeof list_magic);
    out[3] = NP_CAPTION_VERSION;
    memcpy(&out[4], hdr->lang, 3);
    out[7] = hdr->kind;
    np_put_be32(&out[8], hdr->film);
    np_put_be32(&out[12], (uint32_t)n);
    size_t o = NP_CAPTION_LIST_HDR;
    for (size_t i = 0; i < n; i++) {
        const np_caption_cue_t *c = &cues[i];
        np_put_be32(&out[o], c->start_ms);
        np_put_be32(&out[o + 4], c->end_ms);
        out[o + 8] = c->kind;
        out[o + 9] = c->speaker_len;
        out[o + 10] = c->line1_len;
        out[o + 11] = c->line2_len;
        o += NP_CAPTION_CUE_HDR;
        o += put_text(&out[o], c);
    }
    return (int)len;
}

/* The cue at off: 0 and *cue, or the error (NP_CAPTION_LIST_*). The cue kinds allowed follow the list's (byte 7). */
static int read_cue(const uint8_t *list, size_t len, size_t off, np_caption_cue_t *cue, size_t *next)
{
    if (len - off < NP_CAPTION_CUE_HDR) {
        return NP_CAPTION_LIST_TRUNCATED;
    }
    const uint8_t *p = &list[off];
    memset(cue, 0, sizeof *cue);
    cue->start_ms = np_get_be32(p);
    cue->end_ms = np_get_be32(p + 4);
    cue->kind = p[8];
    cue->speaker_len = p[9];
    cue->line1_len = p[10];
    cue->line2_len = p[11];
    size_t text = (size_t)cue->speaker_len + cue->line1_len + cue->line2_len;
    if (len - off - NP_CAPTION_CUE_HDR < text) {
        return NP_CAPTION_LIST_TRUNCATED;
    }
    const char *t = (const char *)p + NP_CAPTION_CUE_HDR;
    cue->speaker = cue->speaker_len != 0 ? t : NULL;
    cue->line1 = t + cue->speaker_len;
    cue->line2 = cue->line2_len != 0 ? t + cue->speaker_len + cue->line1_len : NULL;
    if (cue->end_ms <= cue->start_ms) {
        return NP_CAPTION_LIST_TIMES;
    }
    if (!cue_kind_ok(list[7], cue->kind)) {
        return NP_CAPTION_LIST_KIND;
    }
    if (!cue_text_ok(cue)) {
        return NP_CAPTION_LIST_TEXT;
    }
    *next = off + NP_CAPTION_CUE_HDR + text;
    return NP_CAPTION_LIST_OK;
}

int np_caption_cue_next(const uint8_t *list, size_t len, size_t *off, np_caption_cue_t *cue)
{
    if (list == NULL || off == NULL || cue == NULL || *off < NP_CAPTION_LIST_HDR || *off > len) {
        return NP_ERR_MALFORMED;
    }
    if (*off == len) {
        return 0;
    }
    size_t next;
    if (read_cue(list, len, *off, cue, &next) != NP_CAPTION_LIST_OK) {
        return NP_ERR_MALFORMED;
    }
    *off = next;
    return 1;
}

static int list_fail(np_caption_list_t *info, uint8_t error, size_t off)
{
    info->error = error;
    info->bad_offset = (uint32_t)off;
    return NP_ERR_MALFORMED;
}

int np_caption_list_check(const uint8_t *list, size_t len, np_caption_list_t *info)
{
    if (info == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(info, 0, sizeof *info);
    if (list == NULL || len < NP_CAPTION_LIST_HDR || len > NP_CAPTION_LIST_MAX) {
        return list_fail(info, NP_CAPTION_LIST_SIZE, 0);
    }
    if (memcmp(list, list_magic, sizeof list_magic) != 0 || list[3] != NP_CAPTION_VERSION) {
        return list_fail(info, NP_CAPTION_LIST_HEADER, 0);
    }
    if (!lang_ok((const char *)&list[4])) {
        return list_fail(info, NP_CAPTION_LIST_HEADER, 4);
    }
    memcpy(info->lang, &list[4], 3);
    info->kind = list[7];
    info->film = np_get_be32(&list[8]);
    info->count = np_get_be32(&list[12]);
    if (!list_kind_ok(info->kind)) {
        return list_fail(info, NP_CAPTION_LIST_HEADER, 7);
    }
    if (info->film == 0) {
        return list_fail(info, NP_CAPTION_LIST_HEADER, 8);
    }
    size_t off = NP_CAPTION_LIST_HDR;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < info->count; i++) {
        np_caption_cue_t c;
        size_t next = off;
        int e = off == len ? NP_CAPTION_LIST_TRUNCATED : read_cue(list, len, off, &c, &next);
        if (e != NP_CAPTION_LIST_OK) {
            return list_fail(info, (uint8_t)e, off);
        }
        if (i > 0 && c.start_ms < prev) {
            return list_fail(info, NP_CAPTION_LIST_ORDER, off);
        }
        if (i == 0) {
            info->first_ms = c.start_ms;
        }
        if (c.end_ms > info->last_ms) {
            info->last_ms = c.end_ms;
        }
        prev = c.start_ms;
        off = next;
    }
    if (off != len) {
        return list_fail(info, NP_CAPTION_LIST_TRAILING, off);
    }
    info->size = (uint32_t)len;
    info->hash = np_caption_list_hash(list, len);
    info->pieces = np_caption_pieces(info->size);
    return 0;
}

/* ---------------- messages ---------------- */

static bool session_ok(uint8_t s)
{
    return s >= 1 && s <= NP_CAPTION_MAX_SESSIONS;
}

/* PIECE fields: the size, the count it gives, the index and the data length of that piece. */
static bool piece_ok(uint32_t size, uint16_t index, uint16_t count, size_t data_len)
{
    if (size < NP_CAPTION_LIST_HDR || size > NP_CAPTION_LIST_MAX || count != np_caption_pieces(size) ||
        index >= count) {
        return false;
    }
    size_t want = index + 1u < count ? NP_CAPTION_PIECE_DATA : size - (size_t)index * NP_CAPTION_PIECE_DATA;
    return data_len == want;
}

static bool timeline_ok(const np_caption_msg_t *m)
{
    if (m->state > NP_CAPTION_PAUSED || m->reason > NP_CAPTION_REASON_STOP || m->n > NP_MAX_STREAMS ||
        m->rate > NP_CAPTION_RATE_MAX || (m->flags & ~(NP_CAPTION_FLAG_APPROX | NP_CAPTION_FLAG_STALE)) != 0) {
        return false;
    }
    for (unsigned i = 0; i < m->n; i++) {
        if (m->stream[i] < 1 || m->stream[i] > NP_MAX_STREAMS || (i > 0 && m->stream[i] <= m->stream[i - 1])) {
            return false;
        }
    }
    return true;
}

static bool live_ok(const np_caption_msg_t *m)
{
    if (m->id == 0 || m->show_ms > NP_CAPTION_LIVE_SHOW_MAX_MS || m->cue.kind > NP_CAPTION_CUE_MUSIC ||
        (m->flags & ~NP_CAPTION_FLAG_CLEAR) != 0) {
        return false;
    }
    if (m->flags & NP_CAPTION_FLAG_CLEAR) {
        return m->cue.speaker_len == 0 && m->cue.line1_len == 0 && m->cue.line2_len == 0;
    }
    return cue_text_ok(&m->cue);
}

int np_caption_msg_build(const np_caption_msg_t *m, uint8_t *out, size_t cap)
{
    if (m == NULL || out == NULL || !session_ok(m->session)) {
        return NP_ERR_INVALID;
    }
    size_t body;
    switch (m->type) {
        case NP_CAPTION_PIECE:
            if (m->data == NULL || !piece_ok(m->size, m->index, m->count, m->data_len)) {
                return NP_ERR_INVALID;
            }
            body = NP_CAPTION_PIECE_HDR + m->data_len;
            break;
        case NP_CAPTION_TIMELINE:
            if (!timeline_ok(m)) {
                return NP_ERR_INVALID;
            }
            body = NP_CAPTION_TIMELINE_HDR + (size_t)m->n * NP_CAPTION_TIMELINE_ENTRY;
            break;
        case NP_CAPTION_LIVE:
            if (!live_ok(m)) {
                return NP_ERR_INVALID;
            }
            body = NP_CAPTION_LIVE_HDR + (size_t)m->cue.speaker_len + m->cue.line1_len + m->cue.line2_len;
            break;
        default:
            return NP_ERR_INVALID;
    }
    if (cap < body + NP_CAPTION_CHECK_LEN) {
        return NP_ERR_NOSPACE;
    }
    memset(out, 0, body);
    memcpy(out, msg_magic, sizeof msg_magic);
    out[3] = NP_CAPTION_VERSION;
    out[4] = m->type;
    out[5] = m->session;
    if (m->type == NP_CAPTION_PIECE) {
        put_be64(&out[8], m->hash);
        np_put_be32(&out[16], m->size);
        np_put_be16(&out[20], m->index);
        np_put_be16(&out[22], m->count);
        memcpy(&out[NP_CAPTION_PIECE_HDR], m->data, m->data_len);
    } else if (m->type == NP_CAPTION_TIMELINE) {
        out[6] = m->state;
        out[7] = m->flags;
        out[8] = m->reason;
        out[9] = m->n;
        np_put_be32(&out[12], m->film);
        np_put_be32(&out[16], m->seq);
        np_put_be32(&out[20], m->position_ms);
        np_put_be32(&out[24], m->rate);
        for (unsigned i = 0; i < m->n; i++) {
            uint8_t *e = &out[NP_CAPTION_TIMELINE_HDR + i * NP_CAPTION_TIMELINE_ENTRY];
            e[0] = m->stream[i];
            np_put_be32(&e[4], m->rtp_ts[i]);
        }
    } else {
        out[6] = m->cue.kind;
        out[7] = m->flags;
        np_put_be32(&out[8], m->id);
        np_put_be32(&out[12], m->show_ms);
        out[16] = m->cue.speaker_len;
        out[17] = m->cue.line1_len;
        out[18] = m->cue.line2_len;
        if (m->cue.line1_len != 0) {
            put_text(&out[NP_CAPTION_LIVE_HDR], &m->cue);
        }
    }
    np_put_be32(&out[body], np_crc32(out, body));
    return (int)(body + NP_CAPTION_CHECK_LEN);
}

static int parse(const uint8_t *in, size_t len, np_caption_msg_t *m)
{
    if (len < 6 + NP_CAPTION_CHECK_LEN || memcmp(in, msg_magic, sizeof msg_magic) != 0 || !session_ok(in[5])) {
        return NP_ERR_MALFORMED;
    }
    size_t body = len - NP_CAPTION_CHECK_LEN;
    if (np_get_be32(&in[body]) != np_crc32(in, body)) {
        return NP_ERR_MALFORMED;
    }
    m->version = in[3];
    m->type = in[4];
    m->session = in[5];
    switch (m->type) {
        case NP_CAPTION_PIECE:
            if (body < NP_CAPTION_PIECE_HDR) {
                return NP_ERR_MALFORMED;
            }
            m->hash = get_be64(&in[8]);
            m->size = np_get_be32(&in[16]);
            m->index = np_get_be16(&in[20]);
            m->count = np_get_be16(&in[22]);
            m->data = &in[NP_CAPTION_PIECE_HDR];
            m->data_len = (uint16_t)(body - NP_CAPTION_PIECE_HDR);
            return piece_ok(m->size, m->index, m->count, body - NP_CAPTION_PIECE_HDR) ? 0 : NP_ERR_MALFORMED;
        case NP_CAPTION_TIMELINE:
            if (body < NP_CAPTION_TIMELINE_HDR) {
                return NP_ERR_MALFORMED;
            }
            m->state = in[6];
            m->flags = in[7];
            m->reason = in[8];
            m->n = in[9];
            m->film = np_get_be32(&in[12]);
            m->seq = np_get_be32(&in[16]);
            m->position_ms = np_get_be32(&in[20]);
            m->rate = np_get_be32(&in[24]);
            if (m->n > NP_MAX_STREAMS || body != NP_CAPTION_TIMELINE_HDR + (size_t)m->n * NP_CAPTION_TIMELINE_ENTRY) {
                return NP_ERR_MALFORMED;
            }
            for (unsigned i = 0; i < m->n; i++) {
                const uint8_t *e = &in[NP_CAPTION_TIMELINE_HDR + i * NP_CAPTION_TIMELINE_ENTRY];
                m->stream[i] = e[0];
                m->rtp_ts[i] = np_get_be32(&e[4]);
            }
            return timeline_ok(m) ? 0 : NP_ERR_MALFORMED;
        case NP_CAPTION_LIVE: {
            if (body < NP_CAPTION_LIVE_HDR) {
                return NP_ERR_MALFORMED;
            }
            m->cue.kind = in[6];
            m->flags = in[7];
            m->id = np_get_be32(&in[8]);
            m->show_ms = np_get_be32(&in[12]);
            m->cue.speaker_len = in[16];
            m->cue.line1_len = in[17];
            m->cue.line2_len = in[18];
            size_t text = (size_t)m->cue.speaker_len + m->cue.line1_len + m->cue.line2_len;
            if (body != NP_CAPTION_LIVE_HDR + text) {
                return NP_ERR_MALFORMED;
            }
            const char *t = (const char *)&in[NP_CAPTION_LIVE_HDR];
            m->cue.speaker = m->cue.speaker_len != 0 ? t : NULL;
            m->cue.line1 = m->cue.line1_len != 0 ? t + m->cue.speaker_len : NULL;
            m->cue.line2 = m->cue.line2_len != 0 ? t + m->cue.speaker_len + m->cue.line1_len : NULL;
            return live_ok(m) ? 0 : NP_ERR_MALFORMED;
        }
        default:
            return NP_ERR_MALFORMED;
    }
}

int np_caption_msg_parse(const uint8_t *in, size_t len, np_caption_msg_t *m)
{
    if (m == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(m, 0, sizeof *m);
    if (in == NULL) {
        return NP_ERR_MALFORMED;
    }
    int r = parse(in, len, m);
    if (r != 0) {
        memset(m, 0, sizeof *m);
    }
    return r;
}

bool np_caption_film_ms(const np_caption_msg_t *t, uint8_t stream, uint32_t ts, int64_t *film_ms)
{
    if (t == NULL || film_ms == NULL || t->type != NP_CAPTION_TIMELINE || t->state == NP_CAPTION_STOPPED) {
        return false;
    }
    for (unsigned i = 0; i < t->n && i < NP_MAX_STREAMS; i++) {
        if (t->stream[i] != stream) {
            continue;
        }
        if (t->state == NP_CAPTION_PAUSED) {
            *film_ms = t->position_ms;
            return true;
        }
        int64_t num = (int64_t)(int32_t)(ts - t->rtp_ts[i]) * (int64_t)t->rate;
        const int64_t den = 48 * (int64_t)NP_CAPTION_RATE_ONE; /* 3145728: 48 samples per ms, 16.16 */
        int64_t q = num / den;
        if (num % den != 0 && num < 0) {
            q--; /* floor */
        }
        *film_ms = (int64_t)t->position_ms + q;
        return true;
    }
    return false;
}

/* ---------------- the assembler ---------------- */

void np_caption_asm_init(np_caption_asm_t *a, uint8_t *buf, size_t cap)
{
    if (a == NULL) {
        return;
    }
    memset(a, 0, sizeof *a);
    a->buf = buf;
    a->cap = buf != NULL ? cap : 0;
}

np_caption_asm_result_t np_caption_asm_piece(np_caption_asm_t *a, const np_caption_msg_t *p)
{
    if (a == NULL || p == NULL || p->type != NP_CAPTION_PIECE || p->data == NULL ||
        !piece_ok(p->size, p->index, p->count, p->data_len)) {
        return NP_CAPTION_ASM_IGNORED;
    }
    if (p->size > a->cap) {
        return NP_CAPTION_ASM_TOO_BIG;
    }
    np_caption_asm_result_t started = NP_CAPTION_ASM_ADDED;
    if (a->hash != p->hash || a->size != p->size) {
        a->hash = p->hash;
        a->size = p->size;
        a->count = p->count;
        a->have = 0;
        a->complete = false;
        memset(a->got, 0, sizeof a->got);
        started = NP_CAPTION_ASM_STARTED;
    }
    uint8_t bit = (uint8_t)(1u << (p->index % 8u));
    if (a->complete || (a->got[p->index / 8u] & bit)) {
        return NP_CAPTION_ASM_DUPLICATE;
    }
    memcpy(&a->buf[(size_t)p->index * NP_CAPTION_PIECE_DATA], p->data, p->data_len);
    a->got[p->index / 8u] |= bit;
    a->have++;
    if (a->have < a->count) {
        return started;
    }
    np_caption_list_t info;
    if (np_caption_list_hash(a->buf, a->size) == a->hash && np_caption_list_check(a->buf, a->size, &info) == 0) {
        a->complete = true;
        return NP_CAPTION_ASM_COMPLETE;
    }
    a->hash = 0; /* a piece of the next round starts it again */
    a->size = 0;
    a->have = 0;
    memset(a->got, 0, sizeof a->got);
    return NP_CAPTION_ASM_BAD;
}

/* ---------------- names ---------------- */

const char *np_caption_type_name(uint8_t type)
{
    static const char *const n[] = {NULL, "piece", "timeline", "live"};
    return type < sizeof n / sizeof n[0] ? n[type] : NULL;
}

const char *np_caption_kind_name(uint8_t kind)
{
    static const char *const n[] = {NULL, "subtitles", "sdh", "live", "ad"};
    return kind < sizeof n / sizeof n[0] ? n[kind] : NULL;
}

const char *np_caption_cue_kind_name(uint8_t kind)
{
    static const char *const n[] = {"dialogue", "sound", "music", "description"};
    return kind < sizeof n / sizeof n[0] ? n[kind] : NULL;
}

const char *np_caption_state_name(uint8_t state)
{
    static const char *const n[] = {"stopped", "playing", "paused"};
    return state < sizeof n / sizeof n[0] ? n[state] : NULL;
}

const char *np_caption_reason_name(uint8_t reason)
{
    static const char *const n[] = {"tick", "seek", "pause", "play", "film", "play_now", "stop"};
    return reason < sizeof n / sizeof n[0] ? n[reason] : NULL;
}

const char *np_caption_error_name(uint8_t error)
{
    static const char *const n[] = {"ok", "size", "header", "truncated", "times", "order", "kind", "text", "trailing"};
    return error < sizeof n / sizeof n[0] ? n[error] : NULL;
}
