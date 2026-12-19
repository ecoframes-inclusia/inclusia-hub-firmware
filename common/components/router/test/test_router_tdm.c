/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * 4-slot TDM buses (s31tdm, 2026-10-24; our layout Option A: each S31 sends 4 languages, so each bus carries
 * 4 slots): router_cfg_t.bus_slots, map.hi_* for slots 2 and 3, their feeds after the phone feeds
 * (router_slot_feed()), and router_map_from_profile_slots(): board A/B slot 0..3 -> bus 0/1 slot 0..3. A router with
 * stereo buses ignores every hi_* field and renders exactly as before. Run from run_router_tests() (test_router.c).
 */
#include "router.h"
#include "router_profile.h"
#include "unity.h"

#include <string.h>

#define FS   48000
#define N    16
#define PH12 ROUTER_PHONE_FEEDS_ALL
#define T    ROUTER_TDM_SLOTS
#define F    240

static void init_tdm(router_t *r, uint8_t bus_slots, uint8_t phone_feeds, uint32_t xfade_ms)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, N);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = phone_feeds;
    cfg.xfade_ms = xfade_ms;
    cfg.bus_slots = bus_slots;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

/* A 24-bit sample MSB-justified (low byte 0), unique per channel and frame. */
static int32_t s24(int c, int i)
{
    int32_t v = (int32_t)((c + 1) * 65536 + i * 7 + 3);
    if ((c + i) % 2) {
        v = -v;
    }
    return v * 256;
}

static void fill24(int32_t *in, int frames)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < N; c++) {
            in[i * N + c] = s24(c, i);
        }
    }
}

/* The dev kit's 8-channel test with 4-slot buses: bus 0 slots 0..3 = USB 1..4, bus 1 slots 0..3 = USB 5..8, phone
 * feeds 0..7 = USB 9..16. */
static void eight_slots_map(router_map_t *m)
{
    router_default_map(m, N);
    for (int b = 0; b < ROUTER_BUSES; b++) {
        for (int s = 0; s < ROUTER_SIDES; s++) {
            m->src[b][s] = (int8_t)(b * T + s);
        }
        for (int j = 0; j < ROUTER_HI_SLOTS; j++) {
            m->hi_on[b][j] = true;
            m->hi_src[b][j] = (int8_t)(b * T + ROUTER_SIDES + j);
        }
    }
    for (int i = 0; i < 8; i++) {
        m->phone_on[i] = true;
        m->phone_src[i] = (int8_t)(8 + i);
    }
}

static void test_tdm_config_and_feed_numbers(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, N);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.bus_slots); /* the old default: stereo buses */
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    TEST_ASSERT_EQUAL_UINT8(ROUTER_SIDES, router_bus_slots(&r));
    TEST_ASSERT_EQUAL_INT(-1, router_slot_feed(&r, 0, 2));
    TEST_ASSERT_EQUAL_INT(3, router_slot_feed(&r, 1, 1));
    TEST_ASSERT_NULL(router_feed_meter(&r, ROUTER_FEEDS));
    cfg.bus_slots = 3;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.bus_slots = 8;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.bus_slots = ROUTER_SIDES;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    TEST_ASSERT_EQUAL_UINT8(ROUTER_SIDES, router_bus_slots(&r));

    init_tdm(&r, T, PH12, 0); /* the wide path's 12 phone feeds: slots 2-3 are feeds 16..19 */
    TEST_ASSERT_EQUAL_UINT8(T, router_bus_slots(&r));
    TEST_ASSERT_EQUAL_INT(0, router_slot_feed(&r, 0, 0));
    TEST_ASSERT_EQUAL_INT(1, router_slot_feed(&r, 0, 1));
    TEST_ASSERT_EQUAL_INT(16, router_slot_feed(&r, 0, 2));
    TEST_ASSERT_EQUAL_INT(17, router_slot_feed(&r, 0, 3));
    TEST_ASSERT_EQUAL_INT(2, router_slot_feed(&r, 1, 0));
    TEST_ASSERT_EQUAL_INT(18, router_slot_feed(&r, 1, 2));
    TEST_ASSERT_EQUAL_INT(19, router_slot_feed(&r, 1, 3));
    TEST_ASSERT_EQUAL_INT(-1, router_slot_feed(&r, 0, 4));
    TEST_ASSERT_EQUAL_INT(-1, router_slot_feed(&r, 2, 0));
    TEST_ASSERT_NOT_NULL(router_feed_meter(&r, ROUTER_FEEDS_MAX - 1));
    TEST_ASSERT_NULL(router_feed_meter(&r, ROUTER_FEEDS_MAX));

    init_tdm(&r, T, 0, 0); /* four phone feeds: slots 2-3 are feeds 8..11 */
    TEST_ASSERT_EQUAL_INT(8, router_slot_feed(&r, 0, 2));
    TEST_ASSERT_EQUAL_INT(11, router_slot_feed(&r, 1, 3));
    TEST_ASSERT_NOT_NULL(router_feed_meter(&r, 11));
    TEST_ASSERT_NULL(router_feed_meter(&r, 12));
    /* The constants the code written before relies on keep their values. */
    TEST_ASSERT_EQUAL_INT(4, ROUTER_OUTPUTS);
    TEST_ASSERT_EQUAL_INT(16, ROUTER_FEEDS_ALL);
    TEST_ASSERT_EQUAL_INT(20, ROUTER_FEEDS_MAX);
}

