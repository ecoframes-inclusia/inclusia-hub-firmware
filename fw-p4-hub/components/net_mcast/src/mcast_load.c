/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The sender task's load per 20 ms cycle (mcast_load.h, docs/multicast.md "Encoder complexity"). */
#include "mcast_load.h"

#include <inttypes.h>
#include <stdio.h>

bool mcast_load_cycle(mcast_load_t *l, uint32_t work_us)
{
    if (work_us > l->work_max_line) {
        l->work_max_line = work_us;
    }
    if (work_us <= MCAST_LOAD_BUDGET_US) {
        return false;
    }
    l->over++;
    l->over_line++;
    return true;
}

int mcast_load_line(mcast_load_t *l, char *out, size_t cap)
{
    int n = snprintf(out, cap, "over %" PRIu32 " (since boot %" PRIu32 ", longest %" PRIu32 " us)", l->over_line,
                     l->over, l->work_max_line);
    l->over_line = 0;
    l->work_max_line = 0;
    return n;
}
