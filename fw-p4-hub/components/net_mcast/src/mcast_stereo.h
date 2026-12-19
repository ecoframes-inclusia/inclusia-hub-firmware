/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Stereo phone streams of net_mcast (ADR-0036 S2; docs/multicast.md "Stereo streams: the hub's side"): the pure part,
 * host-tested (test/test_mcast_stereo.c). net_mcast.c keeps the tap, the block, the SDPs and the sockets.
 *
 * A stream whose version is stereo in the plan (show_profile stereo, CONFIG_HUB_MCAST_STEREO) is announced
 * sprop-stereo=1. Its packets are stereo only from a source that encodes both channels: the encoder card for at most its
 * stereo_max streams (the lowest stream numbers), or the laptop that said codec 2. Every other source sends it mono by
 * rule 3 ((L + R) at -6 dB), the hub's own encoders always (they read the stream tap's channel of the feed, which is
 * that mix: ADR-0036 point 4). A mono stream never carries stereo packets.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_STEREO_STREAMS     16u    /* stream numbers 1..16, bit i = stream i+1 */
#define MCAST_STEREO_WIDE        16u    /* the stereo stream tap's channels before the pairs (audio_hub.h) */
#define MCAST_STEREO_PAIRS_MAX   8u     /* AUDIO_HUB_STEREO_PAIRS_MAX: 16 USB channels hold 8 pairs */
#define MCAST_STEREO_CHANNELS_MAX (MCAST_STEREO_WIDE + 2u * MCAST_STEREO_PAIRS_MAX) /* 32 */
#define MCAST_STEREO_NO_CHANNEL  0xFFu  /* NET_MCAST_ENC_NO_CHANNEL */

/** The lowest `max` set bits of want (enc_link_stereo_capped's rule: the lowest stream numbers keep stereo). */
uint16_t mcast_stereo_capped(uint16_t want, unsigned max);

/** The streams the encoder card encodes in stereo: of the plan's stereo streams (stereo) those the card sends (card),
 *  capped at the card's stereo_max (0: none, every encoder before S2). */
uint16_t mcast_stereo_card(uint16_t stereo, uint16_t card, uint8_t stereo_max);

/** audio_hub_stereo_left(): the stereo stream tap's channel of feed k's left for the feeds mask (bit k = feed k has a
 *  pair, k < 16), or -1 (feed k mono, or beyond the 8 pairs the tap holds). */
int mcast_stereo_left(uint32_t feeds, unsigned k);

/** One block's stereo layout for the card (net_mcast_enc_block_t): for each stream s in want (the streams the card
 *  encodes in stereo) whose mono channel chan[s-1] is a feed with a pair in this block (feeds) and whose right channel
 *  lies below channels: chan_out[s-1] = its left, chan_r[s-1] = its right, bit s-1 of the result. Every other stream:
 *  chan_out = chan, chan_r 0 (its mono mix, rule 3). want 0: chan_out = chan, nothing else read (the mono block). */
uint16_t mcast_stereo_block(const uint8_t chan[MCAST_STEREO_STREAMS], uint16_t want, uint32_t feeds, uint8_t channels,
                            uint8_t chan_out[MCAST_STEREO_STREAMS], uint8_t chan_r[MCAST_STEREO_STREAMS]);

/** np_encsrc_t's stereo_sent / as_mono from the sources: of the plan's stereo streams, those sent by the card that
 *  encodes them in stereo (card & enc_stereo) or by a laptop that said codec 2 (laptop, laptop_stereo) are sent stereo;
 *  the others sent (sent: on air, whatever the source) are sent mono. */
void mcast_stereo_sent(uint16_t stereo, uint16_t sent, uint16_t card, uint16_t enc_stereo, uint16_t laptop,
                       bool laptop_stereo, uint16_t *stereo_sent, uint16_t *as_mono);

/** Each stream's channels for the status (net_mcast_stats_t.channels_all): 0 not sent, 2 in stereo_sent, else 1. */
void mcast_stereo_channels(uint16_t sent, uint16_t stereo_sent, uint8_t out[MCAST_STEREO_STREAMS]);

/** A value of the card's link for the status (stereo_cap, encoder_stereo_room_x10): as told while the card is adopted on
 *  the stereo tap, else 0. */
uint8_t mcast_stereo_card_told(bool stereo_tap, bool adopted, uint8_t told);

/* net_mcast_mono_reason_t (net_mcast.c checks they are equal) */
#define MCAST_STEREO_MONO_NONE            0u
#define MCAST_STEREO_MONO_HUB_ENCODER     1u
#define MCAST_STEREO_MONO_LAPTOP          2u
#define MCAST_STEREO_MONO_CARD_NO_STEREO  3u
#define MCAST_STEREO_MONO_CARD_FULL       4u
#define MCAST_STEREO_MONO_NO_LINK_CHANNEL 5u
#define MCAST_STEREO_MONO_NO_PAIR         6u

/* What says why a stream announced stereo is sent mono. */
typedef struct {
    uint16_t as_mono;    /* mcast_stereo_sent()'s: announced stereo, on air, sent mono */
    uint16_t card;       /* the streams the card sends */
    uint16_t laptop;     /* the streams the laptop sends */
    uint16_t asked;      /* the streams the card is asked to encode in stereo (mcast_stereo_card) */
    uint16_t mono_cap;   /* net_mcast_enc_link_t.enc_mono_cap */
    uint16_t mono_room;  /* net_mcast_enc_link_t.enc_mono_room */
    uint8_t stereo_max;  /* the card's, mcast_stereo_card_told() */
    uint8_t room_x10;    /* the card's core room, mcast_stereo_card_told() */
} mcast_stereo_why_t;

/** net_mcast_stats_t.mono_reason_all: each stream of as_mono its reason, every other stream MCAST_STEREO_MONO_NONE. */
void mcast_stereo_mono_reasons(const mcast_stereo_why_t *w, uint8_t out[MCAST_STEREO_STREAMS]);

/** The laptop's HELLO / BYE codec: 1 always, 2 (NP_LAPTOP_CODEC_OPUS_STEREO) only in a stereo build (else bad_codec,
 *  and the laptop sends every stream mono). */
bool mcast_stereo_hello_ok(uint8_t codec, bool stereo_build);

/** A laptop AUDIO frame's codec for a stream: codec 1 always (a stereo stream's frame then plays mono), codec 2 only for
 *  a stream announced stereo in a stereo build (a codec-2 frame of a mono stream is a bad frame: dropped). */
bool mcast_stereo_laptop_frame_ok(uint8_t codec, bool stream_stereo, bool stereo_build);

/** The stereo cost K x 10 to count with: the card's (10..40) when it gave one, else the build's (10..40), else
 *  NP_STEREO_COST_X10_DEFAULT. */
uint8_t mcast_stereo_cost_x10(uint8_t card_x10, unsigned build_x10);

/** The stats' stereo line (net_mcast logs "stereo: <this>" only while a stream is announced stereo):
 *  "s5 s7 (sent stereo s5; mono s7), card room 3, K 2.0"; "" when stereo is 0. card_room: the card's stereo_max less
 *  the streams it encodes in stereo. */
void mcast_stereo_line(uint16_t stereo, uint16_t stereo_sent, unsigned card_room, uint8_t cost_x10, char *out,
                       size_t cap);
