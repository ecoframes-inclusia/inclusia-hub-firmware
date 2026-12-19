/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * stereo (2026-10-29, ADR-0036 phase S1): rule 3 against a 64-bit reference (bit for bit, every format), the pair
 * check and its words, stereo maps (valid, invalid, ignored), the feeds of a stereo map against the same map without
 * the flag (bit for bit, meters included), the output pairs (left/right, mono feeds, overrides, crossfades, 4-slot
 * buses) and router_map_from_profile() for a profile without stereo. Run from run_router_tests() (test_router.c).
 */
#include "router.h"
#include "router_profile.h"
#include "unity.h"

#include <string.h>

#define FS  48000
#define BLK 240

/* ------------------------------------------------------------------------- */
/* Rule 3: (L + R) at -6 dB                                                   */
/* ------------------------------------------------------------------------- */

/* The reference: the exact sum in 64 bits, halved toward zero, written without C's division. */
static int64_t ref_half_toward_zero(int64_t sum)
{
    return sum >= 0 ? sum >> 1 : -((-sum) >> 1);
}

/* dsp_slot32_to_s16(): round half up, floor((x + 2^15) / 2^16), saturating; written with an arithmetic floor. */
static int64_t ref_floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b != 0 && a < 0) ? q - 1 : q;
}

static int16_t ref_s32_to_s16(int64_t x)
{
    int64_t v = ref_floor_div(x + 32768, 65536);
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static uint32_t s_lcg = 12345u;

static uint32_t rnd(void)
{
    s_lcg = s_lcg * 1664525u + 1013904223u;
    return s_lcg;
}

static void check_rule3_s16(int16_t l, int16_t r)
{
    TEST_ASSERT_EQUAL_INT16((int16_t)ref_half_toward_zero((int64_t)l + r), router_mono_s16(l, r));
    TEST_ASSERT_EQUAL_INT32((int32_t)(((int64_t)l + r) * 32768), router_mono_s16_to_s32(l, r));
}

static void check_rule3_s32(int32_t l, int32_t r)
{
    const int64_t m = ref_half_toward_zero((int64_t)l + r);
    TEST_ASSERT_EQUAL_INT32((int32_t)m, router_mono_s32(l, r));
    TEST_ASSERT_EQUAL_INT16(ref_s32_to_s16(m), router_mono_s32_to_s16(l, r));
}

static void test_rule3_documented_values(void)
{
    /* The examples of router.h "Stereo versions". */
    TEST_ASSERT_EQUAL_INT16(0, router_mono_s16(1, 0));
    TEST_ASSERT_EQUAL_INT16(0, router_mono_s16(-1, 0));
    TEST_ASSERT_EQUAL_INT16(1, router_mono_s16(3, 0));
    TEST_ASSERT_EQUAL_INT16(-1, router_mono_s16(-3, 0));
    TEST_ASSERT_EQUAL_INT16(32767, router_mono_s16(32767, 32767));
    TEST_ASSERT_EQUAL_INT16(-32768, router_mono_s16(-32768, -32768));
    TEST_ASSERT_EQUAL_INT16(1000, router_mono_s16(1000, 1000)); /* centred sound keeps its level */
    TEST_ASSERT_EQUAL_INT32(32768, router_mono_s16_to_s32(1, 0)); /* the half step kept */
    TEST_ASSERT_EQUAL_INT32(-32768, router_mono_s16_to_s32(-1, 0));
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, router_mono_s32(INT32_MAX, INT32_MAX));
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, router_mono_s32(INT32_MIN, INT32_MIN));
    TEST_ASSERT_EQUAL_INT32(0, router_mono_s32(1, 0));
    TEST_ASSERT_EQUAL_INT32(0, router_mono_s32(-1, 0));
    TEST_ASSERT_EQUAL_INT16(1, router_mono_s32_to_s16(65536, 0));  /* 0.5 LSB rounds up */
    TEST_ASSERT_EQUAL_INT16(0, router_mono_s32_to_s16(-65536, 0)); /* -0.5 LSB rounds up too */
    TEST_ASSERT_EQUAL_INT16(32767, router_mono_s32_to_s16(INT32_MAX, INT32_MAX)); /* saturates, never wraps */
}

