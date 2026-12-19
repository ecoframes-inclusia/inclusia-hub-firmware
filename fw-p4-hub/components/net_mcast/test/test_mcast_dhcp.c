/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The DHCP guard (docs/multicast.md "The DHCP guard"): link up/down, address got/lost, the timers, a restart after a
 * pause of the caller, the cap, events stamped after "now", the clock's wrap, and the lines.
 */
#include "mcast_dhcp.h"
#include "unity.h"

#include <string.h>

#define AFTER 8000u
#define CAP   3u

static mcast_dhcp_t g;

static void setup(void)
{
    mcast_dhcp_init(&g, AFTER, CAP);
}

/* ticks every 100 ms from t0 to t1 (inclusive of t0, exclusive of t1); returns the restarts seen */
static unsigned run(uint32_t t0, uint32_t t1, unsigned *capped)
{
    unsigned r = 0;
    for (uint32_t t = t0; t != t1; t += 100u) {
        const mcast_dhcp_act_t a = mcast_dhcp_tick(&g, t);
        r += a == MCAST_DHCP_RESTART;
        if (capped != NULL) {
            *capped += a == MCAST_DHCP_CAPPED;
        }
    }
    return r;
}

static void test_address_in_time_no_restart(void)
{
    setup();
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 0)); /* no link: nothing */
    mcast_dhcp_link(&g, true, 4442);
    TEST_ASSERT_TRUE(mcast_dhcp_waiting(&g));
    TEST_ASSERT_EQUAL_UINT(0, run(4500, 7600, NULL));
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 7609));
    TEST_ASSERT_FALSE(mcast_dhcp_waiting(&g));
    TEST_ASSERT_EQUAL_UINT32(3167, g.got_after_ms);
    TEST_ASSERT_EQUAL_UINT(0, run(7700, 200000, NULL)); /* a link with its address is never touched */
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_addr(&g, true, 9000)); /* the same news again */
    char line[MCAST_DHCP_LINE_CAP];
    mcast_dhcp_line(&g, MCAST_DHCP_GOT, 7700, 0, 0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("DHCP: address 3.1 s after link up (0 restart(s) in this wait, 0 since boot)", line);
}

static void test_no_address_restarts_every_after_ms_up_to_the_cap(void)
{
    setup();
    mcast_dhcp_link(&g, true, 1000);
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 1000 + AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 1000 + AFTER));
    TEST_ASSERT_EQUAL_UINT16(1, g.restarts);
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 1000 + AFTER + 100));
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 1000 + 2 * AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 1000 + 2 * AFTER));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 1000 + 3 * AFTER));
    TEST_ASSERT_EQUAL_UINT16(CAP, g.restarts);
    /* the cap: said once, when the next restart would have been due, then nothing */
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 1000 + 4 * AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_CAPPED, mcast_dhcp_tick(&g, 1000 + 4 * AFTER));
    unsigned capped = 0;
    TEST_ASSERT_EQUAL_UINT(0, run(1000 + 4 * AFTER + 100, 1000 + 40 * AFTER, &capped));
    TEST_ASSERT_EQUAL_UINT(0, capped);
    TEST_ASSERT_EQUAL_UINT32(CAP, g.restarts_total);
    /* the address after the cap: the line counts the restarts */
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 1000 + 41 * AFTER));
    TEST_ASSERT_EQUAL_UINT16(CAP, g.got_restarts);
    TEST_ASSERT_EQUAL_UINT32(41 * AFTER, g.got_after_ms);
}

static void test_restart_then_address(void)
{
    setup();
    mcast_dhcp_link(&g, true, 4442);
    TEST_ASSERT_EQUAL_UINT(1, run(4500, 4500 + AFTER + 1000, NULL));
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 4442 + AFTER + 2100));
    char line[MCAST_DHCP_LINE_CAP];
    mcast_dhcp_line(&g, MCAST_DHCP_GOT, 0, 0, 0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("DHCP: address 10.1 s after link up (1 restart(s) in this wait, 1 since boot)", line);
}

static void test_link_down_stops_the_wait_and_up_starts_a_new_one(void)
{
    setup();
    mcast_dhcp_link(&g, true, 0);
    TEST_ASSERT_EQUAL_UINT(1, run(0, AFTER + 500, NULL));
    mcast_dhcp_link(&g, false, AFTER + 500); /* cable out: no restart without a link, however long */
    TEST_ASSERT_FALSE(mcast_dhcp_waiting(&g));
    TEST_ASSERT_EQUAL_UINT(0, run(AFTER + 500, 10 * AFTER, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, mcast_dhcp_waited_ms(&g, 10 * AFTER));
    /* cable in: a new wait, its own timer and cap; the boot count goes on */
    mcast_dhcp_link(&g, true, 10 * AFTER);
    TEST_ASSERT_EQUAL_UINT16(0, g.restarts);
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 11 * AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 11 * AFTER));
    TEST_ASSERT_EQUAL_UINT16(1, g.restarts);
    TEST_ASSERT_EQUAL_UINT32(2, g.restarts_total);
    /* the address while the link is down (impossible with DHCP, but): no GOT, no wait at the next link up */
    mcast_dhcp_link(&g, false, 12 * AFTER);
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_addr(&g, true, 12 * AFTER));
    mcast_dhcp_link(&g, true, 13 * AFTER);
    TEST_ASSERT_FALSE(mcast_dhcp_waiting(&g));
    TEST_ASSERT_EQUAL_UINT(0, run(13 * AFTER, 20 * AFTER, NULL));
}

