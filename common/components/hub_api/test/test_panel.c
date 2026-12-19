/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's panel part (docs/control-api.md "The panel: its answer, the change counter and its reads",
 * ADR-0041, 2026-11-03): who may answer a hub confirmation, what moves the change counter, status.panel, the querier's
 * and the layout's names, the mono reasons, the line out from the DAC's report. tools/api_sim/sim_panel.py (--panel)
 * has the same rules (contract_test's check_panel_sim): keep both in step.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "unity.h"

static void test_pending_answer_only_the_touchscreen(void)
{
    /* the touchscreen: the request that waits, nothing else */
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_pending_answer_check(HUB_API_FROM_TOUCH, 7, 7));
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_FOUND, hub_api_pending_answer_check(HUB_API_FROM_TOUCH, 6, 7));
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_FOUND, hub_api_pending_answer_check(HUB_API_FROM_TOUCH, 7, 0));
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_pending_answer_check(HUB_API_FROM_TOUCH, 0, 0));
    /* ADR-0006: a remote client that could answer would answer itself. Whatever it sends, right id or not */
    static const hub_api_origin_t remote[] = {HUB_API_FROM_CABLE, HUB_API_FROM_LAN};
    for (size_t i = 0; i < sizeof remote / sizeof remote[0]; i++) {
        TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_api_pending_answer_check(remote[i], 7, 7));
        TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_api_pending_answer_check(remote[i], 6, 7));
        TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_api_pending_answer_check(remote[i], 0, 0));
    }
}

static void test_pending_answer_name_and_journal(void)
{
    hub_api_cmd_t c;
    TEST_ASSERT_TRUE(hub_api_cmd_parse("pending_answer", &c));
    TEST_ASSERT_EQUAL(HUB_API_CMD_PENDING_ANSWER, c);
    TEST_ASSERT_EQUAL_STRING("pending_answer", hub_api_cmd_name(HUB_API_CMD_PENDING_ANSWER));

    char line[96];
    const hub_api_who_t panel = {HUB_API_FROM_TOUCH, "panel", NULL};
    hub_api_req_t rq = {.cmd = HUB_API_CMD_PENDING_ANSWER, .pending_id = 7, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("touch panel pending_answer id=7 confirm=1 -> OK",
                             hub_api_journal_text(&panel, &rq, "OK", line, sizeof line));
    rq.confirmed = false; /* a decline says so */
    TEST_ASSERT_EQUAL_STRING("touch panel pending_answer id=7 confirm=0 -> OK",
                             hub_api_journal_text(&panel, &rq, "OK", line, sizeof line));
    const hub_api_who_t lan = {HUB_API_FROM_LAN, "op-app/0.9", "192.168.50.20"};
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.9 pending_answer id=7 confirm=0 -> NOT_SUPPORTED",
                             hub_api_journal_text(&lan, &rq, "NOT_SUPPORTED", line, sizeof line));
}

static void test_change_by_action(void)
{
    /* a taken action moves it; a refused one never */
    TEST_ASSERT_TRUE(hub_api_change_by_action(HUB_API_CMD_ROUTE, HUB_API_OK, false, false));
    TEST_ASSERT_TRUE(hub_api_change_by_action(HUB_API_CMD_SHOW_MODE, HUB_API_OK, false, false)); /* a pending one too */
    TEST_ASSERT_TRUE(hub_api_change_by_action(HUB_API_CMD_PENDING_ANSWER, HUB_API_OK, false, false));
    TEST_ASSERT_FALSE(hub_api_change_by_action(HUB_API_CMD_ROUTE, HUB_API_ERR_CONFIRM_REQUIRED, false, false));
    TEST_ASSERT_FALSE(hub_api_change_by_action(HUB_API_CMD_ROUTE, HUB_API_ERR_SHOW_MODE, false, false));
    /* the player's report: only when the film, its state or its sender changes, not once a second */
    TEST_ASSERT_FALSE(hub_api_change_by_action(HUB_API_CMD_NOW_PLAYING, HUB_API_OK, false, false));
    TEST_ASSERT_TRUE(hub_api_change_by_action(HUB_API_CMD_NOW_PLAYING, HUB_API_OK, true, false));
    TEST_ASSERT_FALSE(hub_api_change_by_action(HUB_API_CMD_NOW_PLAYING, HUB_API_ERR_BUSY, true, false));
    /* captions: the completed list, not each chunk or live cue */
    TEST_ASSERT_FALSE(hub_api_change_by_action(HUB_API_CMD_CAPTION_UPLOAD, HUB_API_OK, false, false));
    TEST_ASSERT_TRUE(hub_api_change_by_action(HUB_API_CMD_CAPTION_UPLOAD, HUB_API_OK, false, true));
    TEST_ASSERT_FALSE(hub_api_change_by_action(HUB_API_CMD_CAPTION_LIVE, HUB_API_OK, false, false));
    TEST_ASSERT_TRUE(hub_api_change_by_action(HUB_API_CMD_CAPTION_DELETE, HUB_API_OK, false, false));
}

