/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The film audio plan (ADR-0025, docs/multicast.md "Film audio plan: sixteen streams, quality steps, airtime guard"):
 * sixteen default streams, the quality steps, the airtime model and the guard.
 */
#include "net_proto.h"
#include "unity.h"

#include <string.h>

_Static_assert(NP_MAX_STREAMS == NP_LAPTOP_MAX_STREAMS, "one stream numbering on every wire");
_Static_assert(NP_DIRECT_MAX_STREAMS >= NP_MAX_STREAMS, "every stream fits the direct-copy table");

static void test_sixteen_default_streams(void)
{
    /* The first four are the phone-only defaults of 2026-10-05, unchanged. */
    TEST_ASSERT_EQUAL_MEMORY(np_default_phone_streams, np_default_phone_streams_all, sizeof np_default_phone_streams);
    np_mcast_stream_t all[NP_MAX_STREAMS];
    memcpy(all, np_default_streams, sizeof np_default_streams);
    memcpy(all + NP_DEFAULT_STREAM_COUNT, np_default_phone_streams_all, sizeof np_default_phone_streams_all);
    TEST_ASSERT_EQUAL_INT(NP_MCAST_OK, np_mcast_check_plan(all, NP_MAX_STREAMS));
    for (int i = 0; i < NP_DEFAULT_PHONE_STREAM_COUNT_ALL; i++) {
        TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 5 + i), np_default_phone_streams_all[i].group);
        TEST_ASSERT_EQUAL_UINT16(5012 + 2 * i, np_default_phone_streams_all[i].port);
    }
    all[15].port = all[4].port;
    TEST_ASSERT_EQUAL_INT(NP_MCAST_DUPLICATE, np_mcast_check_plan(all, NP_MAX_STREAMS));
}

static void test_quality_table(void)
{
    static const uint16_t want[NP_MAX_STREAMS + 1] = {128, 128, 128, 128, 128, 96, 96, 64, 64,
                                                      64,  64,  64,  64,  64,  64,  64, 64};
    for (unsigned n = 0; n <= NP_MAX_STREAMS; n++) {
        TEST_ASSERT_EQUAL_UINT16(want[n], np_quality_auto_kbps(n));
    }
    TEST_ASSERT_TRUE(np_quality_kbps_ok(64) && np_quality_kbps_ok(96) && np_quality_kbps_ok(128));
    TEST_ASSERT_FALSE(np_quality_kbps_ok(0) || np_quality_kbps_ok(100) || np_quality_kbps_ok(160));
    TEST_ASSERT_EQUAL_UINT16(96, np_quality_step_down(128));
    TEST_ASSERT_EQUAL_UINT16(64, np_quality_step_down(96));
    TEST_ASSERT_EQUAL_UINT16(64, np_quality_step_down(64));
    TEST_ASSERT_EQUAL_UINT16(96, np_quality_step_down(160));
    TEST_ASSERT_EQUAL_UINT16(64, np_quality_step_down(80));
    TEST_ASSERT_EQUAL_UINT16(48, np_quality_step_down(48));
    TEST_ASSERT_EQUAL_STRING("build", np_quality_reason_name(NP_QUALITY_REASON_BUILD));
    TEST_ASSERT_EQUAL_STRING("cpu", np_quality_reason_name(NP_QUALITY_REASON_CPU));
    TEST_ASSERT_EQUAL_STRING("airtime", np_quality_reason_name(NP_QUALITY_REASON_AIRTIME));
    TEST_ASSERT_EQUAL_STRING("forced", np_quality_reason_name(NP_QUALITY_REASON_FORCED));
    TEST_ASSERT_NULL(np_quality_reason_name(4));
}

