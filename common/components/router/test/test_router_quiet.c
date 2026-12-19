/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Quiet channels (core16, 2026-10-09, docs/research/p4-audio-core16-2026-10-09.md): the router skips the work of
 * input channels that are digital silence in a block (no meter pass, no copy, no check sums; their hash advances by
 * a power of the prime) and meters the feeds that play only zeros without reading them. Every result must be the
 * full pass's, bit for bit: two routers take the same blocks, one with the shortcuts, one with
 * router_test_full_pass (router_route.h), and every output sample, meter, silence and clip flag and routing-check
 * window is compared after every block, through sound starting and stopping, mixes of a quiet and a loud channel,
 * overrides, crossfades, clips and lean mode, on the 16 x 32-bit path and the 8 x 16-bit one. The last test
 * prints what the shortcuts save on this PC.
 */
#include "router.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

extern bool router_test_full_pass; /* router.c, host builds (ROUTER_TEST_HOOKS) */

#define FS   48000
#define BLK  240
#define MAXC ROUTER_MAX_IN_CH_ALL
#define PH   ROUTER_PHONE_FEEDS_ALL

static uint32_t s_rng = 12345u;

static uint32_t rnd(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return s_rng >> 8;
}

typedef struct {
    router_t a; /* full pass */
    router_t b; /* shortcuts */
    int nch;
    router_fmt_t fmt;
    uint8_t phone_feeds;
} pair_t;

static void pair_init(pair_t *p, int nch, router_fmt_t fmt, uint8_t phone_feeds)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, (uint8_t)nch);
    cfg.in_fmt = fmt;
    cfg.out_fmt = fmt;
    cfg.phone_feeds = phone_feeds;
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT;
    cfg.check_ms = ROUTER_CHECK_MS_DEFAULT;
    cfg.meter_hold_ms = 100; /* short holds: the decay after sound stops is reached within the test */
    cfg.silence_hold_ms = 200;
    cfg.clip_hold_ms = 100;
    TEST_ASSERT_TRUE(router_init(&p->a, &cfg));
    TEST_ASSERT_TRUE(router_init(&p->b, &cfg));
    p->nch = nch;
    p->fmt = fmt;
    p->phone_feeds = phone_feeds;
}

static void pair_set_map(pair_t *p, const router_map_t *m)
{
    TEST_ASSERT_TRUE(router_set_map(&p->a, m));
    TEST_ASSERT_TRUE(router_set_map(&p->b, m));
}

static int s_window_checks;

/* One block through both; everything the router shows must be the same. */
static void pair_block(pair_t *p, const void *in)
{
    static int32_t oa[2][BLK * 2], ob[2][BLK * 2], pa[BLK * PH], pb[BLK * PH];
    memset(oa, 0x5A, sizeof oa); /* the router must write every sample */
    memset(ob, 0xA5, sizeof ob);
    memset(pa, 0x5A, sizeof pa);
    memset(pb, 0xA5, sizeof pb);
    router_test_full_pass = true;
    router_process_feeds(&p->a, in, BLK, oa[0], oa[1], pa);
    router_test_full_pass = false;
    router_process_feeds(&p->b, in, BLK, ob[0], ob[1], pb);
    const size_t bytes = p->fmt == ROUTER_FMT_S16 ? 2 : 4;
    TEST_ASSERT_EQUAL_MEMORY(oa[0], ob[0], BLK * 2 * bytes);
    TEST_ASSERT_EQUAL_MEMORY(oa[1], ob[1], BLK * 2 * bytes);
    TEST_ASSERT_EQUAL_MEMORY(pa, pb, BLK * (size_t)p->a.phone_feeds * bytes);
    TEST_ASSERT_EQUAL_MEMORY(p->a.meter, p->b.meter, sizeof p->a.meter);
    TEST_ASSERT_EQUAL_MEMORY(p->a.silence, p->b.silence, sizeof p->a.silence);
    TEST_ASSERT_EQUAL_MEMORY(p->a.out_meter, p->b.out_meter, sizeof p->a.out_meter);
    TEST_ASSERT_EQUAL_MEMORY(p->a.out_silence, p->b.out_silence, sizeof p->a.out_silence);
    TEST_ASSERT_EQUAL_MEMORY(p->a.clip, p->b.clip, sizeof p->a.clip);
    TEST_ASSERT_EQUAL_MEMORY(p->a.out_clip, p->b.out_clip, sizeof p->a.out_clip);
    TEST_ASSERT_EQUAL_MEMORY(&p->a.chk[p->a.chk_wr], &p->b.chk[p->b.chk_wr], sizeof p->a.chk[0]);
    TEST_ASSERT_EQUAL_UINT32(p->a.chk_skip, p->b.chk_skip);
    router_check_window_t wa, wb;
    const bool ta = router_take_check_window(&p->a, &wa);
    const bool tb = router_take_check_window(&p->b, &wb);
    TEST_ASSERT_EQUAL(ta, tb);
    if (ta) {
        TEST_ASSERT_EQUAL_MEMORY(&wa, &wb, sizeof wa);
        s_window_checks++;
    }
}

