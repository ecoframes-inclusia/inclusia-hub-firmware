/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_ctl's side of net_mcast's caption API (src/hub_ctl_cc.c, ADR-0026; control-api.md "Captions on
 * phones", docs/multicast.md "The hub's side: captions"), with net_mcast_caption_set / _position / _live faked here:
 * the calls made and their arguments, net_mcast's refusals as the API's answers, the now_playing report as net_mcast
 * gets it, status.captions from net_mcast's stats, and a build without captions (nothing called). 2026-10-29.
 */
#include <stdio.h>
#include <string.h>

#include "hub_ctl_cc.h"
#include "net_proto.h"
#include "unity.h"

/* ---- net_mcast's three caption calls, faked ---- */

static struct {
    int set_calls;
    uint8_t set_session;
    char set_label[80];
    bool set_label_null;
    const uint8_t *set_list;
    size_t set_len;
    bool set_info_null;
    esp_err_t set_ret;
    uint8_t set_error; /* info.error / offset to answer */
    uint32_t set_offset;

    int pos_calls;
    net_mcast_caption_report_t pos;
    esp_err_t pos_ret;

    int live_calls;
    char live_lang[8], live_label[80], live_speaker[40], live_line1[220], live_line2[220];
    bool live_speaker_null, live_line1_null, live_line2_null;
    uint8_t live_kind;
    uint32_t live_show_ms;
    esp_err_t live_ret;
} fk;

static void fk_reset(void)
{
    memset(&fk, 0, sizeof fk);
}

static void cp(char *dst, size_t cap, const char *src)
{
    snprintf(dst, cap, "%s", src != NULL ? src : "");
}

esp_err_t net_mcast_caption_set(uint8_t session, const char *label, const uint8_t *list, size_t len,
                                net_mcast_caption_info_t *info)
{
    fk.set_calls++;
    fk.set_session = session;
    fk.set_label_null = label == NULL;
    cp(fk.set_label, sizeof fk.set_label, label);
    fk.set_list = list;
    fk.set_len = len;
    fk.set_info_null = info == NULL;
    if (info != NULL) {
        memset(info, 0, sizeof *info);
        info->error = fk.set_error;
        info->offset = fk.set_offset;
    }
    return fk.set_ret;
}

esp_err_t net_mcast_caption_position(const net_mcast_caption_report_t *r)
{
    fk.pos_calls++;
    fk.pos = *r;
    return fk.pos_ret;
}

esp_err_t net_mcast_caption_live(const char *lang, const char *label, uint8_t kind, const char *speaker,
                                 const char *line1, const char *line2, uint32_t show_ms)
{
    fk.live_calls++;
    cp(fk.live_lang, sizeof fk.live_lang, lang);
    cp(fk.live_label, sizeof fk.live_label, label);
    fk.live_speaker_null = speaker == NULL;
    fk.live_line1_null = line1 == NULL;
    fk.live_line2_null = line2 == NULL;
    cp(fk.live_speaker, sizeof fk.live_speaker, speaker);
    cp(fk.live_line1, sizeof fk.live_line1, line1);
    cp(fk.live_line2, sizeof fk.live_line2, line2);
    fk.live_kind = kind;
    fk.live_show_ms = show_ms;
    return fk.live_ret;
}

/* ---- the tests ---- */

static const uint8_t LIST[64] = {'A', 'C', 'U', 1};

static void test_list_to_net_mcast(void)
{
    fk_reset();
    char msg[128] = "x";
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_list(true, 3, "English SDH", LIST, sizeof LIST, msg, sizeof msg));
    TEST_ASSERT_EQUAL(1, fk.set_calls);
    TEST_ASSERT_EQUAL(3, fk.set_session);
    TEST_ASSERT_EQUAL_STRING("English SDH", fk.set_label);
    TEST_ASSERT_EQUAL_PTR(LIST, fk.set_list);
    TEST_ASSERT_EQUAL(sizeof LIST, fk.set_len);
    TEST_ASSERT_FALSE(fk.set_info_null); /* the refusal's rule and byte come back in info */
}

