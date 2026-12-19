/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router-check (2026-09-26): routing-check windows (router.h) and the check itself (router_check.h),
 * end to end with synthetic programme: stereo pairs, dubbed versions, silence, copies, anti-phase.
 * Run from run_router_tests() (test_router.c).
 */
#include "router.h"
#include "router_check.h"
#include "router_profile.h"
#include "unity.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#define FS        48000
#define BLK       240
#define CK_MS     ROUTER_CHECK_MS_MIN                     /* 100 ms windows keep the tests fast */
#define CK_FRAMES (FS / 1000 * CK_MS)                     /* 4800 input frames */
#define CK_BLOCKS (CK_FRAMES / BLK)                       /* 20 */
#define CK_N      (CK_FRAMES / ROUTER_CHECK_STEP)         /* 1200 analysed frames */

static void init_check_router(router_t *r, uint8_t nch, router_fmt_t in_fmt)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, nch);
    cfg.check_ms = CK_MS;
    cfg.in_fmt = in_fmt;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

/* ------------------------------------------------------------------------- */
/* Windows                                                                    */
/* ------------------------------------------------------------------------- */

static void test_check_is_off_by_default(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 4);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    int16_t in[BLK * 4] = {0}, b0[BLK * 2], b1[BLK * 2];
    router_check_window_t w;
    for (int k = 0; k < 3 * CK_BLOCKS; k++) {
        router_process(&r, in, BLK, b0, b1);
    }
    TEST_ASSERT_FALSE(router_take_check_window(&r, &w));
}

/* Levels are powers of two, so every float sum is exact. ch3 is a copy of ch0. */
static const int16_t k_lvl[4] = {1024, 2048, -512, 1024};

static void expect_exact_window(const router_check_window_t *w, uint32_t seq)
{
    TEST_ASSERT_EQUAL_UINT32(seq, w->seq);
    TEST_ASSERT_EQUAL_UINT32(CK_N, w->frames);
    TEST_ASSERT_EQUAL_UINT8(4, w->in_channels);
    for (int c = 0; c < 4; c++) {
        TEST_ASSERT_EQUAL_FLOAT((float)CK_N * (float)k_lvl[c] * (float)k_lvl[c] * 0x1p-30f, w->sumsq[c]);
    }
    for (int c = 0; c < 3; c++) {
        TEST_ASSERT_EQUAL_FLOAT((float)CK_N * (float)k_lvl[c] * (float)k_lvl[c + 1] * 0x1p-30f, w->cross[c]);
    }
    for (int c = 4; c < ROUTER_MAX_IN_CH; c++) {
        TEST_ASSERT_EQUAL_FLOAT(0.0f, w->sumsq[c]);
        TEST_ASSERT_EQUAL_UINT32(0, w->hash[c]);
    }
    TEST_ASSERT_EQUAL_UINT32(w->hash[0], w->hash[3]);
    TEST_ASSERT_NOT_EQUAL(w->hash[0], w->hash[1]);
    TEST_ASSERT_NOT_EQUAL(w->hash[1], w->hash[2]);
}

static void test_check_window_sums(void)
{
    static router_t r;
    init_check_router(&r, 4, ROUTER_FMT_S16);
    int16_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];
    for (int i = 0; i < BLK; i++) {
        memcpy(&in[i * 4], k_lvl, sizeof k_lvl);
    }
    router_check_window_t w;
    for (int k = 0; k < CK_BLOCKS - 1; k++) {
        router_process(&r, in, BLK, b0, b1);
    }
    TEST_ASSERT_FALSE(router_take_check_window(&r, &w)); /* 95 ms: not a window yet */
    router_process(&r, in, BLK, b0, b1);
    TEST_ASSERT_TRUE(router_take_check_window(&r, &w));
    expect_exact_window(&w, 1);
    TEST_ASSERT_FALSE(router_take_check_window(&r, &w)); /* taken */

    for (int k = 0; k < 3 * CK_BLOCKS; k++) { /* three more windows: only the latest is kept */
        router_process(&r, in, BLK, b0, b1);
    }
    TEST_ASSERT_TRUE(router_take_check_window(&r, &w));
    expect_exact_window(&w, 4);
    TEST_ASSERT_FALSE(router_take_check_window(&r, &w));
}

