/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's Auracast chain (docs/control-api.md "The Auracast chain", 2026-10-24): the latency rule
 * and question, the Wi-Fi to Bluetooth channel table of the research note, the map, the avoid_wifi field, the
 * operator's line, applied, the transmitters' slot words, kit.ini and the journal. tools/api_sim/api_sim.py
 * (--chain) uses the same table and texts (contract_test's check_chain_sim): keep both in step.
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "unity.h"

static void test_chain_latency(void)
{
    TEST_ASSERT_TRUE(hub_api_latency_ok(0));
    TEST_ASSERT_TRUE(hub_api_latency_ok(20000));
    TEST_ASSERT_TRUE(hub_api_latency_ok(131000));
    TEST_ASSERT_TRUE(hub_api_latency_ok(1000000));
    TEST_ASSERT_FALSE(hub_api_latency_ok(1));
    TEST_ASSERT_FALSE(hub_api_latency_ok(19999));
    TEST_ASSERT_FALSE(hub_api_latency_ok(1000001));

    TEST_ASSERT_EQUAL_STRING("estimate", hub_api_path_source_name(HUB_API_PATH_ESTIMATE));
    TEST_ASSERT_EQUAL_STRING("measured", hub_api_path_source_name(HUB_API_PATH_MEASURED));
    TEST_ASSERT_EQUAL_STRING("reported", hub_api_path_source_name(HUB_API_PATH_REPORTED));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_path_source_name((hub_api_path_source_t)9));

    char buf[96];
    TEST_ASSERT_EQUAL_STRING("Applying moves the Auracast sound 5.5 ms earlier: Auracast listeners hear a short jump.",
                             hub_api_latency_confirm_text(125500, 131000, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying moves the Auracast sound 25.5 ms later: Auracast listeners hear a short jump.",
                             hub_api_latency_confirm_text(125500, 100000, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying moves the Auracast sound 0.1 ms earlier: Auracast listeners hear a short jump.",
                             hub_api_latency_confirm_text(125500, 125560, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying keeps the Auracast sound where it is.",
                             hub_api_latency_confirm_text(125500, 125500, buf, sizeof buf));
}

/* The research note's table (channels-coexistence.md section 2, "standard <= 11 MHz"). */
static void test_chain_wifi_table(void)
{
    static const unsigned want[13][2] = {{0, 9},   {1, 11},  {4, 13},  {6, 16},  {9, 18},  {11, 21}, {13, 23},
                                         {15, 26}, {18, 28}, {20, 31}, {23, 33}, {25, 36}, {28, 36}};
    for (unsigned w = 1; w <= 13; w++) {
        unsigned lo = 99, hi = 99;
        TEST_ASSERT_TRUE(hub_api_wifi_excluded(w, &lo, &hi));
        TEST_ASSERT_EQUAL_UINT_MESSAGE(want[w - 1][0], lo, "lo");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(want[w - 1][1], hi, "hi");
    }
    TEST_ASSERT_FALSE(hub_api_wifi_excluded(0, NULL, NULL));
    TEST_ASSERT_FALSE(hub_api_wifi_excluded(14, NULL, NULL));
}

static void test_chain_map(void)
{
    uint8_t m[HUB_API_CHAN_MAP_LEN];
    char hex[HUB_API_CHAN_MAP_HEX];
    TEST_ASSERT_EQUAL_UINT(37, hub_api_chan_map_from_wifi(0, m));
    TEST_ASSERT_EQUAL_STRING("ffffffff1f", hub_api_chan_map_hex(m, hex));
    TEST_ASSERT_EQUAL_UINT(27, hub_api_chan_map_from_wifi(1u << 0, m)); /* Wi-Fi 1 */
    TEST_ASSERT_EQUAL_STRING("00fcffff1f", hub_api_chan_map_hex(m, hex));
    TEST_ASSERT_EQUAL_UINT(16, hub_api_chan_map_from_wifi((1u << 0) | (1u << 5), m)); /* 1 + 6 */
    TEST_ASSERT_EQUAL_STRING("0004c0ff1f", hub_api_chan_map_hex(m, hex));
    TEST_ASSERT_EQUAL_UINT(16, hub_api_chan_map_count(m));
    TEST_ASSERT_EQUAL_UINT(26, hub_api_chan_map_from_wifi(1u << 5, m));                 /* 6 */
    TEST_ASSERT_EQUAL_UINT(26, hub_api_chan_map_from_wifi(1u << 10, m));                /* 11 */
    TEST_ASSERT_EQUAL_UINT(16, hub_api_chan_map_from_wifi((1u << 0) | (1u << 10), m));  /* 1 + 11 */
    TEST_ASSERT_EQUAL_UINT(15, hub_api_chan_map_from_wifi((1u << 5) | (1u << 10), m));  /* 6 + 11 */
    TEST_ASSERT_EQUAL_UINT(5, hub_api_chan_map_from_wifi((1u << 0) | (1u << 5) | (1u << 10), m)); /* 1 + 6 + 11 */
    TEST_ASSERT_EQUAL_STRING("000440001c", hub_api_chan_map_hex(m, hex)); /* 10, 22, 34, 35, 36 */
    TEST_ASSERT_EQUAL_UINT(0, hub_api_chan_map_from_wifi(HUB_API_WIFI_ALL, m));
    uint8_t high[HUB_API_CHAN_MAP_LEN] = {0, 0, 0, 0, 0xE0}; /* bits 37..39 are not channels */
    TEST_ASSERT_EQUAL_UINT(0, hub_api_chan_map_count(high));
}

static void test_chain_wifi_parse(void)
{
    uint16_t a = 0xFFFF;
    char msg[96];
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_wifi_parse("", &a, msg, sizeof msg));
    TEST_ASSERT_EQUAL_HEX16(0, a);
    a = 1;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_wifi_parse("  ", &a, msg, sizeof msg));
    TEST_ASSERT_EQUAL_HEX16(0, a);
    a = 1;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_wifi_parse(NULL, &a, NULL, 0));
    TEST_ASSERT_EQUAL_HEX16(0, a);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_wifi_parse("1,6", &a, msg, sizeof msg));
    TEST_ASSERT_EQUAL_HEX16(0x0021, a);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_wifi_parse(" 13 , 1 ", &a, msg, sizeof msg));
    TEST_ASSERT_EQUAL_HEX16(0x1001, a);
    static const char *const bad[] = {"1,,6", "1,", ",1", "0", "14", "001", "a", "1 6", "1;6", "-1", "6,7,x"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        a = 0x55;
        msg[0] = '\0';
        TEST_ASSERT_EQUAL_MESSAGE(HUB_API_ERR_BAD_ARG, hub_api_wifi_parse(bad[i], &a, msg, sizeof msg), bad[i]);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("avoid_wifi: Wi-Fi channels 1..13, separated by commas", msg, bad[i]);
        TEST_ASSERT_EQUAL_HEX16(0x55, a); /* untouched */
    }
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_wifi_parse("6, 1,6", &a, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("avoid_wifi: Wi-Fi 6 twice", msg);

    char list[40];
    TEST_ASSERT_EQUAL_STRING("", hub_api_wifi_list_text(0, list, sizeof list));
    TEST_ASSERT_EQUAL_STRING("1,6", hub_api_wifi_list_text(0x0021, list, sizeof list));
    TEST_ASSERT_EQUAL_STRING("1,2,3,4,5,6,7,8,9,10,11,12,13", hub_api_wifi_list_text(HUB_API_WIFI_ALL, list, sizeof list));
}