static void test_change_sig_every_field_counts(void)
{
    hub_api_change_in_t a;
    memset(&a, 0, sizeof a);
    const uint32_t base = hub_api_change_sig(&a);
    TEST_ASSERT_EQUAL_UINT32(base, hub_api_change_sig(&a));

#define MOVES(field, value)                                                     \
    do {                                                                        \
        hub_api_change_in_t b;                                                  \
        memset(&b, 0, sizeof b);                                                \
        b.field = (value);                                                      \
        TEST_ASSERT_NOT_EQUAL_MESSAGE(base, hub_api_change_sig(&b), #field);    \
    } while (0)
    MOVES(usb_mounted, true);
    MOVES(usb_card_decided, true);
    MOVES(usb_state, 2);
    MOVES(link[0].state, 3);
    MOVES(link[1].link_up, true);
    MOVES(link[1].version_mismatch, true);
    MOVES(link[0].slot_state[0], 2);
    MOVES(link[1].slot_state[HUB_API_CHANGE_SLOTS - 1], 1);
    MOVES(mcast_running, true);
    MOVES(mcast_link_up, true);
    MOVES(sent_all, 0x8000u);
    MOVES(paused_all, 1u);
    MOVES(start_failed_all, 2u);
    MOVES(laptop_all, 4u);
    MOVES(quiet_all, 8u);
    MOVES(encoder_all, 16u);
    MOVES(encoder_ended, 0x0100u);
    MOVES(stereo_all, 1u);
    MOVES(stereo_sent, 1u);
    MOVES(source_all[15], 1);
    MOVES(health_all[0], 2);
    MOVES(encoder_state, 3);
    MOVES(enc_kbps, 96);
    MOVES(card_mounted, true);
    MOVES(card_read_only, true);
    MOVES(line_state, 3);
    MOVES(line_stream, 16);
    MOVES(line_level_db, -6);
    MOVES(line_muted, true);
    MOVES(querier_state, 2);
    MOVES(panel_present, true);
#undef MOVES
}

static void test_change_feed(void)
{
    hub_api_change_t c = {0};
    TEST_ASSERT_FALSE_MESSAGE(hub_api_change_feed(&c, 5), "the first says nothing: the count starts at the boot");
    TEST_ASSERT_FALSE(hub_api_change_feed(&c, 5));
    TEST_ASSERT_TRUE(hub_api_change_feed(&c, 6));
    TEST_ASSERT_FALSE(hub_api_change_feed(&c, 6));
    TEST_ASSERT_TRUE(hub_api_change_feed(&c, 5));
}

static void test_panel_of(void)
{
    hub_api_panel_t p;
    hub_api_panel_of(0, 123456, &p); /* never heard: nothing to warn about */
    TEST_ASSERT_FALSE(p.present);
    TEST_ASSERT_EQUAL_INT32(-1, p.last_ms);
    hub_api_panel_of(1000, 1000, &p);
    TEST_ASSERT_TRUE(p.present);
    TEST_ASSERT_EQUAL_INT32(0, p.last_ms);
    hub_api_panel_of(1000, 1000 + HUB_API_PANEL_SILENT_MS, &p);
    TEST_ASSERT_TRUE(p.present);
    hub_api_panel_of(1000, 1001 + HUB_API_PANEL_SILENT_MS, &p); /* the warning */
    TEST_ASSERT_FALSE(p.present);
    TEST_ASSERT_EQUAL_INT32(1 + (int32_t)HUB_API_PANEL_SILENT_MS, p.last_ms);
    hub_api_panel_of(0xfffffff0u, 0x10u, &p); /* the clock wraps */
    TEST_ASSERT_TRUE(p.present);
    TEST_ASSERT_EQUAL_INT32(0x20, p.last_ms);
    hub_api_panel_of(1, 0x90000000u, &p); /* very long ago: a number, not negative */
    TEST_ASSERT_FALSE(p.present);
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, p.last_ms);
}