/* A block where channel c has sound when bit c of `loud` is set (else exact zeros); clip: full-scale samples. */
static void make_block(void *in, int nch, router_fmt_t fmt, uint32_t loud, bool clip, uint32_t phase)
{
    for (int i = 0; i < BLK; i++) {
        for (int c = 0; c < nch; c++) {
            int32_t v = 0;
            if ((loud >> c) & 1u) {
                v = (int32_t)((rnd() & 0xFFFF) - 0x8000) / (c + 1); /* 16-bit range, never 0 at random */
                if (v == 0) {
                    v = 1 + (int32_t)(phase % 7);
                }
                if (clip && i == 17) {
                    v = (c % 2) ? INT16_MAX : INT16_MIN;
                }
            }
            if (fmt == ROUTER_FMT_S16) {
                ((int16_t *)in)[i * nch + c] = (int16_t)v;
            } else {
                /* 24 bits MSB-justified as the card gives them (low byte 0), the low 8 of the 24 used */
                int32_t w24 = v * 256 + ((v != 0) ? (int32_t)(rnd() & 0xFF) : 0);
                int32_t w = (int32_t)((uint32_t)w24 << 8);
                if (clip && i == 17 && ((loud >> c) & 1u)) {
                    w = (c % 2) ? 0x7FFFFF00 : INT32_MIN;
                }
                ((int32_t *)in)[i * nch + c] = w;
            }
        }
    }
}

static int16_t s_tone[96];

static void gen_ramp(void *ctx, int16_t *out, size_t frames)
{
    int *n = ctx;
    for (size_t i = 0; i < frames; i++) {
        out[i] = (int16_t)((*n)++ * 37);
    }
}

/* A random valid map: feeds on quiet or loud channels, mixes of two loud, two quiet, or one of each, silence,
 * the odd override (a buffer or a generator). */
static void random_map(router_map_t *m, int nch, uint8_t phone_feeds, int *gen_ctx)
{
    memset(m, 0, sizeof *m);
    for (int k = 0; k < ROUTER_OUTPUTS + phone_feeds; k++) {
        const uint32_t pick = rnd() % 10;
        int8_t src = (int8_t)(rnd() % (uint32_t)nch);
        int8_t src2 = (int8_t)((src + 1 + (int)(rnd() % (uint32_t)(nch - 1))) % nch);
        bool mix = pick >= 5 && pick <= 7;
        router_override_t ovr = {0};
        if (pick == 8 && k == 1) {
            ovr.buf = s_tone;
            ovr.len = sizeof s_tone / sizeof s_tone[0];
        } else if (pick == 8 && k == 2) {
            ovr.gen = gen_ramp;
            ovr.gen_ctx = gen_ctx;
        }
        if (pick == 9) {
            src = ROUTER_SILENCE;
            mix = false;
        }
        if (k < ROUTER_OUTPUTS) {
            m->src[k / 2][k % 2] = src;
            m->src2[k / 2][k % 2] = src2;
            m->mix[k / 2][k % 2] = mix && src >= 0;
            m->ovr[k / 2][k % 2] = ovr;
        } else {
            const int i = k - ROUTER_OUTPUTS;
            m->phone_on[i] = pick != 4;
            m->phone_src[i] = src;
            m->phone_src2[i] = src2;
            m->phone_mix[i] = mix && src >= 0;
            m->phone_ovr[i] = ovr;
        }
    }
}