static void test_chain_map_set_and_text(void)
{
    hub_api_chan_map_t m;
    char msg[200];
    memset(&m, 0x5A, sizeof m);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_chan_map_set("1,6,11", &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("Avoiding Wi-Fi 1, 6 and 11 leaves 5 Bluetooth channels; at least 15 are needed.",
                             msg);
    TEST_ASSERT_EQUAL_UINT8(0x5A, m.channels); /* untouched */
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_chan_map_set("x", &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("avoid_wifi: Wi-Fi channels 1..13, separated by commas", msg);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set_mask(0x0001 | 0x0004 | 0x0010, &m, msg, sizeof msg)); /* 0-18 */
    TEST_ASSERT_EQUAL_UINT8(18, m.channels);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_chan_map_set_mask(0x0001 | 0x0008 | 0x0040, &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("Avoiding Wi-Fi 1, 4 and 7 leaves 13 Bluetooth channels; at least 15 are needed.",
                             msg);
    TEST_ASSERT_EQUAL_UINT8(18, m.channels); /* untouched */
}

static void test_chain_map_texts(void)
{
    hub_api_chan_map_t m;
    char msg[200], buf[200];
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set("", &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT8(37, m.channels);
    TEST_ASSERT_FALSE(m.crowded);
    TEST_ASSERT_FALSE(m.stored);
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_UNKNOWN, m.applied);
    TEST_ASSERT_EQUAL_STRING("Bluetooth channels: all 37 (no Wi-Fi channel avoided).",
                             hub_api_chan_map_text(&m, buf, sizeof buf));
    m.applied = HUB_API_CHAN_APPLIED_WAITING;
    TEST_ASSERT_EQUAL_STRING("Bluetooth channels: all 37 (no Wi-Fi channel avoided). The transmitters take it at "
                             "their next start.",
                             hub_api_chan_map_text(&m, buf, sizeof buf));
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set("1", &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT8(27, m.channels);
    TEST_ASSERT_FALSE(m.crowded);
    TEST_ASSERT_EQUAL_STRING("Bluetooth channels: 27 of 37, avoiding Wi-Fi 1.", hub_api_chan_map_text(&m, buf, sizeof buf));
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set("6, 1", &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT8(16, m.channels);
    TEST_ASSERT_TRUE(m.crowded);
    TEST_ASSERT_EQUAL_HEX16(0x0021, m.avoid_wifi);
    m.applied = HUB_API_CHAN_APPLIED_WAITING;
    TEST_ASSERT_EQUAL_STRING("Bluetooth channels: 16 of 37, avoiding Wi-Fi 1 and 6 (fewer than 22: more collisions "
                             "between the transmitters). The transmitters take it at their next start.",
                             hub_api_chan_map_text(&m, buf, sizeof buf));
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set("11,6", &m, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT8(15, m.channels);

    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_chan_applied_name(HUB_API_CHAN_APPLIED_UNKNOWN));
    TEST_ASSERT_EQUAL_STRING("waiting", hub_api_chan_applied_name(HUB_API_CHAN_APPLIED_WAITING));
    TEST_ASSERT_EQUAL_STRING("all", hub_api_chan_applied_name(HUB_API_CHAN_APPLIED_ALL));
}

static void test_chain_applied(void)
{
    uint8_t venue[HUB_API_CHAN_MAP_LEN];
    hub_api_chan_map_from_wifi(0x0021, venue);
    hub_api_tx_map_t tx[2];
    memset(tx, 0, sizeof tx);
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_UNKNOWN, hub_api_chan_map_applied(venue, tx, 2)); /* no STATUS yet */
    tx[0].have_status = true;
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_UNKNOWN, hub_api_chan_map_applied(venue, tx, 2)); /* older firmware */
    memcpy(tx[0].map, venue, sizeof venue);
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_ALL, hub_api_chan_map_applied(venue, tx, 2));
    tx[0].pending = true;
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_WAITING, hub_api_chan_map_applied(venue, tx, 2));
    tx[0].pending = false;
    tx[1].have_status = true; /* B: older firmware */
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_UNKNOWN, hub_api_chan_map_applied(venue, tx, 2));
    hub_api_chan_map_from_wifi(0, tx[1].map); /* B: the controller default */
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_WAITING, hub_api_chan_map_applied(venue, tx, 2));
    memcpy(tx[1].map, venue, sizeof venue);
    TEST_ASSERT_EQUAL(HUB_API_CHAN_APPLIED_ALL, hub_api_chan_map_applied(venue, tx, 2));
}

