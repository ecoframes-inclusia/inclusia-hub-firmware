/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's hub address and restart (docs/control-api.md "The hub's address and restart", 2026-10-26):
 * the dotted quad, hub_address's fields, the keys and texts, the way of a start, where an address came from,
 * status.network's line, the answer's line, the two "between films" rules and the journal. tools/api_sim/sim_hubaddr.py
 * (--hub-address) writes the same texts (contract_test's check_hub_address_sim): keep both in step.
 */
#include <string.h>

#include "hub_api.h"
#include "unity.h"

/* An address in network byte order from its text (the test's own values are valid). */
static uint32_t A(const char *s)
{
    uint32_t a = 0;
    TEST_ASSERT_TRUE_MESSAGE(hub_api_ipv4_parse(s, &a), s);
    return a;
}

static void test_net_ipv4(void)
{
    uint32_t a = 0;
    TEST_ASSERT_TRUE(hub_api_ipv4_parse("192.168.50.10", &a));
    const unsigned char *b = (const unsigned char *)&a; /* network byte order: the first number first in memory */
    TEST_ASSERT_EQUAL_UINT8(192, b[0]);
    TEST_ASSERT_EQUAL_UINT8(168, b[1]);
    TEST_ASSERT_EQUAL_UINT8(50, b[2]);
    TEST_ASSERT_EQUAL_UINT8(10, b[3]);
    char t[16];
    TEST_ASSERT_EQUAL_STRING("192.168.50.10", hub_api_ipv4_text(a, t, sizeof t));
    TEST_ASSERT_EQUAL_STRING("255.255.255.255", hub_api_ipv4_text(A("255.255.255.255"), t, sizeof t));
    TEST_ASSERT_EQUAL_STRING("0.0.0.0", hub_api_ipv4_text(0, t, sizeof t));
    TEST_ASSERT_TRUE(hub_api_ipv4_parse("0.0.0.0", NULL)); /* syntax only */
    TEST_ASSERT_TRUE(hub_api_ipv4_parse("10.0.0.1", NULL));
    /* As hub_storage_ipv4_parse(): no leading zero, no sign, no spaces, four parts, nothing else. */
    static const char *const bad[] = {"", "192.168.50", "192.168.50.10.1", "192.168.050.10", "192.168.50.010",
                                      "00.1.2.3", "256.1.1.1", "1.2.3.1000", " 1.2.3.4", "1.2.3.4 ", "1. 2.3.4",
                                      "+1.2.3.4", "1.2.3.-4", "1..2.3", ".1.2.3", "1.2.3.", "a.b.c.d", "1,2,3,4",
                                      "0x1.2.3.4", "1.2.3.4/24"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(hub_api_ipv4_parse(bad[i], &a), bad[i]);
    }
    TEST_ASSERT_FALSE(hub_api_ipv4_parse(NULL, &a));
}

static hub_api_err_t parse(const char *address, const char *netmask, const char *gateway, const char *dhcp,
                           const char *wait, const char *clear, hub_api_hub_addr_t *out, int *bad)
{
    const hub_api_req_t rq = {.cmd = HUB_API_CMD_HUB_ADDRESS, .address = address, .netmask = netmask,
                              .gateway = gateway, .dhcp = dhcp, .dhcp_wait = wait, .clear = clear};
    return hub_api_hub_addr_parse(&rq, out, bad);
}

static void test_net_parse(void)
{
    hub_api_hub_addr_t a;
    int bad = -1;
    /* the defaults: mask /24, no gateway, no DHCP */
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("192.168.50.20", NULL, NULL, NULL, NULL, NULL, &a, &bad));
    TEST_ASSERT_EQUAL_UINT32(A("192.168.50.20"), a.ip);
    TEST_ASSERT_EQUAL_UINT32(A("255.255.255.0"), a.netmask);
    TEST_ASSERT_EQUAL_UINT32(0, a.gw);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HUB_DHCP_OFF, a.dhcp);
    TEST_ASSERT_EQUAL_UINT8(0, a.dhcp_wait_s);
    TEST_ASSERT_EQUAL_INT(HUB_API_HUB_KEYS, bad);
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("192.168.50.20", "", "", "", "", "0", &a, NULL)); /* empty = absent */
    TEST_ASSERT_EQUAL_UINT32(A("255.255.255.0"), a.netmask);
    /* every field */
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("10.1.2.3", "255.255.0.0", "10.1.0.1", "first", "30", NULL, &a, NULL));
    TEST_ASSERT_EQUAL_UINT32(A("10.1.2.3"), a.ip);
    TEST_ASSERT_EQUAL_UINT32(A("255.255.0.0"), a.netmask);
    TEST_ASSERT_EQUAL_UINT32(A("10.1.0.1"), a.gw);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HUB_DHCP_FIRST, a.dhcp);
    TEST_ASSERT_EQUAL_UINT8(30, a.dhcp_wait_s);
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("10.1.2.3", NULL, "0.0.0.0", "first", NULL, NULL, &a, NULL));
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HUB_DHCP_WAIT_DEFAULT, a.dhcp_wait_s);
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("10.1.2.3", NULL, NULL, "first", "2", NULL, &a, NULL));
    TEST_ASSERT_EQUAL_UINT8(2, a.dhcp_wait_s);
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("10.1.2.3", NULL, NULL, "first", "120", NULL, &a, NULL));
    TEST_ASSERT_EQUAL_UINT8(120, a.dhcp_wait_s);
    /* dhcp_wait is read only with first */
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("10.1.2.3", NULL, NULL, "off", "nonsense", NULL, &a, NULL));
    TEST_ASSERT_EQUAL_UINT8(0, a.dhcp_wait_s);
    /* a clear: the other fields are not read */
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("x", "y", "z", "never", "0", "1", &a, &bad));
    TEST_ASSERT_EQUAL_UINT32(0, a.ip);
    TEST_ASSERT_EQUAL_UINT32(0, a.netmask);
    /* the refusals, in the order clear, address, netmask, gateway, dhcp, dhcp_wait */
    static const struct {
        const char *f[6];
        int key;
    } no[] = {
        {{"10.1.2.3", NULL, NULL, NULL, NULL, "2"}, HUB_API_HUB_KEY_CLEAR},
        {{"x", "y", NULL, NULL, NULL, "yes"}, HUB_API_HUB_KEY_CLEAR},
        {{NULL, NULL, NULL, NULL, NULL, NULL}, 0},
        {{"", NULL, NULL, NULL, NULL, "0"}, 0},
        {{"0.0.0.0", NULL, NULL, NULL, NULL, NULL}, 0},
        {{"192.168.050.20", "255.0", NULL, NULL, NULL, NULL}, 0},
        {{"192.168.50.20", "255.255.255", "x", NULL, NULL, NULL}, 1},
        {{"192.168.50.20", NULL, "192.168.50.1 ", "maybe", NULL, NULL}, 2},
        {{"192.168.50.20", NULL, NULL, "OFF", NULL, NULL}, 3},
        {{"192.168.50.20", NULL, NULL, "on", NULL, NULL}, 3},
        {{"192.168.50.20", NULL, NULL, "first", "1", NULL}, 4},
        {{"192.168.50.20", NULL, NULL, "first", "121", NULL}, 4},
        {{"192.168.50.20", NULL, NULL, "first", "08", NULL}, 4},
        {{"192.168.50.20", NULL, NULL, "first", "8s", NULL}, 4},
        {{"192.168.50.20", NULL, NULL, "first", "1000", NULL}, 4},
    };
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        bad = -1;
        a.ip = 1;
        TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, parse(no[i].f[0], no[i].f[1], no[i].f[2], no[i].f[3], no[i].f[4],
                                                     no[i].f[5], &a, &bad));
        TEST_ASSERT_EQUAL_INT(no[i].key, bad);
        TEST_ASSERT_EQUAL_UINT32(0, a.ip); /* zeroed */
    }
    /* the range rule is hub_storage's: syntax-valid addresses outside it pass here */
    TEST_ASSERT_EQUAL(HUB_API_OK, parse("127.0.0.1", "255.255.255.255", "224.0.0.1", NULL, NULL, NULL, &a, NULL));
}