/* Sound on some channels, starting and stopping; maps changing with crossfades; clips; lean on and off. */
static void run_scenario(int nch, router_fmt_t fmt, uint8_t phone_feeds, int blocks)
{
    static pair_t p;
    static int32_t in[BLK * MAXC];
    static int gen_a, gen_b; /* one generator context per router (the generator counts) */
    for (int i = 0; i < 96; i++) {
        s_tone[i] = (int16_t)(i * 300 - 14000);
    }
    pair_init(&p, nch, fmt, phone_feeds);
    router_map_t m;
    random_map(&m, nch, phone_feeds, &gen_a);
    router_map_t mb = m;
    if (mb.ovr[1][0].gen) { /* each router's generator counts in its own context */
        mb.ovr[1][0].gen_ctx = &gen_b;
    }
    TEST_ASSERT_TRUE(router_set_map(&p.a, &m));
    TEST_ASSERT_TRUE(router_set_map(&p.b, &mb));
    const uint32_t all = (1u << nch) - 1u;
    uint32_t loud = 1u; /* one channel with sound, as on the kit's first step */
    for (int b = 0; b < blocks; b++) {
        const uint32_t ev = rnd() % 100;
        if (ev < 6) {
            loud ^= 1u << (rnd() % (uint32_t)nch); /* a version starts or stops */
        } else if (ev < 7) {
            loud = 0; /* the film pauses: everything quiet */
        } else if (ev < 8) {
            loud = all; /* every channel with sound */
        } else if (ev < 10) {
            random_map(&m, nch, phone_feeds, &gen_a);
            mb = m;
            if (mb.ovr[1][0].gen) {
                mb.ovr[1][0].gen_ctx = &gen_b;
            }
            TEST_ASSERT_TRUE(router_publish_map(&p.a, &m));
            TEST_ASSERT_TRUE(router_publish_map(&p.b, &mb));
        } else if (ev < 11) {
            const bool lean = !router_lean(&p.a);
            router_set_lean(&p.a, lean);
            router_set_lean(&p.b, lean);
        }
        make_block(in, nch, fmt, loud & all, ev >= 95, (uint32_t)b);
        pair_block(&p, in);
    }
}

static void test_quiet_wide16_bit_exact(void)
{
    s_window_checks = 0;
    run_scenario(16, ROUTER_FMT_S32, PH, 3000); /* 15 s */
    TEST_ASSERT_TRUE(s_window_checks >= 10);
}

static void test_quiet_s16_8ch_bit_exact(void)
{
    s_window_checks = 0;
    run_scenario(8, ROUTER_FMT_S16, 0, 3000);
    TEST_ASSERT_TRUE(s_window_checks >= 10);
}

static void test_quiet_wide_4_feeds_bit_exact(void)
{
    s_window_checks = 0;
    run_scenario(16, ROUTER_FMT_S32, ROUTER_PHONE_FEEDS, 2000);
    TEST_ASSERT_TRUE(s_window_checks >= 5);
}