static void test_chain_tx_health(void)
{
    TEST_ASSERT_EQUAL(HUB_API_TX_OK, hub_api_tx_health_state(0, HUB_API_INPUT_LOCKED));
    TEST_ASSERT_EQUAL(HUB_API_TX_CLIPPING, hub_api_tx_health_state(HUB_API_HEALTH_CLIPPED, HUB_API_INPUT_LOCKED));
    TEST_ASSERT_EQUAL(HUB_API_TX_SILENT,
                      hub_api_tx_health_state(HUB_API_HEALTH_CLIPPED | HUB_API_HEALTH_SILENT, HUB_API_INPUT_LOCKED));
    TEST_ASSERT_EQUAL(HUB_API_TX_SILENT, hub_api_tx_health_state(HUB_API_HEALTH_DIGITAL_ZERO, HUB_API_INPUT_LOCKED));
    TEST_ASSERT_EQUAL(HUB_API_TX_NO_INPUT, hub_api_tx_health_state(HUB_API_HEALTH_DIGITAL_ZERO, 1));
    TEST_ASSERT_EQUAL(HUB_API_TX_NOT_FED, hub_api_tx_health_state(HUB_API_HEALTH_NOT_FED, 0));
    static const char *const names[] = {"ok", "clipping", "silent", "no_input", "not_fed"};
    for (int s = 0; s <= (int)HUB_API_TX_NOT_FED; s++) {
        TEST_ASSERT_EQUAL_STRING(names[s], hub_api_tx_health_state_name((hub_api_tx_state_t)s));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_tx_health_state_name((hub_api_tx_state_t)7));
    TEST_ASSERT_EQUAL_STRING("no_clock", hub_api_tx_input_name(0));
    TEST_ASSERT_EQUAL_STRING("locking", hub_api_tx_input_name(1));
    TEST_ASSERT_EQUAL_STRING("locked", hub_api_tx_input_name(HUB_API_INPUT_LOCKED));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_tx_input_name(3));

    TEST_ASSERT_EQUAL_FLOAT(-20.1f, hub_api_dbfs_x10(-201));
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, hub_api_dbfs_x10(HUB_API_DBFS_X10_FLOOR));
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, hub_api_dbfs_x10(-32768));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, hub_api_dbfs_x10(5));

    show_profile_t p;
    show_profile_default(&p, "Cinema"); /* A slots 0, 1; B slots 0, 1 */
    TEST_ASSERT_EQUAL_INT(0, hub_api_broadcast_at(&p, 'A', 0));
    TEST_ASSERT_EQUAL_INT(1, hub_api_broadcast_at(&p, 'A', 1));
    TEST_ASSERT_EQUAL_INT(3, hub_api_broadcast_at(&p, 'B', 1));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_broadcast_at(&p, 'A', 2));
    p.bcast[3].enabled = false;
    TEST_ASSERT_EQUAL_INT(-1, hub_api_broadcast_at(&p, 'B', 1));
}