static void test_check_window_s32_scaled_like_s16(void)
{
    static router_t r;
    init_check_router(&r, 4, ROUTER_FMT_S32);
    int32_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];
    for (int i = 0; i < BLK; i++) {
        for (int c = 0; c < 4; c++) {
            in[i * 4 + c] = (int32_t)k_lvl[c] * 65536; /* the same levels in 32-bit containers */
        }
    }
    router_check_window_t w;
    for (int k = 0; k < CK_BLOCKS; k++) {
        router_process(&r, in, BLK, b0, b1);
    }
    TEST_ASSERT_TRUE(router_take_check_window(&r, &w));
    expect_exact_window(&w, 1);
}

static uint32_t s_rng = 1;

static int16_t noise(void) /* uniform -8000..8000 (about -17 dBFS RMS), deterministic */
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (int16_t)((int32_t)(s_rng % 16001u) - 8000);
}

static void test_check_window_independent_of_block_size(void)
{
    static router_t ra, rb;
    static int16_t sig[2 * CK_FRAMES * 4];
    static int16_t bus[2][BLK * 2];
    init_check_router(&ra, 4, ROUTER_FMT_S16);
    init_check_router(&rb, 4, ROUTER_FMT_S16);
    s_rng = 7;
    for (size_t i = 0; i < sizeof sig / sizeof sig[0]; i++) {
        sig[i] = noise();
    }
    router_check_window_t wa[2], wb[2], w;
    int na = 0, nb = 0;
    for (int f = 0; f < 2 * CK_FRAMES; f += BLK) {
        router_process(&ra, &sig[f * 4], BLK, bus[0], bus[1]);
        if (router_take_check_window(&ra, &w)) {
            wa[na++] = w;
        }
    }
    for (int f = 0; f < 2 * CK_FRAMES;) { /* odd block sizes: windows and the 1-in-4 phase cross blocks */
        int n = 2 * CK_FRAMES - f < 7 ? 2 * CK_FRAMES - f : 7;
        router_process(&rb, &sig[f * 4], (size_t)n, bus[0], bus[1]);
        if (router_take_check_window(&rb, &w)) {
            wb[nb++] = w;
        }
        f += n;
    }
    TEST_ASSERT_EQUAL_INT(2, na);
    TEST_ASSERT_EQUAL_INT(2, nb);
    TEST_ASSERT_EQUAL_MEMORY(&wa[0], &wb[0], sizeof w);
    TEST_ASSERT_EQUAL_MEMORY(&wa[1], &wb[1], sizeof w);
    TEST_ASSERT_TRUE(wa[1].sumsq[0] > 0.0f);
}

/* ------------------------------------------------------------------------- */
/* The check, end to end                                                      */
/* ------------------------------------------------------------------------- */

#define NOISES 13

/*
 * A channel = ga * noise a + gb * noise b (independent noises; -1 = none). Same spec = same samples.
 * Scenes: with gate_a / gate_b = k > 0 that part is present only in windows w with w % 10 < k.
 */
typedef struct {
    int8_t a, b;
    float ga, gb;
    uint8_t gate_a, gate_b;
} spec_t;

#define SILENT_CH  {-1, -1, 0.0f, 0.0f, 0, 0}
#define MONO(n)    {(n), -1, 1.0f, 0.0f, 0, 0}
#define WIDE(n, w) {(n), (w), 1.0f, 0.3f, 0, 0} /* a stereo half: common n, 0.3 of its own w: correlation 0.92 */

static bool gate_on(uint8_t gate, int window)
{
    return gate == 0 || window % 10 < gate;
}

