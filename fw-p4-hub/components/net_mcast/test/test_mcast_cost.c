/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * What the hub's encodes cost and where they run (src/mcast_cost.c, docs/multicast.md "Sixteen channels: what an encode
 * costs, where it runs, when a stream comes back"): the bitrate scale, the per-core estimates per second, the split
 * between the cores, a late core-0 job, the predictions, and the governor's return by prediction
 * (src/mcast_governor.c) with our case of 2026-10-09 (a steady 63 % kept stream 4 off for a whole film).
 */
#include "mcast_cost.h"
#include "mcast_governor.h"
#include "unity.h"

#include <string.h>

/* One window of cycles: each with `enc` encodes of us on core 1 (stream 0..enc-1), the rest of the cycle `other`,
 * `sent` streams each sending in `send` us. */
static bool cost_window(mcast_cost_t *c, uint8_t enc, uint32_t us, uint32_t other, uint8_t sent, uint32_t send)
{
    bool end = false;
    for (unsigned k = 0; k < MCAST_COST_WINDOW; k++) {
        for (int i = 0; i < enc; i++) {
            mcast_cost_encode(c, i, 1, us, 128);
        }
        for (int i = 0; i < sent; i++) {
            mcast_cost_send(c, send);
        }
        end = mcast_cost_cycle(c, other, enc, sent);
        TEST_ASSERT_EQUAL(k + 1 == MCAST_COST_WINDOW, end);
    }
    return end;
}

static void test_cost_bitrate_scale(void)
{
    TEST_ASSERT_EQUAL_UINT32(4980, mcast_cost_at(6000, 64)); /* 0.83 */
    TEST_ASSERT_EQUAL_UINT32(5490, mcast_cost_at(6000, 96)); /* 0.915 */
    TEST_ASSERT_EQUAL_UINT32(6000, mcast_cost_at(6000, 128));
    TEST_ASSERT_EQUAL_UINT32(6000, mcast_cost_to128(4980, 64));
    TEST_ASSERT_EQUAL_UINT32(6000, mcast_cost_to128(5490, 96));
}

