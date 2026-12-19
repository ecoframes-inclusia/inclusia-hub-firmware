/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The hub's address (docs/multicast.md "The hub's address"): every mode, link down and up in each, a lease after the
 * fallback, the DHCP guard quiet whenever the address is static, the setting's rule (net_proto's vectors' cases), the
 * clock, and the lines.
 *
 * The simulation below drives mcast_addr and mcast_dhcp the way net_mcast.c does (eth_init, eth_event, the sender's
 * addr_tick() then dhcp_guard() in each pass) against a model of ESP-IDF's DHCP client as esp_netif_lwip.c and
 * esp_netif_handlers.c behave at 188e3e55: a start while the interface is down only re-inits (INIT, the client starts
 * at the next link-up); a link-down with the client STARTED makes it INIT; a link-up with INIT starts it, with STOPPED
 * posts "got address" for the static address.
 */
#include "mcast_addr.h"
#include "mcast_dhcp.h"
#include "net_proto.h"
#include "unity.h"

#include <string.h>

#define M24      NP_IPV4(255, 255, 255, 0)
#define FIXED_IP NP_IPV4(192, 168, 50, 10)
#define LEASE_IP NP_IPV4(192, 168, 1, 37)
#define GUARD_MS 8000u
#define GUARD_CAP 15u

enum { C_INIT, C_STARTED, C_STOPPED };

typedef struct {
    mcast_addr_t a;
    mcast_dhcp_t g;
    bool link;            /* m.link_up */
    bool ip_ok;           /* m.ip_ok */
    int client;           /* the DHCP client */
    uint32_t iface_ip;    /* the interface's address now */
    uint32_t static_ip;   /* esp_netif's ip_info while the client is stopped */
    bool server;          /* a DHCP server answers ... */
    uint32_t lease_delay; /* ... this long after the client (re)started */
    uint32_t client_at;
    unsigned restarts;    /* the guard's */
    unsigned fallback_lines, late_lines, rearm_lines, got_lines;
    unsigned link_gen, guard_gen;
    uint32_t link_at;
} sim_t;

static sim_t s;

static void client_start(uint32_t now)
{
    if (s.client == C_STARTED) {
        return;
    }
    s.iface_ip = 0;
    s.client = s.link ? C_STARTED : C_INIT;
    s.client_at = now;
}

/* eth_init() with the setting (host order); valid: what net_mcast_set_address() returned. */
static bool sim_boot(bool dhcp_build, uint32_t ip, uint32_t gw, uint8_t dhcp, uint8_t wait_s)
{
    memset(&s, 0, sizeof s);
    mcast_addr_init(&s.a, dhcp_build, dhcp_build ? 0 : NP_IPV4(192, 168, 50, 10), dhcp_build ? 0 : M24, 0);
    const bool ok = mcast_addr_set(&s.a, ip, M24, gw, dhcp, wait_s, NULL);
    mcast_dhcp_init(&s.g, GUARD_MS, GUARD_CAP);
    s.client = C_INIT;
    if (!mcast_addr_dhcp_at_start(&s.a)) {
        s.client = C_STOPPED;
        s.static_ip = s.a.ip;
    }
    s.server = false;
    s.lease_delay = 3000;
    return ok;
}

static void got_event(uint32_t ip, uint32_t gw, uint32_t now)
{
    s.ip_ok = true;
    const mcast_addr_got_t r = mcast_addr_got(&s.a, ip, M24, gw, now);
    s.late_lines += r == MCAST_ADDR_GOT_LATE;
}

static void link_up(uint32_t now)
{
    /* eth_event first (an ANY_ID handler), then the glue's esp_netif_action_connected */
    s.link = true;
    s.link_gen++;
    s.link_at = now;
    mcast_addr_link(&s.a, true, now);
    if (mcast_addr_static_now(&s.a)) {
        s.ip_ok = true;
    }
    if (s.client == C_INIT) {
        client_start(now);
    } else if (s.client == C_STOPPED && s.static_ip != 0) {
        s.iface_ip = s.static_ip;
        got_event(s.static_ip, s.a.gw, now);
    }
}

