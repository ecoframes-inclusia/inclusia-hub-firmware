/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_jobs: the audio task's per-job timers (bench only, 2026-10-12).
 */
#include "hub_jobs.h"
#include "unity.h"

#include <string.h>

/* One block at t0 whose jobs take the given us each (0 = not marked), in the enum's order, with the I2S writes
 * last; returns the time after it. */
static int64_t block(hub_jobs_t *j, int64_t t0, const uint32_t us[HUB_JOB_COUNT], bool *slowest,
                     hub_jobs_window_t *closed, bool *did_close)
{
    hub_jobs_block_begin(j, t0);
    int64_t t = t0;
    for (int k = 0; k < HUB_JOB_COUNT; k++) {
        if (k == HUB_JOB_SELF || us[k] == 0) {
            continue;
        }
        t += us[k];
        hub_jobs_mark(j, (hub_job_t)k, t);
    }
    *did_close = hub_jobs_block_end(j, t, slowest, closed);
    return t;
}

static void test_marks_attribute_the_time_since_the_last_mark(void)
{
    hub_jobs_t j;
    hub_jobs_init(&j);
    hub_jobs_block_begin(&j, 1000);
    hub_jobs_mark(&j, HUB_JOB_IN_DECIDE, 1012);
    hub_jobs_mark(&j, HUB_JOB_IN_READ, 1012 + 3700);
    hub_jobs_mark(&j, HUB_JOB_TAP_LOCAL, 1012 + 3700 + 50);
    hub_jobs_mark(&j, HUB_JOB_DELAY, 1012 + 3700 + 50 + 200);
    hub_jobs_mark(&j, HUB_JOB_TAP_LOCAL, 1012 + 3700 + 50 + 200 + 70); /* a second run accumulates */
    hub_jobs_mark(&j, HUB_JOB_I2S_WRITE, 1012 + 3700 + 50 + 200 + 70 + 4000);
    TEST_ASSERT_EQUAL_UINT32(12, j.cur[HUB_JOB_IN_DECIDE]);
    TEST_ASSERT_EQUAL_UINT32(3700, j.cur[HUB_JOB_IN_READ]);
    TEST_ASSERT_EQUAL_UINT32(120, j.cur[HUB_JOB_TAP_LOCAL]);
    TEST_ASSERT_EQUAL_UINT32(200, j.cur[HUB_JOB_DELAY]);
    TEST_ASSERT_EQUAL_UINT32(4000, j.cur[HUB_JOB_I2S_WRITE]);
    TEST_ASSERT_EQUAL_UINT32(6, j.reads_block);
    TEST_ASSERT_EQUAL_UINT32(4032, hub_jobs_proc_us(j.cur)); /* the I2S writes are not processing */
    bool slowest = false;
    hub_jobs_window_t closed;
    TEST_ASSERT_FALSE(hub_jobs_block_end(&j, 1012 + 3700 + 50 + 200 + 70 + 4000 + 10, &slowest, &closed));
    TEST_ASSERT_TRUE(slowest); /* the first block of a window is its slowest so far */
    TEST_ASSERT_EQUAL_UINT32(1, j.win.blocks);
    TEST_ASSERT_EQUAL_UINT32(6, j.win.reads);
    TEST_ASSERT_EQUAL_UINT32(4032, j.win.slow_us);
    TEST_ASSERT_EQUAL_UINT32(3700, j.win.slow_job_us[HUB_JOB_IN_READ]);
    TEST_ASSERT_EQUAL_UINT32(1, j.win.job[HUB_JOB_ROUTER].n); /* an unmarked job counts a 0 us run */
    TEST_ASSERT_EQUAL_UINT32(0, j.win.job[HUB_JOB_ROUTER].max_us);
    TEST_ASSERT_EQUAL_UINT32(0, j.win.job[HUB_JOB_SELF].n); /* self is the caller's (hub_jobs_add) */
    /* block_end without a block_begin is ignored */
    TEST_ASSERT_FALSE(hub_jobs_block_end(&j, 20000, &slowest, &closed));
    TEST_ASSERT_FALSE(slowest);
    TEST_ASSERT_EQUAL_UINT32(1, j.win.blocks);
}

static void test_buckets(void)
{
    TEST_ASSERT_EQUAL_UINT(0, hub_jobs_bucket(0));
    TEST_ASSERT_EQUAL_UINT(0, hub_jobs_bucket(99));
    TEST_ASSERT_EQUAL_UINT(1, hub_jobs_bucket(100));
    TEST_ASSERT_EQUAL_UINT(2, hub_jobs_bucket(399));
    TEST_ASSERT_EQUAL_UINT(3, hub_jobs_bucket(400));
    TEST_ASSERT_EQUAL_UINT(6, hub_jobs_bucket(3700));
    TEST_ASSERT_EQUAL_UINT(7, hub_jobs_bucket(6400));
    TEST_ASSERT_EQUAL_UINT(8, hub_jobs_bucket(12800));
    TEST_ASSERT_EQUAL_UINT(8, hub_jobs_bucket(1000000));
    TEST_ASSERT_EQUAL_UINT32(100, hub_jobs_bucket_edge_us(0));
    TEST_ASSERT_EQUAL_UINT32(12800, hub_jobs_bucket_edge_us(7));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, hub_jobs_bucket_edge_us(8));
    for (int k = 0; k < HUB_JOB_COUNT; k++) {
        TEST_ASSERT_NOT_NULL(hub_job_name((hub_job_t)k));
        TEST_ASSERT_NOT_EQUAL(0, strcmp("?", hub_job_name((hub_job_t)k)));
    }
    TEST_ASSERT_EQUAL_STRING("in_read", hub_job_name(HUB_JOB_IN_READ));
    TEST_ASSERT_EQUAL_STRING("?", hub_job_name(HUB_JOB_COUNT));
}