static void test_names(void)
{
    TEST_ASSERT_EQUAL_STRING("off", hub_api_querier_state_name(0));
    TEST_ASSERT_EQUAL_STRING("standby", hub_api_querier_state_name(1));
    TEST_ASSERT_EQUAL_STRING("active", hub_api_querier_state_name(2));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_querier_state_name(3));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_querier_state_name(-1));

    static const char *const reasons[] = {"", "hub_encoder", "laptop_mono", "card_no_stereo", "card_full",
                                          "no_link_channel", "no_pair"};
    TEST_ASSERT_EQUAL_INT(HUB_API_MONO_REASONS, sizeof reasons / sizeof reasons[0]);
    for (int i = 0; i < HUB_API_MONO_REASONS; i++) {
        TEST_ASSERT_EQUAL_STRING(reasons[i], hub_api_mono_reason_name(i));
    }
    TEST_ASSERT_EQUAL_STRING("", hub_api_mono_reason_name(HUB_API_MONO_REASONS));
    TEST_ASSERT_EQUAL_STRING("", hub_api_mono_reason_name(-1));

    show_profile_t p;
    memset(&p, 0, sizeof p);
    TEST_ASSERT_EQUAL_STRING("A", hub_api_auracast_layout_name(&p));
    p.auracast_layout = SHOW_AURACAST_LAYOUT_S;
    TEST_ASSERT_EQUAL_STRING("S", hub_api_auracast_layout_name(&p));
    TEST_ASSERT_EQUAL_STRING("A", hub_api_auracast_layout_name(NULL));
}

/* A profile with broadcast 2 a mix of USB 3+4 and [phone.12] USB 15+16 */
static void line_profile(show_profile_t *p)
{
    memset(p, 0, sizeof *p);
    snprintf(p->bcast[1].name, sizeof p->bcast[1].name, "Cinema EL");
    p->bcast[1].usb_channel = 2;
    p->bcast[1].mix = true;
    p->bcast[1].mix_with = 3;
    snprintf(p->bcast[0].name, sizeof p->bcast[0].name, "Cinema INT");
    p->bcast[0].usb_channel = 0;
    snprintf(p->phone[11].name, sizeof p->phone[11].name, "Cinema COMM");
    p->phone[11].usb_channel = 14;
    p->phone[11].mix = true;
    p->phone[11].mix_with = 15;
}