static void test_list_refusals(void)
{
    char msg[128], want[128];
    /* a list net_mcast's np_caption_list_check() refuses: INVALID with the error's name and byte */
    fk_reset();
    fk.set_ret = ESP_ERR_INVALID_ARG;
    fk.set_error = NP_CAPTION_LIST_TIMES;
    fk.set_offset = 40;
    TEST_ASSERT_EQUAL(HUB_API_ERR_INVALID, hub_ctl_cc_list(true, 1, "Ελληνικά", LIST, sizeof LIST, msg, sizeof msg));
    snprintf(want, sizeof want, "caption list: %s at byte 40", np_caption_error_name(NP_CAPTION_LIST_TIMES));
    TEST_ASSERT_EQUAL_STRING(want, msg);
    TEST_ASSERT_EQUAL_STRING("caption list: times at byte 40", msg); /* control-api.md's error names */
    fk.set_error = NP_CAPTION_LIST_TRAILING;
    fk.set_offset = 1234;
    TEST_ASSERT_EQUAL(HUB_API_ERR_INVALID, hub_ctl_cc_list(true, 1, "x", LIST, sizeof LIST, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("caption list: trailing at byte 1234", msg);
    /* INVALID_ARG without a list error: the session */
    fk.set_error = 0;
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_ctl_cc_list(true, 9, "x", LIST, sizeof LIST, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("session: 1..8", msg);
    /* no memory: BUSY */
    fk.set_ret = ESP_ERR_NO_MEM;
    TEST_ASSERT_EQUAL(HUB_API_ERR_BUSY, hub_ctl_cc_list(true, 1, "x", LIST, sizeof LIST, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("No memory for this caption list.", msg);
    /* a net_mcast without captions */
    fk.set_ret = ESP_ERR_NOT_SUPPORTED;
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_list(true, 1, "x", LIST, sizeof LIST, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING(HUB_CTL_CC_OFF_TEXT, msg);
    TEST_ASSERT_EQUAL(5, fk.set_calls);
    /* msg may be NULL */
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_list(true, 1, "x", LIST, sizeof LIST, NULL, 0));
}

/* An audio description list (header kind 4; added 2026-10-29, contract/p4-ctl-captions-ad). */
static void test_ad_list_kind(void)
{
    uint8_t ad[64] = {'A', 'C', 'U', 1, 'e', 'l', 'l', HUB_API_CC_AD};
    char msg[128] = "";
    /* a build that cannot send AD: NOT_SUPPORTED with the text, nothing called */
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_kind_check(false, ad, sizeof ad, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("Captions: this hub's firmware does not send audio description lists (kind ad).", msg);
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_kind_check(false, ad, sizeof ad, NULL, 0));
    /* a build that can, and every other kind in either build */
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_kind_check(true, ad, sizeof ad, msg, sizeof msg));
    for (uint8_t k = HUB_API_CC_SUBTITLES; k <= HUB_API_CC_SDH; k++) {
        uint8_t l[64] = {'A', 'C', 'U', 1, 'e', 'l', 'l', k};
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_kind_check(false, l, sizeof l, msg, sizeof msg));
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_kind_check(true, l, sizeof l, msg, sizeof msg));
    }
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_kind_check(false, ad, 7, msg, sizeof msg)); /* no kind byte: net_mcast's */
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_kind_check(false, NULL, 0, msg, sizeof msg));
    /* hub_ctl_cc_list() with this build's net_proto */
    fk_reset();
    const hub_api_err_t e = hub_ctl_cc_list(true, 4, "Ελληνικά AD", ad, sizeof ad, msg, sizeof msg);
    if (HUB_CTL_CC_AD_BUILD) {
        TEST_ASSERT_EQUAL(HUB_API_OK, e);
        TEST_ASSERT_EQUAL(1, fk.set_calls);
        TEST_ASSERT_EQUAL(4, fk.set_session);
    } else {
        TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, e);
        TEST_ASSERT_EQUAL_STRING(HUB_CTL_CC_AD_OFF_TEXT, msg);
        TEST_ASSERT_EQUAL(0, fk.set_calls);
    }
    /* a build without captions answers its own text first */
    fk_reset();
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_list(false, 4, "x", ad, sizeof ad, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING(HUB_CTL_CC_OFF_TEXT, msg);
    TEST_ASSERT_EQUAL(0, fk.set_calls);
    /* the session's kind in status.captions */
    TEST_ASSERT_EQUAL_STRING("ad", hub_api_cc_kind_name(HUB_API_CC_AD));
}

