/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Bench test 1 of ADR-0020: extra encoders timed per core (mcast_bench.h, docs/multicast.md "Encoder budget for
 * sixteen streams"). */
#include "mcast_bench.h"

#include <inttypes.h>
#include <stdio.h>

uint8_t mcast_bench_channel(unsigned k, uint8_t on_mask)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 8; i++) {
        n += (on_mask >> i) & 1u;
    }
    if (n == 0) {
        return (uint8_t)(k % 8);
    }
    unsigned want = k % n;
    for (unsigned i = 0; i < 8; i++) {
        if (((on_mask >> i) & 1u) && want-- == 0) {
            return (uint8_t)i;
        }
    }
    return 0; /* not reached */
}

void mcast_bench_cycle(mcast_bench_core_t *c, uint32_t us)
{
    c->us_sum += us;
    c->cycles++;
    if (us > c->us_max) {
        c->us_max = us;
    }
}

void mcast_bench_late(mcast_bench_core_t *c)
{
    c->late++;
    c->late_boot++;
}

static void next_line(mcast_bench_core_t *c)
{
    c->us_sum = 0;
    c->cycles = 0;
    c->us_max = 0;
    c->late = 0;
}

int mcast_bench_line(const char *mode, mcast_bench_core_t *core1, mcast_bench_core_t *core0, char *out, size_t cap)
{
    int n = snprintf(out, cap, "bench: %s", mode);
    size_t o = n > 0 ? (size_t)n : 0;
    if (core1->n > 0 && o < cap) {
        n = snprintf(out + o, cap - o, " | core 1 +%u enc avg %" PRIu32 " max %" PRIu32 " us", (unsigned)core1->n,
                     core1->cycles ? (uint32_t)(core1->us_sum / core1->cycles) : 0, core1->us_max);
        o += n > 0 ? (size_t)n : 0;
    }
    if (core0->n > 0 && o < cap) {
        n = snprintf(out + o, cap - o, " | core 0 %u enc avg %" PRIu32 " max %" PRIu32 " us, late %" PRIu32
                     " (since boot %" PRIu32 ")", (unsigned)core0->n,
                     core0->cycles ? (uint32_t)(core0->us_sum / core0->cycles) : 0, core0->us_max, core0->late,
                     core0->late_boot);
    }
    next_line(core1);
    next_line(core0);
    return n;
}