static void test_line_out_of(void)
{
    show_profile_t prof;
    line_profile(&prof);
    hub_api_line_out_info_t info;
    hub_api_line_out_t now;
    char line[128];

    /* no DAC: exactly today's values, on every firmware without the variant */
    hub_api_line_in_t in = {.present = false, .state = 2, .stream = 3};
    hub_api_line_out_of(&in, &prof, NULL, &info, &now);
    TEST_ASSERT_FALSE(info.present);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_KIND_NONE, info.kind);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_ABSENT, now.state);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel);
    TEST_ASSERT_EQUAL_STRING("No line out.", hub_api_line_out_text(&info, &now, line, sizeof line));
    hub_api_line_out_of(NULL, &prof, NULL, &info, &now);
    TEST_ASSERT_FALSE(info.present);

    /* the DAC, off and failing: info says what the hub has, the rest the defaults */
    in = (hub_api_line_in_t){.present = true, .chip = "PCM5122", .outputs = 2, .state = HUB_API_LINE_OFF, .level_db = -6};
    hub_api_line_out_of(&in, &prof, NULL, &info, &now);
    TEST_ASSERT_TRUE(info.present);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_KIND_STEREO, info.kind);
    TEST_ASSERT_EQUAL_UINT8(2, info.outputs);
    TEST_ASSERT_EQUAL_STRING("PCM5122", info.chip);
    TEST_ASSERT_TRUE(info.level);
    TEST_ASSERT_EQUAL_INT8(0, now.level_db);
    TEST_ASSERT_EQUAL_STRING("Line out, stereo (PCM5122).", hub_api_line_out_info_text(&info, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("Line out: off.", hub_api_line_out_text(&info, &now, line, sizeof line));
    in.state = HUB_API_LINE_ERROR;
    hub_api_line_out_of(&in, &prof, NULL, &info, &now);
    TEST_ASSERT_EQUAL_STRING("Line out: the board does not answer.", hub_api_line_out_text(&info, &now, line, sizeof line));
    TEST_ASSERT_EQUAL_UINT8(0, now.stream);

    /* on, a stereo pair by its live route */
    const hub_api_route_t routes[SHOW_MAX_BROADCASTS] = {{0, -1}, {2, 3}, {-1, -1}, {4, -1}};
    in = (hub_api_line_in_t){.present = true, .chip = "PCM5122", .outputs = 2, .state = HUB_API_LINE_ON, .stream = 2,
                             .stereo = true, .level_db = -6};
    hub_api_line_out_of(&in, &prof, routes, &info, &now);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SRC_STREAM, now.source);
    TEST_ASSERT_EQUAL_UINT8(2, now.stream);
    TEST_ASSERT_EQUAL_INT8(2, now.usb_channel);
    TEST_ASSERT_EQUAL_INT8(3, now.usb_channel_r);
    TEST_ASSERT_FALSE(now.mono);
    TEST_ASSERT_EQUAL_STRING("Line out: Cinema EL in stereo, -6 dB.", hub_api_line_out_text(&info, &now, line, sizeof line));
    /* the same pair played as the mono mix (the last block had no pair) */
    in.stereo = false;
    in.muted = true;
    hub_api_line_out_of(&in, &prof, routes, &info, &now);
    TEST_ASSERT_TRUE(now.mono);
    TEST_ASSERT_EQUAL_INT8(3, now.usb_channel_r);
    TEST_ASSERT_EQUAL_STRING("Line out: Cinema EL (mono), muted.", hub_api_line_out_text(&info, &now, line, sizeof line));
    /* a broadcast's live route, not its profile's: an operator's route shows */
    in = (hub_api_line_in_t){.present = true, .outputs = 2, .state = HUB_API_LINE_ON, .stream = 1};
    const hub_api_route_t moved[SHOW_MAX_BROADCASTS] = {{5, -1}, {2, 3}, {-1, -1}, {4, -1}};
    hub_api_line_out_of(&in, &prof, moved, &info, &now);
    TEST_ASSERT_EQUAL_INT8(5, now.usb_channel);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel_r);
    TEST_ASSERT_EQUAL_STRING("", info.chip);
    /* a phone-only stream: stream 16 is [phone.12] */
    in.stream = 16;
    hub_api_line_out_of(&in, &prof, routes, &info, &now);
    TEST_ASSERT_EQUAL_STRING("Cinema COMM", now.name);
    TEST_ASSERT_EQUAL_INT8(14, now.usb_channel);
    TEST_ASSERT_EQUAL_INT8(15, now.usb_channel_r);
    /* a stream number outside what a profile has: its number in the line, no channels, no crash */
    in.stream = 17;
    hub_api_line_out_of(&in, &prof, routes, &info, &now);
    TEST_ASSERT_EQUAL_STRING("", now.name);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel);
    TEST_ASSERT_EQUAL_STRING("Line out: stream 17 (mono).", hub_api_line_out_text(&info, &now, line, sizeof line));
    /* NULL for either, as the transports may ask for one */
    in.stream = 1;
    hub_api_line_out_of(&in, &prof, NULL, NULL, &now);
    TEST_ASSERT_EQUAL_STRING("Cinema INT", now.name);
    hub_api_line_out_of(&in, &prof, NULL, &info, NULL);
    TEST_ASSERT_TRUE(info.present);
}

