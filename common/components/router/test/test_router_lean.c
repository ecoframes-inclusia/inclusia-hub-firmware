/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Lean mode (stall, 2026-10-08, ADR-0028 point 2): every sample as without it; meters, silence, clips and the
 * routing check on one block in ROUTER_LEAN_EVERY, with the silence holds and the check windows keeping their
 * times. Run from run_router_tests() (test_router.c).
 */
#include "router.h"
#include "unity.h"

#include <string.h>

#define FS    48000
#define BLK   240
#define CH    16
#define PH    ROUTER_PHONE_FEEDS_ALL

static void init16(router_t *r)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, CH);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = PH;
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT;
    cfg.check_ms = ROUTER_CHECK_MS_DEFAULT;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

static void map16(router_map_t *m, int shift)
{
    router_default_map(m, CH);
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        m->src[k / 2][k % 2] = (int8_t)((k + shift) % CH);
    }
    for (int i = 0; i < PH; i++) {
        m->phone_on[i] = true;
        m->phone_src[i] = (int8_t)((4 + i + shift) % CH);
    }
    m->mix[1][1] = true; /* one mix among them */
    m->src2[1][1] = (int8_t)((5 + shift) % CH);
}

static void fill(int32_t *in, int block, bool silent_ch0)
{
    for (int i = 0; i < BLK; i++) {
        for (int c = 0; c < CH; c++) {
            int32_t v = (int32_t)(((c + 1) * 4099 + (block * BLK + i) * 37) % 60000 - 30000) * 256 * 64;
            in[i * CH + c] = (silent_ch0 && c == 0) ? 0 : v;
        }
    }
}

/* Every sample of the buses and phone feeds is the same with and without lean mode, a crossfade included. */
static void test_lean_changes_no_sample(void)
{
    static router_t a, b;
    static int32_t in[BLK * CH], a0[BLK * 2], a1[BLK * 2], ap[BLK * PH], b0[BLK * 2], b1[BLK * 2], bp[BLK * PH];
    init16(&a);
    init16(&b);
    router_map_t m;
    map16(&m, 0);
    TEST_ASSERT_TRUE(router_set_map(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&b, &m));
    router_set_lean(&b, true);
    TEST_ASSERT_TRUE(router_lean(&b));
    for (int blk = 0; blk < 40; blk++) {
        if (blk == 10) { /* a route change: 20 ms crossfades in both */
            map16(&m, 3);
            TEST_ASSERT_TRUE(router_publish_map(&a, &m));
            TEST_ASSERT_TRUE(router_publish_map(&b, &m));
        }
        fill(in, blk, false);
        router_process_feeds(&a, in, BLK, a0, a1, ap);
        router_process_feeds(&b, in, BLK, b0, b1, bp);
        TEST_ASSERT_EQUAL_INT32_ARRAY(a0, b0, BLK * 2);
        TEST_ASSERT_EQUAL_INT32_ARRAY(a1, b1, BLK * 2);
        TEST_ASSERT_EQUAL_INT32_ARRAY(ap, bp, BLK * PH);
    }
}

