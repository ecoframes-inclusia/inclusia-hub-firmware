/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * enc_frame: the encoder's frames from the hub's blocks, stereo included (fw-p4-enc's default image; ADR-0036 S2,
 * docs/p4-enc.md sections 11 and 12; pure C, host-tested in test/test_enc_frame.c).
 *
 * - enc_frame_block(): one block of one link channel into a frame's 16-bit buffer: mono (240 samples), stereo
 *   (240 L R pairs, interleaved: left from link channel c, right from the block's own right channel, or channel c on
 *   both sides when the block marks c mono), or rule 3's mix of a stereo channel the encoder takes in mono (more than
 *   its stereo_max): router_mono_s32_to_s16(L, R), the router's exact rule. Samples are rounded to 16 bits as the
 *   hub's own encoders get them (dsp_slot32_to_s16's rounding).
 * - enc_frame_stereo_set() / enc_frame_stereo_room_set() / enc_frame_restart(): what a frame encodes in stereo (by
 *   stereo_max, or by the room rule of 2026-10-31) and which channels get a fresh state.
 * - enc_frame_cost_x10() / enc_frame_stereo_max(): the reply's stereo_cost_x10 from the boot measurement, and the
 *   stereo_max the encoder announces from it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "enc_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One block of link channel c: h and payload of the received block (payload NULL = silence: a missing block or IDLE;
 * h NULL only with payload NULL). stereo: the frame encodes c in stereo (dst takes 2 x 240 interleaved samples), else
 * 240. A channel at or above h->channels is silence.
 */
void enc_frame_block(const enc_link_a2b_hdr_t *h, const uint8_t *payload, unsigned c, bool stereo, int16_t *dst);

/* The channels a frame encodes in stereo, from its first block: the lowest stereo_max of stereo_mask, of active. */
uint16_t enc_frame_stereo_set(const enc_link_a2b_hdr_t *h, uint16_t active, unsigned stereo_max);

/*
 * The same with the room rule (2026-10-31, docs/p4-enc.md section 12 "The encoder's room"): room_x10 0 =
 * enc_frame_stereo_set(); else the lowest enc_link_stereo_fit(popcount(active), cost_x10, room_x10, 16) of
 * stereo_mask & active (the hub asks at most that many, for the same active set).
 */
uint16_t enc_frame_stereo_room_set(const enc_link_a2b_hdr_t *h, uint16_t active, unsigned stereo_max, unsigned cost_x10,
                                   unsigned room_x10);

/*
 * The channels whose encoder is reset at a frame start (record flag RESTART): restart_next (asked before), every
 * channel newly active, and every channel whose stereo or mono changes; all of them only where active.
 */
uint16_t enc_frame_restart(uint16_t active, uint16_t prev_active, uint16_t stereo, uint16_t prev_stereo,
                           uint16_t restart_next);

/* One stereo encode in mono encodes x 10, rounded up, 10..40 (ENC_LINK_STEREO_COST_X10_*); 0 when mono_us is 0. */
unsigned enc_frame_cost_x10(uint32_t mono_us, uint32_t stereo_us);

/*
 * The stereo streams the encoder announces: the most n <= ENC_LINK_STEREO_MAX with the worse core still within
 * core_units_x10 (mono encodes x 10 per 20 ms frame on one core) when 16 streams are encoded, 8 a core, and
 * ceil(n / 2) of a core's are stereo at cost_x10 each. cost_x10 0 (not known) counts NP_STEREO_COST_X10_DEFAULT (20).
 */
unsigned enc_frame_stereo_max(unsigned cost_x10, unsigned core_units_x10);

#ifdef __cplusplus
}
#endif
