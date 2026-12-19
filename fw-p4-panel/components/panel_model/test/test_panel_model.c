/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_model against recorded answers: api_sim's (the answers folder, record_answers.py) and the hub's own C writer at
 * its largest (largest_status.json, 29.4 KB). The values asserted are the recorded files'. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "panel_json.h"
#include "panel_model.h"
#include "unity.h"

#ifndef PANEL_MODEL_ANSWERS
#error "the CMakeLists.txt defines PANEL_MODEL_ANSWERS: the folder of the recorded answers"
#endif

#define ANSWER_MAX (64 * 1024)
#define NOW_MS     100000u

static char s_text[ANSWER_MAX + 1];
static char s_edit[ANSWER_MAX + 1];
static panel_copy_t s_copy, s_other;

static size_t load(const char *name, char *buf)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", PANEL_MODEL_ANSWERS, name);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    const size_t n = fread(buf, 1, ANSWER_MAX, f);
    fclose(f);
    buf[n] = '\0';
    return n;
}

static void take_status(const char *name, panel_copy_t *c)
{
    panel_model_init(c);
    const size_t n = load(name, s_text);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(c, s_text, n, NOW_MS));
}

static void take_info(const char *name, panel_copy_t *c)
{
    const size_t n = load(name, s_text);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_info(c, s_text, n));
}

/* s_edit = s_text with `add` put in right after the first `after`. */
static size_t insert_after(const char *after, const char *add)
{
    const char *at = strstr(s_text, after);
    TEST_ASSERT_NOT_NULL_MESSAGE(at, after);
    const size_t head = (size_t)(at - s_text) + strlen(after);
    const int n = snprintf(s_edit, sizeof s_edit, "%.*s%s%s", (int)head, s_text, add, s_text + head);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof s_edit);
    return (size_t)n;
}

/* ---- panel_json ---- */

static void test_json_good_and_bad(void)
{
    pj_t v;
    static const char *const GOOD[] = {"{}", "[]", " { \"a\" : [ 1 , 2.5e3 , -0.1 , true , false , null , \"x\\n\\u00e9\" ] } ",
                                       "0", "\"s\""};
    for (size_t i = 0; i < sizeof GOOD / sizeof GOOD[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(pj_doc(GOOD[i], strlen(GOOD[i]), &v), GOOD[i]);
    }
    static const char *const BAD[] = {"", " ", "{", "}", "[1,]", "{\"a\":}", "{\"a\" 1}", "{a:1}", "tru", "01", "1.", "-",
                                      "\"open", "\"bad\\q\"", "\"\\u12\"", "[1] x", "{\"a\":1,}", "\"\x01\""};
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(pj_doc(BAD[i], strlen(BAD[i]), &v), BAD[i]);
    }
    /* nesting: 16 levels pass, 18 do not */
    char deep[64];
    memset(deep, '[', 16);
    memset(deep + 16, ']', 16);
    TEST_ASSERT_TRUE(pj_doc(deep, 32, &v));
    memset(deep, '[', 18);
    memset(deep + 18, ']', 18);
    TEST_ASSERT_FALSE(pj_doc(deep, 36, &v));
}

