/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for clock_check: audio_hub's audio clock self-check (frames counted against esp_timer).
 * The numbers of bench L1 (2026-09-28, ESP32-P4 v1.3): net_mcast sent 981.25 packets per 10 s per
 * two copies of a 20 ms stream, i.e. 471000 frames per 10 s = 47.1 kHz = -18750 ppm.
 */
#include "clock_check.h"
#include "unity.h"

#include <stdint.h>

#define S_US 1000000LL /* one second of esp_timer */

static void test_exact_48k_one_minute(void)
{
    clk_check_rate_t r = clk_check_rate(48000ull * 60, 60 * S_US, CLK_CHECK_WARN_PPM);
    TEST_ASSERT_EQUAL_UINT32(48000000u, r.millihz);
    TEST_ASSERT_EQUAL_INT32(0, r.ppm);
    TEST_ASSERT_FALSE(r.warn);
}

static void test_bench_l1_is_minus_18750_ppm(void)
{
    /* 490.625 packets of 960 frames per stream in 10 s */
    uint64_t frames = 471000;
    clk_check_rate_t r = clk_check_rate(frames, 10 * S_US, CLK_CHECK_WARN_PPM);
    TEST_ASSERT_EQUAL_UINT32(47100000u, r.millihz);
    TEST_ASSERT_EQUAL_INT32(-18750, r.ppm);
    TEST_ASSERT_TRUE(r.warn);
    TEST_ASSERT_FALSE(clk_check_within(r.ppm, CLK_CHECK_PROBE_OK_PPM));
}

static void test_warn_threshold_is_100_ppm(void)
{
    /* 60 s at 48 kHz = 2880000 frames; one frame more = +0.347 ppm */
    clk_check_rate_t at = clk_check_rate(2880288, 60 * S_US, CLK_CHECK_WARN_PPM);   /* +100.0 */
    TEST_ASSERT_EQUAL_INT32(100, at.ppm);
    TEST_ASSERT_FALSE(at.warn);
    clk_check_rate_t over = clk_check_rate(2880291, 60 * S_US, CLK_CHECK_WARN_PPM); /* +101.0 */
    TEST_ASSERT_EQUAL_INT32(101, over.ppm);
    TEST_ASSERT_TRUE(over.warn);
    clk_check_rate_t under = clk_check_rate(2879709, 60 * S_US, CLK_CHECK_WARN_PPM); /* -101.0 */
    TEST_ASSERT_EQUAL_INT32(-101, under.ppm);
    TEST_ASSERT_TRUE(under.warn);
}

static void test_block_aligned_window_with_isr_jitter(void)
{
    /* The running check counts 5 ms DMA blocks (240 frames) between two end-of-block interrupts:
     * 12000 blocks in one minute, with up to 50 us of interrupt latency on either stamp. */
    uint64_t frames = 12000ull * 240;
    TEST_ASSERT_INT32_WITHIN(1, 0, clk_check_ppm(frames, 60 * S_US + 50, CLK_CHECK_NOMINAL_HZ));
    TEST_ASSERT_INT32_WITHIN(1, 0, clk_check_ppm(frames, 60 * S_US - 50, CLK_CHECK_NOMINAL_HZ));
}

static void test_boot_probe_window_resolution(void)
{
    /* The boot probe: 40 blocks (200 ms) with 20 us of stamp jitter stays far inside 500 ppm, and the
     * bench L1 error stays far outside it. */
    uint64_t frames = 40ull * 240;
    int32_t good = clk_check_ppm(frames, 200000 + 20, CLK_CHECK_NOMINAL_HZ);
    TEST_ASSERT_TRUE(clk_check_within(good, CLK_CHECK_PROBE_OK_PPM));
    int32_t slow = clk_check_ppm(frames, 203822, CLK_CHECK_NOMINAL_HZ); /* 47.1 kHz */
    TEST_ASSERT_INT32_WITHIN(5, -18750, slow);
    TEST_ASSERT_FALSE(clk_check_within(slow, CLK_CHECK_PROBE_OK_PPM));
}