/* 10 s of 5 ms blocks: 1999 ordinary ones (read 1200 us, router 800 us, stream tap 150 us) and one slow block
 * at the 1500th (read 3800, router 2500): the window closes at 10 s with the counts, the slowest block and its
 * parts, and the next window starts clean. */
static void test_window(void)
{
    hub_jobs_t j;
    hub_jobs_init(&j);
    uint32_t norm[HUB_JOB_COUNT] = {0};
    norm[HUB_JOB_IN_DECIDE] = 10;
    norm[HUB_JOB_IN_READ] = 1200;
    norm[HUB_JOB_ROUTER] = 800;
    norm[HUB_JOB_PACK_STREAM] = 30;
    norm[HUB_JOB_TAP_STREAM] = 150;
    norm[HUB_JOB_WATCHDOG] = 5;
    norm[HUB_JOB_I2S_WRITE] = 2700;
    norm[HUB_JOB_AFTER] = 8;
    uint32_t slow[HUB_JOB_COUNT];
    memcpy(slow, norm, sizeof slow);
    slow[HUB_JOB_IN_READ] = 3800;
    slow[HUB_JOB_ROUTER] = 2500;
    slow[HUB_JOB_I2S_WRITE] = 100;
    int64_t t = 5000000; /* starts at +5 s */
    hub_jobs_window_t closed;
    memset(&closed, 0, sizeof closed);
    bool did_close = false, slowest = false;
    int closes = 0, slowest_count = 0;
    /* 2001 blocks: the 2000th ends 97 us short of 10 s, the 2001st closes the window */
    for (int i = 0; i < 2001; i++) {
        int64_t t0 = 5000000 + (int64_t)i * 5000;
        block(&j, t0, i == 1500 ? slow : norm, &slowest, &closed, &did_close);
        hub_jobs_add(&j, HUB_JOB_SELF, 3);
        if (slowest) {
            slowest_count++;
        }
        if (did_close) {
            closes++;
            TEST_ASSERT_EQUAL_INT(2000, i);
        }
        t = t0;
    }
    (void)t;
    TEST_ASSERT_EQUAL_INT(1, closes);
    TEST_ASSERT_EQUAL_INT(2, slowest_count); /* the first block, then the slow one */
    TEST_ASSERT_EQUAL_UINT32(1, closed.seq);
    TEST_ASSERT_EQUAL_UINT32(2001, closed.blocks);
    TEST_ASSERT_EQUAL_UINT32(2000 * 5000 + 4903, closed.span_us);
    TEST_ASSERT_EQUAL_UINT32(2001 * 8, closed.reads); /* 8 marks a block */
    const hub_job_stat_t *rd = &closed.job[HUB_JOB_IN_READ];
    TEST_ASSERT_EQUAL_UINT32(2001, rd->n);
    TEST_ASSERT_EQUAL_UINT32(3800, rd->max_us);
    TEST_ASSERT_EQUAL_UINT32(2000 * 1200 + 3800, rd->sum_us);
    TEST_ASSERT_EQUAL_UINT32(2001, rd->over1);
    TEST_ASSERT_EQUAL_UINT32(1, rd->over2);
    TEST_ASSERT_EQUAL_UINT32(0, rd->over4);
    TEST_ASSERT_EQUAL_UINT16(2000, rd->hist[hub_jobs_bucket(1200)]);
    TEST_ASSERT_EQUAL_UINT16(1, rd->hist[hub_jobs_bucket(3800)]);
    /* p99: 20 runs may lie above the bound; the one slow run does, so the bound is the ordinary bucket's edge */
    TEST_ASSERT_EQUAL_UINT32(1600, hub_jobs_p99_us(rd));
    const hub_job_stat_t *rt = &closed.job[HUB_JOB_ROUTER];
    TEST_ASSERT_EQUAL_UINT32(2500, rt->max_us);
    TEST_ASSERT_EQUAL_UINT32(1, rt->over1);
    TEST_ASSERT_EQUAL_UINT32(1, rt->over2);
    TEST_ASSERT_EQUAL_UINT32(1600, hub_jobs_p99_us(rt)); /* 800 us runs: bucket <1600 */
    const hub_job_stat_t *w = &closed.job[HUB_JOB_I2S_WRITE];
    TEST_ASSERT_EQUAL_UINT32(2700, w->max_us);
    TEST_ASSERT_EQUAL_UINT32(2000, w->over2);
    TEST_ASSERT_EQUAL_UINT32(2000, closed.job[HUB_JOB_SELF].n); /* the closing block's self run is the next window's */
    TEST_ASSERT_EQUAL_UINT32(3, closed.job[HUB_JOB_SELF].max_us);
    TEST_ASSERT_EQUAL_UINT32(0, closed.job[HUB_JOB_SELF].over1);
    TEST_ASSERT_EQUAL_UINT32(2001, closed.job[HUB_JOB_TAP_WIDE].n); /* never marked: 2001 runs of 0 us */
    TEST_ASSERT_EQUAL_UINT32(0, closed.job[HUB_JOB_TAP_WIDE].max_us);
    TEST_ASSERT_EQUAL_UINT32(100, hub_jobs_p99_us(&closed.job[HUB_JOB_TAP_WIDE]));
    /* the slowest block: by processing time, the I2S writes left out (the slow block's write was short) */
    TEST_ASSERT_EQUAL_UINT32(10 + 3800 + 2500 + 30 + 150 + 5 + 8, closed.slow_us);
    TEST_ASSERT_EQUAL_UINT32(1500, closed.slow_index);
    TEST_ASSERT_EQUAL_UINT32((5000000 + 1500 * 5000) / 1000, closed.slow_at_ms);
    TEST_ASSERT_EQUAL_UINT32(3800, closed.slow_job_us[HUB_JOB_IN_READ]);
    TEST_ASSERT_EQUAL_UINT32(2500, closed.slow_job_us[HUB_JOB_ROUTER]);
    TEST_ASSERT_EQUAL_UINT32(100, closed.slow_job_us[HUB_JOB_I2S_WRITE]);
    /* the next window: clean, numbered 2, started at the close */
    TEST_ASSERT_EQUAL_UINT32(2, j.win.seq);
    TEST_ASSERT_EQUAL_UINT32(0, j.win.blocks);
    TEST_ASSERT_EQUAL_UINT32(0, j.win.job[HUB_JOB_IN_READ].n);
    TEST_ASSERT_EQUAL_UINT32(1, j.win.job[HUB_JOB_SELF].n); /* the closing block's self run lands here */
    block(&j, 5000000 + 2001 * 5000, norm, &slowest, &closed, &did_close);
    TEST_ASSERT_TRUE(slowest);
    TEST_ASSERT_FALSE(did_close);
    TEST_ASSERT_EQUAL_UINT32(1, j.win.blocks);
    TEST_ASSERT_EQUAL_UINT32(0, j.win.slow_index);
}