static void test_cost_estimates_per_second(void)
{
    mcast_cost_t c;
    mcast_cost_init(&c, true);
    TEST_ASSERT_FALSE(mcast_cost_known(&c));
    char line[MCAST_COST_LINE_CAP];
    mcast_cost_line(&c, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("not measured yet", line);

    TEST_ASSERT_TRUE(cost_window(&c, 1, 3000, 1000, 1, 500));
    TEST_ASSERT_TRUE(mcast_cost_known(&c));
    TEST_ASSERT_EQUAL_UINT32(3000, c.c1_us);
    TEST_ASSERT_EQUAL_UINT32(0, c.c0_us);                         /* not measured: the prior */
    TEST_ASSERT_EQUAL_UINT32(4500, mcast_cost_core0(&c, 128));    /* 1.5 x core 1 */
    TEST_ASSERT_EQUAL_UINT32(1000, c.other_us);
    TEST_ASSERT_EQUAL_UINT32(500, c.send_us);
    TEST_ASSERT_EQUAL_UINT32(3000, c.stream_us[0]);
    TEST_ASSERT_EQUAL_UINT8(1, c.enc_now);
    TEST_ASSERT_EQUAL_UINT8(1, c.sent_now);

    cost_window(&c, 2, 6000, 1000, 2, 500); /* a heavier second counts at once */
    TEST_ASSERT_EQUAL_UINT32(6000, c.c1_us);
    TEST_ASSERT_EQUAL_UINT8(2, c.enc_now);
    cost_window(&c, 2, 2000, 1000, 2, 500); /* a lighter one 1/8 of the way */
    TEST_ASSERT_EQUAL_UINT32(5500, c.c1_us);
    TEST_ASSERT_EQUAL_UINT32(2000, c.stream_us[1]); /* a stream's own cost: smoothed per encode (1/4) */

    /* Encodes at 64 kbit/s count at 128-equivalent. */
    mcast_cost_init(&c, true);
    for (unsigned k = 0; k < MCAST_COST_WINDOW; k++) {
        mcast_cost_encode(&c, 0, 1, 4980, 64);
        (void)mcast_cost_cycle(&c, 1000, 1, 1);
    }
    TEST_ASSERT_EQUAL_UINT32(6000, c.c1_us);

    /* Core 0: its own measurement; a stream encoded there counts as core 1 would see it. */
    mcast_cost_init(&c, true);
    for (unsigned k = 0; k < MCAST_COST_WINDOW; k++) {
        mcast_cost_encode(&c, 0, 1, 2000, 128);
        mcast_cost_encode(&c, 1, 0, 3000, 128);
        (void)mcast_cost_cycle(&c, 800, 2, 2);
    }
    TEST_ASSERT_EQUAL_UINT32(2000, c.c1_us);
    TEST_ASSERT_EQUAL_UINT32(3000, c.c0_us);
    TEST_ASSERT_EQUAL_UINT32(2000, c.stream_us[1]); /* the first one by the prior (3000 / 1.5), then by the ratio */
    mcast_cost_line(&c, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("c1 2000 c0 3000 (max 3000) us/enc 128k, rest 800 send 0 us, enc 2 sent 2/cycle, late0 0", line);

    /* Core 0 unused and expensive (after a late job): back towards the prior, so it is tried again. */
    c.c0_us = 20000;
    cost_window(&c, 1, 2000, 800, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(20000 - (20000 - 3000) / 8, c.c0_us);
}

static void test_cost_split(void)
{
    mcast_cost_t c;
    mcast_cost_init(&c, true);
    c.c1_us = 6000; /* the 16-channel image of 2026-10-09: about 6 ms per encode; core 0 the prior 9 ms */
    c.other_us = 1000;
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 0, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 1, 5, 255, 128));  /* core 1 always keeps one */
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 2, 5, 255, 128));  /* 9100 < 12000; worst case 12070 <= 14000 */
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 255, 128));  /* 3 + 1: 2 + 2 would risk 24000 on core 0 */
    TEST_ASSERT_EQUAL_UINT32(18000, mcast_cost_span(&c, 4, 5, 255, 128, 0));
    TEST_ASSERT_EQUAL_UINT32(24000, mcast_cost_span(&c, 4, 5, 0, 128, 0)); /* no helper: all four in a row */

    c.c0_us = 6000; /* core 0 as cheap as core 1 on average, its worst case not measured (4/3: 8000) */
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 255, 128)); /* 2 x 8000 > 14000: one only */
    TEST_ASSERT_EQUAL_UINT32(18000, mcast_cost_span(&c, 4, 5, 255, 128, 0));
    c.c0max_us = 6000; /* ... and steady */
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 4, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT32(12100, mcast_cost_span(&c, 4, 5, 255, 128, 0));
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 4, 5, 255, 64)); /* the same at another bitrate */
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 1, 128));  /* the helper may take one only */
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 0, 128));  /* none */
    TEST_ASSERT_EQUAL_UINT8(3, mcast_cost_split(&c, 4, 1, 255, 128)); /* core 1 at most one */

    c.c0_us = c.c0max_us = 0;
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 4, 2, 255, 128)); /* core 1 at most two, though 3 + 1 is safer */

    /* The bench of 2026-10-09 17:59 (combined core16 image): core 0 at 16-24 ms per encode with sound: never. */
    c.c1_us = 5800;
    c.c0_us = 16000;
    c.c0max_us = 24000;
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 3, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 2, 5, 255, 64));

    /* Off: the first max1 on core 1, the rest on core 0 (as before 2026-10-09). */
    mcast_cost_init(&c, false);
    c.c1_us = 6000;
    c.c0_us = 6000;
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 4, 2, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 2, 1, 128));

    /* Nothing measured: a guess for core 1 and the prior for core 0 (only their ratio decides). Two encodes stay on
     * core 1 (1 + 1 would gain 900 us, under the 1 ms worth a hand-over), three go 2 + 1. */
    mcast_cost_init(&c, true);
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 2, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 3, 5, 255, 128));
}

