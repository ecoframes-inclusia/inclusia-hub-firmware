/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Stereo phone streams of net_mcast: the pure part (docs/multicast.md "Stereo streams: the hub's side"). */
#include "mcast_stereo.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "net_proto.h"

uint16_t mcast_stereo_capped(uint16_t want, unsigned max)
{
    uint16_t out = 0;
    for (unsigned i = 0; i < MCAST_STEREO_STREAMS && max > 0; i++) {
        if (want & (1u << i)) {
            out |= (uint16_t)(1u << i);
            max--;
        }
    }
    return out;
}

uint16_t mcast_stereo_card(uint16_t stereo, uint16_t card, uint8_t stereo_max)
{
    return mcast_stereo_capped((uint16_t)(stereo & card), stereo_max);
}

int mcast_stereo_left(uint32_t feeds, unsigned k)
{
    if (k >= MCAST_STEREO_WIDE || ((feeds >> k) & 1u) == 0) {
        return -1;
    }
    unsigned j = 0;
    for (unsigned b = 0; b < k; b++) {
        j += (feeds >> b) & 1u;
    }
    return j < MCAST_STEREO_PAIRS_MAX ? (int)(MCAST_STEREO_WIDE + 2u * j) : -1; /* a later stereo feed stays mono there */
}

uint16_t mcast_stereo_block(const uint8_t chan[MCAST_STEREO_STREAMS], uint16_t want, uint32_t feeds, uint8_t channels,
                            uint8_t chan_out[MCAST_STEREO_STREAMS], uint8_t chan_r[MCAST_STEREO_STREAMS])
{
    uint16_t bits = 0;
    for (unsigned i = 0; i < MCAST_STEREO_STREAMS; i++) {
        chan_out[i] = chan[i];
        chan_r[i] = 0;
        if (!(want & (1u << i)) || chan[i] == MCAST_STEREO_NO_CHANNEL) {
            continue;
        }
        const int l = mcast_stereo_left(feeds, chan[i]);
        if (l < 0 || l + 1 >= (int)channels) {
            continue; /* no pair in this block (a new map between films, or not a stereo feed): its mono mix */
        }
        chan_out[i] = (uint8_t)l;
        chan_r[i] = (uint8_t)(l + 1);
        bits |= (uint16_t)(1u << i);
    }
    return bits;
}

void mcast_stereo_sent(uint16_t stereo, uint16_t sent, uint16_t card, uint16_t enc_stereo, uint16_t laptop,
                       bool laptop_stereo, uint16_t *stereo_sent, uint16_t *as_mono)
{
    const uint16_t st = (uint16_t)(stereo & sent & ((card & enc_stereo) | (laptop_stereo ? laptop : 0u)));
    *stereo_sent = st;
    *as_mono = (uint16_t)(stereo & sent & ~st);
}

void mcast_stereo_channels(uint16_t sent, uint16_t stereo_sent, uint8_t out[MCAST_STEREO_STREAMS])
{
    for (unsigned i = 0; i < MCAST_STEREO_STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        out[i] = !(sent & bit) ? 0u : (stereo_sent & bit) ? 2u : 1u;
    }
}

uint8_t mcast_stereo_card_told(bool stereo_tap, bool adopted, uint8_t told)
{
    return stereo_tap && adopted ? told : 0u;
}

static uint8_t mono_reason(const mcast_stereo_why_t *w, uint16_t bit)
{
    if (!(w->card & bit)) {
        return w->laptop & bit ? MCAST_STEREO_MONO_LAPTOP : MCAST_STEREO_MONO_HUB_ENCODER;
    }
    if (w->mono_cap & bit) {
        return MCAST_STEREO_MONO_CARD_FULL;
    }
    if (w->mono_room & bit) {
        return MCAST_STEREO_MONO_NO_LINK_CHANNEL;
    }
    if (w->asked & bit) {
        return MCAST_STEREO_MONO_NO_PAIR; /* asked, within the cap, and hub_enc names no reason */
    }
    /* not asked: with a room, stereo_max 0 is a full card (16 streams), not one without stereo */
    return w->stereo_max == 0 && w->room_x10 == 0 ? MCAST_STEREO_MONO_CARD_NO_STEREO : MCAST_STEREO_MONO_CARD_FULL;
}

void mcast_stereo_mono_reasons(const mcast_stereo_why_t *w, uint8_t out[MCAST_STEREO_STREAMS])
{
    for (unsigned i = 0; i < MCAST_STEREO_STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        out[i] = w->as_mono & bit ? mono_reason(w, bit) : MCAST_STEREO_MONO_NONE;
    }
}

bool mcast_stereo_hello_ok(uint8_t codec, bool stereo_build)
{
    return codec == NP_LAPTOP_CODEC_OPUS || (stereo_build && codec == NP_LAPTOP_CODEC_OPUS_STEREO);
}

bool mcast_stereo_laptop_frame_ok(uint8_t codec, bool stream_stereo, bool stereo_build)
{
    return codec == NP_LAPTOP_CODEC_OPUS || (stereo_build && stream_stereo && codec == NP_LAPTOP_CODEC_OPUS_STEREO);
}

uint8_t mcast_stereo_cost_x10(uint8_t card_x10, unsigned build_x10)
{
    if (card_x10 >= NP_STEREO_COST_X10_MIN && card_x10 <= NP_STEREO_COST_X10_MAX) {
        return card_x10;
    }
    if (build_x10 >= NP_STEREO_COST_X10_MIN && build_x10 <= NP_STEREO_COST_X10_MAX) {
        return (uint8_t)build_x10;
    }
    return NP_STEREO_COST_X10_DEFAULT;
}

/* Appends to out at *o, never past cap. */
static void __attribute__((format(printf, 4, 5))) put(char *out, size_t cap, size_t *o, const char *fmt, ...)
{
    if (*o + 1 >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *o, cap - *o, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *o += (size_t)n < cap - *o ? (size_t)n : cap - *o - 1;
    }
}

static void put_streams(char *out, size_t cap, size_t *o, uint16_t bits)
{
    const char *sep = "";
    for (unsigned i = 0; i < MCAST_STEREO_STREAMS; i++) {
        if (bits & (1u << i)) {
            put(out, cap, o, "%ss%u", sep, i + 1);
            sep = " ";
        }
    }
    if (!*sep) {
        put(out, cap, o, "-");
    }
}

void mcast_stereo_line(uint16_t stereo, uint16_t stereo_sent, unsigned card_room, uint8_t cost_x10, char *out,
                       size_t cap)
{
    if (cap == 0) {
        return;
    }
    out[0] = '\0';
    if (stereo == 0) {
        return;
    }
    size_t o = 0;
    put_streams(out, cap, &o, stereo);
    put(out, cap, &o, " (sent stereo ");
    put_streams(out, cap, &o, (uint16_t)(stereo & stereo_sent));
    put(out, cap, &o, "; mono ");
    put_streams(out, cap, &o, (uint16_t)(stereo & ~stereo_sent));
    put(out, cap, &o, "), card room %u, K %u.%u", card_room, (unsigned)cost_x10 / 10u, (unsigned)cost_x10 % 10u);
}