/* Every slot of both 4-slot buses carries its channel, all 24 bits, in place i * 4 + slot; the phone feeds as before. */
static void test_tdm_slots_carry_their_channels(void)
{
    static router_t r;
    init_tdm(&r, T, PH12, 20);
    router_map_t m;
    eight_slots_map(&m);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * F], b0[T * F], b1[T * F], ph[PH12 * F];
    fill24(in, F);
    router_process_feeds(&r, in, F, b0, b1, ph);
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < T; s++) {
            TEST_ASSERT_EQUAL_INT32(s24(s, i), b0[i * T + s]);
            TEST_ASSERT_EQUAL_INT32(s24(T + s, i), b1[i * T + s]);
        }
        for (int j = 0; j < 8; j++) {
            TEST_ASSERT_EQUAL_INT32(s24(8 + j, i), ph[i * PH12 + j]);
        }
        for (int j = 8; j < PH12; j++) {
            TEST_ASSERT_EQUAL_INT32(0, ph[i * PH12 + j]);
        }
    }
    for (unsigned b = 0; b < ROUTER_BUSES; b++) {
        for (unsigned s = 0; s < T; s++) {
            const int k = router_slot_feed(&r, b, s);
            TEST_ASSERT_TRUE(router_feed_on(&r, (unsigned)k));
            TEST_ASSERT_TRUE(router_feed_meter(&r, (unsigned)k)->peak_dbfs > -60.0f);
            TEST_ASSERT_FALSE(router_feed_clipping(&r, (unsigned)k));
        }
    }
}

/* Slots 2 and 3 have everything an output has: off = silent, a mix at -6 dB, an override, a crossfade on a change
 * that leaves the other slots untouched. */
