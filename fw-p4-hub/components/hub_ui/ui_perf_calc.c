/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_perf_calc - the plain arithmetic of the screen's measurements (ui_perf_calc.h).
 */
#include "ui_perf_calc.h"

#include <stdlib.h>

#define SYNTH_LOW_DB  (-50.0f)
#define SYNTH_HIGH_DB (-6.0f)

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

ui_perf_summary_t ui_perf_summarize(uint32_t *samples, size_t n)
{
    ui_perf_summary_t s = {0, 0, 0, 0};
    if (n == 0) {
        return s;
    }
    qsort(samples, n, sizeof samples[0], cmp_u32);
    s.n = (uint32_t)n;
    s.min = samples[0];
    s.max = samples[n - 1];
    s.median = n % 2 ? samples[n / 2]
                     : (uint32_t)(((uint64_t)samples[n / 2 - 1] + samples[n / 2]) / 2);
    return s;
}

uint32_t ui_perf_permille(uint64_t part, uint64_t whole)
{
    return whole ? (uint32_t)((part * 1000 + whole / 2) / whole) : 0;
}

float ui_perf_synth_db(int meter, uint32_t step)
{
    /* An even period has no flat top: two steps in a row never give the same value. */
    const uint32_t m = meter < 0 ? 0 : (uint32_t)meter;
    const uint32_t period = 24 + 6 * (m % 16);
    const uint32_t p = (step + 7 * m) % period;
    const float x = 2 * p < period ? 2.0f * (float)p / (float)period : 2.0f - 2.0f * (float)p / (float)period;
    return SYNTH_LOW_DB + (SYNTH_HIGH_DB - SYNTH_LOW_DB) * x;
}
