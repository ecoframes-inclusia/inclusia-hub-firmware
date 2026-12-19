/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router-mix (2026-09-26): mono mixes, crossfaded map changes, latest-wins hand-over, output meters,
 * router_map_from_profile. Run from run_router_tests() (test_router.c).
 */
#include "router.h"
#include "router_profile.h"
#include "unity.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#define FS        48000
#define XF_MS     20
#define XF_FRAMES 960 /* XF_MS at FS */

static void init_router(router_t *r, uint8_t nch, uint32_t xfade_ms, router_fmt_t in_fmt, router_fmt_t out_fmt)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, nch);
    cfg.xfade_ms = xfade_ms;
    cfg.in_fmt = in_fmt;
    cfg.out_fmt = out_fmt;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

/* Every frame: channel c = level[c]. */
static void fill_const_s16(int16_t *in, int nch, int frames, const int16_t *level)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < nch; c++) {
            in[i * nch + c] = level[c];
        }
    }
}

static int16_t tag(int c, int i)
{
    return (int16_t)(c * 1000 + i);
}

static void set_mix(router_map_t *m, int bus, int side, int a, int b)
{
    m->src[bus][side] = (int8_t)a;
    m->src2[bus][side] = (int8_t)b;
    m->mix[bus][side] = true;
}

/* ------------------------------------------------------------------------- */
/* Mixing                                                                     */
/* ------------------------------------------------------------------------- */

static void test_zero_filled_map_fields_mean_no_mix(void)
{
    static router_t r;
    init_router(&r, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    memset(&m, 0, sizeof m); /* how a caller written before router-mix builds a map */
    m.src[0][0] = 1;
    m.src[0][1] = 0;
    m.src[1][0] = 3;
    m.src[1][1] = 2;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in[4 * 8], b0[16], b1[16];
    for (int i = 0; i < 8; i++) {
        for (int c = 0; c < 4; c++) {
            in[i * 4 + c] = tag(c, i);
        }
    }
    router_process(&r, in, 8, b0, b1);
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL_INT16(tag(1, i), b0[2 * i]);
        TEST_ASSERT_EQUAL_INT16(tag(0, i), b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(tag(3, i), b1[2 * i]);
        TEST_ASSERT_EQUAL_INT16(tag(2, i), b1[2 * i + 1]);
    }
}

static void test_mix_s16_identical_channels_bit_exact(void)
{
    static router_t r;
    init_router(&r, 2, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    static const int16_t v[] = {0, 1, -1, 2, -2, 12345, -12345, 32767, -32768, 32766, -32767};
    enum { N = sizeof v / sizeof v[0] };
    int16_t in[2 * N], b0[2 * N];
    for (int i = 0; i < N; i++) {
        in[2 * i] = in[2 * i + 1] = v[i];
    }
    router_map_t m;
    router_default_map(&m, 2);
    set_mix(&m, 0, 0, 0, 1);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    router_process(&r, in, N, b0, NULL);
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_INT16(v[i], b0[2 * i]); /* centred sound keeps its exact level */
        TEST_ASSERT_EQUAL_INT16(v[i], b0[2 * i + 1]); /* R still plays ch1 alone */
    }
}

static void test_mix_s16_is_half_the_sum_rounded_toward_zero(void)
{
    static router_t r;
    init_router(&r, 2, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    static const int16_t a[] = {32767, -32768, 32767, 1, -1, 100, -3, 0, 20000, -20000};
    static const int16_t b[] = {32767, -32768, -32768, 2, -2, -300, 0, 0, 20000, -20000};
    static const int16_t y[] = {32767, -32768, 0, 1, -1, -100, -1, 0, 20000, -20000};
    enum { N = sizeof a / sizeof a[0] };
    int16_t in[2 * N], b0[2 * N];
    for (int i = 0; i < N; i++) {
        in[2 * i] = a[i];
        in[2 * i + 1] = b[i];
    }
    router_map_t m;
    router_default_map(&m, 2);
    set_mix(&m, 0, 1, 1, 0); /* on the R side, channels given in the other order */
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    router_process(&r, in, N, b0, NULL);
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_INT16(y[i], b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(a[i], b0[2 * i]);
    }
}

static void test_mix_formats(void)
{
    static router_t r;
    router_map_t m;

    /* s16 in -> 32-bit slots: nothing is rounded, the half LSB is kept. */
    init_router(&r, 2, 0, ROUTER_FMT_S16, ROUTER_FMT_S32);
    router_default_map(&m, 2);
    set_mix(&m, 0, 0, 0, 1);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in16[2 * 4] = {1, 2, 32767, 32767, -32768, -32768, 32767, -32768};
    int32_t o32[2 * 4];
    router_process(&r, in16, 4, o32, NULL);
    TEST_ASSERT_EQUAL_INT32(3 * 32768, o32[0]);
    TEST_ASSERT_EQUAL_INT32(32767 * 65536, o32[2]);
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, o32[4]);
    TEST_ASSERT_EQUAL_INT32(-32768, o32[6]);

    /* 32-bit in -> 32-bit out: (a + b) / 2 without overflow. */
    init_router(&r, 2, 0, ROUTER_FMT_S32, ROUTER_FMT_S32);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int32_t in32[2 * 4] = {INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN, 0x100, 0x201, INT32_MAX, INT32_MIN};
    router_process(&r, in32, 4, o32, NULL);
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, o32[0]);
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, o32[2]);
    TEST_ASSERT_EQUAL_INT32(0x180, o32[4]);
    TEST_ASSERT_EQUAL_INT32(0, o32[6]);

    /* 32-bit in -> s16 out: rounded half up and saturated, as a plain copy would be. */
    init_router(&r, 2, 0, ROUTER_FMT_S32, ROUTER_FMT_S16);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int32_t in32b[2 * 4] = {0x7FFFFF00, 0x7FFFFF00, 0x18000, 0x18000, -0x10000, -0x10000, INT32_MIN, INT32_MIN};
    int16_t o16[2 * 4];
    router_process(&r, in32b, 4, o16, NULL);
    TEST_ASSERT_EQUAL_INT16(32767, o16[0]);
    TEST_ASSERT_EQUAL_INT16(2, o16[2]);
    TEST_ASSERT_EQUAL_INT16(-1, o16[4]);
    TEST_ASSERT_EQUAL_INT16(-32768, o16[6]);
}

