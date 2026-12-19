/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router.h"
#include "unity.h"

#include <math.h>
#include <string.h>

#define FS 48000

/* Input sample for channel c, frame i: easy to recognise after routing. */
static int16_t tag(int c, int i)
{
    return (int16_t)(c * 1000 + i);
}

static void fill_tagged_s16(int16_t *in, int nch, int frames)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < nch; c++) {
            in[i * nch + c] = tag(c, i);
        }
    }
}

static void test_default_map_four_channels(void)
{
    router_cfg_t cfg;
    router_t r;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    int16_t in[4 * 16], b0[2 * 16], b1[2 * 16];
    fill_tagged_s16(in, 4, 16);
    router_process(&r, in, 16, b0, b1);
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_INT16(tag(0, i), b0[2 * i]);     /* S31 #1 L = INT */
        TEST_ASSERT_EQUAL_INT16(tag(1, i), b0[2 * i + 1]); /* S31 #1 R = EL */
        TEST_ASSERT_EQUAL_INT16(tag(2, i), b1[2 * i]);     /* S31 #2 L = AD */
        TEST_ASSERT_EQUAL_INT16(tag(3, i), b1[2 * i + 1]); /* S31 #2 R = KIDS */
    }
}

static void test_two_channel_input_leaves_bus1_silent(void)
{
    router_cfg_t cfg;
    router_t r;
    router_default_cfg(&cfg, FS, 2);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    int16_t in[2 * 8], b0[2 * 8], b1[2 * 8];
    fill_tagged_s16(in, 2, 8);
    memset(b1, 0x55, sizeof b1);
    router_process(&r, in, 8, b0, b1);
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_INT16(0, b1[i]);
    }
    TEST_ASSERT_EQUAL_INT16(tag(1, 7), b0[15]);
}

static void test_custom_map_swap_and_silence_eight_channels(void)
{
    router_cfg_t cfg;
    router_t r;
    router_default_cfg(&cfg, FS, 8);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_map_t m;
    router_default_map(&m, 8);
    m.src[0][0] = 7;
    m.src[0][1] = 5;
    m.src[1][0] = ROUTER_SILENCE;
    m.src[1][1] = 0;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in[8 * 10], b0[20], b1[20];
    fill_tagged_s16(in, 8, 10);
    router_process(&r, in, 10, b0, b1);
    for (int i = 0; i < 10; i++) {
        TEST_ASSERT_EQUAL_INT16(tag(7, i), b0[2 * i]);
        TEST_ASSERT_EQUAL_INT16(tag(5, i), b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(0, b1[2 * i]);
        TEST_ASSERT_EQUAL_INT16(tag(0, i), b1[2 * i + 1]);
    }
    m.src[0][0] = 8; /* out of range */
    TEST_ASSERT_FALSE(router_set_map(&r, &m));
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));
}

static void test_format_conversions(void)
{
    router_cfg_t cfg;
    router_t r;
    /* s16 in -> 32-bit slots out */
    router_default_cfg(&cfg, FS, 4);
    cfg.out_fmt = ROUTER_FMT_S32;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    int16_t in16[4 * 4];
    int32_t o32a[8], o32b[8];
    fill_tagged_s16(in16, 4, 4);
    in16[0] = -1234;
    router_process(&r, in16, 4, o32a, o32b);
    TEST_ASSERT_EQUAL_INT32(-1234 * 65536, o32a[0]);
    TEST_ASSERT_EQUAL_INT32(tag(3, 3) * 65536, o32b[7]);

    /* 32-bit in -> s16 out (rounded) and 32-bit in -> 32-bit out (bit exact) */
    int32_t in32[4 * 4];
    for (int i = 0; i < 16; i++) {
        in32[i] = (int32_t)((i + 1) * 65536 + 0x7F00);
    }
    router_default_cfg(&cfg, FS, 4);
    cfg.in_fmt = ROUTER_FMT_S32;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    int16_t o16a[8], o16b[8];
    router_process(&r, in32, 4, o16a, o16b);
    TEST_ASSERT_EQUAL_INT16(1, o16a[0]);  /* 0x17F00 rounds down to 1 */
    TEST_ASSERT_EQUAL_INT16(16, o16b[7]);

    cfg.out_fmt = ROUTER_FMT_S32;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_process(&r, in32, 4, o32a, o32b);
    TEST_ASSERT_EQUAL_INT32(in32[1], o32a[1]);
    TEST_ASSERT_EQUAL_INT32(in32[14], o32b[6]);
}

static void counter_gen(void *ctx, int16_t *out, size_t frames)
{
    int16_t *next = ctx;
    for (size_t i = 0; i < frames; i++) {
        out[i] = (*next)++;
    }
}