static void test_json_reads(void)
{
    static const char T[] = "{\"n\":-12.5,\"s\":\"7\",\"t\":\"text\",\"b\":true,\"z\":null,\"a\":[1,[2,3],{\"k\":4}],"
                            "\"o\":{\"n\":99},\"e\":\"a\\\"b\\\\c\\u00e9\\ud83d\\ude00\"}";
    pj_t root, v = {NULL, NULL}, other;
    char out[32];
    TEST_ASSERT_TRUE(pj_doc(T, strlen(T), &root));
    TEST_ASSERT_EQUAL_DOUBLE(-12.5, pj_get_num(&root, "n", 0.0));
    TEST_ASSERT_EQUAL_INT64(-13, pj_get_int(&root, "n", 0));
    TEST_ASSERT_EQUAL_INT64(7, pj_get_int(&root, "s", 0)); /* a number in a string */
    TEST_ASSERT_EQUAL_INT64(5, pj_get_int(&root, "t", 5)); /* a string that is none: the default */
    TEST_ASSERT_EQUAL_INT64(5, pj_get_int(&root, "z", 5)); /* null */
    TEST_ASSERT_EQUAL_INT64(5, pj_get_int(&root, "no", 5)); /* missing */
    TEST_ASSERT_TRUE(pj_get_bool(&root, "b", false));
    TEST_ASSERT_TRUE(pj_get_bool(&root, "n", true));       /* another type: the default */
    TEST_ASSERT_FALSE(pj_get(&v, "x", &other));            /* a value with no span */
    TEST_ASSERT_TRUE(pj_get(&root, "o", &v));
    TEST_ASSERT_EQUAL_INT64(99, pj_get_int(&v, "n", 0));   /* the nested n, not the outer one */
    TEST_ASSERT_TRUE(pj_get(&root, "a", &v));
    TEST_ASSERT_EQUAL_size_t(3, pj_len(&v));
    pj_iter_t it;
    pj_t e;
    pj_iter(&v, &it);
    TEST_ASSERT_TRUE(pj_next(&it, &e));
    TEST_ASSERT_TRUE(pj_next(&it, &e));
    TEST_ASSERT_TRUE(pj_is_arr(&e));
    TEST_ASSERT_TRUE(pj_next(&it, &e));
    TEST_ASSERT_TRUE(pj_is_obj(&e));
    TEST_ASSERT_FALSE(pj_next(&it, &e));
    pj_get_str(&root, "e", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("a\"b\\c\xC3\xA9\xF0\x9F\x98\x80", out);
    pj_get(&root, "t", &v);
    TEST_ASSERT_TRUE(pj_str_is(&v, "text"));
    TEST_ASSERT_FALSE(pj_str_is(&v, "tex"));
    TEST_ASSERT_FALSE(pj_str_is(&v, "texts"));
    pj_get_str(&root, "n", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("", out); /* no string: "" */
}

static void test_json_string_cut_on_a_character(void)
{
    static const char T[] = "\"\xCE\x9F \xCE\xB4\xCF\x81\""; /* "Ο δρ", 2-byte letters */
    pj_t v;
    char out[8];
    TEST_ASSERT_TRUE(pj_doc(T, strlen(T), &v));
    TEST_ASSERT_TRUE(pj_str(&v, out, 4)); /* room for 3 bytes: Ο and the space, not half of δ */
    TEST_ASSERT_EQUAL_STRING("\xCE\x9F ", out);
    TEST_ASSERT_TRUE(pj_str(&v, out, 5));
    TEST_ASSERT_EQUAL_STRING("\xCE\x9F ", out);
    TEST_ASSERT_TRUE(pj_str(&v, out, 6));
    TEST_ASSERT_EQUAL_STRING("\xCE\x9F \xCE\xB4", out);
}

/* ---- the show: one film, sixteen versions, the encoder card, an audience ---- */

static void test_show_profile(void)
{
    take_status("show_status.json", &s_copy);
    const panel_status_t *s = &s_copy.s;
    TEST_ASSERT_TRUE(s_copy.have_status);
    TEST_ASSERT_FALSE(s_copy.have_info);
    TEST_ASSERT_EQUAL_UINT64(14110, s->uptime_ms);
    TEST_ASSERT_TRUE(s->on_air);
    TEST_ASSERT_EQUAL_STRING("cinema.ini", s->profile_source);
    const show_profile_t *p = &s->profile;
    TEST_ASSERT_EQUAL_STRING("Cinema", p->name);
    TEST_ASSERT_EQUAL_INT(SHOW_MODE_NORMAL, p->mode);
    TEST_ASSERT_EQUAL_UINT8(16, p->input_channels);
    TEST_ASSERT_TRUE(p->bcast[1].enabled);
    TEST_ASSERT_EQUAL_STRING("Cinema EL", p->bcast[1].name);
    TEST_ASSERT_EQUAL_STRING("ell", p->bcast[1].lang);
    TEST_ASSERT_EQUAL_STRING("24_2_1", p->bcast[0].preset);
    TEST_ASSERT_EQUAL_CHAR('A', p->bcast[1].board);
    TEST_ASSERT_EQUAL_UINT8(1, p->bcast[1].slot);
    TEST_ASSERT_EQUAL_UINT8(1, p->bcast[1].usb_channel);
    TEST_ASSERT_TRUE(p->mcast.enabled);
    const show_mcast_group_t g = p->mcast.group[1];
    TEST_ASSERT_EQUAL_UINT8(239, g.ip[0]);
    TEST_ASSERT_EQUAL_UINT8(2, g.ip[3]);
    TEST_ASSERT_EQUAL_UINT16(5006, g.port);
    TEST_ASSERT_TRUE(p->phone[2].enabled);
    TEST_ASSERT_EQUAL_STRING("Cinema FR", p->phone[2].name);
    TEST_ASSERT_EQUAL_STRING("Version fran\xC3\xA7" "aise", p->phone[2].program_info);
    TEST_ASSERT_EQUAL_UINT8(6, p->phone[2].usb_channel);
    TEST_ASSERT_EQUAL_UINT8(7, p->phone[2].group.ip[3]);
    TEST_ASSERT_EQUAL_UINT16(5016, p->phone[2].group.port);
    TEST_ASSERT_TRUE(p->phone[11].enabled);
    TEST_ASSERT_EQUAL_UINT8(0, p->mcast_quality_kbps); /* "auto" */
    TEST_ASSERT_EQUAL_UINT8(SHOW_AURACAST_LAYOUT_A, p->auracast_layout);
    TEST_ASSERT_EQUAL_INT8(1, s->route_ch[1]);
    TEST_ASSERT_EQUAL_INT8(-1, s->route_ch2[1]);
    TEST_ASSERT_FALSE(s->finding[1].active);
    TEST_ASSERT_EQUAL_INT8(-1, s->finding[1].sug_ch);
}

static void test_show_audio(void)
{
    take_status("show_status.json", &s_copy);
    const audio_hub_stats_t *as = &s_copy.s.audio;
    TEST_ASSERT_EQUAL_INT(HUB_IN_RUN, as->state);
    TEST_ASSERT_EQUAL_UINT32(7966, as->fifo_us);
    TEST_ASSERT_EQUAL_INT32(48000044, as->fb_millihz);
    TEST_ASSERT_EQUAL_UINT8(16, as->in_channels);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -54.8f, as->in16_rms_dbfs[3]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -48.8f, as->in16_peak_dbfs[3]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -48.7f, as->in16_hold_dbfs[3]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -54.8f, as->rms_dbfs[3]); /* the first 8 for the code of before */
    /* Cinema EL is on board A, slot 1 */
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -21.1f, as->out_rms_dbfs[0][1]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -11.0f, as->out_peak_dbfs[0][1]);
    /* a phone feed: the meters of its USB channel (the API has none of its own yet) */
    TEST_ASSERT_TRUE(as->phone12_on[2]);
    TEST_ASSERT_EQUAL_FLOAT(as->in16_rms_dbfs[6], as->phone12_rms_dbfs[2]);
    TEST_ASSERT_EQUAL_FLOAT(as->in16_rms_dbfs[6], as->phone_rms_dbfs[2]);
    TEST_ASSERT_EQUAL_UINT8(16, panel_model_usb_channels(&s_copy)); /* the API's, not the hub's 8 of usb_audio_channels() */
    TEST_ASSERT_EQUAL_STRING("Inclusia Hub 16ch", panel_model_usb_card(&s_copy));
    TEST_ASSERT_EQUAL_STRING("USB-A port 1", panel_model_usb_port(&s_copy));
    TEST_ASSERT_TRUE(panel_model_usb_card_decided(&s_copy));
    TEST_ASSERT_TRUE(s_copy.s.usb.mounted);
    TEST_ASSERT_TRUE(s_copy.s.usb.streaming);
}

static void test_show_transmitters(void)
{
    take_status("show_status.json", &s_copy);
    const hub_s31_info_t *t = &s_copy.s.s31[1];
    TEST_ASSERT_EQUAL_INT(HUB_S31_READY, t->state);
    TEST_ASSERT_TRUE(t->link_up);
    TEST_ASSERT_TRUE(t->have_info);
    TEST_ASSERT_EQUAL_STRING("0.1.0-sim", t->info.fw_version);
    TEST_ASSERT_EQUAL_UINT8(LINK_ROLE_B, t->info.board_role);
    TEST_ASSERT_EQUAL_UINT8(1, t->info.chip_rev_minor);
    TEST_ASSERT_EQUAL_HEX8(0x7C, t->info.bd_addr[0]);
    TEST_ASSERT_EQUAL_HEX8(0x0B, t->info.bd_addr[5]);
    TEST_ASSERT_TRUE(t->have_status);
    TEST_ASSERT_EQUAL_UINT32(400, t->status_age_ms);
    TEST_ASSERT_EQUAL_UINT8(LINK_IN_LOCKED, t->status.input_state);
    TEST_ASSERT_EQUAL_UINT32(19918, t->status.ring_level_us);
    TEST_ASSERT_EQUAL_INT32(-7889, t->status.drift_mppm);
    TEST_ASSERT_EQUAL_UINT32(5, t->status.inserts);
    TEST_ASSERT_EQUAL_UINT8(2, t->status.slot_count);
    TEST_ASSERT_EQUAL_UINT8(LINK_SLOT_ON_AIR, t->status.slot[0].state);
    TEST_ASSERT_EQUAL_UINT32(1400, t->status.slot[0].sdu_sent);
    TEST_ASSERT_EQUAL_HEX8(0xFF, t->status.chan_map[0]);
    TEST_ASSERT_EQUAL_HEX8(0x1F, t->status.chan_map[4]);
    TEST_ASSERT_EQUAL_UINT16(1000, t->status.level_window_ms);
    TEST_ASSERT_EQUAL_UINT8(2, t->status.health_count);
    TEST_ASSERT_EQUAL_INT16(-563, t->status.health[0].rms_dbfs_x10);
    TEST_ASSERT_EQUAL_UINT8(0, t->status.health[0].source);
    TEST_ASSERT_EQUAL_STRING("INFO: slot 1 on air", t->last_event);
}