static void test_eight_channels_four_stereo_pairs(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 8);
    set_mix(&m, 0, 0, 0, 1); /* INT  = USB 1+2 */
    set_mix(&m, 0, 1, 2, 3); /* EL   = USB 3+4 */
    set_mix(&m, 1, 0, 4, 5); /* AD   = USB 5+6 */
    set_mix(&m, 1, 1, 6, 7); /* KIDS = USB 7+8 */
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int16_t in[8 * 300], b0[2 * 300], b1[2 * 300];
    for (int i = 0; i < 300; i++) {
        for (int c = 0; c < 8; c++) {
            in[i * 8 + c] = tag(c, i);
        }
    }
    router_process(&r, in, 300, b0, b1);
    for (int i = 0; i < 300; i++) {
        TEST_ASSERT_EQUAL_INT16(500 + i, b0[2 * i]);
        TEST_ASSERT_EQUAL_INT16(2500 + i, b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(4500 + i, b1[2 * i]);
        TEST_ASSERT_EQUAL_INT16(6500 + i, b1[2 * i + 1]);
    }
}

static void test_mix_validation(void)
{
    static router_t r;
    init_router(&r, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;

    router_default_map(&m, 4);
    set_mix(&m, 1, 1, 3, 0);
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));

    router_default_map(&m, 4);
    set_mix(&m, 0, 0, 2, 2); /* the same channel twice */
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));
    TEST_ASSERT_FALSE(router_set_map(&r, &m));
    TEST_ASSERT_FALSE(router_publish_map(&r, &m));
    TEST_ASSERT_FALSE(router_request_map(&r, &m));

    router_default_map(&m, 4);
    set_mix(&m, 0, 0, 1, 4); /* a channel the input does not have */
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));

    router_default_map(&m, 4);
    set_mix(&m, 0, 0, 1, -1);
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));

    router_default_map(&m, 4);
    set_mix(&m, 0, 0, ROUTER_SILENCE, 1); /* silence cannot be mixed */
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));

    router_default_map(&m, 4);
    set_mix(&m, 0, 0, 1, 9); /* an override plays instead, so the mix fields do not matter */
    static const int16_t beep[3] = {1, 2, 3};
    m.ovr[0][0] = (router_override_t){.buf = beep, .len = 3};
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));

    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_EQUAL_UINT32(0, cfg.xfade_ms);
    cfg.xfade_ms = ROUTER_XFADE_MS_MAX + 1;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
}

/* ------------------------------------------------------------------------- */
/* Hand-over                                                                  */
/* ------------------------------------------------------------------------- */

