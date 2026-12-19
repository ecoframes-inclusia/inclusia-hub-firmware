/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The IGMP querier's decisions (docs/network.md "Behaviour"): listen first, take over after 255 s, the startup
 * queries, the 125-s interval, the election, no address, off, and the clock's wrap.
 */
#include "querier_fsm.h"
#include "unity.h"

#define OWN   0xc0a80132u /* 192.168.1.50 */
#define LOWER 0xc0a80101u /* 192.168.1.1 */
#define UPPER 0xc0a801feu /* 192.168.1.254 */

static querier_fsm_t q;

/* ticks every 1 s from t0 (inclusive) to t1 (exclusive); records up to 8 send times; returns the sends */
static unsigned run(uint32_t t0, uint32_t t1, uint32_t own, uint32_t *at)
{
    unsigned n = 0;
    for (uint32_t t = t0; t != t1; t += 1000u) {
        if (querier_fsm_tick(&q, own, t)) {
            if (at != NULL && n < 8) {
                at[n] = t;
            }
            n++;
        }
    }
    return n;
}

static void test_off_never_sends(void)
{
    querier_fsm_init(&q, false, 0);
    TEST_ASSERT_EQUAL_UINT(0, run(0, 2000000u, OWN, NULL));
    querier_fsm_heard(&q, LOWER, OWN, 5000);
    hub_net_querier_status_t st;
    querier_fsm_status(&q, 6000, &st);
    TEST_ASSERT_EQUAL(HUB_NET_QUERIER_OFF, st.state);
    TEST_ASSERT_EQUAL_UINT32(0, st.heard);
    TEST_ASSERT_EQUAL_UINT32(HUB_NET_QUERIER_NEVER, st.heard_ago_s);
}

static void test_takes_over_after_255_s_then_startup_and_interval(void)
{
    uint32_t at[8];
    querier_fsm_init(&q, true, 0);
    TEST_ASSERT_EQUAL_UINT(0, run(0, 255000u, OWN, NULL));
    hub_net_querier_status_t st;
    querier_fsm_status(&q, 254000u, &st);
    TEST_ASSERT_EQUAL(HUB_NET_QUERIER_STANDBY, st.state);
    TEST_ASSERT_EQUAL_UINT32(254, st.since_s);
    /* 255 s: the first query at once, the second 31 s later, then every 125 s */
    TEST_ASSERT_EQUAL_UINT(5, run(255000u, 255000u + 31000u + 3u * 125000u + 1000u, OWN, at));
    TEST_ASSERT_EQUAL_UINT32(255000u, at[0]);
    TEST_ASSERT_EQUAL_UINT32(286000u, at[1]);
    TEST_ASSERT_EQUAL_UINT32(411000u, at[2]);
    TEST_ASSERT_EQUAL_UINT32(536000u, at[3]);
    TEST_ASSERT_EQUAL_UINT32(661000u, at[4]);
    querier_fsm_status(&q, 700000u, &st);
    TEST_ASSERT_EQUAL(HUB_NET_QUERIER_ACTIVE, st.state);
    TEST_ASSERT_EQUAL_UINT32(5, st.sent);
    TEST_ASSERT_EQUAL_UINT32((700000u - 255000u) / 1000u, st.since_s);
}

static void test_standby_any_query_restarts_the_wait(void)
{
    querier_fsm_init(&q, true, 0);
    TEST_ASSERT_EQUAL_UINT(0, run(0, 100000u, OWN, NULL));
    querier_fsm_heard(&q, UPPER, OWN, 100000u); /* even a higher address: never compete in standby */
    TEST_ASSERT_EQUAL_UINT(0, run(100000u, 355000u, OWN, NULL));
    TEST_ASSERT_TRUE(querier_fsm_tick(&q, OWN, 355000u));
    hub_net_querier_status_t st;
    querier_fsm_status(&q, 356000u, &st);
    TEST_ASSERT_EQUAL_UINT32(UPPER, st.other_ip);
    TEST_ASSERT_EQUAL_UINT32(256, st.heard_ago_s);
    TEST_ASSERT_EQUAL_UINT32(1, st.heard);
}