static void test_show_phones_and_plan(void)
{
    take_status("show_status.json", &s_copy);
    const panel_status_t *s = &s_copy.s;
    const net_mcast_stats_t *n = &s->net;
    TEST_ASSERT_TRUE(n->running);
    TEST_ASSERT_TRUE(n->link_up);
    TEST_ASSERT_TRUE(n->ip_ok);
    TEST_ASSERT_EQUAL_HEX32(0xC0A8320A, n->ip_addr); /* host order */
    TEST_ASSERT_EQUAL_UINT8(4, n->streams);
    TEST_ASSERT_EQUAL_UINT32(705, n->packets_sent[0]);
    TEST_ASSERT_EQUAL_UINT32(705, n->packets_all[15]);
    TEST_ASSERT_TRUE(n->direct_on);
    TEST_ASSERT_EQUAL_UINT16(104, n->direct_copies);
    TEST_ASSERT_EQUAL_UINT16(250, n->direct_max);
    TEST_ASSERT_EQUAL_UINT16(32, n->direct_per_stream[1]);
    TEST_ASSERT_EQUAL_UINT16(4, n->direct_all[SHOW_MAX_BROADCASTS + 2]);
    TEST_ASSERT_TRUE(n->encoder_registered);
    TEST_ASSERT_TRUE(n->encoder_adopted);
    TEST_ASSERT_EQUAL_UINT16(128, n->encoder_kbps);
    TEST_ASSERT_EQUAL_UINT16(420, n->encoder_load_permille);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, n->encoder_all);
    TEST_ASSERT_EQUAL_UINT16(0, n->encoder_ended); /* the gap: its default */
    TEST_ASSERT_TRUE(s->phones_in_use);
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_ON_AIR, s->phones[2].air);
    TEST_ASSERT_EQUAL_UINT32(4, s->phones[2].copies);
    TEST_ASSERT_EQUAL_UINT32(705, s->phones[2].packets);
    const hub_ui_plan_t *pl = &s->plan;
    TEST_ASSERT_EQUAL_UINT8(16, pl->known);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_ENCODER, pl->src[15].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HEALTH_OK, pl->src[15].health);
    TEST_ASSERT_EQUAL_UINT8(16, pl->plan.streams);
    TEST_ASSERT_EQUAL_UINT16(128, pl->plan.bitrate_kbps);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_PLAN_CPU, pl->plan.reason);
    TEST_ASSERT_EQUAL_UINT8(16, pl->card.card_encoded);
    TEST_ASSERT_EQUAL_UINT8(6, pl->card.air_rate_mbps);
    TEST_ASSERT_TRUE(s->listeners.on);
    TEST_ASSERT_EQUAL_UINT16(41, s->listeners.totals.phones);
    TEST_ASSERT_EQUAL_STRING("Listeners: 41 phones (38 direct copy, 3 shared stream).", s->listeners.text);
}

static void test_show_small_objects(void)
{
    take_status("show_status.json", &s_copy);
    take_info("show_info.json", &s_copy);
    const panel_status_t *s = &s_copy.s;
    TEST_ASSERT_TRUE(s->monitor.ready);
    TEST_ASSERT_EQUAL_INT8(-1, s->monitor.channel);
    TEST_ASSERT_EQUAL_INT8(-1, s->monitor.broadcast); /* the API's 0 */
    TEST_ASSERT_EQUAL_UINT8(60, s->monitor.volume);
    TEST_ASSERT_EQUAL_UINT32(0, s->pending.id);
    TEST_ASSERT_TRUE(s->card.mounted);
    TEST_ASSERT_FALSE(s->card.read_only);
    TEST_ASSERT_TRUE(s->presentation.paths);
    TEST_ASSERT_EQUAL_UINT32(125500, s->presentation.auracast.latency_us);
    TEST_ASSERT_EQUAL_INT(HUB_API_PATH_ESTIMATE, s->presentation.auracast.source);
    TEST_ASSERT_EQUAL_UINT32(41500, s->presentation.local.latency_us);
    /* the address in network byte order: hub_api's text gives it back */
    char ip[16];
    TEST_ASSERT_EQUAL_STRING("192.168.50.10", hub_api_ipv4_text(s->network.ip, ip, sizeof ip));
    TEST_ASSERT_TRUE(s->network.link_up);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_BUILD, s->network.now.mode);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_NET_FROM_BUILD, s->network.from);
    TEST_ASSERT_EQUAL_UINT32(2800, s->network.since_ms);
    TEST_ASSERT_FALSE(s->network.has_next);

    hub_ui_captions_t cc;
    panel_model_captions(&s_copy, &cc);
    TEST_ASSERT_TRUE(cc.accepts);
    TEST_ASSERT_TRUE(cc.on_air);
    TEST_ASSERT_TRUE(cc.session[0].used);
    TEST_ASSERT_EQUAL_STRING("ell", cc.session[0].lang);
    TEST_ASSERT_EQUAL_STRING("\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC", cc.session[0].label);
    TEST_ASSERT_EQUAL_STRING("live", hub_api_cc_kind_name(cc.session[0].kind));
    TEST_ASSERT_TRUE(cc.session[1].used);
    TEST_ASSERT_FALSE(cc.session[2].used);

    audio_hub_line_out_t line;
    panel_model_line_out(&s_copy, &line);
    TEST_ASSERT_TRUE(line.present);
    TEST_ASSERT_EQUAL_STRING("PCM5122", line.chip);
    TEST_ASSERT_EQUAL_UINT8(2, line.outputs);
    TEST_ASSERT_EQUAL_UINT8(AUDIO_HUB_LINE_ON, line.state);
    TEST_ASSERT_EQUAL_UINT8(1, line.stream);
    TEST_ASSERT_EQUAL_INT8(0, line.channel);
    TEST_ASSERT_EQUAL_INT8(-6, line.level_db);
    TEST_ASSERT_FALSE(line.stereo);

    const panel_info_t *i = &s_copy.i;
    TEST_ASSERT_TRUE(s_copy.have_info);
    TEST_ASSERT_EQUAL_STRING("0.1.0-sim", i->firmware);
    TEST_ASSERT_EQUAL_STRING("inclusia-02005e100001", i->hub_id);
    TEST_ASSERT_TRUE(i->direct.on);
    TEST_ASSERT_EQUAL_UINT16(250, i->direct.max_copies);
    TEST_ASSERT_EQUAL_UINT8(1, i->direct.frames);
    TEST_ASSERT_EQUAL_UINT8(0, i->direct.src[0]);
}

