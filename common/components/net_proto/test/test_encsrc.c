/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Encoder-card streams (ADR-0035, docs/multicast.md "Encoder-card streams"): which source sends each stream at a plan,
 * when the card goes during a film and when it comes back (idle roles only); the laptop wire keeps values 0..3.
 */
#include "net_proto.h"
#include "unity.h"

#include <string.h>

#define ALL16  0xFFFFu
#define FEEDS8 0x00FFu

static np_encsrc_in_t in_plan(uint16_t sent, bool encoder, bool laptop_on, uint8_t k)
{
    np_encsrc_in_t in;
    memset(&in, 0, sizeof in);
    in.sent = sent;
    in.hub_feeds = FEEDS8;
    in.enc_feeds = ALL16;
    in.k = k;
    in.laptop_on = laptop_on;
    in.encoder = encoder;
    in.moment = NP_ENCSRC_PLAN;
    return in;
}

/* Stereo (ADR-0036): the sources do not change; stereo streams are stereo from the card or the laptop that can, mono
 * from the hub (its fallback) or a source that cannot. */
static void test_stereo_streams(void)
{
    np_encsrc_t o, o0;
    np_encsrc_in_t in = in_plan(ALL16, true, true, 4);
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o0));
    TEST_ASSERT_EQUAL_HEX16(0, o0.stereo_sent | o0.as_mono);

    in.stereo = 0x0105; /* streams 1, 3, 9 */
    in.enc_stereo = ALL16;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_MEMORY(o0.source, o.source, sizeof o.source);
    TEST_ASSERT_EQUAL_HEX16(0x0105, o.stereo_sent);
    TEST_ASSERT_EQUAL_HEX16(0, o.as_mono);

    in.enc_stereo = 0x00FF; /* a card that has the pairs of 1..8 only */
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x0005, o.stereo_sent);
    TEST_ASSERT_EQUAL_HEX16(0x0100, o.as_mono);

    /* the card lost: the hub's own encoders take 1..8 (mono, rule 3), the laptop 9..16 (stereo only with codec 2) */
    in.moment = NP_ENCSRC_LOST;
    in.laptop_present = true;
    for (int i = 0; i < NP_MAX_STREAMS; i++) {
        in.now[i] = NP_LAPTOP_SRC_ENCODER;
    }
    in.k = 8;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x00FF, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00, o.laptop);
    TEST_ASSERT_EQUAL_HEX16(0, o.stereo_sent);
    TEST_ASSERT_EQUAL_HEX16(0x0105, o.as_mono);
    in.laptop_stereo = true;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x0100, o.stereo_sent);
    TEST_ASSERT_EQUAL_HEX16(0x0005, o.as_mono);

    /* a stereo stream not sent is neither */
    in = in_plan(0x00FF, false, false, 0);
    in.stereo = 0x0300;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0, o.stereo_sent | o.as_mono);
}

static void test_plan_card_takes_every_stream(void)
{
    np_encsrc_t o;
    np_encsrc_in_t in = in_plan(ALL16, true, false, 4);
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(ALL16, o.encoder);
    TEST_ASSERT_EQUAL_HEX16(0, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0, o.laptop);
    TEST_ASSERT_EQUAL_HEX16(0, o.ended);
    for (int i = 0; i < NP_MAX_STREAMS; i++) {
        TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_ENCODER, o.source[i]);
    }
    /* K and the laptop do not matter while the card is adopted */
    in = in_plan(0x0F3Fu, true, true, 2);
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x0F3Fu, o.encoder);
    TEST_ASSERT_EQUAL_HEX16(0, o.hub | o.laptop | o.ended);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_OFF, o.source[6]); /* not sent */
    /* an 8-wide card: streams 9..16 as without it (laptop on: the laptop's) */
    in = in_plan(ALL16, true, true, 4);
    in.enc_feeds = FEEDS8;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(FEEDS8, o.encoder);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.laptop);
}

static void test_plan_without_card_is_todays_rule(void)
{
    np_encsrc_t o;
    np_encsrc_in_t in = in_plan(ALL16, false, false, 4); /* laptop off: 1..8 hub, 9..16 end */
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(FEEDS8, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.ended);
    TEST_ASSERT_EQUAL_HEX16(0, o.encoder | o.laptop);
    in = in_plan(ALL16, false, true, 4); /* laptop on, K 4: 1..4 hub, 5..16 laptop */
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x000Fu, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFFF0u, o.laptop);
    in = in_plan(0x00FDu, false, true, 4); /* broadcast 2 off: 1, 3, 4, 5 hub */
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x001Du, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0x00E0u, o.laptop);
    in = in_plan(ALL16, false, true, 0); /* K 0 = all with a feed */
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(FEEDS8, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.laptop);
}

