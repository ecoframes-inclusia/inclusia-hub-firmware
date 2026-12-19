/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_pace.h"

#include <string.h>

void hub_pace_init(hub_pace_t *p, uint32_t block_us)
{
    memset(p, 0, sizeof *p);
    p->block_us = block_us ? block_us : 1;
}

void hub_pace_reset(hub_pace_t *p)
{
    p->anchored = false;
    p->waited_last = false;
    p->lag_us = 0;
}

static uint32_t anchor(hub_pace_t *p, int64_t eof_us)
{
    p->anchored = true;
    p->waited_last = false;
    p->due_us = eof_us + p->block_us;
    p->lag_us = 0;
    return 0;
}

uint32_t hub_pace_write(hub_pace_t *p, int64_t start_us, int64_t done_us, int64_t eof_us)
{
    /* bus 0's end of block while the task sat in its write: the write waited for it (or met it by chance) */
    const bool eof_in = eof_us > 0 && eof_us > start_us && eof_us <= done_us;
    if (!p->anchored) {
        if (eof_in) {
            return anchor(p, eof_us);
        }
        p->lag_us = 0;
        return 0;
    }
    const bool due = eof_us <= p->due_us + (int64_t)(p->block_us / 2u);
    const bool long_wait = done_us - start_us >= (int64_t)(p->block_us / 4u);
    if (eof_in && (due || long_wait || p->waited_last)) {
        return anchor(p, eof_us);
    }
    p->waited_last = eof_in;
    const int64_t lag = done_us - p->due_us;
    p->due_us += p->block_us;
    p->lag_us = lag <= 0 ? 0u : lag >= (int64_t)HUB_PACE_LAG_MAX_US ? HUB_PACE_LAG_MAX_US : (uint32_t)lag;
    return p->lag_us;
}

uint32_t hub_pace_lag_bytes(uint32_t lag_us, uint32_t rate_hz, uint32_t frame_bytes)
{
    /* 32-bit (the P4 has no 64-bit divide: libgcc from flash): lag_us <= HUB_PACE_LAG_MAX_US, rate_hz a multiple of
     * 100 up to 192 kHz, so the product stays below 2^31 */
    if (lag_us > HUB_PACE_LAG_MAX_US) {
        lag_us = HUB_PACE_LAG_MAX_US;
    }
    return lag_us * (rate_hz / 100u) / 10000u * frame_bytes;
}