/* p99 from the histogram: 2000 runs, 1 % of them (20) at 5 ms and one at 9 ms: the bound is the 6400 us edge
 * (the 9 ms run alone is within the allowed 20); with 21 runs at 9 ms the bound moves up to their bucket. */
static void test_p99(void)
{
    hub_job_stat_t s;
    memset(&s, 0, sizeof s);
    hub_jobs_t j;
    hub_jobs_init(&j);
    for (int i = 0; i < 1979; i++) {
        hub_jobs_add(&j, HUB_JOB_ROUTER, 700);
    }
    for (int i = 0; i < 20; i++) {
        hub_jobs_add(&j, HUB_JOB_ROUTER, 5000);
    }
    hub_jobs_add(&j, HUB_JOB_ROUTER, 9000);
    TEST_ASSERT_EQUAL_UINT32(2000, j.win.job[HUB_JOB_ROUTER].n);
    TEST_ASSERT_EQUAL_UINT32(6400, hub_jobs_p99_us(&j.win.job[HUB_JOB_ROUTER]));
    for (int i = 0; i < 20; i++) {
        hub_jobs_add(&j, HUB_JOB_ROUTER, 9000);
    }
    TEST_ASSERT_EQUAL_UINT32(2020, j.win.job[HUB_JOB_ROUTER].n);
    TEST_ASSERT_EQUAL_UINT32(12800, hub_jobs_p99_us(&j.win.job[HUB_JOB_ROUTER]));
    /* the top bucket: the slowest run itself, not infinity */
    hub_jobs_init(&j);
    for (int i = 0; i < 50; i++) {
        hub_jobs_add(&j, HUB_JOB_DELAY, 20000);
    }
    TEST_ASSERT_EQUAL_UINT32(20000, hub_jobs_p99_us(&j.win.job[HUB_JOB_DELAY]));
    /* under 100 runs: the slowest run's bucket */
    hub_jobs_init(&j);
    hub_jobs_add(&j, HUB_JOB_DELAY, 150);
    hub_jobs_add(&j, HUB_JOB_DELAY, 50);
    TEST_ASSERT_EQUAL_UINT32(200, hub_jobs_p99_us(&j.win.job[HUB_JOB_DELAY]));
    TEST_ASSERT_EQUAL_UINT32(0, hub_jobs_p99_us(&s));
}

void run_hub_jobs_tests(void);

void run_hub_jobs_tests(void)
{
    RUN_TEST(test_marks_attribute_the_time_since_the_last_mark);
    RUN_TEST(test_buckets);
    RUN_TEST(test_window);
    RUN_TEST(test_p99);
}