static void test_rule3_bit_exact_against_reference(void)
{
    static const int16_t edge16[] = {0, 1, -1, 2, -2, 3, -3, 255, -256, 32766, 32767, -32767, -32768};
    const int n16 = (int)(sizeof edge16 / sizeof edge16[0]);
    for (int a = 0; a < n16; a++) {
        for (int b = 0; b < n16; b++) {
            check_rule3_s16(edge16[a], edge16[b]);
        }
    }
    static const int32_t edge32[] = {0, 1, -1, 3, -3, 127, -128, 256, -256, 32767, 65535, -65536, 0x7FFFFF00,
                                     (int32_t)0x80000000, INT32_MAX, INT32_MIN + 1};
    const int n32 = (int)(sizeof edge32 / sizeof edge32[0]);
    for (int a = 0; a < n32; a++) {
        for (int b = 0; b < n32; b++) {
            check_rule3_s32(edge32[a], edge32[b]);
        }
    }
    for (int i = 0; i < 200000; i++) {
        check_rule3_s16((int16_t)rnd(), (int16_t)rnd());
        check_rule3_s32((int32_t)rnd(), (int32_t)rnd());
    }
    /* 24-bit samples left-justified mix exactly: twice the mix is the sum, the half step in bit 7. */
    for (int i = 0; i < 100000; i++) {
        const int32_t l = (int32_t)(rnd() & 0xFFFFFF00u), r = (int32_t)(rnd() & 0xFFFFFF00u);
        TEST_ASSERT_EQUAL_INT64((int64_t)l + r, 2 * (int64_t)router_mono_s32(l, r));
        TEST_ASSERT_EQUAL_INT32(0, router_mono_s32(l, r) & 0x7F);
    }
}

static void test_rule3_block_every_format(void)
{
    int16_t l16[64], r16[2 * 64];
    int32_t l32[64], r32[2 * 64];
    for (int i = 0; i < 64; i++) {
        l16[i] = (int16_t)rnd();
        r16[2 * i] = (int16_t)rnd();
        r16[2 * i + 1] = 0x5555;
        l32[i] = (int32_t)rnd();
        r32[2 * i] = (int32_t)rnd();
        r32[2 * i + 1] = 0x5555;
    }
    int16_t y16[3 * 64];
    int32_t y32[3 * 64];
    router_mono_block(ROUTER_FMT_S16, ROUTER_FMT_S16, l16, 1, r16, 2, y16, 3, 64);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT16(router_mono_s16(l16[i], r16[2 * i]), y16[3 * i]);
    }
    router_mono_block(ROUTER_FMT_S16, ROUTER_FMT_S32, l16, 1, r16, 2, y32, 3, 64);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT32(router_mono_s16_to_s32(l16[i], r16[2 * i]), y32[3 * i]);
    }
    router_mono_block(ROUTER_FMT_S32, ROUTER_FMT_S32, l32, 1, r32, 2, y32, 3, 64);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(l32[i], r32[2 * i]), y32[3 * i]);
    }
    router_mono_block(ROUTER_FMT_S32, ROUTER_FMT_S16, l32, 1, r32, 2, y16, 3, 64);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT16(router_mono_s32_to_s16(l32[i], r32[2 * i]), y16[3 * i]);
    }
    /* In place: dst = l. */
    int32_t copy[64];
    memcpy(copy, l32, sizeof copy);
    router_mono_block(ROUTER_FMT_S32, ROUTER_FMT_S32, l32, 1, r32, 2, l32, 1, 64);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(copy[i], r32[2 * i]), l32[i]);
    }
}

