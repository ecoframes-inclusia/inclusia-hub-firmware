/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_jobs - per-job timers inside the audio task's 5 ms block (bench only, 2026-10-12, Kconfig
 * AUDIO_HUB_JOB_TIMERS; pure C, host-tested in test/test_hub_jobs.c; docs/runbooks/p4-audio-jobs.md).
 *
 * our step benchmarks of 2026-10-10/11 on image A (main 257f0f49, 16-channel card, 4 sounding channels) still
 * logged 0-15 "audio block took" lines per step, blocks of 4.6-6.9 ms whose "input" part was 3.3-4.0 ms and whose
 * "router" part 1.5-3.4 ms. The stall watchdog (hub_stall.h) splits a block into four parts only. This module
 * splits it into every job the task runs, one mark after each: the input's decision, its ring read, the
 * catch-up trim, the fades, the feedback; the router and the wide path's 32->16 copies; each kind of tap
 * callback and the packing before it; the delay line; the watchdog's own bookkeeping; the I2S writes; the
 * bookkeeping after them; and the timers' own accounting. A mark attributes the time since the last mark to
 * a job; a job marked twice in a block (the local taps, the delay line) accumulates.
 *
 * Over each 10 s window it keeps, per job: the slowest run, the sum (for the average), the runs over 1, 2 and
 * 4 ms, and a coarse log2 histogram (100 us .. 12.8 ms) from which hub_jobs_p99_us() reads an upper bound of
 * the 99th percentile; and the window's slowest block (by its processing time: every job but the I2S writes,
 * which wait for the DMA) with its per-job times and its number in the window, so the caller can say what
 * else ran on the core around it. The cost of the measurement is the timer reads of the marks (counted:
 * reads) plus the accounting at the block's end, which the caller times into HUB_JOB_SELF (hub_jobs_add()).
 * Nothing here blocks or allocates: a few static kilobytes, written by the audio task only.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_JOBS_WINDOW_US 10000000 /* one report every 10 s */
#define HUB_JOBS_BUCKETS   9        /* <100, <200, <400, <800, <1600, <3200, <6400, <12800 us, more */

/* The jobs of one block, in the order the audio task runs them. */
typedef enum {
    HUB_JOB_IN_DECIDE = 0, /* hub_input_block(): the FIFO level (usb_audio_available) and the step's decision */
    HUB_JOB_IN_READ,       /* in_read(): usb_audio_read / usb_audio_read_s32, the ring copy into the block */
    HUB_JOB_IN_TRIM,       /* the catch-up trim: its extra read and the splice */
    HUB_JOB_IN_FIX,        /* hub_input_take_pos, the fades, the silence memset */
    HUB_JOB_IN_FB,         /* the feedback controller and usb_audio_set_feedback_hz; an input event's post */
    HUB_JOB_ROUTER,        /* router_process_feeds(): meters, checks, mixes, crossfades */
    HUB_JOB_NARROW,        /* wide path: the 32 -> 16 bit copies of the buses and phone feeds */
    HUB_JOB_RAW16,         /* wide path: the raw taps' 16-bit copy of the input (taps-cost 2026-10-26) */
    HUB_JOB_TAP_RAW,       /* the raw taps' callbacks */
    HUB_JOB_PRES_TAKE,     /* presentation_take(): a new plan for the delay line */
    HUB_JOB_PACK_FEED,     /* hub_feed_pack_outputs(): the 4-channel block */
    HUB_JOB_TAP_FEED,      /* the broadcast-feed taps' callbacks */
    HUB_JOB_TAP_LOCAL,     /* the local taps' callbacks (monitor out), undelayed or from the delay line */
    HUB_JOB_PACK_STREAM,   /* hub_feed_pack_streams(): the 8-channel stream block */
    HUB_JOB_TAP_STREAM,    /* the stream taps' callbacks (net_mcast's 8-wide tap) */
    HUB_JOB_TAP_LSTREAM,   /* the local stream taps' callbacks */
    HUB_JOB_PACK_WIDE,     /* hub_feed_pack_wide_*(): the 16-channel wide stream block */
    HUB_JOB_TAP_WIDE,      /* the wide stream taps' callbacks (net_mcast's 16-wide tap) */
    HUB_JOB_DELAY,         /* the delay line: write, the two reads, unpack and narrow (T on) */
    HUB_JOB_TDM,           /* s31tdm: tdm_prepare(), the 24-bit words, the fold and the level window */
    HUB_JOB_WATCHDOG,      /* stall_block(): hub_stall's records, the slow-block event, the stats publish */
    HUB_JOB_I2S_WRITE,     /* both buses' i2s_channel_write(): the wait for the DMA included */
    HUB_JOB_IN_LEVEL,      /* after the writes: the FIFO level for the stats (usb_audio's ring fill on the 16-ch card) */
    HUB_JOB_AFTER,         /* after the writes and the level: the rate window, the stats, the task watchdog */
    HUB_JOB_SELF,          /* these timers' own accounting at the block's end (hub_jobs_add()) */
    HUB_JOB_COUNT
} hub_job_t;

