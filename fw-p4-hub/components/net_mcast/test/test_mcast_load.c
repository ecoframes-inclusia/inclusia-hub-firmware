/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast's load per 20 ms cycle (docs/multicast.md "Encoder complexity"): which cycles count as overruns, and the
 * stats line's "over" part with its per-line and since-boot counts.
 */
#include <stdint.h>
#include <string.h>

#include "mcast_load.h"
#include "unity.h"

static void test_cycle_budget(void)
{
    mcast_load_t l = {0};
    TEST_ASSERT_FALSE(mcast_load_cycle(&l, 0));
    TEST_ASSERT_FALSE(mcast_load_cycle(&l, 5800));
    TEST_ASSERT_FALSE(mcast_load_cycle(&l, MCAST_LOAD_BUDGET_US)); /* exactly one frame: on time */
    TEST_ASSERT_EQUAL_UINT32(0, l.over);
    TEST_ASSERT_TRUE(mcast_load_cycle(&l, MCAST_LOAD_BUDGET_US + 1));
    TEST_ASSERT_TRUE(mcast_load_cycle(&l, UINT32_MAX));
    TEST_ASSERT_EQUAL_UINT32(2, l.over);
    TEST_ASSERT_EQUAL_UINT32(2, l.over_line);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, l.work_max_line);
}

static void test_line_counts(void)
{
    mcast_load_t l = {0};
    char line[MCAST_LOAD_LINE_CAP];
    mcast_load_line(&l, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("over 0 (since boot 0, longest 0 us)", line); /* no frames yet */

    mcast_load_cycle(&l, 8400);
    mcast_load_cycle(&l, 21000);
    mcast_load_cycle(&l, 6000);
    mcast_load_line(&l, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("over 1 (since boot 1, longest 21000 us)", line);

    mcast_load_cycle(&l, 7000); /* a new line starts from 0, the since-boot count stays */
    mcast_load_line(&l, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("over 0 (since boot 1, longest 7000 us)", line);

    for (int i = 0; i < 3; i++) {
        mcast_load_cycle(&l, 30000);
    }
    mcast_load_line(&l, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("over 3 (since boot 4, longest 30000 us)", line);
}

static void test_line_fits(void)
{
    mcast_load_t l = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
    char line[MCAST_LOAD_LINE_CAP];
    int n = mcast_load_line(&l, line, sizeof line);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof line); /* the largest numbers are never cut */
    TEST_ASSERT_EQUAL_STRING("over 4294967295 (since boot 4294967295, longest 4294967295 us)", line);
    char small[8];
    memset(small, 'x', sizeof small);
    mcast_load_line(&l, small, sizeof small);
    TEST_ASSERT_EQUAL_STRING("over 0 ", small); /* cut, still terminated */
}

void run_mcast_load_tests(void)
{
    RUN_TEST(test_cycle_budget);
    RUN_TEST(test_line_counts);
    RUN_TEST(test_line_fits);
}
