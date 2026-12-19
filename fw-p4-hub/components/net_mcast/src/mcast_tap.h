/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The stream tap's work per 5 ms block with the encoder card (ADR-0035; docs/multicast.md "Encoder-card streams: the
 * tap's work"): the pure part, host-tested (test/test_mcast_tap.c). net_mcast.c keeps the tap itself.
 *
 * With hub_enc registered net_mcast takes audio_hub's wide stream tap (16 channels, 32 bits): hub_enc takes the whole
 * 32-bit block, and the ring (the hub's own encoders, 8 channels of 16 bits) gets channels 0..7 rounded. Only the
 * channels the hub's own encoders may read are rounded (mcast_tap_need): a channel whose streams the card carries is
 * zeroed once and then left alone, so with the card carrying every stream the tap rounds nothing. When the card is
 * lost and the hub takes streams back, the sender widens the mask at once and the next block is rounded again; the
 * frames already in the ring (the card's budget) carry digital silence for those channels.
 *
 * The cost per part (cycles of the audio task, avg and max over MCAST_TAP_COST_BLOCKS blocks) for the bench log.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_TAP_CH          8u    /* the ring's channels: the 8-wide stream tap (AUDIO_HUB_STREAM_CHANNELS) */
#define MCAST_TAP_ALL         0xFFu /* every ring channel (before the sender's first mask, and in bench builds) */
#define MCAST_TAP_COST_BLOCKS 2000u /* a cost window: 10 s of 5 ms blocks */
#define MCAST_TAP_LINE_CAP    240

/** The ring channels the hub's own encoders may read at the next frame: feed_ch[i] for every stream i in own (the
 *  streams set up with a hub feed that the encoder card does not carry, paused ones included, so a resume finds its
 *  sound). n streams (at most 16). */
uint8_t mcast_tap_need(uint16_t own, const uint8_t *feed_ch, size_t n);

/** One 32-bit sample rounded to 16 bits as audio_hub's stream tap does (hub_feed.c: round half up, the top clamped). */
static inline int16_t mcast_tap_s16(int32_t x)
{
    const int32_t v = (x >> 16) + ((x >> 15) & 1); /* = (x + 0x8000) >> 16 without 64-bit arithmetic */
    return (int16_t)(v > INT16_MAX ? INT16_MAX : v);
}

/** The ring's block (n frames of MCAST_TAP_CH channels, 16 bits) from the wide tap's (in_ch channels, 32 bits):
 *  channels in need rounded, channels not in need zeroed once (*zeroed: the channels out already holds as zeros,
 *  kept by the caller between blocks, 0 at the start) and then not touched. Returns the channels rounded. */
unsigned mcast_tap_round(const int32_t *in, unsigned in_ch, int16_t *out, size_t n, uint8_t need, uint8_t *zeroed);

typedef enum {
    MCAST_TAP_ROUND = 0,   /* the 32-to-16 rounding of the ring's channels (wide tap only) */
    MCAST_TAP_RING,        /* the block's tap time for the card and the copy into the ring */
    MCAST_TAP_CARD,        /* the block handed to hub_enc (its callback; the 8-wide tap widens first) */
    MCAST_TAP_REST,        /* the stamp, the USB position, the sender's wake-up */
    MCAST_TAP_PARTS,
} mcast_tap_part_t;

typedef struct {
    uint32_t blocks;                    /* blocks in the window */
    uint32_t avg[MCAST_TAP_PARTS + 1];  /* cycles per block, the last one the whole tap */
    uint32_t max[MCAST_TAP_PARTS + 1];
    uint32_t rounded;                   /* channels rounded per block, x 10 (avg) */
} mcast_tap_snap_t;

typedef struct {
    uint64_t sum[MCAST_TAP_PARTS + 1];
    uint32_t max[MCAST_TAP_PARTS + 1];
    uint32_t rounded;
    uint32_t blocks;
} mcast_tap_cost_t;

/** One block's parts (cycles) and the channels it rounded. True when the window closed: *out filled, the next window
 *  starts. */
bool mcast_tap_cost_block(mcast_tap_cost_t *c, const uint32_t cyc[MCAST_TAP_PARTS], unsigned rounded,
                          mcast_tap_snap_t *out);

/** The bench line, "tap 2000 blocks, us avg/max: round 0.0/0.0 ring ... card ... rest ... total ... | ring channels
 *  rounded 0.0 of 8 (need 0x00)", cycles shown as us at cyc_per_us. Returns what snprintf returns. */
int mcast_tap_line(const mcast_tap_snap_t *s, uint32_t cyc_per_us, uint8_t need, char *out, size_t cap);
