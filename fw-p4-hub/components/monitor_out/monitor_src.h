/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * monitor_src - what the local speaker plays, picking it out of an audio_hub tap block, and the
 * playback timing (start level, latency, fades).
 *
 * Pure C (no ESP-IDF), so the rules are host-tested (test/test_monitor_out.c). monitor_out keeps the
 * selection packed in one atomic int, read by both of its taps in the audio task:
 *   -1                          off
 *   0 .. 255                    raw USB input channel (audio_hub_add_tap, usb_audio_channels() wide)
 *   MONITOR_SRC_BCAST_BASE + k  broadcast channel k = (board - 'A') * 2 + slot (audio_hub_add_local_tap,
 *                               AUDIO_HUB_FEED_CHANNELS wide: the broadcast feed, delayed to the
 *                               presentation time T while T is on)
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MONITOR_SRC_OFF = 0,
    MONITOR_SRC_USB,       /* raw USB input channel */
    MONITOR_SRC_BROADCAST, /* broadcast channel: the broadcast as sent to its S31, at T while T is on */
} monitor_src_kind_t;

typedef struct {
    monitor_src_kind_t kind;
    int index; /* channel in that tap, 0-based; -1 when off */
} monitor_src_t;

#define MONITOR_SRC_PACKED_OFF (-1)
#define MONITOR_SRC_BCAST_BASE 0x100
/* A tap is at most 255 channels wide (uint8_t), so this index never names a real channel. */
#define MONITOR_SRC_MAX_INDEX 255

/** Pack kind + index; a negative index (or kind OFF) is off, an index above 255 becomes 255. */
int monitor_src_pack(monitor_src_kind_t kind, int index);

/** Unpack; anything negative is off. */
monitor_src_t monitor_src_unpack(int packed);

typedef enum {
    MONITOR_TAKE_NONE = 0,     /* off, or the selection belongs to the other tap */
    MONITOR_TAKE_COPIED,       /* out[0 .. n_frames-1] holds the selected channel */
    MONITOR_TAKE_OUT_OF_RANGE, /* selection is for this tap, but it has no such channel */
} monitor_take_t;

/**
 * Called by a tap of kind `tap_kind` (MONITOR_SRC_USB or MONITOR_SRC_BROADCAST) with its interleaved
 * block (`channels` wide): copies the selected channel into out[n_frames] when the selection is for
 * this tap. Never blocks, never reads outside frames[n_frames * channels].
 */
monitor_take_t monitor_src_take(int packed, monitor_src_kind_t tap_kind, const int16_t *frames, size_t n_frames,
                                unsigned channels, int16_t *out);

/**
 * tap-idle (2026-10-26): true when the raw USB tap has nothing to do for this selection (off, or a broadcast), so
 * monitor_out tells audio_hub (audio_hub_tap_set_idle) to skip it and its 16-bit copy of the input. A USB selection,
 * even one past the tap's width, is not idle: the tap must run to flag no_source.
 */
bool monitor_src_usb_tap_idle(int packed);

/* ---- The tap side (added 2026-10-01): from a tap block into the playback ring ---- */

/** One audio_hub block (5 ms at 48 kHz), the most a tap copies at once. */
#define MONITOR_SRC_PIECE_FRAMES 240

typedef struct {
    audio_ring_t *ring;     /* mono s16, written only from the audio task */
    atomic_bool no_source;  /* the selection names a channel its tap does not have */
    atomic_uint dropped;    /* pieces the ring had no room for (playback behind) */
} monitor_feed_t;

/**
 * A tap of kind `tap_kind` got a block: copy the selected channel into f->ring, in pieces of at most
 * MONITOR_SRC_PIECE_FRAMES, each whole or not at all (a dropped piece is counted). Keeps f->no_source
 * up to date for a selection of this kind. Returns true when at least one piece went into the ring
 * (the playback task may be waiting for it). Never blocks.
 */
bool monitor_src_feed(monitor_feed_t *f, int packed, monitor_src_kind_t tap_kind, const int16_t *frames,
                      size_t n_frames, unsigned channels);

/* ---- Playback timing (added 2026-10-01, ADR-0015; docs/monitor-out.md "Latency") ---- */

/** One audio_hub block and one I2S2 DMA descriptor: 240 frames at 48 kHz. */
#define MONITOR_SRC_BLOCK_US 5000u
/** I2S2 DMA descriptors of one block each. ESP-IDF's TX queue holds desc_num - 1 free ones, so a writer
 *  can fill 3 ahead of the one playing and then waits for it to end. */
#define MONITOR_SRC_DMA_DESC 4u
/** ES8311 DAC interpolation filters and the NS4150B class-D amplifier: about 1 ms (estimate). */
#define MONITOR_SRC_DAC_US 1000u

/**
 * Blocks the ring must hold before the playback starts: MONITOR_SRC_DMA_DESC (3 go straight into the
 * free DMA descriptors, the 4th waits for the one playing) plus the cushion, rounded up to whole blocks,
 * that keeps the ring from running dry afterwards. A cushion under one block counts as one.
 */
unsigned monitor_src_start_blocks(unsigned cushion_ms);

/**
 * From a block's arrival in the tap to its first sample leaving I2S2, when the playback started right
 * after the block that reached the start level: (start_blocks - 1) blocks plus the phase between
 * audio_hub's blocks and I2S2's descriptors, (0, 1] block, fixed at the start (both run on audio_hub's
 * clock). Returns the middle of that range: the true value is within +- MONITOR_SRC_BLOCK_US / 2.
 */
uint32_t monitor_src_ring_dma_us(unsigned start_blocks);

/**
 * The local path's own latency for audio_hub_set_path_latency_us(AUDIO_HUB_PATH_LOCAL): a sample's
 * wait in the hub's USB FIFO (usb_target_ms, the level the feedback holds after a read, plus the 5 ms
 * block read; docs/runbooks/p4-audio-presentation.md) + monitor_src_ring_dma_us() + MONITOR_SRC_DAC_US.
 */
uint32_t monitor_src_local_latency_us(unsigned cushion_ms, unsigned usb_target_ms);

/** Fade a mono block linearly over its n samples: in (from silence to full) or out (to silence). */
void monitor_src_ramp(int16_t *buf, size_t n, bool fade_in);

/* ---- A late playback task (added 2026-10-08; docs/monitor-out.md "Clicks") ---- */

/**
 * The playback task was late (core 1 busy above it): I2S2 played `silent` blocks of zeros (ESP-IDF's
 * on_send_q_ovf, one per descriptor that started without new data), so every block still in the ring
 * now plays that much later than the latency reported to audio_hub, and the ring keeps the extra.
 * Skip that many of the oldest whole blocks (MONITOR_SRC_PIECE_FRAMES mono samples each; at most what
 * the ring holds) to bring it back. Consumer side. Returns the blocks skipped.
 */
unsigned monitor_src_skip_late(audio_ring_t *ring, unsigned silent);

#ifdef __cplusplus
}
#endif