static void gen_block(const spec_t *sp, int nch, int16_t *in, int frames, int window)
{
    for (int i = 0; i < frames; i++) {
        float n[NOISES];
        for (int s = 0; s < NOISES; s++) {
            n[s] = (float)noise();
        }
        for (int c = 0; c < nch; c++) {
            bool a = sp[c].a >= 0 && gate_on(sp[c].gate_a, window);
            bool b = sp[c].b >= 0 && gate_on(sp[c].gate_b, window);
            float v = (a ? sp[c].ga * n[sp[c].a] : 0.0f) + (b ? sp[c].gb * n[sp[c].b] : 0.0f);
            in[i * nch + c] = (int16_t)lrintf(v);
        }
    }
}

/* Play `windows` check windows of the programme through a router and feed them to ck. */
static void run_programme(const spec_t *sp, int nch, int windows, router_check_t *ck)
{
    static router_t r;
    static int16_t in[BLK * ROUTER_MAX_IN_CH];
    static int16_t b0[BLK * 2], b1[BLK * 2];
    init_check_router(&r, (uint8_t)nch, ROUTER_FMT_S16);
    TEST_ASSERT_TRUE(router_check_init(ck, NULL, (uint8_t)nch));
    s_rng = 12345;
    router_check_window_t w;
    int fed = 0;
    for (int k = 0; k < windows * CK_BLOCKS; k++) {
        gen_block(sp, nch, in, BLK, k / CK_BLOCKS);
        router_process(&r, in, BLK, b0, b1);
        if (router_take_check_window(&r, &w)) {
            router_check_feed(ck, &w);
            fed++;
        }
    }
    TEST_ASSERT_EQUAL_INT(windows, fed);
}

/* Map with a single channel (or ROUTER_SILENCE) per output, in output order. */
static void map4(router_map_t *m, int s0, int s1, int s2, int s3)
{
    memset(m, 0, sizeof *m);
    const int s[ROUTER_OUTPUTS] = {s0, s1, s2, s3};
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        m->src[k / 2][k % 2] = (int8_t)s[k];
    }
}

static void mix_at(router_map_t *m, int k, int a, int b)
{
    m->src[k / 2][k % 2] = (int8_t)a;
    m->src2[k / 2][k % 2] = (int8_t)b;
    m->mix[k / 2][k % 2] = true;
}

static void expect_finding(const router_check_finding_t *f, router_check_kind_t kind, int k, int other, int sug,
                           int sug2)
{
    TEST_ASSERT_EQUAL_INT(kind, f->kind);
    TEST_ASSERT_EQUAL_UINT8(k / 2, f->bus);
    TEST_ASSERT_EQUAL_UINT8(k % 2, f->side);
    TEST_ASSERT_EQUAL_INT8(other < 0 ? -1 : other / 2, f->other_bus);
    TEST_ASSERT_EQUAL_INT8(other < 0 ? -1 : other % 2, f->other_side);
    TEST_ASSERT_EQUAL_INT8(sug, f->sug_ch);
    TEST_ASSERT_EQUAL_INT8(sug2, f->sug_ch2);
}

static router_check_t s_ck;

static void never_called(void *ctx, int16_t *out, size_t frames)
{
    (void)ctx;
    (void)out;
    (void)frames;
    TEST_FAIL_MESSAGE("the check must not run a generator");
}

static void test_check_stereo_pair_played_from_one_half(void)
{
    /* INT stereo on USB 1+2, two mono versions on 3 and 4; INT's broadcast plays USB 1 only. */
    const spec_t sp[4] = {WIDE(0, 4), WIDE(0, 5), MONO(1), MONO(2)};
    run_programme(sp, 4, 40, &s_ck);
    router_map_t m, before;
    map4(&m, 0, 2, 3, ROUTER_SILENCE);
    before = m;
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_PAIR_UNMIXED, 0, -1, 0, 1);
    TEST_ASSERT_EQUAL_INT8(0, f[0].ch);
    TEST_ASSERT_EQUAL_INT8(-1, f[0].ch2);
    TEST_ASSERT_EQUAL_MEMORY(&before, &m, sizeof m); /* a check changes nothing */

    router_check_view_t v;
    router_check_view(&s_ck, &v);
    TEST_ASSERT_TRUE(v.pair[0]);
    TEST_ASSERT_FALSE(v.pair[1]);
    TEST_ASSERT_FALSE(v.pair[2]);
    TEST_ASSERT_FLOAT_WITHIN(0.03f, 1.0f / 1.09f, v.corr[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 0.0f, v.corr[1]);
    TEST_ASSERT_FLOAT_WITHIN(0.3f, -17.0f, v.rms_dbfs[2]);
    for (int c = 0; c < 4; c++) {
        TEST_ASSERT_FALSE(v.silent[c]);
        TEST_ASSERT_EQUAL_INT8(-1, v.same_as[c]);
    }

    mix_at(&m, 0, 0, 1); /* routed as the audio says: nothing to report */
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    mix_at(&m, 0, 1, 0);
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));

    m.ovr[0][0].gen = never_called; /* the routing test plays there: skipped */
    m.mix[0][0] = false;
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
}

