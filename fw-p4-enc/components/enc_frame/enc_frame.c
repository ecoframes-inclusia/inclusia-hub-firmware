/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* enc_frame: the encoder's frames from the hub's blocks (enc_frame.h). Pure C. */
#include "enc_frame.h"

#include <string.h>

#include "router.h"

#define BLK ENC_LINK_BLOCK_FRAMES

/* Sample i of a 24-bit LE planar channel, 24 bits left-aligned in 32 (the tap's format; the low byte 0). */
static inline int32_t sample32(const uint8_t *ch, unsigned i)
{
    const uint8_t *p = ch + i * ENC_LINK_SAMPLE_BYTES;
    return (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
}

/* 24 bits left-aligned -> s16, round half up and saturate: dsp_slot32_to_s16() for these samples (the low byte is
 * 0), without its 64-bit arithmetic (this runs per sample in the link task; host-tested as equal). */
static inline int16_t s16_of(int32_t v32)
{
    const int32_t s = ((v32 >> 8) + 128) >> 8;
    return (int16_t)(s > 32767 ? 32767 : s);
}

void enc_frame_block(const enc_link_a2b_hdr_t *h, const uint8_t *payload, unsigned c, bool stereo, int16_t *dst)
{
    const unsigned width = stereo ? 2u : 1u;
    if (payload == NULL || h == NULL || c >= h->channels) {
        memset(dst, 0, (size_t)BLK * width * sizeof(int16_t));
        return;
    }
    const uint8_t *l = payload + (size_t)c * ENC_LINK_CHANNEL_BYTES;
    const int rc = enc_link_stereo_right(h, c);
    const uint8_t *r = rc >= 0 ? payload + (size_t)rc * ENC_LINK_CHANNEL_BYTES : l;
    if (stereo) {
        /* A block that marks c mono gives its channel c on both sides. */
        for (unsigned i = 0; i < BLK; i++) {
            dst[2 * i] = s16_of(sample32(l, i));
            dst[2 * i + 1] = s16_of(sample32(r, i));
        }
    } else if (rc >= 0) {
        /* Stereo asked, mono here (over stereo_max): rule 3, the router's exact rule. */
        for (unsigned i = 0; i < BLK; i++) {
            dst[i] = router_mono_s32_to_s16(sample32(l, i), sample32(r, i));
        }
    } else {
        for (unsigned i = 0; i < BLK; i++) {
            dst[i] = s16_of(sample32(l, i));
        }
    }
}

uint16_t enc_frame_stereo_set(const enc_link_a2b_hdr_t *h, uint16_t active, unsigned stereo_max)
{
    return (uint16_t)(enc_link_stereo_capped(h->stereo_mask, stereo_max) & active);
}

uint16_t enc_frame_stereo_room_set(const enc_link_a2b_hdr_t *h, uint16_t active, unsigned stereo_max, unsigned cost_x10,
                                   unsigned room_x10)
{
    if (room_x10 == 0) {
        return enc_frame_stereo_set(h, active, stereo_max);
    }
    const unsigned k = enc_link_stereo_fit((unsigned)__builtin_popcount(active), cost_x10, room_x10,
                                           ENC_LINK_MAX_CHANNELS);
    return enc_link_stereo_capped((uint16_t)(h->stereo_mask & active), k);
}

uint16_t enc_frame_restart(uint16_t active, uint16_t prev_active, uint16_t stereo, uint16_t prev_stereo,
                           uint16_t restart_next)
{
    return (uint16_t)((restart_next | (uint16_t)(active & ~prev_active) | (uint16_t)(stereo ^ prev_stereo)) & active);
}

unsigned enc_frame_cost_x10(uint32_t mono_us, uint32_t stereo_us)
{
    if (mono_us == 0) {
        return 0;
    }
    uint64_t k = ((uint64_t)stereo_us * 10u + mono_us - 1u) / mono_us;
    if (k < ENC_LINK_STEREO_COST_X10_MIN) {
        k = ENC_LINK_STEREO_COST_X10_MIN;
    }
    if (k > ENC_LINK_STEREO_COST_X10_MAX) {
        k = ENC_LINK_STEREO_COST_X10_MAX;
    }
    return (unsigned)k;
}

unsigned enc_frame_stereo_max(unsigned cost_x10, unsigned core_units_x10)
{
    if (cost_x10 < ENC_LINK_STEREO_COST_X10_MIN || cost_x10 > ENC_LINK_STEREO_COST_X10_MAX) {
        cost_x10 = 20u; /* NP_STEREO_COST_X10_DEFAULT (docs/multicast.md) */
    }
    const unsigned per_core = ENC_LINK_MAX_CHANNELS / 2u;
    unsigned best = 0;
    for (unsigned n = 1; n <= ENC_LINK_STEREO_MAX; n++) {
        const unsigned s = (n + 1u) / 2u; /* the worse core's stereo streams */
        if ((per_core - s) * 10u + s * cost_x10 <= core_units_x10) {
            best = n;
        }
    }
    return best;
}
