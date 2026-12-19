/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the measurements' arithmetic (ui_perf_calc.c; docs/ui.md "Measuring the screen"): min / median / max
 * of a series, the share in tenths of a percent, the bench driver's synthetic meter levels.
 */
#include <stdint.h>

#include "ui_perf_calc.h"
#include "unity.h"

static void test_summary_of_nothing(void)
{
    uint32_t none[1] = {7};
    const ui_perf_summary_t s = ui_perf_summarize(none, 0);
    TEST_ASSERT_EQUAL_UINT32(0, s.n);
    TEST_ASSERT_EQUAL_UINT32(0, s.min);
    TEST_ASSERT_EQUAL_UINT32(0, s.median);
    TEST_ASSERT_EQUAL_UINT32(0, s.max);
}

static void test_summary_odd_count(void)
{
    uint32_t v[] = {30, 10, 20, 50, 40};
    const ui_perf_summary_t s = ui_perf_summarize(v, 5);
    TEST_ASSERT_EQUAL_UINT32(5, s.n);
    TEST_ASSERT_EQUAL_UINT32(10, s.min);
    TEST_ASSERT_EQUAL_UINT32(30, s.median);
    TEST_ASSERT_EQUAL_UINT32(50, s.max);
}

static void test_summary_even_count_and_large_values(void)
{
    uint32_t v[] = {4000000000u, 4000000002u, 1u, 4000000004u};
    const ui_perf_summary_t s = ui_perf_summarize(v, 4);
    TEST_ASSERT_EQUAL_UINT32(1, s.min);
    TEST_ASSERT_EQUAL_UINT32(4000000001u, s.median); /* no overflow in the mean of the middle two */
    TEST_ASSERT_EQUAL_UINT32(4000000004u, s.max);
}

static void test_summary_single(void)
{
    uint32_t v[] = {921600};
    const ui_perf_summary_t s = ui_perf_summarize(v, 1);
    TEST_ASSERT_EQUAL_UINT32(921600, s.min);
    TEST_ASSERT_EQUAL_UINT32(921600, s.median);
    TEST_ASSERT_EQUAL_UINT32(921600, s.max);
}

static void test_permille(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, ui_perf_permille(5, 0));
    TEST_ASSERT_EQUAL_UINT32(0, ui_perf_permille(0, 100));
    TEST_ASSERT_EQUAL_UINT32(1000, ui_perf_permille(60000000, 60000000));
    TEST_ASSERT_EQUAL_UINT32(125, ui_perf_permille(1, 8));
    TEST_ASSERT_EQUAL_UINT32(333, ui_perf_permille(1, 3));
    TEST_ASSERT_EQUAL_UINT32(667, ui_perf_permille(2, 3));
    TEST_ASSERT_EQUAL_UINT32(500, ui_perf_permille(30000000000ULL, 60000000000ULL)); /* no overflow over minutes */
}

/* In range, and different from the step before at every step: every meter redraws at every step of the live phase. */
static void test_synth_moves_at_every_step(void)
{
    for (int meter = 0; meter < 32; meter++) {
        float last = ui_perf_synth_db(meter, 0);
        for (uint32_t step = 1; step < 2000; step++) {
            const float db = ui_perf_synth_db(meter, step);
            TEST_ASSERT_TRUE(db >= -50.0f && db <= -6.0f);
            TEST_ASSERT_TRUE(db != last);
            last = db;
        }
    }
}

/* The meters do not move as one (a redraw of one bar at a time, not a shared area). */
static void test_synth_meters_differ(void)
{
    TEST_ASSERT_TRUE(ui_perf_synth_db(0, 100) != ui_perf_synth_db(1, 100));
    TEST_ASSERT_TRUE(ui_perf_synth_db(1, 100) != ui_perf_synth_db(2, 100));
    TEST_ASSERT_TRUE(ui_perf_synth_db(2, 100) != ui_perf_synth_db(3, 100));
}

void run_ui_perf_tests(void)
{
    RUN_TEST(test_summary_of_nothing);
    RUN_TEST(test_summary_odd_count);
    RUN_TEST(test_summary_even_count_and_large_values);
    RUN_TEST(test_summary_single);
    RUN_TEST(test_permille);
    RUN_TEST(test_synth_moves_at_every_step);
    RUN_TEST(test_synth_meters_differ);
}