/* The router's own mixes are rule 3, in every format pair. */
static void test_router_mix_is_rule3(void)
{
    static router_t r;
    for (int f = 0; f < 4; f++) {
        router_cfg_t cfg;
        router_default_cfg(&cfg, FS, 4);
        cfg.in_fmt = (f & 1) ? ROUTER_FMT_S32 : ROUTER_FMT_S16;
        cfg.out_fmt = (f & 2) ? ROUTER_FMT_S32 : ROUTER_FMT_S16;
        TEST_ASSERT_TRUE(router_init(&r, &cfg));
        router_map_t m;
        router_default_map(&m, 4);
        m.mix[0][0] = true;
        m.src[0][0] = 0;
        m.src2[0][0] = 1;
        TEST_ASSERT_TRUE(router_set_map(&r, &m));
        static int32_t in32[BLK * 4], b0_32[BLK * 2], b1_32[BLK * 2];
        static int16_t in16[BLK * 4], b0_16[BLK * 2], b1_16[BLK * 2];
        for (int i = 0; i < BLK * 4; i++) {
            in32[i] = (int32_t)rnd();
            in16[i] = (int16_t)rnd();
        }
        const void *in = (f & 1) ? (const void *)in32 : (const void *)in16;
        void *b0 = (f & 2) ? (void *)b0_32 : (void *)b0_16;
        void *b1 = (f & 2) ? (void *)b1_32 : (void *)b1_16;
        router_process(&r, in, BLK, b0, b1);
        for (int i = 0; i < BLK; i++) {
            switch (f) {
            case 0: TEST_ASSERT_EQUAL_INT16(router_mono_s16(in16[i * 4], in16[i * 4 + 1]), b0_16[i * 2]); break;
            case 1: TEST_ASSERT_EQUAL_INT16(router_mono_s32_to_s16(in32[i * 4], in32[i * 4 + 1]), b0_16[i * 2]); break;
            case 2: TEST_ASSERT_EQUAL_INT32(router_mono_s16_to_s32(in16[i * 4], in16[i * 4 + 1]), b0_32[i * 2]); break;
            default: TEST_ASSERT_EQUAL_INT32(router_mono_s32(in32[i * 4], in32[i * 4 + 1]), b0_32[i * 2]); break;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Pairs: the rule and its words                                              */
/* ------------------------------------------------------------------------- */

static void test_stereo_pair_check_and_reasons(void)
{
    char err[160];
    TEST_ASSERT_TRUE(router_stereo_pair_check(0, 1, 2, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("", err);
    TEST_ASSERT_TRUE(router_stereo_pair_check(14, 15, 16, NULL, 0));
    TEST_ASSERT_TRUE(router_stereo_pair_check(6, 7, 8, err, sizeof err));

    TEST_ASSERT_FALSE(router_stereo_pair_check(1, 2, 16, err, sizeof err)); /* an even-start pair */
    TEST_ASSERT_EQUAL_STRING("USB 2+3 is not a stereo pair: a pair starts on an odd USB channel (1+2, 3+4, ...).", err);
    TEST_ASSERT_FALSE(router_stereo_pair_check(0, 2, 16, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING(
        "USB 1+3 is not a stereo pair: the right channel is the one after the left (USB 1+2).", err);
    TEST_ASSERT_FALSE(router_stereo_pair_check(1, 0, 16, err, sizeof err)); /* swapped: L must be the odd one */
    TEST_ASSERT_FALSE(router_stereo_pair_check(8, 9, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("USB 9+10 is not on this card: it has 8 channels.", err);
    TEST_ASSERT_FALSE(router_stereo_pair_check(16, 17, 16, NULL, 0));
    TEST_ASSERT_FALSE(router_stereo_pair_check(ROUTER_SILENCE, 0, 16, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("a stereo version needs two USB channels, left and right.", err);
    char tiny[8];
    TEST_ASSERT_FALSE(router_stereo_pair_check(3, 4, 16, tiny, sizeof tiny)); /* cut, still terminated */
    TEST_ASSERT_EQUAL_STRING("USB 4+5", tiny);
}

static void init16(router_t *r, router_fmt_t in_fmt, router_fmt_t out_fmt, uint32_t xfade_ms, uint8_t bus_slots)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 16);
    cfg.in_fmt = in_fmt;
    cfg.out_fmt = out_fmt;
    cfg.xfade_ms = xfade_ms;
    cfg.phone_feeds = ROUTER_PHONE_FEEDS_ALL;
    cfg.bus_slots = bus_slots;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

static void set_phone(router_map_t *m, int i, int src, int src2, bool stereo)
{
    m->phone_on[i] = true;
    m->phone_src[i] = (int8_t)src;
    m->phone_mix[i] = src2 >= 0;
    m->phone_src2[i] = (int8_t)(src2 >= 0 ? src2 : 0);
    m->phone_stereo[i] = stereo;
}

static void test_stereo_map_validation(void)
{
    static router_t r;
    init16(&r, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, 0);
    router_map_t m;
    router_default_map(&m, 16);
    set_phone(&m, 0, 4, 5, true);
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));
    m.mix[1][0] = true; /* an output: the mix of USB 3+4, stereo */
    m.src[1][0] = 2;
    m.src2[1][0] = 3;
    m.stereo[1][0] = true;
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));

    router_map_t bad = m;
    bad.mix[1][0] = false; /* stereo without the mix */
    TEST_ASSERT_FALSE(router_map_valid(&r, &bad));
    TEST_ASSERT_FALSE(router_set_map(&r, &bad));
    bad = m;
    set_phone(&bad, 1, 5, 6, true); /* even-start pair, USB 6+7 */
    TEST_ASSERT_FALSE(router_map_valid(&r, &bad));
    TEST_ASSERT_FALSE(router_publish_map(&r, &bad));
    bad = m;
    set_phone(&bad, 1, 7, 6, true); /* swapped */
    TEST_ASSERT_FALSE(router_map_valid(&r, &bad));
    bad = m;
    set_phone(&bad, 1, 6, 8, true); /* not adjacent */
    TEST_ASSERT_FALSE(router_map_valid(&r, &bad));
    bad = m;
    bad.stereo[0][0] = true; /* stereo on a single channel */
    TEST_ASSERT_FALSE(router_map_valid(&r, &bad));

    /* Ignored where the feed plays something else: an override, a phone feed that is off. */
    router_map_t ign = m;
    ign.stereo[0][0] = true;
    static const int16_t tone[4] = {1, 2, 3, 4};
    ign.ovr[0][0].buf = tone;
    ign.ovr[0][0].len = 4;
    TEST_ASSERT_TRUE(router_map_valid(&r, &ign));
    ign.phone_on[2] = false;
    ign.phone_stereo[2] = true;
    ign.phone_src[2] = 3;
    TEST_ASSERT_TRUE(router_map_valid(&r, &ign));
    /* A 4-slot router checks bus slots 2-3 too; a stereo router ignores them. */
    ign.hi_on[0][1] = true;
    ign.hi_src[0][1] = 9;
    ign.hi_mix[0][1] = true;
    ign.hi_src2[0][1] = 10;
    ign.hi_stereo[0][1] = true;
    TEST_ASSERT_TRUE(router_map_valid(&r, &ign));
    static router_t t;
    init16(&t, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, ROUTER_TDM_SLOTS);
    TEST_ASSERT_FALSE(router_map_valid(&t, &ign));
    ign.hi_src[0][1] = 10;
    ign.hi_src2[0][1] = 11;
    TEST_ASSERT_TRUE(router_map_valid(&t, &ign));
}

/* ------------------------------------------------------------------------- */
/* Feeds and pairs                                                            */
/* ------------------------------------------------------------------------- */

#define WIDE_FEEDS ROUTER_FEEDS_ALL /* a 16-channel router with stereo buses and 12 phone feeds */

static int32_t s_in[BLK * 16];
static int32_t s_b0[BLK * ROUTER_TDM_SLOTS], s_b1[BLK * ROUTER_TDM_SLOTS], s_ph[BLK * ROUTER_PHONE_FEEDS_ALL];
static int32_t s_b0x[BLK * ROUTER_TDM_SLOTS], s_b1x[BLK * ROUTER_TDM_SLOTS], s_phx[BLK * ROUTER_PHONE_FEEDS_ALL];
static int32_t s_pairs[BLK * 2 * ROUTER_FEEDS_MAX];

/* Every channel loud with its own signal; channels listed in quiet[] all zeros. */
static void fill_in(uint32_t quiet_mask)
{
    for (int i = 0; i < BLK; i++) {
        for (int c = 0; c < 16; c++) {
            s_in[i * 16 + c] = (quiet_mask >> c) & 1u ? 0 : (int32_t)(rnd() & 0xFFFFFF00u);
        }
    }
}

static void stereo_map(router_map_t *m, bool stereo)
{
    router_default_map(m, 16);
    m->src[0][0] = 0; /* INT stereo on USB 1+2 */
    m->mix[0][0] = true;
    m->src2[0][0] = 1;
    m->stereo[0][0] = stereo;
    m->src[0][1] = 2; /* EL mono on USB 3 */
    m->src[1][0] = 3;
    m->src[1][1] = ROUTER_SILENCE;
    set_phone(m, 0, 4, 5, stereo); /* stream 5 stereo on USB 5+6 */
    set_phone(m, 1, 6, -1, false); /* stream 6 mono on USB 7 */
    set_phone(m, 2, 8, 9, false);  /* stream 7: USB 9+10 mixed, mono */
    set_phone(m, 3, 10, 11, stereo);
}

/* The feeds of a stereo map are bit for bit those of the same map without the flag, with or without pairs, meters
 * and flags included (rule 3 on every mono destination). */
static void test_stereo_feeds_are_the_mono_mix_bit_exact(void)
{
    static router_t a, b;
    init16(&a, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, 0);
    init16(&b, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, 0);
    router_map_t ma, mb;
    stereo_map(&ma, false);
    stereo_map(&mb, true);
    TEST_ASSERT_TRUE(router_set_map(&a, &ma));
    TEST_ASSERT_TRUE(router_set_map(&b, &mb));
    for (int blk = 0; blk < 40; blk++) {
        fill_in(blk % 3 == 0 ? 0x0F00u : 0u); /* some blocks with quiet channels (the shortcuts) */
        router_process_feeds(&a, s_in, BLK, s_b0, s_b1, s_ph);
        router_process_pairs(&b, s_in, BLK, s_b0x, s_b1x, s_phx, s_pairs);
        TEST_ASSERT_EQUAL_MEMORY(s_b0, s_b0x, BLK * 2 * sizeof(int32_t));
        TEST_ASSERT_EQUAL_MEMORY(s_b1, s_b1x, BLK * 2 * sizeof(int32_t));
        TEST_ASSERT_EQUAL_MEMORY(s_ph, s_phx, sizeof s_ph);
    }
    for (unsigned k = 0; k < WIDE_FEEDS; k++) {
        TEST_ASSERT_EQUAL_MEMORY(router_feed_meter(&a, k), router_feed_meter(&b, k), sizeof(dsp_meter_t));
        TEST_ASSERT_EQUAL(router_feed_silent(&a, k), router_feed_silent(&b, k));
        TEST_ASSERT_EQUAL(router_feed_clipping(&a, k), router_feed_clipping(&b, k));
    }
    TEST_ASSERT_EQUAL_UINT8(WIDE_FEEDS, router_feeds(&b));
    for (unsigned k = 0; k < WIDE_FEEDS + 2; k++) {
        TEST_ASSERT_FALSE(router_feed_stereo(&a, k));
        TEST_ASSERT_EQUAL(k == 0 || k == 4 || k == 7, router_feed_stereo(&b, k));
    }
}

static void test_pairs_left_right_and_mono_feeds(void)
{
    static router_t r;
    init16(&r, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, 0);
    router_map_t m;
    stereo_map(&m, true);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    fill_in(1u << 11); /* USB 12 quiet: stream 8's right side is zeros */
    router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
    const int W = 2 * WIDE_FEEDS;
    for (int i = 0; i < BLK; i++) {
        const int32_t *x = &s_in[i * 16], *p = &s_pairs[i * W];
        TEST_ASSERT_EQUAL_INT32(x[0], p[0]);                         /* feed 0 (INT): left = USB 1 */
        TEST_ASSERT_EQUAL_INT32(x[1], p[1]);                         /*               right = USB 2 */
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(x[0], x[1]), s_b0[i * 2]); /* and its bus slot the mix */
        TEST_ASSERT_EQUAL_INT32(x[2], p[2]);                         /* feed 1 (EL, mono): its samples twice */
        TEST_ASSERT_EQUAL_INT32(x[2], p[3]);
        TEST_ASSERT_EQUAL_INT32(0, p[6]);                            /* feed 3: silence */
        TEST_ASSERT_EQUAL_INT32(0, p[7]);
        TEST_ASSERT_EQUAL_INT32(x[4], p[8]);                         /* feed 4 = stream 5 stereo */
        TEST_ASSERT_EQUAL_INT32(x[5], p[9]);
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(x[4], x[5]), s_ph[i * ROUTER_PHONE_FEEDS_ALL]);
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(x[8], x[9]), p[12]); /* feed 6: a mono mix, twice */
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(x[8], x[9]), p[13]);
        TEST_ASSERT_EQUAL_INT32(x[10], p[14]);                       /* feed 7 stereo, right quiet */
        TEST_ASSERT_EQUAL_INT32(0, p[15]);
        TEST_ASSERT_EQUAL_INT32(0, p[W - 1]);                        /* phone feed 11: off */
        /* rule 3 from the pair gives the feed back */
        TEST_ASSERT_EQUAL_INT32(s_b0[i * 2], router_mono_s32(p[0], p[1]));
    }
    /* A skipped buffer: its feeds are zeros in the pairs. */
    router_process_pairs(&r, s_in, BLK, NULL, s_b1, s_ph, s_pairs);
    for (int i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT32(0, s_pairs[i * W + 0]);
        TEST_ASSERT_EQUAL_INT32(0, s_pairs[i * W + 1]);
        TEST_ASSERT_EQUAL_INT32(s_in[i * 16 + 4], s_pairs[i * W + 8]);
    }
}

static void test_pairs_formats(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 4);
    cfg.in_fmt = ROUTER_FMT_S16;
    cfg.out_fmt = ROUTER_FMT_S32;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_map_t m;
    router_default_map(&m, 4);
    m.mix[1][1] = true; /* bus 1 R: USB 3+4 stereo */
    m.src[1][1] = 2;
    m.src2[1][1] = 3;
    m.stereo[1][1] = true;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    TEST_ASSERT_EQUAL_UINT8(ROUTER_FEEDS, router_feeds(&r));
    static int16_t in[BLK * 4];
    static int32_t b0[BLK * 2], b1[BLK * 2], ph[BLK * ROUTER_PHONE_FEEDS], pairs[BLK * 2 * ROUTER_FEEDS];
    for (int i = 0; i < BLK * 4; i++) {
        in[i] = (int16_t)rnd();
    }
    router_process_pairs(&r, in, BLK, b0, b1, ph, pairs);
    for (int i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT32(dsp_s16_to_slot32(in[i * 4 + 2]), pairs[i * 2 * ROUTER_FEEDS + 6]);
        TEST_ASSERT_EQUAL_INT32(dsp_s16_to_slot32(in[i * 4 + 3]), pairs[i * 2 * ROUTER_FEEDS + 7]);
        TEST_ASSERT_EQUAL_INT32(router_mono_s16_to_s32(in[i * 4 + 2], in[i * 4 + 3]), b1[i * 2 + 1]);
        TEST_ASSERT_EQUAL_INT32(dsp_s16_to_slot32(in[i * 4]), pairs[i * 2 * ROUTER_FEEDS + 0]);
        TEST_ASSERT_EQUAL_INT32(dsp_s16_to_slot32(in[i * 4]), pairs[i * 2 * ROUTER_FEEDS + 1]);
    }

    /* s32 in, s16 out */
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S16;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in32[BLK * 4];
    static int16_t c0[BLK * 2], c1[BLK * 2], cph[BLK * ROUTER_PHONE_FEEDS], cp[BLK * 2 * ROUTER_FEEDS];
    for (int i = 0; i < BLK * 4; i++) {
        in32[i] = (int32_t)rnd();
    }
    router_process_pairs(&r, in32, BLK, c0, c1, cph, cp);
    for (int i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(in32[i * 4 + 2]), cp[i * 2 * ROUTER_FEEDS + 6]);
        TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(in32[i * 4 + 3]), cp[i * 2 * ROUTER_FEEDS + 7]);
        TEST_ASSERT_EQUAL_INT16(router_mono_s32_to_s16(in32[i * 4 + 2], in32[i * 4 + 3]), c1[i * 2 + 1]);
    }
}