static void link_down(uint32_t now)
{
    s.link = false;
    s.ip_ok = false;
    if (mcast_addr_link(&s.a, false, now) == MCAST_ADDR_REARM) {
        s.rearm_lines++;
        client_start(now); /* in eth_event the interface may still be up (started, then INIT by the glue's down
                              below) or already down (INIT at once): INIT either way */
    }
    if (s.client == C_STARTED) {
        s.client = C_INIT;
    }
    s.iface_ip = 0;
}

/* The DHCP server answers (lwIP binds; esp_netif posts "got address"). */
static void server_step(uint32_t now)
{
    if (s.server && s.link && s.client == C_STARTED && s.iface_ip == 0 && now - s.client_at >= s.lease_delay) {
        s.iface_ip = LEASE_IP;
        got_event(LEASE_IP, NP_IPV4(192, 168, 1, 1), now);
    }
}

/* net_mcast.c's addr_tick(): the fallback when due. */
static void addr_tick(uint32_t now)
{
    if (!mcast_addr_due(&s.a, now)) {
        return;
    }
    if (s.iface_ip != 0) {
        got_event(s.iface_ip, NP_IPV4(192, 168, 1, 1), now); /* a lost "got address" event: taken */
        return;
    }
    s.client = C_STOPPED;
    s.static_ip = s.a.ip;
    s.iface_ip = s.a.ip;
    s.ip_ok = true;
    mcast_addr_fell_back(&s.a, now);
    s.fallback_lines++;
}

/* net_mcast.c's dhcp_guard(): only while the address module wants the client. */
static void guard(uint32_t now)
{
    if (!mcast_addr_dhcp_wanted(&s.a)) {
        if (s.g.link) {
            mcast_dhcp_link(&s.g, false, now);
        }
        return;
    }
    if (s.link && (!s.g.link || s.link_gen != s.guard_gen)) {
        if (s.g.link) {
            mcast_dhcp_link(&s.g, false, now);
        }
        mcast_dhcp_link(&s.g, true, s.link_at);
        s.guard_gen = s.link_gen;
    } else if (!s.link && s.g.link) {
        mcast_dhcp_link(&s.g, false, now);
    }
    if (mcast_dhcp_addr(&s.g, s.ip_ok, now) == MCAST_DHCP_GOT) {
        s.got_lines++;
    }
    if (!mcast_dhcp_due(&s.g, now)) {
        return;
    }
    if (mcast_dhcp_tick(&s.g, now) == MCAST_DHCP_RESTART) {
        s.restarts++;
        s.client = C_STOPPED;
        client_start(now);
    }
}

/* Passes of the sender every 20 ms from t0 to t1. */
static void run(uint32_t t0, uint32_t t1)
{
    for (uint32_t t = t0; t != t1; t += 20u) {
        server_step(t);
        addr_tick(t);
        guard(t);
    }
}

static void test_nothing_set_static_build_as_before(void)
{
    TEST_ASSERT_TRUE(sim_boot(false, 0, 0, 0, 0));
    TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_BUILD, s.a.mode);
    TEST_ASSERT_FALSE(mcast_addr_dhcp_at_start(&s.a));
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, s.a.from);
    link_up(2800);
    TEST_ASSERT_TRUE(s.ip_ok);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_BUILD, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(FIXED_IP, s.a.use_ip);
    TEST_ASSERT_EQUAL_UINT32(2800, s.a.since_ms);
    run(2800, 200000);
    TEST_ASSERT_EQUAL_UINT(0, s.restarts + s.fallback_lines + s.got_lines);
    link_down(200000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, s.a.from);
    TEST_ASSERT_EQUAL_UINT(0, s.rearm_lines);
    link_up(201000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_BUILD, s.a.from);
    TEST_ASSERT_EQUAL_UINT32(201000, s.a.since_ms);
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_boot_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: 192.168.50.10 netmask 255.255.255.0 gateway none (build)", line);
}

