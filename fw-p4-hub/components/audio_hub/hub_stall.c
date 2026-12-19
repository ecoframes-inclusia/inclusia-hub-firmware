/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_stall - the audio task's stall watchdog (hub_stall.h).
 */
#include "hub_stall.h"

#include <string.h>

void hub_stall_init(hub_stall_t *s)
{
    memset(s, 0, sizeof *s);
}

static uint32_t dma_clamp(uint32_t dma_blocks)
{
    if (dma_blocks < HUB_STALL_DMA_BLOCKS_MIN) {
        return HUB_STALL_DMA_BLOCKS_MIN;
    }
    return dma_blocks > HUB_STALL_DMA_BLOCKS_MAX ? HUB_STALL_DMA_BLOCKS_MAX : dma_blocks;
}

uint32_t hub_stall_cushion_us(uint32_t dma_blocks, uint32_t block_us)
{
    return (dma_clamp(dma_blocks) - 1u) * block_us;
}

uint16_t hub_stall_rt_blocks(uint32_t dma_blocks)
{
    return (uint16_t)(HUB_STALL_RT_BLOCKS - (dma_clamp(dma_blocks) - HUB_STALL_DMA_BLOCKS_DEFAULT));
}

void hub_stall_set_dma_blocks(hub_stall_t *s, uint32_t dma_blocks, uint32_t block_us)
{
    s->late_us = hub_stall_cushion_us(dma_blocks, block_us);
    s->rt_blocks = hub_stall_rt_blocks(dma_blocks);
}

hub_stall_cause_t hub_stall_cause(const hub_stall_parts_t *p)
{
    const uint32_t trim = p->trim_us < p->in_us ? p->trim_us : p->in_us;
    const uint32_t read = p->in_us - trim;
    hub_stall_cause_t c = HUB_STALL_INPUT;
    uint32_t best = read;
    if (trim > best) {
        c = HUB_STALL_TRIM;
        best = trim;
    }
    if (p->route_us > best) {
        c = HUB_STALL_ROUTER;
        best = p->route_us;
    }
    if (p->taps_us > best) {
        c = HUB_STALL_TAPS;
        best = p->taps_us;
    }
    if (p->delay_us > best) {
        c = HUB_STALL_DELAY;
        best = p->delay_us;
    }
    return best == 0 ? HUB_STALL_NONE : c;
}

static void record(hub_stall_rec_t *r, int64_t t0_us, uint32_t block_us, const hub_stall_parts_t *p)
{
    r->block_us = block_us;
    r->in_us = p->in_us;
    r->trim_us = p->trim_us;
    r->route_us = p->route_us;
    r->taps_us = p->taps_us;
    r->delay_us = p->delay_us;
    r->tap_max_us = p->tap_max_us;
    r->cause = (uint8_t)hub_stall_cause(p);
    r->tap = p->tap_kind;
    r->at_ms = (uint32_t)(t0_us / 1000);
}

/* Close the second that started at sec_start_us, now_us being past it. */
static void close_second(hub_stall_t *s, int64_t now_us)
{
    const int64_t span = now_us - s->sec_start_us;
    const uint64_t blocks = ((uint64_t)s->sec_blocks * HUB_STALL_SECOND_US + (uint64_t)span / 2) / (uint64_t)span;
    s->blocks_per_s = (uint16_t)(blocks > UINT16_MAX ? UINT16_MAX : blocks);
    const uint64_t pct = (s->sec_busy_us * 100u + (uint64_t)span / 2) / (uint64_t)span;
    s->load_pct = (uint8_t)(pct > 255u ? 255u : pct);
    s->behind = s->blocks_per_s < (s->rt_blocks ? s->rt_blocks : HUB_STALL_RT_BLOCKS);
    if (s->behind) {
        s->behind_s++;
    }
    if (s->lean) {
        s->lean_s++;
    }
    const bool calm = !s->behind && s->load_pct <= HUB_STALL_LEAN_OFF_PCT;
    s->calm_s = calm ? s->calm_s + 1u : 0u;
    if (!s->lean && (s->behind || s->load_pct >= HUB_STALL_LEAN_ON_PCT)) {
        s->lean = true;
        s->lean_changed = true;
    } else if (s->lean && s->calm_s >= HUB_STALL_LEAN_OFF_S) {
        s->lean = false;
        s->lean_changed = true;
    }
    s->sec_start_us = now_us;
    s->sec_blocks = 0;
    s->sec_busy_us = 0;
}

bool hub_stall_block(hub_stall_t *s, int64_t t0_us, const hub_stall_parts_t *p)
{
    const uint32_t block_us = p->in_us + p->route_us + p->taps_us + p->delay_us;
    s->lean_changed = false;
    if (!s->started) {
        s->started = true;
        s->sec_start_us = t0_us;
        s->win_start_us = t0_us;
    }
    if (t0_us - s->sec_start_us >= HUB_STALL_SECOND_US) {
        close_second(s, t0_us);
    }
    if (t0_us - s->win_start_us >= HUB_STALL_WINDOW_US) {
        s->recent = s->win;
        memset(&s->win, 0, sizeof s->win);
        s->win_start_us = t0_us;
    }
    s->sec_blocks++;
    s->sec_busy_us += block_us;
    if (block_us > HUB_STALL_SLOW_US) {
        s->slow++;
    }
    if (block_us > (s->late_us ? s->late_us : HUB_STALL_LATE_US)) {
        s->late++;
    }
    if (block_us > s->win.block_us) {
        record(&s->win, t0_us, block_us, p);
    }
    if (block_us > s->max.block_us) {
        record(&s->max, t0_us, block_us, p);
        return true;
    }
    return false;
}

void hub_stall_held(hub_stall_t *s, int64_t t0_us, uint32_t held_us)
{
    if (held_us > s->held_max_us) {
        s->held_max_us = held_us;
        s->held_at_ms = (uint32_t)(t0_us / 1000);
    }
}