static void test_wire_count_over_a_minute(void)
{
    /* PCNT counts WS rising edges (one per frame); +-1 edge in a minute is 0.35 ppm */
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(2880001, 60 * S_US, CLK_CHECK_NOMINAL_HZ));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(2879999, 60 * S_US, CLK_CHECK_NOMINAL_HZ));
}

static void test_not_measured(void)
{
    clk_check_rate_t r = clk_check_rate(1000, 0, CLK_CHECK_WARN_PPM);
    TEST_ASSERT_EQUAL_UINT32(0, r.millihz);
    TEST_ASSERT_EQUAL_INT32(0, r.ppm);
    TEST_ASSERT_FALSE(r.warn);
    TEST_ASSERT_EQUAL_UINT32(0, clk_check_millihz(1000, -5));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(1000, 0, CLK_CHECK_NOMINAL_HZ));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(1000, S_US, 0));
}

static void test_no_frames_at_all_is_measured_and_warns(void)
{
    /* A stopped clock (no end-of-block interrupt in a minute) must not read as "not measured". */
    clk_check_rate_t r = clk_check_rate(0, 60 * S_US, CLK_CHECK_WARN_PPM);
    TEST_ASSERT_NOT_EQUAL(0, r.millihz);
    TEST_ASSERT_EQUAL_INT32(-1000000, r.ppm);
    TEST_ASSERT_TRUE(r.warn);
}

static void test_long_spans_and_clamps(void)
{
    /* a day at 48 kHz: no overflow */
    TEST_ASSERT_EQUAL_UINT32(48000000u, clk_check_millihz(48000ull * 86400, 86400 * S_US));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(48000ull * 86400, 86400 * S_US, CLK_CHECK_NOMINAL_HZ));
    /* absurd inputs saturate instead of wrapping */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, clk_check_millihz(UINT64_MAX, 1));
    TEST_ASSERT_EQUAL_INT32(CLK_CHECK_PPM_LIMIT, clk_check_ppm(UINT64_MAX, 1, CLK_CHECK_NOMINAL_HZ));
    TEST_ASSERT_TRUE(clk_check_within(-2147483647 - 1, UINT32_MAX));
    TEST_ASSERT_FALSE(clk_check_within(-2147483647 - 1, 1000));
}

static void test_the_clock_plans_on_paper(void)
{
    /* What the I2S driver programs, per ESP-IDF 188e3e55 (i2s_std.c, hal_utils.c, rtc_clk.c):
     * APLL 256 fs: APLL 40 MHz * (4 + 5 + 212/256 + 149/65536) / 16 = 24575996.4 Hz (o_div 6),
     *   MCLK divider 2 (the 0.99999967 fraction carries), BCLK /8, 32 bits a frame;
     * APLL 384 fs: APLL 36864013.7 Hz (o_div 3, sdm 5 + 55/256 + 76/65536: another fraction), MCLK /2,
     *   BCLK /12;
     * XTAL 256 fs: 40 MHz / (3 + 49/192) = 12.288 MHz exactly, BCLK /8.
     * All three are 48 kHz within 1 ppm on paper, so the bench L1 error is not in the arithmetic. */
    double apll = 40e6 * (4.0 + 5.0 + 212.0 / 256.0 + 149.0 / 65536.0) / 16.0;
    uint64_t apll_frames_per_min = (uint64_t)(apll / 2.0 / 8.0 / 32.0 * 60.0 + 0.5);
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(apll_frames_per_min, 60 * S_US, CLK_CHECK_NOMINAL_HZ));
    double xtal_mclk = 40e6 / (3.0 + 49.0 / 192.0);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 12288000.0, xtal_mclk);
    double apll384 = 40e6 * (4.0 + 5.0 + 55.0 / 256.0 + 76.0 / 65536.0) / 10.0;
    uint64_t apll384_frames_per_min = (uint64_t)(apll384 / 2.0 / 12.0 / 32.0 * 60.0 + 0.5);
    TEST_ASSERT_EQUAL_INT32(0, clk_check_ppm(apll384_frames_per_min, 60 * S_US, CLK_CHECK_NOMINAL_HZ));
}

