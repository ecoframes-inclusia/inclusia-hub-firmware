/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Bench test 1 of ADR-0020 (docs/multicast.md "Encoder budget for sixteen streams"): which channel each extra
 * encoder reads, the per-core timing and late counts, and the stats line's "bench:" part.
 */
#include <stdint.h>
#include <string.h>

#include "mcast_bench.h"
#include "unity.h"

static void test_channels_follow_the_streams_on_air(void)
{
    /* eight streams on air (an eight-version film): extra encoder k reads channel k % 8 */
    for (unsigned k = 0; k < 16; k++) {
        TEST_ASSERT_EQUAL_UINT8(k % 8, mcast_bench_channel(k, 0xFF));
    }
    /* four broadcasts only (the 4-channel card): never the silent phone channels 4..7 */
    for (unsigned k = 0; k < 16; k++) {
        TEST_ASSERT_EQUAL_UINT8(k % 4, mcast_bench_channel(k, 0x0F));
    }
    /* broadcasts 1 and 3 and phone stream 6 (channels 0, 2, 5) */
    static const uint8_t want[] = {0, 2, 5, 0, 2, 5, 0};
    for (unsigned k = 0; k < sizeof want; k++) {
        TEST_ASSERT_EQUAL_UINT8(want[k], mcast_bench_channel(k, 0x25));
    }
    /* one stream: every extra encoder codes it */
    TEST_ASSERT_EQUAL_UINT8(7, mcast_bench_channel(0, 0x80));
    TEST_ASSERT_EQUAL_UINT8(7, mcast_bench_channel(15, 0x80));
    /* none on air (link down): still a channel inside the frame */
    TEST_ASSERT_EQUAL_UINT8(3, mcast_bench_channel(11, 0));
}

static void test_cycles_and_late(void)
{
    mcast_bench_core_t c = {.n = 8};
    mcast_bench_cycle(&c, 10000);
    mcast_bench_cycle(&c, 12000);
    mcast_bench_cycle(&c, 11000);
    TEST_ASSERT_EQUAL_UINT32(3, c.cycles);
    TEST_ASSERT_EQUAL_UINT64(33000, c.us_sum);
    TEST_ASSERT_EQUAL_UINT32(12000, c.us_max);
    mcast_bench_late(&c);
    mcast_bench_late(&c);
    TEST_ASSERT_EQUAL_UINT32(2, c.late);
    TEST_ASSERT_EQUAL_UINT32(2, c.late_boot);
}

static void test_line(void)
{
    mcast_bench_core_t c1 = {.n = 8}, c0 = {.n = 8};
    char line[MCAST_BENCH_LINE_CAP];
    mcast_bench_line("Opus AUDIO c2", &c1, &c0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("bench: Opus AUDIO c2 | core 1 +8 enc avg 0 max 0 us | core 0 8 enc avg 0 max 0 us, "
                             "late 0 (since boot 0)", line); /* no frames yet */

    mcast_bench_cycle(&c1, 10000);
    mcast_bench_cycle(&c1, 11001);
    mcast_bench_cycle(&c0, 10800);
    mcast_bench_late(&c0);
    mcast_bench_line("Opus RESTRICTED_LOWDELAY c1", &c1, &c0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("bench: Opus RESTRICTED_LOWDELAY c1 | core 1 +8 enc avg 10500 max 11001 us | core 0 8 "
                             "enc avg 10800 max 10800 us, late 1 (since boot 1)", line);

    /* the next line starts from 0; the since-boot count stays */
    mcast_bench_cycle(&c0, 9000);
    mcast_bench_line("Opus AUDIO c2", &c1, &c0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("bench: Opus AUDIO c2 | core 1 +8 enc avg 0 max 0 us | core 0 8 enc avg 9000 max 9000 "
                             "us, late 0 (since boot 1)", line);
}

static void test_line_leaves_out_unused_cores(void)
{
    mcast_bench_core_t c1 = {.n = 0}, c0 = {.n = 16};
    char line[MCAST_BENCH_LINE_CAP];
    mcast_bench_cycle(&c0, 21000);
    mcast_bench_line("Opus AUDIO c2", &c1, &c0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("bench: Opus AUDIO c2 | core 0 16 enc avg 21000 max 21000 us, late 0 (since boot 0)",
                             line);
    c1.n = 4;
    c0.n = 0;
    mcast_bench_cycle(&c1, 5000);
    mcast_bench_line("Opus AUDIO c2", &c1, &c0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("bench: Opus AUDIO c2 | core 1 +4 enc avg 5000 max 5000 us", line);
}

static void test_line_fits(void)
{
    mcast_bench_core_t c1 = {16, UINT64_MAX, 1, UINT32_MAX, 0, 0};
    mcast_bench_core_t c0 = {16, UINT64_MAX, 1, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    char line[MCAST_BENCH_LINE_CAP];
    mcast_bench_line("Opus RESTRICTED_LOWDELAY c10", &c1, &c0, line, sizeof line);
    TEST_ASSERT_TRUE(strlen(line) < sizeof line - 1); /* the largest numbers are never cut */
    TEST_ASSERT_NOT_NULL(strstr(line, "late 4294967295 (since boot 4294967295)"));
    char small[12];
    memset(small, 'x', sizeof small);
    mcast_bench_core_t a = {.n = 8}, b = {.n = 8};
    mcast_bench_line("Opus AUDIO c2", &a, &b, small, sizeof small);
    TEST_ASSERT_EQUAL_STRING("bench: Opus", small); /* cut, still terminated */
}

void run_mcast_bench_tests(void)
{
    RUN_TEST(test_channels_follow_the_streams_on_air);
    RUN_TEST(test_cycles_and_late);
    RUN_TEST(test_line);
    RUN_TEST(test_line_leaves_out_unused_cores);
    RUN_TEST(test_line_fits);
}