static void test_cost_late_core0_moves_work_back(void)
{
    mcast_cost_t c;
    mcast_cost_init(&c, true);
    c.c1_us = 6000;
    c.c0_us = 6000;
    c.c0max_us = 6000;
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 4, 5, 255, 128));
    mcast_cost_late0(&c, 2, 128); /* two encodes did not finish in 20 ms: at least 10 ms each */
    TEST_ASSERT_EQUAL_UINT32(10000, c.c0_us);
    TEST_ASSERT_EQUAL_UINT32(1, c.late0);
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 128)); /* (2026-10-10) core 0 rests 10 s */
    TEST_ASSERT_EQUAL_UINT16(10, c.rest0_s);
    c.rest0_s = 0;
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 255, 128));
    mcast_cost_late0(&c, 1, 128); /* again with one: 20 ms */
    TEST_ASSERT_EQUAL_UINT16(20, c.rest0_s);
    c.rest0_s = 0;
    TEST_ASSERT_EQUAL_UINT32(20000, c.c0_us);
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 128)); /* a job that cannot meet its cycle: none */
}

/* c1 = c0 = 3000 us per encode, the rest of the cycle 4000 us, a stream's sends 300 us, 3 encodes and 3 streams sent
 * per cycle; stream 4 (index 3) was shed and cost 3000 us. */
static void back_costs(mcast_cost_t *c)
{
    mcast_cost_init(c, true);
    c->c1_us = 3000;
    c->c0_us = 3000;
    c->other_us = 4000;
    c->send_us = 300;
    c->enc_now = 3;
    c->sent_now = 3;
    c->stream_us[3] = 3000;
}

