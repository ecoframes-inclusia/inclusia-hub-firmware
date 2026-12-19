/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Bench test 1 of ADR-0020 (docs/multicast.md "Encoder budget for sixteen streams"): extra Opus encoders that load
 * the P4 like up to sixteen phone streams, timed per core. Bench builds only (CONFIG_HUB_MCAST_BENCH_ENC_CORE1 /
 * _CORE0, 0 by default); their packets are thrown away. The pure part, host-tested (test/test_mcast_bench.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_BENCH_MAX      16 /* extra encoders per core */
#define MCAST_BENCH_LINE_CAP 192

typedef struct {
    uint8_t n;          /* extra encoders on this core */
    uint64_t us_sum;    /* since the last stats line */
    uint32_t cycles;
    uint32_t us_max;    /* since the last stats line */
    uint32_t late;      /* frames skipped because this core's encoders had not finished the one before */
    uint32_t late_boot;
} mcast_bench_core_t;

/** The stream-tap channel extra encoder k reads: the channels of the streams on air (bit i of on_mask = stream
 *  i + 1 sends) in turn, so every extra encoder codes film audio, never the silence of an unused channel; 8 bits.
 *  No stream on air: channel k % 8. */
uint8_t mcast_bench_channel(unsigned k, uint8_t on_mask);

/** One 20 ms cycle of this core's extra encoders took us (wall clock). */
void mcast_bench_cycle(mcast_bench_core_t *c, uint32_t us);

/** A frame this core skipped: its encoders were still busy with the one before. */
void mcast_bench_late(mcast_bench_core_t *c);

/** The stats line "bench: <mode> | core 1 +N enc avg A max M us | core 0 N enc avg A max M us, late L (since boot
 *  B)" into out (cap bytes, MCAST_BENCH_LINE_CAP); a core without extra encoders is left out. Starts the next line's
 *  counts. Returns what snprintf returns (the last part written). */
int mcast_bench_line(const char *mode, mcast_bench_core_t *core1, mcast_bench_core_t *core0, char *out, size_t cap);