static void test_airtime_model(void)
{
    /* ADR-0025's figures: about 2.25 %, 2.8 %, 3.3 % per stream and send. */
    TEST_ASSERT_EQUAL_UINT32(442, np_airtime_packet_us(64));
    TEST_ASSERT_EQUAL_UINT32(550, np_airtime_packet_us(96));
    TEST_ASSERT_EQUAL_UINT32(654, np_airtime_packet_us(128));
    TEST_ASSERT_EQUAL_UINT32(0, np_airtime_packet_us(0));
    TEST_ASSERT_EQUAL_UINT32(0, np_airtime_packet_us(NP_AIRTIME_KBPS_MAX + 1));
    TEST_ASSERT_TRUE(np_airtime_packet_us(NP_AIRTIME_KBPS_MAX) > 0);
    TEST_ASSERT_EQUAL_UINT16(262, np_airtime_permille(4, 128, 0, 0, 2));
    TEST_ASSERT_EQUAL_UINT16(354, np_airtime_permille(8, 64, 0, 0, 2));
    TEST_ASSERT_EQUAL_UINT16(877, np_airtime_permille(8, 64, 8, 128, 2));
    TEST_ASSERT_EQUAL_UINT16(0, np_airtime_permille(0, 128, 0, 128, 2));
}

static np_quality_t plan(uint8_t hub, uint8_t laptop, bool dbl, uint16_t quality, uint16_t limit)
{
    np_quality_in_t in = {hub, laptop, dbl, quality, limit, 0, 0, 0};
    np_quality_t q;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    return q;
}

static void test_quality_plan_by_streams(void)
{
    np_quality_t q = plan(4, 0, true, 0, 0); /* our default: passes the 30 % limit */
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT16(0, q.laptop_kbps);
    TEST_ASSERT_FALSE(q.single_send || q.over);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_CPU, q.reason);
    TEST_ASSERT_EQUAL_UINT16(262, q.airtime_permille);
    TEST_ASSERT_EQUAL_UINT16(NP_AIRTIME_LIMIT_DEFAULT, q.limit_permille);

    q = plan(5, 0, true, 0, 0);
    TEST_ASSERT_EQUAL_UINT16(96, q.hub_kbps);
    TEST_ASSERT_FALSE(q.single_send);

    q = plan(6, 0, true, 0, 0); /* lever 1: single send, the bitrate stays the table's */
    TEST_ASSERT_EQUAL_UINT16(96, q.hub_kbps);
    TEST_ASSERT_TRUE(q.single_send);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_CPU, q.reason);
    TEST_ASSERT_EQUAL_UINT16(330, q.airtime_step_permille);
    TEST_ASSERT_EQUAL_UINT16(165, q.airtime_permille);

    q = plan(6, 0, false, 0, 0); /* double send off in the profile: nothing to do */
    TEST_ASSERT_FALSE(q.single_send);
    TEST_ASSERT_EQUAL_UINT16(165, q.airtime_permille);

    q = plan(4, 5, true, 0, 0);
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT16(128, q.laptop_kbps);
    TEST_ASSERT_TRUE(q.single_send);
    TEST_ASSERT_EQUAL_UINT16(294, q.airtime_permille);
}