static void test_address_lost_with_the_link_up(void)
{
    setup();
    mcast_dhcp_link(&g, true, 0);
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 3000));
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_addr(&g, false, 600000)); /* the lease ran out */
    TEST_ASSERT_TRUE(mcast_dhcp_waiting(&g));
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 600000 + AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 600000 + AFTER));
    char line[MCAST_DHCP_LINE_CAP];
    mcast_dhcp_line(&g, MCAST_DHCP_RESTART, 600000 + AFTER, MCAST_DHCP_LWIP_REBINDING, 0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("DHCP: no address 8.0 s after the address was lost (client rebinding, tries 0): DHCP "
                             "client restarted (restart 1 of at most 3 in this wait, 1 since boot)",
                             line);
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 600000 + AFTER + 1500));
    mcast_dhcp_line(&g, MCAST_DHCP_GOT, 0, 0, 0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("DHCP: address 9.5 s after the address was lost (1 restart(s) in this wait, 1 since boot)",
                             line);
    TEST_ASSERT_EQUAL_UINT32(2, g.waits);
}

static void test_a_pause_gives_one_restart(void)
{
    setup();
    mcast_dhcp_link(&g, true, 0);
    /* the caller's loop stalls for 60 s: one restart at the first pass after it, not seven */
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 60000));
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 60100));
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 60000 + AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, 60000 + AFTER)); /* timed from the restart */
    TEST_ASSERT_EQUAL_UINT16(2, g.restarts);
}

static void test_event_stamped_after_now_and_the_wrap(void)
{
    setup();
    /* the link event's stamp is later than the "now" the caller read before taking it: 0 ms, never 49 days */
    mcast_dhcp_link(&g, true, 5000);
    TEST_ASSERT_EQUAL_UINT32(0, mcast_dhcp_waited_ms(&g, 4990));
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, 4990));
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 4999)); /* stamped before the link: 0 ms */
    TEST_ASSERT_EQUAL_UINT32(0, g.got_after_ms);
    /* across the 32-bit wrap */
    setup();
    const uint32_t t0 = UINT32_MAX - 3000u;
    mcast_dhcp_link(&g, true, t0);
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_tick(&g, t0 + AFTER - 1));
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, t0 + AFTER)); /* wrapped */
    TEST_ASSERT_EQUAL_UINT32(AFTER + 500, mcast_dhcp_waited_ms(&g, t0 + AFTER + 500));
}

static void test_due_lets_the_caller_take_a_lost_event(void)
{
    setup();
    TEST_ASSERT_FALSE(mcast_dhcp_due(&g, 100000)); /* no link */
    mcast_dhcp_link(&g, true, 0);
    TEST_ASSERT_FALSE(mcast_dhcp_due(&g, AFTER - 1));
    TEST_ASSERT_TRUE(mcast_dhcp_due(&g, AFTER));
    /* the caller finds the address on the interface (its event was lost): takes it, no restart counted */
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, AFTER));
    TEST_ASSERT_FALSE(mcast_dhcp_due(&g, AFTER));
    TEST_ASSERT_EQUAL_UINT32(0, g.restarts_total);
    /* due again after each restart; not after the cap was said */
    mcast_dhcp_init(&g, AFTER, 1);
    mcast_dhcp_link(&g, true, 0);
    TEST_ASSERT_EQUAL(MCAST_DHCP_RESTART, mcast_dhcp_tick(&g, AFTER));
    TEST_ASSERT_TRUE(mcast_dhcp_due(&g, 2 * AFTER));
    TEST_ASSERT_EQUAL(MCAST_DHCP_CAPPED, mcast_dhcp_tick(&g, 2 * AFTER));
    TEST_ASSERT_FALSE(mcast_dhcp_due(&g, 9 * AFTER));
}

static void test_guard_off_keeps_the_lines(void)
{
    mcast_dhcp_init(&g, 0, 0);
    TEST_ASSERT_EQUAL_UINT16(1, g.cap); /* 0 = 1 */
    mcast_dhcp_link(&g, true, 0);
    TEST_ASSERT_EQUAL_UINT(0, run(0, 100000, NULL));
    TEST_ASSERT_EQUAL(MCAST_DHCP_GOT, mcast_dhcp_addr(&g, true, 100000));
    TEST_ASSERT_EQUAL_UINT32(100000, g.got_after_ms);
}