static void test_net_names(void)
{
    static const char *const keys[] = {"hub_address", "hub_netmask", "hub_gateway", "hub_dhcp", "hub_dhcp_wait"};
    static const char *const fields[] = {"address", "netmask", "gateway", "dhcp", "dhcp_wait", "clear"};
    for (int k = 0; k < HUB_API_HUB_KEYS; k++) {
        TEST_ASSERT_EQUAL_STRING(keys[k], hub_api_hub_addr_key(k));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_hub_addr_key(HUB_API_HUB_KEYS));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_hub_addr_key(-1));
    for (int k = 0; k <= HUB_API_HUB_KEY_CLEAR; k++) {
        TEST_ASSERT_EQUAL_STRING(fields[k], hub_api_hub_addr_field(k));
        const char *t = hub_api_hub_addr_rule_text(k);
        TEST_ASSERT_TRUE(strlen(t) < 128); /* hub_ctl_result_t.message */
        TEST_ASSERT_EQUAL_INT(0, strncmp(t, fields[k], strlen(fields[k]))); /* names its field */
        TEST_ASSERT_EQUAL_CHAR(':', t[strlen(fields[k])]);
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_hub_addr_field(6));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_hub_addr_rule_text(6));
    TEST_ASSERT_EQUAL_STRING("address: the hub's IPv4 address a.b.c.d; not 0.x, 127.x, 169.254.x, 224.0.0.0 and "
                             "above, nor the subnet's first or last address",
                             hub_api_hub_addr_rule_text(0));
    TEST_ASSERT_EQUAL_STRING("netmask: a contiguous mask from 255.0.0.0 to 255.255.255.252",
                             hub_api_hub_addr_rule_text(1));
    TEST_ASSERT_EQUAL_STRING("gateway: 0.0.0.0 (none) or an address of the hub's subnet other than the hub's",
                             hub_api_hub_addr_rule_text(2));
    TEST_ASSERT_EQUAL_STRING("dhcp: off or first", hub_api_hub_addr_rule_text(3));
    TEST_ASSERT_EQUAL_STRING("dhcp_wait: 2..120 (seconds)", hub_api_hub_addr_rule_text(4));
    TEST_ASSERT_EQUAL_STRING("clear: 0 or 1", hub_api_hub_addr_rule_text(5));
    TEST_ASSERT_EQUAL_STRING("off", hub_api_hub_dhcp_name(0));
    TEST_ASSERT_EQUAL_STRING("first", hub_api_hub_dhcp_name(1));
    TEST_ASSERT_EQUAL_STRING("", hub_api_hub_dhcp_name(2));
    static const char *const modes[] = {"off", "build", "dhcp", "fixed", "dhcp_first"};
    for (int m = 0; m < 5; m++) {
        TEST_ASSERT_EQUAL_STRING(modes[m], hub_api_net_mode_name((hub_api_net_mode_t)m));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_net_mode_name((hub_api_net_mode_t)5));
    static const char *const froms[] = {"none", "dhcp", "setting", "build"};
    for (int f = 0; f < 4; f++) {
        TEST_ASSERT_EQUAL_STRING(froms[f], hub_api_net_from_name((hub_api_net_from_t)f));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_net_from_name((hub_api_net_from_t)4));
    hub_api_cmd_t c;
    TEST_ASSERT_TRUE(hub_api_cmd_parse("hub_address", &c));
    TEST_ASSERT_EQUAL(HUB_API_CMD_HUB_ADDRESS, c);
    TEST_ASSERT_TRUE(hub_api_cmd_parse("restart", &c));
    TEST_ASSERT_EQUAL(HUB_API_CMD_RESTART, c);
    TEST_ASSERT_EQUAL_INT(23, HUB_API_CMDS); /* pending_answer, 2026-11-03 (test_panel.c) */
}