/* A whole block of one loud channel next to quiet ones, and its mixes, explicitly. */
static void test_quiet_mix_of_loud_and_quiet(void)
{
    static pair_t p;
    static int32_t in[BLK * MAXC];
    pair_init(&p, 16, ROUTER_FMT_S32, PH);
    router_map_t m;
    router_default_map(&m, 16);
    m.mix[0][0] = true; /* ch0 (loud) + ch5 (quiet) */
    m.src2[0][0] = 5;
    m.mix[0][1] = true; /* ch6 + ch7, both quiet */
    m.src[0][1] = 6;
    m.src2[0][1] = 7;
    for (int i = 0; i < PH; i++) {
        m.phone_on[i] = true;
        m.phone_src[i] = (int8_t)(4 + i);
    }
    pair_set_map(&p, &m);
    for (int b = 0; b < 100; b++) {
        make_block(in, 16, ROUTER_FMT_S32, 1u, false, (uint32_t)b);
        pair_block(&p, in);
    }
    /* the loud channel's half went out, the quiet mix is silence */
    TEST_ASSERT_TRUE(router_feed_meter(&p.b, 0)->peak_dbfs > -30.0f);
    TEST_ASSERT_TRUE(router_feed_meter(&p.b, 1)->peak_dbfs <= DSP_DBFS_FLOOR);
}

/* block-cost (2026-10-26): the kit's show route on s31tdm (4-slot buses, 16 channels, 12 phone feeds, every feed a plain
 * copy): the feeds' meters follow their input channels' (meter_follow()) and must be the full pass's, bit for bit,
 * through sound, clips, sound stopping (the holds decay), a route change with its crossfade and lean mode. */
static void test_follow_tdm_bit_exact(void)
{
    static router_t a, b;
    static int32_t in[BLK * MAXC];
    static int32_t ba[2][BLK * ROUTER_TDM_SLOTS], bb[2][BLK * ROUTER_TDM_SLOTS], pa[BLK * PH], pb[BLK * PH];
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 16);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = PH;
    cfg.bus_slots = ROUTER_TDM_SLOTS;
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT;
    cfg.check_ms = ROUTER_CHECK_MS_DEFAULT;
    cfg.meter_hold_ms = 100;
    cfg.silence_hold_ms = 200;
    cfg.clip_hold_ms = 100;
    TEST_ASSERT_TRUE(router_init(&a, &cfg));
    TEST_ASSERT_TRUE(router_init(&b, &cfg));
    router_map_t m;
    memset(&m, 0, sizeof m);
    m.src[0][0] = 0; /* board A slots 0..3 = USB 1..4, board B silent */
    m.src[0][1] = 1;
    m.hi_on[0][0] = m.hi_on[0][1] = true;
    m.hi_src[0][0] = 2;
    m.hi_src[0][1] = 3;
    m.src[1][0] = m.src[1][1] = ROUTER_SILENCE;
    for (int i = 0; i < PH; i++) {
        m.phone_on[i] = true;
        m.phone_src[i] = (int8_t)(4 + i);
    }
    TEST_ASSERT_TRUE(router_set_map(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&b, &m));
    const uint32_t all = 0xFFFFu;
    for (int k = 0; k < 1600; k++) {
        uint32_t loud = all;
        if (k >= 400 && k < 700) {
            loud = 0x00F0u; /* most versions stop: the holds decay */
        } else if (k >= 700 && k < 760) {
            loud = 0; /* a pause */
        }
        if (k == 900) { /* a route change on air: USB 5 to broadcast 1, its crossfade */
            router_map_t m2 = m;
            m2.src[0][0] = 4;
            TEST_ASSERT_TRUE(router_publish_map(&a, &m2));
            TEST_ASSERT_TRUE(router_publish_map(&b, &m2));
        }
        if (k == 1200 || k == 1300) {
            router_set_lean(&a, k == 1200);
            router_set_lean(&b, k == 1200);
        }
        make_block(in, 16, ROUTER_FMT_S32, loud, k % 97 == 5, (uint32_t)k);
        router_test_full_pass = true;
        router_process_feeds(&a, in, BLK, ba[0], ba[1], pa);
        router_test_full_pass = false;
        router_process_feeds(&b, in, BLK, bb[0], bb[1], pb);
        TEST_ASSERT_EQUAL_MEMORY(ba, bb, sizeof ba);
        TEST_ASSERT_EQUAL_MEMORY(pa, pb, sizeof pa);
        TEST_ASSERT_EQUAL_MEMORY(a.meter, b.meter, sizeof a.meter);
        TEST_ASSERT_EQUAL_MEMORY(a.out_meter, b.out_meter, sizeof a.out_meter);
        TEST_ASSERT_EQUAL_MEMORY(a.out_silence, b.out_silence, sizeof a.out_silence);
        TEST_ASSERT_EQUAL_MEMORY(a.clip, b.clip, sizeof a.clip);
        TEST_ASSERT_EQUAL_MEMORY(a.out_clip, b.out_clip, sizeof a.out_clip);
        if (k == 130) { /* 28 blocks after the clip of block 102: phone feed 11 (USB 16, about -24 dBFS) decays */
            const dsp_meter_t *q = &b.out_meter[ROUTER_OUTPUTS + PH - 1];
            TEST_ASSERT_TRUE(q->hold_age > q->hold_samples);
            TEST_ASSERT_TRUE(q->hold_dbfs > q->peak_dbfs);
            TEST_ASSERT_TRUE(q->hold_dbfs < 0.0f);
        }
    }
    /* the scenario reached what it is for: clips counted on a broadcast and a phone feed */
    TEST_ASSERT_TRUE(router_feed_meter(&b, 0)->clips > 0);
    TEST_ASSERT_TRUE(router_feed_meter(&b, ROUTER_OUTPUTS)->clips > 0);
}