static void test_publish_latest_wins(void)
{
    static router_t r;
    init_router(&r, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    TEST_ASSERT_TRUE(router_settled(&r));
    router_map_t a, b;
    router_default_map(&a, 4);
    a.src[0][0] = 3;
    router_default_map(&b, 4);
    set_mix(&b, 0, 0, 2, 3);
    TEST_ASSERT_TRUE(router_publish_map(&r, &a));
    TEST_ASSERT_FALSE(router_settled(&r));
    TEST_ASSERT_TRUE(router_publish_map(&r, &b)); /* replaces a, which was never played */
    TEST_ASSERT_FALSE(router_request_map(&r, &a)); /* request keeps its rule: one waits already */
    const int16_t lvl[4] = {100, 200, 300, 500};
    int16_t in[4 * 4], b0[8], b1[8];
    fill_const_s16(in, 4, 4, lvl);
    router_process(&r, in, 4, b0, b1);
    TEST_ASSERT_TRUE(router_settled(&r));
    TEST_ASSERT_EQUAL_INT16(400, b0[0]);
    TEST_ASSERT_EQUAL_INT16(200, b0[1]);
    TEST_ASSERT_TRUE(router_request_map(&r, &a)); /* taken, so a request is accepted again */
    router_process(&r, in, 4, b0, b1);
    TEST_ASSERT_EQUAL_INT16(500, b0[0]);
}

static void test_set_map_is_immediate_and_cancels_a_crossfade(void)
{
    static router_t r;
    init_router(&r, 4, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    const int16_t lvl[4] = {10000, -10000, 1234, -4321};
    int16_t in[4 * 240], b0[2 * 240], b1[2 * 240];
    fill_const_s16(in, 4, 240, lvl);
    router_map_t m;
    router_default_map(&m, 4);
    m.src[0][0] = 1;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    router_process(&r, in, 240, b0, b1); /* a crossfade starts */
    TEST_ASSERT_FALSE(router_settled(&r));
    m.src[0][0] = 2;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    TEST_ASSERT_TRUE(router_settled(&r));
    router_process(&r, in, 240, b0, b1);
    for (int i = 0; i < 240; i++) {
        TEST_ASSERT_EQUAL_INT16(1234, b0[2 * i]);
    }
}

/* ------------------------------------------------------------------------- */
/* Crossfade                                                                  */
/* ------------------------------------------------------------------------- */

static void test_crossfade_is_a_linear_ramp(void)
{
    static router_t r;
    init_router(&r, 4, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    const int16_t lvl[4] = {10000, -10000, 1234, -4321};
    static int16_t in[4 * 240], b0[2 * 240], b1[2 * 240];
    fill_const_s16(in, 4, 240, lvl);
    router_process(&r, in, 240, b0, b1);
    TEST_ASSERT_EQUAL_INT16(10000, b0[0]);
    router_map_t m;
    router_default_map(&m, 4);
    m.src[0][0] = 1;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    int prev = 10000;
    for (int blk = 0; blk < 6; blk++) {
        router_process(&r, in, 240, b0, b1);
        for (int i = 0; i < 240; i++) {
            int j = blk * 240 + i; /* samples since the switch */
            int y = b0[2 * i];
            if (j + 1 < XF_FRAMES) {
                long want = lrint(10000.0 - 20000.0 * (j + 1) / XF_FRAMES);
                TEST_ASSERT_INT_WITHIN(1, want, y);
                TEST_ASSERT_TRUE(y <= prev);
            } else {
                TEST_ASSERT_EQUAL_INT16(-10000, y); /* the new source exactly, from the last fade sample on */
            }
            prev = y;
            TEST_ASSERT_EQUAL_INT16(-10000, b0[2 * i + 1]); /* unchanged outputs are never touched */
            TEST_ASSERT_EQUAL_INT16(1234, b1[2 * i]);
            TEST_ASSERT_EQUAL_INT16(-4321, b1[2 * i + 1]);
        }
        TEST_ASSERT_EQUAL(blk >= 3, router_settled(&r)); /* 960 frames = 4 blocks of 240 */
    }
}

static void test_crossfade_s32_endpoints_and_range(void)
{
    static router_t r;
    init_router(&r, 2, XF_MS, ROUTER_FMT_S32, ROUTER_FMT_S32);
    static int32_t in[2 * 480], b0[2 * 480];
    for (int i = 0; i < 480; i++) {
        in[2 * i] = INT32_MAX;
        in[2 * i + 1] = INT32_MIN;
    }
    router_map_t m;
    router_default_map(&m, 2);
    router_process(&r, in, 480, b0, NULL);
    m.src[0][0] = 1;
    m.src[0][1] = 0;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    int64_t prev_l = INT32_MAX, prev_r = INT32_MIN;
    for (int blk = 0; blk < 3; blk++) {
        router_process(&r, in, 480, b0, NULL);
        for (int i = 0; i < 480; i++) {
            TEST_ASSERT_TRUE(b0[2 * i] <= prev_l);
            TEST_ASSERT_TRUE(b0[2 * i + 1] >= prev_r);
            prev_l = b0[2 * i];
            prev_r = b0[2 * i + 1];
        }
        if (blk == 0) {
            TEST_ASSERT_INT64_WITHIN(1024, 0, b0[2 * 479]); /* half way: the two full-scale ends cancel */
        }
    }
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, b0[2 * 479]);
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, b0[2 * 479 + 1]);
}

static void test_crossfade_waits_for_a_map_published_during_it(void)
{
    static router_t r;
    init_router(&r, 4, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    const int16_t lvl[4] = {10000, -10000, 5000, 0};
    static int16_t in[4 * 240], b0[2 * 240], b1[2 * 240];
    fill_const_s16(in, 4, 240, lvl);
    router_map_t m;
    router_default_map(&m, 4);
    m.src[0][0] = 1;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    router_process(&r, in, 240, b0, b1); /* fade 0 -> 1 starts */
    m.src[0][0] = 2;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m)); /* waits until that fade ends */
    for (int blk = 1; blk < 4; blk++) {
        router_process(&r, in, 240, b0, b1);
        TEST_ASSERT_FALSE(router_settled(&r));
    }
    TEST_ASSERT_EQUAL_INT16(-10000, b0[2 * 239]); /* first fade done */
    router_process(&r, in, 240, b0, b1);          /* now the waiting map starts its own fade */
    TEST_ASSERT_INT_WITHIN(1, lrint(-10000.0 + 15000.0 / XF_FRAMES), b0[0]);
    for (int blk = 5; blk < 8; blk++) {
        router_process(&r, in, 240, b0, b1);
    }
    TEST_ASSERT_TRUE(router_settled(&r));
    TEST_ASSERT_EQUAL_INT16(5000, b0[2 * 239]);
}