static const hub_api_net_build_t BUILD_DHCP = {.network = true, .dhcp = true};
static hub_api_net_build_t build_static(void)
{
    return (hub_api_net_build_t){.network = true, .ip = A("192.168.50.10"), .netmask = A("255.255.255.0")};
}

static void test_net_plan_and_from(void)
{
    const hub_api_net_build_t st = build_static();
    const hub_api_net_build_t none = {0};
    hub_api_net_plan_t p;
    /* no setting: the build's way */
    hub_api_net_plan(NULL, &st, &p);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_BUILD, p.mode);
    TEST_ASSERT_EQUAL_UINT32(A("192.168.50.10"), p.ip);
    TEST_ASSERT_EQUAL_UINT32(A("255.255.255.0"), p.netmask);
    TEST_ASSERT_EQUAL_UINT32(0, p.gw);
    const hub_api_hub_addr_t cleared = {0};
    hub_api_net_plan(&cleared, &BUILD_DHCP, &p);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_DHCP, p.mode);
    TEST_ASSERT_EQUAL_UINT32(0, p.ip);
    hub_api_net_plan(NULL, &none, &p);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_OFF, p.mode);
    hub_api_net_plan(NULL, NULL, &p);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_OFF, p.mode);
    /* a setting wins over the build */
    const hub_api_hub_addr_t fixed = {A("192.168.50.20"), A("255.255.255.0"), A("192.168.50.1"), 0, 0};
    hub_api_net_plan(&fixed, &BUILD_DHCP, &p);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_FIXED, p.mode);
    TEST_ASSERT_EQUAL_UINT32(A("192.168.50.20"), p.ip);
    TEST_ASSERT_EQUAL_UINT32(A("192.168.50.1"), p.gw);
    TEST_ASSERT_EQUAL_UINT8(0, p.dhcp_wait_s);
    hub_api_hub_addr_t first = fixed;
    first.dhcp = HUB_API_HUB_DHCP_FIRST;
    hub_api_net_plan(&first, &st, &p);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_DHCP_FIRST, p.mode);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HUB_DHCP_WAIT_DEFAULT, p.dhcp_wait_s); /* 0 counts as the default */
    first.dhcp_wait_s = 30;
    hub_api_net_plan(&first, &st, &p);
    TEST_ASSERT_EQUAL_UINT8(30, p.dhcp_wait_s);
    hub_api_net_plan(&fixed, &none, &p); /* no network: the setting does nothing */
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_OFF, p.mode);
    TEST_ASSERT_EQUAL_UINT32(0, p.ip);

    /* where the address came from */
    hub_api_net_plan_t now;
    hub_api_net_plan(&fixed, &st, &now);
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_NONE, hub_api_net_from(&now, 0, true));
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_SETTING, hub_api_net_from(&now, A("192.168.50.20"), false));
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_BUILD, hub_api_net_from(&now, A("192.168.50.10"), false)); /* not taken yet */
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_DHCP, hub_api_net_from(&now, A("192.168.1.34"), true));
    hub_api_net_plan(&first, &st, &now);
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_DHCP, hub_api_net_from(&now, A("192.168.1.34"), true)); /* DHCP answered */
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_SETTING, hub_api_net_from(&now, A("192.168.50.20"), false)); /* after the wait */
    hub_api_net_plan(NULL, &st, &now);
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_BUILD, hub_api_net_from(&now, A("192.168.50.10"), false));
    hub_api_net_plan(NULL, &BUILD_DHCP, &now);
    TEST_ASSERT_EQUAL(HUB_API_NET_FROM_DHCP, hub_api_net_from(&now, A("192.168.1.34"), true));
}

