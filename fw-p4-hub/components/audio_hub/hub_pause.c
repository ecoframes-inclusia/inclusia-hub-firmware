/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_pause: the S31 TDM buses' clock pause (tdm-pause 2026-10-27). hub_pause.h has the rules.
 */
#include "hub_pause.h"

#include <string.h>

void hub_pause_init(hub_pause_t *p)
{
    memset(p, 0, sizeof *p);
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        atomic_init(&p->bus[b].req, 0u);
    }
}

uint32_t hub_pause_blocks(uint32_t ms, uint32_t block_us)
{
    if (block_us == 0) {
        return 1;
    }
    const uint64_t n = ((uint64_t)ms * 1000u + block_us - 1u) / block_us;
    return n == 0 ? 1u : (uint32_t)n;
}

void hub_pause_link(hub_pause_t *p, bool linked)
{
    p->linked = linked;
}

void hub_pause_request(hub_pause_t *p, int bus, uint32_t blocks)
{
    if (bus < 0 || bus >= HUB_PAUSE_BUSES || blocks == 0) {
        return;
    }
    if (p->linked) {
        bus = 0; /* night-1101: the linked buses pause as one, by bus 0 */
    }
    atomic_uint *req = &p->bus[bus].req;
    unsigned cur = atomic_load_explicit(req, memory_order_relaxed);
    while (cur < blocks &&
           !atomic_compare_exchange_weak_explicit(req, &cur, blocks, memory_order_relaxed, memory_order_relaxed)) {
    }
}

hub_pause_act_t hub_pause_next(hub_pause_t *p, int bus)
{
    if (bus < 0 || bus >= HUB_PAUSE_BUSES) {
        return HUB_PAUSE_SEND;
    }
    hub_pause_bus_t *b = &p->bus[bus];
    /* the cheap test first: nothing asked and nothing running is the audio task's every block */
    const unsigned asked = atomic_load_explicit(&b->req, memory_order_relaxed) == 0
                               ? 0u
                               : atomic_exchange_explicit(&b->req, 0u, memory_order_relaxed);
    if (!b->held) {
        if (asked == 0) {
            return HUB_PAUSE_SEND;
        }
        b->held = true;
        b->gap_blocks = asked;
        b->elapsed = 0;
        return HUB_PAUSE_STOP;
    }
    b->elapsed++;
    if (asked != 0) {
        /* a second ask while stopped (the S31 restarted again): the gap lasts at least that long from now */
        b->extended++;
        if (b->elapsed + asked > b->gap_blocks) {
            b->gap_blocks = b->elapsed + asked;
        }
    }
    if (b->elapsed < b->gap_blocks) {
        return HUB_PAUSE_HOLD;
    }
    b->held = false;
    b->pauses++;
    return HUB_PAUSE_RESTART;
}

int hub_pause_write_block(hub_pause_t *p, int n, const hub_pause_ops_t *ops, void *ctx)
{
    unsigned restart = 0;
    int written = 0;
    hub_pause_act_t first = HUB_PAUSE_SEND;
    for (int b = 0; b < n && b < HUB_PAUSE_BUSES; b++) {
        /* night-1101: linked buses take bus 0's answer of this block */
        const hub_pause_act_t act = p->linked && b > 0 ? first : hub_pause_next(p, b);
        if (b == 0) {
            first = act;
        }
        switch (act) {
        case HUB_PAUSE_SEND:
            ops->write(ctx, b);
            written++;
            break;
        case HUB_PAUSE_STOP:
            ops->stop(ctx, b);
            break;
        case HUB_PAUSE_HOLD:
            break;
        case HUB_PAUSE_RESTART:
            restart |= 1u << b;
            break;
        }
    }
    if (written == 0) {
        ops->wait(ctx);
    }
    for (int b = 0; b < n && b < HUB_PAUSE_BUSES; b++) {
        if (restart & (1u << b)) {
            ops->restart(ctx, b);
        }
    }
    return written;
}
