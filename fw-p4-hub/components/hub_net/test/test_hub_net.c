/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The IGMP querier's status words and line (docs/network.md "The IGMP querier", "Status").
 */
#include "hub_net.h"
#include "unity.h"

#include <string.h>

static hub_net_querier_status_t st(hub_net_querier_state_t s)
{
    hub_net_querier_status_t q;
    memset(&q, 0, sizeof q);
    q.state = s;
    q.heard_ago_s = HUB_NET_QUERIER_NEVER;
    return q;
}

static void test_words(void)
{
    TEST_ASSERT_EQUAL_STRING("off", hub_net_querier_word(HUB_NET_QUERIER_OFF));
    TEST_ASSERT_EQUAL_STRING("standby", hub_net_querier_word(HUB_NET_QUERIER_STANDBY));
    TEST_ASSERT_EQUAL_STRING("active", hub_net_querier_word(HUB_NET_QUERIER_ACTIVE));
    TEST_ASSERT_EQUAL_STRING("off", hub_net_querier_word((hub_net_querier_state_t)7));
}

static void test_lines(void)
{
    char b[HUB_NET_QUERIER_LINE_CAP];
    hub_net_querier_status_t q = st(HUB_NET_QUERIER_OFF);
    TEST_ASSERT_EQUAL_UINT(12, hub_net_querier_line(&q, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("querier: off", b);

    q = st(HUB_NET_QUERIER_STANDBY);
    q.since_s = 240;
    hub_net_querier_line(&q, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("querier: standby (none heard yet, 240 s)", b);

    q.other_ip = 0xc0a80101u; /* 192.168.1.1 */
    q.heard_ago_s = 12;
    hub_net_querier_line(&q, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("querier: standby (heard 192.168.1.1, 12 s ago)", b);

    q = st(HUB_NET_QUERIER_ACTIVE);
    q.sent = 14;
    hub_net_querier_line(&q, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("querier: active (sent 14)", b);

    hub_net_querier_line(NULL, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("querier: off", b);
}

static void test_longest_line_fits(void)
{
    char b[HUB_NET_QUERIER_LINE_CAP];
    hub_net_querier_status_t q = st(HUB_NET_QUERIER_STANDBY);
    q.other_ip = 0xffffffffu;
    q.heard_ago_s = 0xfffffffeu;
    const size_t n = hub_net_querier_line(&q, b, sizeof b);
    TEST_ASSERT_EQUAL_UINT(strlen(b), n);
    TEST_ASSERT_EQUAL_STRING("querier: standby (heard 255.255.255.255, 4294967294 s ago)", b);
    q = st(HUB_NET_QUERIER_STANDBY);
    q.since_s = 0xffffffffu;
    TEST_ASSERT_LESS_THAN_UINT(sizeof b, hub_net_querier_line(&q, b, sizeof b) + 1);
    q = st(HUB_NET_QUERIER_ACTIVE);
    q.sent = 0xffffffffu;
    TEST_ASSERT_LESS_THAN_UINT(sizeof b, hub_net_querier_line(&q, b, sizeof b) + 1);
}

static void test_short_buffer_cut(void)
{
    char b[8];
    memset(b, 'x', sizeof b);
    hub_net_querier_status_t q = st(HUB_NET_QUERIER_ACTIVE);
    TEST_ASSERT_EQUAL_UINT(7, hub_net_querier_line(&q, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("querier", b);
    TEST_ASSERT_EQUAL_UINT(0, hub_net_querier_line(&q, b, 0));
    TEST_ASSERT_EQUAL_UINT(0, hub_net_querier_line(&q, NULL, 4));
}

void run_querier_fsm_tests(void); /* test_querier_fsm.c */

void run_hub_net_tests(void)
{
    RUN_TEST(test_words);
    RUN_TEST(test_lines);
    RUN_TEST(test_longest_line_fits);
    RUN_TEST(test_short_buffer_cut);
    run_querier_fsm_tests();
}