static void test_check_eight_channels_on_the_four_channel_layout(void)
{
    /* Four stereo versions on USB 1+2 .. 7+8, routed with the 4-channel default map. */
    const spec_t sp[8] = {WIDE(0, 4), WIDE(0, 5), WIDE(1, 6), WIDE(1, 7),
                          WIDE(2, 8), WIDE(2, 9), WIDE(3, 10), WIDE(3, 11)};
    run_programme(sp, 8, 40, &s_ck);
    router_map_t m;
    map4(&m, 0, 1, 2, 3);
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    TEST_ASSERT_EQUAL_size_t(4, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_PAIR_SPLIT, 0, 1, 0, 1);  /* INT: mix USB 1+2 */
    expect_finding(&f[1], ROUTER_CHECK_PAIR_SPLIT, 1, 0, -1, -1); /* EL: the operator chooses (5+6? 7+8?) */
    expect_finding(&f[2], ROUTER_CHECK_PAIR_SPLIT, 2, 3, 2, 3);
    expect_finding(&f[3], ROUTER_CHECK_PAIR_SPLIT, 3, 2, -1, -1);

    router_check_view_t v;
    router_check_view(&s_ck, &v);
    for (int c = 0; c < ROUTER_PAIRS; c++) {
        TEST_ASSERT_EQUAL(c % 2 == 0, v.pair[c]);
    }

    map4(&m, 0, 2, 4, 6); /* the 8-channel layout */
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        mix_at(&m, k, 2 * k, 2 * k + 1);
    }
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));

    map4(&m, 0, 1, 2, 3);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, 1)); /* max is respected */
    expect_finding(&f[0], ROUTER_CHECK_PAIR_SPLIT, 0, 1, 0, 1);
}

/* stereo (2026-10-29, ADR-0036): a pair that a stereo feed keeps is not split by the feeds that play its halves (layout
 * S: front left, front right and the mono copy); without the stereo flag the same map is reported as before. */
