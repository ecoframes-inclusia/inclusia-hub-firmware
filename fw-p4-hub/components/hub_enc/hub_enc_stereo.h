/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_enc_stereo: the encoder card's stereo streams on the hub end (ADR-0036 S2; docs/p4-enc.md section 12 "The hub";
 * pure C, host-tested in test/test_hub_enc_stereo.c).
 *
 * - The layout (hub_enc_stereo_block, audio task, every block in order): the link channels a frame encodes and which of
 *   them in stereo are latched at the block that starts an Opus frame (pos a multiple of frame_blocks x 240) and kept
 *   for the frame; net_mcast's block bits (b->stereo) may only take a stream out of stereo for a block. A stream
 *   net_mcast wants in stereo that the card cannot take (more than its stereo_max, no free run of right channels, not
 *   latched at the frame start) is packed as rule 3's mix (router_mono_s32 of its left and right): mono packets.
 * - The pack (hub_enc_stereo_pack, the copier): every channel of the frame's active set from the tap's block in wire
 *   format: mono from chan[c], stereo left from chan[c] into link channel c and right from chan_r[c] into
 *   right_base + j, the mix into link channel c.
 * - The frames (hub_enc_stereo_hist_*, link task): what stereo bits each frame's first block carried, and the check of
 *   each record against them and against its TOC.
 * - 2026-10-31 (bench M1 finding 1 and the stereo_max follow-up; docs/p4-enc.md section 12 "Free right channels and
 *   the encoder's room"): with an encoder that announces stereo_room_x10, the frame's cap is enc_link_stereo_fit() of
 *   its own streams (8 stereo of 8, 2 of 14) instead of the 16-stream stereo_max; with stereo_caps RIGHT_FREE the right
 *   channels go to any free link channels (a profile with a version off between two stereo pairs). The streams a frame
 *   sends mono although net_mcast asked stereo are kept by reason (mono_cap, mono_room) for the status.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "enc_link.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_ENC_STEREO_NCH  ENC_LINK_MAX_CHANNELS
#define HUB_ENC_STEREO_HIST 16u /* frames remembered for the records (320 ms at 20 ms frames) */
#define HUB_ENC_TAP_CHANNELS_MAX 40u /* the tap's width the hub accepts: audio_hub's stereo stream tap has up to 32 */
#define HUB_ENC_NO_CHANNEL 0xFFu /* = NET_MCAST_ENC_NO_CHANNEL */

/* One block's layout on the link. */
typedef struct {
    uint16_t active;      /* the frame's active link channels (latched at its first block) */
    uint16_t stereo_mask; /* this block's enc_link stereo_mask: the frame's stereo set, less streams net_mcast took out */
    uint8_t right_base;   /* enc_link right_base (0 when stereo_mask is 0) */
    uint8_t stereo_flags; /* enc_link stereo_flags (ENC_A2B_ST_RIGHT_FREE; 0 when stereo_mask is 0) (2026-10-31) */
    uint16_t mix;         /* link channels packed as rule 3's mix of chan[c] and chan_r[c] */
    uint16_t wire;        /* every link channel with bytes in the payload: active plus the right channels */
    bool frame_start;     /* this block starts an Opus frame (the layout was latched here) */
} hub_enc_layout_t;

typedef struct {
    bool have;          /* a frame start was seen */
    uint16_t active;    /* latched */
    uint16_t stereo;    /* latched: the frame's stereo set */
    uint8_t right_base; /* latched */
    uint8_t flags;      /* latched stereo_flags (2026-10-31) */
    /* the last frame start (2026-10-31; the audio task writes, others read one 16/8-bit value each) */
    uint8_t cap;        /* the most stereo streams the card took for the frame's streams (net_mcast is told it) */
    uint16_t mono_cap;  /* streams net_mcast asked in stereo, sent mono: over the encoder's room (cap) */
    uint16_t mono_room; /* streams net_mcast asked in stereo, sent mono: no free link channel for the right side */
    /* counters (the audio task writes, the reporter reads: 32-bit, only grow) */
    uint32_t frames_stereo; /* frame starts with at least one stereo stream */
    uint32_t over_max;      /* frame starts where a wanted stream was over the encoder's stereo_max (or room) */
    uint32_t no_room;       /* frame starts where a wanted stream found no right channels */
    uint32_t frames_free;   /* frame starts whose right channels are not one run (RIGHT_FREE) */
} hub_enc_stereo_t;

/* What the encoder's last reply says (0s while it has none or is absent; docs/p4-enc.md section 12). */
typedef struct {
    uint8_t stereo_max; /* reply stereo_max */
    uint8_t cost_x10;   /* reply stereo_cost_x10 (K x 10) */
    uint8_t room_x10;   /* reply stereo_room_x10: 0 = no room rule (stereo_max alone) */
    uint8_t caps;       /* reply stereo_caps (ENC_B2A_CAP_*) */
} hub_enc_card_t;

void hub_enc_stereo_init(hub_enc_stereo_t *s);

/*
 * Audio task, every block in order: pos (the tap position), fb (frame_blocks, 0 = 4), active (net_mcast's b->active),
 * want (net_mcast's b->stereo: streams it asks in stereo in this block), stereo_max (the encoder's last reply; 0 while
 * it has none or is absent). Fills out. At a frame start: active is latched, the stereo set = want & active capped to
 * stereo_max (lowest first), placed with enc_link_stereo_place() in 16 link channels, dropping the highest stereo
 * stream until a run fits.
 */
void hub_enc_stereo_block(hub_enc_stereo_t *s, uint64_t pos, uint8_t fb, uint16_t active, uint16_t want,
                          unsigned stereo_max, hub_enc_layout_t *out);

/*
 * The same with all the encoder says (2026-10-31): with card->room_x10 the frame's cap is
 * enc_link_stereo_fit(popcount(active), cost_x10, room_x10, 16) (else card->stereo_max); with card->caps RIGHT_FREE
 * the right channels may be any free link channels (enc_link_stereo_place_free(), a run first). s->cap, s->mono_cap
 * and s->mono_room describe the last frame start.
 */
void hub_enc_stereo_block_card(hub_enc_stereo_t *s, uint64_t pos, uint8_t fb, uint16_t active, uint16_t want,
                               const hub_enc_card_t *card, hub_enc_layout_t *out);

/*
 * What net_mcast is told as the card's stereo_max (net_mcast_enc_link_t.stereo_max, the cap it asks within): with the
 * room rule the frame's cap for its streams (ENC_LINK_STEREO_MAX while no stream is active yet, so a film's first frame
 * is not asked mono); else the reply's stereo_max. 0 while the encoder has none.
 */
unsigned hub_enc_stereo_told_max(const hub_enc_stereo_t *s, const hub_enc_card_t *card);

/*
 * Pack one block in wire format (enc_link_pcm_put, 24 bit planar) into pcm (16 x 720 bytes): the channels of
 * lay->wire. src: n_frames x src_channels, interleaved, 24 bit left-aligned in 32. chan / chan_r: per link channel, the
 * tap channel of its left (or mono) and right; a channel at or above src_channels (or HUB_ENC_NO_CHANNEL) is silence;
 * a mix whose right is missing takes its left alone.
 */
void hub_enc_stereo_pack(uint8_t *pcm, const int32_t *src, unsigned src_channels, unsigned n_frames,
                         const uint8_t chan[HUB_ENC_STEREO_NCH], const uint8_t chan_r[HUB_ENC_STEREO_NCH],
                         const hub_enc_layout_t *lay);

/* ---- the records ---------------------------------------------------------------------------------------------- */

typedef struct {
    uint64_t pos[HUB_ENC_STEREO_HIST];
    uint16_t mask[HUB_ENC_STEREO_HIST];
    bool used[HUB_ENC_STEREO_HIST];
    unsigned next;
} hub_enc_stereo_hist_t;

void hub_enc_stereo_hist_init(hub_enc_stereo_hist_t *h);

/* Link task: the first block of the frame at pos carried stereo_mask (sent or not). */
void hub_enc_stereo_hist_put(hub_enc_stereo_hist_t *h, uint64_t pos, uint16_t stereo_mask);

typedef enum {
    HUB_ENC_REC_OK = 0,      /* send it (mono, or stereo as the frame asked) */
    HUB_ENC_REC_NOT_ASKED,   /* STEREO for a stream whose bit the frame's first block did not carry (or unknown) */
    HUB_ENC_REC_TOC,         /* the TOC disagrees with the record's STEREO flag (or an empty packet) */
} hub_enc_rec_check_t;

/* Link task: may this record go to net_mcast (docs/p4-enc.md section 12 "The frames")? */
hub_enc_rec_check_t hub_enc_stereo_rec_check(const hub_enc_stereo_hist_t *h, const enc_link_rec_t *r);

#ifdef __cplusplus
}
#endif
