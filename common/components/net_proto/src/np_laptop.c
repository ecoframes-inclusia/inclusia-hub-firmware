/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Laptop-encoded streams (ADR-0023): the messages between the show laptop and the hub's laptop input port, with their
 * SipHash-2-4 tags. Rules in docs/multicast.md "Laptop-encoded streams". */
#include "net_proto.h"

#include <string.h>

#include "np_internal.h"

static const uint8_t magic[3] = {0x41, 0x43, 0x4C}; /* "ACL" */

static void put_be64(uint8_t *p, uint64_t v)
{
    np_put_be32(p, (uint32_t)(v >> 32));
    np_put_be32(p + 4, (uint32_t)v);
}

static uint64_t get_be64(const uint8_t *p)
{
    return ((uint64_t)np_get_be32(p) << 32) | np_get_be32(p + 4);
}

static bool hello_type(uint8_t t)
{
    return t == NP_LAPTOP_HELLO || t == NP_LAPTOP_BYE;
}

static bool known_type(uint8_t t)
{
    return t == NP_LAPTOP_AUDIO || hello_type(t) || t == NP_LAPTOP_STATUS;
}

uint32_t np_opus_frame_samples(const uint8_t *pkt, size_t len)
{
    if (pkt == NULL || len < 1 || (pkt[0] & 0x07u) != 0) {
        return 0; /* empty, stereo (s bit) or more than one frame (code 1-3) */
    }
    unsigned config = pkt[0] >> 3;
    static const uint16_t silk[4] = {480, 960, 1920, 2880}; /* 10, 20, 40, 60 ms */
    static const uint16_t celt[4] = {120, 240, 480, 960};   /* 2.5, 5, 10, 20 ms */
    if (config < 12) {
        return silk[config % 4];
    }
    if (config < 16) {
        return config % 2 ? 960 : 480; /* hybrid: 10, 20 ms */
    }
    return celt[config % 4];
}

/* Stereo (added 2026-10-28, ADR-0036): docs/multicast.md "Stereo streams". */
uint8_t np_opus_channels(const uint8_t *pkt, size_t len)
{
    if (pkt == NULL || len < 1) {
        return 0;
    }
    return (pkt[0] & NP_OPUS_TOC_STEREO) ? 2u : 1u;
}

uint32_t np_opus_frame_samples_ch(const uint8_t *pkt, size_t len, uint8_t channels)
{
    if ((channels != 1 && channels != 2) || np_opus_channels(pkt, len) != channels) {
        return 0;
    }
    uint8_t toc = (uint8_t)(pkt[0] & ~NP_OPUS_TOC_STEREO); /* the same frame sizes as mono */
    return np_opus_frame_samples(&toc, 1);
}

uint16_t np_opus_cbr_bytes(unsigned kbps)
{
    if (kbps == 0 || kbps > NP_AIRTIME_KBPS_MAX) {
        return 0;
    }
    return (uint16_t)((kbps * 20u + 7u) / 8u);
}

bool np_opus_silence_ok(const uint8_t *pkt, size_t len, unsigned kbps, uint8_t channels)
{
    const uint16_t n = np_opus_cbr_bytes(kbps);
    if (pkt == NULL || n == 0 || len != n || (channels != 1 && channels != 2)) {
        return false;
    }
    return pkt[0] == (channels == 2 ? NP_OPUS_TOC_SILENCE_STEREO : NP_OPUS_TOC_SILENCE_MONO);
}

static void put_tag(const uint8_t key[16], uint8_t *out, size_t body)
{
    put_be64(out + body, np_siphash24(key, out, body));
}

