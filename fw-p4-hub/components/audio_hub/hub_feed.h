/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_feed: the feed blocks audio_hub hands its taps and its delay line (phone-feeds, 2026-10-05,
 * ADR-0019), pure C for the host tests (test/test_hub_feed.c). audio_hub.h has the contract.
 *
 *   broadcast feed (4 wide): 0 = bus 0 L, 1 = bus 0 R, 2 = bus 1 L, 3 = bus 1 R (the four outputs)
 *   stream feed (8 wide):    0..3 the broadcast feed, 4..7 phone feed 0..3 (the router's phone block)
 *
 * The buses are stereo interleaved (2 samples a frame), the router's phone block HUB_FEED_PHONE wide.
 *
 * wide16 (2026-10-07, ADR-0020): the wide stream feed (16 wide, 32-bit, audio_hub_add_wide_stream_tap()):
 *   0..3 the broadcast feed, 4..15 phone feed 0..11; a phone feed past the router's phone block is silence.
 */
#pragma once

#include <stdint.h>

#include "hub_delay.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_FEED_OUTPUTS 4   /* = ROUTER_OUTPUTS = AUDIO_HUB_FEED_CHANNELS */
#define HUB_FEED_PHONE   4   /* = ROUTER_PHONE_FEEDS */
#define HUB_FEED_STREAMS (HUB_FEED_OUTPUTS + HUB_FEED_PHONE) /* = AUDIO_HUB_STREAM_CHANNELS */
#define HUB_FEED_PHONE_ALL 12 /* = ROUTER_PHONE_FEEDS_ALL */
#define HUB_FEED_WIDE      (HUB_FEED_OUTPUTS + HUB_FEED_PHONE_ALL) /* = AUDIO_HUB_WIDE_STREAM_CHANNELS */

/** The broadcast feed of n frames from the two buses. */
void hub_feed_pack_outputs(const int16_t *bus0, const int16_t *bus1, int16_t *out4, uint32_t n);

/** The stream feed of n frames from the two buses and the phone block. */
void hub_feed_pack_streams(const int16_t *bus0, const int16_t *bus1, const int16_t *phone, int16_t *out8,
                           uint32_t n);

/** The stream feed of n frames packed straight into the 16-bit delay line (HUB_FEED_STREAMS wide, n <= its cap): the
 *  samples of hub_feed_pack_streams() + hub_delay_line_write(), without the block between them (taps-cost 2026-10-26:
 *  while T is on and no stream tap takes the block). */
void hub_feed_line_streams(hub_delay_line_t *l, const int16_t *bus0, const int16_t *bus1, const int16_t *phone,
                           uint32_t n);

/** The broadcast feed part (channels 0..3) of a stream feed. */
void hub_feed_narrow(const int16_t *in8, int16_t *out4, uint32_t n);

/** The two buses from a stream feed's channels 0..3 (the delay line's Auracast reader). */
void hub_feed_unpack_buses(const int16_t *in8, int16_t *bus0, int16_t *bus1, uint32_t n);

/** The wide stream feed of n frames from 16-bit buses and a 16-bit phone block phone_w wide (<= HUB_FEED_PHONE_ALL):
 *  every sample s16 << 16, phone feeds phone_w..11 silent. */
void hub_feed_pack_wide_s16(const int16_t *bus0, const int16_t *bus1, const int16_t *phone, uint32_t phone_w,
                            int32_t *out16, uint32_t n);

/** The same from the wide path's 32-bit buses and 32-bit phone block (CONFIG_AUDIO_HUB_WIDE16): samples as they are. */
void hub_feed_pack_wide_s32(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                            int32_t *out16, uint32_t n);

/** hub_feed_pack_wide_s32() into frames out_w wide (>= HUB_FEED_WIDE): the 16 channels at the start of each frame,
 *  channels 16..out_w - 1 left as they are (the stereo stream tap's pairs, rendered there by the router before;
 *  stereo phone streams, 2026-10-30). out_w HUB_FEED_WIDE gives hub_feed_pack_wide_s32()'s block. */
void hub_feed_pack_wide_s32_at(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                               int32_t *out, uint32_t out_w, uint32_t n);

/** hub_feed_pack_wide_s32() plus pairs_w channels of compact pairs (pairs_w a frame, even, > 0) after the 16, in one
 *  sequential pass: frames HUB_FEED_WIDE + pairs_w wide (stereo-cost, 2026-10-31: the router renders the stereo
 *  stream tap's pairs compactly instead of one PSRAM cache line per sample into the wide block). order: for each
 *  pair j of the output (pairs_w / 2), the pair of the compact frame it takes (the router renders them in feed order,
 *  the block wants stream-channel order: s31tdm's bus A slots 2-3 are feeds after the phone feeds); NULL = in order. */
void hub_feed_pack_wide_s32_pairs(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                                  const int32_t *pairs, uint32_t pairs_w, const uint8_t *order, int32_t *out,
                                  uint32_t n);

/** hub_feed_pack_wide_s32() plus src_n channels (even, > 0) copied from the router's input after the 16, in one
 *  sequential pass: frames HUB_FEED_WIDE + src_n wide, out[i * w + 16 + c] = in[i * in_w + src[c]] (stereo-src,
 *  2026-10-31, bench m1r8E: the plain stereo pairs straight from the input in internal RAM, no compact copy in PSRAM
 *  first; src in stream-channel order, router_process_stereo_src()'s channels reordered by hub_feed_stereo_order()). */
void hub_feed_pack_wide_s32_src(const int32_t *bus0, const int32_t *bus1, const int32_t *phone, uint32_t phone_w,
                                const int32_t *in, uint32_t in_w, const uint8_t *src, uint32_t src_n, int32_t *out,
                                uint32_t n);

/** stereo-cost (2026-10-31): the router feeds whose pairs the stereo stream tap may ask for. Stream channel k (0..15) is
 *  router feed k, but on s31tdm channel 2 + j (j 0..1) is the sum of feed 2 + j (board B slot j) and feed hi[j] (board
 *  A slot 2 + j, router_slot_feed(r, 0, 2 + j); -1 = no such feed): there the channel's pair is the playing feed's
 *  when only one plays (on: router_feed_on() bits), none when both do (the channel is their sum). */
uint32_t hub_feed_stereo_ask(uint32_t on, const int hi[2]);

/** The feeds the router rendered (`picked`, their pairs compact in feed order) as stream channels: returns the stream
 *  channel bits (audio_hub_stereo_stream_feeds()) and fills order[j] with the compact pair of the j-th of them (for
 *  hub_feed_pack_wide_s32_pairs()). hi as hub_feed_stereo_ask(). */
uint32_t hub_feed_stereo_order(uint32_t picked, const int hi[2], uint8_t order[HUB_FEED_WIDE]);

/** n frames: the first out_w channels of each in_w-wide 32-bit frame as 16 bit (rounded, saturated: the router's
 *  dsp_slot32_to_s16), out_w wide. out_w <= in_w. For the wide path's 16-bit buses, stream feed and raw taps. */
void hub_feed_s32_to_s16(const int32_t *in, uint32_t in_w, int16_t *out, uint32_t out_w, uint32_t n);

#ifdef __cplusplus
}
#endif