static void test_check_stereo_feed_keeps_its_pair(void)
{
    const spec_t sp[8] = {WIDE(0, 4), WIDE(0, 5), WIDE(1, 6), WIDE(1, 7),
                          WIDE(2, 8), WIDE(2, 9), WIDE(3, 10), WIDE(3, 11)};
    run_programme(sp, 8, 40, &s_ck);
    router_map_t m;
    map4(&m, 0, 1, 2, 3); /* each output one half of a pair */
    m.phone_on[0] = true; /* the mono copies of USB 1+2 and 3+4 */
    m.phone_src[0] = 0;
    m.phone_mix[0] = true;
    m.phone_src2[0] = 1;
    m.phone_on[1] = true;
    m.phone_src[1] = 2;
    m.phone_mix[1] = true;
    m.phone_src2[1] = 3;
    router_check_finding_t f[ROUTER_CHECK_MAX_FEED_FINDINGS_ALL];
    TEST_ASSERT_EQUAL_size_t(4, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    TEST_ASSERT_EQUAL(ROUTER_CHECK_PAIR_SPLIT, f[0].kind);

    m.phone_stereo[0] = true; /* USB 1+2 kept as a pair: outputs 0 and 1 are its left and right */
    TEST_ASSERT_EQUAL_size_t(2, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_PAIR_SPLIT, 2, 3, 2, 3);
    expect_finding(&f[1], ROUTER_CHECK_PAIR_SPLIT, 3, 2, -1, -1);
    m.phone_stereo[1] = true;
    TEST_ASSERT_EQUAL_size_t(0, router_check_run_feeds_all(&s_ck, &m, f, ROUTER_CHECK_MAX_FEED_FINDINGS_ALL));

    /* A stereo feed in bus slot 2-3 keeps its pair too; one that is off keeps nothing. */
    m.phone_stereo[1] = false;
    m.phone_on[1] = false;
    m.hi_on[1][0] = true;
    m.hi_src[1][0] = 2;
    m.hi_mix[1][0] = true;
    m.hi_src2[1][0] = 3;
    m.hi_stereo[1][0] = true;
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    m.hi_on[1][0] = false;
    TEST_ASSERT_EQUAL_size_t(2, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
}

static void test_check_dubbed_versions_are_not_pairs(void)
{
    /* Four mono versions sharing the music and effects (noise 12) under their own dialogue. */
    const spec_t light[4] = {{0, 12, 1.0f, 0.3f, 0, 0}, {1, 12, 1.0f, 0.3f, 0, 0},
                             {2, 12, 1.0f, 0.3f, 0, 0}, {3, 12, 1.0f, 0.3f, 0, 0}};
    router_map_t m;
    map4(&m, 0, 1, 2, 3);
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    run_programme(light, 4, 40, &s_ck);
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));

    /* Effects as loud as the dialogue: correlation about 0.5, still not a stereo pair. */
    const spec_t loud[4] = {{0, 12, 1.0f, 1.0f, 0, 0}, {1, 12, 1.0f, 1.0f, 0, 0},
                            {2, 12, 1.0f, 1.0f, 0, 0}, {3, 12, 1.0f, 1.0f, 0, 0}};
    run_programme(loud, 4, 40, &s_ck);
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    router_check_view_t v;
    router_check_view(&s_ck, &v);
    TEST_ASSERT_FALSE(v.pair[0]);
}

static void test_check_scenes_with_and_without_dialogue(void)
{
    router_map_t m;
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    router_check_view_t v;

    /* Two dubs over the same effects (noise 12, a little quieter in USB 2 and 4, so never identical),
     * dialogue in half of the scenes: the effects-only scenes look like a stereo pair, the others not. */
    const spec_t dubs[4] = {{12, 0, 1.0f, 1.5f, 0, 5}, {12, 1, 0.9f, 1.5f, 0, 5},
                            {12, 2, 1.0f, 1.5f, 0, 5}, {12, 3, 0.9f, 1.5f, 0, 5}};
    run_programme(dubs, 4, 40, &s_ck);
    map4(&m, 0, 1, 2, 3);
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    router_check_view(&s_ck, &v);
    TEST_ASSERT_FALSE(v.pair[0]);

    /* A stereo mix: centred sound (noise 0) in 9 scenes of 10, wide ambience only in the tenth. */
    const spec_t film[4] = {{0, 4, 1.0f, 0.5f, 9, 0}, {0, 5, 1.0f, 0.5f, 9, 0}, MONO(1), MONO(2)};
    run_programme(film, 4, 40, &s_ck);
    map4(&m, 0, 2, 3, ROUTER_SILENCE);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_PAIR_UNMIXED, 0, -1, 0, 1);
}