static void test_chain_kit(void)
{
    hub_api_kit_t k;
    int line = -1;
    char msg[160];
    static const char good[] = "\xEF\xBB\xBF; written by the hub\r\n[auracast]\r\n path_latency_us = 131000 \r\n"
                               "# a comment\r\n[venue]\r\npath_latency_us = 5\r\n[radio]\r\navoid_wifi = 6, 1\r\nfoo = 1\r\n";
    TEST_ASSERT_TRUE(hub_api_kit_parse(good, sizeof good - 1, &k, &line, msg, sizeof msg));
    TEST_ASSERT_TRUE(k.has_latency);
    TEST_ASSERT_EQUAL_UINT32(131000, k.latency_us);
    TEST_ASSERT_TRUE(k.has_avoid);
    TEST_ASSERT_EQUAL_HEX16(0x0021, k.avoid_wifi);
    TEST_ASSERT_EQUAL_INT(0, line);

    /* Empty values: the estimate, none avoided (set, and valid). */
    static const char empty[] = "[auracast]\npath_latency_us =\n[radio]\navoid_wifi =\n";
    TEST_ASSERT_TRUE(hub_api_kit_parse(empty, sizeof empty - 1, &k, &line, msg, sizeof msg));
    TEST_ASSERT_FALSE(k.has_latency);
    TEST_ASSERT_TRUE(k.has_avoid);
    TEST_ASSERT_EQUAL_HEX16(0, k.avoid_wifi);
    TEST_ASSERT_TRUE(hub_api_kit_parse("", 0, &k, &line, msg, sizeof msg));
    TEST_ASSERT_FALSE(k.has_latency || k.has_avoid);

    /* A bad value leaves its setting unset, the other counts; the first refusal is reported. */
    static const char bad[] = "[auracast]\npath_latency_us = 12550\n[radio]\navoid_wifi = 1,6,11\n";
    TEST_ASSERT_FALSE(hub_api_kit_parse(bad, sizeof bad - 1, &k, &line, msg, sizeof msg));
    TEST_ASSERT_FALSE(k.has_latency);
    TEST_ASSERT_FALSE(k.has_avoid);
    TEST_ASSERT_EQUAL_INT(2, line);
    TEST_ASSERT_EQUAL_STRING("path_latency_us: 0 or 20000..1000000", msg);
    static const char few[] = "[auracast]\npath_latency_us = 130000\n[radio]\navoid_wifi = 1,6,11\n";
    TEST_ASSERT_FALSE(hub_api_kit_parse(few, sizeof few - 1, &k, &line, msg, sizeof msg));
    TEST_ASSERT_TRUE(k.has_latency);
    TEST_ASSERT_FALSE(k.has_avoid);
    TEST_ASSERT_EQUAL_INT(4, line);
    TEST_ASSERT_EQUAL_STRING("Avoiding Wi-Fi 1, 6 and 11 leaves 5 Bluetooth channels; at least 15 are needed.",
                             msg);
    static const char twice[] = "[radio]\navoid_wifi = 1\navoid_wifi = 6\n[auracast]\npath_latency_us = x1\n";
    TEST_ASSERT_FALSE(hub_api_kit_parse(twice, sizeof twice - 1, &k, &line, msg, sizeof msg));
    TEST_ASSERT_FALSE(k.has_avoid);
    TEST_ASSERT_EQUAL_INT(3, line);
    TEST_ASSERT_EQUAL_STRING("avoid_wifi: set twice", msg);
    /* Upper case is another key (ignored). */
    static const char upper[] = "[Radio]\navoid_wifi = 1\n[radio]\nAvoid_wifi = 6\n";
    TEST_ASSERT_TRUE(hub_api_kit_parse(upper, sizeof upper - 1, &k, &line, msg, sizeof msg));
    TEST_ASSERT_FALSE(k.has_avoid);

    char big[HUB_API_KIT_MAX_BYTES + 2];
    memset(big, ';', sizeof big);
    TEST_ASSERT_FALSE(hub_api_kit_parse(big, sizeof big, &k, &line, msg, sizeof msg));
    TEST_ASSERT_EQUAL_INT(0, line);
    TEST_ASSERT_EQUAL_STRING("larger than 1024 bytes", msg);

    /* Format, then parse it back. */
    char out[HUB_API_KIT_MAX_BYTES];
    hub_api_kit_t w = {.has_latency = true, .latency_us = 131000, .has_avoid = true, .avoid_wifi = 0x0021};
    const size_t n = hub_api_kit_format(&w, out, sizeof out);
    TEST_ASSERT_TRUE(n > 0 && n == strlen(out));
    TEST_ASSERT_NOT_NULL(strstr(out, "\n[auracast]\npath_latency_us = 131000\n[radio]\navoid_wifi = 1,6\n"));
    TEST_ASSERT_TRUE(hub_api_kit_parse(out, n, &k, &line, msg, sizeof msg));
    TEST_ASSERT_TRUE(k.has_latency && k.latency_us == 131000 && k.has_avoid && k.avoid_wifi == 0x0021);
    w = (hub_api_kit_t){0};
    TEST_ASSERT_TRUE(hub_api_kit_format(&w, out, sizeof out) > 0);
    TEST_ASSERT_NOT_NULL(strstr(out, "\npath_latency_us = \n[radio]\navoid_wifi = \n"));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)hub_api_kit_format(&w, out, 40));
}