static void test_pick_prefers_the_first_good_candidate(void)
{
    /* order: APLL 256 fs, XTAL 256 fs, APLL 384 fs */
    clk_check_rate_t all_good[3] = {
        {48000000, 1, false}, {48000010, 0, false}, {47999990, 0, false},
    };
    TEST_ASSERT_EQUAL_INT(0, clk_check_pick(all_good, 3, CLK_CHECK_PROBE_OK_PPM));

    clk_check_rate_t bench_l1_if_apll[3] = {
        {47100000, -18750, true}, {48000100, 2, false}, {47100000, -18750, true},
    };
    TEST_ASSERT_EQUAL_INT(1, clk_check_pick(bench_l1_if_apll, 3, CLK_CHECK_PROBE_OK_PPM));

    clk_check_rate_t only_384_good[3] = {
        {47100000, -18750, true}, {47000000, -20833, true}, {48000000, 3, false},
    };
    TEST_ASSERT_EQUAL_INT(2, clk_check_pick(only_384_good, 3, CLK_CHECK_PROBE_OK_PPM));
}

static void test_pick_without_a_good_candidate(void)
{
    clk_check_rate_t none_good[3] = {
        {47100000, -18750, true}, {48900000, 18750, true}, {47500000, -10417, true},
    };
    TEST_ASSERT_EQUAL_INT(2, clk_check_pick(none_good, 3, CLK_CHECK_PROBE_OK_PPM));

    /* a candidate that could not be measured is never picked, even with ppm 0 */
    clk_check_rate_t unmeasured[3] = {{0, 0, false}, {47100000, -18750, true}, {0, 0, false}};
    TEST_ASSERT_EQUAL_INT(1, clk_check_pick(unmeasured, 3, CLK_CHECK_PROBE_OK_PPM));

    clk_check_rate_t nothing[2] = {{0, 0, false}, {0, 0, false}};
    TEST_ASSERT_EQUAL_INT(-1, clk_check_pick(nothing, 2, CLK_CHECK_PROBE_OK_PPM));
    TEST_ASSERT_EQUAL_INT(-1, clk_check_pick(nothing, 0, CLK_CHECK_PROBE_OK_PPM));
}

static void test_worse_of_dma_and_wire(void)
{
    clk_check_rate_t dma = {47100000, -18750, true};
    clk_check_rate_t wire = {48000000, 0, false};
    clk_check_rate_t none = {0, 0, false};
    TEST_ASSERT_EQUAL_INT32(-18750, clk_check_worse(dma, wire).ppm);
    TEST_ASSERT_EQUAL_INT32(-18750, clk_check_worse(wire, dma).ppm);
    TEST_ASSERT_EQUAL_INT32(-18750, clk_check_worse(dma, none).ppm);
    TEST_ASSERT_EQUAL_INT32(-18750, clk_check_worse(none, dma).ppm);
    TEST_ASSERT_EQUAL_UINT32(0, clk_check_worse(none, none).millihz);
}

/* ---- Confirming a check (bench L1b 2026-09-29) ---- */

#define MIN_US (60 * S_US)

static clk_check_rate_t minute(uint64_t frames)
{
    return clk_check_rate(frames, MIN_US, CLK_CHECK_WARN_PPM);
}

/* L1b check 1 on two boots: -81 ppm = one 240-frame block short in a minute (the window began at an
 * end-of-block stamp from before the probe's last clock switch). Within the limit, and why the first
 * window now starts after a settle time: one missing block is already 83 ppm of the 100. */
static void test_one_block_short_in_a_minute(void)
{
    clk_check_rate_t r = minute(48000ull * 60 - 240);
    TEST_ASSERT_EQUAL_INT32(-83, r.ppm);
    TEST_ASSERT_FALSE(r.warn);
    r = minute(48000ull * 60 - 480); /* two */
    TEST_ASSERT_TRUE(r.warn);
}

