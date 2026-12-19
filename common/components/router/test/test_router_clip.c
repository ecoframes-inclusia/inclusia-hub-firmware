/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router-check (2026-09-26): held clip flags per input channel and per output.
 * Run from run_router_tests() (test_router.c).
 */
#include "router.h"
#include "unity.h"

#include <string.h>

#define FS  48000
#define BLK 240

static void init_clip_router(router_t *r, uint8_t nch, uint32_t hold_ms, uint32_t xfade_ms)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, nch);
    cfg.clip_hold_ms = hold_ms;
    cfg.xfade_ms = xfade_ms;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

/* Every frame: channel c = level[c]. */
static void fill_levels(int16_t *in, int nch, int frames, const int16_t *level)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < nch; c++) {
            in[i * nch + c] = level[c];
        }
    }
}

static void test_clip_flag_held_for_clip_hold_ms(void)
{
    static router_t r;
    init_clip_router(&r, 8, ROUTER_CLIP_HOLD_MS_DEFAULT, 0);
    int16_t in[BLK * 8], b0[BLK * 2], b1[BLK * 2];
    const int16_t quiet[8] = {100, 200, 300, 400, 500, 600, 700, 800};
    fill_levels(in, 8, BLK, quiet);
    in[17 * 8 + 5] = 32767; /* one sample at full scale on USB channel 6 */
    router_process(&r, in, BLK, b0, b1);
    for (unsigned c = 0; c < 8; c++) {
        TEST_ASSERT_EQUAL(c == 5, router_channel_clipping(&r, c));
    }
    TEST_ASSERT_EQUAL_UINT32(1, router_meter(&r, 5)->clips);

    fill_levels(in, 8, BLK, quiet);
    const int hold_blocks = FS * ROUTER_CLIP_HOLD_MS_DEFAULT / 1000 / BLK; /* 400 */
    for (int k = 1; k < hold_blocks; k++) {
        router_process(&r, in, BLK, b0, b1);
    }
    TEST_ASSERT_TRUE(router_channel_clipping(&r, 5)); /* 399 clean blocks: still within 2 s */
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_FALSE(router_channel_clipping(&r, 5)); /* 2 s after the clip */
    TEST_ASSERT_EQUAL_UINT32(1, router_meter(&r, 5)->clips); /* the count stays */
    TEST_ASSERT_FALSE(router_channel_clipping(&r, 8));     /* out of range */

    in[3 * 8 + 5] = -32768; /* a new clip lights it again */
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_channel_clipping(&r, 5));
}

static void test_clip_hold_zero_and_config_limits(void)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_EQUAL_UINT32(ROUTER_CLIP_HOLD_MS_DEFAULT, cfg.clip_hold_ms);
    TEST_ASSERT_EQUAL_UINT32(0, cfg.check_ms);

    static router_t r;
    memset(&cfg, 0, sizeof cfg); /* a config built before router-check: no hold, no check */
    cfg.sample_rate = FS;
    cfg.in_channels = 4;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    int16_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];
    const int16_t lvl[4] = {32767, 10, 10, 10};
    fill_levels(in, 4, BLK, lvl);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_channel_clipping(&r, 0));
    TEST_ASSERT_TRUE(router_out_clipping(&r, 0, 0));
    const int16_t clean[4] = {10, 10, 10, 10};
    fill_levels(in, 4, BLK, clean);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_FALSE(router_channel_clipping(&r, 0)); /* hold 0: only the block that clipped */
    TEST_ASSERT_FALSE(router_out_clipping(&r, 0, 0));

    router_default_cfg(&cfg, FS, 4);
    cfg.clip_hold_ms = ROUTER_CLIP_HOLD_MS_MAX + 1;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.clip_hold_ms = ROUTER_CLIP_HOLD_MS_MAX;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    cfg.check_ms = ROUTER_CHECK_MS_MIN - 1;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.check_ms = ROUTER_CHECK_MS_MAX + 1;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.check_ms = ROUTER_CHECK_MS_MIN;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
}