int np_laptop_build(const np_laptop_msg_t *m, const uint8_t key[16], uint8_t *out, size_t cap)
{
    if (m == NULL || out == NULL || !known_type(m->type)) {
        return NP_ERR_INVALID;
    }
    const bool untagged = m->type == NP_LAPTOP_STATUS && m->code == NP_LAPTOP_CODE_BAD_KEY;
    if (key == NULL && !untagged) {
        return NP_ERR_INVALID;
    }
    if (m->type != NP_LAPTOP_STATUS && m->epoch == 0) {
        return NP_ERR_INVALID;
    }
    size_t len = NP_LAPTOP_MSG_LEN;
    if (m->type == NP_LAPTOP_AUDIO) {
        if (m->stream == 0 || m->stream > NP_LAPTOP_MAX_STREAMS || m->payload == NULL || m->payload_len == 0 ||
            m->payload_len > NP_LAPTOP_PAYLOAD_MAX || m->lookahead > NP_LAPTOP_LOOKAHEAD_MAX) {
            return NP_ERR_INVALID;
        }
        len = NP_LAPTOP_AUDIO_HDR + m->payload_len + NP_LAPTOP_TAG_LEN;
    } else if (hello_type(m->type) &&
               (m->lookahead > NP_LAPTOP_LOOKAHEAD_MAX || strnlen(m->name, sizeof m->name) > NP_LAPTOP_NAME_MAX)) {
        return NP_ERR_INVALID;
    }
    if (cap < len) {
        return NP_ERR_NOSPACE;
    }
    memset(out, 0, len);
    memcpy(out, magic, sizeof magic);
    out[3] = NP_LAPTOP_VERSION;
    out[4] = m->type;
    if (m->type == NP_LAPTOP_AUDIO) {
        out[5] = m->stream;
        out[6] = m->codec;
        out[7] = m->flags;
        np_put_be32(&out[8], m->epoch);
        put_be64(&out[12], m->position);
        np_put_be32(&out[20], m->seq);
        np_put_be16(&out[24], m->lookahead);
        np_put_be16(&out[26], m->payload_len);
        memcpy(&out[NP_LAPTOP_AUDIO_HDR], m->payload, m->payload_len);
        put_tag(key, out, NP_LAPTOP_AUDIO_HDR + m->payload_len);
    } else if (hello_type(m->type)) {
        out[5] = m->flags;
        out[6] = m->codec;
        np_put_be32(&out[8], m->epoch);
        put_be64(&out[12], m->position);
        np_put_be32(&out[20], m->streams);
        np_put_be16(&out[24], m->lookahead);
        memcpy(&out[28], m->name, strnlen(m->name, sizeof m->name));
        put_tag(key, out, NP_LAPTOP_MSG_LEN - NP_LAPTOP_TAG_LEN);
    } else {
        out[5] = m->code;
        out[6] = m->flags;
        out[7] = m->hub_encode_max;
        np_put_be32(&out[8], m->epoch);
        np_put_be32(&out[12], m->offset_us);
        np_put_be32(&out[16], m->want);
        np_put_be32(&out[20], m->standby);
        np_put_be16(&out[24], m->timeout_ms);
        out[26] = m->streams_max;
        out[27] = m->capacity;
        for (int s = 0; s < NP_LAPTOP_MAX_STREAMS; s++) {
            /* the card's streams read "hub" on the laptop wire (values 0..3 only, 2026-10-25) */
            out[28 + 2 * s] = m->source[s] == NP_LAPTOP_SRC_ENCODER ? (uint8_t)NP_LAPTOP_SRC_HUB : m->source[s];
            out[29 + 2 * s] = m->health[s];
        }
        if (!untagged) {
            put_tag(key, out, NP_LAPTOP_MSG_LEN - NP_LAPTOP_TAG_LEN);
        }
    }
    return (int)len;
}