static void test_show_listeners(void)
{
    panel_model_init(&s_copy);
    const size_t n = load("show_listeners.json", s_text);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_listeners(&s_copy, s_text, n));
    const panel_lsn_t *l = &s_copy.l;
    TEST_ASSERT_TRUE(s_copy.have_listeners);
    TEST_ASSERT_TRUE(l->on);
    TEST_ASSERT_EQUAL_UINT16(41, l->view.totals.phones);
    TEST_ASSERT_EQUAL_UINT16(38, l->view.totals.direct);
    TEST_ASSERT_EQUAL_UINT32(41, l->view.totals.reports);
    TEST_ASSERT_TRUE(l->view.stream[1].shown);
    TEST_ASSERT_EQUAL_UINT16(8, l->view.stream[1].phones);
    TEST_ASSERT_EQUAL_UINT16(4, l->view.stream[1].loss_p95_pml); /* 0.4 % */
    TEST_ASSERT_TRUE(l->view.stream[16].shown);
    TEST_ASSERT_EQUAL_UINT16(1, l->view.stream[16].phones);
    TEST_ASSERT_FALSE(l->view.stream[0].shown);
}

/* ---- now playing, moved on by the local clock ---- */

static void test_now_playing_moves_on(void)
{
    take_status("show_status.json", &s_copy);
    hub_api_np_view_t v;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS, &v));
    TEST_ASSERT_EQUAL_INT(HUB_API_NP_PLAYING, v.r.state);
    TEST_ASSERT_TRUE(v.r.running);
    TEST_ASSERT_EQUAL_STRING("\xCE\x9F \xCE\xB4\xCF\x81\xCF\x8C\xCE\xBC\xCE\xBF\xCF\x82 \xCF\x84\xCE\xBF\xCF\x85 \xCE\xBD"
                             "\xCE\xB5\xCF\x81\xCE\xBF\xCF\x8D",
                             v.r.title);
    TEST_ASSERT_EQUAL_STRING("opening", v.r.item_id);
    TEST_ASSERT_EQUAL_UINT16(3, v.r.items);
    TEST_ASSERT_EQUAL_UINT32(25000, v.r.fps_milli);
    TEST_ASSERT_EQUAL_UINT32(5354103, v.r.position_ms);
    TEST_ASSERT_TRUE(v.remaining_known);
    TEST_ASSERT_EQUAL_UINT32(135897, v.remaining_ms);
    TEST_ASSERT_EQUAL_STRING("Salt", v.r.next_title);
    TEST_ASSERT_FALSE(v.stale);

    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 1000, &v));
    TEST_ASSERT_EQUAL_UINT32(5355103, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(134897, v.remaining_ms);
    TEST_ASSERT_EQUAL_UINT32(1000, v.age_ms);
    TEST_ASSERT_FALSE(v.stale);

    /* no report for longer than the stale limit: stale, and the position stops */
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 60000, &v));
    TEST_ASSERT_TRUE(v.stale);
    TEST_ASSERT_EQUAL_UINT32(5354103 + HUB_API_NP_STALE_MS, v.r.position_ms);

    /* never past the end */
    s_copy.s.np.r.position_ms = s_copy.s.np.r.out_ms - 100;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 2000, &v));
    TEST_ASSERT_EQUAL_UINT32(s_copy.s.np.r.out_ms, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(0, v.remaining_ms);

    /* not running: it stays */
    s_copy.s.np.r.running = false;
    s_copy.s.np.r.position_ms = 1000;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 2000, &v));
    TEST_ASSERT_EQUAL_UINT32(1000, v.r.position_ms);

    /* armed: the countdown runs */
    s_copy.s.np.r.state = HUB_API_NP_ARMED;
    s_copy.s.np.r.countdown_ms = 500;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 2000, &v));
    TEST_ASSERT_EQUAL_INT32(-1500, v.r.countdown_ms);

    s_copy.s.have_np = false;
    TEST_ASSERT_FALSE(panel_model_now_playing(&s_copy, NOW_MS, &v));
}

/* ---- now playing as the audience hears it: T behind the player's report (2026-11-12) ---- */

static void test_now_playing_shown_t_behind_the_report(void)
{
    take_status("show_status.json", &s_copy);
    s_copy.s.presentation.presentation_ms = 800;
    TEST_ASSERT_EQUAL_UINT32(800u, panel_model_presentation_ms(&s_copy));
    hub_api_np_view_t v;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS, &v));
    TEST_ASSERT_EQUAL_UINT32(5354103u - 800u, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(135897u + 800u, v.remaining_ms);
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 1000, &v));
    TEST_ASSERT_EQUAL_UINT32(5355103u - 800u, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(134897u + 800u, v.remaining_ms);

    /* the first 0.8 s of a film: 0, never below */
    s_copy.s.np.r.position_ms = 300;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS, &v));
    TEST_ASSERT_EQUAL_UINT32(0u, v.r.position_ms);

    /* paused: the sound stopped, and so did the audience's: as reported */
    s_copy.s.np.r.running = false;
    s_copy.s.np.r.position_ms = 1000;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 2000, &v));
    TEST_ASSERT_EQUAL_UINT32(1000u, v.r.position_ms);

    /* armed: the hall hears the start T after the laptop starts it */
    s_copy.s.np.r.state = HUB_API_NP_ARMED;
    s_copy.s.np.r.countdown_ms = 500;
    TEST_ASSERT_TRUE(panel_model_now_playing(&s_copy, NOW_MS + 2000, &v));
    TEST_ASSERT_EQUAL_INT32(-1500 + 800, v.r.countdown_ms);

    /* a value past the profile's limit counts as the limit */
    s_copy.s.presentation.presentation_ms = 65535;
    TEST_ASSERT_EQUAL_UINT32(SHOW_PRESENTATION_MAX_MS, panel_model_presentation_ms(&s_copy));
}