static void test_nothing_set_dhcp_build_as_before(void)
{
    TEST_ASSERT_TRUE(sim_boot(true, 0, 0, 0, 0));
    TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_DHCP, s.a.mode);
    TEST_ASSERT_TRUE(mcast_addr_dhcp_at_start(&s.a));
    link_up(2800);
    TEST_ASSERT_FALSE(s.ip_ok);
    run(2800, 2800 + 30000); /* no server: the guard restarts every 8 s, never a fallback */
    TEST_ASSERT_EQUAL_UINT(3, s.restarts);
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, s.a.from);
    TEST_ASSERT_EQUAL_UINT32(0, mcast_addr_fallback_in_ms(&s.a, 40000));
    s.server = true;
    run(32800, 40000);
    TEST_ASSERT_TRUE(s.ip_ok);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_DHCP, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(LEASE_IP, s.a.use_ip);
    TEST_ASSERT_EQUAL_UINT(1, s.got_lines);
    link_down(40000);
    link_up(41000);
    run(41000, 50000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_DHCP, s.a.from);
    TEST_ASSERT_EQUAL_UINT32(44000, s.a.since_ms);
    TEST_ASSERT_EQUAL_UINT(0, s.rearm_lines + s.fallback_lines);
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_boot_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: DHCP (build)", line);
}

static void test_fixed_at_once_and_over_link_changes(void)
{
    for (int build = 0; build < 2; build++) { /* the same in a static build and a DHCP build */
        TEST_ASSERT_TRUE(sim_boot(build != 0, FIXED_IP, NP_IPV4(192, 168, 50, 1), MCAST_ADDR_DHCP_OFF, 0));
        TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_FIXED, s.a.mode);
        TEST_ASSERT_FALSE(mcast_addr_dhcp_at_start(&s.a));
        TEST_ASSERT_EQUAL(C_STOPPED, s.client);
        s.server = true; /* a DHCP server on the network changes nothing */
        link_up(2800);
        TEST_ASSERT_TRUE(s.ip_ok);
        TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
        TEST_ASSERT_EQUAL_HEX32(FIXED_IP, s.a.use_ip);
        TEST_ASSERT_EQUAL_HEX32(NP_IPV4(192, 168, 50, 1), s.a.use_gw);
        for (int i = 0; i < 3; i++) {
            const uint32_t t = 2800u + (uint32_t)i * 100000u;
            run(t, t + 90000);
            link_down(t + 90000);
            TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, s.a.from);
            run(t + 90000, t + 100000); /* the link down 10 s: no address, still no guard */
            link_up(t + 100000);
            TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
            TEST_ASSERT_EQUAL_HEX32(FIXED_IP, s.iface_ip);
        }
        TEST_ASSERT_EQUAL(C_STOPPED, s.client);
        TEST_ASSERT_EQUAL_UINT(0, s.restarts + s.got_lines + s.fallback_lines + s.rearm_lines + s.late_lines);
        TEST_ASSERT_FALSE(s.g.link); /* the guard never armed */
    }
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_boot_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: fixed 192.168.50.10 netmask 255.255.255.0 gateway 192.168.50.1 (setting), "
                             "no DHCP", line);
}

static void test_fixed_guard_quiet_without_the_event(void)
{
    /* Even with no "got address" event at all (ip_ok cleared by hand), fixed mode never restarts a client. */
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_OFF, 0));
    link_up(1000);
    s.ip_ok = false;
    run(1000, 300000);
    TEST_ASSERT_EQUAL_UINT(0, s.restarts);
    TEST_ASSERT_EQUAL(C_STOPPED, s.client);
}

static void test_first_lease_in_time(void)
{
    TEST_ASSERT_TRUE(sim_boot(false, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_DHCP_FIRST, s.a.mode);
    TEST_ASSERT_TRUE(mcast_addr_dhcp_at_start(&s.a)); /* also in a static build */
    TEST_ASSERT_EQUAL(C_INIT, s.client);
    s.server = true;
    link_up(2800);
    TEST_ASSERT_EQUAL(C_STARTED, s.client);
    TEST_ASSERT_FALSE(s.ip_ok);
    TEST_ASSERT_EQUAL_UINT32(8000, mcast_addr_fallback_in_ms(&s.a, 2800));
    TEST_ASSERT_EQUAL_UINT32(5000, mcast_addr_fallback_in_ms(&s.a, 5800));
    run(2800, 100000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_DHCP, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(LEASE_IP, s.a.use_ip);
    TEST_ASSERT_EQUAL_UINT32(5800, s.a.since_ms);
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines + s.restarts);
    TEST_ASSERT_EQUAL_UINT32(0, mcast_addr_fallback_in_ms(&s.a, 6000));
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_boot_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: DHCP first, then 192.168.50.10 netmask 255.255.255.0 gateway none "
                             "(setting) after 8 s without a lease", line);
}

