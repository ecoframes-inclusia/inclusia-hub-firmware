/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "task_load.h"

#include <string.h>

int task_load_is_idle(const char *name)
{
    return strncmp(name, "IDLE", 4) == 0;
}

static uint32_t share_permille(uint64_t used, uint64_t wall)
{
    return (uint32_t)((used * 1000u + wall / 2) / wall); /* rounded; used is far below 2^54 */
}

size_t task_load_rank(const task_load_sample_t *prev, size_t n_prev, const task_load_sample_t *cur,
                      size_t n_cur, uint64_t wall, int core, task_load_entry_t *out, size_t max_out,
                      uint32_t *idle_permille)
{
    size_t n = 0;
    uint32_t idle = 0;
    if (idle_permille) {
        *idle_permille = 0;
    }
    if (wall == 0 || max_out == 0) {
        return 0;
    }
    for (size_t i = 0; i < n_cur; i++) {
        if (cur[i].core != core) {
            continue;
        }
        uint64_t base = 0;
        for (size_t j = 0; j < n_prev; j++) {
            if (prev[j].id == cur[i].id) {
                base = prev[j].run;
                break;
            }
        }
        uint32_t p = share_permille(cur[i].run > base ? cur[i].run - base : 0, wall);
        if (task_load_is_idle(cur[i].name)) {
            idle += p;
            continue;
        }
        /* insert into the sorted rows (after equal ones); what falls off the end is dropped */
        size_t at = n;
        while (at > 0 && out[at - 1].permille < p) {
            at--;
        }
        if (at >= max_out) {
            continue;
        }
        size_t last = n < max_out ? n : max_out - 1;
        for (size_t k = last; k > at; k--) {
            out[k] = out[k - 1];
        }
        strncpy(out[at].name, cur[i].name, TASK_LOAD_NAME_LEN - 1);
        out[at].name[TASK_LOAD_NAME_LEN - 1] = '\0';
        out[at].permille = p;
        if (n < max_out) {
            n++;
        }
    }
    if (idle_permille) {
        *idle_permille = idle;
    }
    return n;
}