static void test_out_clip_follows_what_the_output_plays(void)
{
    static router_t r;
    init_clip_router(&r, 4, 0, 0);
    router_map_t m;
    router_default_map(&m, 4);
    m.mix[0][0] = true; /* board A slot 0: (ch0 + ch1) / 2 */
    m.src2[0][0] = 1;
    m.src[0][1] = 2;
    m.src[1][0] = 3;
    m.src[1][1] = ROUTER_SILENCE;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];

    const int16_t ch0_clips[4] = {32767, 0, 1000, 1000};
    fill_levels(in, 4, BLK, ch0_clips);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_EQUAL_INT16(16383, b0[0]);                 /* the mix itself stays below full scale ... */
    TEST_ASSERT_EQUAL_UINT32(0, router_out_meter(&r, 0, 0)->clips);
    TEST_ASSERT_TRUE(router_out_clipping(&r, 0, 0));       /* ... but carries a clipped channel */
    TEST_ASSERT_FALSE(router_out_clipping(&r, 0, 1));
    TEST_ASSERT_FALSE(router_out_clipping(&r, 1, 0));
    TEST_ASSERT_FALSE(router_out_clipping(&r, 1, 1));

    const int16_t ch1_ch2_clip[4] = {0, -32768, -32768, 1000}; /* the mix's second channel, and ch2 */
    fill_levels(in, 4, BLK, ch1_ch2_clip);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_out_clipping(&r, 0, 0));
    TEST_ASSERT_TRUE(router_out_clipping(&r, 0, 1));
    TEST_ASSERT_FALSE(router_out_clipping(&r, 1, 0));

    /* A routing-test tone at full scale lights its output only. */
    static const int16_t tone[4] = {32767, 0, -32767, 0};
    m.ovr[1][1].buf = tone;
    m.ovr[1][1].len = 4;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t clean[4] = {1000, 1000, 1000, 1000};
    fill_levels(in, 4, BLK, clean);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_out_clipping(&r, 1, 1));
    TEST_ASSERT_FALSE(router_out_clipping(&r, 0, 0));
    for (unsigned c = 0; c < 4; c++) {
        TEST_ASSERT_FALSE(router_channel_clipping(&r, c));
    }
    TEST_ASSERT_FALSE(router_out_clipping(&r, 2, 0)); /* out of range */
}

static void test_out_clip_counts_the_old_source_during_a_crossfade(void)
{
    static router_t r;
    init_clip_router(&r, 4, 0, 20); /* 20 ms = 960 frames = 4 blocks */
    int16_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];
    const int16_t lvl[4] = {32767, 0, 0, 0}; /* ch0 clips all the time */
    fill_levels(in, 4, BLK, lvl);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_out_clipping(&r, 0, 0)); /* default map: board A slot 0 plays ch0 */

    router_map_t m;
    router_default_map(&m, 4);
    m.src[0][0] = 1; /* fade board A slot 0 over to the quiet ch1 */
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    for (int k = 0; k < 4; k++) {
        router_process(&r, in, BLK, b0, b1);
        TEST_ASSERT_TRUE(router_out_clipping(&r, 0, 0)); /* the fading-out ch0 is still on air */
    }
    TEST_ASSERT_TRUE(router_settled(&r));
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_FALSE(router_out_clipping(&r, 0, 0)); /* ch0 still clips, but nobody plays it */
    TEST_ASSERT_TRUE(router_channel_clipping(&r, 0));
}

static void test_out_clip_of_a_skipped_bus_goes_off(void)
{
    static router_t r;
    init_clip_router(&r, 4, 20, 0); /* hold 960 frames */
    int16_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];
    const int16_t lvl[4] = {0, 0, 32767, 0};
    fill_levels(in, 4, BLK, lvl);
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_out_clipping(&r, 1, 0));
    for (int k = 0; k < 4; k++) {
        router_process(&r, in, BLK, b0, NULL); /* bus 1 not sent: nothing on air clips there */
    }
    TEST_ASSERT_FALSE(router_out_clipping(&r, 1, 0));
    TEST_ASSERT_TRUE(router_channel_clipping(&r, 2));
}

void run_router_clip_tests(void);

void run_router_clip_tests(void)
{
    RUN_TEST(test_clip_flag_held_for_clip_hold_ms);
    RUN_TEST(test_clip_hold_zero_and_config_limits);
    RUN_TEST(test_out_clip_follows_what_the_output_plays);
    RUN_TEST(test_out_clip_counts_the_old_source_during_a_crossfade);
    RUN_TEST(test_out_clip_of_a_skipped_bus_goes_off);
}