#ifdef SHOW_HAS_LINE_OUT
/* Our hall layout (2026-11-04): the hall's speakers on USB 1+2, the four broadcasts on USB 3..6. */
static void hall_profile(show_profile_t *p)
{
    show_profile_default_mono8(p, "Cinema");
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].usb_channel = (uint8_t)(2 + i);
        p->bcast[i].mix = false;
    }
    p->line_out.source = SHOW_LINE_SRC_USB;
    p->line_out.usb_channel = 0;
    p->line_out.usb_channel_r = 1;
    p->line_out.level_set = true;
    p->line_out.level_db = -6;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(p, err, sizeof err), err);
}

/* [line_out] to audio_hub_set_line_out()'s fields (2026-11-04). */
static void test_line_set_of(void)
{
    show_profile_t p;
    hub_api_line_set_t s;

    /* no section (a zero-filled line_out too): stream 1 at the build's level, as before */
    show_profile_default_mono8(&p, "Cinema");
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SET_STREAM, s.source);
    TEST_ASSERT_EQUAL_UINT8(1, s.stream);
    TEST_ASSERT_EQUAL_INT8(-1, s.usb_l);
    TEST_ASSERT_EQUAL_INT8(-1, s.usb_r);
    TEST_ASSERT_EQUAL_INT8(HUB_API_LINE_LEVEL_DEFAULT, s.level_db);
    TEST_ASSERT_EQUAL_INT8(HUB_API_LINE_KEEP, s.muted);
    memset(&p.line_out, 0, sizeof p.line_out);
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_EQUAL_UINT8(1, s.stream);
    TEST_ASSERT_EQUAL_INT8(HUB_API_LINE_LEVEL_DEFAULT, s.level_db);

    /* our layout: USB 1+2 in stereo at -6 dB */
    hall_profile(&p);
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SET_USB, s.source);
    TEST_ASSERT_EQUAL_UINT8(0, s.stream);
    TEST_ASSERT_EQUAL_INT8(0, s.usb_l);
    TEST_ASSERT_EQUAL_INT8(1, s.usb_r);
    TEST_ASSERT_FALSE(s.mono);
    TEST_ASSERT_EQUAL_INT8(-6, s.level_db);
    TEST_ASSERT_EQUAL_INT8(HUB_API_LINE_KEEP, s.muted);

    /* a mono PA: the pair's mix on both sides; one channel: nothing to mix */
    p.line_out.mono = true;
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_TRUE(s.mono);
    p.line_out.usb_channel_r = SHOW_LINE_NONE;
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_EQUAL_INT8(-1, s.usb_r);
    TEST_ASSERT_FALSE(s.mono);

    /* off: silence; a stream: its number, the channels unused */
    p.line_out.source = SHOW_LINE_SRC_OFF;
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SET_OFF, s.source);
    TEST_ASSERT_EQUAL_UINT8(0, s.stream);
    TEST_ASSERT_EQUAL_INT8(-1, s.usb_l);
    p.line_out.source = SHOW_LINE_SRC_STREAM;
    p.line_out.stream = 6;
    hub_api_line_set_of(&p, &s);
    TEST_ASSERT_EQUAL_UINT8(6, s.stream);
    TEST_ASSERT_EQUAL_INT8(-1, s.usb_l);
    TEST_ASSERT_FALSE(s.mono);
}