static void test_check_silent_source(void)
{
    /* USB 2 is silent but routed; USB 4 plays and nobody routes it: the one candidate. */
    const spec_t sp[4] = {MONO(0), SILENT_CH, MONO(2), MONO(3)};
    run_programme(sp, 4, 12, &s_ck);
    router_map_t m;
    map4(&m, 0, 1, 2, ROUTER_SILENCE);
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_SILENT, 1, -1, 3, -1);
    router_check_view_t v;
    router_check_view(&s_ck, &v);
    TEST_ASSERT_TRUE(v.silent[1]);
    TEST_ASSERT_FALSE(v.silent[3]);

    /* Two unused channels play: the audio cannot tell which one belongs there. */
    const spec_t two[6] = {MONO(0), SILENT_CH, MONO(2), MONO(3), MONO(4), SILENT_CH};
    run_programme(two, 6, 12, &s_ck);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_SILENT, 1, -1, -1, -1);

    /* ... unless they are one stereo pair: suggest its mix (needs min_windows of evidence). */
    const spec_t pair[6] = {MONO(0), SILENT_CH, MONO(2), WIDE(3, 5), WIDE(3, 6), SILENT_CH};
    run_programme(pair, 6, 40, &s_ck);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_SILENT, 1, -1, 3, 4);

    /* Two silent broadcasts, one candidate: offered once. */
    map4(&m, 0, 1, 2, 5);
    TEST_ASSERT_EQUAL_size_t(2, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_SILENT, 1, -1, 3, 4);
    expect_finding(&f[1], ROUTER_CHECK_SILENT, 3, -1, -1, -1);
}

static void test_check_needs_programme_and_evidence(void)
{
    const spec_t quiet[4] = {SILENT_CH, SILENT_CH, SILENT_CH, SILENT_CH}; /* no stream: all silent */
    run_programme(quiet, 4, 64, &s_ck);
    router_map_t m;
    map4(&m, 0, 1, 2, 3);
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));

    const spec_t sp[4] = {WIDE(0, 4), WIDE(0, 5), SILENT_CH, MONO(2)};
    run_programme(sp, 4, 9, &s_ck); /* 9 windows: too early to call USB 3 silent */
    map4(&m, 0, 2, 3, ROUTER_SILENCE);
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    run_programme(sp, 4, 29, &s_ck); /* silent now, but 29 windows are too few for a pair */
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_SILENT, f[0].kind);
    run_programme(sp, 4, 30, &s_ck);
    TEST_ASSERT_EQUAL_size_t(2, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_PAIR_UNMIXED, 0, -1, 0, 1);
    expect_finding(&f[1], ROUTER_CHECK_SILENT, 1, -1, -1, -1); /* USB 2 belongs to USB 1's pair */
    map4(&m, 2, 0, 3, ROUTER_SILENCE); /* the silent broadcast judged first: same answer */
    TEST_ASSERT_EQUAL_size_t(2, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_SILENT, 0, -1, -1, -1);
    expect_finding(&f[1], ROUTER_CHECK_PAIR_UNMIXED, 1, -1, 0, 1);

    router_check_t fresh;
    TEST_ASSERT_TRUE(router_check_init(&fresh, NULL, 4));
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&fresh, &m, f, ROUTER_CHECK_MAX_FINDINGS));
}

static void test_check_duplicates(void)
{
    /* USB 3 carries the same audio as USB 1. */
    const spec_t sp[4] = {MONO(0), MONO(1), MONO(0), MONO(3)};
    run_programme(sp, 4, 12, &s_ck);
    router_map_t m;
    map4(&m, 0, 1, 2, 3);
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_DUPLICATE, 2, 0, -1, -1);
    router_check_view_t v;
    router_check_view(&s_ck, &v);
    TEST_ASSERT_EQUAL_INT8(2, v.same_as[0]);
    TEST_ASSERT_EQUAL_INT8(0, v.same_as[2]);
    TEST_ASSERT_EQUAL_INT8(-1, v.same_as[1]);

    map4(&m, 0, 1, 0, 3); /* one channel on two broadcasts; the free USB 3 is a copy: not offered */
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_DUPLICATE, 2, 0, -1, -1);

    const spec_t four[4] = {MONO(0), MONO(1), MONO(2), MONO(3)};
    run_programme(four, 4, 12, &s_ck);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_DUPLICATE, 2, 0, 2, -1); /* USB 3 is free and plays its own audio */

    /* A mono version sent as two identical channels is fine played from either one. */
    const spec_t twin[4] = {MONO(0), MONO(0), MONO(1), MONO(2)};
    run_programme(twin, 4, 40, &s_ck);
    map4(&m, 0, 2, 3, ROUTER_SILENCE);
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
}

