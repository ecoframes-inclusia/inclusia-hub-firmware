/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for tx_rules: which SET_BROADCAST the transmitter takes in normal and in show mode.
 * Show mode locks everything but the texts of a slot (name, lang, program_info), which follow each
 * film between films (U16, ADR-0019 wave C).
 */
#include "tx_rules.h"
#include "unity.h"

#include <string.h>

static bcast_slot_cfg_t s_slot;
static tx_sb_held_t s_held;
static link_set_broadcast_t s_msg;

/* The board holds "EcoFrames EL" / ell / "Greek", id 0x123456, not encrypted, 24_2_1, 127 dBm,
 * and s_msg is the P4's identical re-send of it (broadcast_id 0 = keep). */
static void reset(void)
{
    memset(&s_slot, 0, sizeof s_slot);
    strcpy(s_slot.name, "EcoFrames EL");
    strcpy(s_slot.lang, "ell");
    strcpy(s_slot.program_info, "Greek");
    s_slot.broadcast_id = 0x123456;
    s_held = (tx_sb_held_t){.slot = &s_slot, .high_reliability = false, .tx_power_dbm = 127};

    memset(&s_msg, 0, sizeof s_msg);
    s_msg.slot = 1;
    s_msg.enabled = 1;
    strcpy(s_msg.preset, "24_2_1");
    s_msg.presentation_delay_us = 40000;
    strcpy(s_msg.name, "EcoFrames EL");
    strcpy(s_msg.lang, "ell");
    strcpy(s_msg.program_info, "Greek");
    s_msg.tx_power_dbm = 127;
    s_msg.i2s_channel = 1;
}

static tx_sb_action_t decide(bool show)
{
    return tx_sb_decide(&s_held, &s_msg, show);
}

static void test_identical_resend_is_same_in_both_modes(void)
{
    reset();
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(false));
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(decide(true)));
    /* The held id sent explicitly is the same as 0 (keep). */
    s_msg.broadcast_id = 0x123456;
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
    /* Only the low 24 bits count. */
    s_msg.broadcast_id = 0xff123456u;
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
}

static void test_name_only_is_relabel_in_show_mode(void)
{
    reset();
    strcpy(s_msg.name, "EcoFrames HI");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(decide(true)));
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(false));
}

static void test_program_info_and_lang_are_relabel_in_show_mode(void)
{
    reset();
    strcpy(s_msg.program_info, "Clear dialogue (HI)");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
    reset();
    strcpy(s_msg.lang, "eng");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
    reset();
    strcpy(s_msg.program_info, "");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
    reset(); /* all three at once (a film's version moved to this channel) */
    strcpy(s_msg.name, "EcoFrames FR");
    strcpy(s_msg.lang, "fra");
    strcpy(s_msg.program_info, "Francais");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
}

static void test_broadcast_id_is_locked_in_show_mode(void)
{
    reset();
    s_msg.broadcast_id = 0x654321;
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_LOCKED, tx_sb_ack(decide(true)));
    TEST_ASSERT_EQUAL(TX_SB_RECONFIGURE, decide(false));
}

static void test_encryption_is_locked_in_show_mode(void)
{
    reset();
    s_msg.encrypted = 1;
    memcpy(s_msg.broadcast_code, "cinema-code-0001", 16);
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_RECONFIGURE, decide(false));
    /* Only the code changes on an encrypted slot. */
    reset();
    s_slot.encrypted = true;
    memcpy(s_slot.broadcast_code, "cinema-code-0001", 16);
    s_msg.encrypted = 1;
    memcpy(s_msg.broadcast_code, "cinema-code-0002", 16);
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_RECONFIGURE, decide(false));
}

static void test_tx_power_is_live_in_normal_mode_and_locked_in_show_mode(void)
{
    /* Bench series 2 (2026-10-24): the P4's profile asked 0 dBm while the board ran its default (127):
     * that must not restart the BIGs any more. */
    reset();
    s_msg.tx_power_dbm = 0;
    TEST_ASSERT_TRUE(tx_sb_power_differs(&s_held, &s_msg));
    TEST_ASSERT_EQUAL(TX_SB_POWER, decide(false));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(decide(false)));
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    /* With new names: a relabel, the power set alongside (both live). */
    strcpy(s_msg.name, "EcoFrames HI");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(false));
    TEST_ASSERT_TRUE(tx_sb_power_differs(&s_held, &s_msg));
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    /* With a new broadcast_id: the restart takes the power too. */
    s_msg.broadcast_id = 0x654321;
    TEST_ASSERT_EQUAL(TX_SB_RECONFIGURE, decide(false));
    /* Once held, the same power is SAME. */
    reset();
    s_held.tx_power_dbm = 0;
    s_msg.tx_power_dbm = 0;
    TEST_ASSERT_FALSE(tx_sb_power_differs(&s_held, &s_msg));
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
}

