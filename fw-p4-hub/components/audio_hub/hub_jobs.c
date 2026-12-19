/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_jobs - per-job timers inside the audio task's block (see hub_jobs.h). Pure C: the caller reads the timer.
 */
#include "hub_jobs.h"

#include <string.h>

static const char *const s_names[HUB_JOB_COUNT] = {
    [HUB_JOB_IN_DECIDE] = "in_decide",   [HUB_JOB_IN_READ] = "in_read",       [HUB_JOB_IN_TRIM] = "in_trim",
    [HUB_JOB_IN_FIX] = "in_fix",         [HUB_JOB_IN_FB] = "in_fb",           [HUB_JOB_ROUTER] = "router",
    [HUB_JOB_NARROW] = "narrow",         [HUB_JOB_RAW16] = "raw16",           [HUB_JOB_TAP_RAW] = "tap_raw",
    [HUB_JOB_PRES_TAKE] = "pres_take",   [HUB_JOB_TDM] = "tdm",
    [HUB_JOB_PACK_FEED] = "pack_feed",   [HUB_JOB_TAP_FEED] = "tap_feed",     [HUB_JOB_TAP_LOCAL] = "tap_local",
    [HUB_JOB_PACK_STREAM] = "pack_stream", [HUB_JOB_TAP_STREAM] = "tap_stream", [HUB_JOB_TAP_LSTREAM] = "tap_lstream",
    [HUB_JOB_PACK_WIDE] = "pack_wide",   [HUB_JOB_TAP_WIDE] = "tap_wide",     [HUB_JOB_DELAY] = "delay",
    [HUB_JOB_WATCHDOG] = "watchdog",     [HUB_JOB_I2S_WRITE] = "i2s_write",   [HUB_JOB_IN_LEVEL] = "in_level",
    [HUB_JOB_AFTER] = "after",           [HUB_JOB_SELF] = "self",
};

const char *hub_job_name(hub_job_t job)
{
    return (unsigned)job < HUB_JOB_COUNT && s_names[job] ? s_names[job] : "?";
}

unsigned hub_jobs_bucket(uint32_t us)
{
    unsigned b = 0;
    uint32_t edge = 100;
    while (b < HUB_JOBS_BUCKETS - 1 && us >= edge) {
        b++;
        edge <<= 1;
    }
    return b;
}

uint32_t hub_jobs_bucket_edge_us(unsigned bucket)
{
    return bucket >= HUB_JOBS_BUCKETS - 1 ? UINT32_MAX : 100u << bucket;
}

uint32_t hub_jobs_proc_us(const uint32_t job_us[HUB_JOB_COUNT])
{
    uint32_t sum = 0;
    for (int k = 0; k < HUB_JOB_COUNT; k++) {
        if (k != HUB_JOB_I2S_WRITE) {
            sum += job_us[k];
        }
    }
    return sum;
}

static void stat_add(hub_job_stat_t *s, uint32_t us)
{
    if (us > s->max_us) {
        s->max_us = us;
    }
    s->sum_us += us;
    s->n++;
    if (us > 1000) {
        s->over1++;
        if (us > 2000) {
            s->over2++;
            if (us > 4000) {
                s->over4++;
            }
        }
    }
    uint16_t *h = &s->hist[hub_jobs_bucket(us)];
    if (*h != UINT16_MAX) {
        (*h)++;
    }
}

static void window_open(hub_jobs_t *j, int64_t now, uint32_t seq)
{
    memset(&j->win, 0, sizeof j->win);
    j->win.seq = seq;
    j->win_start_us = now;
}

void hub_jobs_init(hub_jobs_t *j)
{
    memset(j, 0, sizeof *j);
}

void hub_jobs_block_begin(hub_jobs_t *j, int64_t t0)
{
    if (j->win.seq == 0) {
        window_open(j, t0, 1);
    }
    memset(j->cur, 0, sizeof j->cur);
    j->t_block0 = t0;
    j->t_last = t0;
    j->reads_block = 0;
    j->in_block = true;
}

bool hub_jobs_block_end(hub_jobs_t *j, int64_t now, bool *new_slowest, hub_jobs_window_t *closed)
{
    *new_slowest = false;
    if (!j->in_block) {
        return false;
    }
    j->in_block = false;
    hub_jobs_window_t *w = &j->win;
    for (int k = 0; k < HUB_JOB_COUNT; k++) {
        if (k != HUB_JOB_SELF) { /* self runs are added by the caller, after this */
            stat_add(&w->job[k], j->cur[k]);
        }
    }
    const uint32_t proc = hub_jobs_proc_us(j->cur);
    if (w->blocks == 0 || proc > w->slow_us) {
        w->slow_us = proc;
        w->slow_at_ms = (uint32_t)(j->t_block0 / 1000);
        w->slow_index = w->blocks;
        memcpy(w->slow_job_us, j->cur, sizeof w->slow_job_us);
        *new_slowest = true;
    }
    w->blocks++;
    w->reads += j->reads_block;
    if (now - j->win_start_us < HUB_JOBS_WINDOW_US) {
        return false;
    }
    w->span_us = (uint32_t)(now - j->win_start_us);
    *closed = *w;
    window_open(j, now, w->seq + 1);
    return true;
}

void hub_jobs_add(hub_jobs_t *j, hub_job_t job, uint32_t us)
{
    if ((unsigned)job < HUB_JOB_COUNT) {
        stat_add(&j->win.job[job], us);
    }
}

uint32_t hub_jobs_p99_us(const hub_job_stat_t *s)
{
    if (s->n == 0) {
        return 0;
    }
    const uint32_t need = s->n / 100; /* runs allowed above the bound */
    uint32_t above = 0;
    for (int b = HUB_JOBS_BUCKETS - 1; b >= 0; b--) {
        above += s->hist[b];
        if (above > need) {
            return b == HUB_JOBS_BUCKETS - 1 ? s->max_us : hub_jobs_bucket_edge_us((unsigned)b);
        }
    }
    return s->max_us; /* a saturated histogram: the slowest run is all we can say */
}