static void test_check_mixes(void)
{
    router_map_t m;
    router_check_finding_t f[ROUTER_CHECK_MAX_FINDINGS];

    const spec_t half[4] = {MONO(0), SILENT_CH, MONO(1), MONO(2)};
    run_programme(half, 4, 12, &s_ck);
    map4(&m, 0, 2, 3, ROUTER_SILENCE);
    mix_at(&m, 0, 0, 1);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_MIX_HALF_SILENT, 0, -1, 0, -1);
    TEST_ASSERT_EQUAL_INT8(1, f[0].ch2);

    const spec_t anti[4] = {WIDE(0, 4), {0, 5, -1.0f, -0.3f, 0, 0}, MONO(1), MONO(2)};
    run_programme(anti, 4, 40, &s_ck);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_MIX_ANTIPHASE, 0, -1, 0, -1);
    router_check_view_t v;
    router_check_view(&s_ck, &v);
    TEST_ASSERT_TRUE(v.anti[0]);
    TEST_ASSERT_FALSE(v.pair[0]);

    const spec_t two[4] = {MONO(0), MONO(3), MONO(1), MONO(2)}; /* two different versions mixed */
    run_programme(two, 4, 40, &s_ck);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_MIX_NOT_PAIR, 0, -1, -1, -1);

    const spec_t both[4] = {SILENT_CH, SILENT_CH, MONO(1), MONO(2)};
    run_programme(both, 4, 12, &s_ck);
    TEST_ASSERT_EQUAL_size_t(1, router_check_run(&s_ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));
    expect_finding(&f[0], ROUTER_CHECK_SILENT, 0, -1, -1, -1);
}

static void test_check_config_and_channel_count(void)
{
    router_check_cfg_t cfg;
    router_check_default_cfg(&cfg);
    TEST_ASSERT_TRUE(router_check_init(&s_ck, &cfg, 8));
    TEST_ASSERT_FALSE(router_check_init(&s_ck, &cfg, 1));
    TEST_ASSERT_FALSE(router_check_init(&s_ck, &cfg, ROUTER_MAX_IN_CH_ALL + 1));
    cfg.min_windows = ROUTER_CHECK_HISTORY + 1;
    TEST_ASSERT_FALSE(router_check_init(&s_ck, &cfg, 4));
    router_check_default_cfg(&cfg);
    cfg.silent_windows = 0;
    TEST_ASSERT_FALSE(router_check_init(&s_ck, &cfg, 4));
    router_check_default_cfg(&cfg);
    cfg.pair_percent = 101;
    TEST_ASSERT_FALSE(router_check_init(&s_ck, &cfg, 4));

    TEST_ASSERT_TRUE(router_check_init(&s_ck, NULL, 4));
    router_check_window_t w;
    memset(&w, 0, sizeof w);
    w.frames = CK_N;
    w.in_channels = 8; /* another channel count: ignored */
    router_check_feed(&s_ck, &w);
    w.in_channels = 4;
    w.frames = 0; /* empty: ignored */
    router_check_feed(&s_ck, &w);
    TEST_ASSERT_EQUAL_UINT32(0, s_ck.windows);
}

static void test_profile_broadcast_at(void)
{
    show_profile_t p;
    memset(&p, 0, sizeof p);
    static const char board[SHOW_MAX_BROADCASTS] = {'A', 'A', 'B', 'B'};
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p.bcast[i].enabled = true;
        p.bcast[i].board = board[i];
        p.bcast[i].slot = (uint8_t)(i % 2);
        p.bcast[i].usb_channel = (uint8_t)i;
    }
    for (unsigned k = 0; k < ROUTER_OUTPUTS; k++) {
        TEST_ASSERT_EQUAL_INT((int)k, router_profile_broadcast_at(&p, 4, k / 2, k % 2));
    }
    p.bcast[1].enabled = false;
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 4, 0, 1));
    p.bcast[3].board = 'A'; /* two broadcasts on board A slot 1: the last one wins, as in the map */
    p.bcast[3].slot = 1;
    p.bcast[1].enabled = true;
    TEST_ASSERT_EQUAL_INT(3, router_profile_broadcast_at(&p, 4, 0, 1));
    router_map_t m;
    (void)router_map_from_profile(&p, 4, &m);
    TEST_ASSERT_EQUAL_INT8(3, m.src[0][1]);
    TEST_ASSERT_EQUAL_INT(1, router_profile_broadcast_at(&p, 3, 0, 1)); /* USB 4 missing with 3 channels */
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 4, 1, 1));
    TEST_ASSERT_EQUAL_INT(-1, router_profile_broadcast_at(&p, 4, 2, 0));
}