static void test_cost_predictions(void)
{
    mcast_cost_t c;
    mcast_cost_init(&c, true);
    TEST_ASSERT_EQUAL_INT(-1, mcast_cost_back_pct(&c, 12600, 3, 5, 255, 128)); /* nothing measured */
    TEST_ASSERT_EQUAL_UINT32(0, mcast_cost_plan_us(&c, 4, 5, 255, 128));

    back_costs(&c);
    TEST_ASSERT_EQUAL_INT(-1, mcast_cost_back_pct(&c, 12600, 5, 5, 255, 128)); /* that stream's cost not known */
    /* 3 encodes split 2 + 1: 6000 us; 4 split 2 + 2: 6100 us; + 300 us of sends: 63 % -> 65 %. */
    TEST_ASSERT_EQUAL_UINT32(6000, mcast_cost_span(&c, 3, 5, 255, 128, 0));
    TEST_ASSERT_EQUAL_UINT32(6100, mcast_cost_span(&c, 3, 5, 255, 128, 3000));
    TEST_ASSERT_EQUAL_INT(65, mcast_cost_back_pct(&c, 12600, 3, 5, 255, 128));
    TEST_ASSERT_EQUAL_INT(62, mcast_cost_back_pct(&c, 12000, 3, 5, 255, 128));
    /* Without the helper the fourth encode runs after the other three: + 3000 us -> 80 %. */
    TEST_ASSERT_EQUAL_INT(80, mcast_cost_back_pct(&c, 12600, 3, 5, 0, 128));
    /* An expensive stream (its own encode 9000 us) costs more than an average one. */
    c.stream_us[3] = 9000;
    TEST_ASSERT_TRUE(mcast_cost_back_pct(&c, 12600, 3, 5, 255, 128) > 70);
    /* Sends not measured yet: the rest of the cycle per stream sent (4000 / 3), on the safe side. */
    c.stream_us[3] = 3000;
    c.send_us = 0;
    TEST_ASSERT_EQUAL_INT(71, mcast_cost_back_pct(&c, 12600, 3, 5, 255, 128)); /* 12600 + 100 + 1333 */

    /* A plan of 4 hub streams, all sounding: the rest scaled to 4 streams sent, then the split encodes. */
    back_costs(&c);
    TEST_ASSERT_EQUAL_UINT32(4000u * 4u / 3u + 6100u, mcast_cost_plan_us(&c, 4, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT32(4000u + 6000u, mcast_cost_plan_us(&c, 3, 5, 255, 128));
}

/* The fallback's return (2026-10-26, bench-47: the S31 TDM path keeps core 0 busy): the stream's encode added to core 1
 * alone, never hoping for core 0. Stream 3 came back at "about 52 %" (the split prediction) and measured 73 %. */
static void test_fallback_return_on_core1_alone(void)
{
    mcast_cost_t c;
    mcast_cost_init(&c, true);
    TEST_ASSERT_EQUAL_INT(-1, mcast_cost_alone_add_pct(&c, 9800, 2, 64)); /* nothing measured */
    c.c1_us = 4195; /* the bench's "c1 4195 c0 7814 (max 8031) us/enc 128k, rest 3649 send 448 us" */
    c.c0_us = 7814;
    c.c0max_us = 8031;
    c.other_us = 3649;
    c.send_us = 448;
    c.enc_now = 2;
    c.sent_now = 2;
    c.stream_us[2] = 4513; /* "its encode 4513 us at 128k" */
    TEST_ASSERT_EQUAL_INT(-1, mcast_cost_alone_add_pct(&c, 9800, 16, 64));
    /* load 49 % (9800 us) + 4513 x 0.83 = 3746 + 448: 70 % -> above 65 % (margin 70 - 5): stream 3 waits */
    TEST_ASSERT_EQUAL_INT(70, mcast_cost_alone_add_pct(&c, 9800, 2, 64));
    TEST_ASSERT_TRUE(mcast_cost_back_pct(&c, 9800, 2, 5, 255, 64) < 70); /* the split hoped for core 0 */
    /* with one stream on air (35 %) it fits: 7000 + 3746 + 448 = 56 % */
    TEST_ASSERT_EQUAL_INT(56, mcast_cost_alone_add_pct(&c, 7000, 2, 64));
    /* a stream never measured costs core 1's per-encode cost: 4195 x 0.83 = 3482 */
    TEST_ASSERT_EQUAL_INT((int)((7000u + 3482u + 448u) * 100u + 19999u) / 20000, mcast_cost_alone_add_pct(&c, 7000, 5, 64));
    /* a cheap stream of its own still costs at least core 1's per-encode cost */
    c.stream_us[2] = 1000;
    TEST_ASSERT_EQUAL_INT(mcast_cost_alone_add_pct(&c, 7000, 5, 64), mcast_cost_alone_add_pct(&c, 7000, 2, 64));
}

/* One governor window at pct % of 20 ms. */
static void gov_window(mcast_gov_t *g, unsigned pct)
{
    for (unsigned k = 1; k < MCAST_GOV_WINDOW; k++) {
        TEST_ASSERT_FALSE(mcast_gov_cycle(g, pct * 200u));
    }
    TEST_ASSERT_TRUE(mcast_gov_cycle(g, pct * 200u));
}

static void test_governor_return_by_prediction(void)
{
    mcast_gov_t g;
    mcast_gov_init(&g, 0);
    mcast_gov_shed_done(&g); /* one stream shed */
    /* 60 %: not 15 points under the margin, so the calm rule would keep it off; predicted 64 % with it: back after 5 s. */
    for (int t = 0; t < 4; t++) {
        gov_window(&g, 60);
        mcast_gov_back_predict(&g, 64);
        TEST_ASSERT_EQUAL_UINT16(0, g.calm);
        TEST_ASSERT_EQUAL_UINT16((uint16_t)(t + 1), g.fit);
        TEST_ASSERT_FALSE(mcast_gov_may_return(&g));
    }
    gov_window(&g, 60);
    mcast_gov_back_predict(&g, 64);
    TEST_ASSERT_TRUE(mcast_gov_may_return(&g));
    TEST_ASSERT_EQUAL_UINT8(64, g.back_pct);

    /* 66 % predicted: within 5 points of the margin, never (the hysteresis against flapping). */
    mcast_gov_init(&g, 0);
    mcast_gov_shed_done(&g);
    for (int t = 0; t < 30; t++) {
        gov_window(&g, 50);
        mcast_gov_back_predict(&g, 66);
        TEST_ASSERT_FALSE(mcast_gov_may_return(&g));
    }
    /* A short window (here above the margin) starts the count again, whatever the prediction. At 60 % the calm rule
     * (55 %) never allows a return: what follows tests the prediction alone. */
    for (int t = 0; t < 4; t++) {
        gov_window(&g, 60);
        mcast_gov_back_predict(&g, 60);
    }
    gov_window(&g, 75);
    mcast_gov_back_predict(&g, 40);
    TEST_ASSERT_EQUAL_UINT16(0, g.fit);
    /* A window without a prediction (its cost unknown): the calm rule for that window, the count starts again. */
    for (int t = 0; t < 4; t++) {
        gov_window(&g, 60);
        mcast_gov_back_predict(&g, 60);
    }
    TEST_ASSERT_EQUAL_UINT16(4, g.fit);
    gov_window(&g, 60);
    TEST_ASSERT_FALSE(mcast_gov_may_return(&g)); /* calm rule: 60 % is not under 55 % */
    gov_window(&g, 60);
    mcast_gov_back_predict(&g, 60);
    TEST_ASSERT_EQUAL_UINT16(1, g.fit);
    /* A return: a hold and the count from zero. */
    for (int t = 0; t < 5; t++) {
        gov_window(&g, 60);
        mcast_gov_back_predict(&g, 60);
    }
    TEST_ASSERT_TRUE(mcast_gov_may_return(&g));
    mcast_gov_returned(&g);
    TEST_ASSERT_EQUAL_UINT16(0, g.fit);
    TEST_ASSERT_FALSE(mcast_gov_may_return(&g));
}

/* our case (2026-10-09 ~15:30, kit b82c5fe2, 16-language film): three streams with sound, a steady 63 %, stream 4
 * "Cinema ZH" shed and never back (the calm rule wanted 55 %). With the costs measured it comes back after 5 s when
 * the load with it is predicted under 65 %, and stays off when it would not fit. */
static void test_integ_case_steady_63(void)
{
    mcast_cost_t c;
    back_costs(&c);
    mcast_gov_t g;
    mcast_gov_init(&g, 0);
    mcast_gov_shed_done(&g);
    int back_after = -1;
    for (int t = 0; t < 120 && back_after < 0; t++) {
        gov_window(&g, 63);
        const int pct = mcast_cost_back_pct(&c, (uint32_t)g.load_pct * 200u, 3, 5, 255, 128);
        TEST_ASSERT_EQUAL_INT(65, pct);
        mcast_gov_back_predict(&g, (unsigned)pct);
        if (mcast_gov_may_return(&g)) {
            back_after = t + 1;
        }
    }
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_BACK_S, back_after);
    TEST_ASSERT_EQUAL_UINT16(0, g.calm); /* the old rule would still wait */

    /* The same load on one core only (no helper): with it about 80 %: it stays off, the film goes on with three. */
    mcast_gov_init(&g, 0);
    mcast_gov_shed_done(&g);
    for (int t = 0; t < 120; t++) {
        gov_window(&g, 63);
        mcast_gov_back_predict(&g, (unsigned)mcast_cost_back_pct(&c, (uint32_t)g.load_pct * 200u, 3, 5, 0, 128));
        TEST_ASSERT_FALSE(mcast_gov_may_return(&g));
    }
}


/* our step benchmark of 2026-10-10 04:35 (main ad81172a + mcastopusc1, after p4-usb's GDMA ring): 4 streams with
 * sound at 128k, cost 'c1 3048-3067 c0 7907-7974 (max 12936-13356) us/enc 128k, rest 1740-1805', and the shortest-cycle
 * rule gave core 0 one encode per frame, whose 2.6 x cost made the audio path late. */
static void bench_1004(mcast_cost_t *c, unsigned margin_pct)
{
    mcast_cost_init(c, true);
    mcast_cost_rule(c, margin_pct, 5);
    c->c1_us = 3067;
    c->c0_us = 7974;
    c->c0max_us = 13356;
    c->other_us = 1805;
    c->c1peak_us = 3400;     /* assumed: the worst cycle per encode and the worst rest were not logged before */
    c->other_peak_us = 2300;
    c->enc_now = 4;
    c->sent_now = 4;
}

static void test_core1_first(void)
{
    mcast_cost_t c;
    bench_1004(&c, 0); /* no margin: the shortest cycle, as on the bench */
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 3, 5, 255, 128)); /* 8074 against 9201: 1.1 ms gained */

    bench_1004(&c, 70);
    TEST_ASSERT_EQUAL_UINT32(14000, c.margin_us);
    TEST_ASSERT_EQUAL_UINT32(1805 + 3 * 3067, mcast_cost_alone_us(&c, 3, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 1, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 2, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 3, 5, 255, 128)); /* 11.0 ms: core 1 alone */
    /* four: 1805 + 4 x 3067 = 14073 us, 73 us over the 70 % margin: one to core 0 (the overflow), 3 + 1 = 11.0 ms */
    TEST_ASSERT_EQUAL_UINT32(14073, mcast_cost_alone_us(&c, 4, 128));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 96)); /* at 96k: 13.0 ms, alone */
    /* a little cheaper (core 1 3000, rest 1700): 13.7 ms, worst 2300 + 4 x 3400 = 15.9 ms: all four on core 1 */
    c.c1_us = 3000;
    c.other_us = 1700;
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 128));
    /* ... but core 1's worst cycle of the last seconds counts too: 5 ms per encode once -> 22.3 ms: overflow */
    c.c1peak_us = 5000;
    TEST_ASSERT_EQUAL_UINT32(2300 + 4 * 5000, mcast_cost_alone_peak_us(&c, 4, 128));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 4, 5, 255, 128)); /* 2300 + 3 x 5000 = 17.3 ms worst */
    /* the same at an 80 % margin (bench variant mcastgov80): our four stay on core 1 */
    bench_1004(&c, 80);
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 5, 5, 255, 128)); /* 17.1 ms: one over */

    /* Overflow takes the fewest that fit: at 3 ms on each core (margin 70 %, rest 1 ms) four fit alone (13 ms), six
     * go 4 + 2 (5 + 1 is 16 ms). Nine fit nowhere: the shortest cycle, 5 + 4 (core 0's worst 4 x 3 ms within 14 ms). */
    mcast_cost_init(&c, true);
    mcast_cost_rule(&c, 70, 16);
    c.c1_us = c.c0_us = c.c0max_us = 3000;
    c.other_us = 1000;
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 16, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 6, 16, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(4, mcast_cost_split(&c, 9, 16, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 6, 16, 0, 128));   /* no helper */
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 6, 5, 1, 128));    /* core 1's cap, the helper one: 5 + 1, over */

    /* Nothing measured yet: a 2 ms guess, worst 4/3: up to six alone, so the helper is not even created for them. */
    mcast_cost_init(&c, true);
    mcast_cost_rule(&c, 70, 16);
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 16, 255, 128));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 6, 16, 255, 128));
    TEST_ASSERT_TRUE(mcast_cost_split(&c, 8, 16, 255, 128) > 0);
}

