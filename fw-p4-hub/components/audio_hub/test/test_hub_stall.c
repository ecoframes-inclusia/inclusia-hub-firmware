/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_stall: the audio task's stall watchdog (ADR-0028 point 2, 2026-10-08).
 */
#include "hub_stall.h"
#include "unity.h"

static hub_stall_parts_t parts(uint32_t in, uint32_t trim, uint32_t route, uint32_t taps, uint32_t delay)
{
    hub_stall_parts_t p = {.in_us = in, .trim_us = trim, .route_us = route, .taps_us = taps, .delay_us = delay};
    return p;
}

/* Blocks every period_us from t, each taking the parts p; returns the time after the last one. */
static int64_t run(hub_stall_t *s, int64_t t, int n, int64_t period_us, const hub_stall_parts_t *p)
{
    for (int i = 0; i < n; i++, t += period_us) {
        hub_stall_block(s, t, p);
    }
    return t;
}

static void test_cause_is_the_largest_part(void)
{
    hub_stall_parts_t p = parts(1200, 0, 3000, 700, 0);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_ROUTER, hub_stall_cause(&p));
    p = parts(4800, 3600, 3000, 700, 0); /* the night's trimmed block: the trim is the largest part */
    TEST_ASSERT_EQUAL_INT(HUB_STALL_TRIM, hub_stall_cause(&p));
    p = parts(4800, 1000, 3000, 700, 0); /* the read without the trim is the largest */
    TEST_ASSERT_EQUAL_INT(HUB_STALL_INPUT, hub_stall_cause(&p));
    p = parts(100, 0, 200, 9000, 0);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_TAPS, hub_stall_cause(&p));
    p = parts(100, 0, 200, 300, 400);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_DELAY, hub_stall_cause(&p));
    p = parts(0, 0, 0, 0, 0);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_NONE, hub_stall_cause(&p));
    p = parts(100, 500, 0, 0, 0); /* a trim share above the input is clamped to it */
    TEST_ASSERT_EQUAL_INT(HUB_STALL_TRIM, hub_stall_cause(&p));
}

/* A healthy hub: 200 blocks a second at 2 ms each = 40 % load, never behind, no slow block. */
static void test_real_time(void)
{
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_parts_t p = parts(500, 0, 1200, 300, 0);
    run(&s, 1000000, 200 * 3 + 1, 5000, &p);
    TEST_ASSERT_EQUAL_UINT16(200, s.blocks_per_s);
    TEST_ASSERT_EQUAL_UINT8(40, s.load_pct);
    TEST_ASSERT_FALSE(s.behind);
    TEST_ASSERT_EQUAL_UINT32(0, s.behind_s);
    TEST_ASSERT_EQUAL_UINT32(0, s.slow);
    TEST_ASSERT_EQUAL_UINT32(2000, s.max.block_us);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_ROUTER, s.max.cause);
    TEST_ASSERT_EQUAL_UINT32(1000, s.max.at_ms); /* the first block of the record */
}

/* The night of 2026-10-07/08: blocks of about 6.8 ms back to back (the DMA had free room: no wait), about 147
 * a second; the DMA played silence in between. Behind every second, 100 % load. */
static void test_behind_real_time(void)
{
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_parts_t p = parts(2800, 1600, 3200, 800, 0);
    run(&s, 0, 147 * 5 + 1, 6800, &p);
    TEST_ASSERT_UINT16_WITHIN(1, 147, s.blocks_per_s);
    TEST_ASSERT_EQUAL_UINT8(100, s.load_pct);
    TEST_ASSERT_TRUE(s.behind);
    TEST_ASSERT_EQUAL_UINT32(4, s.behind_s); /* the fifth second is still open */
    TEST_ASSERT_EQUAL_UINT32(147 * 5 + 1, s.slow);
    TEST_ASSERT_EQUAL_UINT32(0, s.late);
    /* Back to real time: the next full second is not behind, the count stays. */
    hub_stall_parts_t q = parts(500, 0, 1200, 300, 0);
    int64_t t = 6800 * (147 * 5 + 1);
    run(&s, t, 200 * 2 + 1, 5000, &q);
    TEST_ASSERT_FALSE(s.behind);
    TEST_ASSERT_EQUAL_UINT16(200, s.blocks_per_s);
    TEST_ASSERT_EQUAL_UINT32(5, s.behind_s);
}

/* A 50 ms hold: its second lost 10 blocks (behind: the DMA's 10 ms cushion ran out), the catch-up after it
 * (blocks back to back while the DMA has room) is more than 200 blocks in a second and not behind. */
