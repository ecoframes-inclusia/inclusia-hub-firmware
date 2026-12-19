/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * block-cost (2026-10-26): the audio task's per-sample helpers in 32-bit arithmetic and the TDM words packed and metered
 * in one pass give exactly what the old steps gave.
 *
 *   - hub_tdm_word24() and hub_tdm_add_sat() == their int64 forms (taps-cost dac6ff30), at every edge and at random.
 *   - hub_feed_s32_to_s16() == the int64 rounding, on its one-run path (in_w == out_w: the raw taps' copy, the buses)
 *     and its strided path (12 phone feeds to 4).
 *   - hub_tdm_pack_meter() == hub_tdm_pack() + hub_tdm_meter_add(): both buses' words and the meter, block after block,
 *     with the one-board fold and the slot tag (2026-10-27) on and off, saturating sums and odd block lengths.
 *   - the cost line's new job (in_level) in the block's group; its name.
 *   - a host micro-benchmark of the old and new forms, printed only (the P4's instruction counts are in the runbook).
 */
#ifdef _WIN32
#include <windows.h> /* QueryPerformanceCounter (the benchmark) */
#else
#define _POSIX_C_SOURCE 200809L /* clock_gettime (the benchmark) */
#endif
#include "hub_cost.h"
#include "hub_feed.h"
#include "hub_jobs.h"
#include "hub_tdm.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define F 240
#define S HUB_TDM_SLOTS

static uint32_t s_rng = 20261026u;

static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* A sample that hits the edges often: full scale, near the rounding steps, near 0, or anything. */
static int32_t edgy(void)
{
    static const int32_t edges[] = {INT32_MIN, INT32_MIN + 1, -1, 0, 1, 0x7F, 0x80, 0x81, -0x80, -0x81, 0x7FFF,
                                    0x8000, -0x8000, -0x8001, 0x7FFF7FFF, 0x7FFF8000, 0x7FFF8001, 0x7FFFFF7F,
                                    0x7FFFFF80, 0x7FFFFF81, 0x7FFFFF00, INT32_MAX - 1, INT32_MAX};
    const uint32_t r = rnd();
    switch (r % 4u) {
    case 0:
        return edges[(r >> 8) % (sizeof edges / sizeof edges[0])];
    case 1:
        /* +-2 around an edge, wrapping at the ends as the 32-bit sample would (unsigned: no overflow, UBSan) */
        return (int32_t)((uint32_t)edges[(r >> 8) % (sizeof edges / sizeof edges[0])] + (r >> 16) % 5u - 2u);
    default:
        return (int32_t)rnd();
    }
}

/* ------------------------------------------------------------------------- */
/* The int64 forms the 32-bit ones replace                                    */
/* ------------------------------------------------------------------------- */

static int32_t word24_ref(int32_t s)
{
    int64_t v = ((int64_t)s + 0x80) >> 8;
    if (v > 0x7FFFFF) {
        v = 0x7FFFFF;
    }
    return (int32_t)((uint32_t)v << 8);
}

static int32_t add_sat_ref(int32_t a, int32_t b)
{
    const int64_t v = (int64_t)a + b;
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

static int16_t s16_ref(int32_t slot)
{
    const int64_t v = ((int64_t)slot + 0x8000) >> 16;
    return (int16_t)(v > INT16_MAX ? INT16_MAX : v);
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                      */
/* ------------------------------------------------------------------------- */

static void test_word24_is_the_int64_form(void)
{
    /* every value around every rounding step of the top and bottom 2^20, then at random */
    for (int64_t s = INT32_MIN; s < (int64_t)INT32_MIN + (1 << 20); s++) {
        TEST_ASSERT_EQUAL_HEX32(word24_ref((int32_t)s), hub_tdm_word24((int32_t)s));
    }
    for (int64_t s = (int64_t)INT32_MAX - (1 << 20); s <= INT32_MAX; s++) {
        TEST_ASSERT_EQUAL_HEX32(word24_ref((int32_t)s), hub_tdm_word24((int32_t)s));
    }
    for (int32_t s = -(1 << 20); s < (1 << 20); s++) {
        TEST_ASSERT_EQUAL_HEX32(word24_ref(s), hub_tdm_word24(s));
    }
    for (int k = 0; k < 2000000; k++) {
        const int32_t s = edgy();
        TEST_ASSERT_EQUAL_HEX32(word24_ref(s), hub_tdm_word24(s));
    }
}

static void test_add_sat_is_the_int64_form(void)
{
    for (int k = 0; k < 2000000; k++) {
        const int32_t a = edgy(), b = edgy();
        TEST_ASSERT_EQUAL_INT32(add_sat_ref(a, b), hub_tdm_add_sat(a, b));
    }
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, hub_tdm_add_sat(INT32_MAX, 1));
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, hub_tdm_add_sat(INT32_MIN, -1));
    TEST_ASSERT_EQUAL_INT32(-1, hub_tdm_add_sat(INT32_MAX, INT32_MIN));
}

static void test_s32_to_s16_both_paths_are_the_int64_form(void)
{
    static int32_t in[F * 16];
    static int16_t out[F * 16];
    for (int round = 0; round < 200; round++) {
        for (int k = 0; k < F * 16; k++) {
            in[k] = edgy();
        }
        /* one run (in_w == out_w): the raw taps' 16-channel copy and the stereo buses */
        hub_feed_s32_to_s16(in, 16, out, 16, F);
        for (int k = 0; k < F * 16; k++) {
            TEST_ASSERT_EQUAL_INT16(s16_ref(in[k]), out[k]);
        }
        hub_feed_s32_to_s16(in, 2, out, 2, F);
        for (int k = 0; k < F * 2; k++) {
            TEST_ASSERT_EQUAL_INT16(s16_ref(in[k]), out[k]);
        }
        /* strided: 12 phone feeds to the 4 of the 8-wide stream feed */
        memset(out, 0x5A, sizeof out);
        hub_feed_s32_to_s16(in, 12, out, 4, F);
        for (int i = 0; i < F; i++) {
            for (int c = 0; c < 4; c++) {
                TEST_ASSERT_EQUAL_INT16(s16_ref(in[i * 12 + c]), out[i * 4 + c]);
            }
        }
        TEST_ASSERT_EQUAL_HEX16(0x5A5A, (uint16_t)out[F * 4]); /* nothing written past n x out_w */
    }
}

/* Router-like TDM blocks: 24-bit samples, silent slots, full scale, and now and then sums that saturate. */
static void tdm_block(int32_t *bus0, int32_t *bus1, int n, int kind)
{
    for (int i = 0; i < n * S; i++) {
        int32_t a = (int32_t)(rnd() & 0xFFFFFF00u);
        int32_t b = (int32_t)(rnd() & 0xFFFFFF00u);
        if (kind == 1) { /* 32-bit samples straight from the router, any low bits */
            a = edgy();
            b = edgy();
        } else if (kind == 2 && (i % S) >= 2) { /* board B silent, as on the one-S31 kit */
            b = 0;
        }
        if (rnd() % 50u == 0) {
            a = (rnd() & 1u) ? INT32_MAX : INT32_MIN;
        }
        bus0[i] = a;
        bus1[i] = (i % S) < 2 || kind != 2 ? b : 0;
    }
}

static void test_pack_meter_is_pack_then_meter(void)
{
    static int32_t a0[F * S], a1[F * S], b0[F * S], b1[F * S];
    const int lengths[] = {F, 1, 7, F - 1};
    for (int mode = 0; mode < 4; mode++) { /* fold off/on x slot tag off/on (slot-tag 2026-10-27) */
        const bool fold = (mode & 1) != 0;
        const bool tag = (mode & 2) != 0;
        hub_tdm_meter_t ma, mb;
        hub_tdm_meter_reset(&ma);
        hub_tdm_meter_reset(&mb);
        for (int blk = 0; blk < 400; blk++) {
            const int n = lengths[blk % 4];
            tdm_block(a0, a1, n, blk % 3);
            memcpy(b0, a0, sizeof a0);
            memcpy(b1, a1, sizeof a1);
            hub_tdm_pack(a0, a1, (uint32_t)n, fold, tag);
            hub_tdm_meter_add(&ma, a0, a1, (uint32_t)n);
            hub_tdm_pack_meter(&mb, b0, b1, (uint32_t)n, fold, tag);
            TEST_ASSERT_EQUAL_MEMORY(a0, b0, sizeof a0);
            TEST_ASSERT_EQUAL_MEMORY(a1, b1, sizeof a1);
            TEST_ASSERT_EQUAL_MEMORY(&ma, &mb, sizeof ma);
        }
        TEST_ASSERT_TRUE(mb.frames > 0);
        TEST_ASSERT_TRUE(mb.peak[0][0] > 0);
    }
}

static void test_in_level_counts_in_the_block(void)
{
    TEST_ASSERT_EQUAL(HUB_COST_BLOCK, hub_cost_group_of(HUB_JOB_IN_LEVEL));
    TEST_ASSERT_EQUAL(HUB_COST_BLOCK, hub_cost_group_of(HUB_JOB_AFTER));
    TEST_ASSERT_EQUAL(HUB_COST_GROUPS, hub_cost_group_of(HUB_JOB_I2S_WRITE));
    TEST_ASSERT_EQUAL_STRING("in_level", hub_job_name(HUB_JOB_IN_LEVEL));
    /* the job timers' processing time leaves out only the wait */
    uint32_t us[HUB_JOB_COUNT] = {0};
    us[HUB_JOB_I2S_WRITE] = 1800;
    us[HUB_JOB_IN_LEVEL] = 40;
    us[HUB_JOB_AFTER] = 5;
    TEST_ASSERT_EQUAL_UINT32(45, hub_jobs_proc_us(us));
}

/* ------------------------------------------------------------------------- */
/* Host micro-benchmark (printed only)                                        */
/* ------------------------------------------------------------------------- */

static double now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e6 / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
#endif
}

static void old_pack_meter(hub_tdm_meter_t *m, int32_t *bus0, int32_t *bus1, uint32_t n)
{
    for (uint32_t i = 0; i < n * S; i++) {
        bus0[i] = word24_ref(bus0[i]);
        bus1[i] = word24_ref(bus1[i]);
    }
    hub_tdm_meter_add(m, bus0, bus1, n);
}

static void old_s16(const int32_t *in, int16_t *out, int k)
{
    for (int i = 0; i < k; i++) {
        out[i] = s16_ref(in[i]);
    }
}

static volatile int32_t s_sink;

static void test_block_cost_benchmark_printed(void)
{
    static int32_t b0[F * S], b1[F * S], in[F * 16];
    static int16_t out[F * 16];
    hub_tdm_meter_t m;
    hub_tdm_meter_reset(&m);
    tdm_block(b0, b1, F, 0);
    for (int k = 0; k < F * 16; k++) {
        in[k] = (int32_t)(rnd() & 0xFFFFFF00u);
    }
    const int reps = 4000;
    double best[4] = {1e30, 1e30, 1e30, 1e30};
    for (int t = 0; t < 5; t++) {
        double t0 = now_us();
        for (int r = 0; r < reps; r++) {
            old_pack_meter(&m, b0, b1, F);
        }
        double t1 = now_us();
        for (int r = 0; r < reps; r++) {
            hub_tdm_pack_meter(&m, b0, b1, F, false, true); /* as the show build: slot tags on */
        }
        double t2 = now_us();
        for (int r = 0; r < reps; r++) {
            old_s16(in, out, F * 16);
            s_sink += out[r % (F * 16)];
        }
        double t3 = now_us();
        for (int r = 0; r < reps; r++) {
            hub_feed_s32_to_s16(in, 16, out, 16, F);
            s_sink += out[r % (F * 16)];
        }
        double t4 = now_us();
        const double d[4] = {t1 - t0, t2 - t1, t3 - t2, t4 - t3};
        for (int i = 0; i < 4; i++) {
            if (d[i] / reps < best[i]) {
                best[i] = d[i] / reps;
            }
        }
    }
    printf("block-cost host benchmark (best of 5 x %d blocks, us a block): TDM pack + meter old %.2f new %.2f; "
           "16-channel narrowing old %.2f new %.2f\n",
           reps, best[0], best[1], best[2], best[3]);
}

void run_hub_block_cost_tests(void);

void run_hub_block_cost_tests(void)
{
    RUN_TEST(test_word24_is_the_int64_form);
    RUN_TEST(test_add_sat_is_the_int64_form);
    RUN_TEST(test_s32_to_s16_both_paths_are_the_int64_form);
    RUN_TEST(test_pack_meter_is_pack_then_meter);
    RUN_TEST(test_in_level_counts_in_the_block);
    RUN_TEST(test_block_cost_benchmark_printed);
}