static void test_preset_is_the_builds_and_never_compared(void)
{
    /* Bench series 2: a 48_2_2 build came back as 48_2_1 after the P4 pushed its profile's preset.
     * The build decides now: any preset string is SAME (logged by tx_app), in both modes. */
    reset();
    s_held.high_reliability = true;
    strcpy(s_msg.preset, "24_2_1");
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(false));
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
    strcpy(s_msg.preset, "48_2_1");
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(false));
    TEST_ASSERT_TRUE(tx_sb_preset_differs("48_2_2", &s_msg));
    strcpy(s_msg.preset, "48_2_2");
    TEST_ASSERT_FALSE(tx_sb_preset_differs("48_2_2", &s_msg));
    strcpy(s_msg.preset, "");
    TEST_ASSERT_FALSE(tx_sb_preset_differs("48_2_2", &s_msg)); /* no preset sent: nothing to say */
    strcpy(s_msg.preset, "24_2_2");
    TEST_ASSERT_TRUE(tx_sb_preset_differs(NULL, &s_msg));
    /* A name change with another preset is a plain relabel. */
    strcpy(s_msg.name, "EcoFrames HI");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(false));
}

static void test_name_with_a_locked_change_is_locked(void)
{
    reset();
    strcpy(s_msg.name, "EcoFrames HI");
    s_msg.tx_power_dbm = 6;
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(false)); /* + the power, live */
    reset();
    strcpy(s_msg.name, "EcoFrames HI");
    s_msg.broadcast_id = 0x654321;
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_RECONFIGURE, decide(false));
}

static void test_fields_not_honoured_are_not_compared(void)
{
    /* enabled, rtn, presentation delay (and i2s_channel in an I2S build) do not change anything. */
    reset();
    s_msg.enabled = 0;
    s_msg.rtn = 4;
    s_msg.presentation_delay_us = 20000;
    s_msg.i2s_channel = 0;
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(false));
    TEST_ASSERT_FALSE(tx_sb_route_differs(&s_held, &s_msg));
}

static void test_route_follows_the_films_in_both_modes(void)
{
    /* TDM build: i2s_channel = the TDM slot that feeds the broadcast slot, switched live. */
    reset();
    s_held.routes = true;
    s_held.tdm_slot = 1;
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true)); /* the message's 1 = the held TDM slot */
    s_msg.i2s_channel = 3;
    TEST_ASSERT_TRUE(tx_sb_route_differs(&s_held, &s_msg));
    TEST_ASSERT_EQUAL(TX_SB_ROUTE, decide(true));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(decide(true)));
    TEST_ASSERT_EQUAL(TX_SB_ROUTE, decide(false));
    /* With new names: a relabel that also switches the source. */
    strcpy(s_msg.name, "EcoFrames FR");
    TEST_ASSERT_EQUAL(TX_SB_RELABEL, decide(true));
    TEST_ASSERT_TRUE(tx_sb_route_differs(&s_held, &s_msg));
    /* With a locked change: nothing moves in show mode. */
    s_msg.broadcast_id = 0x654321;
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
    TEST_ASSERT_EQUAL(TX_SB_RECONFIGURE, decide(false));
    /* Route + another preset: the route (the preset is the build's). */
    reset();
    s_held.routes = true;
    s_held.tdm_slot = 1;
    s_msg.i2s_channel = 0;
    strcpy(s_msg.preset, "24_2_2");
    TEST_ASSERT_EQUAL(TX_SB_ROUTE, decide(false));
    TEST_ASSERT_EQUAL(TX_SB_ROUTE, decide(true));
    /* Route + power: the power (live), the route alongside; locked in show mode. */
    s_msg.tx_power_dbm = 3;
    TEST_ASSERT_EQUAL(TX_SB_POWER, decide(false));
    TEST_ASSERT_EQUAL(TX_SB_LOCKED, decide(true));
}