/* L1b check 34: DMA exact, wire 48499.983 Hz = exactly 30000 edges (one PCNT step) too many. */
static void test_l1b_check_34_is_a_counting_glitch(void)
{
    clk_check_rate_t dma = minute(48000ull * 60);
    clk_check_rate_t wire = minute(48000ull * 60 + 30000);
    TEST_ASSERT_EQUAL_INT32(10417, wire.ppm);
    TEST_ASSERT_TRUE(wire.warn);
    int32_t steps = clk_check_step_offset(48000ull * 60 + 30000, MIN_US, dma.millihz, 30000, 1000);
    TEST_ASSERT_EQUAL_INT32(1, steps);

    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_OK, clk_check_confirm(&prev, dma, minute(48000ull * 60), 0)); /* check 33 */
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, dma, wire, steps));       /* check 34 */
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_OK, clk_check_confirm(&prev, dma, minute(48000ull * 60), 0)); /* check 35 */
}

/* Two glitches in a row are still no warning: a step-off wire reading never confirms. */
static void test_glitches_never_confirm(void)
{
    clk_check_rate_t dma = minute(48000ull * 60);
    clk_check_rate_t wire = minute(48000ull * 60 + 30000);
    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, dma, wire, 1));
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, dma, wire, 1));
}

/* A wire outlier that is not a whole step: a suspect first, a warning if it lasts. */
static void test_one_measure_confirms_over_two_windows(void)
{
    clk_check_rate_t dma = minute(48000ull * 60);
    clk_check_rate_t wire = minute(48000ull * 60 + 1000); /* +347 ppm */
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(48000ull * 60 + 1000, MIN_US, dma.millihz, 30000, 100));
    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, dma, wire, 0));
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_WARN, clk_check_confirm(&prev, dma, wire, 0));
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_OK, clk_check_confirm(&prev, dma, dma, 0));
}

/* L1's slow clock moves both measures: warned at the first window. */
static void test_both_measures_warn_at_once(void)
{
    clk_check_rate_t slow = minute(47100ull * 60);
    TEST_ASSERT_EQUAL_INT32(-18750, slow.ppm);
    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_WARN, clk_check_confirm(&prev, slow, slow, 0));
    /* With the DMA count also off, a whole-step wire offset is no glitch excuse. */
    clk_check_confirm_t p2 = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_WARN, clk_check_confirm(&p2, slow, slow, 1));
}

/* Without the wire (PCNT not available) the DMA count alone confirms over two windows. */
static void test_dma_alone_confirms_over_two_windows(void)
{
    clk_check_rate_t none = {0, 0, false};
    clk_check_rate_t slow = minute(47100ull * 60);
    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, slow, none, 0));
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_WARN, clk_check_confirm(&prev, slow, none, 0));
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_OK, clk_check_confirm(&prev, minute(48000ull * 60), none, 0));
}

/* One outlier in each measure in consecutive windows does not confirm: a fault moves both at once. */
static void test_different_measures_do_not_confirm_each_other(void)
{
    clk_check_rate_t ok = minute(48000ull * 60);
    clk_check_rate_t off = minute(48000ull * 60 + 1000);
    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, off, ok, 0));
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_SUSPECT, clk_check_confirm(&prev, ok, off, 0));
}

/* A stopped clock: both measures read no frames. */
static void test_stopped_clock_warns_at_once(void)
{
    clk_check_rate_t stopped = minute(0);
    clk_check_confirm_t prev = {0};
    TEST_ASSERT_EQUAL_INT(CLK_CHECK_WARN, clk_check_confirm(&prev, stopped, stopped, 0));
}