/* ------------------------------------------------------------------------- */
/* Audio task vs control task (also under ThreadSanitizer, tests/host/tsan.txt) */
/* ------------------------------------------------------------------------- */

#define CHK_STRESS_WINDOWS 300

typedef struct {
    router_t *r;
    atomic_bool stop;
    long taken;     /* reader only, read after the join */
    long bad;
    uint32_t last;
} chk_stress_t;

static void *chk_reader(void *arg)
{
    chk_stress_t *s = arg;
    router_check_window_t w;
    for (;;) {
        bool stop = atomic_load(&s->stop); /* read before the last take: nothing is missed */
        while (router_take_check_window(s->r, &w)) {
            s->taken++;
            s->bad += w.seq <= s->last || w.frames != CK_N || w.in_channels != 4 || w.hash[0] != w.hash[3];
            for (int c = 0; c < 4; c++) { /* a torn window would hold partial sums */
                s->bad += w.sumsq[c] != (float)CK_N * (float)k_lvl[c] * (float)k_lvl[c] * 0x1p-30f;
            }
            s->last = w.seq;
        }
        if (stop) {
            break;
        }
    }
    return NULL;
}

static void test_threads_check_windows_never_tear(void)
{
    static router_t r;
    init_check_router(&r, 4, ROUTER_FMT_S16);
    int16_t in[BLK * 4], b0[BLK * 2], b1[BLK * 2];
    for (int i = 0; i < BLK; i++) {
        memcpy(&in[i * 4], k_lvl, sizeof k_lvl);
    }
    chk_stress_t s = {.r = &r, .taken = 0, .bad = 0, .last = 0};
    atomic_init(&s.stop, false);
    pthread_t t;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&t, NULL, chk_reader, &s));
    for (int k = 0; k < CHK_STRESS_WINDOWS * CK_BLOCKS; k++) {
        router_process(&r, in, BLK, b0, b1);
    }
    atomic_store(&s.stop, true);
    pthread_join(t, NULL);
    TEST_ASSERT_EQUAL_INT32(0, s.bad);
    TEST_ASSERT_TRUE(s.taken > 0);
    TEST_ASSERT_EQUAL_UINT32(CHK_STRESS_WINDOWS, s.last); /* the reader ends on the latest window */
}

void run_router_check_tests(void);

void run_router_check_tests(void)
{
    RUN_TEST(test_check_is_off_by_default);
    RUN_TEST(test_check_window_sums);
    RUN_TEST(test_check_window_s32_scaled_like_s16);
    RUN_TEST(test_check_window_independent_of_block_size);
    RUN_TEST(test_check_stereo_pair_played_from_one_half);
    RUN_TEST(test_check_eight_channels_on_the_four_channel_layout);
    RUN_TEST(test_check_stereo_feed_keeps_its_pair);
    RUN_TEST(test_check_dubbed_versions_are_not_pairs);
    RUN_TEST(test_check_scenes_with_and_without_dialogue);
    RUN_TEST(test_check_silent_source);
    RUN_TEST(test_check_needs_programme_and_evidence);
    RUN_TEST(test_check_duplicates);
    RUN_TEST(test_check_mixes);
    RUN_TEST(test_check_config_and_channel_count);
    RUN_TEST(test_profile_broadcast_at);
    RUN_TEST(test_threads_check_windows_never_tear);
}
