/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for hub_delay: the presentation time's delays (ADR-0015). Each path is delayed by T minus
 * its own latency in whole 48 kHz frames, never negative; a path slower than T is late by the difference.
 */
#include "hub_delay.h"
#include "unity.h"

#include <stdint.h>

#define RATE 48000u

static const uint32_t EST[HUB_DELAY_PATHS] = {125500u, 54000u}; /* audio_hub.h's estimates */
static const uint32_t NONE[HUB_DELAY_PATHS] = {0, 0};

static void test_t_range(void)
{
    TEST_ASSERT_TRUE(hub_delay_t_valid(0));
    TEST_ASSERT_FALSE(hub_delay_t_valid(1));
    TEST_ASSERT_FALSE(hub_delay_t_valid(99));
    TEST_ASSERT_TRUE(hub_delay_t_valid(100));
    TEST_ASSERT_TRUE(hub_delay_t_valid(500));
    TEST_ASSERT_TRUE(hub_delay_t_valid(2000));
    TEST_ASSERT_FALSE(hub_delay_t_valid(2001));
    TEST_ASSERT_FALSE(hub_delay_t_valid(UINT32_MAX));
}

static void test_latency_range(void)
{
    TEST_ASSERT_TRUE(hub_delay_latency_valid(0));
    TEST_ASSERT_TRUE(hub_delay_latency_valid(1));
    TEST_ASSERT_TRUE(hub_delay_latency_valid(2000000u));
    TEST_ASSERT_FALSE(hub_delay_latency_valid(2000001u));
}

/* Off: no delay, nobody late, the latencies still reported. */
static void test_off_delays_nothing(void)
{
    hub_delay_plan_t p;
    hub_delay_plan(&p, 0, NONE, EST, RATE);
    TEST_ASSERT_EQUAL_UINT32(0, p.t_ms);
    for (int i = 0; i < HUB_DELAY_PATHS; i++) {
        TEST_ASSERT_EQUAL_UINT32(EST[i], p.latency_us[i]);
        TEST_ASSERT_FALSE(p.latency_set[i]);
        TEST_ASSERT_EQUAL_UINT32(0, p.delay_frames[i]);
        TEST_ASSERT_EQUAL_UINT32(0, p.delay_us[i]);
        TEST_ASSERT_EQUAL_UINT32(0, p.late_us[i]);
    }
}

/* T = 500 ms (ADR-0015's start value): Auracast 374.5 ms = 17976 frames, local 446 ms = 21408 frames. */
static void test_t_500_with_the_estimates(void)
{
    hub_delay_plan_t p;
    hub_delay_plan(&p, 500, NONE, EST, RATE);
    TEST_ASSERT_EQUAL_UINT32(17976u, p.delay_frames[0]);
    TEST_ASSERT_EQUAL_UINT32(374500u, p.delay_us[0]);
    TEST_ASSERT_EQUAL_UINT32(21408u, p.delay_frames[1]);
    TEST_ASSERT_EQUAL_UINT32(446000u, p.delay_us[1]);
    TEST_ASSERT_EQUAL_UINT32(0, p.late_us[0]);
    TEST_ASSERT_EQUAL_UINT32(0, p.late_us[1]);
    /* The sound of each path: its latency plus its delay = T, to within half a frame. */
    TEST_ASSERT_UINT32_WITHIN(11u, 500000u, p.latency_us[0] + p.delay_us[0]);
    TEST_ASSERT_UINT32_WITHIN(11u, 500000u, p.latency_us[1] + p.delay_us[1]);
}

/* T = 100 ms is below the Auracast path (125.5 ms): it plays as early as it can, 25.5 ms late. */
static void test_path_slower_than_t_plays_late(void)
{
    hub_delay_plan_t p;
    hub_delay_plan(&p, 100, NONE, EST, RATE);
    TEST_ASSERT_EQUAL_UINT32(0, p.delay_frames[0]);
    TEST_ASSERT_EQUAL_UINT32(0, p.delay_us[0]);
    TEST_ASSERT_EQUAL_UINT32(25500u, p.late_us[0]);
    TEST_ASSERT_EQUAL_UINT32(2208u, p.delay_frames[1]); /* 46 ms */
    TEST_ASSERT_EQUAL_UINT32(0, p.late_us[1]);
}