static void test_first_falls_back_and_the_guard_stays_quiet(void)
{
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    link_up(2800);
    run(2800, 2800 + 8000 - 20);
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines);
    TEST_ASSERT_FALSE(s.ip_ok);
    run(2800 + 8000 - 20, 2800 + 8000 + 20);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    TEST_ASSERT_EQUAL_UINT(0, s.restarts); /* the fallback came first: the guard's 8 s were never used */
    TEST_ASSERT_TRUE(s.ip_ok);
    TEST_ASSERT_TRUE(s.a.fell_back);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(FIXED_IP, s.a.use_ip);
    TEST_ASSERT_EQUAL_UINT32(10800, s.a.since_ms);
    TEST_ASSERT_EQUAL(C_STOPPED, s.client);
    TEST_ASSERT_FALSE(mcast_addr_dhcp_wanted(&s.a));
    TEST_ASSERT_TRUE(mcast_addr_static_now(&s.a));
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_fallback_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: no DHCP lease 8.0 s after link up: fixed address 192.168.50.10 netmask "
                             "255.255.255.0 gateway none (setting) until the next link-up (fallback 1 since boot)",
                             line);
    run(10820, 400000); /* minutes: no restart, no second fallback, no "address after" line of the guard */
    TEST_ASSERT_EQUAL_UINT(0, s.restarts + s.got_lines);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    TEST_ASSERT_EQUAL(C_STOPPED, s.client);
    TEST_ASSERT_FALSE(s.g.link);
}

static void test_first_lease_after_the_fallback_is_ignored(void)
{
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    link_up(1000);
    run(1000, 9100);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    /* The lease the client got just before it was stopped: its event comes after the fallback. */
    TEST_ASSERT_EQUAL(MCAST_ADDR_GOT_LATE, mcast_addr_got(&s.a, LEASE_IP, M24, NP_IPV4(192, 168, 1, 1), 9120));
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(FIXED_IP, s.a.use_ip);
    TEST_ASSERT_EQUAL_UINT32(9000, s.a.since_ms);
    TEST_ASSERT_EQUAL_UINT32(1, s.a.late_leases);
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_late_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: DHCP lease 192.168.1.37 came after the fallback: ignored, the fixed address "
                             "192.168.50.10 stays until the next link-up", line);
    /* The fixed address's own event (set_ip_info) is no news. */
    TEST_ASSERT_EQUAL(MCAST_ADDR_GOT_SAME, mcast_addr_got(&s.a, FIXED_IP, M24, 0, 9140));
    TEST_ASSERT_EQUAL_UINT32(1, s.a.late_leases);
    /* A server that appears now is not asked: the client stays stopped until the next link-up. */
    s.server = true;
    run(9140, 120000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
    TEST_ASSERT_EQUAL(C_STOPPED, s.client);
    /* A lease lost event meanwhile changes nothing either. */
    mcast_addr_lost(&s.a, 120000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
}

static void test_first_link_down_up_asks_dhcp_again(void)
{
    TEST_ASSERT_TRUE(sim_boot(false, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    link_up(1000);
    run(1000, 10000);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    link_down(20000);
    TEST_ASSERT_EQUAL_UINT(1, s.rearm_lines);
    TEST_ASSERT_FALSE(s.a.fell_back);
    TEST_ASSERT_EQUAL(C_INIT, s.client); /* started while the interface goes down: from the next link-up */
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, s.a.from);
    char line[MCAST_ADDR_LINE_CAP];
    mcast_addr_rearm_line(&s.a, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("hub address: link down: DHCP first again at the next link-up (the fixed address after 8 s "
                             "without a lease)", line);
    run(20000, 25000); /* link down: no fallback, no guard */
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    TEST_ASSERT_EQUAL_UINT(0, s.restarts);
    /* The next link-up asks DHCP first; this time a server answers. */
    s.server = true;
    link_up(25000);
    TEST_ASSERT_EQUAL(C_STARTED, s.client);
    TEST_ASSERT_FALSE(s.ip_ok); /* no static address posted: the client runs */
    run(25000, 40000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_DHCP, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(LEASE_IP, s.a.use_ip);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    /* Down and up again without a server: the fallback again, counted. */
    link_down(40000);
    TEST_ASSERT_EQUAL_UINT(1, s.rearm_lines); /* not fallen back: nothing to re-arm, the glue makes it INIT */
    TEST_ASSERT_EQUAL(C_INIT, s.client);
    s.server = false;
    link_up(41000);
    run(41000, 49020);
    TEST_ASSERT_EQUAL_UINT(2, s.fallback_lines);
    TEST_ASSERT_EQUAL_UINT32(2, s.a.fallbacks);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
}

static void test_first_wait_restarts_at_link_up(void)
{
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    link_up(1000);
    run(1000, 7000);
    link_down(7000); /* 6 s waited */
    run(7000, 12000);
    link_up(12000);
    run(12000, 12000 + 8000 - 20);
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines);
    run(12000 + 8000 - 20, 20100);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    TEST_ASSERT_EQUAL_UINT32(8000, s.a.last_wait_ms);
}

static void test_first_long_wait_lets_the_guard_restart_first(void)
{
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 20));
    link_up(1000);
    run(1000, 21000 - 20);
    TEST_ASSERT_EQUAL_UINT(2, s.restarts); /* at 9 s and 17 s: a fresh DISCOVER while DHCP is still wanted */
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines);
    run(21000 - 20, 200000);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    TEST_ASSERT_EQUAL_UINT(2, s.restarts); /* none after the fallback */
    TEST_ASSERT_EQUAL(C_STOPPED, s.client);
}