static void test_end_session(void)
{
    fk_reset();
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_end(true, 5));
    TEST_ASSERT_EQUAL(1, fk.set_calls);
    TEST_ASSERT_EQUAL(5, fk.set_session);
    TEST_ASSERT_TRUE(fk.set_label_null);
    TEST_ASSERT_NULL(fk.set_list);
    TEST_ASSERT_EQUAL(0, fk.set_len); /* list NULL, len 0: the session ends (three SAP deletions) */
    fk.set_ret = ESP_ERR_INVALID_ARG;
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_ctl_cc_end(true, 0));
}

static hub_api_cc_req_t live_req(void)
{
    hub_api_cc_req_t rq;
    memset(&rq, 0, sizeof rq);
    rq.session = 2;
    cp(rq.line1, sizeof rq.line1, "Welcome to EcoFrames");
    cp(rq.speaker, sizeof rq.speaker, "Host");
    rq.cue_kind = 0;
    rq.show_ms = 8000;
    return rq;
}

static void test_live_cue(void)
{
    fk_reset();
    hub_api_cc_req_t rq = live_req();
    const char *field = "x";
    char msg[128];
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_live(true, "ell", "Ελληνικά", &rq, &field, msg, sizeof msg));
    TEST_ASSERT_NULL(field);
    TEST_ASSERT_EQUAL(1, fk.live_calls);
    TEST_ASSERT_EQUAL_STRING("ell", fk.live_lang);
    TEST_ASSERT_EQUAL_STRING("Ελληνικά", fk.live_label);
    TEST_ASSERT_EQUAL_STRING("Host", fk.live_speaker);
    TEST_ASSERT_EQUAL_STRING("Welcome to EcoFrames", fk.live_line1);
    TEST_ASSERT_TRUE(fk.live_line2_null); /* "" line 2: none */
    TEST_ASSERT_EQUAL(0, fk.live_kind);
    TEST_ASSERT_EQUAL_UINT32(8000, fk.live_show_ms);

    /* two lines, no speaker, kind music, until the next one */
    rq.speaker[0] = '\0';
    cp(rq.line2, sizeof rq.line2, "second line");
    rq.cue_kind = 2;
    rq.show_ms = 0;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_live(true, "eng", "English", &rq, NULL, NULL, 0));
    TEST_ASSERT_TRUE(fk.live_speaker_null);
    TEST_ASSERT_EQUAL_STRING("second line", fk.live_line2);
    TEST_ASSERT_EQUAL(2, fk.live_kind);
    TEST_ASSERT_EQUAL_UINT32(0, fk.live_show_ms);

    /* clear: line 1 NULL, no text */
    rq.clear = true;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_ctl_cc_live(true, "eng", "English", &rq, NULL, NULL, 0));
    TEST_ASSERT_TRUE(fk.live_line1_null);
    TEST_ASSERT_TRUE(fk.live_line2_null);
    TEST_ASSERT_TRUE(fk.live_speaker_null);
    TEST_ASSERT_EQUAL(3, fk.live_calls);
}