static void counter_gen(void *ctx, int16_t *out, size_t frames)
{
    int16_t *next = ctx;
    for (size_t i = 0; i < frames; i++) {
        out[i] = (*next)++;
    }
}

static void test_crossfade_old_generator_runs_to_the_end_and_unchanged_loops_continue(void)
{
    static router_t r;
    init_router(&r, 4, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    static const int16_t announce[7] = {11, 22, 33, 44, 55, 66, 77};
    int16_t counter = 0;
    router_map_t a;
    router_default_map(&a, 4);
    a.ovr[0][1] = (router_override_t){.buf = announce, .len = 7};
    a.ovr[1][0] = (router_override_t){.gen = counter_gen, .gen_ctx = &counter};
    TEST_ASSERT_TRUE(router_set_map(&r, &a));
    static int16_t in[4 * 240], b0[2 * 240], b1[2 * 240];
    const int16_t lvl[4] = {0, 0, 0, 0};
    fill_const_s16(in, 4, 240, lvl);
    router_process(&r, in, 100, b0, b1);
    TEST_ASSERT_EQUAL_INT16(100, counter);

    router_map_t b = a;
    b.ovr[1][0] = (router_override_t){0}; /* the generator's output goes back to USB ch 2 (silent here) */
    TEST_ASSERT_TRUE(router_publish_map(&r, &b));
    int n = 100; /* samples of the announcement played so far */
    for (int blk = 0; blk < 6; blk++) {
        router_process(&r, in, 240, b0, b1);
        for (int i = 0; i < 240; i++, n++) {
            TEST_ASSERT_EQUAL_INT16(announce[n % 7], b0[2 * i + 1]); /* no restart, no fade */
        }
    }
    TEST_ASSERT_EQUAL_INT16(100 + XF_FRAMES, counter); /* called for the fade, then never again */
    TEST_ASSERT_EQUAL_INT16(0, b1[0]);
}

/*
 * The output never depends on how the stream is cut into blocks, fades and overrides included.
 * Each generator output has its own context (counter[0] on bus 1 L, counter[1] on bus 1 R), as the
 * router requires: during a crossfade the old and the new map may play different outputs at once.
 */
#define SEQ_FRAMES 3000
static void run_sequence(const int *blocks, int16_t *out0, int16_t *out1, int16_t counter[2])
{
    static router_t r;
    static int16_t in[4 * SEQ_FRAMES];
    static const int16_t announce[5] = {-7, 7, -77, 77, 0};
    init_router(&r, 4, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    for (int i = 0; i < SEQ_FRAMES; i++) {
        for (int c = 0; c < 4; c++) {
            in[i * 4 + c] = (int16_t)((i * 37 + c * 911) % 20000 - 10000);
        }
    }
    router_map_t m2, m3;
    router_default_map(&m2, 4);
    set_mix(&m2, 0, 0, 0, 1);
    m2.src[0][1] = 3;
    m2.ovr[1][0] = (router_override_t){.gen = counter_gen, .gen_ctx = &counter[0]};
    m3 = m2;
    m3.mix[0][0] = false;
    m3.src[0][0] = 1;
    set_mix(&m3, 0, 1, 2, 3);
    m3.ovr[1][0] = (router_override_t){.buf = announce, .len = 5};
    m3.ovr[1][1] = (router_override_t){.gen = counter_gen, .gen_ctx = &counter[1]};
    int pos = 0;
    for (int k = 0; blocks[k] > 0; k++) {
        if (pos == 480) {
            TEST_ASSERT_TRUE(router_publish_map(&r, &m2));
        }
        if (pos == 1920) {
            TEST_ASSERT_TRUE(router_publish_map(&r, &m3));
        }
        router_process(&r, in + pos * 4, (size_t)blocks[k], out0 + pos * 2, out1 + pos * 2);
        pos += blocks[k];
    }
    TEST_ASSERT_EQUAL_INT(SEQ_FRAMES, pos);
}

static void test_crossfade_independent_of_block_size(void)
{
    static const int even[] = {240, 240, 240, 240, 240, 240, 240, 240, 240, 240, 240, 240, 120, 0};
    static const int odd[] = {7, 233, 100, 140, 1000, 333, 107, 1080, 0};
    static int16_t a0[2 * SEQ_FRAMES], a1[2 * SEQ_FRAMES], c0[2 * SEQ_FRAMES], c1[2 * SEQ_FRAMES];
    int16_t ca[2] = {0, 0}, cc[2] = {0, 0};
    run_sequence(even, a0, a1, ca);
    run_sequence(odd, c0, c1, cc);
    TEST_ASSERT_EQUAL_INT16_ARRAY(a0, c0, 2 * SEQ_FRAMES);
    TEST_ASSERT_EQUAL_INT16_ARRAY(a1, c1, 2 * SEQ_FRAMES);
    TEST_ASSERT_EQUAL_INT16(1920 - 480 + XF_FRAMES, ca[0]); /* bus 1 L: from 480, then its fade-out */
    TEST_ASSERT_EQUAL_INT16(SEQ_FRAMES - 1920, ca[1]);      /* bus 1 R: from 1920 on */
    TEST_ASSERT_EQUAL_INT16_ARRAY(ca, cc, 2);
    TEST_ASSERT_NOT_EQUAL(a0[2 * 479], a0[2 * 481]); /* the maps did change something */
}

static void test_equal_mix_in_other_order_does_not_fade(void)
{
    static router_t r;
    init_router(&r, 4, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 4);
    set_mix(&m, 0, 0, 0, 1);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    set_mix(&m, 0, 0, 1, 0);
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    int16_t in[4 * 16], b0[32], b1[32];
    const int16_t lvl[4] = {1, 2, 3, 4};
    fill_const_s16(in, 4, 16, lvl);
    router_process(&r, in, 16, b0, b1);
    TEST_ASSERT_TRUE(router_settled(&r));
}

/* ------------------------------------------------------------------------- */
/* Output meters                                                              */
/* ------------------------------------------------------------------------- */

static void test_output_meters_follow_the_mix(void)
{
    static router_t r;
    init_router(&r, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 4);
    set_mix(&m, 0, 0, 0, 1); /* identical channels: the sine as it is */
    set_mix(&m, 0, 1, 0, 2); /* a channel and its inverse cancel: silence */
    m.src[1][0] = 3;
    m.src[1][1] = ROUTER_SILENCE;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int16_t in[4 * 480], b0[2 * 480], b1[2 * 480];
    for (int i = 0; i < 480; i++) {
        int16_t s = (int16_t)lrint(32767.0 * sin(6.283185307179586 * 1000.0 * i / FS));
        in[4 * i + 0] = s;
        in[4 * i + 1] = s;
        in[4 * i + 2] = (int16_t)-s;
        in[4 * i + 3] = (int16_t)lrint(3276.7 * sin(6.283185307179586 * 1000.0 * i / FS));
    }
    for (int blk = 0; blk < 500; blk++) { /* 5 s */
        router_process(&r, in, 480, b0, b1);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.02f, -3.01f, router_out_meter(&r, 0, 0)->rms_dbfs);
    TEST_ASSERT_FALSE(router_out_silent(&r, 0, 0));
    TEST_ASSERT_EQUAL_FLOAT(DSP_DBFS_FLOOR, router_out_meter(&r, 0, 1)->rms_dbfs);
    TEST_ASSERT_TRUE(router_out_silent(&r, 0, 1));
    TEST_ASSERT_FALSE(router_channel_silent(&r, 2)); /* its input is not silent, the mix is */
    TEST_ASSERT_FLOAT_WITHIN(0.02f, -23.01f, router_out_meter(&r, 1, 0)->rms_dbfs);
    TEST_ASSERT_TRUE(router_out_silent(&r, 1, 1));
    /* A full-scale sine touches 32767: those samples count as clips in and out alike (dsp.md). */
    TEST_ASSERT_TRUE(router_meter(&r, 0)->clips > 0);
    TEST_ASSERT_EQUAL_UINT32(router_meter(&r, 0)->clips, router_out_meter(&r, 0, 0)->clips);
    TEST_ASSERT_EQUAL_UINT32(0, router_out_meter(&r, 0, 1)->clips);
    TEST_ASSERT_NULL(router_out_meter(&r, 2, 0));
    TEST_ASSERT_NULL(router_out_meter(&r, 0, 2));
    TEST_ASSERT_FALSE(router_out_silent(&r, 2, 0));
}

static void test_output_meters_of_a_skipped_bus_stay_down(void)
{
    static router_t r;
    init_router(&r, 4, 0, ROUTER_FMT_S32, ROUTER_FMT_S32);
    static int32_t in[4 * 64], b0[2 * 64];
    for (int i = 0; i < 4 * 64; i++) {
        in[i] = (i % 2) ? 0x40000000 : -0x40000000;
    }
    router_process(&r, in, 64, b0, NULL);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, -6.02f, router_out_meter(&r, 0, 0)->peak_dbfs);
    TEST_ASSERT_EQUAL_FLOAT(DSP_DBFS_FLOOR, router_out_meter(&r, 1, 0)->peak_dbfs);
    TEST_ASSERT_EQUAL_FLOAT(DSP_DBFS_FLOOR, router_out_meter(&r, 1, 1)->rms_dbfs);
}

/* ------------------------------------------------------------------------- */
/* router_map_from_profile                                                    */
/* ------------------------------------------------------------------------- */

static void profile_layout(show_profile_t *p, uint8_t in_channels)
{
    memset(p, 0, sizeof *p);
    static const char board[SHOW_MAX_BROADCASTS] = {'A', 'A', 'B', 'B'};
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].enabled = true;
        p->bcast[i].board = board[i];
        p->bcast[i].slot = (uint8_t)(i % 2);
        p->bcast[i].usb_channel = (uint8_t)i;
    }
    p->input_channels = in_channels;
}