static void test_chan_map_rules(void)
{
    uint8_t all[LINK_CHAN_MAP_LEN];
    link_chan_map_all(all);
    /* Wi-Fi channel 6 kept clear: data channels 11..21 off = 26 used. */
    uint8_t wifi6[LINK_CHAN_MAP_LEN];
    memcpy(wifi6, all, sizeof wifi6);
    for (int ch = 11; ch <= 21; ch++) {
        wifi6[ch / 8] &= (uint8_t) ~(1u << (ch % 8));
    }
    /* 14 channels: below the floor of 15. */
    uint8_t few[LINK_CHAN_MAP_LEN] = {0};
    for (int ch = 23; ch <= 36; ch++) {
        few[ch / 8] |= (uint8_t)(1u << (ch % 8));
    }
    uint8_t bit37[LINK_CHAN_MAP_LEN];
    memcpy(bit37, all, sizeof bit37);
    bit37[4] |= 0x20u;

    TEST_ASSERT_EQUAL(TX_CM_BAD_ARGS, tx_chan_map_decide(few, 0, all, false));
    TEST_ASSERT_EQUAL(TX_CM_BAD_ARGS, tx_chan_map_decide(few, LINK_CHAN_MAP_NEXT_START, all, true));
    TEST_ASSERT_EQUAL(TX_CM_BAD_ARGS, tx_chan_map_decide(bit37, 0, all, false));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_BAD_ARGS, tx_chan_map_ack(TX_CM_BAD_ARGS));
    /* Apply now: idle takes it, on air refuses a different map, the same map is always fine. */
    TEST_ASSERT_EQUAL(TX_CM_APPLY_NOW, tx_chan_map_decide(wifi6, 0, all, false));
    TEST_ASSERT_EQUAL(TX_CM_BUSY, tx_chan_map_decide(wifi6, 0, all, true));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_BUSY, tx_chan_map_ack(TX_CM_BUSY));
    TEST_ASSERT_EQUAL(TX_CM_SAME, tx_chan_map_decide(all, 0, all, true));
    TEST_ASSERT_EQUAL(TX_CM_SAME, tx_chan_map_decide(wifi6, 0, wifi6, false));
    /* Next start: pending even on air; the map in use drops a pending one. */
    TEST_ASSERT_EQUAL(TX_CM_PENDING, tx_chan_map_decide(wifi6, LINK_CHAN_MAP_NEXT_START, all, true));
    TEST_ASSERT_EQUAL(TX_CM_PENDING, tx_chan_map_decide(wifi6, LINK_CHAN_MAP_NEXT_START | 0x80u, all, false));
    TEST_ASSERT_EQUAL(TX_CM_DROP_PENDING, tx_chan_map_decide(all, LINK_CHAN_MAP_NEXT_START, all, true));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_chan_map_ack(TX_CM_PENDING));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_chan_map_ack(TX_CM_DROP_PENDING));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_chan_map_ack(TX_CM_APPLY_NOW));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_chan_map_ack(TX_CM_SAME));
}

static void test_tx_power_pick(void)
{
    int8_t eff = 0;
    bool cut = true;
    /* 127 = the transmitter's default; never above the ceiling; never above the request. */
    TEST_ASSERT_EQUAL_INT(10, tx_power_pick(127, 6, 7, &eff, &cut));
    TEST_ASSERT_EQUAL_INT8(6, eff);
    TEST_ASSERT_FALSE(cut);
    TEST_ASSERT_EQUAL_INT(10, tx_power_pick(20, 6, 7, &eff, &cut)); /* 20 cut to 7 -> +6 dBm */
    TEST_ASSERT_EQUAL_INT8(6, eff);
    TEST_ASSERT_TRUE(cut);
    TEST_ASSERT_EQUAL_INT(8, tx_power_pick(0, 6, 7, &eff, &cut));
    TEST_ASSERT_EQUAL_INT8(0, eff);
    TEST_ASSERT_FALSE(cut);
    TEST_ASSERT_EQUAL_INT(8, tx_power_pick(2, 6, 7, &eff, NULL)); /* between steps: the lower one */
    TEST_ASSERT_EQUAL_INT8(0, eff);
    TEST_ASSERT_EQUAL_INT(0, tx_power_pick(-30, 6, 7, &eff, NULL)); /* below the range: the lowest */
    TEST_ASSERT_EQUAL_INT8(-24, eff);
    TEST_ASSERT_EQUAL_INT(14, tx_power_pick(16, 6, 20, &eff, NULL)); /* outside the EU: 1 dB steps */
    TEST_ASSERT_EQUAL_INT8(16, eff);
    TEST_ASSERT_EQUAL_INT(18, tx_power_pick(20, 6, 20, NULL, NULL));
    TEST_ASSERT_EQUAL_INT8(20, tx_power_level_dbm(18));
    TEST_ASSERT_EQUAL_INT8(-24, tx_power_level_dbm(-1));
}