static void test_live_refusals(void)
{
    fk_reset();
    hub_api_cc_req_t rq = live_req();
    const char *field = NULL;
    char msg[128];
    fk.live_ret = ESP_ERR_NO_MEM; /* 4 cues wait for the sender task */
    TEST_ASSERT_EQUAL(HUB_API_ERR_BUSY, hub_ctl_cc_live(true, "ell", "x", &rq, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING(HUB_CTL_CC_LIVE_BUSY_TEXT, msg);
    fk.live_ret = ESP_ERR_INVALID_ARG;
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_ctl_cc_live(true, "ell", "x", &rq, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("line1", field);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_ctl_cc_live(true, "el", "x", &rq, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("lang", field);
    fk.live_ret = ESP_ERR_NOT_SUPPORTED;
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_live(true, "ell", "x", &rq, &field, msg, sizeof msg));
}

static hub_api_np_report_t report(uint8_t state, uint32_t film)
{
    hub_api_np_report_t r;
    memset(&r, 0, sizeof r);
    r.state = state;
    r.film = film;
    r.position_ms = 3725000;
    r.rate = HUB_API_CC_RATE_ONE;
    r.epoch = 12;
    r.usb_pos = 178800000ULL;
    r.reason = HUB_API_CC_SEEK;
    return r;
}

static void test_report_mapping(void)
{
    net_mcast_caption_report_t o;
    hub_api_np_report_t r = report(HUB_API_NP_PLAYING, 7);
    hub_ctl_cc_report_of(&r, &o);
    TEST_ASSERT_EQUAL(NP_CAPTION_PLAYING, o.state);
    TEST_ASSERT_EQUAL_UINT32(7, o.film);
    TEST_ASSERT_EQUAL_UINT32(3725000, o.position_ms); /* as reported: the sample at usb_pos */
    TEST_ASSERT_EQUAL_UINT32(65536, o.rate);
    TEST_ASSERT_EQUAL(NP_CAPTION_REASON_SEEK, o.reason);
    TEST_ASSERT_EQUAL_UINT32(12, o.epoch);
    TEST_ASSERT_TRUE(o.usb_pos == 178800000ULL);

    r = report(HUB_API_NP_BLACKOUT, 7); /* the film plays on under BLACKOUT */
    hub_ctl_cc_report_of(&r, &o);
    TEST_ASSERT_EQUAL(NP_CAPTION_PLAYING, o.state);

    r = report(HUB_API_NP_PAUSED, 7);
    r.rate = 0;
    hub_ctl_cc_report_of(&r, &o);
    TEST_ASSERT_EQUAL(NP_CAPTION_PAUSED, o.state);
    TEST_ASSERT_EQUAL_UINT32(7, o.film);
    TEST_ASSERT_EQUAL_UINT32(3725000, o.position_ms);
    TEST_ASSERT_EQUAL_UINT32(0, o.rate);

    static const uint8_t stopped[] = {HUB_API_NP_STOPPED, HUB_API_NP_HOLDING, HUB_API_NP_ARMED, HUB_API_NP_OFF};
    for (size_t i = 0; i < sizeof stopped; i++) {
        r = report(stopped[i], 7);
        hub_ctl_cc_report_of(&r, &o);
        TEST_ASSERT_EQUAL(NP_CAPTION_STOPPED, o.state);
        TEST_ASSERT_EQUAL_UINT32(0, o.film); /* stopped clears: net_mcast's film 0 */
        TEST_ASSERT_EQUAL_UINT32(0, o.position_ms);
        TEST_ASSERT_EQUAL_UINT32(0, o.rate);
        TEST_ASSERT_EQUAL(stopped[i] == HUB_API_NP_OFF ? NP_CAPTION_REASON_STOP : NP_CAPTION_REASON_SEEK, o.reason);
    }

    r = report(HUB_API_NP_PLAYING, 0); /* no cue list's film: net_mcast refuses film 0 while playing */
    hub_ctl_cc_report_of(&r, &o);
    TEST_ASSERT_EQUAL(NP_CAPTION_STOPPED, o.state);
    TEST_ASSERT_EQUAL_UINT32(0, o.film);

    r = report(HUB_API_NP_PLAYING, 7); /* no epoch: placed by arrival, no USB position */
    r.epoch = 0;
    hub_ctl_cc_report_of(&r, &o);
    TEST_ASSERT_EQUAL_UINT32(0, o.epoch);
    TEST_ASSERT_TRUE(o.usb_pos == 0);

    r = report(HUB_API_NP_PLAYING, 4000000000u); /* the largest numbers pass unchanged */
    r.rate = HUB_API_CC_RATE_MAX;
    r.usb_pos = HUB_API_CC_USB_POS_MAX;
    r.reason = HUB_API_CC_STOP;
    hub_ctl_cc_report_of(&r, &o);
    TEST_ASSERT_EQUAL_UINT32(4000000000u, o.film);
    TEST_ASSERT_EQUAL_UINT32(NP_CAPTION_RATE_MAX, o.rate);
    TEST_ASSERT_TRUE(o.usb_pos == HUB_API_CC_USB_POS_MAX);
    TEST_ASSERT_EQUAL(NP_CAPTION_REASON_STOP, o.reason);
}

static void test_position_call(void)
{
    fk_reset();
    hub_api_np_report_t r = report(HUB_API_NP_PLAYING, 7);
    TEST_ASSERT_EQUAL(ESP_OK, hub_ctl_cc_position(true, &r));
    TEST_ASSERT_EQUAL(1, fk.pos_calls);
    TEST_ASSERT_EQUAL_UINT32(7, fk.pos.film);
    TEST_ASSERT_EQUAL_UINT32(12, fk.pos.epoch);
    fk.pos_ret = ESP_ERR_INVALID_ARG;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, hub_ctl_cc_position(true, &r));
    TEST_ASSERT_EQUAL(2, fk.pos_calls);
}

static void test_off_build_calls_nothing(void)
{
    fk_reset();
    char msg[128];
    hub_api_cc_req_t rq = live_req();
    hub_api_np_report_t r = report(HUB_API_NP_PLAYING, 7);
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_list(false, 1, "x", LIST, sizeof LIST, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING(HUB_CTL_CC_OFF_TEXT, msg);
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_end(false, 1));
    TEST_ASSERT_EQUAL(HUB_API_ERR_NOT_SUPPORTED, hub_ctl_cc_live(false, "ell", "x", &rq, NULL, msg, sizeof msg));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, hub_ctl_cc_position(false, &r));
    TEST_ASSERT_EQUAL(0, fk.set_calls);
    TEST_ASSERT_EQUAL(0, fk.live_calls);
    TEST_ASSERT_EQUAL(0, fk.pos_calls);
}

static void sessions(hub_ctl_captions_t *c)
{
    memset(c, 0, sizeof *c);
    c->session[0] = (hub_ctl_cc_session_t){.used = true, .kind = HUB_API_CC_SUBTITLES, .film = 7};
    c->session[1] = (hub_ctl_cc_session_t){.used = true, .kind = HUB_API_CC_SDH, .film = 7};
    c->session[2] = (hub_ctl_cc_session_t){.used = true, .kind = HUB_API_CC_LIVE};
    c->have_timeline = true;
    c->timeline.film = 7;
    memset(&c->net, 0xa5, sizeof c->net);
}

static void test_status_from_stats(void)
{
    static net_mcast_stats_t st; /* about 1 KB */
    memset(&st, 0, sizeof st);
    hub_ctl_captions_t c;

    /* captions build, net_mcast sends: session 1 announced with its list, session 2 not yet; net_mcast opened the
     * live language in its first free session, 4 */
    st.cc_on = true;
    st.running = true;
    st.cc_sessions = 0x01 | 0x08;
    st.cc_lists = 0x01;
    st.cc_list_bytes = 85320;
    st.cc_pieces = 870;
    st.cc_timelines = 31;
    st.cc_live = 3;
    st.cc_push = 12;
    st.cc_send_errors = 1;
    st.cc_report = true;
    st.cc_approx = true;
    st.cc_state = 1;
    st.cc_film = 7;
    st.cc_position_ms = 3725000;
    sessions(&c);
    hub_ctl_cc_air(true, &st, &c);
    TEST_ASSERT_TRUE(c.accepts);
    TEST_ASSERT_EQUAL(HUB_CTL_CC_AD_BUILD, c.kind_ad); /* info.captions.kinds has "ad" with net_proto's AD */
    TEST_ASSERT_TRUE(c.on_air);
    TEST_ASSERT_EQUAL(1, c.session[0].air);
    TEST_ASSERT_EQUAL_STRING("on_air", hub_api_cc_air_name(c.session[0].air));
    TEST_ASSERT_EQUAL(0, c.session[1].air);
    TEST_ASSERT_EQUAL(1, c.session[2].air); /* a live session: net_mcast's live-only session 4 */
    TEST_ASSERT_EQUAL(0, c.session[3].air); /* unused */
    TEST_ASSERT_TRUE(c.timeline.approx);    /* net_mcast placed the report by its arrival */
    TEST_ASSERT_EQUAL_HEX8(0x09, c.net.sessions);
    TEST_ASSERT_EQUAL_HEX8(0x01, c.net.lists);
    TEST_ASSERT_EQUAL_UINT32(85320, c.net.list_bytes);
    TEST_ASSERT_EQUAL_UINT32(870, c.net.pieces);
    TEST_ASSERT_EQUAL_UINT32(31, c.net.timelines);
    TEST_ASSERT_EQUAL_UINT32(3, c.net.live);
    TEST_ASSERT_EQUAL_UINT32(12, c.net.push);
    TEST_ASSERT_EQUAL_UINT32(1, c.net.send_errors);
    TEST_ASSERT_TRUE(c.net.report);
    TEST_ASSERT_TRUE(c.net.report_approx);
    TEST_ASSERT_FALSE(c.net.report_stale);
    TEST_ASSERT_EQUAL(1, c.net.report_state);
    TEST_ASSERT_EQUAL_UINT32(7, c.net.report_film);
    TEST_ASSERT_EQUAL_UINT32(3725000, c.net.report_position_ms);

    /* the live session ended on net_mcast's side (10 minutes without a cue): waiting */
    st.cc_sessions = 0x01;
    sessions(&c);
    hub_ctl_cc_air(true, &st, &c);
    TEST_ASSERT_EQUAL(1, c.session[0].air);
    TEST_ASSERT_EQUAL(0, c.session[2].air);

    /* a live session at its own number: on air */
    st.cc_sessions = 0x05;
    sessions(&c);
    hub_ctl_cc_air(true, &st, &c);
    TEST_ASSERT_EQUAL(1, c.session[2].air);

    /* the phone streams do not run: nothing on air, the counters still shown */
    st.running = false;
    sessions(&c);
    hub_ctl_cc_air(true, &st, &c);
    TEST_ASSERT_TRUE(c.accepts);
    TEST_ASSERT_FALSE(c.on_air);
    for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
        TEST_ASSERT_EQUAL(0, c.session[i].air);
    }
    TEST_ASSERT_EQUAL_UINT32(870, c.net.pieces);

    /* no timeline held: approx untouched */
    st.running = true;
    sessions(&c);
    c.have_timeline = false;
    hub_ctl_cc_air(true, &st, &c);
    TEST_ASSERT_FALSE(c.timeline.approx);
}