static void test_quality_plan_guard_lowers_and_reports(void)
{
    /* The laptop's 128 is the higher bitrate: it goes down first, to 64, and the plan is still over. */
    np_quality_t q = plan(8, 8, true, 0, 0);
    TEST_ASSERT_EQUAL_UINT16(64, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT16(64, q.laptop_kbps);
    TEST_ASSERT_EQUAL_UINT16(128, q.laptop_step_kbps);
    TEST_ASSERT_TRUE(q.single_send && q.over);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_CPU, q.reason); /* 64 is the hub's own step */
    TEST_ASSERT_EQUAL_UINT16(354, q.airtime_permille);

    q = plan(4, 12, true, 0, 0); /* equal bitrates go down together */
    TEST_ASSERT_EQUAL_UINT16(64, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT16(64, q.laptop_kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_AIRTIME, q.reason);
    TEST_ASSERT_TRUE(q.over);

    q = plan(4, 6, true, 128, 0);
    TEST_ASSERT_EQUAL_UINT16(96, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT16(96, q.laptop_kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_AIRTIME, q.reason);
    TEST_ASSERT_FALSE(q.over);
    TEST_ASSERT_EQUAL_UINT16(275, q.airtime_permille);

    q = plan(8, 0, true, 128, 0); /* forced: single send is enough */
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_FORCED, q.reason);
    TEST_ASSERT_TRUE(q.single_send);

    q = plan(4, 0, true, 64, 0);
    TEST_ASSERT_EQUAL_UINT16(64, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_FORCED, q.reason);
    TEST_ASSERT_FALSE(q.single_send);

    q = plan(4, 0, true, 0, 250); /* a stricter venue limit: single send */
    TEST_ASSERT_TRUE(q.single_send);
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_kbps);

    q = plan(8, 8, true, 0, 1000); /* the guard off */
    TEST_ASSERT_FALSE(q.single_send || q.over);
    TEST_ASSERT_EQUAL_UINT16(128, q.laptop_kbps);
    TEST_ASSERT_EQUAL_UINT16(877, q.airtime_permille);

    q = plan(0, 4, true, 0, 0); /* only the laptop: its streams are lowered, the hub's step is not touched */
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_kbps);
    TEST_ASSERT_EQUAL_UINT16(128, q.laptop_kbps);

    q = plan(0, 0, true, 0, 0);
    TEST_ASSERT_EQUAL_UINT16(0, q.airtime_permille);
}

/* The access points' multicast rate (added 2026-10-25): the same packet at 4 x Mbit/s data bits a symbol. */
static void test_air_rate_model(void)
{
    static const unsigned ok[] = {6, 9, 12, 18, 24, 36, 48, 54};
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        TEST_ASSERT_TRUE(np_air_rate_ok(ok[i]));
    }
    TEST_ASSERT_FALSE(np_air_rate_ok(0) || np_air_rate_ok(1) || np_air_rate_ok(11) || np_air_rate_ok(5) ||
                      np_air_rate_ok(65) || np_air_rate_ok(72));
    for (unsigned k = 0; k <= NP_AIRTIME_KBPS_MAX + 1; k += 32) { /* 6 Mbit/s and 0 = the model of 2026-10-07 */
        TEST_ASSERT_EQUAL_UINT32(np_airtime_packet_us(k), np_airtime_packet_us_at(k, 6));
        TEST_ASSERT_EQUAL_UINT32(np_airtime_packet_us(k), np_airtime_packet_us_at(k, 0));
    }
    TEST_ASSERT_EQUAL_UINT32(282, np_airtime_packet_us_at(64, 12));
    TEST_ASSERT_EQUAL_UINT32(338, np_airtime_packet_us_at(96, 12));
    TEST_ASSERT_EQUAL_UINT32(390, np_airtime_packet_us_at(128, 12));
    TEST_ASSERT_EQUAL_UINT32(202, np_airtime_packet_us_at(64, 24));
    TEST_ASSERT_EQUAL_UINT32(230, np_airtime_packet_us_at(96, 24));
    TEST_ASSERT_EQUAL_UINT32(258, np_airtime_packet_us_at(128, 24));
    TEST_ASSERT_EQUAL_UINT32(478, np_airtime_packet_us_at(128, 9));
    TEST_ASSERT_EQUAL_UINT32(302, np_airtime_packet_us_at(128, 18));
    TEST_ASSERT_EQUAL_UINT32(182, np_airtime_packet_us_at(128, 54));
    TEST_ASSERT_EQUAL_UINT32(0, np_airtime_packet_us_at(128, 11));
    TEST_ASSERT_EQUAL_UINT32(0, np_airtime_packet_us_at(0, 24));
    TEST_ASSERT_EQUAL_UINT32(0, np_airtime_packet_us_at(NP_AIRTIME_KBPS_MAX + 1, 24));
    /* Sixteen streams at 128 kbit/s, one send: 52.3 % at 6, 31.2 % at 12, 20.6 % at 24 Mbit/s. */
    TEST_ASSERT_EQUAL_UINT16(523, np_airtime_permille_at(0, 128, 16, 128, 1, 6));
    TEST_ASSERT_EQUAL_UINT16(523, np_airtime_permille(0, 128, 16, 128, 1));
    TEST_ASSERT_EQUAL_UINT16(312, np_airtime_permille_at(0, 128, 16, 128, 1, 12));
    TEST_ASSERT_EQUAL_UINT16(206, np_airtime_permille_at(16, 128, 0, 0, 1, 24));
    TEST_ASSERT_EQUAL_UINT16(0, np_airtime_permille_at(16, 128, 0, 0, 1, 7));
}