static void test_net_texts(void)
{
    const hub_api_net_build_t st = build_static();
    hub_api_net_t n;
    char buf[224];
    memset(&n, 0, sizeof n);
    TEST_ASSERT_EQUAL_STRING("This firmware has no network.", hub_api_net_text(&n, buf, sizeof buf));
    const hub_api_hub_addr_t fixed = {A("192.168.50.20"), A("255.255.255.0"), 0, 0, 0};
    hub_api_net_plan(&fixed, &st, &n.now);
    TEST_ASSERT_EQUAL_STRING("No network: the Ethernet cable is not connected.", hub_api_net_text(&n, buf, sizeof buf));
    n.link_up = true;
    TEST_ASSERT_EQUAL_STRING("No address yet.", hub_api_net_text(&n, buf, sizeof buf));
    n.ip = A("192.168.50.20");
    n.from = HUB_API_NET_FROM_SETTING;
    TEST_ASSERT_EQUAL_STRING("Address 192.168.50.20, the fixed address from the settings.",
                             hub_api_net_text(&n, buf, sizeof buf));
    n.ip = A("192.168.50.10");
    n.from = HUB_API_NET_FROM_BUILD;
    TEST_ASSERT_EQUAL_STRING("Address 192.168.50.10, this firmware's fixed address.",
                             hub_api_net_text(&n, buf, sizeof buf));
    hub_api_net_plan(NULL, &BUILD_DHCP, &n.now);
    n.ip = 0;
    n.from = HUB_API_NET_FROM_NONE;
    TEST_ASSERT_EQUAL_STRING("No address yet: waiting for a DHCP server.", hub_api_net_text(&n, buf, sizeof buf));
    n.ip = A("192.168.1.34");
    n.from = HUB_API_NET_FROM_DHCP;
    TEST_ASSERT_EQUAL_STRING("Address 192.168.1.34 from the DHCP server.", hub_api_net_text(&n, buf, sizeof buf));
    /* a setting saved this boot */
    n.has_next = true;
    hub_api_net_plan(&fixed, &BUILD_DHCP, &n.next);
    TEST_ASSERT_EQUAL_STRING("Address 192.168.1.34 from the DHCP server. From the next start: 192.168.50.20 (fixed). "
                             "Restart the hub to use it.",
                             hub_api_net_text(&n, buf, sizeof buf));
    hub_api_hub_addr_t first = fixed;
    first.dhcp = HUB_API_HUB_DHCP_FIRST;
    hub_api_net_plan(&first, &BUILD_DHCP, &n.next);
    TEST_ASSERT_EQUAL_STRING("Address 192.168.1.34 from the DHCP server. From the next start: DHCP first, else "
                             "192.168.50.20. Restart the hub to use it.",
                             hub_api_net_text(&n, buf, sizeof buf));
    hub_api_net_plan(NULL, &st, &n.next);
    TEST_ASSERT_EQUAL_STRING("Address 192.168.1.34 from the DHCP server. From the next start: this firmware's fixed "
                             "address 192.168.50.10. Restart the hub to use it.",
                             hub_api_net_text(&n, buf, sizeof buf));
    hub_api_net_plan(NULL, &BUILD_DHCP, &n.next);
    TEST_ASSERT_EQUAL_STRING("Address 192.168.1.34 from the DHCP server. From the next start: an address from a DHCP "
                             "server. Restart the hub to use it.",
                             hub_api_net_text(&n, buf, sizeof buf));
    /* the longest one fits 224 bytes; a short buffer is cut, never overrun */
    n.ip = A("255.255.255.254");
    n.from = HUB_API_NET_FROM_SETTING;
    hub_api_net_plan(&(hub_api_hub_addr_t){A("255.255.255.253"), A("255.255.255.252"), 0, 1, 120}, &st, &n.next);
    TEST_ASSERT_TRUE(strlen(hub_api_net_text(&n, buf, sizeof buf)) < sizeof buf - 1);
    char small[12];
    TEST_ASSERT_EQUAL_STRING("Address 255", hub_api_net_text(&n, small, sizeof small));

    /* the answer's line */
    hub_api_net_plan_t p;
    hub_api_net_plan(&fixed, &st, &p);
    TEST_ASSERT_EQUAL_STRING("Saved: from its next start the hub uses 192.168.50.20 (no DHCP). Restart the hub to use "
                             "it.",
                             hub_api_hub_addr_saved_text(&p, buf, sizeof buf));
    hub_api_net_plan(&first, &st, &p);
    TEST_ASSERT_EQUAL_STRING("Saved: from its next start the hub asks a DHCP server first and uses 192.168.50.20 if "
                             "none answers within 8 s. Restart the hub to use it.",
                             hub_api_hub_addr_saved_text(&p, buf, sizeof buf));
    hub_api_net_plan(NULL, &st, &p);
    TEST_ASSERT_EQUAL_STRING("Cleared: from its next start the hub takes this firmware's fixed address 192.168.50.10. "
                             "Restart the hub to use it.",
                             hub_api_hub_addr_saved_text(&p, buf, sizeof buf));
    hub_api_net_plan(NULL, &BUILD_DHCP, &p);
    TEST_ASSERT_EQUAL_STRING("Cleared: from its next start the hub asks a DHCP server for its address. Restart the hub "
                             "to use it.",
                             hub_api_hub_addr_saved_text(&p, buf, sizeof buf));
    hub_api_net_plan(NULL, NULL, &p);
    TEST_ASSERT_EQUAL_STRING("This firmware has no network.", hub_api_hub_addr_saved_text(&p, buf, sizeof buf));

    TEST_ASSERT_EQUAL_STRING("The hub restarts in 1 s.", hub_api_restart_text(HUB_API_RESTART_DELAY_MS, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("The hub restarts in 1 s.", hub_api_restart_text(0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("The hub restarts in 1 s.", hub_api_restart_text(400, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("The hub restarts in 2 s.", hub_api_restart_text(1001, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Restart the hub? Every broadcast and phone stream stops until the hub is back.",
                             HUB_API_RESTART_CONFIRM_TEXT);
}

/* The two "between films" rules alone (hub_api_show_names_check()'s rules 2 and 3). */
static hub_api_show_names_t film_state(int state, int32_t countdown_ms, uint64_t quiet_ms)
{
    static hub_api_np_t np;
    hub_api_np_init(&np);
    if (state >= 0) {
        hub_api_np_report_t r;
        memset(&r, 0, sizeof r);
        r.state = (uint8_t)state;
        r.running = state == HUB_API_NP_PLAYING;
        r.countdown_ms = countdown_ms;
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1000, NULL, NULL, NULL));
    }
    return hub_api_film_check(&np, 1000, quiet_ms);
}

static void test_net_between_films(void)
{
    const uint64_t quiet = HUB_API_SHOW_QUIET_MS;
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_OK, hub_api_film_check(NULL, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_OK, film_state(-1, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_SOUND, film_state(-1, 0, quiet - 1));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_OK, film_state(HUB_API_NP_OFF, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_OK, film_state(HUB_API_NP_STOPPED, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_OK, film_state(HUB_API_NP_HOLDING, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_OK, film_state(HUB_API_NP_ARMED, HUB_API_SHOW_ARMED_MIN_MS, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_FILM, film_state(HUB_API_NP_ARMED, HUB_API_SHOW_ARMED_MIN_MS - 1, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_FILM, film_state(HUB_API_NP_PLAYING, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_FILM, film_state(HUB_API_NP_PAUSED, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_FILM, film_state(HUB_API_NP_BLACKOUT, 0, quiet));
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_FILM, film_state(HUB_API_NP_PLAYING, 0, 0)); /* the report first */
    TEST_ASSERT_EQUAL(HUB_API_SHOW_NAMES_SOUND, film_state(HUB_API_NP_STOPPED, 0, 10));

    TEST_ASSERT_EQUAL_STRING("A film is playing or starts within 10 s: change the hub's address between films.",
                             hub_api_film_text(HUB_API_CMD_HUB_ADDRESS, HUB_API_SHOW_NAMES_FILM));
    TEST_ASSERT_EQUAL_STRING("The USB input carries sound: change the hub's address between films.",
                             hub_api_film_text(HUB_API_CMD_HUB_ADDRESS, HUB_API_SHOW_NAMES_SOUND));
    TEST_ASSERT_EQUAL_STRING("A film is playing or starts within 10 s: restart the hub between films.",
                             hub_api_film_text(HUB_API_CMD_RESTART, HUB_API_SHOW_NAMES_FILM));
    TEST_ASSERT_EQUAL_STRING("The USB input carries sound: restart the hub between films.",
                             hub_api_film_text(HUB_API_CMD_RESTART, HUB_API_SHOW_NAMES_SOUND));
    TEST_ASSERT_EQUAL_STRING("", hub_api_film_text(HUB_API_CMD_RESTART, HUB_API_SHOW_NAMES_OK));
    TEST_ASSERT_EQUAL_STRING("", hub_api_film_text(HUB_API_CMD_STOP, HUB_API_SHOW_NAMES_FILM));
    for (int cmd = HUB_API_CMD_HUB_ADDRESS; cmd <= HUB_API_CMD_RESTART; cmd++) {
        TEST_ASSERT_TRUE(strlen(hub_api_film_text((hub_api_cmd_t)cmd, HUB_API_SHOW_NAMES_FILM)) < 128);
    }
}

static void test_net_journal(void)
{
    const hub_api_who_t lan = {HUB_API_FROM_LAN, "op-app/0.9", "192.168.50.21"};
    const hub_api_who_t cable = {HUB_API_FROM_CABLE, "hubctl", NULL};
    char buf[256];
    hub_api_req_t rq = {.cmd = HUB_API_CMD_HUB_ADDRESS, .address = "192.168.50.20", .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.21 op-app/0.9 hub_address address=192.168.50.20 netmask=255.255.255.0 "
                             "gateway=0.0.0.0 dhcp=off -> OK",
                             hub_api_journal_text(&lan, &rq, "OK", buf, sizeof buf));
    rq.dhcp = "first";
    rq.dhcp_wait = "30";
    rq.gateway = "192.168.50.1";
    TEST_ASSERT_EQUAL_STRING("cable hubctl hub_address address=192.168.50.20 netmask=255.255.255.0 "
                             "gateway=192.168.50.1 dhcp=first dhcp_wait=30 -> FILM_PLAYING",
                             hub_api_journal_text(&cable, &rq, "FILM_PLAYING", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_HUB_ADDRESS, .clear = "1", .address = "ignored"};
    TEST_ASSERT_EQUAL_STRING("cable hubctl hub_address clear=1 -> OK",
                             hub_api_journal_text(&cable, &rq, "OK", buf, sizeof buf));
    /* refused: the fields as sent, one short word each */
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_HUB_ADDRESS, .address = "192.168.050.20 and more", .dhcp = "off"};
    TEST_ASSERT_EQUAL_STRING("cable hubctl hub_address address=192.168.050.20_ dhcp=off -> BAD_ARG",
                             hub_api_journal_text(&cable, &rq, "BAD_ARG", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_HUB_ADDRESS};
    TEST_ASSERT_EQUAL_STRING("cable hubctl hub_address -> BAD_ARG",
                             hub_api_journal_text(&cable, &rq, "BAD_ARG", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_RESTART, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("cable hubctl restart confirm=1 -> OK", hub_api_journal_text(&cable, &rq, "OK", buf,
                                                                                          sizeof buf));
    rq.confirmed = false;
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.21 op-app/0.9 restart -> CONFIRM_REQUIRED",
                             hub_api_journal_text(&lan, &rq, "CONFIRM_REQUIRED", buf, sizeof buf));
    /* the longest entry: a LAN client of 40 + 40 bytes and every field refused fits hub_ctl's 256 bytes */
    const hub_api_who_t big = {HUB_API_FROM_LAN, "cccccccccccccccccccccccccccccccccccccccc",
                               "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"};
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_HUB_ADDRESS, .clear = "xxxxxxxxxxxxxxxxxxxxx",
                         .address = "xxxxxxxxxxxxxxxxxxxxx", .netmask = "xxxxxxxxxxxxxxxxxxxxx",
                         .gateway = "xxxxxxxxxxxxxxxxxxxxx", .dhcp = "xxxxxxxxxxxxxxxxxxxxx",
                         .dhcp_wait = "xxxxxxxxxxxxxxxxxxxxx"};
    const char *t = hub_api_journal_text(&big, &rq, "BAD_ARG", buf, sizeof buf);
    TEST_ASSERT_TRUE(strlen(t) < sizeof buf - 1);
    TEST_ASSERT_EQUAL_STRING(" -> BAD_ARG", t + strlen(t) - 11);
}

void run_net_tests(void)
{
    RUN_TEST(test_net_ipv4);
    RUN_TEST(test_net_parse);
    RUN_TEST(test_net_names);
    RUN_TEST(test_net_plan_and_from);
    RUN_TEST(test_net_texts);
    RUN_TEST(test_net_between_films);
    RUN_TEST(test_net_journal);
}