/* Exactly T: delay 0 and not late. */
static void test_latency_equal_to_t(void)
{
    const uint32_t set[HUB_DELAY_PATHS] = {200000u, 0};
    hub_delay_plan_t p;
    hub_delay_plan(&p, 200, set, EST, RATE);
    TEST_ASSERT_TRUE(p.latency_set[0]);
    TEST_ASSERT_FALSE(p.latency_set[1]);
    TEST_ASSERT_EQUAL_UINT32(200000u, p.latency_us[0]);
    TEST_ASSERT_EQUAL_UINT32(0, p.delay_frames[0]);
    TEST_ASSERT_EQUAL_UINT32(0, p.late_us[0]);
    TEST_ASSERT_EQUAL_UINT32(54000u, p.latency_us[1]);
}

/* A set latency replaces the estimate; 0 goes back to it. Sub-frame values round to the nearest frame. */
static void test_set_latency_and_rounding(void)
{
    const uint32_t set[HUB_DELAY_PATHS] = {118010u, 61990u};
    hub_delay_plan_t p;
    hub_delay_plan(&p, 500, set, EST, RATE);
    /* 381.99 ms = 18335.52 frames -> 18336 (382.000 ms); 438.01 ms = 21024.48 -> 21024 (438.000 ms) */
    TEST_ASSERT_EQUAL_UINT32(18336u, p.delay_frames[0]);
    TEST_ASSERT_EQUAL_UINT32(382000u, p.delay_us[0]);
    TEST_ASSERT_EQUAL_UINT32(21024u, p.delay_frames[1]);
    TEST_ASSERT_EQUAL_UINT32(438000u, p.delay_us[1]);
    /* One frame is 20.83 us: 1 us of latency does not move a whole frame. */
    const uint32_t set2[HUB_DELAY_PATHS] = {118011u, 0};
    hub_delay_plan(&p, 500, set2, EST, RATE);
    TEST_ASSERT_EQUAL_UINT32(18335u, p.delay_frames[0]); /* 18335.47 */
    TEST_ASSERT_EQUAL_UINT32(381979u, p.delay_us[0]);
}

/* The largest delay (T 2000, a latency of 1 us) still fits the delay line with a block to spare. */
static void test_capacity_holds_the_largest_delay(void)
{
    const uint32_t set[HUB_DELAY_PATHS] = {1u, 1u};
    hub_delay_plan_t p;
    hub_delay_plan(&p, 2000, set, EST, RATE);
    uint32_t cap = hub_delay_capacity_frames(RATE, 240);
    TEST_ASSERT_EQUAL_UINT32(96240u, cap);
    TEST_ASSERT_EQUAL_UINT32(96000u, p.delay_frames[0]);
    TEST_ASSERT_TRUE(p.delay_frames[0] + 240u <= cap);
    /* 4 outputs of 16 bit: about 770 KB (the line before phone-feeds; 8 channels now, test_hub_feed.c) */
    TEST_ASSERT_EQUAL_UINT32(769920u, cap * 4u * 2u);
}

/* The largest latency with the smallest T: late by nearly 2 s, no overflow. */
static void test_extremes(void)
{
    const uint32_t set[HUB_DELAY_PATHS] = {2000000u, 2000000u};
    hub_delay_plan_t p;
    hub_delay_plan(&p, 100, set, EST, RATE);
    TEST_ASSERT_EQUAL_UINT32(1900000u, p.late_us[0]);
    TEST_ASSERT_EQUAL_UINT32(0, p.delay_frames[0]);
    hub_delay_plan(&p, 2000, set, EST, RATE);
    TEST_ASSERT_EQUAL_UINT32(0, p.late_us[1]);
    TEST_ASSERT_EQUAL_UINT32(0, p.delay_frames[1]);
}

void run_hub_delay_tests(void)
{
    RUN_TEST(test_t_range);
    RUN_TEST(test_latency_range);
    RUN_TEST(test_off_delays_nothing);
    RUN_TEST(test_t_500_with_the_estimates);
    RUN_TEST(test_path_slower_than_t_plays_late);
    RUN_TEST(test_latency_equal_to_t);
    RUN_TEST(test_set_latency_and_rounding);
    RUN_TEST(test_capacity_holds_the_largest_delay);
    RUN_TEST(test_extremes);
}