/* ---- faults ---- */

static void test_faults(void)
{
    take_status("faults_status.json", &s_copy);
    const panel_status_t *s = &s_copy.s;
    TEST_ASSERT_EQUAL_INT(HUB_S31_OFFLINE, s->s31[1].state);
    TEST_ASSERT_FALSE(s->s31[1].link_up);
    TEST_ASSERT_EQUAL_UINT32(1, s->s31[1].link_downs);
    TEST_ASSERT_FALSE(s->net.link_up);
    TEST_ASSERT_FALSE(s->network.link_up);
    TEST_ASSERT_EQUAL_UINT32(0, s->network.ip);
    TEST_ASSERT_TRUE(s->audio.in16_clipping[0]);
    TEST_ASSERT_EQUAL_UINT32(2, s->audio.in16_clips[0]);
    TEST_ASSERT_TRUE(s->finding[3].active);
    TEST_ASSERT_EQUAL_STRING("SILENT", s->finding[3].kind);
    TEST_ASSERT_EQUAL_INT8(-1, s->finding[3].sug_ch);
    TEST_ASSERT_TRUE(strlen(s->finding[3].text) > 10);
    TEST_ASSERT_FALSE(s->finding[0].active);
}

/* ---- the hub's own writer at its largest ---- */

static void test_largest_from_the_c_writer(void)
{
    panel_model_init(&s_copy);
    const size_t n = load("largest_status.json", s_text);
    TEST_ASSERT_TRUE_MESSAGE(n > 29000 && n < 32768, "the recorded answer is the 29.4 KB one");
    const clock_t t0 = clock();
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(&s_copy, s_text, n, NOW_MS));
    printf("largest status: %u bytes, parsed in %.2f ms on this PC; panel_copy_t %u bytes\n", (unsigned)n,
           (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC, (unsigned)sizeof(panel_copy_t));
    const panel_status_t *s = &s_copy.s;
    /* the envelope opened, every name escaped: 32 quotes fill the 33 bytes */
    TEST_ASSERT_EQUAL_size_t(32, strlen(s->profile.bcast[0].name));
    TEST_ASSERT_EQUAL_CHAR('"', s->profile.bcast[0].name[31]);
    TEST_ASSERT_EQUAL_size_t(32, strlen(s->profile.phone[11].name));
    TEST_ASSERT_EQUAL_INT(SHOW_MODE_SHOW, s->profile.mode);
    TEST_ASSERT_EQUAL_UINT8(16, panel_model_usb_channels(&s_copy));
    TEST_ASSERT_EQUAL_UINT8(16, s->audio.in_channels);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, s->audio.in16_rms_dbfs[15]);
    TEST_ASSERT_TRUE(s->audio.in16_clipping[15]);
    TEST_ASSERT_EQUAL_UINT32(4294967295u, s->audio.in16_clips[15]);
    /* the finding is dismissed: not shown (as hub_app's adapter) */
    TEST_ASSERT_FALSE(s->finding[0].active);
    /* the pending request, counters at their largest; its time left runs on the local clock */
    TEST_ASSERT_EQUAL_UINT32(4294967295u, s->pending.id);
    TEST_ASSERT_EQUAL_UINT32(60000, s->pending.expires_ms);
    hub_ui_pending_t pending;
    panel_model_pending(&s_copy, NOW_MS + 1500, &pending);
    TEST_ASSERT_EQUAL_UINT32(58500, pending.expires_ms);
    panel_model_pending(&s_copy, NOW_MS + 70000, &pending);
    TEST_ASSERT_EQUAL_UINT32(0, pending.expires_ms);
    TEST_ASSERT_EQUAL_size_t(sizeof s->pending.what - 1, strlen(s->pending.what));
    TEST_ASSERT_EQUAL_size_t(sizeof s->pending.who - 1, strlen(s->pending.who)); /* \u0001 x 96: cut to fit */
    /* the card went: registered, not adopted */
    TEST_ASSERT_TRUE(s->net.encoder_registered);
    TEST_ASSERT_FALSE(s->net.encoder_adopted);
    TEST_ASSERT_EQUAL_UINT32(4294967295u, s->net.encoder_losses);
    TEST_ASSERT_EQUAL_UINT8(16, s->plan.known);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_SOURCE_LAPTOP, s->plan.src[3].source);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_HEALTH_UNMAPPED, s->plan.src[3].health);
    TEST_ASSERT_EQUAL_UINT8(LINK_MAX_SLOTS, s->s31[0].status.slot_count);
    TEST_ASSERT_EQUAL_UINT8(AUDIO_HUB_LINE_ON, s->line_out.state);
    TEST_ASSERT_EQUAL_UINT8(16, s->line_out.stream);
    TEST_ASSERT_TRUE(s->line_out.stereo);
    TEST_ASSERT_EQUAL_INT8(-60, s->line_out.level_db);
}

/* ---- hub and panel update apart ---- */

/* A hub of before: what it lacks reads as the default, and what it has is read. */
static void test_old_hub_lacks_fields(void)
{
    take_status("old_status.json", &s_copy);
    take_info("old_info.json", &s_copy);
    const panel_status_t *s = &s_copy.s;
    TEST_ASSERT_EQUAL_UINT8(4, panel_model_usb_channels(&s_copy));
    TEST_ASSERT_EQUAL_STRING("EcoFrames KIDS", s->profile.bcast[3].name);
    TEST_ASSERT_EQUAL_INT(HUB_S31_READY, s->s31[0].state);
    TEST_ASSERT_FALSE(s->phones_in_use);
    TEST_ASSERT_FALSE(s->profile.phone[0].enabled);
    TEST_ASSERT_FALSE(s->have_np);
    TEST_ASSERT_EQUAL_UINT8(0, s->plan.plan.streams);
    TEST_ASSERT_EQUAL_UINT8(4, s->plan.known);
    TEST_ASSERT_FALSE(s->listeners.on);
    TEST_ASSERT_FALSE(s->presentation.paths);
    TEST_ASSERT_EQUAL_UINT16(500, s->presentation.presentation_ms);
    TEST_ASSERT_FALSE(s->network.link_up);
    TEST_ASSERT_EQUAL_UINT8(AUDIO_HUB_LINE_ABSENT, s->line_out.state);
    TEST_ASSERT_FALSE(s->net.encoder_registered);
    TEST_ASSERT_EQUAL_STRING("", s_copy.i.hub_id);
    audio_hub_line_out_t line;
    panel_model_line_out(&s_copy, &line);
    TEST_ASSERT_FALSE(line.present);
    hub_ui_captions_t cc;
    panel_model_captions(&s_copy, &cc);
    TEST_ASSERT_FALSE(cc.accepts);
}