int np_laptop_parse(const uint8_t *in, size_t len, const uint8_t key[16], np_laptop_msg_t *m)
{
    if (m == NULL) {
        return NP_ERR_MALFORMED;
    }
    memset(m, 0, sizeof *m);
    if (in == NULL || len < 5 || memcmp(in, magic, sizeof magic) != 0 || !known_type(in[4])) {
        return NP_ERR_MALFORMED;
    }
    const uint8_t type = in[4];
    size_t body;
    if (type == NP_LAPTOP_AUDIO) {
        if (len < NP_LAPTOP_AUDIO_MIN) {
            return NP_ERR_MALFORMED;
        }
        uint16_t pl = np_get_be16(&in[26]);
        /* codec 2 (ADR-0036): one 20 ms stereo frame; any other codec value: mono, as before */
        const uint8_t ch = in[6] == NP_LAPTOP_CODEC_OPUS_STEREO ? 2u : 1u;
        if (pl == 0 || pl > NP_LAPTOP_PAYLOAD_MAX || len != (size_t)NP_LAPTOP_AUDIO_HDR + pl + NP_LAPTOP_TAG_LEN ||
            in[5] == 0 || in[5] > NP_LAPTOP_MAX_STREAMS || np_get_be32(&in[8]) == 0 ||
            np_opus_frame_samples_ch(&in[NP_LAPTOP_AUDIO_HDR], pl, ch) != NP_LAPTOP_FRAME) {
            return NP_ERR_MALFORMED;
        }
        body = NP_LAPTOP_AUDIO_HDR + pl;
    } else {
        if (len < NP_LAPTOP_MSG_LEN || (hello_type(type) && np_get_be32(&in[8]) == 0)) {
            return NP_ERR_MALFORMED;
        }
        body = NP_LAPTOP_MSG_LEN - NP_LAPTOP_TAG_LEN;
    }
    const bool untagged = type == NP_LAPTOP_STATUS && in[5] == NP_LAPTOP_CODE_BAD_KEY;
    if (!untagged && (key == NULL || get_be64(in + body) != np_siphash24(key, in, body))) {
        return NP_ERR_TAG;
    }
    m->version = in[3];
    m->type = type;
    m->authentic = !untagged;
    if (type == NP_LAPTOP_AUDIO) {
        m->stream = in[5];
        m->codec = in[6];
        m->flags = in[7];
        m->epoch = np_get_be32(&in[8]);
        m->position = get_be64(&in[12]);
        m->seq = np_get_be32(&in[20]);
        m->lookahead = np_get_be16(&in[24]);
        m->payload_len = np_get_be16(&in[26]);
        m->payload = &in[NP_LAPTOP_AUDIO_HDR];
    } else if (hello_type(type)) {
        m->flags = in[5];
        m->codec = in[6];
        m->epoch = np_get_be32(&in[8]);
        m->position = get_be64(&in[12]);
        m->streams = np_get_be32(&in[20]);
        m->lookahead = np_get_be16(&in[24]);
        memcpy(m->name, &in[28], NP_LAPTOP_NAME_MAX); /* NUL-padded; m->name has one more byte, zeroed above */
    } else {
        m->code = in[5];
        m->flags = in[6];
        m->hub_encode_max = in[7];
        m->epoch = np_get_be32(&in[8]);
        m->offset_us = np_get_be32(&in[12]);
        m->want = np_get_be32(&in[16]);
        m->standby = np_get_be32(&in[20]);
        m->timeout_ms = np_get_be16(&in[24]);
        m->streams_max = in[26];
        m->capacity = in[27];
        for (int s = 0; s < NP_LAPTOP_MAX_STREAMS; s++) {
            m->source[s] = in[28 + 2 * s];
            m->health[s] = in[29 + 2 * s];
        }
    }
    return 0;
}

const char *np_laptop_type_name(uint8_t type)
{
    switch (type) {
        case NP_LAPTOP_AUDIO:
            return "audio";
        case NP_LAPTOP_HELLO:
            return "hello";
        case NP_LAPTOP_BYE:
            return "bye";
        case NP_LAPTOP_STATUS:
            return "status";
        default:
            return NULL;
    }
}

const char *np_laptop_code_name(uint8_t code)
{
    static const char *const names[] = {"ok", "off", "bad_key", "bad_codec", "version"};
    return code < sizeof names / sizeof names[0] ? names[code] : NULL;
}

const char *np_laptop_source_name(uint8_t source)
{
    static const char *const names[] = {"off", "hub", "laptop", "none", "encoder"};
    return source < sizeof names / sizeof names[0] ? names[source] : NULL;
}

const char *np_laptop_health_name(uint8_t health)
{
    static const char *const names[] = {"ok", "waiting", "late", "missing", "unmapped", "overload"};
    return health < sizeof names / sizeof names[0] ? names[health] : NULL;
}

/* ---- Encoder-card streams (2026-10-25, ADR-0035; docs/multicast.md "Encoder-card streams") ---- */

/* A plan without the card: the laptop rule (docs/multicast.md "The source rule", "Sixteen streams") over the streams
 * of `among` (the streams sent that the card does not take). */
static void plan_without_card(const np_encsrc_in_t *in, uint16_t among, uint8_t *source)
{
    unsigned hub = 0;
    for (int i = 0; i < NP_MAX_STREAMS; i++) {
        uint16_t bit = (uint16_t)(1u << i);
        if (!(among & bit)) {
            continue;
        }
        bool feed = (in->hub_feeds & bit) != 0;
        if (feed && (!in->laptop_on || in->k == 0 || hub < in->k)) {
            source[i] = NP_LAPTOP_SRC_HUB;
            hub++;
        } else if (in->laptop_on) {
            source[i] = NP_LAPTOP_SRC_LAPTOP;
        } else {
            source[i] = NP_LAPTOP_SRC_OFF; /* no hub feed, no laptop: ends */
        }
    }
}

