/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The phone streams' quality (ADR-0025, docs/multicast.md "Film audio plan: sixteen streams, quality steps, airtime
 * guard"): the step per plan, the airtime guard's single send, the overload guard during a film and the shed.
 */
#include "mcast_quality.h"
#include "unity.h"

#include <string.h>

/* n cycles of the hub's encoders, the first `over` of them over 20 ms; returns how many lowered the step. */
static unsigned cycles(mcast_quality_t *q, unsigned n, unsigned over)
{
    unsigned lowered = 0;
    for (unsigned c = 0; c < n; c++) {
        lowered += mcast_quality_cycle(q, c < over) ? 1u : 0u;
    }
    return lowered;
}

static void test_quality_step_per_plan(void)
{
    mcast_quality_t q;
    mcast_quality_init(&q, true, 64, 0);
    TEST_ASSERT_EQUAL_UINT16(NP_AIRTIME_LIMIT_DEFAULT, q.limit_permille);
    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 4, 0, true, 0)); /* the four broadcasts: 128, double send */
    TEST_ASSERT_EQUAL_UINT16(128, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_CPU, q.reason);
    TEST_ASSERT_TRUE(mcast_quality_double_send(&q, true));
    TEST_ASSERT_FALSE(mcast_quality_double_send(&q, false));
    TEST_ASSERT_EQUAL_UINT16(0, mcast_quality_laptop_kbps(&q));
    char line[MCAST_QUALITY_LOG_CAP];
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("4 by the hub, 0 by the laptop: 128 kbit/s (cpu), double send, airtime 26.2 % (limit 30 %)",
                             line);

    TEST_ASSERT_FALSE(mcast_quality_plan(&q, 4, 0, true, 0)); /* the same plan: nothing new */

    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 6, 0, true, 0)); /* six: 96 and single send */
    TEST_ASSERT_EQUAL_UINT16(96, q.kbps);
    TEST_ASSERT_FALSE(mcast_quality_double_send(&q, true));
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("6 by the hub, 0 by the laptop: 96 kbit/s (cpu), single send (airtime guard), airtime "
                             "16.5 % (limit 30 %)",
                             line);

    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 4, 12, true, 0)); /* sixteen versions: both at 64, over */
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_AIRTIME, q.reason);
    TEST_ASSERT_EQUAL_UINT16(64, mcast_quality_laptop_kbps(&q));
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("4 by the hub, 12 by the laptop: 64 kbit/s (airtime), single send (airtime guard), "
                             "airtime 35.4 % (limit 30 %), laptop 64 kbit/s, OVER the airtime limit",
                             line);

    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 4, 0, true, 64)); /* forced */
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_FORCED, q.reason);
    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 4, 0, true, 100)); /* not a step: auto */
    TEST_ASSERT_EQUAL_UINT16(128, q.kbps);
    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 4, 0, false, 0)); /* double send off is another plan */
}

static void test_quality_overload_lowers_then_sheds(void)
{
    mcast_quality_t q;
    mcast_quality_init(&q, true, 64, 0);
    mcast_quality_plan(&q, 4, 0, true, 0);
    TEST_ASSERT_EQUAL_UINT(0, cycles(&q, MCAST_QUALITY_WINDOW, MCAST_QUALITY_TRIP - 1)); /* 2 over: fine */
    TEST_ASSERT_EQUAL_UINT16(128, q.kbps);
    TEST_ASSERT_FALSE(mcast_quality_shed(&q));
    TEST_ASSERT_EQUAL_UINT(1, cycles(&q, MCAST_QUALITY_WINDOW, MCAST_QUALITY_TRIP)); /* one step a window */
    TEST_ASSERT_EQUAL_UINT16(96, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(1, q.overload_steps);
    TEST_ASSERT_FALSE(mcast_quality_shed(&q)); /* a step is left: lower first */
    TEST_ASSERT_EQUAL_UINT(1, cycles(&q, MCAST_QUALITY_WINDOW, 10));
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_CPU, q.reason);
    TEST_ASSERT_FALSE(mcast_quality_shed(&q)); /* lowered in the window just ended */
    TEST_ASSERT_EQUAL_UINT(0, cycles(&q, MCAST_QUALITY_WINDOW, 10)); /* nothing left to lower */
    TEST_ASSERT_TRUE(mcast_quality_shed(&q));
    char line[MCAST_QUALITY_LOG_CAP];
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("4 by the hub, 0 by the laptop: 64 kbit/s (cpu), double send, airtime 26.2 % (limit "
                             "30 %), lowered 2 steps (overload)",
                             line);
    TEST_ASSERT_EQUAL_UINT(0, cycles(&q, MCAST_QUALITY_WINDOW, 0)); /* a quiet second: no shed, the step stays */
    TEST_ASSERT_FALSE(mcast_quality_shed(&q));
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);

    /* The same plan for the next film keeps the lowered step; another plan starts from its own. */
    TEST_ASSERT_FALSE(mcast_quality_plan(&q, 4, 0, true, 0));
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 5, 0, true, 0));
    TEST_ASSERT_EQUAL_UINT16(96, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(0, q.overload_steps);
}

static void test_quality_without_steps(void)
{
    mcast_quality_t q;
    mcast_quality_init(&q, false, 64, 250);
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_BUILD, q.reason);
    mcast_quality_plan(&q, 8, 0, true, 128); /* the profile's quality is not taken, the guard is off */
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_BUILD, q.reason);
    TEST_ASSERT_TRUE(mcast_quality_double_send(&q, true));
    TEST_ASSERT_EQUAL_UINT16(354, q.q.airtime_permille); /* informs */
    TEST_ASSERT_EQUAL_UINT(0, cycles(&q, MCAST_QUALITY_WINDOW, 10)); /* nothing to lower: shed */
    TEST_ASSERT_TRUE(mcast_quality_shed(&q));
}

