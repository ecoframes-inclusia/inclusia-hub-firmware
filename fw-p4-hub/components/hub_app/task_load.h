/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Task load: which FreeRTOS task used how much of a core between two samples (pure logic, host-tested;
 * hub_app_taskload.c takes the samples with uxTaskGetSystemState and prints the lines). Bench only
 * (CONFIG_HUB_TASK_LOAD).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TASK_LOAD_NAME_LEN 16   /* configMAX_TASK_NAME_LEN, with the terminator */
#define TASK_LOAD_ANY_CORE (-1) /* a task that is not pinned */

/** One task at one instant. id is FreeRTOS's xTaskNumber (unique while the task lives). */
typedef struct {
    uint32_t id;
    int core;     /* 0, 1 or TASK_LOAD_ANY_CORE */
    uint64_t run; /* total run-time counter (microseconds with the esp_timer clock) */
    char name[TASK_LOAD_NAME_LEN];
} task_load_sample_t;

/** One row of a core's line: the task's share of the interval in tenths of a percent. */
typedef struct {
    char name[TASK_LOAD_NAME_LEN];
    uint32_t permille;
} task_load_entry_t;

/** True for the per-core idle tasks ("IDLE0", "IDLE1"). */
int task_load_is_idle(const char *name);

/**
 * The share of `core` that each task pinned to it used between `prev` and `cur`, over `wall` counter
 * ticks (the interval, which is also one core's time). Writes at most max_out rows into out, busiest
 * first (ties: the earlier in `cur`), idle tasks left out; their share goes to *idle_permille (may be
 * NULL). A task not in prev counts from zero (it is younger than the interval); a task gone from cur
 * is ignored; a counter that went backwards counts as 0. wall == 0 gives no rows and idle 0.
 * Returns the number of rows.
 */
size_t task_load_rank(const task_load_sample_t *prev, size_t n_prev, const task_load_sample_t *cur,
                      size_t n_cur, uint64_t wall, int core, task_load_entry_t *out, size_t max_out,
                      uint32_t *idle_permille);

#ifdef __cplusplus
}
#endif