static void test_map_from_profile(void)
{
    static router_t r8;
    init_router(&r8, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    show_profile_t p;
    router_map_t m, want;

    profile_layout(&p, 4); /* the study's layout gives the default map */
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 4, &m));
    router_default_map(&want, 4);
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);

    profile_layout(&p, 8); /* INT on board B slot 1 from USB ch 8, EL off, KIDS on board A slot 0 */
    p.bcast[0].board = 'B';
    p.bcast[0].slot = 1;
    p.bcast[0].usb_channel = 7;
    p.bcast[1].enabled = false;
    p.bcast[3].board = 'A';
    p.bcast[3].slot = 0;
    p.bcast[3].usb_channel = 5;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_EQUAL_INT8(5, m.src[0][0]);
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[0][1]);
    TEST_ASSERT_EQUAL_INT8(2, m.src[1][0]);
    TEST_ASSERT_EQUAL_INT8(7, m.src[1][1]);
    TEST_ASSERT_TRUE(router_map_valid(&r8, &m));
    TEST_ASSERT_FALSE(m.mix[1][1]);
    TEST_ASSERT_NULL(m.ovr[1][1].buf);

    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m)); /* USB ch 8 and 6 do not exist with 4 */
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[1][1]);
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[0][0]);
    TEST_ASSERT_EQUAL_INT8(2, m.src[1][0]);

    profile_layout(&p, 2); /* 2-channel card: broadcasts 3 and 4 cannot be fed */
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 2, &m));
    router_default_map(&want, 2);
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);

    profile_layout(&p, 4);
    p.bcast[2].board = 'C';
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m));
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[1][0]);

    profile_layout(&p, 4);
    p.bcast[3].slot = 2;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m));
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[1][1]);

    profile_layout(&p, 4); /* two broadcasts on one output: the last one wins */
    p.bcast[1].slot = 0;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m));
    TEST_ASSERT_EQUAL_INT8(1, m.src[0][0]);
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[0][1]);
}

