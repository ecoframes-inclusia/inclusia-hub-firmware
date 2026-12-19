/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_cost - the audio task's per-job cost by the cycle counter (see hub_cost.h). Pure C: the caller reads the counter.
 */
#include "hub_cost.h"

#include <string.h>

void hub_cost_init(hub_cost_t *c)
{
    memset(c, 0, sizeof *c);
}

hub_cost_group_t hub_cost_group_of(hub_job_t job)
{
    switch (job) {
    case HUB_JOB_TAP_RAW:
    case HUB_JOB_PRES_TAKE:
    case HUB_JOB_PACK_FEED:
    case HUB_JOB_TAP_FEED:
    case HUB_JOB_TAP_LOCAL:
    case HUB_JOB_PACK_STREAM:
    case HUB_JOB_TAP_STREAM:
    case HUB_JOB_TAP_LSTREAM:
    case HUB_JOB_PACK_WIDE:
    case HUB_JOB_TAP_WIDE:
        return HUB_COST_TAPS;
    case HUB_JOB_DELAY:
    case HUB_JOB_TDM:
        return HUB_COST_DELAY;
    case HUB_JOB_I2S_WRITE:
        return HUB_COST_GROUPS;
    default:
        return HUB_COST_BLOCK;
    }
}

static void stat_add(hub_cost_stat_t *s, uint32_t cycles)
{
    s->sum += cycles;
    s->n++;
    if (cycles > s->max) {
        s->max = cycles;
    }
}

bool hub_cost_end(hub_cost_t *c, hub_cost_window_t *closed)
{
    uint32_t grp[HUB_COST_GROUPS] = {0};
    bool ran[HUB_COST_GROUPS] = {false};
    for (int j = 0; j < HUB_JOB_COUNT; j++) {
        const uint32_t v = c->cur[j];
        c->cur[j] = 0;
        if (v == 0) {
            continue;
        }
        stat_add(&c->win.job[j], v);
        const hub_cost_group_t g = hub_cost_group_of((hub_job_t)j);
        if (g == HUB_COST_GROUPS) {
            continue;
        }
        if (g != HUB_COST_BLOCK) {
            grp[g] += v;
            ran[g] = true;
        }
        grp[HUB_COST_BLOCK] += v;
        ran[HUB_COST_BLOCK] = true;
    }
    for (int g = 0; g < HUB_COST_GROUPS; g++) {
        if (ran[g]) {
            stat_add(&c->win.group[g], grp[g]);
        }
    }
    if (++c->win.blocks < HUB_COST_WINDOW_BLOCKS) {
        return false;
    }
    const uint32_t seq = c->win.seq + 1;
    c->win.seq = seq;
    if (closed != NULL) {
        *closed = c->win;
    }
    memset(&c->win, 0, sizeof c->win);
    c->win.seq = seq;
    return true;
}

uint32_t hub_cost_us(uint64_t cycles, uint32_t cpu_mhz)
{
    return cpu_mhz ? (uint32_t)(cycles / cpu_mhz) : 0;
}

uint32_t hub_cost_avg_us(const hub_cost_stat_t *s, uint32_t cpu_mhz)
{
    return s->n ? hub_cost_us(s->sum / s->n, cpu_mhz) : 0;
}
