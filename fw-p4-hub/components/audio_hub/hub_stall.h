/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_stall - the audio task's stall watchdog (ADR-0028 point 2, 2026-10-08; pure C, host-tested in
 * test/test_hub_stall.c; docs/runbooks/p4-audio-stall.md).
 *
 * The kit on the night of 2026-10-07/08 (16-channel card, wide16): block_max 105-116 ms, the phones' sound
 * broke up, and the only clue was one number since boot. The watchdog keeps, for every 5 ms block, where its
 * time went (the USB read and the catch-up trim, the router, the taps and the slowest single tap, the delay
 * line), and from that:
 *   - the slowest block since start and the slowest of the last full 10 s window, each with its parts, its
 *     cause (the largest part) and when it started;
 *   - blocks over 5 ms (one block period) and over 10 ms (the I2S DMA's cushion: the buses may have carried
 *     silence; with a deeper DMA, AUDIO_HUB_DMA_BLOCKS, the cushion: hub_stall_set_dma_blocks());
 *   - blocks per second and the processing load of the last full second: 200 blocks = real time. Below 199
 *     (one fewer per extra DMA block) the task fell behind real time (the night: about 147 a second), the DMA played
 *     silence in between and
 *     every output (S31 buses, phones, kit speaker) broke up; behind_s counts such seconds;
 *   - the longest time the task was held between two blocks (from the end of its I2S writes to the next
 *     block's start: its bookkeeping, the USB FIFO's move into the 16-channel card's ring, and anything that
 *     took the CPU from it);
 *   - lean mode's decision (router_set_lean()): on after a full second behind real time or at HUB_STALL_LEAN_ON_PCT
 *     load or more; off after HUB_STALL_LEAN_OFF_S full seconds in a row at HUB_STALL_LEAN_OFF_PCT or less and not
 *     behind.
 * audio_hub.c times the parts with esp_timer and publishes the records through audio_hub_stats_t
 * (audio_hub_stall_t, field for field hub_stall_rec_t).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_STALL_SLOW_US      5000u    /* one block period */
#define HUB_STALL_LATE_US      10000u   /* two queued DMA blocks: slower, the buses may carry silence */
#define HUB_STALL_WINDOW_US    10000000 /* the recent window: 10 s */
#define HUB_STALL_SECOND_US    1000000
#define HUB_STALL_RT_BLOCKS    199u     /* blocks a second at least (200 = real time, 0.5 % margin) */

/*
 * dma-cushion (2026-10-28, Kconfig AUDIO_HUB_DMA_BLOCKS): the buses' DMA holds dma_blocks blocks of one block period
 * each. The I2S driver keeps dma_blocks - 1 sent blocks for the writer, so the task may fall behind its pace by
 * dma_blocks - 1 block periods before a bus plays a block nobody wrote (silence). The two thresholds above are those of
 * the default 3 blocks; hub_stall_set_dma_blocks() moves them with the depth: late = the cushion, and a second is behind
 * real time when it is short by the whole cushion (3 blocks: 2 short = 198, behind; 199 is not).
 */
#define HUB_STALL_DMA_BLOCKS_DEFAULT 3u
#define HUB_STALL_DMA_BLOCKS_MIN     3u
#define HUB_STALL_DMA_BLOCKS_MAX     6u

/** The DMA's cushion: (dma_blocks - 1) block periods, in us (dma_blocks clamped to MIN..MAX). */
uint32_t hub_stall_cushion_us(uint32_t dma_blocks, uint32_t block_us);

/** Blocks a full second needs not to be behind real time with this depth: HUB_STALL_RT_BLOCKS for 3, one fewer for
 *  every block more (clamped to MIN..MAX). */
uint16_t hub_stall_rt_blocks(uint32_t dma_blocks);
#define HUB_STALL_LEAN_ON_PCT  90u      /* lean mode on at this load (or behind) */
#define HUB_STALL_LEAN_OFF_PCT 60u      /* and off after HUB_STALL_LEAN_OFF_S seconds at most this load */
#define HUB_STALL_LEAN_OFF_S   10u

/* What took a block's time: its largest part (audio_hub_stall_cause_t, value for value). */
typedef enum {
    HUB_STALL_NONE = 0,  /* no block yet */
    HUB_STALL_INPUT,     /* the USB read (TinyUSB's FIFO, the 16-channel card's ring), fades, widening */
    HUB_STALL_TRIM,      /* the catch-up trim: its extra read and the splice (the FIFO was above the target) */
    HUB_STALL_ROUTER,    /* the router: meters, silence and clip checks, routing check, mixes, crossfades */
    HUB_STALL_TAPS,      /* building the tap blocks and the tap callbacks (tap names the slowest callback) */
    HUB_STALL_DELAY,     /* the presentation time's delay line (T on) */
} hub_stall_cause_t;

