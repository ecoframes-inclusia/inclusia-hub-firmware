/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_perf_calc - the plain arithmetic of the screen's measurements (ui_perf.c, docs/ui.md "Measuring the screen"): min /
 * median / max of a series, a share in tenths of a percent, the bench driver's synthetic meter levels. No LVGL, so it
 * is host-tested (test/test_ui_perf.c). Private to hub_ui.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t n, min, median, max;
} ui_perf_summary_t;

/** min, median (of an even count: the mean of the two middle ones, rounded down) and max of `n` samples. Sorts
 *  `samples` in place. All 0 without samples. */
ui_perf_summary_t ui_perf_summarize(uint32_t *samples, size_t n);

/** part / whole in tenths of a percent, rounded; 0 when whole is 0. */
uint32_t ui_perf_permille(uint64_t part, uint64_t whole);

/** The synthetic level (dBFS, -50 .. -6) of meter `meter` at step `step`: a triangle wave with a period and a phase
 *  of its own per meter, different from the step before at every step, so every meter redraws at every step. */
float ui_perf_synth_db(int meter, uint32_t step);

#ifdef __cplusplus
}
#endif