static void test_chain_journal(void)
{
    const hub_api_who_t cable = {HUB_API_FROM_CABLE, "hubctl", NULL};
    const hub_api_who_t lan = {HUB_API_FROM_LAN, "op-app-admin/0.9", "192.168.50.20"};
    char buf[160];
    hub_api_req_t rq = {.cmd = HUB_API_CMD_AURACAST_LATENCY, .us = 131000, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("cable hubctl auracast_latency us=131000 confirm=1 -> OK",
                             hub_api_journal_text(&cable, &rq, "OK", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_CHAN_MAP, .list = " 6, 1", .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app-admin/0.9 chan_map avoid_wifi=1,6 -> OK",
                             hub_api_journal_text(&lan, &rq, "OK", buf, sizeof buf));
    rq.list = "";
    TEST_ASSERT_EQUAL_STRING("cable hubctl chan_map avoid_wifi= -> OK",
                             hub_api_journal_text(&cable, &rq, "OK", buf, sizeof buf));
    rq.list = "1 6";
    TEST_ASSERT_EQUAL_STRING("cable hubctl chan_map avoid_wifi=1_6 -> BAD_ARG",
                             hub_api_journal_text(&cable, &rq, "BAD_ARG", buf, sizeof buf));
    hub_api_cmd_t c;
    TEST_ASSERT_TRUE(hub_api_cmd_parse("auracast_latency", &c));
    TEST_ASSERT_EQUAL(HUB_API_CMD_AURACAST_LATENCY, c);
    TEST_ASSERT_TRUE(hub_api_cmd_parse("chan_map", &c));
    TEST_ASSERT_EQUAL(HUB_API_CMD_CHAN_MAP, c);
}

void run_chain_tests(void)
{
    RUN_TEST(test_chain_latency);
    RUN_TEST(test_chain_wifi_table);
    RUN_TEST(test_chain_map);
    RUN_TEST(test_chain_wifi_parse);
    RUN_TEST(test_chain_map_set_and_text);
    RUN_TEST(test_chain_map_texts);
    RUN_TEST(test_chain_applied);
    RUN_TEST(test_chain_tx_health);
    RUN_TEST(test_chain_kit);
    RUN_TEST(test_chain_journal);
}