static void test_lost_hub_takes_back_its_feeds(void)
{
    np_encsrc_t o;
    np_encsrc_in_t in = in_plan(ALL16, false, false, 4);
    in.moment = NP_ENCSRC_LOST;
    memset(in.now, NP_LAPTOP_SRC_ENCODER, sizeof in.now);
    in.now[2] = NP_LAPTOP_SRC_OFF; /* stream 3 not sent */
    in.sent = (uint16_t)(ALL16 & ~0x0004u);
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x00FBu, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.ended); /* no laptop: 9..16 end */
    TEST_ASSERT_EQUAL_HEX16(0xFFFBu, o.changed);
    /* laptop on but not present: K 4 would give 5..8 to the laptop; the hub takes them (no cap without it) */
    in.laptop_on = true;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x00FBu, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.ended);
    /* laptop present, K 4 over the streams sent (1, 2, 4, 5): the rest the laptop's */
    in.laptop_present = true;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x001Bu, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFFE0u, o.laptop);
    TEST_ASSERT_EQUAL_HEX16(0, o.ended);
    /* streams not from the card keep their source (a quiet laptop stream stays the laptop's) */
    in = in_plan(ALL16, false, true, 4);
    in.moment = NP_ENCSRC_LOST;
    memset(in.now, NP_LAPTOP_SRC_ENCODER, 8);
    memset(in.now + 8, NP_LAPTOP_SRC_NONE, 8);
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, o.hub);    /* 5..8 would be the absent laptop's: the hub's */
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.laptop); /* kept */
    TEST_ASSERT_EQUAL_HEX16(0, o.ended);
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, o.changed);
}

static void test_back_takes_idle_roles_only(void)
{
    np_encsrc_t o;
    np_encsrc_in_t in = in_plan(ALL16, true, false, 4);
    in.moment = NP_ENCSRC_BACK;
    memset(in.now, NP_LAPTOP_SRC_HUB, 8);  /* the hub took 1..8 back: on air */
    memset(in.now + 8, NP_LAPTOP_SRC_OFF, 8); /* 9..16 ended */
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(FEEDS8, o.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.encoder);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, o.changed);
    /* a quiet laptop stream is idle, a sounding one is not */
    in.laptop_on = true;
    in.now[8] = NP_LAPTOP_SRC_NONE;
    in.now[9] = NP_LAPTOP_SRC_LAPTOP;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_ENCODER, o.source[8]);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, o.source[9]);
    /* the next plan gives the card everything */
    in.moment = NP_ENCSRC_PLAN;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(ALL16, o.encoder);
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, o.changed); /* against now[], the sources before the BACK */
    /* BACK without the card adopted changes nothing */
    in.moment = NP_ENCSRC_BACK;
    in.encoder = false;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0, o.encoder);
    TEST_ASSERT_EQUAL_HEX16(0, o.changed);
}

static void test_refuses_and_names(void)
{
    np_encsrc_t o;
    np_encsrc_in_t in = in_plan(ALL16, true, false, 4);
    in.moment = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_encsrc_rule(&in, &o));
    in.moment = NP_ENCSRC_PLAN;
    in.k = 17;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_encsrc_rule(&in, &o));
    in.k = 4;
    in.moment = NP_ENCSRC_LOST;
    in.now[5] = 5;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_encsrc_rule(&in, &o));
    TEST_ASSERT_EQUAL_HEX16(0, o.encoder);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_encsrc_rule(NULL, &o));
    TEST_ASSERT_EQUAL_STRING("plan", np_encsrc_moment_name(NP_ENCSRC_PLAN));
    TEST_ASSERT_EQUAL_STRING("lost", np_encsrc_moment_name(NP_ENCSRC_LOST));
    TEST_ASSERT_EQUAL_STRING("back", np_encsrc_moment_name(NP_ENCSRC_BACK));
    TEST_ASSERT_NULL(np_encsrc_moment_name(3));
    TEST_ASSERT_EQUAL_STRING("encoder", np_laptop_source_name(NP_LAPTOP_SRC_ENCODER));
    TEST_ASSERT_NULL(np_laptop_source_name(5));
}

static void test_laptop_status_says_hub_for_the_card(void)
{
    static const uint8_t key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    np_laptop_msg_t m;
    memset(&m, 0, sizeof m);
    m.version = NP_LAPTOP_VERSION;
    m.type = NP_LAPTOP_STATUS;
    m.epoch = 7;
    m.streams_max = NP_MAX_STREAMS;
    memset(m.source, NP_LAPTOP_SRC_ENCODER, sizeof m.source);
    uint8_t b[NP_LAPTOP_MSG_LEN];
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, np_laptop_build(&m, key, b, sizeof b));
    np_laptop_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(b, sizeof b, key, &r));
    for (int s = 0; s < NP_MAX_STREAMS; s++) {
        TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, r.source[s]);
    }
}

void run_net_proto_encsrc_tests(void)
{
    RUN_TEST(test_plan_card_takes_every_stream);
    RUN_TEST(test_plan_without_card_is_todays_rule);
    RUN_TEST(test_lost_hub_takes_back_its_feeds);
    RUN_TEST(test_back_takes_idle_roles_only);
    RUN_TEST(test_refuses_and_names);
    RUN_TEST(test_laptop_status_says_hub_for_the_card);
    RUN_TEST(test_stereo_streams);
}