static np_quality_t plan_at(uint8_t hub, uint8_t laptop, bool dbl, uint8_t rate)
{
    np_quality_in_t in = {hub, laptop, dbl, 0, 0, rate, 0, 0};
    np_quality_t q;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    return q;
}

/* The kit of 2026-10-25: sixteen phone streams from the encoder card (the laptop's class), double send in the profile. */
static void test_quality_plan_at_the_venue_rate(void)
{
    np_quality_t q = plan_at(0, 16, true, 6); /* today's model: 64 kbit/s and still over (35.4 %) */
    TEST_ASSERT_EQUAL_UINT16(64, q.laptop_kbps);
    TEST_ASSERT_TRUE(q.single_send && q.over);
    TEST_ASSERT_EQUAL_UINT16(354, q.airtime_permille);

    q = plan_at(0, 16, true, 12); /* 96 kbit/s, single send, 27.0 % */
    TEST_ASSERT_EQUAL_UINT16(96, q.laptop_kbps);
    TEST_ASSERT_TRUE(q.single_send);
    TEST_ASSERT_FALSE(q.over);
    TEST_ASSERT_EQUAL_UINT16(270, q.airtime_permille);

    q = plan_at(0, 16, true, 24); /* all sixteen at 128 kbit/s, single send, 20.6 % */
    TEST_ASSERT_EQUAL_UINT16(128, q.laptop_kbps);
    TEST_ASSERT_EQUAL_UINT16(128, q.laptop_step_kbps);
    TEST_ASSERT_TRUE(q.single_send);
    TEST_ASSERT_FALSE(q.over);
    TEST_ASSERT_EQUAL_UINT16(413, q.airtime_step_permille);
    TEST_ASSERT_EQUAL_UINT16(206, q.airtime_permille);

    q = plan_at(0, 16, false, 24); /* double send off: nothing to do */
    TEST_ASSERT_FALSE(q.single_send || q.over);
    TEST_ASSERT_EQUAL_UINT16(206, q.airtime_permille);

    q = plan_at(4, 0, true, 24); /* the four broadcasts keep double send at any rate */
    TEST_ASSERT_FALSE(q.single_send);
    TEST_ASSERT_EQUAL_UINT16(103, q.airtime_permille);

    q = plan_at(8, 8, true, 0); /* 0 = 6 Mbit/s: the plans of 2026-10-07 unchanged */
    np_quality_t q6 = plan(8, 8, true, 0, 0);
    TEST_ASSERT_EQUAL_MEMORY(&q6, &q, sizeof q);
}

static void test_quality_plan_refuses(void)
{
    np_quality_t q;
    memset(&q, 0xA5, sizeof q);
    np_quality_in_t in = {8, 9, true, 0, 0, 0, 0, 0};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, &q));
    TEST_ASSERT_EQUAL_UINT16(0, q.hub_kbps);
    in = (np_quality_in_t){4, 0, true, 100, 0, 0, 0, 0};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, &q));
    in = (np_quality_in_t){4, 0, true, 0, 0, 11, 0, 0}; /* not an OFDM rate */
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, &q));
    in = (np_quality_in_t){4, 0, true, 100, 0, 0, 0, 0};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(NULL, &q));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, NULL));
}

