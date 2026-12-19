/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_pause: the S31 TDM buses' clock pause (tdm-pause 2026-10-27, show-blocking; audio_hub.h audio_hub_tdm_pause(),
 * docs/runbooks/p4-audio-s31tdm.md section 9), pure C for the host tests (test/test_hub_pause.c).
 *
 * Why: the S31's TDM receiver (slave I2S RX) has no frame mark: it takes the first word after its start as slot 0.
 * An S31 that restarts into a running hub clock (bench 2026-10-27: two Bluetooth controller asserts 8444) can come
 * back with its four languages rotated by 0-3 slots. s31-audio restarts its receiver in every clock gap
 * (s31-audio/slot-rotation); this gives it the gap: the bus's clock (BCLK and WS) stops for a while and starts again
 * at a frame start, exactly as at the hub's boot.
 *
 * Who does what. Any task asks (hub_pause_request(): the gap in blocks; a second ask while the bus is paused makes the
 * gap last at least that long from then on). The audio task asks hub_pause_next() once a block for every bus, where
 * it writes the bus, and does what it says:
 *
 *   HUB_PAUSE_SEND     write the block as always (no pause: the only answer while nobody asks);
 *   HUB_PAUSE_STOP     stop the bus now (i2s_channel_disable: BCLK and WS stop), do not write;
 *   HUB_PAUSE_HOLD     the bus is stopped: do not write (the block is dropped for this bus only);
 *   HUB_PAUSE_RESTART  the gap is over: once the other buses' writes are done, fill the bus's DMA with
 *                      HUB_PAUSE_PRELOAD_BLOCKS blocks of zeros and start it (i2s_channel_enable: the transmitter
 *                      and its FIFO reset, so the first word out is slot 0 of a frame); do not write this block.
 *
 * Nothing else changes: the router, the delay line and every tap run each block as before, so the bus's next block
 * after the restart is the one the other bus plays at that moment (same latency, nothing of the delay line lost or
 * shifted); the paused bus's broadcasts are silent for the gap plus the zero blocks. While every bus is stopped the
 * audio task is paced by a 5 ms timer instead of its writes (hub_pause_write_block()).
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_PAUSE_BUSES          2    /* = ROUTER_BUSES */
#define HUB_PAUSE_MS_DEFAULT     100u /* > the S31's 20 ms read timeout + one 5 ms chunk, with margin */
#define HUB_PAUSE_MS_MIN         30u
#define HUB_PAUSE_MS_MAX         1000u
/* = the TDM buses' DMA descriptors (one block each): 3, or CONFIG_AUDIO_HUB_DMA_BLOCKS (dma-cushion 2026-10-28, 3..6;
 * audio_hub.c asserts the two agree). The state machine does not depend on it; the host tests run their bus model at
 * every depth (HUB_PAUSE_PRELOAD_MAX). */
#ifdef CONFIG_AUDIO_HUB_DMA_BLOCKS
#define HUB_PAUSE_PRELOAD_BLOCKS CONFIG_AUDIO_HUB_DMA_BLOCKS
#else
#define HUB_PAUSE_PRELOAD_BLOCKS 3
#endif
#define HUB_PAUSE_PRELOAD_MAX    6

typedef enum {
    HUB_PAUSE_SEND = 0,
    HUB_PAUSE_STOP,
    HUB_PAUSE_HOLD,
    HUB_PAUSE_RESTART,
} hub_pause_act_t;

typedef struct {
    atomic_uint req;     /* gap asked for, in blocks (the largest since the audio task last looked); 0 = none */
    /* audio task only: */
    bool held;           /* the bus is stopped */
    uint32_t gap_blocks; /* blocks the gap lasts since its stop (a later ask may extend it) */
    uint32_t elapsed;    /* blocks since the stop */
    uint32_t pauses;     /* gaps finished (restarted) */
    uint32_t extended;   /* asks that came while the bus was stopped */
} hub_pause_bus_t;

typedef struct {
    hub_pause_bus_t bus[HUB_PAUSE_BUSES];
    bool linked;         /* night-1101: every bus does what bus 0 does (hub_pause_link()) */
} hub_pause_t;

void hub_pause_init(hub_pause_t *p);

/**
 * night-1101 (bench 2026-11-01, dac5122: 'TDM bus B: clock start after the pause: ESP_ERR_INVALID_STATE (pause 2)', then
 * bus B stuck until a reboot): with linked, the buses pause as one: a request for any bus is a request for bus 0, and
 * hub_pause_write_block() gives every bus bus 0's answer in the same block (stop, hold, restart together). Without it,
 * the two requests audio_hub made for the slave bus B and its master A could fall on both sides of the audio task's
 * look at bus 0 (another core): B stopped one block before A, came back alone one block before A, and A's restart,
 * which restarts B with it, restarted a running B. Set once before the audio task runs.
 */
void hub_pause_link(hub_pause_t *p, bool linked);

/** The gap of ms milliseconds in blocks of block_us (rounded up, at least 1). */
uint32_t hub_pause_blocks(uint32_t ms, uint32_t block_us);

/** Any task: ask bus for a gap of blocks (> 0). Never blocks; the audio task acts at its next block. */
void hub_pause_request(hub_pause_t *p, int bus, uint32_t blocks);

/** Audio task, once a block for each bus, where it writes the bus: what to do with it (above). */
hub_pause_act_t hub_pause_next(hub_pause_t *p, int bus);

/** What the audio task does to a bus for hub_pause_write_block() (audio_hub.c: the I2S driver; the tests: a model). */
typedef struct {
    void (*write)(void *ctx, int bus);   /* this block's words to the bus (blocks until its DMA takes them) */
    void (*stop)(void *ctx, int bus);    /* stop the bus's clock (i2s_channel_disable) */
    void (*restart)(void *ctx, int bus); /* HUB_PAUSE_PRELOAD_BLOCKS zero blocks, then start (i2s_channel_enable) */
    void (*wait)(void *ctx);             /* no bus was written this block: wait one block period (the timer) */
} hub_pause_ops_t;

/**
 * Audio task: one block's writes to the first n buses (n <= HUB_PAUSE_BUSES) by hub_pause_next(): writes, stops, then
 * the wait if no bus was written (so the task keeps its 5 ms pace), then the restarts, last, right after the other
 * buses' writes returned at their end-of-block: a restarted bus starts in step with them. Returns the buses written.
 */
int hub_pause_write_block(hub_pause_t *p, int n, const hub_pause_ops_t *ops, void *ctx);

#ifdef __cplusplus
}
#endif