static void test_catch_up_is_not_behind(void)
{
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_parts_t p = parts(500, 0, 1200, 300, 0);
    int64_t t = run(&s, 0, 190, 5000, &p);
    t = run(&s, t + 50000, 30, 2000, &p); /* held 50 ms, then the catch-up */
    TEST_ASSERT_EQUAL_UINT16(190, s.blocks_per_s);
    TEST_ASSERT_EQUAL_UINT32(1, s.behind_s);
    run(&s, t, 200, 5000, &p);
    TEST_ASSERT_EQUAL_UINT16(218, s.blocks_per_s);
    TEST_ASSERT_FALSE(s.behind);
    TEST_ASSERT_EQUAL_UINT32(1, s.behind_s);
}

/* The slowest block since start keeps its parts and time; the recent window forgets after 10 s. */
static void test_max_and_recent_window(void)
{
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_parts_t ok = parts(500, 0, 1200, 300, 0);
    hub_stall_parts_t big = parts(110, 0, 13661, 388, 0); /* the profile apply's router block, 14.2 ms */
    hub_stall_parts_t tap = parts(500, 0, 1200, 6000, 0);
    tap.tap_max_us = 5800;
    tap.tap_kind = HUB_TAP_STREAM;
    int64_t t = run(&s, 0, 100, 5000, &ok);
    TEST_ASSERT_TRUE(hub_stall_block(&s, t, &big));
    TEST_ASSERT_EQUAL_UINT32(1, s.late);
    t = run(&s, t + 5000, 100, 5000, &ok);
    TEST_ASSERT_FALSE(hub_stall_block(&s, t, &tap)); /* slow, not the slowest */
    TEST_ASSERT_EQUAL_UINT32(14159, s.max.block_us);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_ROUTER, s.max.cause);
    TEST_ASSERT_EQUAL_UINT32(500, s.max.at_ms);
    TEST_ASSERT_EQUAL_UINT32(0, s.recent.block_us); /* no window closed yet */
    TEST_ASSERT_EQUAL_UINT32(2, s.slow);
    /* After 10 s the window closes with its slowest block. */
    t = run(&s, t + 5000, 2000, 5000, &ok);
    TEST_ASSERT_EQUAL_UINT32(14159, s.recent.block_us);
    /* Another 10 s of healthy blocks: the recent record is a healthy block, the max stays. */
    run(&s, t, 2001, 5000, &ok);
    TEST_ASSERT_EQUAL_UINT32(2000, s.recent.block_us);
    TEST_ASSERT_EQUAL_UINT32(14159, s.max.block_us);
    /* The tap record names the tap. */
    hub_stall_init(&s);
    hub_stall_block(&s, 0, &tap);
    TEST_ASSERT_EQUAL_INT(HUB_STALL_TAPS, s.max.cause);
    TEST_ASSERT_EQUAL_UINT8(HUB_TAP_STREAM, s.max.tap);
    TEST_ASSERT_EQUAL_UINT32(5800, s.max.tap_max_us);
}

static void test_held(void)
{
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_held(&s, 2000000, 300);
    hub_stall_held(&s, 3000000, 104990); /* the task watchdog's register dump on the console, 2026-10-08 */
    hub_stall_held(&s, 4000000, 900);
    TEST_ASSERT_EQUAL_UINT32(104990, s.held_max_us);
    TEST_ASSERT_EQUAL_UINT32(3000, s.held_at_ms);
}

/* Lean mode: on at the first second behind or at 90 % load, off after 10 calm seconds (60 % or less). */
static void test_lean_decision(void)
{
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_parts_t ok = parts(500, 0, 1200, 300, 0);     /* 40 % */
    hub_stall_parts_t busy = parts(1000, 0, 3000, 600, 0);  /* 92 % at 200 a second */
    hub_stall_parts_t mid = parts(800, 0, 2000, 500, 0);    /* 66 %: neither on nor calm */
    int64_t t = run(&s, 0, 400, 5000, &ok);
    TEST_ASSERT_FALSE(s.lean);
    t = run(&s, t, 200, 5000, &busy); /* closes the healthy second at its first block */
    TEST_ASSERT_FALSE(s.lean);
    TEST_ASSERT_FALSE(hub_stall_block(&s, t, &busy)); /* closes the busy second */
    TEST_ASSERT_TRUE(s.lean);
    TEST_ASSERT_TRUE(s.lean_changed);
    t += 5000;
    hub_stall_block(&s, t, &busy);
    TEST_ASSERT_FALSE(s.lean_changed); /* only at the block that closed the second */
    t = run(&s, t + 5000, 200 * 5, 5000, &mid);
    TEST_ASSERT_TRUE(s.lean); /* 66 % is not calm */
    t = run(&s, t, 200 * 9 + 1, 5000, &ok);
    TEST_ASSERT_TRUE(s.lean); /* 9 calm seconds */
    t = run(&s, t, 200, 5000, &ok);
    TEST_ASSERT_FALSE(s.lean);
    TEST_ASSERT_EQUAL_UINT32(15, s.lean_s);
    /* Behind real time turns it on whatever the load. */
    hub_stall_parts_t slow = parts(1000, 0, 2000, 500, 0);
    run(&s, t, 150 * 2 + 1, 6700, &slow); /* 3.5 ms blocks, but only 150 a second */
    TEST_ASSERT_TRUE(s.lean);
}

