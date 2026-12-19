/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_pace - how far the audio task is behind its I2S pace (pair-cost2, 2026-10-31; pure C, host-tested in
 * test/test_hub_pace.c; docs/runbooks/p4-audio-stereo.md section 4.2).
 *
 * Bench M1 on d4db7595 (measurements/stereo-m1-rerun-2026-10-31.md): with two stereo pairs the hub's rows showed catch-up
 * trims, 20 ms USB input silences, TDM steps and a USB feedback that worked 2-3 times harder than the stereo-off control,
 * although a block cost only ~0.2 ms more and core 0 still waited ~1.3 ms a block. The hub log
 * shows the chain every time: a run of slow blocks puts the task behind its pace by 20 ms and more (the input's level
 * after the blocks reached 41-43 ms against 19.5 on pace: the frames wait in the FIFO instead of the DMA), the catch-up
 * trim takes that whole lag for an excess ("+20 ms at once" above the target) and skips 20-30 ms in 5-6 blocks, the
 * task then catches up and the FIFO runs dry (lowest 3.9-4.7 ms after the blocks): one USB underrun, 20 ms of silence
 * on every output, a refill and the feedback's boost. The control's lag peaks stayed below the ceiling (FIFO at most
 * 30-35.5 ms after the blocks), so it never trimmed. The FIFO plus the DMA's queue is what the feedback and the trim
 * must hold; the FIFO alone moves with the task's lag.
 *
 * This tracker gives that lag. A write that sat in the I2S driver until the DMA finished a block (bus 0's end of block
 * fell inside the write) returned on pace: from it the next write is due one block period after that end of block.
 * A write that returns later than due is behind by the difference; one that did not wait (a free DMA block was there)
 * moves the due time on by one period. An end of block inside a write while the task is behind (a coincidence: the
 * write did not wait) does not re-anchor, unless it was due (within half a block), the write sat in the driver for a
 * quarter block or more, or the write before waited too: after the buses played silence (the task was behind by more
 * than the DMA's cushion) the pace itself moves on by the silent blocks, and the second write in a row that waits
 * takes the new pace. Before the first anchor and after hub_pace_reset() (no bus written: the clock pause) the lag is 0.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_PACE_LAG_MAX_US 100000u /* a lag is never taken for more than this (the DMA's cushion is 10-25 ms) */

typedef struct {
    uint32_t block_us;
    bool anchored;     /* a write that waited for the DMA gave the pace */
    bool waited_last;  /* the last write had an end of block inside it but did not give the pace */
    int64_t due_us;    /* when the next write returns on pace (the DMA's next end of block) */
    uint32_t lag_us;   /* the last write's lag */
} hub_pace_t;

void hub_pace_init(hub_pace_t *p, uint32_t block_us);

/** The pace is unknown again (no bus was written this block): lag 0 until a write waits. */
void hub_pace_reset(hub_pace_t *p);

/**
 * After one block's writes: start_us when they began, done_us when they returned, eof_us the time of bus 0's last end
 * of block (0: none yet). Returns the lag at done_us in us (0 on pace or unknown, at most HUB_PACE_LAG_MAX_US).
 */
uint32_t hub_pace_write(hub_pace_t *p, int64_t start_us, int64_t done_us, int64_t eof_us);

/** The lag of the last write (hub_pace_write()'s result). */
static inline uint32_t hub_pace_lag_us(const hub_pace_t *p)
{
    return p->lag_us;
}

/** A USB FIFO level without the task's lag (audio_hub_stats_t.fifo_paced_us): the level less the lag, never below 0. */
static inline uint32_t hub_pace_level_us(uint32_t level_us, uint32_t lag_us)
{
    return level_us > lag_us ? level_us - lag_us : 0u;
}

/** A lag (clamped to HUB_PACE_LAG_MAX_US) as whole frames of the input at rate_hz (a multiple of 100, at most 192 kHz),
 *  in bytes of frame_bytes each. */
uint32_t hub_pace_lag_bytes(uint32_t lag_us, uint32_t rate_hz, uint32_t frame_bytes);

#ifdef __cplusplus
}
#endif