/* What the shortcuts save, on this PC (printed, not asserted: the P4's caches are the real question). */
static double time_blocks(router_t *r, const void *in, bool full, int n)
{
    static int32_t o0[BLK * 2], o1[BLK * 2], ph[BLK * PH];
    router_test_full_pass = full;
    const clock_t t0 = clock();
    for (int i = 0; i < n; i++) {
        router_process_feeds(r, in, BLK, o0, o1, ph);
    }
    const clock_t t1 = clock();
    router_test_full_pass = false;
    return (double)(t1 - t0) * 1e6 / CLOCKS_PER_SEC / n;
}

static void test_quiet_saving_printed(void)
{
    static pair_t p;
    static int32_t in[BLK * MAXC];
    pair_init(&p, 16, ROUTER_FMT_S32, PH);
    router_map_t m;
    router_default_map(&m, 16);
    for (int i = 0; i < PH; i++) {
        m.phone_on[i] = true;
        m.phone_src[i] = (int8_t)(4 + i);
    }
    pair_set_map(&p, &m);
    const int n = 4000;
    const uint32_t cases[] = {0u, 1u, 0xFu, 0xFFFFu};
    const char *names[] = {"silence", "1 channel", "4 channels", "16 channels"};
    for (int c = 0; c < 4; c++) {
        make_block(in, 16, ROUTER_FMT_S32, cases[c], false, 1);
        const double full = time_blocks(&p.a, in, true, n);
        const double fast = time_blocks(&p.b, in, false, n);
        printf("router 16 x 32 bit, 12 phone feeds, %-11s: full pass %.1f us/block, with quiet channels %.1f us/block\n",
               names[c], full, fast);
    }
}

void run_router_quiet_tests(void);

void run_router_quiet_tests(void)
{
    RUN_TEST(test_quiet_wide16_bit_exact);
    RUN_TEST(test_quiet_s16_8ch_bit_exact);
    RUN_TEST(test_quiet_wide_4_feeds_bit_exact);
    RUN_TEST(test_quiet_mix_of_loud_and_quiet);
    RUN_TEST(test_follow_tdm_bit_exact);
    RUN_TEST(test_quiet_saving_printed);
}
