/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_feed.h"

#include <string.h>

#include "dsp_format.h"

void hub_feed_pack_outputs(const int16_t *bus0, const int16_t *bus1, int16_t *out4, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        out4[i * HUB_FEED_OUTPUTS + 0] = bus0[i * 2];
        out4[i * HUB_FEED_OUTPUTS + 1] = bus0[i * 2 + 1];
        out4[i * HUB_FEED_OUTPUTS + 2] = bus1[i * 2];
        out4[i * HUB_FEED_OUTPUTS + 3] = bus1[i * 2 + 1];
    }
}

void hub_feed_pack_streams(const int16_t *bus0, const int16_t *bus1, const int16_t *phone, int16_t *out8,
                           uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        int16_t *o = out8 + (size_t)i * HUB_FEED_STREAMS;
        o[0] = bus0[i * 2];
        o[1] = bus0[i * 2 + 1];
        o[2] = bus1[i * 2];
        o[3] = bus1[i * 2 + 1];
        memcpy(o + HUB_FEED_OUTPUTS, phone + (size_t)i * HUB_FEED_PHONE, HUB_FEED_PHONE * sizeof(int16_t));
    }
}

void hub_feed_line_streams(hub_delay_line_t *l, const int16_t *bus0, const int16_t *bus1, const int16_t *phone,
                           uint32_t n)
{
    int16_t *first = NULL;
    int16_t *second = NULL;
    const uint32_t n1 = hub_delay_line_spans(l, n, &first, &second);
    hub_feed_pack_streams(bus0, bus1, phone, first, n1);
    if (second != NULL) {
        hub_feed_pack_streams(bus0 + (size_t)n1 * 2, bus1 + (size_t)n1 * 2, phone + (size_t)n1 * HUB_FEED_PHONE, second,
                              n - n1);
    }
    hub_delay_line_commit(l, n);
}

void hub_feed_narrow(const int16_t *in8, int16_t *out4, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        memcpy(out4 + (size_t)i * HUB_FEED_OUTPUTS, in8 + (size_t)i * HUB_FEED_STREAMS,
               HUB_FEED_OUTPUTS * sizeof(int16_t));
    }
}

void hub_feed_unpack_buses(const int16_t *in8, int16_t *bus0, int16_t *bus1, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        const int16_t *f = in8 + (size_t)i * HUB_FEED_STREAMS;
        bus0[i * 2] = f[0];
        bus0[i * 2 + 1] = f[1];
        bus1[i * 2] = f[2];
        bus1[i * 2 + 1] = f[3];
    }
}

void hub_feed_pack_wide_s16(const int16_t *bus0, const int16_t *bus1, const int16_t *phone, uint32_t phone_w,
                            int32_t *out16, uint32_t n)
{
    if (phone_w > HUB_FEED_PHONE_ALL) {
        phone_w = HUB_FEED_PHONE_ALL;
    }
    for (uint32_t i = 0; i < n; i++) {
        int32_t *o = out16 + (size_t)i * HUB_FEED_WIDE;
        o[0] = (int32_t)bus0[i * 2] * 65536;
        o[1] = (int32_t)bus0[i * 2 + 1] * 65536;
        o[2] = (int32_t)bus1[i * 2] * 65536;
        o[3] = (int32_t)bus1[i * 2 + 1] * 65536;
        const int16_t *p = phone + (size_t)i * phone_w;
        for (uint32_t j = 0; j < HUB_FEED_PHONE_ALL; j++) {
            o[HUB_FEED_OUTPUTS + j] = j < phone_w ? (int32_t)p[j] * 65536 : 0;
        }
    }
}

void hub_feed_pack_wide_s32(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                            int32_t *out16, uint32_t n)
{
    if (phone_w > HUB_FEED_PHONE_ALL) {
        phone_w = HUB_FEED_PHONE_ALL;
    }
    for (uint32_t i = 0; i < n; i++) {
        int32_t *o = out16 + (size_t)i * HUB_FEED_WIDE;
        o[0] = bus0[i * 2];
        o[1] = bus0[i * 2 + 1];
        o[2] = bus1[i * 2];
        o[3] = bus1[i * 2 + 1];
        memcpy(o + HUB_FEED_OUTPUTS, phone + (size_t)i * phone_w, phone_w * sizeof(int32_t));
        memset(o + HUB_FEED_OUTPUTS + phone_w, 0, (HUB_FEED_PHONE_ALL - phone_w) * sizeof(int32_t));
    }
}

void hub_feed_pack_wide_s32_at(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                               int32_t *out, uint32_t out_w, uint32_t n)
{
    if (phone_w > HUB_FEED_PHONE_ALL) {
        phone_w = HUB_FEED_PHONE_ALL;
    }
    for (uint32_t i = 0; i < n; i++) {
        int32_t *o = out + (size_t)i * out_w;
        o[0] = bus0[i * 2];
        o[1] = bus0[i * 2 + 1];
        o[2] = bus1[i * 2];
        o[3] = bus1[i * 2 + 1];
        memcpy(o + HUB_FEED_OUTPUTS, phone + (size_t)i * phone_w, phone_w * sizeof(int32_t));
        memset(o + HUB_FEED_OUTPUTS + phone_w, 0, (HUB_FEED_PHONE_ALL - phone_w) * sizeof(int32_t));
    }
}