static void test_tdm_hi_slot_off_mix_override_crossfade(void)
{
    static router_t r;
    init_tdm(&r, T, PH12, 20); /* 960 frames of crossfade */
    router_map_t m;
    router_default_map(&m, N);
    m.hi_on[0][1] = true; /* bus 0 slot 3: USB 6 + 7 mixed */
    m.hi_src[0][1] = 5;
    m.hi_mix[0][1] = true;
    m.hi_src2[0][1] = 6;
    m.hi_src[1][0] = 9; /* bus 1 slot 2: off, its source ignored */
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * F], b0[T * F], b1[T * F], ph[PH12 * F];
    fill24(in, F);
    router_process_feeds(&r, in, F, b0, b1, ph);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(0, b0[i * T + 2]);
        TEST_ASSERT_EQUAL_INT32((int32_t)(((int64_t)s24(5, i) + s24(6, i)) / 2), b0[i * T + 3]);
        TEST_ASSERT_EQUAL_INT32(0, b1[i * T + 2]);
        TEST_ASSERT_EQUAL_INT32(0, b1[i * T + 3]);
        TEST_ASSERT_EQUAL_INT32(s24(0, i), b0[i * T + 0]); /* router_default_map: USB 1..4 on slots 0-1 */
        TEST_ASSERT_EQUAL_INT32(s24(3, i), b1[i * T + 1]);
    }
    TEST_ASSERT_FALSE(router_feed_on(&r, (unsigned)router_slot_feed(&r, 1, 2)));
    TEST_ASSERT_TRUE(router_feed_on(&r, (unsigned)router_slot_feed(&r, 0, 3)));

    /* An override on bus 1 slot 2 (a routing-test announcement) plays even while the slot is off. */
    static const int16_t tone[3] = {1000, -2000, 3000};
    router_map_t m2 = m;
    m2.hi_ovr[1][0].buf = tone;
    m2.hi_ovr[1][0].len = 3;
    TEST_ASSERT_TRUE(router_set_map(&r, &m2));
    router_process_feeds(&r, in, F, b0, b1, ph);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32((int32_t)tone[i % 3] * 65536, b1[i * T + 2]);
    }

    /* A published change of bus 0 slot 2 (silent -> USB 9) crossfades it; slot 3 and the others stay sample-exact. */
    router_map_t m3 = m2;
    m3.hi_on[0][0] = true;
    m3.hi_src[0][0] = 8;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m3));
    router_process_feeds(&r, in, F, b0, b1, ph);
    TEST_ASSERT_FALSE(router_settled(&r));
    for (int i = 0; i < F; i++) {
        const int32_t full = s24(8, i);
        const int32_t got = b0[i * T + 2];
        const int32_t mag = full < 0 ? -full : full;
        const int32_t g = got < 0 ? -got : got;
        TEST_ASSERT_TRUE(g <= mag);                    /* fading in from silence: never above the source */
        TEST_ASSERT_TRUE(got == 0 || (got < 0) == (full < 0));
        TEST_ASSERT_EQUAL_INT32((int32_t)(((int64_t)s24(5, i) + s24(6, i)) / 2), b0[i * T + 3]);
    }
    for (int blk = 0; blk < 4; blk++) {
        router_process_feeds(&r, in, F, b0, b1, ph);
    }
    TEST_ASSERT_TRUE(router_settled(&r));
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(s24(8, i), b0[i * T + 2]);
    }
}

/* A router with stereo buses never reads the hi_* fields: a map with slots 2-3 set (even out of range) is valid and
 * renders exactly what the map without them renders; a 4-slot router refuses the bad channel. */
static void test_stereo_router_ignores_hi_fields(void)
{
    static router_t r2, r4;
    init_tdm(&r2, 0, PH12, 0);
    init_tdm(&r4, T, PH12, 0);
    router_map_t plain, hi;
    router_default_map(&plain, N);
    hi = plain;
    hi.hi_on[0][0] = true;
    hi.hi_src[0][0] = 40; /* no such channel */
    hi.hi_on[1][1] = true;
    hi.hi_src[1][1] = 7;
    TEST_ASSERT_TRUE(router_map_valid(&r2, &hi));
    TEST_ASSERT_FALSE(router_map_valid(&r4, &hi));
    hi.hi_src[0][0] = 3;
    hi.hi_mix[0][0] = true;
    hi.hi_src2[0][0] = 3; /* a mix of a channel with itself */
    TEST_ASSERT_FALSE(router_map_valid(&r4, &hi));
    hi.hi_src2[0][0] = 4;
    TEST_ASSERT_TRUE(router_map_valid(&r4, &hi));

    static int32_t in[N * F], a0[2 * F], a1[2 * F], ap[PH12 * F], c0[2 * F], c1[2 * F], cp[PH12 * F];
    fill24(in, F);
    static router_t r2b;
    init_tdm(&r2b, 0, PH12, 0);
    TEST_ASSERT_TRUE(router_set_map(&r2, &plain));
    TEST_ASSERT_TRUE(router_set_map(&r2b, &hi));
    router_process_feeds(&r2, in, F, a0, a1, ap);
    router_process_feeds(&r2b, in, F, c0, c1, cp);
    TEST_ASSERT_EQUAL_MEMORY(a0, c0, sizeof a0);
    TEST_ASSERT_EQUAL_MEMORY(a1, c1, sizeof a1);
    TEST_ASSERT_EQUAL_MEMORY(ap, cp, sizeof ap);
}

