/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "clock_check.h"

#include <math.h>

/* Doubles: the check runs once a minute in a low-priority task (soft float on the P4 is fine there),
 * and a window of hours of frames times 1e12 does not fit an int64. */

uint32_t clk_check_millihz(uint64_t frames, int64_t span_us)
{
    if (span_us <= 0) {
        return 0;
    }
    double mhz = (double)frames * 1e9 / (double)span_us;
    if (mhz >= 4294967295.0) {
        return UINT32_MAX;
    }
    return (uint32_t)llround(mhz);
}

int32_t clk_check_ppm(uint64_t frames, int64_t span_us, uint32_t nominal_hz)
{
    if (span_us <= 0 || nominal_hz == 0) {
        return 0;
    }
    double ppm = ((double)frames * 1e6 / ((double)span_us * (double)nominal_hz) - 1.0) * 1e6;
    if (ppm > CLK_CHECK_PPM_LIMIT) {
        return CLK_CHECK_PPM_LIMIT;
    }
    if (ppm < -CLK_CHECK_PPM_LIMIT) {
        return -CLK_CHECK_PPM_LIMIT;
    }
    return (int32_t)llround(ppm);
}

bool clk_check_within(int32_t ppm, uint32_t limit_ppm)
{
    int64_t mag = ppm < 0 ? -(int64_t)ppm : (int64_t)ppm;
    return mag <= (int64_t)limit_ppm;
}

clk_check_rate_t clk_check_rate(uint64_t frames, int64_t span_us, uint32_t warn_ppm)
{
    clk_check_rate_t r = {0};
    if (span_us <= 0) {
        return r;
    }
    r.millihz = clk_check_millihz(frames, span_us);
    r.ppm = clk_check_ppm(frames, span_us, CLK_CHECK_NOMINAL_HZ);
    if (r.millihz == 0) {
        r.millihz = 1; /* measured, and no frames at all: still "measured" (ppm -1000000) */
    }
    r.warn = !clk_check_within(r.ppm, warn_ppm);
    return r;
}

clk_check_rate_t clk_check_worse(clk_check_rate_t a, clk_check_rate_t b)
{
    if (a.millihz == 0) {
        return b;
    }
    if (b.millihz == 0) {
        return a;
    }
    int64_t ma = a.ppm < 0 ? -(int64_t)a.ppm : a.ppm;
    int64_t mb = b.ppm < 0 ? -(int64_t)b.ppm : b.ppm;
    return mb > ma ? b : a;
}

int clk_check_pick(const clk_check_rate_t *probe, int n, uint32_t ok_ppm)
{
    int best = -1;
    int64_t best_mag = 0;
    for (int i = 0; i < n; i++) {
        if (probe[i].millihz == 0) {
            continue;
        }
        if (clk_check_within(probe[i].ppm, ok_ppm)) {
            return i;
        }
        int64_t mag = probe[i].ppm < 0 ? -(int64_t)probe[i].ppm : probe[i].ppm;
        if (best < 0 || mag < best_mag) {
            best = i;
            best_mag = mag;
        }
    }
    return best;
}

clk_check_verdict_t clk_check_confirm(clk_check_confirm_t *prev, clk_check_rate_t dma, clk_check_rate_t wire,
                                      int32_t wire_steps)
{
    bool d = dma.millihz != 0 && dma.warn;
    bool w = wire.millihz != 0 && wire.warn;
    bool glitch = wire_steps != 0 && dma.millihz != 0 && !dma.warn;
    if (glitch) {
        w = false;
    }
    clk_check_verdict_t v = CLK_CHECK_OK;
    if ((d && w) || (d && prev->dma) || (w && prev->wire)) {
        v = CLK_CHECK_WARN;
    } else if (d || w || glitch) {
        v = CLK_CHECK_SUSPECT;
    }
    prev->dma = d;
    prev->wire = w;
    return v;
}

int32_t clk_check_step_offset(uint64_t edges, int64_t span_us, uint32_t ref_millihz, uint32_t step,
                              uint32_t tol_edges)
{
    if (span_us <= 0 || ref_millihz == 0 || step == 0) {
        return 0;
    }
    double expected = (double)ref_millihz * (double)span_us / 1e9;
    double diff = (double)edges - expected;
    double k = (double)llround(diff / (double)step);
    if (k == 0.0 || fabs(diff - k * (double)step) > (double)tol_edges) {
        return 0;
    }
    return (int32_t)k;
}

uint32_t clk_check_count_delta(int32_t now, int32_t before)
{
    return (uint32_t)now - (uint32_t)before;
}
