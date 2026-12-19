/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "net_proto.h"

#include "np_internal.h"

int np_rtp_pack(const np_rtp_header_t *h, uint8_t *out, size_t cap)
{
    if (h == NULL || out == NULL || h->payload_type > 127) {
        return NP_ERR_INVALID;
    }
    if (cap < NP_RTP_HEADER_LEN) {
        return NP_ERR_NOSPACE;
    }
    out[0] = 0x80; /* V=2, P=0, X=0, CC=0 */
    out[1] = (uint8_t)((h->marker ? 0x80 : 0x00) | h->payload_type);
    np_put_be16(&out[2], h->seq);
    np_put_be32(&out[4], h->timestamp);
    np_put_be32(&out[8], h->ssrc);
    return NP_RTP_HEADER_LEN;
}

int np_rtp_parse(const uint8_t *in, size_t len, np_rtp_header_t *h, size_t *payload_off)
{
    if (in == NULL || h == NULL || len < NP_RTP_HEADER_LEN || (in[0] >> 6) != 2) {
        return NP_ERR_MALFORMED;
    }
    size_t off = NP_RTP_HEADER_LEN + 4u * (in[0] & 0x0Fu);
    if (off > len) {
        return NP_ERR_MALFORMED;
    }
    if (in[0] & 0x10) { /* header extension */
        if (off + 4 > len) {
            return NP_ERR_MALFORMED;
        }
        off += 4u + 4u * np_get_be16(&in[off + 2]);
        if (off > len) {
            return NP_ERR_MALFORMED;
        }
    }
    h->marker = (in[1] & 0x80) != 0;
    h->payload_type = in[1] & 0x7F;
    h->seq = np_get_be16(&in[2]);
    h->timestamp = np_get_be32(&in[4]);
    h->ssrc = np_get_be32(&in[8]);
    if (payload_off != NULL) {
        *payload_off = off;
    }
    return 0;
}

void np_rtp_stream_init(np_rtp_stream_t *s, uint8_t payload_type, uint32_t ts_step, np_rng_fn rng, void *ctx)
{
    s->payload_type = payload_type;
    s->ts_step = ts_step;
    s->ssrc = rng != NULL ? rng(ctx) : 0x12345678u;
    s->next_seq = (uint16_t)(rng != NULL ? rng(ctx) : 0u);
    s->next_ts = rng != NULL ? rng(ctx) : 0u;
    s->first = true;
}

int np_rtp_stream_next(np_rtp_stream_t *s, uint8_t *out, size_t cap)
{
    np_rtp_header_t h = {
        .marker = s->first,
        .payload_type = s->payload_type,
        .seq = s->next_seq,
        .timestamp = s->next_ts,
        .ssrc = s->ssrc,
    };
    int n = np_rtp_pack(&h, out, cap);
    if (n > 0) {
        s->first = false;
        s->next_seq++;
        s->next_ts += s->ts_step;
    }
    return n;
}

void np_rtp_stream_skip(np_rtp_stream_t *s, uint32_t packets)
{
    s->next_ts += packets * s->ts_step;
}

bool np_rtp_seq_newer(uint16_t a, uint16_t b)
{
    return a != b && (uint16_t)(a - b) < 0x8000u;
}