/* The kinds of tap (audio_hub_tap_kind_t, value for value). */
typedef enum {
    HUB_TAP_NONE = 0,
    HUB_TAP_RAW,          /* audio_hub_add_tap: the USB input */
    HUB_TAP_FEED,         /* audio_hub_add_feed_tap: the four outputs */
    HUB_TAP_LOCAL,        /* audio_hub_add_local_tap */
    HUB_TAP_STREAM,       /* audio_hub_add_stream_tap: net_mcast's 8-wide streams */
    HUB_TAP_LOCAL_STREAM, /* audio_hub_add_local_stream_tap */
    HUB_TAP_WIDE,         /* audio_hub_add_wide_stream_tap */
} hub_tap_kind_t;

/* One block's parts, in us. block = in + route + taps + delay; trim is the trim's share of in. */
typedef struct {
    uint32_t in_us;
    uint32_t trim_us;
    uint32_t route_us;
    uint32_t taps_us;
    uint32_t delay_us;
    uint32_t tap_max_us;   /* the slowest single tap callback */
    uint8_t tap_kind;      /* hub_tap_kind_t of that callback */
} hub_stall_parts_t;

/* A block on record (audio_hub_stall_t). */
typedef struct {
    uint32_t block_us;     /* in + route + taps + delay; 0 = none yet */
    uint32_t in_us;
    uint32_t trim_us;
    uint32_t route_us;
    uint32_t taps_us;
    uint32_t delay_us;
    uint32_t tap_max_us;
    uint8_t cause;         /* hub_stall_cause_t */
    uint8_t tap;           /* hub_tap_kind_t of the slowest tap callback */
    uint32_t at_ms;        /* the block's start, esp_timer ms */
} hub_stall_rec_t;

typedef struct {
    hub_stall_rec_t max;       /* the slowest block since init */
    hub_stall_rec_t recent;    /* the slowest block of the last full window (zero until one closed) */
    hub_stall_rec_t win;       /* the window being filled */
    int64_t win_start_us;
    uint32_t slow;             /* blocks over HUB_STALL_SLOW_US */
    uint32_t late;             /* blocks over HUB_STALL_LATE_US */
    /* the second being counted, and the last full one */
    bool started;
    int64_t sec_start_us;
    uint32_t sec_blocks;
    uint64_t sec_busy_us;
    uint16_t blocks_per_s;     /* the last full second, scaled to exactly one second */
    uint8_t load_pct;          /* processing time in the last full second, % (capped at 255) */
    uint32_t behind_s;         /* full seconds below HUB_STALL_RT_BLOCKS */
    bool behind;               /* the last full second was one of them */
    uint32_t held_max_us;      /* the longest time between a block's I2S writes and the next block */
    uint32_t held_at_ms;
    /* lean mode */
    bool lean;
    bool lean_changed;         /* lean changed at the second closed by the last hub_stall_block() */
    uint32_t calm_s;           /* full seconds in a row at HUB_STALL_LEAN_OFF_PCT or less, not behind */
    uint32_t lean_s;           /* full seconds closed in lean mode */
    /* dma-cushion: the thresholds in use (hub_stall_set_dma_blocks(); 0 = the defaults, as after a memset) */
    uint32_t late_us;          /* a block slower than this counts in late */
    uint16_t rt_blocks;        /* a full second with fewer blocks is behind */
} hub_stall_t;

/** Zeroes the watchdog; the thresholds are those of HUB_STALL_DMA_BLOCKS_DEFAULT. */
void hub_stall_init(hub_stall_t *s);

/** The thresholds for buses with dma_blocks DMA blocks of block_us (after hub_stall_init(), before the first block). */
void hub_stall_set_dma_blocks(hub_stall_t *s, uint32_t dma_blocks, uint32_t block_us);

/** The largest part of a block (TRIM when the trim is the largest share of the input and of the block). */
hub_stall_cause_t hub_stall_cause(const hub_stall_parts_t *p);

/** One block that started at t0_us. Returns true when it is the slowest since init (a new max). Closes a
 *  second (blocks_per_s, load_pct, behind) and a window (recent) when t0_us is past them. */
bool hub_stall_block(hub_stall_t *s, int64_t t0_us, const hub_stall_parts_t *p);

/** The time the task was held between the end of the previous block's I2S writes and the block at t0_us. */
void hub_stall_held(hub_stall_t *s, int64_t t0_us, uint32_t held_us);

#ifdef __cplusplus
}
#endif
