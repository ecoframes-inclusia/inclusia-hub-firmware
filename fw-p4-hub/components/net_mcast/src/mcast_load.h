/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The sender task's load per 20 ms cycle (docs/multicast.md "Encoder complexity"): the pure part, host-tested
 * (test/test_mcast_load.c). A cycle's work is encoding and sending every stream plus the direct copies; a cycle that
 * took longer than the 20 ms frame is an overrun: the next frame starts late and its packets leave late.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_LOAD_BUDGET_US 20000u /* one frame */
#define MCAST_LOAD_LINE_CAP  64

typedef struct {
    uint32_t over;          /* cycles over the budget since boot */
    uint32_t over_line;     /* ... since the last stats line */
    uint32_t work_max_line; /* the longest cycle since the last stats line (us) */
} mcast_load_t;

/** One cycle's work in us (wall clock, so time taken by higher-priority tasks on the core counts). True when it
 *  overran the budget. */
bool mcast_load_cycle(mcast_load_t *l, uint32_t work_us);

/** The stats line's part "over N (since boot M, longest X us)" into out (cap bytes, MCAST_LOAD_LINE_CAP); starts
 *  the next line's counts. Returns what snprintf returns. */
int mcast_load_line(mcast_load_t *l, char *out, size_t cap);