/* Stereo (ADR-0036): a stereo stream counts as cost / 10 mono encodes in the table; the airtime does not change. */
static void test_quality_plan_counts_stereo(void)
{
    TEST_ASSERT_EQUAL_UINT(40, np_encode_units_x10(4, 0, 0));
    TEST_ASSERT_EQUAL_UINT(60, np_encode_units_x10(2, 2, 0)); /* the default 2.0 */
    TEST_ASSERT_EQUAL_UINT(50, np_encode_units_x10(2, 2, 15));
    TEST_ASSERT_EQUAL_UINT(20, np_encode_units_x10(0, 1, NP_STEREO_COST_X10_DEFAULT));

    /* 0 stereo: byte for byte the plan of before, with the units filled in */
    np_quality_in_t in = {6, 2, true, 0, 0, 0, 0, 0};
    np_quality_t q0, q;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q0));
    np_quality_t old = plan(6, 2, true, 0, 0);
    TEST_ASSERT_EQUAL_MEMORY(&old, &q0, sizeof q0);
    TEST_ASSERT_EQUAL_UINT16(60, q0.hub_units_x10);
    TEST_ASSERT_EQUAL_UINT8(NP_STEREO_COST_X10_DEFAULT, q0.stereo_cost_x10);

    /* 4 by the hub, 2 of them stereo: 6 encodes -> 96 instead of 128; the airtime of 4 streams at 96 */
    in = (np_quality_in_t){4, 0, true, 0, 0, 0, 2, 0};
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    TEST_ASSERT_EQUAL_UINT16(60, q.hub_units_x10);
    TEST_ASSERT_EQUAL_UINT16(96, q.hub_step_kbps);
    TEST_ASSERT_EQUAL_UINT16(np_airtime_permille(4, 96, 0, 0, 2), q.airtime_step_permille);
    /* ... with a measured 1.5: 5 encodes -> 96; 1.2: 4.4 rounds up to 5 -> 96; 1.0: 4 -> 128 */
    in.stereo_cost_x10 = 15;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    TEST_ASSERT_EQUAL_UINT16(50, q.hub_units_x10);
    TEST_ASSERT_EQUAL_UINT16(96, q.hub_step_kbps);
    in.stereo_cost_x10 = 12;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    TEST_ASSERT_EQUAL_UINT16(44, q.hub_units_x10);
    TEST_ASSERT_EQUAL_UINT16(96, q.hub_step_kbps);
    in.stereo_cost_x10 = 10;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_step_kbps);

    /* forced quality: the units are counted, the step is the forced one */
    in = (np_quality_in_t){4, 0, true, 128, 0, 0, 4, 0};
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
    TEST_ASSERT_EQUAL_UINT16(80, q.hub_units_x10);
    TEST_ASSERT_EQUAL_UINT16(128, q.hub_step_kbps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_FORCED, q.reason);

    /* refused: more stereo than hub streams, a cost outside 1.0..4.0 */
    in = (np_quality_in_t){2, 4, true, 0, 0, 0, 3, 0};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, &q));
    in = (np_quality_in_t){4, 0, true, 0, 0, 0, 1, 9};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, &q));
    in.stereo_cost_x10 = 41;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_quality_plan(&in, &q));
    in.stereo_cost_x10 = 40;
    TEST_ASSERT_EQUAL_INT(0, np_quality_plan(&in, &q));
}

void run_net_proto_quality_tests(void)
{
    RUN_TEST(test_quality_plan_counts_stereo);
    RUN_TEST(test_sixteen_default_streams);
    RUN_TEST(test_quality_table);
    RUN_TEST(test_airtime_model);
    RUN_TEST(test_quality_plan_by_streams);
    RUN_TEST(test_quality_plan_guard_lowers_and_reports);
    RUN_TEST(test_quality_plan_refuses);
    RUN_TEST(test_air_rate_model);
    RUN_TEST(test_quality_plan_at_the_venue_rate);
}