/* The worst cycle per core-1 encode, the worst rest, the cycles with a core-0 job, and the rest after a late job. */
static void test_core1_first_measures(void)
{
    mcast_cost_t c;
    mcast_cost_init(&c, true);
    mcast_cost_rule(&c, 70, 5);
    for (unsigned k = 0; k < MCAST_COST_WINDOW; k++) {
        const uint32_t us = k == 7 ? 4000u : 3000u; /* one cycle of two slow encodes */
        mcast_cost_encode(&c, 0, 1, us, 128);
        mcast_cost_encode(&c, 1, 1, us, 128);
        if (k < 10) {
            mcast_cost_encode(&c, 2, 0, 8000, 128); /* core 0 in 10 cycles */
        }
        (void)mcast_cost_cycle(&c, k == 20 ? 2500u : 1500u, 3, 3);
    }
    TEST_ASSERT_EQUAL_UINT32(3020, c.c1_us);
    TEST_ASSERT_EQUAL_UINT32(4000, c.c1peak_us);
    TEST_ASSERT_EQUAL_UINT32(1520, c.other_us);
    TEST_ASSERT_EQUAL_UINT32(2500, c.other_peak_us);
    TEST_ASSERT_EQUAL_UINT8(10, c.c0_cycles);
    TEST_ASSERT_EQUAL_UINT16(128, c.kbps);

    /* A late job: no core-0 job for 10 s, then 20, 40 ... 320 s; 5 calm minutes start it at 10 s again. */
    c.c0_us = c.c0max_us = 3000;
    c.c1_us = c.c1peak_us = 6000;
    TEST_ASSERT_EQUAL_UINT8(2, mcast_cost_split(&c, 4, 5, 255, 128)); /* 4 x 6000 + 1520: over: 2 + 2 */
    mcast_cost_late0(&c, 2, 128);
    for (unsigned t = 0; t < 10; t++) {
        TEST_ASSERT_EQUAL_UINT8(0, mcast_cost_split(&c, 4, 5, 255, 128));
        TEST_ASSERT_EQUAL_UINT8(1, mcast_cost_split(&c, 6, 5, 255, 128)); /* core 1's cap still forces one */
        cost_window(&c, 4, 6000, 1500, 4, 300);
    }
    TEST_ASSERT_EQUAL_UINT16(0, c.rest0_s);
    for (unsigned j = 2; j <= 7; j++) {
        mcast_cost_late0(&c, 1, 128);
    }
    TEST_ASSERT_EQUAL_UINT16(MCAST_COST_REST0_MAX_S, c.rest0_s);
    for (unsigned t = 0; t < MCAST_COST_CALM0_S; t++) {
        cost_window(&c, 4, 6000, 1500, 4, 300);
    }
    mcast_cost_late0(&c, 1, 128);
    TEST_ASSERT_EQUAL_UINT16(MCAST_COST_REST0_S, c.rest0_s);
}

