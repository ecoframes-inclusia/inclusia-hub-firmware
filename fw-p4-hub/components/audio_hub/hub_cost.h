/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_cost - what each job of the audio task's block costs, by the CPU's cycle counter (taps-cost, 2026-10-26, Kconfig
 * AUDIO_HUB_TAP_COST; pure C, host-tested in test/test_hub_cost.c; docs/runbooks/p4-audio-jobs.md "Cost line").
 *
 * bench-7d (2026-10-26, s31tdm + the encoder card, T 500): the slow-block lines' "taps" part was 1.7-2.5 ms of a 5 ms
 * block, but that figure is the watchdog's taps part plus its delay-line part, and the job timers (hub_jobs.h) were
 * not in the image: they read esp_timer at every mark and hook core 0's tick, too heavy to leave on. This module
 * takes the same marks (audio_hub.c JT()) with the cycle counter instead: one CSR read and an add a mark, about
 * 25 a block, and a fold of the block's jobs at its end. Every HUB_COST_WINDOW_BLOCKS blocks (10 s) it closes a
 * window with each job's sum and slowest run, and the same for three groups of jobs per block (the sum of a group's
 * jobs in one block, so its max is a real block's, not the sum of the jobs' maxima). The caller turns cycles into
 * microseconds with the CPU clock. Cycles count whatever runs on the core between two marks (an interrupt, a task
 * of higher priority), as the timers did.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hub_jobs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_COST_WINDOW_BLOCKS 2000 /* 10 s of 5 ms blocks */

typedef enum {
    HUB_COST_TAPS = 0, /* the watchdog's taps part: the raw taps' callbacks, pres_take, packing and the stream taps */
    HUB_COST_DELAY,    /* its delay-line part: the delay line and the TDM words (the slow-block line's "delay line") */
    HUB_COST_BLOCK,    /* the block's processing: every job but the I2S writes */
    HUB_COST_GROUPS
} hub_cost_group_t;

typedef struct {
    uint64_t sum;      /* cycles */
    uint32_t max;      /* cycles, the slowest run (block, for a group) */
    uint32_t n;        /* blocks it ran in */
} hub_cost_stat_t;

/* A closed window. */
typedef struct {
    uint32_t seq;      /* window number since init, 1.. */
    uint32_t blocks;
    hub_cost_stat_t job[HUB_JOB_COUNT];
    hub_cost_stat_t group[HUB_COST_GROUPS];
} hub_cost_window_t;

typedef struct {
    hub_cost_window_t win;
    uint32_t cur[HUB_JOB_COUNT]; /* the block being counted */
    uint32_t last;               /* the cycle count at the last mark */
} hub_cost_t;

void hub_cost_init(hub_cost_t *c);

/** The group a job counts in (HUB_COST_BLOCK only: in no smaller group; HUB_COST_GROUPS: in none, the I2S writes). */
hub_cost_group_t hub_cost_group_of(hub_job_t job);

/** The block starts at cycle count now. */
static inline void hub_cost_begin(hub_cost_t *c, uint32_t now)
{
    c->last = now;
}

/** The job ran from the last mark (or the block's start) to now; a job marked twice in a block accumulates. The
 *  counter may wrap between two marks (unsigned difference). */
static inline void hub_cost_mark(hub_cost_t *c, hub_job_t job, uint32_t now)
{
    c->cur[job] += now - c->last;
    c->last = now;
}

/** The block ended at its last mark: fold it into the window. Returns true when the window closed into *closed
 *  (every HUB_COST_WINDOW_BLOCKS blocks); the next one opens empty. */
bool hub_cost_end(hub_cost_t *c, hub_cost_window_t *closed);

/** True when the next hub_cost_end() closes the window (the caller prepares *closed only then). */
static inline bool hub_cost_closes(const hub_cost_t *c)
{
    return c->win.blocks + 1 >= HUB_COST_WINDOW_BLOCKS;
}

/** cycles -> us at cpu_mhz (rounded down; 0 for cpu_mhz 0). */
uint32_t hub_cost_us(uint64_t cycles, uint32_t cpu_mhz);

/** A stat's average per block it ran in, in us (0 without runs). */
uint32_t hub_cost_avg_us(const hub_cost_stat_t *s, uint32_t cpu_mhz);

#ifdef __cplusplus
}
#endif