/* The layout of show_profile_default_ch(p, venue, 8): broadcast N plays USB 2N-1 + 2N mixed to mono
 * (router tests do not link show_profile, so it is built by hand). */
static void profile_pairs(show_profile_t *p)
{
    profile_layout(p, 8);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].usb_channel = (uint8_t)(2 * i);
        p->bcast[i].mix = true;
        p->bcast[i].mix_with = (uint8_t)(2 * i + 1);
    }
}

static void assert_mix(const router_map_t *m, int bus, int side, int a, int b)
{
    TEST_ASSERT_EQUAL_INT8(a, m->src[bus][side]);
    TEST_ASSERT_TRUE(m->mix[bus][side]);
    TEST_ASSERT_EQUAL_INT8(b, m->src2[bus][side]);
}

static void assert_silent(const router_map_t *m, int bus, int side)
{
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m->src[bus][side]);
    TEST_ASSERT_FALSE(m->mix[bus][side]);
    TEST_ASSERT_EQUAL_INT8(0, m->src2[bus][side]);
}

static void test_map_from_profile_mixes(void)
{
    static router_t r8, r4;
    init_router(&r8, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    init_router(&r4, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    show_profile_t p;
    router_map_t m, want;

    /* The 8-channel default gives the four stereo pairs of test_eight_channels_four_stereo_pairs... */
    profile_pairs(&p);
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    router_default_map(&want, 8);
    set_mix(&want, 0, 0, 0, 1);
    set_mix(&want, 0, 1, 2, 3);
    set_mix(&want, 1, 0, 4, 5);
    set_mix(&want, 1, 1, 6, 7);
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        TEST_ASSERT_EQUAL_INT(k, router_profile_broadcast_at(&p, 8, (unsigned)k / 2, (unsigned)k % 2));
    }
    /* ...and the router plays them: each output is (a + b) / 2 of its pair. */
    TEST_ASSERT_TRUE(router_set_map(&r8, &m));
    int16_t in[8 * 8], b0[2 * 8], b1[2 * 8];
    for (int i = 0; i < 8; i++) {
        for (int c = 0; c < 8; c++) {
            in[i * 8 + c] = tag(c, i);
        }
    }
    router_process(&r8, in, 8, b0, b1);
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL_INT16(500 + i, b0[2 * i]);
        TEST_ASSERT_EQUAL_INT16(2500 + i, b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(4500 + i, b1[2 * i]);
        TEST_ASSERT_EQUAL_INT16(6500 + i, b1[2 * i + 1]);
    }

    /* The same profile on a 4-channel card: AD (USB 5+6) and KIDS (USB 7+8) are left out. */
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m));
    assert_mix(&m, 0, 0, 0, 1);
    assert_mix(&m, 0, 1, 2, 3);
    assert_silent(&m, 1, 0);
    assert_silent(&m, 1, 1);
    TEST_ASSERT_TRUE(router_map_valid(&r4, &m));
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 4, 1, 0));

    /* One half of a mix missing: the broadcast is silent, never the other half alone. */
    profile_layout(&p, 4);
    p.bcast[3].mix = true;
    p.bcast[3].mix_with = 4; /* USB 4+5 */
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m));
    assert_silent(&m, 1, 1);
    TEST_ASSERT_EQUAL_INT8(2, m.src[1][0]);
    TEST_ASSERT_TRUE(router_map_valid(&r4, &m));
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 4, 1, 1));
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m)); /* an 8-channel card has USB 5 */
    assert_mix(&m, 1, 1, 3, 4);
    TEST_ASSERT_TRUE(router_map_valid(&r8, &m));
    TEST_ASSERT_EQUAL_INT(3, router_profile_broadcast_at(&p, 8, 1, 1));

    /* A mix of a channel with itself (show_profile_validate() refuses it): left out as well. */
    p.bcast[3].mix_with = 3;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &m));
    assert_silent(&m, 1, 1);
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 8, 1, 1));

    /* Without mix, mix_with means nothing, whatever it holds. */
    profile_layout(&p, 4);
    p.bcast[1].mix_with = 200;
    p.bcast[2].mix_with = 2;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 4, &m));
    router_default_map(&want, 4);
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);

    /* Two broadcasts on one output: the last one wins, with its own mix or without one. */
    profile_pairs(&p);
    p.bcast[3].board = 'A';
    p.bcast[3].slot = 1;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &m));
    assert_mix(&m, 0, 1, 6, 7);
    assert_silent(&m, 1, 1);
    TEST_ASSERT_EQUAL_INT(3, router_profile_broadcast_at(&p, 8, 0, 1));
    p.bcast[3].mix = false; /* KIDS mono from USB 7: EL's mix must not stay */
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_EQUAL_INT8(6, m.src[0][1]);
    TEST_ASSERT_FALSE(m.mix[0][1]);
    TEST_ASSERT_EQUAL_INT8(0, m.src2[0][1]);
    TEST_ASSERT_TRUE(router_map_valid(&r8, &m));
}