/* The smallest status there can be: every other field its default, never a crash. */
static void test_a_missing_field(void)
{
    static const char T[] = "{\"uptime_ms\":5}";
    panel_model_init(&s_copy);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(&s_copy, T, strlen(T), NOW_MS));
    const panel_status_t *s = &s_copy.s;
    TEST_ASSERT_EQUAL_UINT64(5, s->uptime_ms);
    TEST_ASSERT_EQUAL_INT(HUB_IN_IDLE, s->audio.state);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, s->audio.in16_rms_dbfs[0]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, s->audio.out_rms_dbfs[1][1]);
    TEST_ASSERT_EQUAL_INT8(-1, s->route_ch[0]);
    TEST_ASSERT_EQUAL_INT8(-1, s->monitor.channel);
    TEST_ASSERT_EQUAL_INT8(-1, s->monitor.broadcast);
    TEST_ASSERT_EQUAL_INT(HUB_S31_OFFLINE, s->s31[0].state);
    TEST_ASSERT_FALSE(s->s31[0].have_status);

    /* each of the show's top-level fields missing in turn: the rest still read */
    const size_t n = load("show_status.json", s_text);
    pj_t root, e;
    TEST_ASSERT_TRUE(pj_doc(s_text, n, &root));
    static const char *const KEYS[] = {"usb", "broadcasts", "phone_streams", "transmitters", "multicast", "tools", "profile",
                                       "monitor", "direct", "microsd", "presentation", "now_playing", "plan", "captions",
                                       "listeners", "network", "line_out", "profile_source", "pending"};
    for (size_t k = 0; k < sizeof KEYS / sizeof KEYS[0]; k++) {
        TEST_ASSERT_TRUE_MESSAGE(pj_get(&root, KEYS[k], &e), KEYS[k]);
        const char *key_at = e.p;
        while (key_at > s_text && *key_at != ',') { /* back over  "key":  to the comma before it */
            key_at--;
        }
        const size_t head = (size_t)(key_at - s_text);
        const size_t tail = (size_t)(e.end - s_text);
        const int m = snprintf(s_edit, sizeof s_edit, "%.*s%s", (int)head, s_text, s_text + tail);
        TEST_ASSERT_TRUE(m > 0);
        panel_model_init(&s_other);
        TEST_ASSERT_EQUAL_INT_MESSAGE(PANEL_ANSWER_OK, panel_model_status(&s_other, s_edit, (size_t)m, NOW_MS), KEYS[k]);
        TEST_ASSERT_EQUAL_UINT64(14110, s_other.s.uptime_ms);
    }
}

/* A later hub: fields this code does not know change nothing it reads. */
static void test_a_field_added_later(void)
{
    take_status("show_status.json", &s_copy);
    static const struct {
        const char *after, *add;
    } ADDS[] = {
        {"{", "\"future_first\": {\"a\": [1, {\"b\": \"x\\\"y\"}], \"on_air\": false, \"usb\": null}, "},
        {"\"card_decided\": true", ", \"future_usb\": [null, 2.5e-3]"},
        {"\"index\": 2,", " \"future_bc\": {\"rms_dbfs\": 0.0, \"route\": {\"ch\": 7}},"},
        {"\"last_event\": \"INFO: slot 1 on air\"", ", \"future_tx\": \"later\""},
        {"\"encoder\": {", "\"future_enc\": 1, "},
        {"\"monitor\": {", "\"future\": true, "},
    };
    for (size_t k = 0; k < sizeof ADDS / sizeof ADDS[0]; k++) {
        const size_t n = insert_after(ADDS[k].after, ADDS[k].add);
        panel_model_init(&s_other);
        TEST_ASSERT_EQUAL_INT_MESSAGE(PANEL_ANSWER_OK, panel_model_status(&s_other, s_edit, n, NOW_MS), ADDS[k].add);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(&s_copy, &s_other, sizeof s_copy, ADDS[k].add);
    }
    /* a word a later hub may use: the default, and the rest as before */
    const char *at = strstr(s_text, "\"state\": \"streaming\"");
    TEST_ASSERT_NOT_NULL(at);
    const size_t head = (size_t)(at - s_text);
    const int m = snprintf(s_edit, sizeof s_edit, "%.*s\"state\": \"a_new_word\"%s", (int)head, s_text,
                           at + strlen("\"state\": \"streaming\""));
    panel_model_init(&s_other);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(&s_other, s_edit, (size_t)m, NOW_MS));
    TEST_ASSERT_EQUAL_INT(HUB_IN_IDLE, s_other.s.audio.state);
    TEST_ASSERT_EQUAL_FLOAT(s_copy.s.audio.in16_rms_dbfs[3], s_other.s.audio.in16_rms_dbfs[3]);
}

/* ---- answers that must change nothing ---- */

static void test_bad_answers_change_nothing(void)
{
    take_status("show_status.json", &s_copy);
    s_other = s_copy;
    const size_t n = strlen(s_text);
    /* cut anywhere */
    for (size_t cut = 0; cut < n; cut += 101) {
        TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_BAD_JSON, panel_model_status(&s_copy, s_text, cut, NOW_MS + 1));
    }
    TEST_ASSERT_EQUAL_MEMORY(&s_other, &s_copy, sizeof s_copy);
    /* the cable's envelope with an error, an error's body, another kind of answer */
    static const char *const REFUSED[] = {"{\"status\":404,\"body\":{\"error\":\"NOT_FOUND\"}}",
                                          "{\"status\":\"x\",\"body\":{\"uptime_ms\":1}}"};
    for (size_t k = 0; k < 2; k++) {
        TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_REFUSED, panel_model_status(&s_copy, REFUSED[k], strlen(REFUSED[k]), NOW_MS));
    }
    static const char *const WRONG[] = {"{\"error\":\"BUSY\"}", "[1,2]", "7", "{\"status\":200,\"body\":\"text\"}"};
    for (size_t k = 0; k < 4; k++) {
        TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_WRONG, panel_model_status(&s_copy, WRONG[k], strlen(WRONG[k]), NOW_MS));
        TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_WRONG, panel_model_info(&s_copy, WRONG[k], strlen(WRONG[k])));
        TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_WRONG, panel_model_listeners(&s_copy, WRONG[k], strlen(WRONG[k])));
    }
    TEST_ASSERT_EQUAL_MEMORY(&s_other, &s_copy, sizeof s_copy);
    /* the three answers keep to their own part */
    const size_t m = load("show_listeners.json", s_text);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_listeners(&s_copy, s_text, m));
    TEST_ASSERT_EQUAL_UINT64(14110, s_copy.s.uptime_ms);
    static const char T[] = "{\"uptime_ms\":9}";
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(&s_copy, T, strlen(T), NOW_MS));
    TEST_ASSERT_EQUAL_UINT16(41, s_copy.l.view.totals.phones);
}