static void test_static_address_never_waits(void)
{
    setup();
    /* a static address is there before the link (or comes with it): no wait, no restart */
    TEST_ASSERT_EQUAL(MCAST_DHCP_NOTHING, mcast_dhcp_addr(&g, true, 0));
    mcast_dhcp_link(&g, true, 100);
    TEST_ASSERT_FALSE(mcast_dhcp_waiting(&g));
    TEST_ASSERT_EQUAL_UINT(0, run(100, 100000, NULL));
}

static void test_lines_and_names(void)
{
    setup();
    char line[MCAST_DHCP_LINE_CAP];
    mcast_dhcp_link(&g, true, 4442);
    mcast_dhcp_wait_text(&g, 4442 + 23450, MCAST_DHCP_LWIP_SELECTING, 7, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("link up, no IP yet (dhcp selecting, tries 7, 23.4 s since link up, restarts 0)", line);
    (void)mcast_dhcp_tick(&g, 4442 + AFTER);
    mcast_dhcp_line(&g, MCAST_DHCP_RESTART, 4442 + AFTER, MCAST_DHCP_LWIP_CHECKING, 2, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("DHCP: no address 8.0 s after link up (client checking, tries 2): DHCP client restarted "
                             "(restart 1 of at most 3 in this wait, 1 since boot)",
                             line);
    (void)mcast_dhcp_tick(&g, 4442 + 2 * AFTER);
    (void)mcast_dhcp_tick(&g, 4442 + 3 * AFTER);
    TEST_ASSERT_EQUAL(MCAST_DHCP_CAPPED, mcast_dhcp_tick(&g, 4442 + 4 * AFTER));
    mcast_dhcp_line(&g, MCAST_DHCP_CAPPED, 4442 + 4 * AFTER, MCAST_DHCP_LWIP_SELECTING, 9, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("DHCP: still no address 32.0 s after link up, 3 restarts (client selecting, tries 9): no "
                             "more restarts in this wait, the client keeps asking every 4 s",
                             line);
    TEST_ASSERT_EQUAL_INT(0, mcast_dhcp_line(&g, MCAST_DHCP_NOTHING, 0, 0, 0, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("", line);
    /* every line fits the cap with the largest numbers */
    g.restarts = 65535;
    g.cap = 65535;
    g.restarts_total = UINT32_MAX;
    g.got_after_ms = UINT32_MAX;
    g.lost = true;
    g.got_lost = true;
    for (int a = MCAST_DHCP_RESTART; a <= MCAST_DHCP_GOT; a++) {
        const int n = mcast_dhcp_line(&g, (mcast_dhcp_act_t)a, UINT32_MAX, MCAST_DHCP_LWIP_BACKING_OFF, UINT32_MAX,
                                      line, sizeof line);
        TEST_ASSERT_TRUE(n > 0 && n < (int)sizeof line);
    }
    const int n = mcast_dhcp_wait_text(&g, UINT32_MAX, MCAST_DHCP_LWIP_BACKING_OFF, UINT32_MAX, line, sizeof line);
    TEST_ASSERT_TRUE(n > 0 && n < 128); /* log_stats' network part */

    TEST_ASSERT_EQUAL_STRING("off", mcast_dhcp_state_name(MCAST_DHCP_LWIP_OFF));
    TEST_ASSERT_EQUAL_STRING("requesting", mcast_dhcp_state_name(MCAST_DHCP_LWIP_REQUESTING));
    TEST_ASSERT_EQUAL_STRING("checking", mcast_dhcp_state_name(MCAST_DHCP_LWIP_CHECKING));
    TEST_ASSERT_EQUAL_STRING("bound", mcast_dhcp_state_name(MCAST_DHCP_LWIP_BOUND));
    TEST_ASSERT_EQUAL_STRING("backing off", mcast_dhcp_state_name(MCAST_DHCP_LWIP_BACKING_OFF));
    TEST_ASSERT_EQUAL_STRING("none", mcast_dhcp_state_name(MCAST_DHCP_LWIP_NONE));
    TEST_ASSERT_EQUAL_STRING("?", mcast_dhcp_state_name(13));
    TEST_ASSERT_EQUAL_STRING("?", mcast_dhcp_state_name(-2));
}

void run_mcast_dhcp_tests(void)
{
    RUN_TEST(test_address_in_time_no_restart);
    RUN_TEST(test_no_address_restarts_every_after_ms_up_to_the_cap);
    RUN_TEST(test_restart_then_address);
    RUN_TEST(test_link_down_stops_the_wait_and_up_starts_a_new_one);
    RUN_TEST(test_address_lost_with_the_link_up);
    RUN_TEST(test_a_pause_gives_one_restart);
    RUN_TEST(test_event_stamped_after_now_and_the_wrap);
    RUN_TEST(test_due_lets_the_caller_take_a_lost_event);
    RUN_TEST(test_guard_off_keeps_the_lines);
    RUN_TEST(test_static_address_never_waits);
    RUN_TEST(test_lines_and_names);
}