/* ------------------------------------------------------------------------- */
/* Control task vs audio task (also run under ThreadSanitizer, tests/host/tsan.txt) */
/* ------------------------------------------------------------------------- */

#define STRESS_BLOCKS 20000 /* audio blocks processed while the control thread publishes non-stop */
#define STRESS_LAST   2

typedef struct {
    router_t *r;
    atomic_bool stop;    /* audio thread -> control thread: publish the last map and finish */
    atomic_bool done;    /* control thread -> audio thread: the last map is published */
    atomic_bool started; /* control thread -> audio thread: maps are being published */
    long maps;        /* control thread only, read after the join */
} stress_t;

/* Map k: output o plays channel (k + o) % 4. */
static void rotated_map(router_map_t *m, int k)
{
    router_default_map(m, 4);
    for (int o = 0; o < ROUTER_OUTPUTS; o++) {
        m->src[o / ROUTER_SIDES][o % ROUTER_SIDES] = (int8_t)((k + o) % 4);
    }
}

static void *stress_control(void *arg)
{
    stress_t *s = arg;
    router_map_t m;
    for (long i = 0; !atomic_load(&s->stop); i++) {
        rotated_map(&m, (int)(i % 4));
        if (i % 3 == 0) {
            (void)router_request_map(s->r, &m); /* refused while one waits: fine */
        } else {
            (void)router_publish_map(s->r, &m);
        }
        if (i % 64 == 0) {
            (void)router_settled(s->r);
        }
        s->maps++;
        atomic_store(&s->started, true);
    }
    rotated_map(&m, STRESS_LAST);
    (void)router_publish_map(s->r, &m);
    atomic_store(&s->done, true);
    return NULL;
}