/* The card check and the impact (2026-11-04). */
static void test_line_out_card_and_impact(void)
{
    show_profile_t a, b;
    char err[96];
    hall_profile(&a);
    TEST_ASSERT_TRUE(hub_api_line_out_card_ok(&a, 8, err, sizeof err));
    b = a;
    b.line_out.usb_channel_r = 8; /* USB 9: show_profile_validate() would refuse it on this profile; the hub too */
    TEST_ASSERT_FALSE(hub_api_line_out_card_ok(&b, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("line_out: USB 9 is not on this Inclusia's 8-channel card", err);
    TEST_ASSERT_FALSE(hub_api_line_out_card_ok(&a, 1, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("line_out: USB 2 is not on this Inclusia's 1-channel card", err);
    b.line_out.source = SHOW_LINE_SRC_STREAM; /* the channels are not used with a stream */
    TEST_ASSERT_TRUE(hub_api_line_out_card_ok(&b, 8, err, sizeof err));

    /* the same line out: no impact; every source key and the level: audio, heard only on the line out */
    b = a;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, NULL));
    TEST_ASSERT_FALSE(hub_api_profile_line_out_only(&a, &b, 8));
    b.line_out.other_usb_channel = 3; /* the other card's value: `card`, never heard here */
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, NULL));
    for (int k = 0; k < 5; k++) { /* source, usb_channel, usb_channel_r, mono, level_db */
        b = a;
        switch (k) {
            case 0: b.line_out.source = SHOW_LINE_SRC_OFF; break;
            case 1: b.line_out.usb_channel = 6; break;
            case 2: b.line_out.usb_channel_r = SHOW_LINE_NONE; break;
            case 3: b.line_out.mono = true; break;
            default: b.line_out.level_db = -12; break;
        }
        unsigned rs = 99;
        TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 8, &rs));
        TEST_ASSERT_EQUAL_UINT(0, rs);
        TEST_ASSERT_TRUE(hub_api_profile_line_out_only(&a, &b, 8));
    }
    /* the level back to the build's: a change too */
    b = a;
    b.line_out.level_set = false;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 8, NULL));
    /* mono without a right channel plays the same */
    a.line_out.usb_channel_r = SHOW_LINE_NONE;
    b = a;
    b.line_out.mono = true;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, NULL));
    /* with a broadcast's route too: not the line out alone (the usual question) */
    hall_profile(&a);
    b = a;
    b.line_out.source = SHOW_LINE_SRC_OFF;
    b.bcast[0].usb_channel = 6;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 8, NULL));
    TEST_ASSERT_FALSE(hub_api_profile_line_out_only(&a, &b, 8));
    /* the show's name with it is fine (live); a broadcast's name restarts it (bcast): not the line out alone */
    b = a;
    b.line_out.source = SHOW_LINE_SRC_OFF;
    snprintf(b.name, sizeof b.name, "Cinema 2");
    TEST_ASSERT_TRUE(hub_api_profile_line_out_only(&a, &b, 8));
    snprintf(b.bcast[0].name, sizeof b.bcast[0].name, "Cinema NEW");
    TEST_ASSERT_FALSE(hub_api_profile_line_out_only(&a, &b, 8));
}

/* Show mode: the hall's source is the film's plan, between films only, never during a film (2026-11-04). */
static hub_api_show_names_t hall_check(const show_profile_t *a, const show_profile_t *b, int state, uint64_t quiet_ms)
{
    static hub_api_np_t np;
    hub_api_np_init(&np);
    if (state >= 0) {
        hub_api_np_report_t r;
        memset(&r, 0, sizeof r);
        r.state = (uint8_t)state;
        r.running = state == HUB_API_NP_PLAYING;
        uint32_t retry;
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1000, NULL, &retry, NULL));
    }
    return hub_api_show_names_check(a, b, 8, &np, 1000, quiet_ms);
}

static void test_line_out_plan_rule(void)
{
    show_profile_t a, b;
    hall_profile(&a);
    a.mode = SHOW_MODE_SHOW;
    const uint64_t quiet = HUB_API_SHOW_QUIET_MS;
    /* the next film's hall version on USB 3+4 as mono, at -10 dB */
    b = a;
    b.line_out.usb_channel = 2;
    b.line_out.usb_channel_r = 3;
    b.line_out.mono = true;
    b.line_out.level_db = -10;
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &b, 8));
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &b, 8));
    TEST_ASSERT_EQUAL_STRING("plan", hub_api_show_taken_rule(&a, &b, 8));
    /* between films: taken */
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, hall_check(&a, &b, -1, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, hall_check(&a, &b, HUB_API_NP_STOPPED, quiet));
    /* during a film: refused, also the level alone */
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, hall_check(&a, &b, HUB_API_NP_PLAYING, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, hall_check(&a, &b, HUB_API_NP_PAUSED, quiet));
    show_profile_t lv = a;
    lv.line_out.level_db = -3;
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, hall_check(&a, &lv, HUB_API_NP_PLAYING, quiet));
    /* the USB input still carries sound: refused */
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_SOUND, hall_check(&a, &b, -1, 0));
    /* off between films: taken; with a broadcast's route as well: refused whatever plays (names_only) */
    b = a;
    b.line_out.source = SHOW_LINE_SRC_OFF;
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, hall_check(&a, &b, -1, quiet));
    b.bcast[3].usb_channel = 6;
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_NOT_ONLY, hall_check(&a, &b, -1, quiet));
}