static void test_core1_first_line(void)
{
    mcast_cost_t c;
    bench_1004(&c, 70);
    c.kbps = 128;
    c.c0_cycles = 50;
    char line[MCAST_COST_LINE_CAP];
    mcast_cost_line(&c, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("c1 3067 c0 7974 (max 13356) us/enc 128k, rest 1805 send 0 us, enc 4 sent 4/cycle, late0 0, "
                             "core 1 first: 4 at 128k alone 14.1 ms (worst 15.9) over 14.0/18.0: 1 to core 0, core 0 in "
                             "50/50 cycles",
                             line);
    c.c1_us = 3000;
    c.other_us = 1700;
    c.c1peak_us = 3500;
    c.other_peak_us = 2400;
    c.c0_cycles = 0;
    c.rest0_s = 30;
    mcast_cost_line(&c, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("c1 3000 c0 7974 (max 13356) us/enc 128k, rest 1700 send 0 us, enc 4 sent 4/cycle, late0 0, "
                             "core 1 first: 4 at 128k alone 13.7 ms (worst 16.4) fits 14.0/18.0: 0 to core 0, core 0 in "
                             "0/50 cycles, core 0 resting 30 s",
                             line);
    TEST_ASSERT_TRUE(strlen(line) < MCAST_COST_LINE_CAP - 1);
}

void run_mcast_cost_tests(void)
{
    RUN_TEST(test_cost_bitrate_scale);
    RUN_TEST(test_cost_estimates_per_second);
    RUN_TEST(test_cost_split);
    RUN_TEST(test_cost_late_core0_moves_work_back);
    RUN_TEST(test_cost_predictions);
    RUN_TEST(test_fallback_return_on_core1_alone);
    RUN_TEST(test_governor_return_by_prediction);
    RUN_TEST(test_integ_case_steady_63);
    RUN_TEST(test_core1_first);
    RUN_TEST(test_core1_first_measures);
    RUN_TEST(test_core1_first_line);
}