static void test_override_buffer_and_generator(void)
{
    router_cfg_t cfg;
    router_t r;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    static const int16_t announce[5] = {11, 22, 33, 44, 55};
    int16_t counter = 100;
    router_map_t m;
    router_default_map(&m, 4);
    m.ovr[0][1] = (router_override_t){.buf = announce, .len = 5};
    m.ovr[1][0] = (router_override_t){.gen = counter_gen, .gen_ctx = &counter};
    TEST_ASSERT_TRUE(router_set_map(&r, &m));

    static int16_t in[4 * 600], b0[2 * 607], b1[2 * 607];
    fill_tagged_s16(in, 4, 600);
    router_process(&r, in, 7, b0, b1);
    router_process(&r, in, 600, b0 + 14, b1 + 14); /* continues the loop / generator across blocks */
    for (int i = 0; i < 607; i++) {
        TEST_ASSERT_EQUAL_INT16(announce[i % 5], b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(100 + i, b1[2 * i]); /* generator chunked through scratch (256) */
    }
    TEST_ASSERT_EQUAL_INT16(tag(0, 3), b0[2 * 3]);    /* untouched side still routed */
    TEST_ASSERT_EQUAL_INT16(tag(3, 3), b1[2 * 3 + 1]);
}

static void test_request_map_applied_next_block(void)
{
    router_cfg_t cfg;
    router_t r;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_map_t m;
    router_default_map(&m, 4);
    m.src[0][0] = 3;
    TEST_ASSERT_TRUE(router_request_map(&r, &m));
    TEST_ASSERT_FALSE(router_request_map(&r, &m)); /* previous request not yet applied */
    int16_t in[16], b0[8], b1[8];
    fill_tagged_s16(in, 4, 4);
    router_process(&r, in, 4, b0, b1);
    TEST_ASSERT_EQUAL_INT16(tag(3, 0), b0[0]);
    TEST_ASSERT_TRUE(router_request_map(&r, &m)); /* applied, so a new request is accepted */
}

static void test_meters_and_silence_per_channel(void)
{
    router_cfg_t cfg;
    router_t r;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    static int16_t in[4 * 480], b0[2 * 480], b1[2 * 480];
    for (int i = 0; i < 480; i++) {
        in[4 * i + 0] = (int16_t)lrint(32767.0 * sin(6.283185307179586 * 1000.0 * i / FS));
        in[4 * i + 1] = (int16_t)lrint(3276.7 * sin(6.283185307179586 * 1000.0 * i / FS));
        in[4 * i + 2] = (int16_t)(i % 2 ? 3 : -3); /* ~ -80 dBFS: counts as silence */
        in[4 * i + 3] = 0;
    }
    for (int blk = 0; blk < 500; blk++) { /* 5 s */
        router_process(&r, in, 480, b0, b1);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.02f, -3.01f, router_meter(&r, 0)->rms_dbfs);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, -23.01f, router_meter(&r, 1)->rms_dbfs);
    TEST_ASSERT_FALSE(router_channel_silent(&r, 0));
    TEST_ASSERT_FALSE(router_channel_silent(&r, 1));
    TEST_ASSERT_TRUE(router_channel_silent(&r, 2));
    TEST_ASSERT_TRUE(router_channel_silent(&r, 3));
    TEST_ASSERT_EQUAL_FLOAT(DSP_DBFS_FLOOR, router_meter(&r, 3)->rms_dbfs);
    TEST_ASSERT_NULL(router_meter(&r, 4));
}

void run_router_mix_tests(void);   /* test_router_mix.c */
void run_router_clip_tests(void);  /* test_router_clip.c */
void run_router_check_tests(void); /* test_router_check.c */
void run_router_phone_tests(void); /* test_router_phone.c */
void run_router_wide_tests(void);  /* test_router_wide.c */
void run_router_lean_tests(void);  /* test_router_lean.c */
void run_router_quiet_tests(void); /* test_router_quiet.c */
void run_router_tdm_tests(void);   /* test_router_tdm.c */
void run_router_stereo_tests(void); /* test_router_stereo.c */
void run_router_stereo_phones_tests(void); /* test_router_stereo_phones.c */

void run_router_tests(void)
{
    RUN_TEST(test_default_map_four_channels);
    RUN_TEST(test_two_channel_input_leaves_bus1_silent);
    RUN_TEST(test_custom_map_swap_and_silence_eight_channels);
    RUN_TEST(test_format_conversions);
    RUN_TEST(test_override_buffer_and_generator);
    RUN_TEST(test_request_map_applied_next_block);
    RUN_TEST(test_meters_and_silence_per_channel);
    run_router_mix_tests();
    run_router_clip_tests();
    run_router_check_tests();
    run_router_phone_tests();
    run_router_wide_tests();
    run_router_lean_tests();
    run_router_quiet_tests();
    run_router_tdm_tests();
    run_router_stereo_tests();
    run_router_stereo_phones_tests();
}