/* The kit of 2026-10-25 (bench step B, a request 05:44): sixteen streams from the encoder card are counted as the
 * card's, asked at the guard's bitrate, and the venue's multicast rate decides how much fits. */
static void test_quality_card_streams_and_the_venue_rate(void)
{
    mcast_quality_t q;
    mcast_quality_init(&q, true, 64, 0);
    TEST_ASSERT_EQUAL_UINT8(6, q.rate_mbps);
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 0, 0, 16, true, 0)); /* 6 Mbit/s: 64 kbit/s and still over */
    TEST_ASSERT_EQUAL_UINT16(64, mcast_quality_card_kbps(&q));
    TEST_ASSERT_EQUAL_UINT16(0, mcast_quality_laptop_kbps(&q)); /* no laptop streams: the laptop is not asked */
    TEST_ASSERT_FALSE(mcast_quality_double_send(&q, true));
    char line[MCAST_QUALITY_LOG_CAP];
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("0 by the hub, 0 by the laptop, 16 by the encoder card: 128 kbit/s (cpu), single send "
                             "(airtime guard), airtime 35.4 % (limit 30 %), encoder card 64 kbit/s, OVER the airtime "
                             "limit",
                             line);

    TEST_ASSERT_TRUE(mcast_quality_set_rate(&q, 24)); /* the venue sends multicast at 24 Mbit/s: a new plan */
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 0, 0, 16, true, 0));
    TEST_ASSERT_EQUAL_UINT16(128, mcast_quality_card_kbps(&q));
    TEST_ASSERT_FALSE(q.q.over);
    TEST_ASSERT_EQUAL_UINT16(206, q.q.airtime_permille);
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("0 by the hub, 0 by the laptop, 16 by the encoder card: 128 kbit/s (cpu), single send "
                             "(airtime guard), airtime 20.6 % (limit 30 %, multicast 24 Mbit/s), encoder card 128 kbit/s",
                             line);
    TEST_ASSERT_FALSE(mcast_quality_plan_card(&q, 0, 0, 16, true, 0)); /* the same plan */

    TEST_ASSERT_FALSE(mcast_quality_set_rate(&q, 11)); /* not an OFDM rate: unchanged */
    TEST_ASSERT_EQUAL_UINT8(24, q.rate_mbps);
    TEST_ASSERT_TRUE(mcast_quality_set_rate(&q, 12));
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 0, 0, 16, true, 0)); /* 12 Mbit/s: 96 kbit/s fits */
    TEST_ASSERT_EQUAL_UINT16(96, mcast_quality_card_kbps(&q));
    TEST_ASSERT_EQUAL_UINT16(270, q.q.airtime_permille);
    TEST_ASSERT_FALSE(q.q.over);

    /* Mixed sources at 24 Mbit/s: the laptop and the card share the laptop class's bitrate, named apart. */
    TEST_ASSERT_TRUE(mcast_quality_set_rate(&q, 24));
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 4, 2, 10, true, 0));
    TEST_ASSERT_EQUAL_UINT16(128, mcast_quality_laptop_kbps(&q));
    TEST_ASSERT_EQUAL_UINT16(128, mcast_quality_card_kbps(&q));
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("4 by the hub, 2 by the laptop, 10 by the encoder card: 128 kbit/s (cpu), single send "
                             "(airtime guard), airtime 20.6 % (limit 30 %, multicast 24 Mbit/s), laptop 128 kbit/s, "
                             "encoder card 128 kbit/s",
                             line);
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 4, 12, 0, true, 0)); /* the same total, other sources: a new plan */
    TEST_ASSERT_EQUAL_UINT16(0, mcast_quality_card_kbps(&q));
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 8, 4, 8, true, 0)); /* more than sixteen: the card's are cut */
    TEST_ASSERT_EQUAL_UINT8(4, q.card);
    TEST_ASSERT_EQUAL_UINT8(8, q.in.laptop_streams); /* 4 from the laptop + 4 from the card */

    /* The card lost: its streams go back to the hub (8 by the hub at 64): the card is not asked. */
    TEST_ASSERT_TRUE(mcast_quality_set_rate(&q, 0)); /* 0 = 6 Mbit/s */
    TEST_ASSERT_TRUE(mcast_quality_plan_card(&q, 8, 0, 0, true, 0));
    TEST_ASSERT_EQUAL_UINT16(0, mcast_quality_card_kbps(&q));
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    mcast_quality_line(&q, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("8 by the hub, 0 by the laptop: 64 kbit/s (cpu), single send (airtime guard), airtime "
                             "17.7 % (limit 30 %)",
                             line);

    /* No quality steps: the estimate informs at the rate too. */
    mcast_quality_init(&q, false, 64, 0);
    TEST_ASSERT_TRUE(mcast_quality_set_rate(&q, 24));
    mcast_quality_plan_card(&q, 0, 0, 16, true, 0);
    TEST_ASSERT_EQUAL_UINT16(413, q.q.airtime_permille); /* 128 kbit/s, double send, at 24 Mbit/s */
}

void run_mcast_quality_tests(void)
{
    RUN_TEST(test_quality_step_per_plan);
    RUN_TEST(test_quality_overload_lowers_then_sheds);
    RUN_TEST(test_quality_without_steps);
    RUN_TEST(test_quality_card_streams_and_the_venue_rate);
}