static void test_first_lease_lost_with_the_link_up(void)
{
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    s.server = true;
    link_up(1000);
    run(1000, 60000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_DHCP, s.a.from);
    /* The lease expires (the router went), the link stays up: the wait starts anew from the loss. */
    s.server = false;
    s.iface_ip = 0;
    s.ip_ok = false;
    mcast_addr_lost(&s.a, 60000);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, s.a.from);
    TEST_ASSERT_EQUAL_UINT32(8000, mcast_addr_fallback_in_ms(&s.a, 60000));
    run(60000, 68000 - 20);
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines);
    run(68000 - 20, 68100);
    TEST_ASSERT_EQUAL_UINT(1, s.fallback_lines);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_SETTING, s.a.from);
}

static void test_first_lost_event_taken_not_fallen_back(void)
{
    /* The interface has its lease but the "got address" event was lost: the fallback takes the lease instead. */
    TEST_ASSERT_TRUE(sim_boot(true, FIXED_IP, 0, MCAST_ADDR_DHCP_FIRST, 8));
    link_up(1000);
    s.iface_ip = LEASE_IP; /* bound without an event */
    run(1000, 20000);
    TEST_ASSERT_EQUAL_UINT(0, s.fallback_lines);
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_DHCP, s.a.from);
    TEST_ASSERT_EQUAL_HEX32(LEASE_IP, s.a.use_ip);
}