int np_encsrc_rule(const np_encsrc_in_t *in, np_encsrc_t *out)
{
    memset(out, 0, sizeof *out);
    if (in == NULL || in->moment > NP_ENCSRC_BACK || in->k > NP_MAX_STREAMS) {
        return NP_ERR_INVALID;
    }
    if (in->moment != NP_ENCSRC_PLAN) {
        for (int i = 0; i < NP_MAX_STREAMS; i++) {
            if (in->now[i] > NP_LAPTOP_SRC_ENCODER) {
                return NP_ERR_INVALID;
            }
        }
    }
    uint8_t *src = out->source;
    if (in->moment == NP_ENCSRC_PLAN) {
        uint16_t card = in->encoder ? (uint16_t)(in->sent & in->enc_feeds) : 0;
        plan_without_card(in, (uint16_t)(in->sent & ~card), src);
        for (int i = 0; i < NP_MAX_STREAMS; i++) {
            if (card & (1u << i)) {
                src[i] = NP_LAPTOP_SRC_ENCODER;
            }
        }
    } else if (in->moment == NP_ENCSRC_LOST) {
        uint8_t plan[NP_MAX_STREAMS] = {0};
        plan_without_card(in, in->sent, plan);
        for (int i = 0; i < NP_MAX_STREAMS; i++) {
            if (!(in->sent & (1u << i))) {
                continue;
            }
            if (in->now[i] != NP_LAPTOP_SRC_ENCODER) {
                src[i] = in->now[i] == NP_LAPTOP_SRC_NONE ? (uint8_t)NP_LAPTOP_SRC_LAPTOP : in->now[i];
            } else if (plan[i] == NP_LAPTOP_SRC_LAPTOP && !in->laptop_present) {
                /* no laptop: the hub takes every stream it has a feed for (K is not a cap then); the others have
                   nobody to fill them and their announcement ends */
                src[i] = (in->hub_feeds & (1u << i)) ? (uint8_t)NP_LAPTOP_SRC_HUB : (uint8_t)NP_LAPTOP_SRC_OFF;
            } else {
                src[i] = plan[i];
            }
        }
    } else { /* BACK: idle roles only */
        for (int i = 0; i < NP_MAX_STREAMS; i++) {
            uint16_t bit = (uint16_t)(1u << i);
            if (!(in->sent & bit)) {
                continue;
            }
            bool idle = in->now[i] == NP_LAPTOP_SRC_OFF || in->now[i] == NP_LAPTOP_SRC_NONE;
            if (in->encoder && idle && (in->enc_feeds & bit)) {
                src[i] = NP_LAPTOP_SRC_ENCODER;
            } else {
                src[i] = in->now[i] == NP_LAPTOP_SRC_NONE ? (uint8_t)NP_LAPTOP_SRC_LAPTOP : in->now[i];
            }
        }
    }
    for (int i = 0; i < NP_MAX_STREAMS; i++) {
        uint16_t bit = (uint16_t)(1u << i);
        switch (src[i]) {
        case NP_LAPTOP_SRC_ENCODER: out->encoder |= bit; break;
        case NP_LAPTOP_SRC_HUB: out->hub |= bit; break;
        case NP_LAPTOP_SRC_LAPTOP: out->laptop |= bit; break;
        default:
            if (in->sent & bit) {
                out->ended |= bit;
            }
            break;
        }
        uint8_t was = in->now[i] == NP_LAPTOP_SRC_NONE ? (uint8_t)NP_LAPTOP_SRC_LAPTOP : in->now[i];
        if (was != src[i]) {
            out->changed |= bit;
        }
    }
    /* Stereo (ADR-0036): who sends a stereo stream does not change; whether its packets are stereo does */
    const uint16_t stereo = (uint16_t)(in->stereo & (out->encoder | out->hub | out->laptop));
    out->stereo_sent = (uint16_t)(stereo & ((out->encoder & in->enc_stereo) | (in->laptop_stereo ? out->laptop : 0u)));
    out->as_mono = (uint16_t)(stereo & ~out->stereo_sent);
    return 0;
}

const char *np_encsrc_moment_name(uint8_t moment)
{
    static const char *const names[] = {"plan", "lost", "back"};
    return moment < sizeof names / sizeof names[0] ? names[moment] : NULL;
}