static void test_pairs_override_plays_on_both_sides(void)
{
    static router_t r;
    init16(&r, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, 0);
    router_map_t m;
    stereo_map(&m, true);
    static int16_t tone[100];
    for (int i = 0; i < 100; i++) {
        tone[i] = (int16_t)(i * 300 - 15000);
    }
    m.phone_ovr[0].buf = tone; /* the routing test on stream 5 */
    m.phone_ovr[0].len = 100;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    TEST_ASSERT_FALSE(router_feed_stereo(&r, 4)); /* an override: no pair */
    fill_in(0);
    router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
    for (int i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT32(dsp_s16_to_slot32(tone[i % 100]), s_ph[i * ROUTER_PHONE_FEEDS_ALL]);
        TEST_ASSERT_EQUAL_INT32(s_ph[i * ROUTER_PHONE_FEEDS_ALL], s_pairs[i * 2 * WIDE_FEEDS + 8]);
        TEST_ASSERT_EQUAL_INT32(s_ph[i * ROUTER_PHONE_FEEDS_ALL], s_pairs[i * 2 * WIDE_FEEDS + 9]);
    }
}

/* Constant inputs: channel c = level[c] << 8. */
static void fill_const(const int32_t *level)
{
    for (int i = 0; i < BLK; i++) {
        for (int c = 0; c < 16; c++) {
            s_in[i * 16 + c] = level[c];
        }
    }
}