static void test_a_router_that_queries_keeps_the_hub_silent(void)
{
    querier_fsm_init(&q, true, 0);
    unsigned sent = 0;
    for (uint32_t t = 0; t < 3600000u; t += 1000u) {
        if (t % 125000u == 10000u) {
            querier_fsm_heard(&q, UPPER, OWN, t);
        }
        sent += querier_fsm_tick(&q, OWN, t);
    }
    TEST_ASSERT_EQUAL_UINT(0, sent);
}

static void test_election_lower_wins_higher_ignored(void)
{
    querier_fsm_init(&q, true, 0);
    TEST_ASSERT_EQUAL_UINT(1, run(0, 256000u, OWN, NULL));
    querier_fsm_heard(&q, UPPER, OWN, 260000u); /* active: a higher address does not stop the hub */
    TEST_ASSERT_TRUE(querier_fsm_tick(&q, OWN, 286000u));
    querier_fsm_heard(&q, OWN, OWN, 290000u); /* its own query: not counted */
    querier_fsm_heard(&q, LOWER, OWN, 300000u);
    hub_net_querier_status_t st;
    querier_fsm_status(&q, 300000u, &st);
    TEST_ASSERT_EQUAL(HUB_NET_QUERIER_STANDBY, st.state);
    TEST_ASSERT_EQUAL_UINT32(2, st.heard);
    TEST_ASSERT_EQUAL_UINT32(LOWER, st.other_ip);
    TEST_ASSERT_EQUAL_UINT32(0, st.since_s);
    /* the lower querier stops: back after 255 s of silence, with the startup queries again */
    uint32_t at[8];
    TEST_ASSERT_EQUAL_UINT(2, run(300000u, 300000u + 255000u + 32000u, OWN, at));
    TEST_ASSERT_EQUAL_UINT32(555000u, at[0]);
    TEST_ASSERT_EQUAL_UINT32(586000u, at[1]);
}

static void test_no_address_no_query(void)
{
    querier_fsm_init(&q, true, 0);
    TEST_ASSERT_EQUAL_UINT(0, run(0, 600000u, 0, NULL));
    TEST_ASSERT_EQUAL_UINT(0, run(600000u, 855000u, OWN, NULL)); /* the wait starts with the address */
    TEST_ASSERT_TRUE(querier_fsm_tick(&q, OWN, 855000u));
    TEST_ASSERT_FALSE(querier_fsm_tick(&q, 0, 886000u)); /* address lost while active: standby */
    hub_net_querier_status_t st;
    querier_fsm_status(&q, 886000u, &st);
    TEST_ASSERT_EQUAL(HUB_NET_QUERIER_STANDBY, st.state);
}

static void test_clock_wrap(void)
{
    const uint32_t t0 = 0xffffffffu - 100000u;
    querier_fsm_init(&q, true, t0);
    uint32_t at[8];
    TEST_ASSERT_EQUAL_UINT(2, run(t0, t0 + 255000u + 32000u, OWN, at));
    TEST_ASSERT_EQUAL_UINT32(t0 + 255000u, at[0]);
    TEST_ASSERT_EQUAL_UINT32(t0 + 286000u, at[1]);
}

void run_querier_fsm_tests(void)
{
    RUN_TEST(test_off_never_sends);
    RUN_TEST(test_takes_over_after_255_s_then_startup_and_interval);
    RUN_TEST(test_standby_any_query_restarts_the_wait);
    RUN_TEST(test_a_router_that_queries_keeps_the_hub_silent);
    RUN_TEST(test_election_lower_wins_higher_ignored);
    RUN_TEST(test_no_address_no_query);
    RUN_TEST(test_clock_wrap);
}