static void test_setting_rule(void)
{
    mcast_addr_t a;
    uint8_t f = 99;
    mcast_addr_init(&a, true, 0, 0, 0);
    TEST_ASSERT_TRUE(mcast_addr_set(&a, 0, 0, 0, 7, 0, &f)); /* not set: the build's way, nothing checked */
    TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_DHCP, a.mode);
    TEST_ASSERT_EQUAL_UINT8(99, f);
    /* sdstore's cases (net_proto's vectors key "hub_address"): refused -> nothing changes */
    const struct {
        uint32_t ip, mask, gw;
        uint8_t fault;
    } c[] = {
        {NP_IPV4(127, 0, 0, 1), M24, 0, NP_HUB_ADDR_BAD_IP},
        {NP_IPV4(169, 254, 9, 9), M24, 0, NP_HUB_ADDR_BAD_IP},
        {NP_IPV4(224, 0, 0, 1), M24, 0, NP_HUB_ADDR_BAD_IP},
        {NP_IPV4(192, 168, 1, 0), M24, 0, NP_HUB_ADDR_BAD_IP},
        {NP_IPV4(192, 168, 1, 255), M24, 0, NP_HUB_ADDR_BAD_IP},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 253), 0, NP_HUB_ADDR_BAD_NETMASK},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 254), 0, NP_HUB_ADDR_BAD_NETMASK},
        {NP_IPV4(10, 0, 0, 1), NP_IPV4(128, 0, 0, 0), 0, NP_HUB_ADDR_BAD_NETMASK},
        {FIXED_IP, M24, FIXED_IP, NP_HUB_ADDR_BAD_GATEWAY},
        {FIXED_IP, M24, NP_IPV4(192, 168, 51, 1), NP_HUB_ADDR_BAD_GATEWAY},
        {FIXED_IP, M24, NP_IPV4(192, 168, 50, 255), NP_HUB_ADDR_BAD_GATEWAY},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        f = 99;
        TEST_ASSERT_FALSE(mcast_addr_set(&a, c[i].ip, c[i].mask, c[i].gw, MCAST_ADDR_DHCP_OFF, 0, &f));
        TEST_ASSERT_EQUAL_UINT8(c[i].fault, f);
        TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_DHCP, a.mode);
        TEST_ASSERT_EQUAL_HEX32(0, a.ip);
    }
    TEST_ASSERT_FALSE(mcast_addr_set(&a, FIXED_IP, M24, 0, 2, 8, &f));
    TEST_ASSERT_EQUAL_UINT8(4, f);
    for (unsigned w = 0; w <= 255; w++) {
        mcast_addr_init(&a, false, FIXED_IP, M24, 0);
        const bool want = w >= 2 && w <= 120;
        TEST_ASSERT_EQUAL(want, mcast_addr_set(&a, NP_IPV4(10, 1, 2, 3), NP_IPV4(255, 255, 0, 0), 0,
                                               MCAST_ADDR_DHCP_FIRST, (uint8_t)w, &f));
        TEST_ASSERT_EQUAL(want ? MCAST_ADDR_MODE_DHCP_FIRST : MCAST_ADDR_MODE_BUILD, a.mode);
        if (!want) {
            TEST_ASSERT_EQUAL_UINT8(5, f);
            TEST_ASSERT_EQUAL_HEX32(FIXED_IP, a.ip); /* the build's address kept */
        }
    }
    /* off ignores the wait */
    mcast_addr_init(&a, false, FIXED_IP, M24, 0);
    TEST_ASSERT_TRUE(mcast_addr_set(&a, NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 252), NP_IPV4(10, 0, 0, 2),
                                    MCAST_ADDR_DHCP_OFF, 250, &f));
    TEST_ASSERT_EQUAL_UINT8(NP_HUB_ADDR_OK, f);
    TEST_ASSERT_EQUAL(MCAST_ADDR_MODE_FIXED, a.mode);
    TEST_ASSERT_EQUAL_UINT8(0, a.wait_s);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(10, 0, 0, 2), a.gw);
}

static void test_clock_stamps_and_wrap(void)
{
    mcast_addr_t a;
    mcast_addr_init(&a, true, 0, 0, 0);
    TEST_ASSERT_TRUE(mcast_addr_set(&a, FIXED_IP, M24, 0, MCAST_ADDR_DHCP_FIRST, 8, NULL));
    mcast_addr_link(&a, true, 1000);
    TEST_ASSERT_FALSE(mcast_addr_due(&a, 999)); /* stamped after "now": 0 ms, never 49 days */
    TEST_ASSERT_EQUAL_UINT32(8000, mcast_addr_fallback_in_ms(&a, 999));
    mcast_addr_link(&a, false, 2000);
    mcast_addr_link(&a, true, 0xFFFFF000u); /* 4.1 s before the wrap */
    TEST_ASSERT_FALSE(mcast_addr_due(&a, 0xFFFFFFFFu));
    TEST_ASSERT_FALSE(mcast_addr_due(&a, 0x00000F00u)); /* 7.936 s */
    TEST_ASSERT_EQUAL_UINT32(64, mcast_addr_fallback_in_ms(&a, 0x00000F00u));
    TEST_ASSERT_TRUE(mcast_addr_due(&a, 0x00000F40u)); /* 8.000 s */
    mcast_addr_fell_back(&a, 0x00000F40u);
    TEST_ASSERT_EQUAL_UINT32(8000, a.last_wait_ms);
    TEST_ASSERT_FALSE(mcast_addr_due(&a, 0x00100000u));
    TEST_ASSERT_EQUAL_UINT32(0, mcast_addr_fallback_in_ms(&a, 0x00100000u));
    /* a "got address" while the link is down is stale: no change */
    mcast_addr_link(&a, false, 0x00200000u);
    TEST_ASSERT_EQUAL(MCAST_ADDR_GOT_SAME, mcast_addr_got(&a, LEASE_IP, M24, 0, 0x00200001u));
    TEST_ASSERT_EQUAL(MCAST_ADDR_FROM_NONE, a.from);
}