/* Random bytes changed in a real answer, many times: an answer or a refusal, never a crash (the sanitizers watch in WSL). */
static void test_damaged_answers(void)
{
    const size_t n = load("largest_status.json", s_text);
    uint32_t r = 0x2545F491u;
    int accepted = 0;
    for (int k = 0; k < 1500; k++) {
        memcpy(s_edit, s_text, n + 1);
        for (int b = 0; b < 1 + k % 5; b++) {
            r ^= r << 13;
            r ^= r >> 17;
            r ^= r << 5;
            static const char WORSE[] = "\"\\{}[],:0 -nt";
            s_edit[r % n] = (k & 1) ? WORSE[(r >> 8) % (sizeof WORSE - 1)] : (char)(r >> 8);
        }
        panel_model_init(&s_other);
        accepted += panel_model_status(&s_other, s_edit, n, NOW_MS) == PANEL_ANSWER_OK;
    }
    TEST_ASSERT_TRUE(accepted > 0); /* some still parse (a digit in a counter): the rest are refused */
}

/* ---- actions: the map's table ---- */

static void test_action_lines(void)
{
    static const struct {
        panel_action_t act;
        const char *line;
    } T[] = {
        {{PANEL_ACT_ON_AIR, 1, 0, 0}, "POST /api/v1/action/start"},
        {{PANEL_ACT_ON_AIR, 0, 0, 0}, "POST /api/v1/action/stop confirm=1"},
        {{PANEL_ACT_SHOW_MODE, 1, 0, 0}, "POST /api/v1/action/show_mode on=1"},
        {{PANEL_ACT_SHOW_MODE, 0, 0, 0}, "POST /api/v1/action/show_mode on=0&confirm=1"},
        {{PANEL_ACT_ROUTING_TEST, 1, 0, 0}, "POST /api/v1/action/routing_test on=1&confirm=1"},
        {{PANEL_ACT_MONITOR_CH, -1, 0, 0}, "POST /api/v1/action/monitor channel=-1"},
        {{PANEL_ACT_MONITOR_CH, 15, 0, 0}, "POST /api/v1/action/monitor channel=15"},
        {{PANEL_ACT_MONITOR_BC, 0, 0, 0}, "POST /api/v1/action/monitor broadcast=1"}, /* index + 1 */
        {{PANEL_ACT_MONITOR_BC, -1, 0, 0}, "POST /api/v1/action/monitor broadcast=-1"},
        {{PANEL_ACT_VOLUME, 70, 0, 0}, "POST /api/v1/action/monitor_volume volume=70"},
        {{PANEL_ACT_RELOAD, 0, 0, 0}, "POST /api/v1/action/reload_profile confirm=1"},
        {{PANEL_ACT_ROUTE, 1, 2, 3}, "POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1"},
        {{PANEL_ACT_ROUTE, 3, -1, -1}, "POST /api/v1/action/route broadcast=4&ch=-1&ch2=-1&confirm=1"},
        {{PANEL_ACT_APPLY, 2, 0, 0}, "POST /api/v1/action/suggestion_apply broadcast=3&confirm=1"},
        {{PANEL_ACT_DISMISS, 0, 0, 0}, "POST /api/v1/action/suggestion_dismiss broadcast=1"},
        {{PANEL_ACT_ROUTES_RESET, 0, 0, 0}, "POST /api/v1/action/route_reset broadcast=all&confirm=1"},
        {{PANEL_ACT_ANSWER_PENDING, 4000000000LL, 1, 0}, "POST /api/v1/action/pending_answer id=4000000000&confirm=1"},
        {{PANEL_ACT_ANSWER_PENDING, 7, 0, 0}, "POST /api/v1/action/pending_answer id=7&confirm=0"},
    };
    char line[PANEL_ACTION_LINE_MAX];
    for (size_t k = 0; k < sizeof T / sizeof T[0]; k++) {
        TEST_ASSERT_EQUAL_size_t(strlen(T[k].line), panel_action_line(&T[k].act, line, sizeof line));
        TEST_ASSERT_EQUAL_STRING(T[k].line, line);
    }
    char small[8];
    TEST_ASSERT_EQUAL_size_t(0, panel_action_line(&T[0].act, small, sizeof small));
    const panel_action_t unknown = {(panel_act_kind_t)99, 0, 0, 0};
    TEST_ASSERT_EQUAL_size_t(0, panel_action_line(&unknown, line, sizeof line));
}

static void test_before_any_answer(void)
{
    panel_model_init(&s_copy);
    TEST_ASSERT_FALSE(s_copy.have_status);
    TEST_ASSERT_EQUAL_UINT8(0, panel_model_usb_channels(&s_copy));
    TEST_ASSERT_EQUAL_STRING("", panel_model_usb_card(&s_copy));
    TEST_ASSERT_EQUAL_UINT16(250, s_copy.i.direct.max_copies);
    TEST_ASSERT_EQUAL_UINT8(1, s_copy.i.direct.frames);
    hub_api_np_view_t v;
    TEST_ASSERT_FALSE(panel_model_now_playing(&s_copy, NOW_MS, &v));
    /* the info alone already names the card */
    take_info("show_info.json", &s_copy);
    TEST_ASSERT_EQUAL_UINT8(16, panel_model_usb_channels(&s_copy));
    TEST_ASSERT_EQUAL_STRING("Inclusia Hub 16ch", panel_model_usb_card(&s_copy));
}

/* ---- what the link brings besides answers ---- */

