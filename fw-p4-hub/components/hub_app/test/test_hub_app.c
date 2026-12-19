/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host tests for task_load: the per-core shares between two samples, the sort and the top-N cut. */
#include "task_load.h"
#include "unity.h"

#include <string.h>

static task_load_sample_t S(uint32_t id, int core, uint64_t run, const char *name)
{
    task_load_sample_t s = {.id = id, .core = core, .run = run};
    strncpy(s.name, name, sizeof s.name - 1);
    return s;
}

static void test_shares_sorted_and_idle_apart(void)
{
    task_load_sample_t prev[] = {S(1, 0, 1000, "IDLE0"), S(2, 0, 500, "audio"), S(3, 0, 0, "usb"), S(4, 1, 0, "enc")};
    task_load_sample_t cur[] = {S(1, 0, 3000, "IDLE0"), S(2, 0, 4500, "audio"), S(3, 0, 1000, "usb"), S(4, 1, 9000, "enc")};
    task_load_entry_t out[4];
    uint32_t idle = 99;
    size_t n = task_load_rank(prev, 4, cur, 4, 10000, 0, out, 4, &idle);
    TEST_ASSERT_EQUAL_UINT(2, n);
    TEST_ASSERT_EQUAL_STRING("audio", out[0].name);
    TEST_ASSERT_EQUAL_UINT32(400, out[0].permille);
    TEST_ASSERT_EQUAL_STRING("usb", out[1].name);
    TEST_ASSERT_EQUAL_UINT32(100, out[1].permille);
    TEST_ASSERT_EQUAL_UINT32(200, idle);
    n = task_load_rank(prev, 4, cur, 4, 10000, 1, out, 4, NULL);
    TEST_ASSERT_EQUAL_UINT(1, n);
    TEST_ASSERT_EQUAL_UINT32(900, out[0].permille);
}

static void test_new_task_counts_from_zero_gone_task_ignored(void)
{
    task_load_sample_t prev[] = {S(1, 0, 100, "gone")};
    task_load_sample_t cur[] = {S(7, 0, 250, "young")};
    task_load_entry_t out[2];
    size_t n = task_load_rank(prev, 1, cur, 1, 1000, 0, out, 2, NULL);
    TEST_ASSERT_EQUAL_UINT(1, n);
    TEST_ASSERT_EQUAL_STRING("young", out[0].name);
    TEST_ASSERT_EQUAL_UINT32(250, out[0].permille);
}

static void test_top_n_cut_ties_and_backwards_counter(void)
{
    task_load_sample_t cur[] = {S(1, 0, 100, "a"), S(2, 0, 300, "b"), S(3, 0, 300, "c"), S(4, 0, 200, "d"),
                                S(5, 0, 50, "e")};
    task_load_sample_t prev[] = {S(5, 0, 900, "e")}; /* counter went backwards: 0, not a huge share */
    task_load_entry_t out[3];
    size_t n = task_load_rank(prev, 1, cur, 5, 1000, 0, out, 3, NULL);
    TEST_ASSERT_EQUAL_UINT(3, n);
    TEST_ASSERT_EQUAL_STRING("b", out[0].name); /* ties keep the order of cur */
    TEST_ASSERT_EQUAL_STRING("c", out[1].name);
    TEST_ASSERT_EQUAL_STRING("d", out[2].name);
    TEST_ASSERT_EQUAL_UINT32(200, out[2].permille); /* "a" (100) and "e" (0) were cut */
}

static void test_unpinned_and_zero_wall_and_rounding(void)
{
    task_load_sample_t cur[] = {S(1, TASK_LOAD_ANY_CORE, 1, "wifi"), S(2, 0, 1, "x")};
    task_load_entry_t out[2];
    uint32_t idle = 5;
    TEST_ASSERT_EQUAL_UINT(0, task_load_rank(NULL, 0, cur, 2, 0, 0, out, 2, &idle));
    TEST_ASSERT_EQUAL_UINT32(0, idle);
    TEST_ASSERT_EQUAL_UINT(1, task_load_rank(NULL, 0, cur, 2, 3, TASK_LOAD_ANY_CORE, out, 2, NULL));
    TEST_ASSERT_EQUAL_UINT32(333, out[0].permille); /* 1/3 -> 33.3 % */
    TEST_ASSERT_TRUE(task_load_is_idle("IDLE1"));
    TEST_ASSERT_FALSE(task_load_is_idle("audio"));
}

void run_hub_app_tests(void)
{
    RUN_TEST(test_shares_sorted_and_idle_apart);
    RUN_TEST(test_new_task_counts_from_zero_gone_task_ignored);
    RUN_TEST(test_top_n_cut_ties_and_backwards_counter);
    RUN_TEST(test_unpinned_and_zero_wall_and_rounding);
}