/* 16-bit in and out with 4-slot buses (the stride is the bus's, whatever the format). */
static void test_tdm_s16(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 8);
    cfg.bus_slots = T;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_map_t m;
    router_default_map(&m, 8);
    m.hi_on[1][1] = true;
    m.hi_src[1][1] = 7;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int16_t in[8 * F], b0[T * F], b1[T * F];
    for (int i = 0; i < F; i++) {
        for (int c = 0; c < 8; c++) {
            in[i * 8 + c] = (int16_t)((c + 1) * 1000 + i);
        }
    }
    router_process(&r, in, F, b0, b1);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT16(in[i * 8 + 0], b0[i * T + 0]);
        TEST_ASSERT_EQUAL_INT16(in[i * 8 + 1], b0[i * T + 1]);
        TEST_ASSERT_EQUAL_INT16(0, b0[i * T + 2]);
        TEST_ASSERT_EQUAL_INT16(in[i * 8 + 2], b1[i * T + 0]);
        TEST_ASSERT_EQUAL_INT16(in[i * 8 + 3], b1[i * T + 1]);
        TEST_ASSERT_EQUAL_INT16(in[i * 8 + 7], b1[i * T + 3]);
    }
}

/* ------------------------------------------------------------------------- */
/* router_map_from_profile_slots                                              */
/* ------------------------------------------------------------------------- */

static void profile_board_a(show_profile_t *p) /* the dev kit's one S31: broadcasts 1..4 on board A slots 0..3 */
{
    memset(p, 0, sizeof *p);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].enabled = true;
        p->bcast[i].board = 'A';
        p->bcast[i].slot = (uint8_t)i;
        p->bcast[i].usb_channel = (uint8_t)i;
    }
    p->input_channels = 8;
}

static void profile_study(show_profile_t *p) /* board A slots 0-1, board B slots 0-1 (every profile until now) */
{
    profile_board_a(p);
    p->bcast[2].board = 'B';
    p->bcast[2].slot = 0;
    p->bcast[3].board = 'B';
    p->bcast[3].slot = 1;
}

static void test_profile_slots_map_board_and_slot(void)
{
    static router_t r;
    init_tdm(&r, T, 0, 0);
    show_profile_t p;
    router_map_t m, old;

    profile_board_a(&p);
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, 8, T, &m));
    TEST_ASSERT_EQUAL_INT8(0, m.src[0][0]);
    TEST_ASSERT_EQUAL_INT8(1, m.src[0][1]);
    TEST_ASSERT_TRUE(m.hi_on[0][0]);
    TEST_ASSERT_EQUAL_INT8(2, m.hi_src[0][0]);
    TEST_ASSERT_TRUE(m.hi_on[0][1]);
    TEST_ASSERT_EQUAL_INT8(3, m.hi_src[0][1]);
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.src[1][0]);
    TEST_ASSERT_FALSE(m.hi_on[1][0]);
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));
    for (unsigned s = 0; s < T; s++) {
        TEST_ASSERT_EQUAL_INT((int)s, router_profile_broadcast_at_slot(&p, 8, T, 0, s));
        TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at_slot(&p, 8, T, 1, s));
    }
    /* With stereo buses (and the old function) slots 2-3 cannot be placed, as before. */
    TEST_ASSERT_FALSE(router_map_from_profile_slots(&p, 8, ROUTER_SIDES, &m));
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &old));
    TEST_ASSERT_EQUAL_MEMORY(&old, &m, sizeof m);
    TEST_ASSERT_FALSE(m.hi_on[0][0]);
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at_slot(&p, 8, ROUTER_SIDES, 0, 2));
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 8, 0, 2));

    /* Board B slot 3 with a mix; a fifth slot does not exist; two broadcasts on one slot: the last one wins. */
    profile_board_a(&p);
    p.bcast[1].board = 'B';
    p.bcast[1].slot = 3;
    p.bcast[1].usb_channel = 6;
    p.bcast[1].mix = true;
    p.bcast[1].mix_with = 7;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, 8, T, &m));
    TEST_ASSERT_TRUE(m.hi_on[1][1]);
    TEST_ASSERT_EQUAL_INT8(6, m.hi_src[1][1]);
    TEST_ASSERT_TRUE(m.hi_mix[1][1]);
    TEST_ASSERT_EQUAL_INT8(7, m.hi_src2[1][1]);
    TEST_ASSERT_EQUAL_INT(1, router_profile_broadcast_at_slot(&p, 8, T, 1, 3));
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));
    p.bcast[1].mix_with = 9; /* a channel the 8-channel card lacks: left out, silent (never half a mix) */
    TEST_ASSERT_FALSE(router_map_from_profile_slots(&p, 8, T, &m));
    TEST_ASSERT_FALSE(m.hi_on[1][1]);
    profile_board_a(&p);
    p.bcast[3].slot = 4;
    TEST_ASSERT_FALSE(router_map_from_profile_slots(&p, 8, T, &m));
    TEST_ASSERT_FALSE(m.hi_on[0][1]);
    profile_board_a(&p);
    p.bcast[3].slot = 2;
    TEST_ASSERT_FALSE(router_map_from_profile_slots(&p, 8, T, &m));
    TEST_ASSERT_EQUAL_INT8(3, m.hi_src[0][0]);
    TEST_ASSERT_EQUAL_INT(3, router_profile_broadcast_at_slot(&p, 8, T, 0, 2));
}