/* One job over a window. */
typedef struct {
    uint32_t max_us;
    uint32_t sum_us;
    uint32_t n;
    uint32_t over1;  /* runs over 1 ms */
    uint32_t over2;  /* ... over 2 ms */
    uint32_t over4;  /* ... over 4 ms */
    uint16_t hist[HUB_JOBS_BUCKETS];
} hub_job_stat_t;

/* A closed window. */
typedef struct {
    uint32_t seq;                      /* window number since init, 1.. */
    uint32_t blocks;
    uint32_t span_us;                  /* from its first block's start to its close */
    uint32_t reads;                    /* timer reads by the marks (the caller adds its own) */
    hub_job_stat_t job[HUB_JOB_COUNT];
    /* the slowest block of the window, by its processing time (every job but HUB_JOB_I2S_WRITE) */
    uint32_t slow_us;
    uint32_t slow_at_ms;               /* its start, timer ms */
    uint32_t slow_index;               /* its number in the window, 0 = the first block */
    uint32_t slow_job_us[HUB_JOB_COUNT];
} hub_jobs_window_t;

typedef struct {
    hub_jobs_window_t win;             /* the window being filled */
    uint32_t cur[HUB_JOB_COUNT];       /* the block being timed */
    int64_t t_block0;
    int64_t t_last;                    /* the last mark */
    int64_t win_start_us;
    uint32_t reads_block;
    bool in_block;
} hub_jobs_t;

void hub_jobs_init(hub_jobs_t *j);

/** The block starts at t0 (the first call opens the first window there). */
void hub_jobs_block_begin(hub_jobs_t *j, int64_t t0);

/** The job ran from the last mark (or the block's start) to now. */
static inline void hub_jobs_mark(hub_jobs_t *j, hub_job_t job, int64_t now)
{
    j->cur[job] += (uint32_t)(now - j->t_last);
    j->t_last = now;
    j->reads_block++;
}

/** The block ends at now: its jobs go into the window. *new_slowest: it is the window's slowest block so far
 *  (the caller may note what else it saw during it). Returns true when the window closed into *closed (10 s
 *  from its start; the next window opens at now). */
bool hub_jobs_block_end(hub_jobs_t *j, int64_t now, bool *new_slowest, hub_jobs_window_t *closed);

/** A run of a job measured by the caller (HUB_JOB_SELF: the accounting of hub_jobs_block_end() itself). It
 *  goes into the current window's statistics only, not into the slowest block's parts. */
void hub_jobs_add(hub_jobs_t *j, hub_job_t job, uint32_t us);

/** An upper bound of the 99th percentile from the histogram: the upper edge (us) of the bucket where the top
 *  1 % of the runs begins (the slowest run itself for the top bucket); 0 without runs. Under 100 runs the
 *  bound is that of the slowest run's bucket. */
uint32_t hub_jobs_p99_us(const hub_job_stat_t *s);

/** The histogram bucket of a run. */
unsigned hub_jobs_bucket(uint32_t us);

/** The bucket's upper edge in us (UINT32_MAX for the top one). */
uint32_t hub_jobs_bucket_edge_us(unsigned bucket);

/** The job's short name ("in_read"). */
const char *hub_job_name(hub_job_t job);

/** The processing time of a block's parts: every job but HUB_JOB_I2S_WRITE. */
uint32_t hub_jobs_proc_us(const uint32_t job_us[HUB_JOB_COUNT]);

#ifdef __cplusplus
}
#endif