/* dma-cushion (2026-10-28): the thresholds follow the DMA's depth (AUDIO_HUB_DMA_BLOCKS 3..6). */
static void test_thresholds_follow_the_dma_blocks(void)
{
    static const uint32_t cushion[] = {10000u, 15000u, 20000u, 25000u};
    static const uint16_t rt[] = {199u, 198u, 197u, 196u};
    for (uint32_t n = 3; n <= 6; n++) {
        TEST_ASSERT_EQUAL_UINT32(cushion[n - 3], hub_stall_cushion_us(n, 5000u));
        TEST_ASSERT_EQUAL_UINT16(rt[n - 3], hub_stall_rt_blocks(n));
    }
    TEST_ASSERT_EQUAL_UINT32(HUB_STALL_LATE_US, hub_stall_cushion_us(HUB_STALL_DMA_BLOCKS_DEFAULT, 5000u));
    TEST_ASSERT_EQUAL_UINT16(HUB_STALL_RT_BLOCKS, hub_stall_rt_blocks(HUB_STALL_DMA_BLOCKS_DEFAULT));
    TEST_ASSERT_EQUAL_UINT32(10000u, hub_stall_cushion_us(1, 5000u)); /* clamped to 3..6 */
    TEST_ASSERT_EQUAL_UINT32(25000u, hub_stall_cushion_us(9, 5000u));
    TEST_ASSERT_EQUAL_UINT16(196u, hub_stall_rt_blocks(9));

    /* 5 blocks: a 14 ms block is slow, not late (the DMA covers 20 ms); 21 ms is late */
    hub_stall_t s;
    hub_stall_init(&s);
    hub_stall_set_dma_blocks(&s, 5, 5000u);
    hub_stall_parts_t ok = parts(500, 0, 1200, 300, 0);
    hub_stall_parts_t b14 = parts(1000, 0, 12000, 1000, 0);
    hub_stall_parts_t b21 = parts(1000, 0, 19000, 1000, 0);
    int64_t t = run(&s, 0, 10, 5000, &ok);
    hub_stall_block(&s, t, &b14);
    TEST_ASSERT_EQUAL_UINT32(0, s.late);
    hub_stall_block(&s, t + 14000, &b21);
    TEST_ASSERT_EQUAL_UINT32(1, s.late);
    TEST_ASSERT_EQUAL_UINT32(2, s.slow);
    /* the same blocks with the default 3: both late */
    hub_stall_init(&s);
    run(&s, 0, 10, 5000, &ok);
    hub_stall_block(&s, 50000, &b14);
    hub_stall_block(&s, 64000, &b21);
    TEST_ASSERT_EQUAL_UINT32(2, s.late);
}

/* 5 blocks: a second that ends 3 blocks short (the task 15 ms behind its pace, inside the 20 ms cushion, catching up in
 * the next second) is not behind real time; 4 short is (the whole cushion). With 3 blocks, 2 short is behind. */
static void test_behind_follows_the_dma_blocks(void)
{
    hub_stall_parts_t ok = parts(500, 0, 1200, 300, 0);
    hub_stall_t s;
    for (int short_by = 3; short_by <= 4; short_by++) {
        hub_stall_init(&s);
        hub_stall_set_dma_blocks(&s, 5, 5000u);
        int64_t t = run(&s, 0, 200, 5000, &ok);  /* second 1: 200 */
        t = run(&s, t, 200 - short_by, 1000000 / (200 - short_by), &ok); /* second 2: short */
        run(&s, t, 2, 5000, &ok);                 /* closes second 2 */
        TEST_ASSERT_EQUAL_UINT16(200 - short_by, s.blocks_per_s);
        TEST_ASSERT_EQUAL(short_by == 4, s.behind);
    }
    hub_stall_init(&s);
    int64_t t = run(&s, 0, 200, 5000, &ok);
    t = run(&s, t, 198, 1000000 / 198, &ok);
    run(&s, t, 2, 5000, &ok);
    TEST_ASSERT_TRUE(s.behind);
}

void run_hub_stall_tests(void);

void run_hub_stall_tests(void)
{
    RUN_TEST(test_cause_is_the_largest_part);
    RUN_TEST(test_real_time);
    RUN_TEST(test_behind_real_time);
    RUN_TEST(test_catch_up_is_not_behind);
    RUN_TEST(test_max_and_recent_window);
    RUN_TEST(test_held);
    RUN_TEST(test_lean_decision);
    RUN_TEST(test_thresholds_follow_the_dma_blocks);
    RUN_TEST(test_behind_follows_the_dma_blocks);
}