/* Every profile until now (slots 0 and 1 only) gives the same map with 4-slot buses as router_map_from_profile(). */
static void test_profile_slots_same_map_for_old_profiles(void)
{
    show_profile_t p;
    router_map_t a, b;
    profile_study(&p);
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &a));
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, 8, T, &b));
    TEST_ASSERT_EQUAL_MEMORY(&a, &b, sizeof a);
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, 8, 0, &b));
    TEST_ASSERT_EQUAL_MEMORY(&a, &b, sizeof a);
    p.phone[0].enabled = true;
    p.phone[0].usb_channel = 5;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &a));
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, 8, T, &b));
    TEST_ASSERT_EQUAL_MEMORY(&a, &b, sizeof a);
    for (unsigned bus = 0; bus < ROUTER_BUSES; bus++) {
        for (unsigned s = 0; s < ROUTER_SIDES; s++) {
            TEST_ASSERT_EQUAL_INT(router_profile_broadcast_at(&p, 8, bus, s),
                                  router_profile_broadcast_at_slot(&p, 8, T, bus, s));
        }
    }
}

/* End to end: the profile's broadcasts with board A/B and slot 0..3 reach bus A/B slot 0..3 of a 4-slot router. */
static void test_profile_to_tdm_slots_end_to_end(void)
{
    static router_t r;
    init_tdm(&r, T, PH12, 0);
    show_profile_t p;
    profile_board_a(&p);
    p.input_channels = N;
    p.bcast[2].board = 'B'; /* USB 3 on board B slot 2 */
    p.bcast[2].slot = 2;
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&p, N, T, &m));
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * F], b0[T * F], b1[T * F], ph[PH12 * F];
    fill24(in, F);
    router_process_feeds(&r, in, F, b0, b1, ph);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(s24(0, i), b0[i * T + 0]);
        TEST_ASSERT_EQUAL_INT32(s24(1, i), b0[i * T + 1]);
        TEST_ASSERT_EQUAL_INT32(0, b0[i * T + 2]);
        TEST_ASSERT_EQUAL_INT32(s24(3, i), b0[i * T + 3]);
        TEST_ASSERT_EQUAL_INT32(0, b1[i * T + 0]);
        TEST_ASSERT_EQUAL_INT32(0, b1[i * T + 1]);
        TEST_ASSERT_EQUAL_INT32(s24(2, i), b1[i * T + 2]);
        TEST_ASSERT_EQUAL_INT32(0, b1[i * T + 3]);
    }
}

void run_router_tdm_tests(void);

void run_router_tdm_tests(void)
{
    RUN_TEST(test_tdm_config_and_feed_numbers);
    RUN_TEST(test_tdm_slots_carry_their_channels);
    RUN_TEST(test_tdm_hi_slot_off_mix_override_crossfade);
    RUN_TEST(test_stereo_router_ignores_hi_fields);
    RUN_TEST(test_tdm_s16);
    RUN_TEST(test_profile_slots_map_board_and_slot);
    RUN_TEST(test_profile_slots_same_map_for_old_profiles);
    RUN_TEST(test_profile_to_tdm_slots_end_to_end);
}