static void run_stress(uint32_t xfade_ms)
{
    static router_t r;
    init_router(&r, 4, xfade_ms, ROUTER_FMT_S16, ROUTER_FMT_S16);
    const int16_t lvl[4] = {1000, 2000, 3000, 4000};
    int16_t in[4 * 16], b0[32], b1[32];
    fill_const_s16(in, 4, 16, lvl);
    stress_t s = {.r = &r, .maps = 0};
    atomic_init(&s.stop, false);
    atomic_init(&s.started, false);
    atomic_init(&s.done, false);
    pthread_t t;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&t, NULL, stress_control, &s));
    unsigned torn = 0;
    for (long blocks = 0;; blocks++) {
        if (blocks >= STRESS_BLOCKS && atomic_load(&s.started)) { /* a slow thread start must not end it early */
            atomic_store(&s.stop, true);
        }
        bool done = atomic_load(&s.done); /* read before the block: a done writer's map is then taken */
        router_process(&r, in, 16, b0, b1);
        if (xfade_ms == 0) { /* every block plays exactly one map: all four outputs agree on k */
            int k = b0[0] / 1000 - 1;
            for (int i = 0; i < 16; i++) {
                const int16_t *o[ROUTER_OUTPUTS] = {&b0[2 * i], &b0[2 * i + 1], &b1[2 * i], &b1[2 * i + 1]};
                for (int q = 0; q < ROUTER_OUTPUTS; q++) {
                    torn += *o[q] != lvl[(k + q) % 4];
                }
            }
        }
        if (done && router_settled(&r)) {
            break;
        }
    }
    pthread_join(t, NULL);
    TEST_ASSERT_EQUAL_UINT(0, torn);
    TEST_ASSERT_TRUE(s.maps > 0);
    router_process(&r, in, 16, b0, b1);
    TEST_ASSERT_EQUAL_INT16(lvl[STRESS_LAST], b0[0]); /* the last published map is the one playing */
    TEST_ASSERT_EQUAL_INT16(lvl[(STRESS_LAST + 3) % 4], b1[1]);
}

static void test_threads_hard_switch_never_tears_a_map(void)
{
    run_stress(0);
}

static void test_threads_with_crossfades(void)
{
    run_stress(XF_MS);
}

void run_router_mix_tests(void);

void run_router_mix_tests(void)
{
    RUN_TEST(test_zero_filled_map_fields_mean_no_mix);
    RUN_TEST(test_mix_s16_identical_channels_bit_exact);
    RUN_TEST(test_mix_s16_is_half_the_sum_rounded_toward_zero);
    RUN_TEST(test_mix_formats);
    RUN_TEST(test_eight_channels_four_stereo_pairs);
    RUN_TEST(test_mix_validation);
    RUN_TEST(test_publish_latest_wins);
    RUN_TEST(test_set_map_is_immediate_and_cancels_a_crossfade);
    RUN_TEST(test_crossfade_is_a_linear_ramp);
    RUN_TEST(test_crossfade_s32_endpoints_and_range);
    RUN_TEST(test_crossfade_waits_for_a_map_published_during_it);
    RUN_TEST(test_crossfade_old_generator_runs_to_the_end_and_unchanged_loops_continue);
    RUN_TEST(test_crossfade_independent_of_block_size);
    RUN_TEST(test_equal_mix_in_other_order_does_not_fade);
    RUN_TEST(test_output_meters_follow_the_mix);
    RUN_TEST(test_output_meters_of_a_skipped_bus_stay_down);
    RUN_TEST(test_map_from_profile);
    RUN_TEST(test_map_from_profile_mixes);
    RUN_TEST(test_threads_hard_switch_never_tears_a_map);
    RUN_TEST(test_threads_with_crossfades);
}