static void test_language_codes_become_iso639_3(void)
{
    char out[4];
    static const char *const k_pairs[][2] = {
        {"gre", "ell"}, {"ger", "deu"}, {"fre", "fra"}, {"dut", "nld"}, {"chi", "zho"}, {"cze", "ces"},
        {"per", "fas"}, {"rum", "ron"}, {"slo", "slk"}, {"wel", "cym"}, {"el", "ell"},  {"en", "eng"},
        {"de", "deu"},  {"zh", "zho"},  {"pt", "por"},  {"GRE", "ell"}, {"ELL", "ell"}, {"En", "eng"},
    };
    for (size_t i = 0; i < sizeof k_pairs / sizeof k_pairs[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(tx_lang_normalize(k_pairs[i][0], out), k_pairs[i][0]);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(k_pairs[i][1], out, k_pairs[i][0]);
    }
    /* Already right: unchanged, false. */
    TEST_ASSERT_FALSE(tx_lang_normalize("ell", out));
    TEST_ASSERT_EQUAL_STRING("ell", out);
    TEST_ASSERT_FALSE(tx_lang_normalize("spa", out));
    TEST_ASSERT_EQUAL_STRING("spa", out);
    /* Unknown two-letter code and empty string: left as they are for the validation. */
    TEST_ASSERT_FALSE(tx_lang_normalize("qq", out));
    TEST_ASSERT_EQUAL_STRING("qq", out);
    TEST_ASSERT_FALSE(tx_lang_normalize("", out));
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_wanted_keeps_the_held_id_and_takes_the_texts(void)
{
    reset();
    strcpy(s_msg.name, "EcoFrames AD");
    strcpy(s_msg.program_info, "Audio description");
    bcast_slot_cfg_t w = tx_sb_wanted(&s_msg, &s_slot);
    TEST_ASSERT_EQUAL_STRING("EcoFrames AD", w.name);
    TEST_ASSERT_EQUAL_STRING("ell", w.lang);
    TEST_ASSERT_EQUAL_STRING("Audio description", w.program_info);
    TEST_ASSERT_EQUAL_HEX32(0x123456, w.broadcast_id);
    TEST_ASSERT_FALSE(tx_sb_slot_equal(&w, &s_slot));
    TEST_ASSERT_FALSE(tx_sb_labels_equal(&w, &s_slot));
    /* The relabelled slot is SAME afterwards: a re-send of the new names does nothing. */
    s_slot = w;
    TEST_ASSERT_EQUAL(TX_SB_SAME, decide(true));
}

static void test_wanted_truncates_overlong_texts(void)
{
    /* The link task refuses these (BAD_ARGS); the copy still never overruns. */
    reset();
    memset(s_msg.program_info, 'x', sizeof s_msg.program_info - 1);
    s_msg.program_info[sizeof s_msg.program_info - 1] = '\0';
    bcast_slot_cfg_t w = tx_sb_wanted(&s_msg, &s_slot);
    TEST_ASSERT_EQUAL_size_t(BCAST_PROGRAM_INFO_MAX, strlen(w.program_info));
}

static void test_names(void)
{
    TEST_ASSERT_EQUAL_STRING("same", tx_sb_action_name(TX_SB_SAME));
    TEST_ASSERT_EQUAL_STRING("relabel", tx_sb_action_name(TX_SB_RELABEL));
    TEST_ASSERT_EQUAL_STRING("locked", tx_sb_action_name(TX_SB_LOCKED));
    TEST_ASSERT_EQUAL_STRING("route", tx_sb_action_name(TX_SB_ROUTE));
    TEST_ASSERT_EQUAL_STRING("power", tx_sb_action_name(TX_SB_POWER));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(TX_SB_POWER));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(TX_SB_ROUTE));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(TX_SB_LATER));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_OK, tx_sb_ack(TX_SB_RECONFIGURE));
}