static void test_step_offset(void)
{
    const uint32_t ref = 48000000u; /* 48 kHz */
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(48000ull * 60, MIN_US, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(48000ull * 60 + 900, MIN_US, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(1, clk_check_step_offset(48000ull * 60 + 30000 - 240, MIN_US, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(-1, clk_check_step_offset(48000ull * 60 - 30000, MIN_US, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(2, clk_check_step_offset(48000ull * 60 + 60000, MIN_US, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(48000ull * 60 + 14400, MIN_US, ref, 30000, 1000)); /* +5000 ppm */
    /* the boot probe's 200 ms window: 9600 edges, one step = +312500 ppm */
    TEST_ASSERT_EQUAL_INT32(1, clk_check_step_offset(9600 + 30000, 200000, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(9600, 200000, ref, 30000, 1000));
    /* not measured */
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(30000, MIN_US, 0, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(30000, 0, ref, 30000, 1000));
    TEST_ASSERT_EQUAL_INT32(0, clk_check_step_offset(30000, MIN_US, ref, 0, 1000));
}

/* The PCNT driver's count is an int that is never cleared now: it wraps after 2^31 edges (12.4 h). */
static void test_count_delta_across_the_wrap(void)
{
    TEST_ASSERT_EQUAL_UINT32(2880000u, clk_check_count_delta(2880000, 0));
    TEST_ASSERT_EQUAL_UINT32(200u, clk_check_count_delta(INT32_MIN + 100, INT32_MAX - 99));
    TEST_ASSERT_EQUAL_UINT32(2880000u, clk_check_count_delta(INT32_MIN + 2879000, INT32_MAX - 999));
    TEST_ASSERT_EQUAL_UINT32(2880000u, clk_check_count_delta(2879999, -1));
}

void run_hub_input_tests(void);
void run_hub_delay_tests(void);
void run_hub_delay_line_tests(void);
void run_hub_cushion_tests(void);
void run_hub_sample_true_tests(void);
void run_hub_feed_tests(void);
void run_hub_stall_tests(void);
void run_hub_jobs_tests(void);
void run_tdm_pattern_tests(void);
void run_hub_pattern_tests(void);
void run_hub_tdm_tests(void);
void run_hub_taps_cost_tests(void);
void run_hub_block_cost_tests(void);
void run_hub_pause_tests(void);
void run_hub_stereo_tap_tests(void);
void run_hub_line_tests(void);
void run_hub_pace_tests(void);

void run_audio_hub_tests(void)
{
    RUN_TEST(test_exact_48k_one_minute);
    RUN_TEST(test_bench_l1_is_minus_18750_ppm);
    RUN_TEST(test_warn_threshold_is_100_ppm);
    RUN_TEST(test_block_aligned_window_with_isr_jitter);
    RUN_TEST(test_boot_probe_window_resolution);
    RUN_TEST(test_wire_count_over_a_minute);
    RUN_TEST(test_not_measured);
    RUN_TEST(test_no_frames_at_all_is_measured_and_warns);
    RUN_TEST(test_long_spans_and_clamps);
    RUN_TEST(test_the_clock_plans_on_paper);
    RUN_TEST(test_pick_prefers_the_first_good_candidate);
    RUN_TEST(test_pick_without_a_good_candidate);
    RUN_TEST(test_worse_of_dma_and_wire);
    RUN_TEST(test_one_block_short_in_a_minute);
    RUN_TEST(test_l1b_check_34_is_a_counting_glitch);
    RUN_TEST(test_glitches_never_confirm);
    RUN_TEST(test_one_measure_confirms_over_two_windows);
    RUN_TEST(test_both_measures_warn_at_once);
    RUN_TEST(test_dma_alone_confirms_over_two_windows);
    RUN_TEST(test_different_measures_do_not_confirm_each_other);
    RUN_TEST(test_stopped_clock_warns_at_once);
    RUN_TEST(test_step_offset);
    RUN_TEST(test_count_delta_across_the_wrap);
    run_hub_input_tests();
    run_hub_delay_tests();
    run_hub_delay_line_tests();
    run_hub_cushion_tests();
    run_hub_sample_true_tests();
    run_hub_feed_tests();
    run_hub_stall_tests();
    run_hub_jobs_tests();
    run_tdm_pattern_tests();
    run_hub_pattern_tests();
    run_hub_tdm_tests();
    run_hub_taps_cost_tests();
    run_hub_block_cost_tests();
    run_hub_pause_tests();
    run_hub_stereo_tap_tests();
    run_hub_line_tests();
    run_hub_pace_tests();
}
