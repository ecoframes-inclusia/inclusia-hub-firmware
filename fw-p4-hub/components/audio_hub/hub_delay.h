/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_delay: the presentation time's arithmetic (ADR-0015) for audio_hub, pure C for the host tests
 * (test/test_hub_delay.c). audio_hub.h has the contract; docs/runbooks/p4-audio-presentation.md the
 * latency parts and their sources.
 *
 * The plan: each path is delayed by T minus its own latency, never negative; a path slower than T plays
 * as early as it can and is late by the difference.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_DELAY_PATHS   2     /* = AUDIO_HUB_PATHS: 0 Auracast, 1 local output */
#define HUB_DELAY_MIN_MS  100   /* = AUDIO_HUB_PRESENTATION_MIN_MS */
#define HUB_DELAY_MAX_MS  2000  /* = AUDIO_HUB_PRESENTATION_MAX_MS */

/*
 * The input part of every path's latency: a sample waits in the USB input for the level the feedback
 * holds after a read (CONFIG_HUB_USB_TARGET_MS) plus the block read. AUDIO_HUB_*_LATENCY_US_EST were
 * written for the default target of 8 ms (13 ms); a deeper cushion (bench variant usbcushion, 2026-10-02)
 * adds its extra here, so the delay line delays each path that much less and the sound stays at T: the
 * cushion comes out of T's budget (as P = T - O does for the phones: net_mcast's O reads the same target).
 */
#define HUB_DELAY_INPUT_EST_US 13000u

/** The input part for this target (ms) and block: target + one block, in us. */
uint32_t hub_delay_input_us(uint32_t target_ms, uint32_t block_frames, uint32_t rate_hz);

/** A path estimate written with HUB_DELAY_INPUT_EST_US, with the input part input_us instead. */
uint32_t hub_delay_est_with_input(uint32_t est_us, uint32_t input_us);

/*
 * dma-cushion (2026-10-28, Kconfig AUDIO_HUB_DMA_BLOCKS): the S31 buses' DMA part of the Auracast path. The estimate
 * (AUDIO_HUB_AURACAST_LATENCY_US_EST, "P4 I2S DMA 15 (3 descriptors)") and every Auracast latency measured so far
 * (kit.ini, the API, the console) are for HUB_DELAY_DMA_EST_BLOCKS; each block more queues one more block period
 * between the audio task and the wire, so audio_hub adds it to the path's latency in use (estimate or set) and the
 * delay line delays the path that much less: the sound stays at T. The local output (monitor_out's own ring and
 * I2S2) and the phones (P = T - O) do not go through these buses and do not move.
 */
#define HUB_DELAY_DMA_EST_BLOCKS 3u

/** An Auracast latency for HUB_DELAY_DMA_EST_BLOCKS (us) with dma_blocks of block_us instead (never shorter: there are
 *  never fewer blocks than the estimate's). 0 stays 0 (no latency set). */
uint32_t hub_delay_with_dma(uint32_t us, uint32_t dma_blocks, uint32_t block_us);

/** T is 0 (off) or HUB_DELAY_MIN_MS..HUB_DELAY_MAX_MS. */
bool hub_delay_t_valid(uint32_t t_ms);

/** A path latency given to audio_hub_set_path_latency_us(): 0 (the estimate) or 1..HUB_DELAY_MAX_MS ms. */
bool hub_delay_latency_valid(uint32_t us);

typedef struct {
    uint32_t t_ms;                              /* T; 0 = off */
    uint32_t latency_us[HUB_DELAY_PATHS];       /* in use: the set value, else the estimate */
    bool latency_set[HUB_DELAY_PATHS];
    uint32_t delay_frames[HUB_DELAY_PATHS];     /* T - latency, rounded to the nearest frame; 0 if negative */
    uint32_t delay_us[HUB_DELAY_PATHS];         /* delay_frames in us (rounded) */
    uint32_t late_us[HUB_DELAY_PATHS];          /* latency - T when positive, else 0 (0 while off) */
} hub_delay_plan_t;

/**
 * Plan the delays for T (t_ms, 0 = off: every delay and lateness 0). set_us[p]: the latency set for path
 * p, 0 = none (est_us[p] is used). rate_hz: the audio frame rate (48000).
 */
void hub_delay_plan(hub_delay_plan_t *p, uint32_t t_ms, const uint32_t set_us[HUB_DELAY_PATHS],
                    const uint32_t est_us[HUB_DELAY_PATHS], uint32_t rate_hz);

/** Frames the delay line must hold: the largest possible delay (HUB_DELAY_MAX_MS) plus one block. */
uint32_t hub_delay_capacity_frames(uint32_t rate_hz, uint32_t block_frames);

/*
 * The delay line: one ring of interleaved s16 frames (audio_hub: the 8 stream channels, hub_feed.h)
 * written once per block, read by several readers (the Auracast buses, the local output), each at its own
 * delay. The audio task is the only user of a line and its readers; the memory comes from the control
 * task, already zeroed.
 */
typedef struct {
    int16_t *buf;       /* cap * ch samples */
    uint32_t cap;       /* frames */
    uint32_t ch;
    uint32_t wpos;      /* frame index written next */
} hub_delay_line_t;