void hub_feed_pack_wide_s32_pairs(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                                  const int32_t *pairs, uint32_t pairs_w, const uint8_t *order, int32_t *out,
                                  uint32_t n)
{
    if (phone_w > HUB_FEED_PHONE_ALL) {
        phone_w = HUB_FEED_PHONE_ALL;
    }
    const uint32_t out_w = HUB_FEED_WIDE + pairs_w;
    for (uint32_t i = 0; i < n; i++) {
        int32_t *o = out + (size_t)i * out_w;
        const int32_t *p = pairs + (size_t)i * pairs_w;
        o[0] = bus0[i * 2];
        o[1] = bus0[i * 2 + 1];
        o[2] = bus1[i * 2];
        o[3] = bus1[i * 2 + 1];
        memcpy(o + HUB_FEED_OUTPUTS, phone + (size_t)i * phone_w, phone_w * sizeof(int32_t));
        memset(o + HUB_FEED_OUTPUTS + phone_w, 0, (HUB_FEED_PHONE_ALL - phone_w) * sizeof(int32_t));
        if (order == NULL) {
            memcpy(o + HUB_FEED_WIDE, p, pairs_w * sizeof(int32_t));
            continue;
        }
        for (uint32_t j = 0; j < pairs_w / 2u; j++) {
            o[HUB_FEED_WIDE + 2u * j] = p[2u * order[j]];
            o[HUB_FEED_WIDE + 2u * j + 1u] = p[2u * order[j] + 1u];
        }
    }
}

void hub_feed_pack_wide_s32_src(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                                const int32_t *in, uint32_t in_w, const uint8_t *src, uint32_t src_n, int32_t *out,
                                uint32_t n)
{
    if (phone_w > HUB_FEED_PHONE_ALL) {
        phone_w = HUB_FEED_PHONE_ALL;
    }
    const uint32_t out_w = HUB_FEED_WIDE + src_n;
    for (uint32_t i = 0; i < n; i++) {
        int32_t *o = out + (size_t)i * out_w;
        const int32_t *x = in + (size_t)i * in_w;
        o[0] = bus0[i * 2];
        o[1] = bus0[i * 2 + 1];
        o[2] = bus1[i * 2];
        o[3] = bus1[i * 2 + 1];
        memcpy(o + HUB_FEED_OUTPUTS, phone + (size_t)i * phone_w, phone_w * sizeof(int32_t));
        memset(o + HUB_FEED_OUTPUTS + phone_w, 0, (HUB_FEED_PHONE_ALL - phone_w) * sizeof(int32_t));
        for (uint32_t c = 0; c < src_n; c++) {
            o[HUB_FEED_WIDE + c] = x[src[c]];
        }
    }
}

uint32_t hub_feed_stereo_ask(uint32_t on, const int hi[2])
{
    uint32_t ask = (1u << HUB_FEED_WIDE) - 1u;
    for (unsigned j = 0; j < 2; j++) {
        const unsigned lo = HUB_FEED_OUTPUTS / 2u + j; /* board B slot j: feed and stream channel 2 + j */
        if (hi[j] < 0 || ((on >> hi[j]) & 1u) == 0) {
            continue; /* board A slot 2 + j silent: the channel is feed 2 + j alone */
        }
        ask &= ~(1u << lo);
        if (((on >> lo) & 1u) == 0) {
            ask |= 1u << hi[j]; /* board A slot 2 + j alone */
        }
    }
    return ask;
}

uint32_t hub_feed_stereo_order(uint32_t picked, const int hi[2], uint8_t order[HUB_FEED_WIDE])
{
    uint32_t chans = 0;
    unsigned j = 0;
    for (unsigned ch = 0; ch < HUB_FEED_WIDE; ch++) {
        unsigned f = ch;
        if (ch >= HUB_FEED_OUTPUTS / 2u && ch < HUB_FEED_OUTPUTS) {
            const int h = hi[ch - HUB_FEED_OUTPUTS / 2u];
            if (h >= 0 && ((picked >> h) & 1u) != 0) {
                f = (unsigned)h;
            }
        }
        if (((picked >> f) & 1u) == 0) {
            continue;
        }
        unsigned rank = 0; /* the router renders the picked feeds in feed order */
        for (uint32_t below = picked & ((1u << f) - 1u); below != 0; below &= below - 1u) {
            rank++;
        }
        order[j++] = (uint8_t)rank;
        chans |= 1u << ch;
    }
    return chans;
}

/* dsp_slot32_to_s16() inline (stall, 2026-10-08: no call per sample in the audio task): round half up,
 * floor((slot + 2^15) / 2^16) as an arithmetic shift, saturated; test_hub_feed.c checks it against the original.
 * In 32 bits (block-cost 2026-10-26: the int64 form took ~16 instructions a sample on the RV32 P4, 3840 samples a
 * block for the raw taps alone): slot + 2^15 overflows only where the result saturates. */
static inline int16_t slot32_to_s16(int32_t slot)
{
    return slot >= 0x7FFF8000 ? INT16_MAX : (int16_t)((slot + 0x8000) >> 16);
}

void hub_feed_s32_to_s16(const int32_t *in, uint32_t in_w, int16_t *out, uint32_t out_w, uint32_t n)
{
    if (in_w == out_w) { /* the raw taps' copy and the buses: one run of samples */
        const size_t total = (size_t)n * out_w;
        for (size_t k = 0; k < total; k++) {
            out[k] = slot32_to_s16(in[k]);
        }
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t c = 0; c < out_w; c++) {
            out[(size_t)i * out_w + c] = slot32_to_s16(in[(size_t)i * in_w + c]);
        }
    }
}