/* Bench 2026-10-26 05:09:33: "bt assertion id:2841, params: 0x0, 0x40000" after 30 h on air. */
static void test_bt_assert_record_survives_one_reset(void)
{
    tx_bt_assert_t r, got;
    memset(&r, 0xA5, sizeof r); /* RTC memory at power-on: anything */
    TEST_ASSERT_FALSE(tx_bt_assert_boot(&r, true, &got));
    TEST_ASSERT_EQUAL_UINT32(TX_BT_ASSERT_MAGIC, r.magic);
    TEST_ASSERT_EQUAL_UINT32(0, r.count);

    tx_bt_assert_note(&r, TX_BT_ASSERT_ID, 2841, 2, 0x0, 0x40000);
    TEST_ASSERT_TRUE(tx_bt_assert_boot(&r, false, &got));
    TEST_ASSERT_EQUAL_UINT32(2841, got.id);
    TEST_ASSERT_EQUAL_UINT32(0x40000, got.p2);
    TEST_ASSERT_EQUAL_UINT32(1, got.count);
    char t[64];
    tx_bt_assert_text(&got, t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("controller assert 2841 (0x0, 0x40000), 1 since power-on", t);

    /* Reported once: a later reset of another kind (watchdog, software) does not repeat it. */
    TEST_ASSERT_FALSE(tx_bt_assert_boot(&r, false, &got));

    /* A second one counts on; a power-on clears the count. */
    tx_bt_assert_note(&r, TX_BT_ASSERT_ID, 2640, 2, 0x14, 0x44);
    TEST_ASSERT_TRUE(tx_bt_assert_boot(&r, false, &got));
    TEST_ASSERT_EQUAL_UINT32(2, got.count);
    TEST_ASSERT_FALSE(tx_bt_assert_boot(&r, true, &got));
    TEST_ASSERT_EQUAL_UINT32(0, r.count);
}

static void test_bt_assert_note_on_random_memory_and_text_forms(void)
{
    tx_bt_assert_t r, got;
    memset(&r, 0x5A, sizeof r); /* a crash before the first boot cleared it */
    tx_bt_assert_note(&r, TX_BT_ASSERT_ID, 7, 0, 0, 0);
    TEST_ASSERT_TRUE(tx_bt_assert_boot(&r, false, &got));
    TEST_ASSERT_EQUAL_UINT32(1, got.count);
    char t[64];
    tx_bt_assert_text(&got, t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("controller assert 7, 1 since power-on", t);

    tx_bt_assert_note(&r, TX_BT_ASSERT_ID, 9, 1, 0xab, 0);
    tx_bt_assert_boot(&r, false, &got);
    tx_bt_assert_text(&got, t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("controller assert 9 (0xab), 2 since power-on", t);

    tx_bt_assert_note(&r, TX_BT_ASSERT_LINE, 1234, 2, 1, 2);
    tx_bt_assert_boot(&r, false, &got);
    tx_bt_assert_text(&got, t, sizeof t);
    TEST_ASSERT_EQUAL_STRING("controller assert at line 1234 (0x1, 0x2), 3 since power-on", t);

    /* Short buffers truncate and say how much they hold. */
    char s[12];
    TEST_ASSERT_EQUAL_INT(11, tx_bt_assert_text(&got, s, sizeof s));
    TEST_ASSERT_EQUAL_STRING("controller ", s);

    /* A record with impossible fields (memory that happened to hold the magic) is cleared. */
    r.kind = 9;
    TEST_ASSERT_FALSE(tx_bt_assert_boot(&r, false, &got));
    TEST_ASSERT_EQUAL_UINT32(0, r.count);
}

void run_tx_app_tests(void)
{
    RUN_TEST(test_bt_assert_record_survives_one_reset);
    RUN_TEST(test_bt_assert_note_on_random_memory_and_text_forms);
    RUN_TEST(test_identical_resend_is_same_in_both_modes);
    RUN_TEST(test_name_only_is_relabel_in_show_mode);
    RUN_TEST(test_program_info_and_lang_are_relabel_in_show_mode);
    RUN_TEST(test_broadcast_id_is_locked_in_show_mode);
    RUN_TEST(test_encryption_is_locked_in_show_mode);
    RUN_TEST(test_tx_power_is_live_in_normal_mode_and_locked_in_show_mode);
    RUN_TEST(test_preset_is_the_builds_and_never_compared);
    RUN_TEST(test_name_with_a_locked_change_is_locked);
    RUN_TEST(test_fields_not_honoured_are_not_compared);
    RUN_TEST(test_route_follows_the_films_in_both_modes);
    RUN_TEST(test_chan_map_rules);
    RUN_TEST(test_tx_power_pick);
    RUN_TEST(test_language_codes_become_iso639_3);
    RUN_TEST(test_wanted_keeps_the_held_id_and_takes_the_texts);
    RUN_TEST(test_wanted_truncates_overlong_texts);
    RUN_TEST(test_names);
}