static void test_levels_into_the_copy(void)
{
    take_status("show_status.json", &s_copy);
    link_panel_levels_t lv;
    memset(&lv, 0, sizeof lv);
    lv.stream_count = 16;
    lv.input_count = 16;
    for (int i = 0; i < 16; i++) {
        lv.stream[i].rms = lv.stream[i].peak = 0;
        lv.input[i].rms = lv.input[i].peak = 0;
    }
    lv.stream[1].rms = 80;  /* Cinema EL, board A slot 1: -20 dBFS */
    lv.stream[1].peak = 100; /* -10 dBFS */
    lv.stream[6].rms = lv.stream[6].peak = LINK_PANEL_LEVEL_NONE; /* phone feed 3 off */
    lv.stream[7].rms = 120;  /* phone feed 4 at 0 dBFS */
    lv.stream_clip = 1u << 1;
    lv.stream_silent = 1u << 7;
    lv.input[3].rms = 30;    /* -45 dBFS */
    lv.input[3].peak = 200;  /* above 0 dBFS's code: read as 0 dBFS */
    lv.input[12].rms = 50;   /* past the first 8: only in16 */
    lv.input_clip = 1u << 3;
    lv.input_silent = 1u << 12;
    panel_model_levels(&s_copy, &lv);
    const audio_hub_stats_t *as = &s_copy.s.audio;
    TEST_ASSERT_EQUAL_FLOAT(-20.0f, as->out_rms_dbfs[0][1]);
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, as->out_peak_dbfs[0][1]);
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, as->out_hold_dbfs[0][1]);
    TEST_ASSERT_TRUE(as->out_clipping[0][1]);
    TEST_ASSERT_FALSE(as->out_clipping[0][0]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, as->out_rms_dbfs[0][0]); /* code 0: the floor */
    TEST_ASSERT_FALSE(as->phone12_on[2]);
    TEST_ASSERT_FALSE(as->phone_on[2]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, as->phone12_rms_dbfs[2]);
    TEST_ASSERT_TRUE(as->phone12_on[3]);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, as->phone12_rms_dbfs[3]);
    TEST_ASSERT_TRUE(as->phone12_silent[3]);
    TEST_ASSERT_TRUE(as->phone_silent[3]);
    TEST_ASSERT_EQUAL_FLOAT(-45.0f, as->in16_rms_dbfs[3]);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, as->in16_peak_dbfs[3]);
    TEST_ASSERT_EQUAL_FLOAT(-45.0f, as->rms_dbfs[3]);
    TEST_ASSERT_TRUE(as->clipping[3]);
    TEST_ASSERT_EQUAL_FLOAT(-35.0f, as->in16_rms_dbfs[12]);
    TEST_ASSERT_TRUE(as->in16_silent[12]);
    TEST_ASSERT_EQUAL_UINT8(16, as->in_channels); /* the status's */

    /* The next frame: hold keeps the louder of the two peaks, so a 5 Hz reader misses none. */
    lv.stream[1].peak = 90;
    panel_model_levels(&s_copy, &lv);
    TEST_ASSERT_EQUAL_FLOAT(-15.0f, as->out_peak_dbfs[0][1]);
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, as->out_hold_dbfs[0][1]);
    panel_model_levels(&s_copy, &lv);
    TEST_ASSERT_EQUAL_FLOAT(-15.0f, as->out_hold_dbfs[0][1]);

    /* No LEVELS for a while: everything to the floor, no clip light left on. */
    panel_model_levels(&s_copy, NULL);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, as->out_rms_dbfs[0][1]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, as->in16_peak_dbfs[3]);
    TEST_ASSERT_FALSE(as->out_clipping[0][1]);
    TEST_ASSERT_FALSE(as->clipping[3]);

    /* Counts past what the copy holds are cut, not written past the arrays. */
    lv.stream_count = LINK_PANEL_MAX_STREAMS;
    lv.input_count = LINK_PANEL_MAX_INPUTS;
    panel_model_levels(&s_copy, &lv);
}

static void test_action_results(void)
{
    char err[96];
    const char *ok = "{\"status\":200,\"body\":{\"ok\":true}}";
    TEST_ASSERT_TRUE(panel_model_action_result(ok, strlen(ok), err, sizeof err));
    const char *bad = "{\"status\":400,\"body\":{\"ok\":false,\"error\":\"BAD_ARG\",\"message\":\"channel: 0..15\"}}";
    TEST_ASSERT_FALSE(panel_model_action_result(bad, strlen(bad), err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("channel: 0..15", err);
    const char *code_only = "{\"status\":404,\"body\":{\"ok\":false,\"error\":\"NOT_FOUND\"}}";
    TEST_ASSERT_FALSE(panel_model_action_result(code_only, strlen(code_only), err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("NOT_FOUND", err);
    const char *bare = "{\"status\":501,\"body\":null}";
    TEST_ASSERT_FALSE(panel_model_action_result(bare, strlen(bare), err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("hub answered 501", err);
    TEST_ASSERT_FALSE(panel_model_action_result("{\"status\":2", 11, err, sizeof err));
    TEST_ASSERT_FALSE(panel_model_action_result(ok, strlen(ok) - 1, NULL, 0));
}

static void test_querier_line(void)
{
    size_t n = load("show_status.json", s_text);
    panel_model_init(&s_copy);
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(&s_copy, s_text, n, NOW_MS));
    TEST_ASSERT_EQUAL_STRING("", s_copy.s.querier_line); /* a hub of before */
    n = insert_after("\"next_start\": null",
                     ", \"querier\": {\"state\": \"standby\", \"text\": \"querier: standby (heard 192.168.50.1, 12 s ago)\"}");
    TEST_ASSERT_EQUAL_INT(PANEL_ANSWER_OK, panel_model_status(&s_copy, s_edit, n, NOW_MS));
    TEST_ASSERT_EQUAL_STRING("querier: standby (heard 192.168.50.1, 12 s ago)", s_copy.s.querier_line);
}

void run_panel_model_tests(void)
{
    RUN_TEST(test_json_good_and_bad);
    RUN_TEST(test_json_reads);
    RUN_TEST(test_json_string_cut_on_a_character);
    RUN_TEST(test_show_profile);
    RUN_TEST(test_show_audio);
    RUN_TEST(test_show_transmitters);
    RUN_TEST(test_show_phones_and_plan);
    RUN_TEST(test_show_small_objects);
    RUN_TEST(test_show_listeners);
    RUN_TEST(test_now_playing_moves_on);
    RUN_TEST(test_now_playing_shown_t_behind_the_report);
    RUN_TEST(test_faults);
    RUN_TEST(test_largest_from_the_c_writer);
    RUN_TEST(test_old_hub_lacks_fields);
    RUN_TEST(test_a_missing_field);
    RUN_TEST(test_a_field_added_later);
    RUN_TEST(test_bad_answers_change_nothing);
    RUN_TEST(test_damaged_answers);
    RUN_TEST(test_action_lines);
    RUN_TEST(test_before_any_answer);
    RUN_TEST(test_levels_into_the_copy);
    RUN_TEST(test_action_results);
    RUN_TEST(test_querier_line);
}