/* A handed-over map crossfades the pair with the feed's weights: from the old left/right to the new ones, and from a
 * mono feed (its samples on both sides) to a pair and back. A change of the stereo flag alone crossfades the pair and
 * leaves the feed's samples as they were. */
static void test_pairs_crossfade(void)
{
    static router_t r;
    init16(&r, ROUTER_FMT_S32, ROUTER_FMT_S32, 20, 0); /* 960 frames: 4 blocks */
    int32_t lvl[16];
    for (int c = 0; c < 16; c++) {
        lvl[c] = (c + 1) * 0x100000;
    }
    fill_const(lvl);
    router_map_t m;
    stereo_map(&m, true);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int W = 2 * WIDE_FEEDS;
    router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
    TEST_ASSERT_EQUAL_INT32(lvl[0], s_pairs[0]);

    /* INT moves to USB 3+4, stereo (EL to USB 1, mono). */
    m.src[0][0] = 2;
    m.src2[0][0] = 3;
    m.src[0][1] = 0;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    int32_t prev_l = lvl[0], prev_r = lvl[1];
    for (int blk = 0; blk < 4; blk++) {
        router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
        for (int i = 0; i < BLK; i++) {
            const int32_t l = s_pairs[i * W], rr = s_pairs[i * W + 1];
            TEST_ASSERT_TRUE(l >= prev_l && l <= lvl[2]); /* monotone from USB 1 to USB 3 */
            TEST_ASSERT_TRUE(rr >= prev_r && rr <= lvl[3]);
            prev_l = l;
            prev_r = rr;
            /* the feed fades from the old mix to the new one with the same weights */
            const int32_t want = s_b0[i * 2];
            TEST_ASSERT_INT32_WITHIN(2, want, router_mono_s32(l, rr));
        }
    }
    TEST_ASSERT_TRUE(router_settled(&r));
    TEST_ASSERT_EQUAL_INT32(lvl[2], s_pairs[(BLK - 1) * W]); /* the last frame of the fade: the new source */
    TEST_ASSERT_EQUAL_INT32(lvl[3], s_pairs[(BLK - 1) * W + 1]);
    /* after the fade: the new pair from the first frame */
    router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
    TEST_ASSERT_EQUAL_INT32(lvl[2], s_pairs[0]);

    /* The flag alone: the feed stays bit for bit, the pair fades from the mix (both sides) to left/right. */
    m.stereo[0][0] = false;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
    const int32_t mix = router_mono_s32(lvl[2], lvl[3]);
    TEST_ASSERT_EQUAL_INT32(mix, s_b0[0]);
    TEST_ASSERT_TRUE(s_pairs[0] > lvl[2] && s_pairs[0] < mix); /* leaving USB 3 for the mix */
    TEST_ASSERT_TRUE(s_pairs[1] < lvl[3] && s_pairs[1] > mix);
    for (int blk = 0; blk < 3; blk++) {
        router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
        TEST_ASSERT_EQUAL_INT32(mix, s_b0[(BLK - 1) * 2]);
    }
    TEST_ASSERT_EQUAL_INT32(mix, s_pairs[(BLK - 1) * W]);
    TEST_ASSERT_EQUAL_INT32(mix, s_pairs[(BLK - 1) * W + 1]);
    TEST_ASSERT_FALSE(router_feed_stereo(&r, 0));
    TEST_ASSERT_TRUE(router_settled(&r));
}