/**
 * Use mem (cap_frames * ch samples) as the line. Nothing is cleared here (1.5 MB would take the audio
 * task too long): mem must be zero, i.e. silence before the first write. False on bad arguments.
 */
bool hub_delay_line_attach(hub_delay_line_t *l, int16_t *mem, uint32_t cap_frames, uint32_t ch);

/** Append n interleaved frames (n <= cap). */
void hub_delay_line_write(hub_delay_line_t *l, const int16_t *in, uint32_t n);

typedef struct {
    uint32_t delay;     /* frames; during a crossfade the delay faded from */
    uint32_t target;    /* the delay faded to */
    uint32_t xfade_len; /* frames */
    uint32_t xfade_pos;
    bool fading;
} hub_delay_reader_t;

void hub_delay_reader_init(hub_delay_reader_t *rd, uint32_t delay_frames, uint32_t xfade_frames);

/**
 * Move to a new delay: a linear crossfade of xfade_frames from the old read position to the new one (the
 * listener hears a jump by the difference, without a click). Refused (false) while a crossfade runs: the
 * caller keeps the change until hub_delay_reader_settled().
 */
bool hub_delay_reader_set(hub_delay_reader_t *rd, uint32_t delay_frames);

bool hub_delay_reader_settled(const hub_delay_reader_t *rd);

/** The delay the reader ends at (its target). */
uint32_t hub_delay_reader_delay(const hub_delay_reader_t *rd);

/**
 * The n frames of the last hub_delay_line_write() (of n frames), as delayed by the reader, into out
 * (n * ch samples). Every delay of the reader must be <= cap - n (hub_delay_capacity_frames() gives that
 * room for any valid T); larger ones are clamped to it.
 */
void hub_delay_line_read(const hub_delay_line_t *l, hub_delay_reader_t *rd, int16_t *out, uint32_t n);

/*
 * s31tdm (2026-10-24): the same delay line of 32-bit frames, so the Auracast path keeps its 24 bits through T (audio_hub:
 * the two TDM buses' 8 slots, hub_tdm_join()). The same readers; one reader reads one line. A crossfade's weights are
 * Q24 integers (the 16-bit line's float would lose the low bits of a 32-bit sample), the same weights (pos + 1) /
 * (len + 1): every output sample lies between the two it fades, and after the fade the new position plays exactly.
 */
typedef struct {
    int32_t *buf;       /* cap * ch samples */
    uint32_t cap;       /* frames */
    uint32_t ch;
    uint32_t wpos;      /* frame index written next */
} hub_delay_line32_t;

bool hub_delay_line32_attach(hub_delay_line32_t *l, int32_t *mem, uint32_t cap_frames, uint32_t ch);
void hub_delay_line32_write(hub_delay_line32_t *l, const int32_t *in, uint32_t n);
void hub_delay_line32_read(const hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *out, uint32_t n);

/*
 * taps-cost (2026-10-26): writing in place and reading into two blocks, so the audio task builds its frames straight
 * into the line (PSRAM) and reads them straight back into its own blocks, without a staging block and its copies.
 * The samples are those of hub_delay_line_write() / hub_delay_line32_write() / hub_delay_line32_read().
 */

/** The next n frames of the line (n <= cap) as at most two runs: *first gets the returned number of frames, *second
 *  the rest (NULL when none). Fill both, then hub_delay_line_commit(l, n). */
uint32_t hub_delay_line_spans(const hub_delay_line_t *l, uint32_t n, int16_t **first, int16_t **second);
void hub_delay_line_commit(hub_delay_line_t *l, uint32_t n);
uint32_t hub_delay_line32_spans(const hub_delay_line32_t *l, uint32_t n, int32_t **first, int32_t **second);
void hub_delay_line32_commit(hub_delay_line32_t *l, uint32_t n);

/** hub_delay_line32_read() into two blocks of half the line's width (ch even): channels 0 .. ch/2 - 1 of each frame to
 *  out0, the others to out1 (the two TDM buses, hub_tdm_split()). */
void hub_delay_line32_read_split(const hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *out0, int32_t *out1,
                                 uint32_t n);

/** dac5122 (lock-dac 2026-11-03): hub_delay_line32_read() of a line 6 channels wide, into two TDM blocks of 4 words a frame:
 *  channels 0..3 to out0's words 0..3, channels 4..5 to out1's words 0..1; out1's words 2 and 3 stay as they are. */
void hub_delay_line32_read_4_2(const hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *out0, int32_t *out1,
                               uint32_t n);

/** dac5122 (2026-10-31): channels c0 and c1 (< the line's ch) of hub_delay_line32_read()'s frames only, written to
 *  out[f * stride + o0] and out[f * stride + o1] (the line out's two slots of bus B's TDM block, read at their own
 *  delay); every other word of out is left as it is. The same samples and crossfade as the full read. */
void hub_delay_line32_read_pair(const hub_delay_line32_t *l, hub_delay_reader_t *rd, uint32_t c0, uint32_t c1,
                                int32_t *out, uint32_t stride, uint32_t o0, uint32_t o1, uint32_t n);

#ifdef __cplusplus
}
#endif