/* Meters move on one block in four; silence comes after silence_hold_ms in both modes, within one lean span. */
static void test_lean_meters_and_silence_keep_time(void)
{
    static router_t a, b;
    static int32_t in[BLK * CH], o0[BLK * 2], o1[BLK * 2], op[BLK * PH];
    init16(&a);
    init16(&b);
    router_map_t m;
    map16(&m, 0);
    TEST_ASSERT_TRUE(router_set_map(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&b, &m));
    fill(in, 0, false);
    router_process_feeds(&b, in, BLK, o0, o1, op); /* a metered block with sound */
    const float loud = router_meter(&b, 0)->peak_dbfs;
    TEST_ASSERT_TRUE(loud > -40.0f);
    router_set_lean(&b, true);
    /* Channel 0 goes silent: the lean router's meter keeps the last metered block until its next metered one. */
    fill(in, 1, true);
    for (int k = 0; k < ROUTER_LEAN_EVERY - 1; k++) {
        router_process_feeds(&b, in, BLK, o0, o1, op);
        TEST_ASSERT_EQUAL_FLOAT(loud, router_meter(&b, 0)->peak_dbfs);
    }
    router_process_feeds(&b, in, BLK, o0, o1, op); /* the fourth: metered */
    TEST_ASSERT_TRUE(router_meter(&b, 0)->peak_dbfs < -100.0f);
    /* Silence after the default 5 s hold, in both: count the blocks until each says silent. */
    int na = -1, nb = -1;
    for (int blk = 0; blk < 1200 && (na < 0 || nb < 0); blk++) {
        router_process_feeds(&a, in, BLK, o0, o1, op);
        router_process_feeds(&b, in, BLK, o0, o1, op);
        if (na < 0 && router_channel_silent(&a, 0)) {
            na = blk;
        }
        if (nb < 0 && router_channel_silent(&b, 0)) {
            nb = blk;
        }
    }
    TEST_ASSERT_TRUE(na > 900); /* 5 s = 1000 blocks */
    TEST_ASSERT_INT_WITHIN(ROUTER_LEAN_EVERY + 1, na, nb);
    TEST_ASSERT_FALSE(router_channel_silent(&b, 1));
}

/* The routing check's windows close every check_ms in lean mode too, from a quarter of the frames. */
static void test_lean_check_windows_keep_time(void)
{
    static router_t a, b;
    static int32_t in[BLK * CH], o0[BLK * 2], o1[BLK * 2], op[BLK * PH];
    init16(&a);
    init16(&b);
    router_map_t m;
    map16(&m, 0);
    TEST_ASSERT_TRUE(router_set_map(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&b, &m));
    router_set_lean(&b, true);
    int wa = 0, wb = 0;
    router_check_window_t w;
    uint32_t fa = 0, fb = 0;
    for (int blk = 0; blk < 600; blk++) { /* 3 s */
        fill(in, blk, false);
        router_process_feeds(&a, in, BLK, o0, o1, op);
        router_process_feeds(&b, in, BLK, o0, o1, op);
        if (router_take_check_window(&a, &w)) {
            wa++;
            fa = w.frames;
        }
        if (router_take_check_window(&b, &w)) {
            wb++;
            fb = w.frames;
        }
    }
    TEST_ASSERT_EQUAL_INT(3, wa);
    TEST_ASSERT_EQUAL_INT(3, wb);
    TEST_ASSERT_UINT32_WITHIN(fa / 10 + 2, fa / ROUTER_LEAN_EVERY, fb);
}

/* Back from lean: the next block is metered and counts the skipped ones. */
static void test_lean_off_meters_the_next_block(void)
{
    static router_t r;
    static int32_t in[BLK * CH], o0[BLK * 2], o1[BLK * 2], op[BLK * PH];
    init16(&r);
    router_map_t m;
    map16(&m, 0);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    router_set_lean(&r, true);
    fill(in, 0, false);
    router_process_feeds(&r, in, BLK, o0, o1, op); /* skipped */
    TEST_ASSERT_TRUE(router_meter(&r, 0)->peak_dbfs < -100.0f);
    router_set_lean(&r, false);
    TEST_ASSERT_FALSE(router_lean(&r));
    router_process_feeds(&r, in, BLK, o0, o1, op);
    TEST_ASSERT_TRUE(router_meter(&r, 0)->peak_dbfs > -40.0f);
}

void run_router_lean_tests(void);

void run_router_lean_tests(void)
{
    RUN_TEST(test_lean_changes_no_sample);
    RUN_TEST(test_lean_meters_and_silence_keep_time);
    RUN_TEST(test_lean_check_windows_keep_time);
    RUN_TEST(test_lean_off_meters_the_next_block);
}