/* status.line_out with the hall's own pair: what audio_hub reports, with source usb (2026-11-04). */
static void test_line_out_of_usb(void)
{
    show_profile_t p;
    hall_profile(&p);
    hub_api_line_out_info_t info;
    hub_api_line_out_t now;
    char line[128];
    hub_api_line_in_t in = {.present = true, .chip = "PCM5122", .outputs = 2, .state = HUB_API_LINE_ON, .stream = 0,
                            .level_db = -6, .source = HUB_API_LINE_SET_USB, .usb_l = 0, .usb_r = 1};
    hub_api_line_out_of(&in, &p, NULL, &info, &now);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SRC_USB, now.source);
    TEST_ASSERT_EQUAL_UINT8(0, now.stream);
    TEST_ASSERT_EQUAL_STRING("", now.name);
    TEST_ASSERT_EQUAL_INT8(0, now.usb_channel);
    TEST_ASSERT_EQUAL_INT8(1, now.usb_channel_r);
    TEST_ASSERT_FALSE(now.mono);
    TEST_ASSERT_EQUAL_STRING("Line out: USB 1+2 in stereo, -6 dB.", hub_api_line_out_text(&info, &now, line, sizeof line));
    in.mono = true;
    hub_api_line_out_of(&in, &p, NULL, &info, &now);
    TEST_ASSERT_TRUE(now.mono);
    TEST_ASSERT_EQUAL_STRING("Line out: USB 1+2 (mono), -6 dB.", hub_api_line_out_text(&info, &now, line, sizeof line));
    in = (hub_api_line_in_t){.present = true, .outputs = 2, .state = HUB_API_LINE_ON, .level_db = 0,
                             .source = HUB_API_LINE_SET_USB, .usb_l = 2, .usb_r = -1};
    hub_api_line_out_of(&in, &p, NULL, &info, &now);
    TEST_ASSERT_TRUE(now.mono);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel_r);
    TEST_ASSERT_EQUAL_STRING("Line out: USB 3 (mono).", hub_api_line_out_text(&info, &now, line, sizeof line));
    /* off: audio_hub reports state off, the defaults */
    in = (hub_api_line_in_t){.present = true, .outputs = 2, .state = HUB_API_LINE_OFF, .source = HUB_API_LINE_SET_OFF};
    hub_api_line_out_of(&in, &p, NULL, &info, &now);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SRC_NONE, now.source);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel);
    TEST_ASSERT_EQUAL_STRING("Line out: off.", hub_api_line_out_text(&info, &now, line, sizeof line));
}
#endif /* SHOW_HAS_LINE_OUT */

void run_panel_tests(void);
void run_panel_tests(void)
{
    RUN_TEST(test_pending_answer_only_the_touchscreen);
    RUN_TEST(test_pending_answer_name_and_journal);
    RUN_TEST(test_change_by_action);
    RUN_TEST(test_change_sig_every_field_counts);
    RUN_TEST(test_change_feed);
    RUN_TEST(test_panel_of);
    RUN_TEST(test_names);
    RUN_TEST(test_line_out_of);
#ifdef SHOW_HAS_LINE_OUT
    RUN_TEST(test_line_set_of);
    RUN_TEST(test_line_out_card_and_impact);
    RUN_TEST(test_line_out_plan_rule);
    RUN_TEST(test_line_out_of_usb);
#endif
}