static void test_names(void)
{
    TEST_ASSERT_EQUAL_STRING("build", mcast_addr_mode_name(MCAST_ADDR_MODE_BUILD));
    TEST_ASSERT_EQUAL_STRING("dhcp", mcast_addr_mode_name(MCAST_ADDR_MODE_DHCP));
    TEST_ASSERT_EQUAL_STRING("fixed", mcast_addr_mode_name(MCAST_ADDR_MODE_FIXED));
    TEST_ASSERT_EQUAL_STRING("dhcp_first", mcast_addr_mode_name(MCAST_ADDR_MODE_DHCP_FIRST));
    TEST_ASSERT_EQUAL_STRING("?", mcast_addr_mode_name(4));
    TEST_ASSERT_EQUAL_STRING("none", mcast_addr_from_name(MCAST_ADDR_FROM_NONE));
    TEST_ASSERT_EQUAL_STRING("dhcp", mcast_addr_from_name(MCAST_ADDR_FROM_DHCP));
    TEST_ASSERT_EQUAL_STRING("setting", mcast_addr_from_name(MCAST_ADDR_FROM_SETTING));
    TEST_ASSERT_EQUAL_STRING("build", mcast_addr_from_name(MCAST_ADDR_FROM_BUILD));
    TEST_ASSERT_EQUAL_STRING("?", mcast_addr_from_name(4));
    /* the longest lines fit */
    mcast_addr_t a;
    mcast_addr_init(&a, true, 0, 0, 0);
    TEST_ASSERT_TRUE(mcast_addr_set(&a, NP_IPV4(223, 255, 255, 254), NP_IPV4(255, 255, 255, 252),
                                    NP_IPV4(223, 255, 255, 253), MCAST_ADDR_DHCP_FIRST, 120, NULL));
    a.fallbacks = 4294967295u;
    a.last_wait_ms = 4294967295u;
    a.late_ip = NP_IPV4(255, 255, 255, 255);
    char line[MCAST_ADDR_LINE_CAP];
    TEST_ASSERT_LESS_THAN(MCAST_ADDR_LINE_CAP, mcast_addr_boot_line(&a, line, sizeof line));
    TEST_ASSERT_LESS_THAN(MCAST_ADDR_LINE_CAP, mcast_addr_fallback_line(&a, line, sizeof line));
    TEST_ASSERT_LESS_THAN(MCAST_ADDR_LINE_CAP, mcast_addr_late_line(&a, line, sizeof line));
    TEST_ASSERT_LESS_THAN(MCAST_ADDR_LINE_CAP, mcast_addr_rearm_line(&a, line, sizeof line));
}

void run_mcast_addr_tests(void)
{
    RUN_TEST(test_nothing_set_static_build_as_before);
    RUN_TEST(test_nothing_set_dhcp_build_as_before);
    RUN_TEST(test_fixed_at_once_and_over_link_changes);
    RUN_TEST(test_fixed_guard_quiet_without_the_event);
    RUN_TEST(test_first_lease_in_time);
    RUN_TEST(test_first_falls_back_and_the_guard_stays_quiet);
    RUN_TEST(test_first_lease_after_the_fallback_is_ignored);
    RUN_TEST(test_first_link_down_up_asks_dhcp_again);
    RUN_TEST(test_first_wait_restarts_at_link_up);
    RUN_TEST(test_first_long_wait_lets_the_guard_restart_first);
    RUN_TEST(test_first_lease_lost_with_the_link_up);
    RUN_TEST(test_first_lost_event_taken_not_fallen_back);
    RUN_TEST(test_setting_rule);
    RUN_TEST(test_clock_stamps_and_wrap);
    RUN_TEST(test_names);
}