/* 4-slot buses: the pairs carry every feed, bus slots 2-3 after the phone feeds (router_slot_feed()). */
static void test_pairs_four_slot_buses(void)
{
    static router_t r;
    init16(&r, ROUTER_FMT_S32, ROUTER_FMT_S32, 0, ROUTER_TDM_SLOTS);
    TEST_ASSERT_EQUAL_UINT8(ROUTER_FEEDS_MAX, router_feeds(&r));
    router_map_t m;
    stereo_map(&m, false);
    m.hi_on[1][1] = true; /* bus 1 slot 3: USB 13+14 stereo */
    m.hi_src[1][1] = 12;
    m.hi_mix[1][1] = true;
    m.hi_src2[1][1] = 13;
    m.hi_stereo[1][1] = true;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int k = router_slot_feed(&r, 1, 3);
    TEST_ASSERT_EQUAL_INT(ROUTER_FEEDS_MAX - 1, k);
    TEST_ASSERT_TRUE(router_feed_stereo(&r, (unsigned)k));
    fill_in(0);
    router_process_pairs(&r, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
    const int W = 2 * ROUTER_FEEDS_MAX;
    for (int i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT32(s_in[i * 16 + 12], s_pairs[i * W + 2 * k]);
        TEST_ASSERT_EQUAL_INT32(s_in[i * 16 + 13], s_pairs[i * W + 2 * k + 1]);
        TEST_ASSERT_EQUAL_INT32(router_mono_s32(s_in[i * 16 + 12], s_in[i * 16 + 13]), s_b1[i * 4 + 3]);
    }
}

/* router_map_from_profile() without stereo in the profile: no stereo flag anywhere, the maps as before. */
static void test_profile_without_stereo_maps_mono(void)
{
    static show_profile_t p;
    memset(&p, 0, sizeof p);
    for (int i = 0; i < 4; i++) { /* the 8-channel layout: broadcast N plays USB 2N-1 + 2N mixed to mono */
        p.bcast[i].enabled = true;
        p.bcast[i].board = (char)('A' + i / 2);
        p.bcast[i].slot = (uint8_t)(i % 2);
        p.bcast[i].usb_channel = (uint8_t)(2 * i);
        p.bcast[i].mix = true;
        p.bcast[i].mix_with = (uint8_t)(2 * i + 1);
    }
    p.phone[0].enabled = true;
    p.phone[0].usb_channel = 8;
    p.phone[0].mix = true;
    p.phone[0].mix_with = 9;
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 16, &m));
    for (int b = 0; b < ROUTER_BUSES; b++) {
        for (int s = 0; s < ROUTER_SIDES; s++) {
            TEST_ASSERT_FALSE(m.stereo[b][s]);
            TEST_ASSERT_TRUE(m.mix[b][s]);
        }
    }
    TEST_ASSERT_TRUE(m.phone_on[0] && m.phone_mix[0]);
    for (int i = 0; i < ROUTER_PHONE_FEEDS_ALL; i++) {
        TEST_ASSERT_FALSE(m.phone_stereo[i]);
    }
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, 16, ROUTER_TDM_SLOTS, &m));
    TEST_ASSERT_FALSE(m.hi_stereo[0][0] || m.hi_stereo[0][1] || m.hi_stereo[1][0] || m.hi_stereo[1][1]);
}

void run_router_stereo_tests(void)
{
    RUN_TEST(test_rule3_documented_values);
    RUN_TEST(test_rule3_bit_exact_against_reference);
    RUN_TEST(test_rule3_block_every_format);
    RUN_TEST(test_router_mix_is_rule3);
    RUN_TEST(test_stereo_pair_check_and_reasons);
    RUN_TEST(test_stereo_map_validation);
    RUN_TEST(test_stereo_feeds_are_the_mono_mix_bit_exact);
    RUN_TEST(test_pairs_left_right_and_mono_feeds);
    RUN_TEST(test_pairs_formats);
    RUN_TEST(test_pairs_override_plays_on_both_sides);
    RUN_TEST(test_pairs_crossfade);
    RUN_TEST(test_pairs_four_slot_buses);
    RUN_TEST(test_profile_without_stereo_maps_mono);
}