static void test_status_off_build(void)
{
    static net_mcast_stats_t st;
    memset(&st, 0, sizeof st); /* a build without captions: every cc_* 0 */
    st.running = true;
    hub_ctl_captions_t c;
    sessions(&c);
    c.kind_ad = true;
    hub_ctl_cc_air(false, &st, &c);
    TEST_ASSERT_FALSE(c.accepts);
    TEST_ASSERT_FALSE(c.kind_ad);
    TEST_ASSERT_FALSE(c.on_air);
    for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
        TEST_ASSERT_EQUAL(0, c.session[i].air);
    }
    TEST_ASSERT_EQUAL_HEX8(0, c.net.sessions);
    TEST_ASSERT_EQUAL_UINT32(0, c.net.pieces);
    TEST_ASSERT_FALSE(c.net.report);
    TEST_ASSERT_FALSE(c.timeline.approx);
}

void run_hub_ctl_stereo_tests(void); /* test_hub_ctl_stereo.c: stereo, roles, the plan as profile keys (2026-11-02) */

void run_hub_ctl_tests(void)
{
    RUN_TEST(test_list_to_net_mcast);
    RUN_TEST(test_list_refusals);
    RUN_TEST(test_ad_list_kind);
    RUN_TEST(test_end_session);
    RUN_TEST(test_live_cue);
    RUN_TEST(test_live_refusals);
    RUN_TEST(test_report_mapping);
    RUN_TEST(test_position_call);
    RUN_TEST(test_off_build_calls_nothing);
    RUN_TEST(test_status_from_stats);
    RUN_TEST(test_status_off_build);
    run_hub_ctl_stereo_tests();
}
