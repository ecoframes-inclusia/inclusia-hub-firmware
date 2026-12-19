/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router — P4 hub: USB N-channel audio -> two stereo I2S buses (one per ESP32-S31).
 *
 * Input: interleaved USB frames, 2..16 channels (8 until 2026-10-07), s16 or s32 containers (24/32-bit UAC
 * data).
 * Output: two buses, each stereo interleaved, s16 or s32 slots (24-bit left-justified).
 *
 * Each bus side (an "output": one Auracast broadcast) takes one input channel, the mono mix of two
 * input channels, silence (-1) or an override source. The mix is (a + b) / 2, i.e. -6 dB: it can
 * never clip, and sound that is identical in both channels (centred dialogue) keeps its exact level
 * (ADR-0009, docs/decisions/0009-router-mix-and-live-routes.md). Override sources are for the pre-show
 * routing test (study p.23): a looped announcement buffer ("Ελληνικά", ...) or a generator callback
 * (e.g. dsp_idtone). Every input channel and every output is metered (peak/RMS/clip) and watched for
 * silence (a version that went silent through a routing mistake).
 *
 * Clip flags: an input channel's flag is on while it clipped (a sample at full scale, docs/dsp.md) in
 * the last cfg.clip_hold_ms; an output's flag is on while the output itself or a channel it plays
 * clipped (a mix halves a clipped channel, but the distortion is on air all the same).
 *
 * Routing check (cfg.check_ms > 0): the audio task sums, per window of check_ms, the energy of every
 * input channel, the cross products of neighbouring channels and a hash of each channel's samples,
 * over every ROUTER_CHECK_STEP-th frame. The control task takes the windows (router_take_check_window)
 * and judges them against the routing with router_check.h. The router never changes a route by itself.
 *
 * Default map (study p.18): bus 0 = S31 #1 (L = ch0 INT, R = ch1 EL),
 *                           bus 1 = S31 #2 (L = ch2 AD,  R = ch3 KIDS).
 *
 * Threading: router_process() runs in the audio task. Map/override changes made from another
 * task go through router_publish_map() (the latest published map wins) or router_request_map()
 * (refused while an earlier request waits), which hand the map to the audio task; it applies it at
 * the start of its next block, or when a running crossfade ends (one control task only).
 *
 * Crossfade (cfg.xfade_ms > 0): when a handed-over map changes what an output plays, that output
 * fades linearly from the old source to the new one over xfade_ms, so a change on air never clicks.
 * Outputs whose source is unchanged are not touched (an announcement loop keeps its place). While a
 * crossfade runs, the old source is still read: an override buffer or generator context that a new
 * map replaced must stay valid until router_settled() returns true. router_set_map() never fades.
 *
 * Contract "audio-hub-taps-and-channel-order": additions only.
 * Added 2026-09-26 (router-mix): router_map_t.mix/src2, router_cfg_t.xfade_ms, router_publish_map(),
 * router_settled(), router_out_meter(), router_out_silent(), ROUTER_OUTPUTS, ROUTER_XFADE_MS_*, and
 * router_map_from_profile() in router_profile.h. A map or config built before these fields existed,
 * zero-filled, keeps its old meaning.
 * Added 2026-09-26 (router-check): router_cfg_t.clip_hold_ms/check_ms, router_channel_clipping(),
 * router_out_clipping(), router_check_window_t, router_take_check_window(), ROUTER_CLIP_HOLD_MS_*,
 * ROUTER_CHECK_*, ROUTER_PAIRS, and router_check.h. A zero-filled config has no clip hold (a flag is on
 * only in the block that clipped) and no routing check.
 * Added 2026-10-05 (phone-feeds, ADR-0019 points 2-3, docs/decisions/0019-film-versions-to-channels.md):
 * ROUTER_PHONE_FEEDS, ROUTER_FEEDS, the phone_* fields of router_map_t, router_process_feeds(),
 * router_feed_meter(), router_feed_silent(), router_feed_clipping(), router_feed_on(). A map built before
 * them, zero-filled, has every phone feed off (silent), and router_process() renders no phone feed.
 * Added 2026-10-07 (hub16, ADR-0020 point 2: the 16-channel 24-bit card, sixteen versions): ROUTER_MAX_IN_CH_ALL
 * (16) and ROUTER_PAIRS_ALL: router_cfg_t.in_channels 2..16 (a router configured for 2..8 channels renders,
 * meters and checks exactly as before); ROUTER_PHONE_FEEDS_ALL (12) and ROUTER_FEEDS_ALL (16),
 * router_cfg_t.phone_feeds (0 = ROUTER_PHONE_FEEDS, the 4 phone feeds as before; up to 12); the arrays of
 * router_map_t's phone_* fields, router_check_window_t and router_check.h's structs hold the _ALL counts
 * (phone feeds 4..11 are the profile's [phone.5..12], the hub's streams 9..16). ROUTER_MAX_IN_CH, ROUTER_PAIRS,
 * ROUTER_PHONE_FEEDS and ROUTER_FEEDS keep their values (8, 7, 4, 8) and meaning for the code written before
 * (the 8-channel card, the 8-wide stream tap, hub_api's routes): loop to the _ALL ones to see everything. A
 * zero-filled map or config keeps its old meaning. The wider arrays cost about 2 KB more in a router_t and
 * 1 KB in a router_check_t.
 * Added 2026-10-08 (stall, ADR-0028 point 2, docs/runbooks/p4-audio-stall.md): lean mode, router_set_lean(),
 * router_lean(), ROUTER_LEAN_EVERY and router_t.lean / lean_phase at the end. Off by default (router_init): every
 * block is metered and checked exactly as before.
 * Added 2026-10-24 (s31tdm, our layout of 2026-10-22, Option A: each S31 carries 4 languages, 2 BIGs x 2 BIS,
 * so each bus carries 4 slots; docs/runbooks/p4-audio-s31tdm.md): buses of 4 slots. ROUTER_TDM_SLOTS,
 * ROUTER_HI_SLOTS, ROUTER_HI_FEEDS, ROUTER_FEEDS_MAX; router_cfg_t.bus_slots (0 = the stereo buses, as before; 4 =
 * TDM buses, frames x 4 samples each); the hi_* fields of router_map_t (slots 2 and 3 of each bus; all off = silent);
 * router_slot_feed(), router_bus_slots(); router_map_from_profile_slots() and router_profile_broadcast_at_slot() in
 * router_profile.h. The 2-side API stays: src/mix/src2/ovr[bus][side] are slots 0 and 1 in
 * both layouts, router_out_*() take slots 0 and 1 only, and a router with stereo buses ignores every hi_* field
 * (never rendered, never refused), so a zero-filled config or map keeps its old meaning. router_t's per-feed arrays
 * hold ROUTER_FEEDS_MAX (20, were ROUTER_FEEDS_ALL 16): about 0.7 KB more in a router_t.
 * Added 2026-10-29 (stereo, ADR-0036 phase S1, docs/decisions/0036-stereo-versions.md points 2-3; section "Stereo
 * versions" below): ROUTER_HAS_STEREO; rule 3 (router_mono_s16(), router_mono_s32(), router_mono_s16_to_s32(),
 * router_mono_s32_to_s16(), router_mono_block()); router_stereo_pair_check(); the stereo / phone_stereo / hi_stereo
 * fields at the end of router_map_t; router_process_pairs(), router_feeds(), router_feed_stereo(); router_t.feeds_stereo
 * at the end. A zero-filled map has no stereo feed, and a router whose caller never asks for pairs renders, meters and
 * checks every sample exactly as before (the mono feed of a stereo version is its mix, as it was).
 * Added 2026-10-30 (stereo phone streams, ADR-0036 phase S2; docs/runbooks/p4-audio-stereo.md section 4.1):
 * ROUTER_HAS_STEREO_COMPACT, router_process_stereo(): the pairs of the stereo feeds only, packed after a caller's own
 * channels (audio_hub's stereo stream tap). No stereo feed = no extra work and nothing written.
 * Added 2026-10-31 (stereo-src, bench m1r8E): ROUTER_HAS_STEREO_SRC, router_process_stereo_src(): the plain-copy pairs
 * as input channels for the caller to copy itself. router_process_stereo() unchanged.
 *
 * Stereo versions (2026-10-29, ADR-0036): a version sent in stereo is a pair of adjacent USB channels starting on an
 * odd one (USB 1+2, 3+4, ... 15+16): left = the odd one (0-based even, `src`), right = the next one (`src2`). A feed
 * marked stereo in the map (stereo / phone_stereo / hi_stereo) must be the mix of exactly that pair (mix true, src
 * even, src2 == src + 1; router_map_valid() refuses anything else, router_stereo_pair_check() says why in words).
 *   - Its feed (bus slot, phone feed, every tap built from them, its meters and flags, the routing check) stays the
 *     mono mix of the pair, by rule 3: every mono destination (the speaker, a mono Auracast slot, a single DAC output,
 *     the hub's own fallback encoder of a stereo phone stream, ADR-0035 answer 5) reads it there, bit for bit what the
 *     same map without the flag plays.
 *   - Its OUTPUT PAIR (ADR-0036 point 2: "an output pair instead of a mix") comes from router_process_pairs(): the
 *     left and right channels of the version, side by side, for the stereo destinations (a stereo phone stream's
 *     encoder, later the line out and the S3 slot pair).
 *   - Rule 3 (ADR-0036 point 3, ADR-0009): wherever a stereo version reaches a mono destination, the mix is
 *     (L + R) at -6 dB, i.e. (L + R) / 2, computed by router_mono_*() only (the router's mixes call them). Exact
 *     arithmetic, by sample format:
 *       s16 -> s16:           (L + R) / 2 in 32-bit ints, rounded toward zero (C division): 1 + 0 -> 0, -1 + 0 -> 0,
 *                             3 + 0 -> 1, -3 + 0 -> -1, 32767 + 32767 -> 32767, -32768 + -32768 -> -32768.
 *       s16 -> 32-bit slot:   (L + R) * 2^15, exact (the half step of the 16-bit mix kept in bit 15).
 *       32-bit -> 32-bit:     (L + R) / 2 in 64-bit ints, rounded toward zero. 24-bit samples left-justified (low byte
 *                             0) mix exactly (L + R is a multiple of 2^8): the half step of the 24-bit mix is kept in
 *                             bit 7, so a consumer that takes 24 bits by >> 8 rounds it toward minus infinity.
 *       32-bit -> s16:        dsp_slot32_to_s16() of the 32-bit mix: round half up, floor((x + 2^15) / 2^16).
 *     It never clips. Centred sound (L == R) keeps its exact level and samples; sound in one channel only is 6 dB
 *     quieter. test_router_stereo.c checks every path against a 64-bit reference, bit for bit.
 *
 * Bus slots (s31tdm): a router with cfg.bus_slots ROUTER_TDM_SLOTS renders slot s of bus b as an output in every
 * respect (one input channel, a mix, silence or an override, crossfades, meters, silence and clip flags): slots 0
 * and 1 are feeds 0..3 as before (bus * 2 + slot), slots 2 and 3 are the feeds after the phone feeds,
 * ROUTER_OUTPUTS + phone feeds + bus * ROUTER_HI_SLOTS + (slot - 2) (router_slot_feed()). The routing check
 * (router_check.h) judges feeds 0..15 as before, not slots 2 and 3.
 *
 * Feeds (phone-feeds): next to the four outputs the router renders up to ROUTER_PHONE_FEEDS phone feeds,
 * one per phone-only stream ([phone.1..4] of the show profile): mono, from one input channel or the mix
 * of two, exactly as an output, with their own meters, silence and clip flags, crossfades and routing
 * check, but no I2S bus: they go to the phones only (audio_hub's stream tap, net_mcast). Feed k, 0..7
 * (0..ROUTER_OUTPUTS + cfg.phone_feeds - 1 since hub16, at most 15): k < ROUTER_OUTPUTS is output k (bus k / 2,
 * side k % 2), k >= ROUTER_OUTPUTS is phone feed k - ROUTER_OUTPUTS (the profile's phone[k - 4], the hub's
 * stream k + 1).
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dsp_format.h"
#include "dsp_meter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ROUTER_MAX_IN_CH 8
#define ROUTER_BUSES     2
#define ROUTER_SIDES     2 /* L, R */
#define ROUTER_SILENCE   (-1)
#define ROUTER_OUTPUTS   (ROUTER_BUSES * ROUTER_SIDES) /* output k = bus k / 2, side k % 2 */

#define ROUTER_XFADE_MS_DEFAULT 20   /* what audio_hub uses; router_default_cfg() leaves 0 */
#define ROUTER_XFADE_MS_MAX     1000

/* router-check (2026-09-26) */
#define ROUTER_CLIP_HOLD_MS_DEFAULT 2000  /* router_default_cfg() */
#define ROUTER_CLIP_HOLD_MS_MAX     60000
#define ROUTER_CHECK_MS_DEFAULT     1000  /* what audio_hub uses; router_default_cfg() leaves 0 (off) */
#define ROUTER_CHECK_MS_MIN         100
#define ROUTER_CHECK_MS_MAX         10000
#define ROUTER_CHECK_STEP           4     /* the check analyses every 4th input frame (12 kHz at 48 kHz) */
#define ROUTER_PAIRS                (ROUTER_MAX_IN_CH - 1) /* neighbouring channels: pair c = (c, c + 1) */

/* hub16 (2026-10-07, ADR-0020): the input channels a router can take (router_cfg_t.in_channels) and their pairs.
 * ROUTER_MAX_IN_CH (8) stays the channel count of the cards before the 16-channel one, for the code written
 * before. */
#define ROUTER_MAX_IN_CH_ALL 16
#define ROUTER_PAIRS_ALL     (ROUTER_MAX_IN_CH_ALL - 1)

/* phone-feeds (2026-10-05) */
#define ROUTER_PHONE_FEEDS 4                                  /* = SHOW_MAX_PHONE_STREAMS */
#define ROUTER_FEEDS       (ROUTER_OUTPUTS + ROUTER_PHONE_FEEDS) /* feed k: output k, then phone feed k - 4 */

/* hub16 (2026-10-07, ADR-0020): the phone feeds a router can render (router_cfg_t.phone_feeds), one per phone-only
 * stream [phone.1..12] (show_profile.h SHOW_MAX_PHONE_STREAMS_ALL), and the feeds with the four outputs. */
#define ROUTER_PHONE_FEEDS_ALL 12
#define ROUTER_FEEDS_ALL       (ROUTER_OUTPUTS + ROUTER_PHONE_FEEDS_ALL)

/* s31tdm (2026-10-24): buses of 4 slots (router_cfg_t.bus_slots), one S31 per bus with 4 languages. */
#define ROUTER_TDM_SLOTS 4                                     /* slots of a TDM bus */
#define ROUTER_HI_SLOTS  (ROUTER_TDM_SLOTS - ROUTER_SIDES)     /* slots 2 and 3 of a bus: router_map_t.hi_* */
#define ROUTER_HI_FEEDS  (ROUTER_BUSES * ROUTER_HI_SLOTS)      /* their feeds, after the phone feeds */
#define ROUTER_FEEDS_MAX (ROUTER_FEEDS_ALL + ROUTER_HI_FEEDS)  /* every feed a router can render (20) */

typedef enum {
    ROUTER_FMT_S16 = 0,
    ROUTER_FMT_S32, /* 32-bit container, 24-bit left-justified or full 32-bit */
} router_fmt_t;

/**
 * Fills `frames` mono samples (s16) for an override output. Called once per block for each output
 * that plays it (and for an output that fades it out), so a stateful generator needs one context per
 * output: never share a gen_ctx between two outputs.
 */
typedef void (*router_gen_fn)(void *ctx, int16_t *out, size_t frames);

typedef struct {
    const int16_t *buf;  /* mono s16, played in a loop; NULL if unused */
    size_t len;
    router_gen_fn gen;   /* alternative to buf; NULL if unused */
    void *gen_ctx;
} router_override_t;

typedef struct {
    int8_t src[ROUTER_BUSES][ROUTER_SIDES];                  /* input channel or ROUTER_SILENCE */
    router_override_t ovr[ROUTER_BUSES][ROUTER_SIDES];       /* takes precedence over src when set */
    /* router-mix (2026-09-26). false = the output plays src alone, as before. */
    bool mix[ROUTER_BUSES][ROUTER_SIDES];                    /* true: mono mix (src + src2) / 2 */
    int8_t src2[ROUTER_BUSES][ROUTER_SIDES];                 /* second channel of the mix, != src */
    /* phone-feeds (2026-10-05): phone feed i (feed ROUTER_OUTPUTS + i). All false = no phone feed, as before.
     * hub16 (2026-10-07): ROUTER_PHONE_FEEDS_ALL of each (were ROUTER_PHONE_FEEDS); a router renders and checks
     * the first cfg.phone_feeds of them only, the others are ignored (never rendered, never refused). */
    bool phone_on[ROUTER_PHONE_FEEDS_ALL];                   /* false: silent, the phone_src* fields are ignored */
    int8_t phone_src[ROUTER_PHONE_FEEDS_ALL];                /* input channel or ROUTER_SILENCE, as src */
    bool phone_mix[ROUTER_PHONE_FEEDS_ALL];                  /* true: mono mix (phone_src + phone_src2) / 2 */
    int8_t phone_src2[ROUTER_PHONE_FEEDS_ALL];               /* second channel of the mix, != phone_src */
    router_override_t phone_ovr[ROUTER_PHONE_FEEDS_ALL];     /* takes precedence when set (even while off), as ovr */
    /* s31tdm (2026-10-24): slot ROUTER_SIDES + j (2 or 3) of bus b = hi_*[b][j], played by a router with 4 slots a
     * bus (router_cfg_t.bus_slots ROUTER_TDM_SLOTS); a router with stereo buses ignores them. All false = silent. */
    bool hi_on[ROUTER_BUSES][ROUTER_HI_SLOTS];               /* false: silent, the hi_src* fields are ignored */
    int8_t hi_src[ROUTER_BUSES][ROUTER_HI_SLOTS];            /* input channel or ROUTER_SILENCE, as src */
    bool hi_mix[ROUTER_BUSES][ROUTER_HI_SLOTS];              /* true: mono mix (hi_src + hi_src2) / 2 */
    int8_t hi_src2[ROUTER_BUSES][ROUTER_HI_SLOTS];           /* second channel of the mix, != hi_src */
    router_override_t hi_ovr[ROUTER_BUSES][ROUTER_HI_SLOTS]; /* takes precedence when set (even while off), as ovr */
    /* stereo (2026-10-29, ADR-0036): the feed is a stereo version, its pair kept for router_process_pairs(). Needs
     * mix true, src even and src2 == src + 1 (else the map is invalid); ignored for a feed with an override and for a
     * phone feed or bus slot 2-3 that is off. The feed itself stays the pair's mono mix. All false = mono, as before. */
    bool stereo[ROUTER_BUSES][ROUTER_SIDES];
    bool phone_stereo[ROUTER_PHONE_FEEDS_ALL];
    bool hi_stereo[ROUTER_BUSES][ROUTER_HI_SLOTS];
} router_map_t;

typedef struct {
    uint32_t sample_rate;
    uint8_t in_channels;       /* 2..ROUTER_MAX_IN_CH_ALL (16; 8 until hub16) */
    router_fmt_t in_fmt;
    router_fmt_t out_fmt;
    uint32_t meter_hold_ms;    /* peak hold (default 1500) */
    float meter_decay_db_s;    /* peak-hold decay (default 20) */
    float silence_dbfs;        /* default DSP_SILENCE_DEFAULT_DBFS */
    uint32_t silence_hold_ms;  /* default 5000 */
    /* router-mix (2026-09-26) */
    uint32_t xfade_ms;         /* crossfade for handed-over maps, 0..ROUTER_XFADE_MS_MAX; 0 = hard switch */
    /* router-check (2026-09-26) */
    uint32_t clip_hold_ms;     /* clip flags stay on this long after a clip, 0..ROUTER_CLIP_HOLD_MS_MAX */
    uint32_t check_ms;         /* routing-check window: 0 = off, else ROUTER_CHECK_MS_MIN..ROUTER_CHECK_MS_MAX */
    /* hub16 (2026-10-07) */
    uint8_t phone_feeds;       /* phone feeds rendered: 0 = ROUTER_PHONE_FEEDS (4, as before), else
                                  1..ROUTER_PHONE_FEEDS_ALL; also the width of router_process_feeds()'s phone block */
    /* s31tdm (2026-10-24) */
    uint8_t bus_slots;         /* slots a bus: 0 or ROUTER_SIDES = stereo buses (as before), ROUTER_TDM_SLOTS = 4-slot
                                  TDM buses (bus0/bus1 frames x 4 samples, slots 2-3 from map.hi_*); others refused */
} router_cfg_t;

/**
 * One routing-check window of the input (router-check, 2026-09-26): sums over the analysed frames
 * (every ROUTER_CHECK_STEP-th input frame), samples x in full-scale units (-1..1). A channel's mean
 * square is sumsq / frames; the correlation of neighbours c and c + 1 is
 * cross[c] / sqrt(sumsq[c] * sumsq[c + 1]). Two channels whose samples were identical in the whole
 * window have equal hashes. Channels >= in_channels are 0. hub16 (2026-10-07): the arrays hold
 * ROUTER_MAX_IN_CH_ALL channels (were ROUTER_MAX_IN_CH).
 */
typedef struct {
    uint32_t seq;                     /* window number since router_init(), from 1 */
    uint32_t frames;                  /* analysed frames */
    uint8_t in_channels;
    float sumsq[ROUTER_MAX_IN_CH_ALL];
    float cross[ROUTER_PAIRS_ALL];
    uint32_t hash[ROUTER_MAX_IN_CH_ALL];
} router_check_window_t;

/* Clip flag of one channel or output (private to router.c). */
typedef struct {
    uint32_t seen;                    /* the meter's clip count at the last block */
    uint32_t age;                     /* frames since the last clip */
    bool on;
} router_clip_t;

/* The fields are private to router.c; the struct is here only so that callers can allocate it. */
typedef struct {
    router_cfg_t cfg;
    router_map_t map;                                  /* the map being played */
    size_t ovr_pos[ROUTER_FEEDS_MAX];                  /* override loop positions of `map`, per feed */
    dsp_meter_t meter[ROUTER_MAX_IN_CH_ALL];
    dsp_silence_t silence[ROUTER_MAX_IN_CH_ALL];
    dsp_meter_t out_meter[ROUTER_FEEDS_MAX];           /* per feed: the four outputs, the phone feeds, bus slots 2-3 */
    dsp_silence_t out_silence[ROUTER_FEEDS_MAX];
    /* Hand-over from the control task: a triple buffer, so the latest published map always wins. */
    router_map_t slot[3];
    atomic_uint mid;                                   /* published slot index | fresh flag */
    uint8_t wr;                                        /* control task's slot */
    uint8_t rd;                                        /* audio task's slot */
    atomic_bool busy;                                  /* audio task is taking a map or fading */
    /* Crossfade state (audio task). */
    bool fade_on;
    bool fade_out[ROUTER_FEEDS_MAX];                   /* feeds that change in this crossfade */
    uint32_t fade_len;                                 /* frames */
    uint32_t fade_pos;                                 /* frames of the crossfade already played */
    router_map_t old;                                  /* the map being faded out */
    size_t old_ovr_pos[ROUTER_FEEDS_MAX];
    int16_t scratch[256];                              /* override generator block */
    union {
        int16_t s16[256];
        int32_t s32[256];
    } fade_buf;                                        /* the old source during a crossfade */
    /* router-check (2026-09-26). Clip flags (audio task). */
    uint32_t clip_hold;                                /* frames */
    router_clip_t clip[ROUTER_MAX_IN_CH_ALL];
    router_clip_t out_clip[ROUTER_FEEDS_MAX];
    /* Routing-check windows: the audio task fills chk[chk_wr], one control task takes them (triple buffer). */
    router_check_window_t chk[3];
    atomic_uint chk_mid;                               /* published window slot | fresh flag */
    uint8_t chk_wr;                                    /* audio task's slot */
    uint8_t chk_rd;                                    /* reader's slot */
    uint32_t chk_len;                                  /* input frames per window; 0 = check off */
    uint32_t chk_pos;                                  /* input frames of the current window */
    uint32_t chk_skip;                                 /* input frames before the next analysed one */
    uint32_t chk_seq;
    /* phone-feeds (2026-10-05) */
    atomic_uint feeds_on;                              /* bit k: the map playing gives feed k a source */
    /* hub16 (2026-10-07) */
    uint8_t phone_feeds;                               /* cfg.phone_feeds resolved: 1..ROUTER_PHONE_FEEDS_ALL */
    uint8_t feeds;                                     /* ROUTER_OUTPUTS + phone_feeds (+ ROUTER_HI_FEEDS with 4-slot
                                                          buses): the feeds rendered */
    /* stall (2026-10-08): lean mode (router_set_lean()), audio task */
    bool lean;
    uint8_t lean_phase;                                /* blocks since the last metered one, 0..ROUTER_LEAN_EVERY-1 */
    /* s31tdm (2026-10-24) */
    uint8_t bus_slots;                                 /* cfg.bus_slots resolved: ROUTER_SIDES or ROUTER_TDM_SLOTS */
    /* stereo (2026-10-29) */
    atomic_uint feeds_stereo;                          /* bit k: the map playing keeps feed k's stereo pair */
    uint32_t fade_seq;                                 /* crossfades started (audio task) */
} router_t;

/** Defaults; xfade_ms = 0 (hard switch, as before router-mix), clip_hold_ms = 2000, check_ms = 0 (off),
 *  phone_feeds = 0 (ROUTER_PHONE_FEEDS). */
void router_default_cfg(router_cfg_t *cfg, uint32_t sample_rate, uint8_t in_channels);

/** Default map: bus0 = ch0/ch1, bus1 = ch2/ch3 (channels >= in_channels become silence), no mixes. */
void router_default_map(router_map_t *m, uint8_t in_channels);

bool router_init(router_t *r, const router_cfg_t *cfg);

/**
 * Apply a map immediately (audio task, or before processing starts). Never crossfades; cancels a
 * running crossfade. Outputs whose source is unchanged keep their override loop position.
 */
bool router_set_map(router_t *r, const router_map_t *m);

/**
 * Publish a map from the control task: the audio task applies it at the start of its next block,
 * or when a running crossfade ends (<= cfg.xfade_ms). Refused (false) if the map is invalid or if a
 * previously handed-over map has not been taken yet.
 */
bool router_request_map(router_t *r, const router_map_t *m);

/**
 * Publish a map from the control task, like router_request_map(), but never refused for a valid map:
 * a map that was published and not yet taken is replaced (the latest one wins). False only if the
 * map is invalid. Added by router-mix.
 */
bool router_publish_map(router_t *r, const router_map_t *m);

/**
 * True when no handed-over map waits and no crossfade runs, i.e. the audio task plays only the map
 * it took last and no longer reads the sources of the maps before it. Any task. Added by router-mix.
 */
bool router_settled(const router_t *r);

/**
 * Route one block.
 * in:   frames * in_channels samples (int16_t or int32_t per cfg.in_fmt)
 * bus0/bus1: frames * 2 samples each (int16_t or int32_t per cfg.out_fmt); NULL = skip that bus. s31tdm: with
 *       cfg.bus_slots ROUTER_TDM_SLOTS frames * 4 samples each, sample i * 4 + s = slot s (2 and 3 from map.hi_*).
 */
void router_process(router_t *r, const void *in, size_t frames, void *bus0, void *bus1);

/**
 * Route one block to the outputs and the phone feeds (phone-feeds, 2026-10-05). As router_process(), plus
 * phone: frames * P samples (out_fmt), interleaved, sample i * P + j = phone feed j, P = the router's phone
 * feeds (cfg.phone_feeds; ROUTER_PHONE_FEEDS with 0, as before hub16); a feed that is off carries silence.
 * NULL = skip the phone feeds (not rendered, not
 * metered; their clip flags only age), which is exactly router_process(). The phone feeds take the same
 * input block as the outputs, so a phone feed and an output on the same channel are sample-aligned.
 */
void router_process_feeds(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone);

const dsp_meter_t *router_meter(const router_t *r, unsigned ch);
bool router_channel_silent(const router_t *r, unsigned ch);

/** Meter of one output as sent to its S31 (after routing, mixing and crossfades); NULL if out of range. */
const dsp_meter_t *router_out_meter(const router_t *r, unsigned bus, unsigned side);
bool router_out_silent(const router_t *r, unsigned bus, unsigned side);

/**
 * Validate a map against the configured channel count: every src is ROUTER_SILENCE or an input
 * channel; a mix needs src and src2 to be two different input channels. Outputs with an override
 * are not checked further (the override plays instead). Phone feeds (phone-feeds): the same rules for
 * every phone feed that is on; the source fields of a phone feed that is off are not checked. hub16: phone
 * feeds at or above the router's cfg.phone_feeds are not checked either (the router never renders them).
 * stereo (2026-10-29): a stereo feed (no override, on) must also be the mix of a stereo pair, src even and
 * src2 == src + 1 (router_stereo_pair_check()).
 */
bool router_map_valid(const router_t *r, const router_map_t *m);

/**
 * Clip flags (router-check): input channel ch clipped in the last cfg.clip_hold_ms; output (bus, side)
 * clipped, or one of the input channels it plays (both of a mix, the old source during a crossfade)
 * did. False when out of range. Any task (a flag read from another task may be one block old).
 */
bool router_channel_clipping(const router_t *r, unsigned ch);
bool router_out_clipping(const router_t *r, unsigned bus, unsigned side);

/**
 * Per feed (phone-feeds, 2026-10-05): feed k < ROUTER_OUTPUTS is output (k / 2, k % 2), the same as
 * router_out_meter(), router_out_silent() and router_out_clipping(); k >= ROUTER_OUTPUTS is phone feed
 * k - ROUTER_OUTPUTS as sent to the phones (after routing, mixing and crossfades). NULL / false when out of
 * range (hub16: feed >= ROUTER_OUTPUTS + the router's phone feeds). A phone feed that is skipped (phone NULL)
 * or off reads silent once silence_hold_ms has passed.
 */
const dsp_meter_t *router_feed_meter(const router_t *r, unsigned feed);
bool router_feed_silent(const router_t *r, unsigned feed);
bool router_feed_clipping(const router_t *r, unsigned feed);

/**
 * True when the map playing gives feed k a source (an input channel, a mix or an override), false when it is
 * silent by the map (ROUTER_SILENCE, or a phone feed that is off) or out of range. Updated when the audio
 * task takes a map; any task. Added by phone-feeds (2026-10-05).
 */
bool router_feed_on(const router_t *r, unsigned feed);

/**
 * Take the latest routing-check window (router-check). One reader task only (the control task).
 * Returns false when no window was completed since the last call, or the check is off; windows
 * completed in between are skipped (only the latest is kept).
 */
bool router_take_check_window(router_t *r, router_check_window_t *out);

/**
 * Lean mode (stall, 2026-10-08, ADR-0028 point 2): for an audio task that fell behind real time. While on, the
 * router renders every block exactly as before (routing, mixes, crossfades, overrides: every sample the same) but
 * runs the input and feed meters, the silence and clip checks and the routing check's sums on one block in
 * ROUTER_LEAN_EVERY only (after a switch off, the next block). Silence holds and clip lights count the skipped
 * blocks too (they keep their times); the meters' peak hold decays ROUTER_LEAN_EVERY times slower; a clip
 * in a skipped block is not counted; routing-check windows still close every check_ms, from fewer analysed
 * frames. Call it from the task that calls router_process_feeds() (audio_hub decides from its load). Off after
 * router_init().
 */
#define ROUTER_LEAN_EVERY 4

void router_set_lean(router_t *r, bool lean);
bool router_lean(const router_t *r);

/**
 * s31tdm (2026-10-24): the slots a bus of this router carries, ROUTER_SIDES (2, stereo) or ROUTER_TDM_SLOTS (4).
 * router_slot_feed(): the feed of slot `slot` of bus `bus`, for router_feed_meter(), router_feed_silent(),
 * router_feed_clipping() and router_feed_on(): bus * ROUTER_SIDES + slot for slots 0 and 1 (feeds 0..3, as
 * router_out_*()), ROUTER_OUTPUTS + phone feeds + bus * ROUTER_HI_SLOTS + slot - ROUTER_SIDES for slots 2 and 3 of a
 * 4-slot router; -1 for a bus or slot the router does not have. Any task.
 */
uint8_t router_bus_slots(const router_t *r);
int router_slot_feed(const router_t *r, unsigned bus, unsigned slot);

/* ------------------------------------------------------------------------- */
/* Stereo versions (stereo, 2026-10-29, ADR-0036): see "Stereo versions" at the top */
/* ------------------------------------------------------------------------- */

#define ROUTER_HAS_STEREO 1 /* this router has the stereo fields, rule 3 and router_process_pairs() */

/** Rule 3, one sample: (L + R) at -6 dB. The exact rounding of each format is in "Stereo versions" at the top. */
static inline int16_t router_mono_s16(int16_t l, int16_t r)
{
    return (int16_t)(((int32_t)l + r) / 2);
}

static inline int32_t router_mono_s16_to_s32(int16_t l, int16_t r)
{
    return ((int32_t)l + r) * 32768;
}

static inline int32_t router_mono_s32(int32_t l, int32_t r)
{
    return (int32_t)(((int64_t)l + r) / 2);
}

static inline int16_t router_mono_s32_to_s16(int32_t l, int32_t r)
{
    return dsp_slot32_to_s16(router_mono_s32(l, r));
}

/**
 * Rule 3 over a block, for a mono destination outside the router that has the two channels of a stereo version
 * (e.g. the hub's fallback encoder fed from a pair tap): dst[i * dst_stride] = mono(l[i * l_stride], r[i * r_stride])
 * for i < frames, samples in in_fmt in, out_fmt out, as router_mono_*(). dst may be l or r (same stride).
 */
void router_mono_block(router_fmt_t in_fmt, router_fmt_t out_fmt, const void *l, size_t l_stride, const void *r,
                       size_t r_stride, void *dst, size_t dst_stride, size_t frames);

/**
 * Is (l, r), 0-based input channels, a stereo pair for a router (or a profile) with in_channels channels? ADR-0036
 * point 2: l even (USB 1, 3, ... 15), r == l + 1, r < in_channels. True when it is; else false with the reason in
 * plain words in err (1-based USB numbers, e.g. "USB 2+3 is not a stereo pair: a pair starts on an odd USB channel
 * (1+2, 3+4, ...)."; err NULL or len 0: no text). The rule router_map_valid() applies to a stereo feed.
 */
bool router_stereo_pair_check(int l, int r, uint8_t in_channels, char *err, size_t len);

/**
 * Route one block to the outputs, the phone feeds and the feeds' output pairs. As router_process_feeds(), plus
 * pairs: frames * 2 * F samples (out_fmt), F = router_feeds(r): sample i * 2F + 2k = feed k's left, 2k + 1 its right
 * (feed numbering as router_feed_meter(): the four outputs, the phone feeds, then with 4-slot buses bus slots 2-3,
 * router_slot_feed()). For a feed the map marks stereo (router_feed_stereo()): left = input channel src, right = src2,
 * converted to out_fmt as a single-channel route is (s16 -> slot: << 16; slot -> s16: dsp_slot32_to_s16()), quiet
 * channels as zeros, and crossfaded with the feed (the same weights) when a handed-over map changes it. Every other
 * feed: its own samples on both sides (a mono version as the feed plays it, an override, silence). While a crossfade
 * from or to an override runs on a feed (at most xfade_ms), both sides carry the feed's samples. A feed whose own
 * buffer is skipped (bus0, bus1 or phone NULL) is zeros in pairs. pairs NULL = router_process_feeds() exactly. The
 * feeds, meters, flags and checks are the same whether pairs are asked for or not.
 */
void router_process_pairs(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone,
                          void *pairs);

#define ROUTER_HAS_STEREO_COMPACT 1 /* this router has router_process_stereo() (added 2026-10-30) */

/**
 * Route one block and render the output pairs of the STEREO feeds only, packed (stereo phone streams, 2026-10-30,
 * ADR-0036 S2: a stereo version costs its two channels, a mono one nothing). As router_process_pairs(r, in, frames,
 * bus0, bus1, phone, pairs) (pairs NULL: no full pairs), plus, into `stereo` (out_fmt, NULL = none):
 *   - which feeds: those of `feeds` (bit k = feed k) that the map playing in this block keeps stereo
 *     (router_feed_stereo() after the block's map was taken: a map handed over at the block's start counts), in feed
 *     order, at most max_pairs of them (the later ones are left out, as if mono);
 *   - where: the j-th one's left at sample i * W + base + 2j, its right at + 1, W = base + 2 x the feeds rendered.
 *     Samples i * W + 0 .. base - 1 are the caller's (never written).
 *   - what: exactly router_process_pairs()'s sides for those feeds (left = src, right = src2, crossfaded with the feed
 *     when a handed-over map changes it, zeros for a feed whose own buffer is skipped). A feed whose stereo flag a new
 *     map clears leaves `stereo` at once (its feed crossfades as always): stereo changes between films only
 *     (ADR-0036 point 4).
 * Returns the feeds rendered (bit k); 0 = nothing written in `stereo` (no stereo feed among `feeds`, or stereo NULL):
 * then the call costs what router_process_pairs() costs, i.e. router_process_feeds() when pairs is NULL. The feeds,
 * meters, flags and checks are the same whatever is asked for.
 */
uint32_t router_process_stereo(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone,
                               void *pairs, void *stereo, uint8_t base, uint32_t feeds, uint8_t max_pairs);

#define ROUTER_HAS_STEREO_SRC 1 /* this router has router_process_stereo_src() (added 2026-10-31) */

/**
 * router_process_stereo() that leaves the plain copies to the caller (stereo-src, 2026-10-31, bench m1r8E: one write
 * of the stereo stream tap's PSRAM block instead of a compact copy first). Returns the same feeds. When the block's
 * pairs are plain copies of the input (32-bit in and out, no crossfade in the block, every returned feed a stereo pair
 * route without override, with its own buffer), nothing is written in `stereo`, *rendered = false and src[2j], src[2j +
 * 1] = the input channels of the j-th returned feed's left and right (feed order; sample i of them = in[i * in_channels +
 * src[...]], exactly what router_process_stereo() would have put at i * W + base + 2j, + 1). Otherwise (a crossfade,
 * an override, 16-bit): as router_process_stereo(), *rendered = true when it returned feeds. src: room for 2 x
 * max_pairs; NULL = router_process_stereo() exactly; rendered may be NULL.
 */
uint32_t router_process_stereo_src(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone,
                                   void *pairs, void *stereo, uint8_t base, uint32_t feeds, uint8_t max_pairs,
                                   uint8_t *src, bool *rendered);

/** The feeds this router renders (F of router_process_pairs()): ROUTER_OUTPUTS + its phone feeds (+ ROUTER_HI_FEEDS
 *  with 4-slot buses). Any task. */
uint8_t router_feeds(const router_t *r);

/** True when the map playing keeps feed k's stereo pair (a stereo feed without override, on); updated when the audio
 *  task takes a map, as router_feed_on(). False out of range. Any task. */
bool router_feed_stereo(const router_t *r, unsigned feed);

#ifdef __cplusplus
}
#endif
