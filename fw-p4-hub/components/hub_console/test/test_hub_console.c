/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_console's pure part: the JSON writer, request lines, and the answers of
 * console_api with a fake hub (fields into hub_api_req_t, answers from the result, info, status,
 * profiles, journal), with a fake of the interface before `act`, and the log answers over
 * hub_logtap's host build (in one buffer, and in pieces to a sink).
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console_api.h"
#include "console_req.h"
#include "json_w.h"
#include "logtap_core.h"
#include "show_profile.h"
#include "unity.h"

/* ------------------------------------------------------------------------- */
/* A minimal JSON validator (RFC 8259 grammar, no semantic checks)            */
/* ------------------------------------------------------------------------- */

static const char *jv_value(const char *p, int depth);

static const char *jv_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    return p;
}

static const char *jv_string(const char *p)
{
    if (*p++ != '"') {
        return NULL;
    }
    while (*p != '"') {
        if ((unsigned char)*p < 0x20) {
            return NULL;
        }
        if (*p == '\\') {
            p++;
            if (*p == 'u') {
                for (int i = 1; i <= 4; i++) {
                    if (!strchr("0123456789abcdefABCDEF", p[i]) || p[i] == '\0') {
                        return NULL;
                    }
                }
                p += 4;
            } else if (!strchr("\"\\/bfnrt", *p) || *p == '\0') {
                return NULL;
            }
        }
        p++;
    }
    return p + 1;
}

static const char *jv_number(const char *p)
{
    if (*p == '-') {
        p++;
    }
    if (*p == '0') {
        p++;
    } else if (*p >= '1' && *p <= '9') {
        while (*p >= '0' && *p <= '9') {
            p++;
        }
    } else {
        return NULL;
    }
    if (*p == '.') {
        p++;
        if (!(*p >= '0' && *p <= '9')) {
            return NULL;
        }
        while (*p >= '0' && *p <= '9') {
            p++;
        }
    }
    return p;
}

static const char *jv_value(const char *p, int depth)
{
    if (depth > 32) {
        return NULL;
    }
    p = jv_ws(p);
    if (*p == '{' || *p == '[') {
        const char close = *p == '{' ? '}' : ']';
        const bool obj = *p == '{';
        p = jv_ws(p + 1);
        if (*p == close) {
            return p + 1;
        }
        for (;;) {
            if (obj) {
                p = jv_string(jv_ws(p));
                if (p == NULL) {
                    return NULL;
                }
                p = jv_ws(p);
                if (*p++ != ':') {
                    return NULL;
                }
            }
            p = jv_value(p, depth + 1);
            if (p == NULL) {
                return NULL;
            }
            p = jv_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == close) {
                return p + 1;
            }
            return NULL;
        }
    }
    if (*p == '"') {
        return jv_string(p);
    }
    if (strncmp(p, "true", 4) == 0) {
        return p + 4;
    }
    if (strncmp(p, "false", 5) == 0) {
        return p + 5;
    }
    if (strncmp(p, "null", 4) == 0) {
        return p + 4;
    }
    return jv_number(p);
}

static bool valid_json(const char *s)
{
    const char *end = jv_value(s, 0);
    return end != NULL && *jv_ws(end) == '\0';
}

/* ------------------------------------------------------------------------- */
/* json_w                                                                     */
/* ------------------------------------------------------------------------- */

static void test_json_nesting_and_commas(void)
{
    char buf[256];
    json_w_t w;
    json_w_init(&w, buf, sizeof buf);
    json_w_obj_begin(&w);
    json_w_kint(&w, "a", 1);
    json_w_key(&w, "b");
    json_w_arr_begin(&w);
    json_w_int(&w, -2);
    json_w_bool(&w, true);
    json_w_null(&w);
    json_w_obj_begin(&w);
    json_w_obj_end(&w);
    json_w_arr_begin(&w);
    json_w_arr_end(&w);
    json_w_arr_end(&w);
    json_w_kstr(&w, "c", "x");
    json_w_obj_end(&w);
    TEST_ASSERT_TRUE(json_w_ok(&w));
    TEST_ASSERT_EQUAL_STRING("{\"a\":1,\"b\":[-2,true,null,{},[]],\"c\":\"x\"}", buf);
    TEST_ASSERT_TRUE(valid_json(buf));
}

static void test_json_escapes(void)
{
    char buf[128];
    json_w_t w;
    json_w_init(&w, buf, sizeof buf);
    json_w_str(&w, "q\"b\\n\n\r\t\x01\x7f \xce\x95\xce\xbb");
    TEST_ASSERT_TRUE(json_w_ok(&w));
    TEST_ASSERT_EQUAL_STRING("\"q\\\"b\\\\n\\n\\r\\t\\u0001\\u007f \xce\x95\xce\xbb\"", buf);
    TEST_ASSERT_TRUE(valid_json(buf));
}

static void test_json_numbers(void)
{
    char buf[256];
    json_w_t w;
    json_w_init(&w, buf, sizeof buf);
    json_w_arr_begin(&w);
    json_w_fixed(&w, -20.14, 1);
    json_w_fixed(&w, -0.04, 1);
    json_w_fixed(&w, 48000.0416, 3);
    json_w_fixed(&w, 8.0, 3);
    json_w_fixed(&w, -120.0, 1);
    json_w_fixed(&w, 0.06, 1);
    json_w_fixed(&w, NAN, 1);
    json_w_fixed(&w, -INFINITY, 1);
    json_w_int(&w, INT64_MIN);
    json_w_int(&w, 4294967295LL);
    json_w_arr_end(&w);
    TEST_ASSERT_TRUE(json_w_ok(&w));
    TEST_ASSERT_EQUAL_STRING(
        "[-20.1,0.0,48000.042,8.000,-120.0,0.1,null,null,-9223372036854775808,4294967295]", buf);
    TEST_ASSERT_TRUE(valid_json(buf));
}

static void test_json_overflow(void)
{
    char buf[8];
    json_w_t w;
    json_w_init(&w, buf, sizeof buf);
    json_w_obj_begin(&w);
    json_w_kstr(&w, "long", "0123456789");
    json_w_obj_end(&w);
    TEST_ASSERT_FALSE(json_w_ok(&w));
    TEST_ASSERT_TRUE(strlen(buf) < sizeof buf);

    json_w_init(&w, buf, sizeof buf);
    json_w_obj_begin(&w);
    TEST_ASSERT_FALSE(json_w_ok(&w)); /* not closed */
}

/* ------------------------------------------------------------------------- */
/* console_req                                                                */
/* ------------------------------------------------------------------------- */

static void test_req_get_with_query(void)
{
    char line[] = "GET /api/v1/log?n=5&x=a%20b+c\r";
    console_req_t r;
    TEST_ASSERT_NULL(console_req_parse(line, &r));
    TEST_ASSERT_EQUAL(CONSOLE_GET, r.method);
    TEST_ASSERT_EQUAL_STRING("/api/v1/log", r.path);
    TEST_ASSERT_EQUAL(2, r.n_query);
    TEST_ASSERT_EQUAL_STRING("5", console_req_field(r.query, r.n_query, "n"));
    TEST_ASSERT_EQUAL_STRING("a b c", console_req_field(r.query, r.n_query, "x"));
    TEST_ASSERT_EQUAL(0, r.n_form);
}

static void test_req_post_with_body(void)
{
    char line[] = "POST /api/v1/action/profile_save name=a.ini&text=%5Bshow%5D%0Aname+%3D+X%0A&flag&ch=1&ch=2";
    console_req_t r;
    TEST_ASSERT_NULL(console_req_parse(line, &r));
    TEST_ASSERT_EQUAL(CONSOLE_POST, r.method);
    TEST_ASSERT_EQUAL_STRING("/api/v1/action/profile_save", r.path);
    TEST_ASSERT_EQUAL_STRING("a.ini", console_req_field(r.form, r.n_form, "name"));
    TEST_ASSERT_EQUAL_STRING("[show]\nname = X\n", console_req_field(r.form, r.n_form, "text"));
    TEST_ASSERT_EQUAL_STRING("", console_req_field(r.form, r.n_form, "flag"));
    TEST_ASSERT_EQUAL_STRING("2", console_req_field(r.form, r.n_form, "ch")); /* the last one wins */
    TEST_ASSERT_NULL(console_req_field(r.form, r.n_form, "missing"));
}

static void test_req_bad_lines(void)
{
    const char *bad[] = {"GET", "PUT /api/v1/info", "GET api/v1/info", "POST /x a=%4", "POST /x a=%00",
                         "GET /a%zz", "GET /x?a=1&b=2&c=3&d=4&e=5&f=6&g=7&h=8&i=9&j=10&k=11&l=12&m=13&n=14&o=15&p=16&q=17"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char line[160];
        snprintf(line, sizeof line, "%s", bad[i]);
        console_req_t r;
        TEST_ASSERT_NOT_NULL_MESSAGE(console_req_parse(line, &r), bad[i]);
    }

    /* the form takes CONSOLE_REQ_MAX_FORM fields (32 since 2026-10-02: now_playing has 16), not one more */
    char line[512];
    for (int extra = 0; extra <= 1; extra++) {
        int n = snprintf(line, sizeof line, "POST /x f0=0");
        for (int k = 1; k < CONSOLE_REQ_MAX_FORM + extra; k++) {
            n += snprintf(line + n, sizeof line - (size_t)n, "&f%d=%d", k, k);
        }
        console_req_t r;
        const char *err = console_req_parse(line, &r);
        if (extra == 0) {
            TEST_ASSERT_NULL(err);
            TEST_ASSERT_EQUAL(CONSOLE_REQ_MAX_FORM, r.n_form);
        } else {
            TEST_ASSERT_EQUAL_STRING("Too many fields.", err);
        }
    }
}

static void test_req_int(void)
{
    int v = 7;
    TEST_ASSERT_TRUE(console_req_int("-1", &v));
    TEST_ASSERT_EQUAL(-1, v);
    TEST_ASSERT_TRUE(console_req_int("100", &v));
    TEST_ASSERT_EQUAL(100, v);
    TEST_ASSERT_FALSE(console_req_int("", &v));
    TEST_ASSERT_FALSE(console_req_int("-", &v));
    TEST_ASSERT_FALSE(console_req_int("1x", &v));
    TEST_ASSERT_FALSE(console_req_int(" 1", &v));
    TEST_ASSERT_FALSE(console_req_int("1234567890", &v));
    TEST_ASSERT_FALSE(console_req_int(NULL, &v));
}

/* ------------------------------------------------------------------------- */
/* console_api with a fake hub_ctl_do()                                       */
/* ------------------------------------------------------------------------- */

static struct {
    console_snapshot_t snap;  /* what the fake reports */
    console_result_t result;  /* what the next action answers (err, texts, extras) */
    hub_api_req_t rq;         /* the last request act() got */
    char who[96];             /* ... and who asked (hub_api_who_text) */
    int calls;
    char journal[256];        /* console_api's own journal line */
    int journals;
    /* the card */
    hub_api_err_t list_err;
    int n_files;
    hub_storage_profile_info_t files[CONSOLE_PROFILES_MAX + 2];
    hub_api_err_t read_err;
    const char *read_text;
    /* now_playing: the report act() got (rq->np points into the caller's scratch) */
    bool have_np;
    hub_api_np_report_t np;
    /* GET /api/v1/laptop-input (ADR-0023): what hub_ctl_get_laptop_key() answers */
    hub_api_err_t key_err;
    hub_api_laptop_key_t key;
    int key_reads;
    /* hub_address's fields as act() got them (rq's pointers die with the request): "<absent>" marks NULL */
    char addr_field[6][48];
    /* a caption action's fields as act() got them (rq->cc points into the caller's scratch; data copied) */
    bool have_cc;
    hub_api_cc_req_t cc;
    uint8_t cc_data[HUB_API_CC_CHUNK_MAX];
} fake;

static int snapshots; /* fake_snapshot() calls (the answer cache's tests) */

static void fake_snapshot(console_snapshot_t *out)
{
    /* the snapshot's part only, as console_hub.c: not the answers' scratch */
    memcpy(out, &fake.snap, offsetof(console_snapshot_t, files));
    snapshots++;
}

static hub_api_err_t fake_act(const hub_api_who_t *who, const hub_api_req_t *rq, console_result_t *res)
{
    fake.rq = *rq;
    fake.have_np = rq->np != NULL;
    if (rq->np != NULL) {
        fake.np = *rq->np;
    }
    fake.have_cc = rq->cc != NULL;
    if (rq->cc != NULL) {
        fake.cc = *rq->cc;
        if (rq->cc->data != NULL) {
            TEST_ASSERT_TRUE(rq->cc->data_len <= sizeof fake.cc_data);
            memcpy(fake.cc_data, rq->cc->data, rq->cc->data_len);
        }
    }
    if (rq->cmd == HUB_API_CMD_HUB_ADDRESS) {
        const char *const f[6] = {rq->address, rq->netmask, rq->gateway, rq->dhcp, rq->dhcp_wait, rq->clear};
        for (int i = 0; i < 6; i++) {
            snprintf(fake.addr_field[i], sizeof fake.addr_field[i], "%s", f[i] != NULL ? f[i] : "<absent>");
        }
    }
    hub_api_who_text(who, fake.who, sizeof fake.who);
    fake.calls++;
    *res = fake.result;
    return res->err;
}

static hub_api_err_t fake_list(hub_storage_profile_info_t *out, int max, int *total)
{
    *total = fake.n_files;
    for (int i = 0; i < fake.n_files && i < max; i++) {
        out[i] = fake.files[i];
    }
    return fake.list_err;
}

static hub_api_err_t fake_read(const char *name, char *buf, size_t cap, size_t *len)
{
    snprintf(fake.who, sizeof fake.who, "read %s", name);
    *len = 0;
    if (fake.read_err != HUB_API_OK) {
        return fake.read_err;
    }
    *len = strlen(fake.read_text);
    TEST_ASSERT_TRUE(cap > *len);
    memcpy(buf, fake.read_text, *len + 1);
    return HUB_API_OK;
}

static hub_api_err_t fake_key(const hub_api_who_t *who, hub_api_laptop_key_t *out)
{
    hub_api_who_text(who, fake.who, sizeof fake.who);
    fake.key_reads++;
    *out = fake.key;
    if (fake.key_err != HUB_API_OK) {
        memset(out, 0, sizeof *out);
    }
    return fake.key_err;
}

static void f_journal(const char *line)
{
    snprintf(fake.journal, sizeof fake.journal, "%s", line);
    fake.journals++;
}

static const console_hub_t FAKE = {
    .snapshot = fake_snapshot,
    .journal = f_journal,
    .act = fake_act,
    .profile_list = fake_list,
    .profile_read = fake_read,
    .laptop_key = fake_key,
};

static void fake_reset(hub_api_state_t st, uint8_t channels)
{
    memset(&fake, 0, sizeof fake);
    console_snapshot_t *s = &fake.snap;
    s->firmware = "0.1.0-test";
    s->usb_card = channels == 8 ? "Inclusia Hub 8ch" : "Inclusia Hub 4ch";
    s->usb_channels = channels;
    s->has_monitor_out = true;
    s->has_multicast = true;
    s->uptime_ms = 123456;
    s->state = st;
    s->on_air = st == HUB_API_ON_AIR;
    show_profile_default_ch(&s->profile, "Cinema", channels);
    hub_api_profile_routes(&s->profile, channels, s->route);
    s->profile_source = "default";
    snprintf(s->source, sizeof s->source, "profile.ini");
    if (st == HUB_API_SHOW) {
        s->profile.mode = SHOW_MODE_SHOW;
    }
    s->usb_mounted = true;
    s->usb_state = CONSOLE_USB_STREAMING;
    s->fifo_us = 8000;
    s->fb_millihz = 48000041;
    for (int i = 0; i < ROUTER_MAX_IN_CH; i++) {
        s->in[i] = (console_meter_t){-20.12f, -9.3f, -6.0f, 0, false, false};
    }
    for (int i = 0; i < ROUTER_OUTPUTS; i++) {
        s->out[i] = (console_meter_t){-21.0f, -10.0f, -7.0f, 1, false, false};
    }
    s->check_running = true;
    s->check_windows = 64;
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        console_tx_t *t = &s->tx[i];
        t->state = "ready";
        t->link_up = true;
        t->have_info = true;
        snprintf(t->info.fw_version, sizeof t->info.fw_version, "0.1.0");
        t->info.board_role = (uint8_t)i;
        t->info.chip_rev_minor = 1;
        t->have_status = true;
        t->status.input_state = LINK_IN_LOCKED;
        t->status.slot_count = 2;
        t->status.slot[0].state = LINK_SLOT_ON_AIR;
        t->status.slot[1].state = LINK_SLOT_ON_AIR;
        t->status.ring_level_us = 20000;
        t->status.drift_mppm = 12300;
        snprintf(t->last_event, sizeof t->last_event, "INFO: slot 1 on air");
    }
    s->mcast.ip_ok = true;
    s->mcast.ip = 0xC0A8320Au;
    s->monitor = (console_monitor_t){true, -1, 1, false, 70};
}

static void fake_answers(hub_api_err_t e, const char *message)
{
    memset(&fake.result, 0, sizeof fake.result);
    fake.result.err = e;
    snprintf(fake.result.message, sizeof fake.result.message, "%s", message != NULL ? message : "");
}

static char answer[20480];
static console_snapshot_t scratch;

/* Send one request line from `who`; returns the status and leaves the whole answer line in `answer`. */
static int ask_as(const console_hub_t *hub, const hub_api_who_t *who, const char *req)
{
    static char line[26000];
    snprintf(line, sizeof line, "%s", req);
    const int st = console_api_answer_as(hub, who, &scratch, line, answer, sizeof answer);
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    char head[32];
    snprintf(head, sizeof head, "{\"status\":%d,\"body\":", st);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, strncmp(answer, head, strlen(head)), answer);
    return st;
}

static int ask(const char *req)
{
    return ask_as(&FAKE, &CONSOLE_WHO_CABLE, req);
}

static void has(const char *needle)
{
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(answer, needle), answer);
}

static void test_api_info(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    fake.snap.pin_set = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"api\":1,\"firmware\":\"0.1.0-test\",\"simulated\":false,\"needs_pin\":false,\"pin_set\":true");
    has("\"usb_channels\":4,\"usb_card\":\"Inclusia Hub 4ch\"");
    /* after features, in control-api.md's order; a hub that reports no port, venue, LAN or direct-copies
     * setting (a fake of before these fields) reads as a single-card show build with the defaults */
    has("\"routing_check\":true,\"events\":false,\"profiles\":true,\"log\":false},"
        "\"usb_port\":\"USB-A port 1\",\"usb_card_decided\":true,"
        "\"venue\":{\"wifi_name\":\"Cinema Wi-Fi\",\"name\":\"EcoFrames\",\"url\":\"http://ecoframes.gr\","
        "\"source\":{\"wifi_name\":\"default\",\"name\":\"default\",\"url\":\"default\"},"
        "\"line\":{\"wifi_name\":0,\"name\":0,\"url\":0}},\"lan_open\":false,"
        "\"direct\":{\"on\":false,\"max_copies\":250,\"frames\":1,"
        "\"source\":{\"on\":\"default\",\"max_copies\":\"default\",\"frames\":\"default\"},"
        "\"line\":{\"on\":0,\"max_copies\":0,\"frames\":0}}}}");
}

static void test_api_direct_and_card(void)
{
    /* ADR-0014: the setting from control.ini (one value refused), phones listening and a full cap, and a
     * card that failed a write this boot */
    fake_reset(HUB_API_ON_AIR, 4);
    console_snapshot_t *s = &fake.snap;
    s->direct_setting = (hub_api_direct_setting_t){
        .on = true, .max_copies = 20, .frames = 1, .src = {1, 1, 2}, .line = {21, 22, 23}};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has(",\"lan_open\":false,\"direct\":{\"on\":true,\"max_copies\":20,\"frames\":1,"
        "\"source\":{\"on\":\"control.ini\",\"max_copies\":\"control.ini\",\"frames\":\"invalid\"},"
        "\"line\":{\"on\":21,\"max_copies\":22,\"frames\":23}}}}");
    s->direct = (hub_api_direct_t){.on = true,
                                   .port = 5000,
                                   .copies = 20,
                                   .peak = 20,
                                   .cap = 20,
                                   .full = true,
                                   .per_broadcast = {7, 9, 4, 0},
                                   .accepted = 4294967295u,
                                   .refused = 12,
                                   .refused_full = 9,
                                   .expired = 3,
                                   .send_errors = 1};
    s->microsd_mounted = true;
    s->microsd_read_only = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"volume\":70},\"direct\":{\"on\":true,\"port\":5000,\"copies\":20,\"peak\":20,\"cap\":20,\"full\":true,"
        "\"per_broadcast\":[7,9,4,0],\"accepted\":4294967295,\"refused\":12,\"refused_full\":9,\"expired\":3,"
        "\"send_errors\":1},\"microsd\":{\"mounted\":true,\"read_only\":true},\"presentation\":");

    /* read_only is never true without a card; the LAN caller reads the same */
    s->microsd_mounted = false;
    const hub_api_who_t lan = {.from = HUB_API_FROM_LAN, .client = "op-app/0.3", .addr = "192.168.50.20"};
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE, &lan, "GET /api/v1/status"));
    has(",\"microsd\":{\"mounted\":false,\"read_only\":false},\"presentation\":");
}

static void test_api_presentation(void)
{
    /* ADR-0015: the live profile's T at the end of status.profile, what the hub holds and announces in
     * status.presentation, and a profile change that moves T names "sync" */
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"double_send\":true},\"presentation_ms\":0},\"profile_source\":");
    has(",\"presentation\":{\"presentation_ms\":0,\"announced_ms\":0}}}");

    fake.snap.profile.presentation_ms = 500;
    fake.snap.presentation = (hub_api_presentation_t){.presentation_ms = 500, .announced_ms = 440};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"double_send\":true},\"presentation_ms\":500},\"profile_source\":");
    has(",\"microsd\":{\"mounted\":false,\"read_only\":false},"
        "\"presentation\":{\"presentation_ms\":500,\"announced_ms\":440}}}");

    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "On air: confirm first.");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text, "%s", HUB_API_SYNC_CONFIRM_TEXT);
    fake.result.impact = HUB_API_IMPACT_MCAST | HUB_API_IMPACT_SYNC;
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/profile_apply name=cinema.ini"));
    has("\"confirm_text\":\"" HUB_API_SYNC_CONFIRM_TEXT "\",\"impact\":[\"mcast\",\"sync\"]");
    fake_answers(HUB_API_OK, NULL);
    fake.result.impact = HUB_API_IMPACT_HEARD;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    /* phone: ADR-0019, encode: ADR-0025 */
    has("\"impact\":[\"audio\",\"bcast\",\"all\",\"mcast\",\"sync\",\"phone\",\"encode\"]");
}

/* ADR-0017: the Show Player's report through hub_ctl, and status.now_playing */
static void test_api_now_playing_report(void)
{
    fake_reset(HUB_API_SHOW, 4);
    fake_answers(HUB_API_OK, NULL);
    fake.result.now_playing_changed = true;
    /* every field of control-api.md's table, Greek UTF-8, and one the hub does not know (ignored) */
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/now_playing state=playing&running=0&show=EcoFrames+2026"
                               "&item_id=opening&title=%CE%9F+%CE%B4%CF%81%CF%8C%CE%BC%CE%BF%CF%82&item=1&items=5"
                               "&position_ms=125420&duration_ms=5520000&out_ms=0&fps=23.976&countdown_ms=0"
                               "&next_title=Salt&next_at=21:00&alarm=Dropped+frames"
                               "&clock=2026-10-03T20:02:05.250&future_field=x"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true}}", answer);
    TEST_ASSERT_EQUAL(1, fake.calls);
    TEST_ASSERT_EQUAL(HUB_API_CMD_NOW_PLAYING, fake.rq.cmd);
    TEST_ASSERT_TRUE(fake.have_np);
    TEST_ASSERT_EQUAL(HUB_API_NP_PLAYING, fake.np.state);
    TEST_ASSERT_TRUE(fake.np.running);
    TEST_ASSERT_EQUAL_STRING("EcoFrames 2026", fake.np.show);
    TEST_ASSERT_EQUAL_STRING("opening", fake.np.item_id);
    TEST_ASSERT_EQUAL_STRING("\xce\x9f \xce\xb4\xcf\x81\xcf\x8c\xce\xbc\xce\xbf\xcf\x82", fake.np.title);
    TEST_ASSERT_EQUAL(1, fake.np.item);
    TEST_ASSERT_EQUAL(5, fake.np.items);
    TEST_ASSERT_EQUAL(125420, fake.np.position_ms);
    TEST_ASSERT_EQUAL(5520000, fake.np.duration_ms);
    TEST_ASSERT_EQUAL(23976, fake.np.fps_milli);
    TEST_ASSERT_EQUAL_STRING("21:00", fake.np.next_at);
    TEST_ASSERT_EQUAL_STRING("Dropped frames", fake.np.alarm);
    TEST_ASSERT_EQUAL_STRING("2026-10-03T20:02:05.250", fake.np.clock);
    TEST_ASSERT_EQUAL_STRING("cable hubctl", fake.who);
    TEST_ASSERT_EQUAL(0, fake.journals); /* hub_ctl writes the as-run record, console_api nothing */

    /* a newer player with more fields than the 16 of the table still fits the form */
    char req[1024];
    int n = snprintf(req, sizeof req, "POST /api/v1/action/now_playing state=holding");
    for (int i = 0; i < CONSOLE_REQ_MAX_FORM - 1; i++) {
        n += snprintf(req + n, sizeof req - (size_t)n, "&extra%d=%d", i, i);
    }
    TEST_ASSERT_EQUAL(200, ask(req));
    TEST_ASSERT_EQUAL(HUB_API_NP_HOLDING, fake.np.state);

    /* the rule of a field: BAD_ARG with the field and hub_api's message; never reaches hub_ctl, no journal */
    const char *bad[][3] = {
        {"POST /api/v1/action/now_playing", "state", "state: playing, paused, stopped, holding, blackout, armed or off"},
        {"POST /api/v1/action/now_playing state=rolling", "state", NULL},
        {"POST /api/v1/action/now_playing state=playing&position_ms=86400001", "position_ms", "position_ms: 0..86400000"},
        {"POST /api/v1/action/now_playing state=playing&item=6&items=5", "item", "item: 0..items"},
        {"POST /api/v1/action/now_playing state=playing&next_at=24:00", "next_at", "next_at: HH:MM or HH:MM:SS"},
        {"POST /api/v1/action/now_playing state=playing&item_id=a+b", "item_id", NULL},
        {"POST /api/v1/action/now_playing state=playing&title=%C3%28", "title", "title: UTF-8 text"},
        {"POST /api/v1/action/now_playing state=blackout&running=2", "running", NULL},
    };
    const int calls = fake.calls;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_EQUAL_MESSAGE(400, ask(bad[i][0]), bad[i][0]);
        has("\"error\":\"BAD_ARG\"");
        char want[160];
        snprintf(want, sizeof want, "\"field\":\"%s\"}", bad[i][1]);
        has(want);
        if (bad[i][2] != NULL) {
            snprintf(want, sizeof want, "\"message\":\"%s\"", bad[i][2]);
            has(want);
        }
    }
    TEST_ASSERT_EQUAL(calls, fake.calls);
    TEST_ASSERT_EQUAL(0, fake.journals);

    /* more than 2 a second from one sender: BUSY with retry_after_ms */
    fake_answers(HUB_API_ERR_BUSY, HUB_API_NP_BUSY_TEXT);
    fake.result.retry_after_ms = 350;
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/now_playing state=playing"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":503,\"body\":{\"ok\":false,\"error\":\"BUSY\",\"message\":"
                             "\"" HUB_API_NP_BUSY_TEXT "\",\"retry_after_ms\":350}}",
                             answer);
    /* ... only now_playing's BUSY carries it */
    fake_answers(HUB_API_ERR_BUSY, "Another request waits for a tap on the hub.");
    fake.result.retry_after_ms = 350;
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/start"));
    TEST_ASSERT_NULL(strstr(answer, "retry_after_ms"));
    TEST_ASSERT_EQUAL(0, fake.journals);
}

static void test_api_now_playing_status(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "now_playing")); /* absent until a report */

    hub_api_np_view_t *v = &fake.snap.np;
    fake.snap.now_playing = true;
    snprintf(v->origin, sizeof v->origin, "lan 192.168.50.20 show-player/0.9");
    v->age_ms = 420;
    v->r.state = HUB_API_NP_PLAYING;
    v->r.running = true;
    snprintf(v->r.show, sizeof v->r.show, "EcoFrames 2026, day 1, main hall");
    snprintf(v->r.item_id, sizeof v->r.item_id, "opening");
    snprintf(v->r.title, sizeof v->r.title, "\xce\x9f \"water\"");
    v->r.item = 1;
    v->r.items = 5;
    v->r.position_ms = 125420;
    v->r.duration_ms = 5520000;
    v->remaining_known = true;
    v->remaining_ms = 5394580;
    v->r.fps_milli = 25000;
    snprintf(v->r.next_title, sizeof v->r.next_title, "Salt");
    snprintf(v->r.next_at, sizeof v->r.next_at, "21:00");
    snprintf(v->r.clock, sizeof v->r.clock, "2026-10-03T20:02:05.250");
    v->reports = 1234;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"presentation\":{\"presentation_ms\":0,\"announced_ms\":0},\"now_playing\":{"
        "\"origin\":\"lan 192.168.50.20 show-player/0.9\",\"other_origin\":null,\"age_ms\":420,\"stale\":false,"
        "\"show\":\"EcoFrames 2026, day 1, main hall\","
        "\"item\":{\"id\":\"opening\",\"title\":\"\xce\x9f \\\"water\\\"\",\"number\":1,\"count\":5},"
        "\"state\":\"playing\",\"running\":true,\"position_ms\":125420,\"duration_ms\":5520000,\"out_ms\":0,"
        "\"remaining_ms\":5394580,\"fps\":25,\"countdown_ms\":0,\"next\":{\"title\":\"Salt\",\"at\":\"21:00\"},"
        "\"alarm\":null,\"clock\":\"2026-10-03T20:02:05.250\",\"reports\":1234}}}");

    /* stale, a second sender, armed and late, no item, no end, a next item after this one, an alarm */
    snprintf(v->other_origin, sizeof v->other_origin, "cable hubctl");
    v->age_ms = 12000;
    v->stale = true;
    v->r.state = HUB_API_NP_ARMED;
    v->r.running = false;
    v->r.item_id[0] = '\0';
    v->remaining_known = false;
    v->r.countdown_ms = -2500;
    v->r.next_at[0] = '\0';
    snprintf(v->r.alarm, sizeof v->r.alarm, "Projector lamp");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"other_origin\":\"cable hubctl\",\"age_ms\":12000,\"stale\":true,");
    has("\"item\":null,\"state\":\"armed\",\"running\":false,");
    has("\"remaining_ms\":null,\"fps\":25,\"countdown_ms\":-2500,\"next\":{\"title\":\"Salt\",\"at\":null},"
        "\"alarm\":\"Projector lamp\",");
    v->r.next_title[0] = '\0';
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"next\":null,");

    /* fps: a number with up to 3 decimals */
    const struct {
        uint32_t milli;
        const char *json;
    } fps[] = {{0, "\"fps\":0,"}, {25000, "\"fps\":25,"}, {23976, "\"fps\":23.976,"}, {29970, "\"fps\":29.97,"},
               {12500, "\"fps\":12.5,"}, {300000, "\"fps\":300,"}, {1001, "\"fps\":1.001,"}};
    for (size_t i = 0; i < sizeof fps / sizeof fps[0]; i++) {
        v->r.fps_milli = fps[i].milli;
        TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
        has(fps[i].json);
    }
}

/* every now_playing text at its byte limit, each byte escaped where JSON must (quotes), the numbers at their largest */
static void fill_np_largest(hub_api_np_view_t *v)
{
    memset(v->origin, 'o', HUB_API_NP_ORIGIN_MAX);
    memset(v->other_origin, 'p', HUB_API_NP_ORIGIN_MAX);
    memset(v->r.show, '"', HUB_API_NP_SHOW_MAX);
    memset(v->r.item_id, 'i', HUB_API_NP_ID_MAX);
    memset(v->r.title, '"', HUB_API_NP_TITLE_MAX);
    memset(v->r.next_title, '"', HUB_API_NP_TITLE_MAX);
    memset(v->r.alarm, '"', HUB_API_NP_TITLE_MAX);
    snprintf(v->r.next_at, sizeof v->r.next_at, "23:59:59");
    snprintf(v->r.clock, sizeof v->r.clock, "2026-10-03T20:02:05.250");
    v->r.state = HUB_API_NP_BLACKOUT;
    v->r.position_ms = v->r.duration_ms = v->r.out_ms = HUB_API_NP_TIME_MAX_MS;
    v->r.countdown_ms = -(int32_t)HUB_API_NP_TIME_MAX_MS;
    v->r.fps_milli = 23976;
    v->age_ms = UINT32_MAX;
    v->reports = UINT32_MAX;
}

/* the largest now_playing's JSON length (test_api_now_playing_largest's), for the largest statuses' sums */
static size_t np_largest_len(void)
{
    static hub_api_np_view_t v;
    static char ev[CONSOLE_NOW_PLAYING_JSON_MAX];
    memset(&v, 0, sizeof v);
    fill_np_largest(&v);
    const size_t n = console_api_now_playing_json(true, &v, ev, sizeof ev);
    TEST_ASSERT_TRUE(n > 0);
    return n;
}

static void test_api_now_playing_largest(void)
{
    /* every text at its byte limit, each byte escaped where JSON must (quotes): the status still fits the
     * cable's and hub_web's 32 KB answers with 8 channels (checked against 20 KB, their size before 2026-10-07) */
    fake_reset(HUB_API_ON_AIR, 8);
    hub_api_np_view_t *v = &fake.snap.np;
    fake.snap.now_playing = true;
    fill_np_largest(v);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"reports\":4294967295}}}");

    /* the event's data (hub_web's `event: now_playing`): the same object, within CONSOLE_NOW_PLAYING_JSON_MAX */
    static char ev[CONSOLE_NOW_PLAYING_JSON_MAX];
    const size_t n = console_api_now_playing_json(true, v, ev, sizeof ev);
    TEST_ASSERT_TRUE(n > 0 && n == strlen(ev));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(ev), ev);
    TEST_ASSERT_EQUAL_CHAR('{', ev[0]);
    char key[CONSOLE_NOW_PLAYING_JSON_MAX + 32];
    snprintf(key, sizeof key, "\"now_playing\":%s}}", ev);
    has(key);
    printf("largest now_playing: %u bytes\n", (unsigned)n);
    TEST_ASSERT_TRUE(n + 1 + 300 <= CONSOLE_NOW_PLAYING_JSON_MAX); /* room to spare */
    TEST_ASSERT_EQUAL(0, console_api_now_playing_json(true, v, ev, n)); /* one byte short: nothing */
    TEST_ASSERT_EQUAL_STRING("", ev);
    TEST_ASSERT_EQUAL(n, console_api_now_playing_json(true, v, ev, n + 1));
    TEST_ASSERT_EQUAL(4, console_api_now_playing_json(false, v, ev, sizeof ev));
    TEST_ASSERT_EQUAL_STRING("null", ev);
    TEST_ASSERT_EQUAL(4, console_api_now_playing_json(true, NULL, ev, 5));
    TEST_ASSERT_EQUAL(0, console_api_now_playing_json(false, NULL, ev, 4));
    TEST_ASSERT_EQUAL(0, console_api_now_playing_json(false, NULL, ev, 0));
}

static void test_api_info_card_venue_lan_open(void)
{
    /* usb_port and usb_card_decided as the snapshot says (a hub always says "USB-A port 1" and decided since
     * ADR-0021: other values here only show console_api invents neither), control.ini's venue details (ADR-0012)
     * and the control open to the LAN (ADR-0013) */
    fake_reset(HUB_API_ON_AIR, 8);
    console_snapshot_t *s = &fake.snap;
    s->usb_port = "H2";
    s->usb_card_provisional = true;
    snprintf(s->venue.wifi_name, sizeof s->venue.wifi_name, "%s", HUB_STORAGE_VENUE_WIFI_DEFAULT);
    snprintf(s->venue.name, sizeof s->venue.name, "\xce\xa3\xce\xb9\xce\xbd\xce\xad \"A\\B\""); /* Greek, " and \ */
    snprintf(s->venue.url, sizeof s->venue.url, "%s", HUB_STORAGE_VENUE_URL_DEFAULT);
    s->venue.src[HUB_STORAGE_VENUE_NAME] = HUB_STORAGE_VENUE_SET;
    s->venue.line[HUB_STORAGE_VENUE_NAME] = 16;
    s->venue.src[HUB_STORAGE_VENUE_URL] = HUB_STORAGE_VENUE_INVALID;
    s->venue.line[HUB_STORAGE_VENUE_URL] = 18;
    s->lan_open = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"needs_pin\":false,\"pin_set\":false,\"usb_channels\":8,");
    has("\"log\":false},\"usb_port\":\"H2\",\"usb_card_decided\":false,"
        "\"venue\":{\"wifi_name\":\"Cinema Wi-Fi\",\"name\":\"\xce\xa3\xce\xb9\xce\xbd\xce\xad \\\"A\\\\B\\\"\","
        "\"url\":\"http://ecoframes.gr\","
        "\"source\":{\"wifi_name\":\"default\",\"name\":\"control.ini\",\"url\":\"invalid\"},"
        "\"line\":{\"wifi_name\":0,\"name\":16,\"url\":18}},\"lan_open\":true,\"direct\":{");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"silent\":false}],\"port\":\"H2\",\"card_decided\":false},\"broadcasts\":[");

    /* lan_open describes the hub, not the connection: the LAN caller reads the same */
    const hub_api_who_t lan = {.from = HUB_API_FROM_LAN, .client = "admin-app/0.1", .addr = "192.168.50.20"};
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE, &lan, "GET /api/v1/info"));
    has(",\"lan_open\":true,\"direct\":{");

    /* the venue values at their longest, every byte escaped: info still fits a small buffer */
    memset(s->venue.wifi_name, '"', sizeof s->venue.wifi_name - 1);
    memset(s->venue.name, '"', sizeof s->venue.name - 1);
    memset(s->venue.url, '"', sizeof s->venue.url - 1);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_TRUE(strlen(answer) < 1536);
}

static void test_api_status(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    fake.snap.route[1] = (hub_api_route_t){.ch = 2, .ch2 = 3};
    fake.snap.finding[0] = (hub_api_finding_t){.kind = HUB_API_FINDING_PAIR_UNMIXED, .ch = 0, .ch2 = -1, .other = -1,
                                               .sug_ch = 0, .sug_ch2 = 1, .dismissed = false};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("{\"status\":200,\"body\":{\"api\":1,\"simulated\":false,\"uptime_ms\":123456,\"state\":\"on_air\","
        "\"on_air\":true,\"mode\":\"normal\",\"usb\":{\"mounted\":true,\"state\":\"streaming\",\"channels\":4");
    has("\"fifo_ms\":8.000,\"feedback_hz\":48000.041");
    has("\"inputs\":[{\"ch\":0,\"rms_dbfs\":-20.1,\"peak_dbfs\":-9.3,\"hold_dbfs\":-6.0,\"clips\":0,"
        "\"clipping\":false,\"silent\":false},");
    has("{\"ch\":3,");
    TEST_ASSERT_NULL(strstr(answer, "{\"ch\":4,\"rms")); /* one input per channel */
    has("\"silent\":false}],\"port\":\"USB-A port 1\",\"card_decided\":true},\"broadcasts\":[");
    has("\"index\":2,\"enabled\":true,\"name\":\"Cinema EL\"");
    has("\"route\":{\"ch\":2,\"ch2\":3},\"route_live\":true,\"air\":\"on_air\"");
    has("\"route\":{\"ch\":0,\"ch2\":-1},\"route_live\":false");
    has("\"finding\":{\"kind\":\"PAIR_UNMIXED\",\"ch\":0,\"ch2\":-1,\"other\":null,"
        "\"suggest\":{\"ch\":0,\"ch2\":1},\"dismissed\":false,\"text\":\"Cinema INT plays USB 1");
    has("\"routing_check\":{\"running\":true,\"windows\":64}");
    has("\"transmitters\":[{\"board\":\"A\",\"state\":\"ready\",\"link_up\":true");
    has("\"info\":{\"fw\":\"0.1.0\",\"role\":\"B\",\"chip\":\"v0.1\",\"bt_addr\":\"00:00:00:00:00:00\"}");
    has("\"input\":\"locked\",\"ring_ms\":20.000,\"drift_ppm\":12.300");
    has("\"slots\":[{\"state\":\"on_air\",\"sent\":0,\"late\":0},");
    has("\"ip\":\"192.168.50.10\"");
    has("\"tools\":{\"routing_test\":false,\"monitor_channel\":-1,\"monitor_broadcast\":2}");
    has("\"profile\":{\"name\":\"Cinema\"");
    has("\"broadcast_code\":\"\"");
    has("\"groups\":[\"239.255.10.1:5004\",");
    has("\"profile_source\":\"profile.ini\",\"apply\":null,\"pending\":null,\"pending_result\":null,"
        "\"monitor\":{\"ready\":true,\"channel\":-1,\"broadcast\":2,\"no_source\":false,\"volume\":70},"
        "\"direct\":{\"on\":false,\"port\":0,\"copies\":0,\"peak\":0,\"cap\":0,\"full\":false,"
        "\"per_broadcast\":[0,0,0,0],\"accepted\":0,\"refused\":0,\"refused_full\":0,\"expired\":0,"
        "\"send_errors\":0},"
        "\"microsd\":{\"mounted\":false,\"read_only\":false},"
        "\"presentation\":{\"presentation_ms\":0,\"announced_ms\":0}}}");
    /* status.broadcasts[] never carries a broadcast code; the profile shows it empty */
    const char *bcs = strstr(answer, "\"broadcasts\":[");
    const char *prof = strstr(answer, "\"profile\":{");
    TEST_ASSERT_TRUE(bcs != NULL && prof != NULL && bcs < prof);
    const char *code = strstr(bcs, "broadcast_code");
    TEST_ASSERT_TRUE(code == NULL || code > prof);
}

static void test_api_status_from_hub_ctl(void)
{
    /* the fields hub_ctl_get_status() reports: apply, pending (origin = who asks), pending_result */
    fake_reset(HUB_API_SHOW, 4);
    fake.snap.routing_test = true;
    snprintf(fake.snap.source, sizeof fake.snap.source, "cinema-2.ini");
    fake.snap.apply = (console_apply_t){3, "Show mode on", 1500, 0, {"done", "waiting"}};
    fake.snap.pending = (console_pending_t){7, HUB_API_CMD_SHOW_MODE, "Leave show mode", "cable hubctl", 59000};
    fake.snap.result_id = 6;
    fake.snap.result = "declined";
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"state\":\"show\"");
    has("\"tools\":{\"routing_test\":true,");
    has("\"profile_source\":\"cinema-2.ini\","
        "\"apply\":{\"id\":3,\"what\":\"Show mode on\",\"started_ms\":1500,\"finished_ms\":0,"
        "\"boards\":[{\"board\":\"A\",\"state\":\"done\"},{\"board\":\"B\",\"state\":\"waiting\"}]},"
        "\"pending\":{\"id\":7,\"action\":\"show_mode\",\"what\":\"Leave show mode\",\"origin\":\"cable hubctl\","
        "\"expires_ms\":59000},"
        "\"pending_result\":{\"id\":6,\"result\":\"declined\"},");

    /* a fake without `source` falls back to profile_source */
    fake.snap.source[0] = '\0';
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"profile_source\":\"default\"");
}

static void test_api_status_largest(void)
{
    /* 8 channels, long UTF-8 names and texts everywhere: the answer must fit the hub's buffer with
     * room to spare (docs/hubctl.md gives the size). */
    fake_reset(HUB_API_SHOW, 8);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &fake.snap.profile.bcast[i];
        memset(b->name, 'N', sizeof b->name - 1);
        b->name[sizeof b->name - 1] = '\0';
        memset(b->program_info, 'P', sizeof b->program_info - 1);
        b->program_info[sizeof b->program_info - 1] = '\0';
        fake.snap.finding[i] = (hub_api_finding_t){.kind = HUB_API_FINDING_MIX_NOT_PAIR, .ch = 2, .ch2 = 3, .other = -1,
                                                   .sug_ch = -1, .sug_ch2 = -1, .dismissed = true};
        fake.snap.route[i] = (hub_api_route_t){.ch = 2, .ch2 = 3};
    }
    memset(fake.snap.profile.name, '"', sizeof fake.snap.profile.name - 1); /* every byte escaped */
    fake.snap.profile.name[sizeof fake.snap.profile.name - 1] = '\0';
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        memset(fake.snap.tx[i].last_event, '\x01', sizeof fake.snap.tx[i].last_event); /* no NUL: bounded */
        fake.snap.tx[i].status.slot_count = LINK_MAX_SLOTS;
    }
    /* the new fields at their longest, without NULs */
    memset(fake.snap.source, '"', sizeof fake.snap.source);
    fake.snap.apply = (console_apply_t){.id = 4294967295u, .started_ms = 4294967295u, .finished_ms = 4294967295u,
                                        .board = {"rejected", "rejected"}};
    memset(fake.snap.apply.what, '"', sizeof fake.snap.apply.what);
    fake.snap.pending = (console_pending_t){.id = 4294967295u, .cmd = HUB_API_CMD_SHOW_MODE, .expires_ms = 60000};
    memset(fake.snap.pending.what, '"', sizeof fake.snap.pending.what);
    memset(fake.snap.pending.who, '\x01', sizeof fake.snap.pending.who);
    fake.snap.result_id = 4294967295u;
    fake.snap.result = "confirmed";
    fake.snap.direct = (hub_api_direct_t){.on = true, .port = 65535, .copies = 65535, .peak = 65535, .cap = 65535,
                                          .full = true, .per_broadcast = {65535, 65535, 65535, 65535},
                                          .accepted = 4294967295u, .refused = 4294967295u, .refused_full = 4294967295u,
                                          .expired = 4294967295u, .send_errors = 4294967295u};
    fake.snap.microsd_mounted = true;
    fake.snap.microsd_read_only = true;
    /* ADR-0019: four phone-only streams, every text escaped, the largest groups and counters */
    fake.snap.phone_streams = true;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        show_phone_stream_t *ph = &fake.snap.profile.phone[i];
        ph->enabled = true;
        memset(ph->name, '"', sizeof ph->name - 1);
        ph->name[sizeof ph->name - 1] = '\0';
        memset(ph->program_info, '"', sizeof ph->program_info - 1);
        ph->program_info[sizeof ph->program_info - 1] = '\0';
        snprintf(ph->lang, sizeof ph->lang, "ell");
        ph->usb_channel = 7;
        ph->mix = true;
        ph->mix_with = 6;
        ph->group = (show_mcast_group_t){{255, 255, 255, 255}, 65535};
        fake.snap.phone[i] = (hub_api_phone_live_t){.air = HUB_API_PHONE_WAITING, .copies = 4294967295u,
                                                    .packets = 4294967295u, .errors = 4294967295u};
    }
    /* ADR-0023/0025: every stream quiet from the laptop, the counters and the plan's line at their longest */
    fake.snap.plan_fields = true;
    for (int i = 0; i < HUB_API_STREAMS; i++) {
        fake.snap.stream[i] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_LAPTOP,
                                                     .health = HUB_API_HEALTH_UNMAPPED};
    }
    fake.snap.laptop = (hub_api_laptop_t){.on = true, .present = true, .placed = true, .hub_overload = true,
                                          .hub_encode_max = 255, .capacity = 255, .handoffs = 4294967295u,
                                          .quiet_streams = 0xFFFFFFFFu};
    fake.snap.plan = (hub_api_plan_t){.streams = 255, .planned = 255, .hub_encoded = 255, .laptop_encoded = 255,
                                      .quiet = 255, .bitrate_kbps = 65535, .complexity = 255, .quality_kbps = 65535,
                                      .reason = HUB_API_PLAN_BUILD, .laptop = HUB_API_LAPTOP_UNMAPPED};
    fake.snap.profile.mcast_hub_encode_max = 255;
    fake.snap.profile.mcast_quality_kbps = 255;
    memset(fake.snap.profile.ui_lang, 'x', sizeof fake.snap.profile.ui_lang); /* no NUL: bounded */
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    const size_t n = strlen(answer);
    printf("largest status answer: %u bytes\n", (unsigned)n);
    TEST_ASSERT_TRUE(n < 16000);
    /* ... with the largest status.now_playing too, it still fits the 20 KB of before, well inside the 32 KB answers */
    TEST_ASSERT_TRUE(n + CONSOLE_NOW_PLAYING_JSON_MAX + 32 < 20480);
    has("\"per_phone_stream\":[4294967295,4294967295,4294967295,4294967295]},");
    has("\"state\":\"show\"");
    has("{\"ch\":7,");
}

static void test_api_answer_too_long(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    char line[] = "GET /api/v1/status";
    char small[512];
    TEST_ASSERT_EQUAL(503, console_api_answer(&FAKE, &scratch, line, small, sizeof small));
    TEST_ASSERT_TRUE(valid_json(small));
    TEST_ASSERT_NOT_NULL(strstr(small, "\"BUSY\""));
}

static void test_api_errors(void)
{
    fake_reset(HUB_API_SETUP, 4);
    TEST_ASSERT_EQUAL(400, ask("BREW /coffee"));
    has("\"error\":\"BAD_REQUEST\"");
    TEST_ASSERT_EQUAL(404, ask("GET /api/v1/nothing"));
    has("\"error\":\"NOT_FOUND\",\"message\":\"Unknown request /api/v1/nothing.\"");
    /* hubctl's sync request (docs/hubctl.md): the answer must carry the path, nonce included */
    TEST_ASSERT_EQUAL(404, ask("GET /api/v1/sync-1a2b3c4d"));
    has("\"message\":\"Unknown request /api/v1/sync-1a2b3c4d.\"");
    TEST_ASSERT_EQUAL(404, ask("POST /api/v1/action/no_such_action"));
    has("Unknown action no_such_action.");
    TEST_ASSERT_EQUAL_STRING("cable hubctl no_such_action -> NOT_FOUND", fake.journal);
    TEST_ASSERT_EQUAL(404, ask("POST /api/v1/sim/scenario name=faults"));
    TEST_ASSERT_EQUAL(501, ask("GET /api/v1/events"));
    has("\"error\":\"NOT_SUPPORTED\"");
    TEST_ASSERT_EQUAL(501, ask("GET /api/v1/log?n=5"));
    TEST_ASSERT_EQUAL(0, fake.calls);
}

static void test_api_fields_to_requests(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    struct {
        const char *line;
        hub_api_req_t rq;
    } cases[] = {
        {"POST /api/v1/action/start", {.cmd = HUB_API_CMD_START}},
        {"POST /api/v1/action/stop confirm=1", {.cmd = HUB_API_CMD_STOP, .confirmed = true}},
        {"POST /api/v1/action/show_mode on=0&confirm=yes", {.cmd = HUB_API_CMD_SHOW_MODE, .confirmed = true}},
        {"POST /api/v1/action/routing_test on=1", {.cmd = HUB_API_CMD_ROUTING_TEST, .on = true}},
        {"POST /api/v1/action/monitor channel=3", {.cmd = HUB_API_CMD_MONITOR, .ch = 3}},
        {"POST /api/v1/action/monitor channel=9", {.cmd = HUB_API_CMD_MONITOR, .ch = 9}}, /* hub_ctl's range */
        {"POST /api/v1/action/monitor broadcast=2", {.cmd = HUB_API_CMD_MONITOR, .by_broadcast = true, .broadcast = 1}},
        {"POST /api/v1/action/monitor broadcast=-1", {.cmd = HUB_API_CMD_MONITOR, .by_broadcast = true, .broadcast = -1}},
        {"POST /api/v1/action/monitor_volume volume=40", {.cmd = HUB_API_CMD_MONITOR_VOLUME, .volume = 40}},
        {"POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1",
         {.cmd = HUB_API_CMD_ROUTE, .broadcast = 1, .ch = 2, .ch2 = 3, .confirmed = true}},
        {"POST /api/v1/action/route broadcast=4&ch=1", {.cmd = HUB_API_CMD_ROUTE, .broadcast = 3, .ch = 1, .ch2 = -1}},
        {"POST /api/v1/action/route broadcast=4&ch=-1&ch2=2", /* silence: ch2 is ignored */
         {.cmd = HUB_API_CMD_ROUTE, .broadcast = 3, .ch = -1, .ch2 = -1}},
        {"POST /api/v1/action/route_reset broadcast=all&confirm=1",
         {.cmd = HUB_API_CMD_ROUTE_RESET, .broadcast = -1, .confirmed = true}},
        {"POST /api/v1/action/route_reset broadcast=3", {.cmd = HUB_API_CMD_ROUTE_RESET, .broadcast = 2}},
        {"POST /api/v1/action/suggestion_apply broadcast=1", {.cmd = HUB_API_CMD_SUGGESTION_APPLY, .broadcast = 0}},
        {"POST /api/v1/action/suggestion_dismiss broadcast=4", {.cmd = HUB_API_CMD_SUGGESTION_DISMISS, .broadcast = 3}},
        {"POST /api/v1/action/reload_profile confirm=1", {.cmd = HUB_API_CMD_RELOAD_PROFILE, .confirmed = true}},
        {"POST /api/v1/action/profile_delete name=a.ini", {.cmd = HUB_API_CMD_PROFILE_DELETE, .name = "a.ini"}},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const hub_api_req_t *want = &cases[i].rq;
        memset(&fake.rq, 0x55, sizeof fake.rq);
        TEST_ASSERT_EQUAL_MESSAGE(200, ask(cases[i].line), cases[i].line);
        const hub_api_req_t *got = &fake.rq;
        TEST_ASSERT_EQUAL_MESSAGE(want->cmd, got->cmd, cases[i].line);
        TEST_ASSERT_EQUAL_MESSAGE(want->confirmed, got->confirmed, cases[i].line);
        switch (want->cmd) {
            case HUB_API_CMD_SHOW_MODE:
            case HUB_API_CMD_ROUTING_TEST:
                TEST_ASSERT_EQUAL_MESSAGE(want->on, got->on, cases[i].line);
                break;
            case HUB_API_CMD_MONITOR:
                TEST_ASSERT_EQUAL_MESSAGE(want->by_broadcast, got->by_broadcast, cases[i].line);
                TEST_ASSERT_EQUAL_MESSAGE(want->by_broadcast ? want->broadcast : want->ch,
                                          want->by_broadcast ? got->broadcast : got->ch, cases[i].line);
                break;
            case HUB_API_CMD_MONITOR_VOLUME:
                TEST_ASSERT_EQUAL_MESSAGE(want->volume, got->volume, cases[i].line);
                break;
            case HUB_API_CMD_ROUTE:
                TEST_ASSERT_EQUAL_MESSAGE(want->ch, got->ch, cases[i].line);
                TEST_ASSERT_EQUAL_MESSAGE(want->ch2, got->ch2, cases[i].line);
                TEST_ASSERT_EQUAL_MESSAGE(want->broadcast, got->broadcast, cases[i].line);
                break;
            case HUB_API_CMD_ROUTE_RESET:
            case HUB_API_CMD_SUGGESTION_APPLY:
            case HUB_API_CMD_SUGGESTION_DISMISS:
                TEST_ASSERT_EQUAL_MESSAGE(want->broadcast, got->broadcast, cases[i].line);
                break;
            case HUB_API_CMD_PROFILE_DELETE:
                TEST_ASSERT_EQUAL_STRING_MESSAGE(want->name, got->name, cases[i].line);
                break;
            default:
                break;
        }
        TEST_ASSERT_EQUAL_STRING("cable hubctl", fake.who);
    }
    TEST_ASSERT_EQUAL((int)(sizeof cases / sizeof cases[0]), fake.calls);
    TEST_ASSERT_EQUAL(0, fake.journals); /* hub_ctl journals what reached it */
}

static void test_api_fields_refused_before_hub_ctl(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    const char *bad[][2] = {
        {"POST /api/v1/action/route broadcast=5&ch=1", "\"message\":\"broadcast: 1..4\",\"field\":\"broadcast\""},
        {"POST /api/v1/action/route broadcast=1", "\"message\":\"ch missing\",\"field\":\"ch\""},
        {"POST /api/v1/action/route broadcast=1&ch=x", "\"message\":\"ch: an integer\",\"field\":\"ch\""},
        {"POST /api/v1/action/route broadcast=1&ch=1&ch2=1.5", "\"field\":\"ch2\""},
        {"POST /api/v1/action/show_mode on=2", "\"message\":\"on: 0 or 1\",\"field\":\"on\""},
        {"POST /api/v1/action/routing_test", "\"field\":\"on\""},
        {"POST /api/v1/action/monitor", "\"message\":\"channel missing\",\"field\":\"channel\""},
        {"POST /api/v1/action/monitor broadcast=0", "\"field\":\"broadcast\""},
        {"POST /api/v1/action/monitor_volume", "\"field\":\"volume\""},
        {"POST /api/v1/action/route_reset broadcast=every", "\"field\":\"broadcast\""},
        {"POST /api/v1/action/suggestion_apply", "\"field\":\"broadcast\""},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_EQUAL_MESSAGE(400, ask(bad[i][0]), bad[i][0]);
        has("\"error\":\"BAD_ARG\"");
        has(bad[i][1]);
    }
    TEST_ASSERT_EQUAL(0, fake.calls);
    /* never reached hub_ctl: console_api journals the refusal itself */
    TEST_ASSERT_EQUAL((int)(sizeof bad / sizeof bad[0]), fake.journals);
    TEST_ASSERT_EQUAL_STRING("cable hubctl suggestion_apply -> BAD_ARG", fake.journal);
}

static void test_api_answers_from_the_result(void)
{
    fake_reset(HUB_API_ON_AIR, 4);

    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "On air: confirm first.");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text, "Cinema EL will carry USB 3+4 (mono mix).");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/route broadcast=2&ch=2&ch2=3"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":409,\"body\":{\"ok\":false,\"error\":\"CONFIRM_REQUIRED\",\"message\":"
                             "\"On air: confirm first.\",\"confirm_text\":\"Cinema EL will carry USB 3+4 (mono mix).\"}}",
                             answer);

    fake_answers(HUB_API_OK, NULL);
    fake.result.route = (hub_api_route_t){.ch = 2, .ch2 = 3};
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"route\":{\"ch\":2,\"ch2\":3}}}", answer);
    fake.result.route = (hub_api_route_t){.ch = 0, .ch2 = 1};
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/suggestion_apply broadcast=2&confirm=1"));
    has("{\"ok\":true,\"route\":{\"ch\":0,\"ch2\":1}}");
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/stop confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true}}", answer);

    fake_answers(HUB_API_ERR_BAD_ARG, "No USB channel 5 on this hub (4 channels).");
    fake.result.field = "ch";
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/route broadcast=1&ch=4"));
    has("\"error\":\"BAD_ARG\",\"message\":\"No USB channel 5 on this hub (4 channels).\",\"field\":\"ch\"}");

    fake_answers(HUB_API_ERR_SHOW_MODE, "");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/start"));
    has("\"error\":\"SHOW_MODE\",\"message\":\"Show mode is on: leave show mode first.\"}"); /* hub_api's text */

    fake_answers(HUB_API_ERR_NO_SUGGESTION, "No suggested route for broadcast 1.");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/suggestion_apply broadcast=1"));
    has("No suggested route for broadcast 1.");

    fake_answers(HUB_API_ERR_NOT_SUPPORTED, "This hub has no local monitor output.");
    TEST_ASSERT_EQUAL(501, ask("POST /api/v1/action/monitor channel=-1"));
    has("This hub has no local monitor output.");

    fake_answers(HUB_API_ERR_BUSY, "The audio engine did not settle: try again.");
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/routing_test on=1&confirm=1"));
    TEST_ASSERT_EQUAL(0, fake.journals);
}

/* ---- the Auracast chain (control-api.md "The Auracast chain", 2026-10-24) ---- */

/* hub_ctl's chain fields as console_hub.c copies them: the measured latency at T 500, Wi-Fi 1 and 6 avoided and
 * stored, S31 A on the venue's map with a slot fed and a slot without a broadcast, S31 B an older S31 */
static void fake_chain(void)
{
    char msg[160];
    fake.snap.chain_fields = true;
    fake.snap.presentation = (hub_api_presentation_t){
        .presentation_ms = 500,
        .announced_ms = 468,
        .paths = true,
        .auracast = {131000, HUB_API_PATH_MEASURED, true, 369000, 0},
        .local = {41500, HUB_API_PATH_REPORTED, false, 458500, 0},
    };
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set("1,6", &fake.snap.chan_map, msg, sizeof msg));
    fake.snap.chan_map.stored = true;
    fake.snap.chan_map.applied = HUB_API_CHAN_APPLIED_WAITING;
    link_status_t *a = &fake.snap.tx[0].status;
    memcpy(a->chan_map, fake.snap.chan_map.map, sizeof a->chan_map);
    a->chan_map_flags = 0;
    a->chan_map_hci = 0;
    a->level_window_ms = 1000;
    a->health_count = 3;
    a->health[0] = (link_slot_health_t){0, LINK_IN_LOCKED, -201, -93, 0, 0};
    a->health[1] = (link_slot_health_t){1, LINK_IN_LOCKED, -1200, -1200, LINK_HEALTH_SILENT | LINK_HEALTH_DIGITAL_ZERO,
                                        0};
    a->health[2] = (link_slot_health_t){LINK_HEALTH_SOURCE_NONE, LINK_IN_NO_CLOCK, -1200, -1200, LINK_HEALTH_NOT_FED,
                                        7};
}

static void test_api_chain_fields(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    /* us: a whole number, passed to hub_ctl as it is (hub_ctl checks the range) */
    const struct {
        const char *line;
        uint32_t us;
    } ok[] = {{"POST /api/v1/action/auracast_latency us=131000&confirm=1", 131000},
              {"POST /api/v1/action/auracast_latency us=0", 0},
              {"POST /api/v1/action/auracast_latency us=19999", 19999},
              {"POST /api/v1/action/auracast_latency us=4294967295", 4294967295u}};
    fake_answers(HUB_API_OK, NULL);
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        memset(&fake.rq, 0x55, sizeof fake.rq);
        TEST_ASSERT_EQUAL_MESSAGE(200, ask(ok[i].line), ok[i].line);
        TEST_ASSERT_EQUAL_MESSAGE(HUB_API_CMD_AURACAST_LATENCY, fake.rq.cmd, ok[i].line);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(ok[i].us, fake.rq.us, ok[i].line);
    }
    TEST_ASSERT_TRUE(fake.rq.confirmed == false);
    TEST_ASSERT_EQUAL(4, fake.calls);
    static const char *const BAD[] = {"POST /api/v1/action/auracast_latency",
                                      "POST /api/v1/action/auracast_latency us=",
                                      "POST /api/v1/action/auracast_latency us=abc",
                                      "POST /api/v1/action/auracast_latency us=-1",
                                      "POST /api/v1/action/auracast_latency us=1e5",
                                      "POST /api/v1/action/auracast_latency us=130000.5",
                                      "POST /api/v1/action/auracast_latency us=4294967296",
                                      "POST /api/v1/action/auracast_latency us=12345678901"};
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        TEST_ASSERT_EQUAL_MESSAGE(400, ask(BAD[i]), BAD[i]);
        has("\"error\":\"BAD_ARG\",\"message\":\"us: 0 (the estimate) or 20000..1000000\",\"field\":\"us\"}");
    }
    TEST_ASSERT_EQUAL(4, fake.calls);
    TEST_ASSERT_EQUAL_STRING("cable hubctl auracast_latency us=12345678901 -> BAD_ARG", fake.journal);

    /* avoid_wifi: the text as sent (decoded), "" when missing; hub_ctl checks it */
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/chan_map avoid_wifi=%206,1%20"));
    TEST_ASSERT_EQUAL(HUB_API_CMD_CHAN_MAP, fake.rq.cmd);
    TEST_ASSERT_EQUAL_STRING(" 6,1 ", fake.rq.list);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/chan_map"));
    TEST_ASSERT_EQUAL_STRING("", fake.rq.list);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/chan_map avoid_wifi="));
    TEST_ASSERT_EQUAL_STRING("", fake.rq.list);
    TEST_ASSERT_EQUAL(8, fake.journals); /* the BAD_ARGs above only: hub_ctl journals what reaches it */

    /* the answers, from hub_ctl's result */
    fake_answers(HUB_API_OK, NULL);
    fake.result.latency_us = 131000;
    fake.result.latency_source = HUB_API_PATH_MEASURED;
    fake.result.stored = true;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/auracast_latency us=131000"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"latency_us\":131000,\"source\":\"measured\","
                             "\"stored\":true}}",
                             answer);
    fake.result.latency_us = 125500;
    fake.result.latency_source = HUB_API_PATH_ESTIMATE;
    fake.result.stored = false;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/auracast_latency us=0"));
    has("{\"ok\":true,\"latency_us\":125500,\"source\":\"estimate\",\"stored\":false}");
    fake_answers(HUB_API_OK, NULL);
    fake.result.channels = 16;
    fake.result.crowded = true;
    fake.result.stored = false;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/chan_map avoid_wifi=1,6"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"channels\":16,\"crowded\":true,\"stored\":false}}", answer);
    fake_answers(HUB_API_ERR_BAD_ARG,
                 "Avoiding Wi-Fi 1, 6 and 11 leaves 5 Bluetooth channels; at least 15 are needed.");
    fake.result.field = "avoid_wifi";
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/chan_map avoid_wifi=1,6,11"));
    has("\"error\":\"BAD_ARG\",\"message\":\"Avoiding Wi-Fi 1, 6 and 11 leaves 5 Bluetooth channels; at least 15 are "
        "needed.\",\"field\":\"avoid_wifi\"}");
    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text,
             "Applying moves the Auracast sound 5.5 ms earlier: Auracast listeners hear a short jump.");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/auracast_latency us=131000"));
    has("\"confirm_text\":\"Applying moves the Auracast sound 5.5 ms earlier: Auracast listeners hear a short "
        "jump.\"}");
}

static void test_api_chain_status(void)
{
    /* a fake of before (chain_fields false, presentation.paths false): none of the fields, the JSON as before */
    fake_reset(HUB_API_ON_AIR, 4);
    fake.snap.tx[0].status.level_window_ms = 1000; /* not written without chain_fields */
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "chan_map"));
    TEST_ASSERT_NULL(strstr(answer, "level_window_ms"));
    TEST_ASSERT_NULL(strstr(answer, "\"auracast\""));
    has("\"presentation\":{\"presentation_ms\":0,\"announced_ms\":0}");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "auracast_latency"));

    fake_chain();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"log\":false,\"auracast_latency\":true,\"chan_map\":true},");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"presentation\":{\"presentation_ms\":500,\"announced_ms\":468,"
        "\"auracast\":{\"latency_us\":131000,\"source\":\"measured\",\"stored\":true,\"delay_us\":369000,"
        "\"late_us\":0},"
        "\"local\":{\"latency_us\":41500,\"source\":\"reported\",\"delay_us\":458500,\"late_us\":0},"
        "\"changing\":false}");
    /* S31 A: its map (the venue's), the window and its three slots */
    has("\"slots\":[{\"state\":\"on_air\",\"sent\":0,\"late\":0},{\"state\":\"on_air\",\"sent\":0,\"late\":0}],"
        "\"chan_map\":{\"map\":\"0004c0ff1f\",\"channels\":16,\"pending\":false,\"hci\":0,\"venue\":true},"
        "\"level_window_ms\":1000,\"health\":["
        "{\"slot\":0,\"broadcast\":1,\"source\":0,\"input\":\"locked\",\"state\":\"ok\",\"rms_dbfs\":-20.1,"
        "\"peak_dbfs\":-9.3,\"silent\":false,\"digital_zero\":false,\"clipping\":false,\"not_fed\":false,\"clips\":0},"
        "{\"slot\":1,\"broadcast\":2,\"source\":1,\"input\":\"locked\",\"state\":\"silent\",\"rms_dbfs\":-120.0,"
        "\"peak_dbfs\":-120.0,\"silent\":true,\"digital_zero\":true,\"clipping\":false,\"not_fed\":false,\"clips\":0},"
        "{\"slot\":2,\"broadcast\":null,\"source\":null,\"input\":\"no_clock\",\"state\":\"not_fed\","
        "\"rms_dbfs\":-120.0,\"peak_dbfs\":-120.0,\"silent\":false,\"digital_zero\":false,\"clipping\":false,"
        "\"not_fed\":true,\"clips\":7}]},\"last_event\"");
    /* S31 B: an older S31 (STATUS without the appended fields) */
    has("\"chan_map\":null,\"level_window_ms\":0,\"health\":[]},\"last_event\"");
    /* status.chan_map at the very end */
    const char *tail = "\"chan_map\":{\"avoid_wifi\":[1,6],\"channels\":16,\"map\":\"0004c0ff1f\","
                       "\"excluded\":[0,1,2,3,4,5,6,7,8,9,11,12,13,14,15,16,17,18,19,20,21],\"crowded\":true,"
                       "\"stored\":true,\"applied\":\"waiting\",\"text\":\"Bluetooth channels: 16 of 37, avoiding "
                       "Wi-Fi 1 and 6 (fewer than 22: more collisions between the transmitters). The transmitters take "
                       "it at their next start.\"}}}";
    const size_t n = strlen(answer), t = strlen(tail);
    TEST_ASSERT_TRUE(n > t);
    TEST_ASSERT_EQUAL_STRING(tail, answer + n - t);
    /* a map the S31 holds for its next start: pending, not the venue's */
    fake.snap.tx[0].status.chan_map_flags = LINK_CHAN_MAP_PENDING;
    fake.snap.tx[0].status.chan_map[0] = 0xff;
    fake.snap.tx[0].status.chan_map_hci = 0x12;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"chan_map\":{\"map\":\"ff04c0ff1f\",\"channels\":24,\"pending\":true,\"hci\":18,\"venue\":false}");
}

/* ---- the hub's address and restart (control-api.md "The hub's address and restart", 2026-10-26) ---- */

static uint32_t ip4(const char *s)
{
    uint32_t v = 0;
    TEST_ASSERT_TRUE_MESSAGE(hub_api_ipv4_parse(s, &v), s);
    return v;
}

static hub_api_net_plan_t net_plan(hub_api_net_mode_t m, const char *ip, const char *mask, const char *gw,
                                   unsigned wait)
{
    hub_api_net_plan_t p = {.mode = (uint8_t)m, .dhcp_wait_s = (uint8_t)wait};
    p.ip = ip != NULL ? ip4(ip) : 0;
    p.netmask = mask != NULL ? ip4(mask) : 0;
    p.gw = gw != NULL ? ip4(gw) : 0;
    return p;
}

/* The contract's example: control.ini sets the five keys (hub_address on line 21, name on line 16) and the hub
 * runs on the fixed address since 2840 ms. */
static void fake_net(void)
{
    console_snapshot_t *s = &fake.snap;
    s->net_fields = true;
    s->net_supported = true;
    snprintf(s->venue.name, sizeof s->venue.name, "EcoFrames");
    s->venue.src[HUB_STORAGE_VENUE_NAME] = HUB_STORAGE_VENUE_SET;
    s->venue.line[HUB_STORAGE_VENUE_NAME] = 16;
    s->venue.hub_ip = ip4("192.168.50.20");
    s->venue.hub_netmask = ip4("255.255.255.0");
    s->venue.hub_gw = 0;
    s->venue.hub_dhcp = HUB_STORAGE_HUB_DHCP_OFF;
    s->venue.hub_dhcp_wait_s = 0;
    s->venue.hub_addr_src = HUB_STORAGE_VENUE_SET;
    s->venue.hub_addr_line = 21;
    hub_api_net_t *n = &s->network;
    n->now = net_plan(HUB_API_NET_FIXED, "192.168.50.20", "255.255.255.0", NULL, 0);
    n->link_up = true;
    n->ip = n->now.ip;
    n->netmask = n->now.netmask;
    n->gw = 0;
    n->from = HUB_API_NET_FROM_SETTING;
    n->since_ms = 2840;
}

static void test_api_hub_address_info(void)
{
    /* a fake of before (net_fields false): the JSON byte for byte as before, venue's hub_* fields not read */
    fake_reset(HUB_API_ON_AIR, 4);
    fake.snap.venue.hub_ip = ip4("192.168.50.20");
    fake.snap.venue.hub_addr_src = HUB_STORAGE_VENUE_SET;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "hub_"));
    TEST_ASSERT_NULL(strstr(answer, "\"restart\""));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"network\""));

    /* the contract's example, byte for byte: features at the end, the five keys after url with source and line */
    fake_reset(HUB_API_ON_AIR, 4);
    fake_chain();
    fake_net();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"log\":false,\"auracast_latency\":true,\"chan_map\":true,\"hub_address\":true,\"restart\":true},");
    has("\"venue\":{\"wifi_name\":\"Cinema Wi-Fi\",\"name\":\"EcoFrames\",\"url\":\"http://ecoframes.gr\","
        "\"hub_address\":\"192.168.50.20\",\"hub_netmask\":\"255.255.255.0\",\"hub_gateway\":\"0.0.0.0\","
        "\"hub_dhcp\":\"off\",\"hub_dhcp_wait\":0,"
        "\"source\":{\"wifi_name\":\"default\",\"name\":\"control.ini\",\"url\":\"default\","
        "\"hub_address\":\"control.ini\",\"hub_netmask\":\"control.ini\",\"hub_gateway\":\"control.ini\","
        "\"hub_dhcp\":\"control.ini\",\"hub_dhcp_wait\":\"control.ini\"},"
        "\"line\":{\"wifi_name\":0,\"name\":16,\"url\":0,\"hub_address\":21,\"hub_netmask\":0,\"hub_gateway\":0,"
        "\"hub_dhcp\":0,\"hub_dhcp_wait\":0}},\"lan_open\":false,");

    /* DHCP first with a gateway and a wait of 12 s */
    fake.snap.venue.hub_gw = ip4("192.168.50.1");
    fake.snap.venue.hub_dhcp = HUB_STORAGE_HUB_DHCP_FIRST;
    fake.snap.venue.hub_dhcp_wait_s = 12;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"hub_gateway\":\"192.168.50.1\",\"hub_dhcp\":\"first\",\"hub_dhcp_wait\":12,");

    /* a hub without a network: hub_address false, restart still true */
    fake.snap.net_supported = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"chan_map\":true,\"hub_address\":false,\"restart\":true},");

    /* not set: "" and 0, source default, every line 0 */
    fake_reset(HUB_API_ON_AIR, 4);
    fake_net();
    memset(&fake.snap.venue.hub_ip, 0, 3 * sizeof fake.snap.venue.hub_ip);
    fake.snap.venue.hub_addr_src = HUB_STORAGE_VENUE_DEFAULT;
    fake.snap.venue.hub_addr_line = 0;
    fake.snap.venue.hub_dhcp_wait_s = 0;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"hub_address\":\"\",\"hub_netmask\":\"\",\"hub_gateway\":\"\",\"hub_dhcp\":\"\",\"hub_dhcp_wait\":0,"
        "\"source\":{\"wifi_name\":\"default\",\"name\":\"control.ini\",\"url\":\"default\","
        "\"hub_address\":\"default\",\"hub_netmask\":\"default\",\"hub_gateway\":\"default\","
        "\"hub_dhcp\":\"default\",\"hub_dhcp_wait\":\"default\"},"
        "\"line\":{\"wifi_name\":0,\"name\":16,\"url\":0,\"hub_address\":0,\"hub_netmask\":0,\"hub_gateway\":0,"
        "\"hub_dhcp\":0,\"hub_dhcp_wait\":0}}");

    /* refused: all five ignored; the refused line under the refused key's name (a refused netmask on line 23) */
    fake.snap.venue.hub_addr_src = HUB_STORAGE_VENUE_INVALID;
    fake.snap.venue.hub_addr_line = 23;
    fake.snap.venue.hub_addr_key = HUB_STORAGE_HUB_KEY_NETMASK;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"hub_address\":\"\",\"hub_netmask\":\"\",\"hub_gateway\":\"\",\"hub_dhcp\":\"\",\"hub_dhcp_wait\":0,"
        "\"source\":{\"wifi_name\":\"default\",\"name\":\"control.ini\",\"url\":\"default\","
        "\"hub_address\":\"invalid\",\"hub_netmask\":\"invalid\",\"hub_gateway\":\"invalid\","
        "\"hub_dhcp\":\"invalid\",\"hub_dhcp_wait\":\"invalid\"},"
        "\"line\":{\"wifi_name\":0,\"name\":16,\"url\":0,\"hub_address\":0,\"hub_netmask\":23,\"hub_gateway\":0,"
        "\"hub_dhcp\":0,\"hub_dhcp_wait\":0}}");
    /* the whole file refused (over 4 KB): every line 0 */
    fake.snap.venue.hub_addr_line = 0;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"line\":{\"wifi_name\":0,\"name\":16,\"url\":0,\"hub_address\":0,\"hub_netmask\":0,\"hub_gateway\":0,"
        "\"hub_dhcp\":0,\"hub_dhcp_wait\":0}}");
}

static void test_api_hub_address_status(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    fake_chain();
    fake_net();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    /* the contract's example at the very end, after chan_map */
    const char *tail = "\"network\":{\"mode\":\"fixed\",\"link_up\":true,\"address\":\"192.168.50.20\","
                       "\"netmask\":\"255.255.255.0\",\"gateway\":\"0.0.0.0\",\"from\":\"setting\",\"since_ms\":2840,"
                       "\"dhcp_wait\":0,\"next_start\":null,"
                       "\"text\":\"Address 192.168.50.20, the fixed address from the settings.\"}}}";
    size_t n = strlen(answer), t = strlen(tail);
    TEST_ASSERT_TRUE(n > t);
    TEST_ASSERT_EQUAL_STRING(tail, answer + n - t);
    has("\"applied\":\"waiting\",\"text\":\"Bluetooth channels: 16 of 37"); /* chan_map stays before network */

    /* after a hub_address this boot: next_start, and the text says so */
    hub_api_net_t *net = &fake.snap.network;
    net->has_next = true;
    net->next = net_plan(HUB_API_NET_DHCP_FIRST, "192.168.50.30", "255.255.255.0", "192.168.50.1", 8);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"dhcp_wait\":0,\"next_start\":{\"mode\":\"dhcp_first\",\"address\":\"192.168.50.30\","
        "\"netmask\":\"255.255.255.0\",\"gateway\":\"192.168.50.1\",\"dhcp_wait\":8},\"text\":\"Address "
        "192.168.50.20, the fixed address from the settings. From the next start: DHCP first, else 192.168.50.30. "
        "Restart the hub to use it.\"}}}");

    /* a DHCP build with no answer yet: no address, from none, "" for the three */
    fake_reset(HUB_API_ON_AIR, 4);
    fake_net();
    net = &fake.snap.network;
    memset(net, 0, sizeof *net);
    net->now = net_plan(HUB_API_NET_DHCP, NULL, NULL, NULL, 0);
    net->link_up = true;
    net->from = HUB_API_NET_FROM_NONE;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"network\":{\"mode\":\"dhcp\",\"link_up\":true,\"address\":\"\",\"netmask\":\"\",\"gateway\":\"\","
        "\"from\":\"none\",\"since_ms\":0,\"dhcp_wait\":0,\"next_start\":null,"
        "\"text\":\"No address yet: waiting for a DHCP server.\"}}");

    /* no cable; a build without a network */
    net->link_up = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"link_up\":false,");
    has("\"text\":\"No network: the Ethernet cable is not connected.\"}}");
    memset(net, 0, sizeof *net);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"network\":{\"mode\":\"off\",\"link_up\":false,\"address\":\"\",\"netmask\":\"\",\"gateway\":\"\","
        "\"from\":\"none\",\"since_ms\":0,\"dhcp_wait\":0,\"next_start\":null,\"text\":\"This firmware has no "
        "network.\"}}");
}

static void test_api_hub_address_action(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    /* the fields as sent, NULL when absent */
    fake_answers(HUB_API_OK, NULL);
    fake.result.hub_addr = net_plan(HUB_API_NET_FIXED, "192.168.50.20", "255.255.255.0", NULL, 0);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    TEST_ASSERT_EQUAL(HUB_API_CMD_HUB_ADDRESS, fake.rq.cmd);
    TEST_ASSERT_EQUAL_STRING("192.168.50.20", fake.addr_field[0]);
    for (int i = 1; i < 6; i++) {
        TEST_ASSERT_EQUAL_STRING("<absent>", fake.addr_field[i]);
    }
    /* the contract's answer, byte for byte */
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"mode\":\"fixed\",\"address\":\"192.168.50.20\","
        "\"netmask\":\"255.255.255.0\",\"gateway\":\"0.0.0.0\",\"dhcp_wait\":0,\"applies\":\"next_start\","
        "\"text\":\"Saved: from its next start the hub uses 192.168.50.20 (no DHCP). Restart the hub to use it.\"}}",
        answer);

    fake.result.hub_addr = net_plan(HUB_API_NET_DHCP_FIRST, "192.168.50.20", "255.255.255.0", "192.168.50.1", 8);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/hub_address address=192.168.50.20&netmask=255.255.255.0&"
                               "gateway=&dhcp=first&dhcp_wait=&clear=0"));
    TEST_ASSERT_EQUAL_STRING("192.168.50.20", fake.addr_field[0]);
    TEST_ASSERT_EQUAL_STRING("255.255.255.0", fake.addr_field[1]);
    TEST_ASSERT_EQUAL_STRING("", fake.addr_field[2]); /* empty is not absent */
    TEST_ASSERT_EQUAL_STRING("first", fake.addr_field[3]);
    TEST_ASSERT_EQUAL_STRING("", fake.addr_field[4]);
    TEST_ASSERT_EQUAL_STRING("0", fake.addr_field[5]);
    has("\"mode\":\"dhcp_first\",\"address\":\"192.168.50.20\",\"netmask\":\"255.255.255.0\","
        "\"gateway\":\"192.168.50.1\",\"dhcp_wait\":8,\"applies\":\"next_start\","
        "\"text\":\"Saved: from its next start the hub asks a DHCP server first and uses 192.168.50.20 if none "
        "answers within 8 s. Restart the hub to use it.\"}}");

    /* the fields are decoded: dhcp_wait as sent, whatever it holds (hub_api_hub_addr_parse() refuses it) */
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/hub_address address=10.0.0.5&dhcp=first&dhcp_wait=%31%32"));
    TEST_ASSERT_EQUAL_STRING("12", fake.addr_field[4]);

    /* clear: the build's way. Its fixed address, or no address of its own (a DHCP build) */
    fake.result.hub_addr = net_plan(HUB_API_NET_BUILD, "192.168.50.10", "255.255.255.0", NULL, 0);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/hub_address clear=1"));
    TEST_ASSERT_EQUAL_STRING("<absent>", fake.addr_field[0]);
    TEST_ASSERT_EQUAL_STRING("1", fake.addr_field[5]);
    has("\"mode\":\"build\",\"address\":\"192.168.50.10\",\"netmask\":\"255.255.255.0\",\"gateway\":\"0.0.0.0\","
        "\"dhcp_wait\":0,\"applies\":\"next_start\",\"text\":\"Cleared: from its next start the hub takes this "
        "firmware's fixed address 192.168.50.10. Restart the hub to use it.\"}}");
    fake.result.hub_addr = net_plan(HUB_API_NET_DHCP, NULL, NULL, NULL, 0);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/hub_address clear=1"));
    has("{\"ok\":true,\"mode\":\"dhcp\",\"address\":\"\",\"netmask\":\"\",\"gateway\":\"\",\"dhcp_wait\":0,"
        "\"applies\":\"next_start\",\"text\":\"Cleared: from its next start the hub asks a DHCP server for its "
        "address. Restart the hub to use it.\"}}");

    /* the refusals, hub_ctl's texts */
    fake_answers(HUB_API_ERR_BAD_ARG, "netmask: a contiguous mask from 255.0.0.0 to 255.255.255.252");
    fake.result.field = "netmask";
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/hub_address address=192.168.50.20&netmask=255.0.255.0"));
    has("\"error\":\"BAD_ARG\",\"message\":\"netmask: a contiguous mask from 255.0.0.0 to 255.255.255.252\","
        "\"field\":\"netmask\"}");
    fake_answers(HUB_API_ERR_SHOW_MODE, "");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    has("\"error\":\"SHOW_MODE\",\"message\":\"Show mode is on: leave show mode first.\"}");
    fake_answers(HUB_API_ERR_FILM_PLAYING, "A film is playing or starts within 10 s: change the hub's address "
                                          "between films.");
    fake.result.show_rule = "film";
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    has("\"error\":\"FILM_PLAYING\",\"message\":\"A film is playing or starts within 10 s: change the hub's "
        "address between films.\",\"rule\":\"film\"}");
    fake_answers(HUB_API_ERR_FILM_PLAYING, "The USB input carries sound: change the hub's address between films.");
    fake.result.show_rule = "sound";
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    has("between films.\",\"rule\":\"sound\"}");
    fake_answers(HUB_API_ERR_NO_CARD, "There is no microSD card in the hub: the address cannot be saved.");
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    has("\"error\":\"NO_CARD\",\"message\":\"There is no microSD card in the hub: the address cannot be saved.\"}");
    fake_answers(HUB_API_ERR_INVALID, "control.ini is larger than 4096 bytes: shorten it on a PC.");
    fake.result.line = 0;
    TEST_ASSERT_EQUAL(422, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    has("\"error\":\"INVALID\",\"message\":\"control.ini is larger than 4096 bytes: shorten it on a PC.\","
        "\"line\":0}");
    fake_answers(HUB_API_ERR_BUSY, "The microSD card is busy: try again.");
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    fake_answers(HUB_API_ERR_NOT_SUPPORTED, "This hub has no network.");
    TEST_ASSERT_EQUAL(501, ask("POST /api/v1/action/hub_address address=192.168.50.20"));
    has("\"error\":\"NOT_SUPPORTED\",\"message\":\"This hub has no network.\"}");
}

static void test_api_restart_action(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    fake_answers(HUB_API_OK, NULL);
    fake.result.restart_in_ms = 1000;
    fake.result.hub_addr = net_plan(HUB_API_NET_FIXED, "192.168.50.20", "255.255.255.0", NULL, 0);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/restart confirm=1"));
    TEST_ASSERT_EQUAL(HUB_API_CMD_RESTART, fake.rq.cmd);
    TEST_ASSERT_TRUE(fake.rq.confirmed);
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"restart_in_ms\":1000,\"next_start\":"
                             "{\"mode\":\"fixed\",\"address\":\"192.168.50.20\",\"netmask\":\"255.255.255.0\","
                             "\"gateway\":\"0.0.0.0\",\"dhcp_wait\":0},\"text\":\"The hub restarts in 1 s.\"}}",
                             answer);
    /* a second restart while one is due: the time left (rounded up to a second), and a way without an address */
    fake.result.restart_in_ms = 300;
    fake.result.hub_addr = net_plan(HUB_API_NET_DHCP, NULL, NULL, NULL, 0);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/restart confirm=1"));
    has("\"restart_in_ms\":300,\"next_start\":{\"mode\":\"dhcp\",\"address\":\"\",\"netmask\":\"\",\"gateway\":\"\","
        "\"dhcp_wait\":0},\"text\":\"The hub restarts in 1 s.\"}}");
    TEST_ASSERT_FALSE(fake.rq.on);

    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text, "%s", HUB_API_RESTART_CONFIRM_TEXT);
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/restart"));
    TEST_ASSERT_FALSE(fake.rq.confirmed);
    has("\"error\":\"CONFIRM_REQUIRED\",\"message\":\"On air: confirm first.\",\"confirm_text\":\"Restart the hub? "
        "Every broadcast and phone stream stops until the hub is back.\"}");
    fake_answers(HUB_API_ERR_SHOW_MODE, "");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/restart confirm=1"));
    fake_answers(HUB_API_ERR_FILM_PLAYING, "The USB input carries sound: restart the hub between films.");
    fake.result.show_rule = "sound";
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/restart confirm=1"));
    has("\"error\":\"FILM_PLAYING\",\"message\":\"The USB input carries sound: restart the hub between films.\","
        "\"rule\":\"sound\"}");

    /* without hub_ctl (a fake of the interface before `act`): not supported, nothing journaled by hub_ctl */
    TEST_ASSERT_EQUAL(0, fake.journals);
}

static void test_api_leave_show_mode_waits_for_the_hub(void)
{
    fake_reset(HUB_API_SHOW, 4);
    fake_answers(HUB_API_OK, NULL);
    fake.result.pending_id = 7;
    /* the snapshot after the action shows what waits */
    fake.snap.pending = (console_pending_t){7, HUB_API_CMD_SHOW_MODE, "Leave show mode", "cable hubctl", 60000};
    TEST_ASSERT_EQUAL(202, ask("POST /api/v1/action/show_mode on=0&confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":202,\"body\":{\"ok\":true,\"pending\":{\"id\":7,\"action\":\"show_mode\","
                             "\"what\":\"Leave show mode\",\"expires_ms\":60000}}}",
                             answer);
    TEST_ASSERT_FALSE(fake.rq.on);

    fake_answers(HUB_API_ERR_BUSY, "Another request waits for a confirmation on the hub.");
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/show_mode on=0"));
    has("\"error\":\"BUSY\",\"message\":\"Another request waits for a confirmation on the hub.\"}");
}

static void test_api_profile_loads(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "On air: confirm first.");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text,
             "Applying restarts Cinema INT and Cinema AD: their listeners lose sound for a few seconds.");
    fake.result.impact = HUB_API_IMPACT_AUDIO | HUB_API_IMPACT_BCAST;
    fake.result.restarts = 0x5;
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/profile_apply name=cinema.ini"));
    has("\"confirm_text\":\"Applying restarts Cinema INT and Cinema AD: their listeners lose sound for a few "
        "seconds.\",\"impact\":[\"audio\",\"bcast\"],\"restarts\":[1,3]}");
    TEST_ASSERT_EQUAL_STRING("cinema.ini", fake.rq.name);
    TEST_ASSERT_FALSE(fake.rq.confirmed);

    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "On air: confirm first."); /* not a profile: no impact */
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/stop"));
    TEST_ASSERT_NULL(strstr(answer, "impact"));

    fake_answers(HUB_API_ERR_INVALID, "profile.ini line 12: broadcast.2: board must be A or B");
    fake.result.line = 12;
    TEST_ASSERT_EQUAL(422, ask("POST /api/v1/action/reload_profile confirm=1"));
    has("\"error\":\"INVALID\",\"message\":\"profile.ini line 12: broadcast.2: board must be A or B\",\"line\":12}");

    fake_answers(HUB_API_ERR_NO_CARD, NULL);
    TEST_ASSERT_EQUAL(503, ask("POST /api/v1/action/reload_profile confirm=1"));
    has("There is no microSD card in the hub.");

    fake_answers(HUB_API_OK, NULL);
    fake.result.impact = HUB_API_IMPACT_LIVE | HUB_API_IMPACT_AUDIO;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"live\",\"audio\"],\"apply\":null}}", answer);
    fake.result.impact = HUB_API_IMPACT_BCAST;
    fake.result.apply_id = 4;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/profile_apply name=cinema.ini&confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"bcast\"],\"apply\":4}}", answer);
    TEST_ASSERT_TRUE(fake.rq.confirmed);
}

static void test_api_profile_files(void)
{
    fake_reset(HUB_API_SETUP, 4);
    fake_answers(HUB_API_OK, NULL);
    fake.result.bytes = 21;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/profile_save name=a.ini&text=%5Bshow%5D%0Aname+%3D+Secret%0A"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"bytes\":21}}", answer);
    TEST_ASSERT_EQUAL(HUB_API_CMD_PROFILE_SAVE, fake.rq.cmd);
    TEST_ASSERT_EQUAL_STRING("a.ini", fake.rq.name);
    TEST_ASSERT_EQUAL_STRING("[show]\nname = Secret\n", fake.rq.text);
    TEST_ASSERT_EQUAL(21, fake.rq.text_len);

    fake_answers(HUB_API_ERR_BAD_ARG, "File name: 1-32 letters, digits, - or _, ending in .ini.");
    fake.result.field = "name";
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/profile_save text=x"));
    has("\"field\":\"name\"");
    TEST_ASSERT_NULL(fake.rq.name); /* no name: hub_ctl refuses it */

    fake_answers(HUB_API_ERR_INVALID, "larger than 8192 bytes");
    TEST_ASSERT_EQUAL(422, ask("POST /api/v1/action/profile_save name=a.ini&text=x"));
    has("\"message\":\"larger than 8192 bytes\",\"line\":0}");

    /* a profile of 8192 bytes, URL-encoded (3 bytes each), fits the hub's request line */
    static char big[3 * HUB_STORAGE_PROFILE_MAX_BYTES + 64];
    int n = snprintf(big, sizeof big, "POST /api/v1/action/profile_save name=big.ini&text=");
    for (int i = 0; i < HUB_STORAGE_PROFILE_MAX_BYTES; i++) {
        memcpy(big + n, "%0A", 3);
        n += 3;
    }
    big[n] = '\0';
    fake_answers(HUB_API_OK, NULL);
    TEST_ASSERT_EQUAL(200, ask(big));
    TEST_ASSERT_EQUAL(HUB_STORAGE_PROFILE_MAX_BYTES, fake.rq.text_len);
}

static void test_api_profile_library_reads(void)
{
    fake_reset(HUB_API_SHOW, 4); /* reads are allowed in every state */
    snprintf(fake.snap.source, sizeof fake.snap.source, "cinema.ini");
    fake.n_files = 2;
    snprintf(fake.files[0].name, sizeof fake.files[0].name, "cinema.ini");
    fake.files[0].bytes = 812;
    snprintf(fake.files[1].name, sizeof fake.files[1].name, "gala_8ch.ini");
    fake.files[1].bytes = 1024;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/profiles"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"profiles\":[{\"name\":\"cinema.ini\",\"bytes\":812},"
                             "{\"name\":\"gala_8ch.ini\",\"bytes\":1024}],\"live_source\":\"cinema.ini\"}}",
                             answer);

    /* more files than the list holds: the first CONSOLE_PROFILES_MAX */
    fake.n_files = CONSOLE_PROFILES_MAX + 2;
    for (int i = 0; i < fake.n_files; i++) {
        snprintf(fake.files[i].name, sizeof fake.files[i].name, "p%02d.ini", i);
    }
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/profiles"));
    has("\"name\":\"p63.ini\"");
    TEST_ASSERT_NULL(strstr(answer, "p64.ini"));

    fake.list_err = HUB_API_ERR_NO_CARD;
    TEST_ASSERT_EQUAL(503, ask("GET /api/v1/profiles"));
    has("\"error\":\"NO_CARD\"");

    fake.read_text = "[show]\nname = \"Gala\"\n";
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/profiles/profile.ini"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":\"[show]\\nname = \\\"Gala\\\"\\n\"}", answer);
    TEST_ASSERT_EQUAL_STRING("read profile.ini", fake.who);

    fake.read_err = HUB_API_ERR_NOT_FOUND;
    TEST_ASSERT_EQUAL(404, ask("GET /api/v1/profiles/gone.ini"));
    has("\"message\":\"No profile gone.ini on the card.\"");
    fake.read_err = HUB_API_ERR_BAD_ARG;
    TEST_ASSERT_EQUAL(400, ask("GET /api/v1/profiles/..%2Fsecret"));
    has("\"field\":\"name\"");
    fake.read_err = HUB_API_ERR_INVALID;
    TEST_ASSERT_EQUAL(422, ask("GET /api/v1/profiles/huge.ini"));
    has("\"message\":\"huge.ini: larger than 8192 bytes\",\"line\":0}");
    fake.read_err = HUB_API_ERR_BUSY;
    TEST_ASSERT_EQUAL(503, ask("GET /api/v1/profiles/a.ini"));

    /* the largest file answer: 8192 bytes that all need escaping twice over fit the hub's buffer */
    static char crlf[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
    for (int i = 0; i < HUB_STORAGE_PROFILE_MAX_BYTES; i += 2) {
        crlf[i] = '\r';
        crlf[i + 1] = '\n';
    }
    fake.read_err = HUB_API_OK;
    fake.read_text = crlf;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/profiles/crlf.ini"));
    TEST_ASSERT_TRUE(strlen(answer) > 2 * HUB_STORAGE_PROFILE_MAX_BYTES);
    TEST_ASSERT_EQUAL(0, fake.calls);
}

static void test_api_lan_caller(void)
{
    /* hub_web answers the LAN with the same code and names its client */
    fake_reset(HUB_API_SETUP, 4);
    const hub_api_who_t lan = {.from = HUB_API_FROM_LAN, .client = "op-app/0.2", .addr = "192.168.50.20"};
    fake_answers(HUB_API_OK, NULL);
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE, &lan, "POST /api/v1/action/start"));
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2", fake.who);
    TEST_ASSERT_EQUAL(400, ask_as(&FAKE, &lan, "POST /api/v1/action/route broadcast=9&ch=1"));
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2 route broadcast=9 ch=1 -> BAD_ARG", fake.journal);
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE, NULL, "POST /api/v1/action/start")); /* NULL: the cable */
    TEST_ASSERT_EQUAL_STRING("cable hubctl", fake.who);
}

/* ------------------------------------------------------------------------- */
/* A hub without `act`: the interface of 2026-09-27 (hub_web's host test)       */
/* ------------------------------------------------------------------------- */

static char old_last[64];

static hub_api_err_t old_on_air(bool on)
{
    snprintf(old_last, sizeof old_last, "on_air %d", on);
    return HUB_API_OK;
}

static hub_api_err_t old_route(int i, int ch, int ch2, bool conf)
{
    snprintf(old_last, sizeof old_last, "route %d %d %d %d", i, ch, ch2, conf);
    return conf ? HUB_API_OK : HUB_API_ERR_CONFIRM_REQUIRED;
}

static hub_api_err_t old_reload(bool conf, char *err, size_t len)
{
    snprintf(err, len, "Applying changes what the broadcasts carry.");
    return conf ? HUB_API_OK : HUB_API_ERR_CONFIRM_REQUIRED;
}

static const console_hub_t OLD = {
    .snapshot = fake_snapshot,
    .set_on_air = old_on_air,
    .set_route = old_route,
    .reload = old_reload,
    .journal = f_journal,
};

static void test_api_without_act(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(200, ask_as(&OLD, NULL, "GET /api/v1/info"));
    has("\"profiles\":false,\"log\":false}");

    TEST_ASSERT_EQUAL(200, ask_as(&OLD, NULL, "POST /api/v1/action/route broadcast=2&ch=3&confirm=1"));
    TEST_ASSERT_EQUAL_STRING("route 1 3 -1 1", old_last);
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"route\":{\"ch\":3,\"ch2\":-1}}}", answer);
    TEST_ASSERT_EQUAL_STRING("cable hubctl route broadcast=2 ch=3 confirm=1 -> OK", fake.journal);
    TEST_ASSERT_EQUAL(409, ask_as(&OLD, NULL, "POST /api/v1/action/route broadcast=2&ch=3"));
    has("\"error\":\"CONFIRM_REQUIRED\",\"message\":\"On air: confirm first.\"");

    TEST_ASSERT_EQUAL(409, ask_as(&OLD, NULL, "POST /api/v1/action/reload_profile"));
    has("\"confirm_text\":\"Applying changes what the broadcasts carry.\"");
    TEST_ASSERT_EQUAL(200, ask_as(&OLD, NULL, "POST /api/v1/action/stop confirm=1"));
    TEST_ASSERT_EQUAL_STRING("on_air 0", old_last);

    /* what it has no member for */
    TEST_ASSERT_EQUAL(501, ask_as(&OLD, NULL, "POST /api/v1/action/routing_test on=1"));
    TEST_ASSERT_EQUAL(501, ask_as(&OLD, NULL, "POST /api/v1/action/profile_save name=a.ini&text=%5Bshow%5D%0A"));
    has("This hub has no profile library.");
    TEST_ASSERT_EQUAL_STRING("cable hubctl profile_save name=a.ini text=<7 bytes> -> NOT_SUPPORTED", fake.journal);
    TEST_ASSERT_EQUAL(501, ask_as(&OLD, NULL, "GET /api/v1/profiles"));
    TEST_ASSERT_EQUAL(501, ask_as(&OLD, NULL, "GET /api/v1/profiles/profile.ini"));
    /* now_playing needs hub_ctl: NOT_SUPPORTED (the player then tries about once a minute), no journal line */
    const int journals = fake.journals;
    TEST_ASSERT_EQUAL(501, ask_as(&OLD, NULL, "POST /api/v1/action/now_playing state=playing"));
    has("\"error\":\"NOT_SUPPORTED\"");
    TEST_ASSERT_NULL(strstr(answer, "profile library"));
    TEST_ASSERT_EQUAL(journals, fake.journals);
    TEST_ASSERT_EQUAL(0, fake.calls);
}

/* ------------------------------------------------------------------------- */
/* The log: hub_logtap's host build behind the fake hub                       */
/* ------------------------------------------------------------------------- */

static void *tap_mem;

static void tap_start(uint32_t ring, uint32_t head)
{
    logtap_reset();
    free(tap_mem);
    tap_mem = malloc(logtap_mem_size(ring, head));
    TEST_ASSERT_NOT_NULL(tap_mem);
    TEST_ASSERT_TRUE(logtap_init(tap_mem, ring, head));
}

static void tap_stop(void)
{
    logtap_reset();
    free(tap_mem);
    tap_mem = NULL;
}

/* One ESP_LOGx call with log v1: "L (ms) tag: " format "\n" in one vprintf. */
static void tap_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tap_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    logtap_vwrite(fmt, ap);
    va_end(ap);
}

static const console_hub_t FAKE_LOG = {
    .snapshot = fake_snapshot,
    .journal = f_journal,
    .act = fake_act,
    .profile_list = fake_list,
    .profile_read = fake_read,
    .log_started = hub_logtap_started,
    .log_end_seq = hub_logtap_end_seq,
    .log_tail_seq = hub_logtap_tail_seq,
    .log_read = hub_logtap_read,
};

/* n lines of about 100 bytes: "I (<i>) hub_ctl: line <i> ...". */
static void tap_lines(int from, int n)
{
    for (int i = from; i < from + n; i++) {
        tap_log("I (%d) hub_ctl: line %06d the quick brown fox jumps over the lazy dog, \"quoted\" and more\n", i,
                i);
    }
}

static size_t count(const char *s, const char *needle)
{
    size_t n = 0;
    for (const char *p = strstr(s, needle); p != NULL; p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

static void test_json_string_in_parts(void)
{
    char buf[64];
    json_w_t w;
    json_w_init(&w, buf, sizeof buf);
    json_w_arr_begin(&w);
    json_w_int(&w, 1);
    json_w_str_begin(&w);
    json_w_str_part(&w, "a\"b\nXYZ", 4); /* the first 4 bytes */
    json_w_str_part(&w, "c\0d", 3);      /* a NUL ends a part */
    json_w_str_end(&w);
    json_w_arr_end(&w);
    TEST_ASSERT_TRUE(json_w_ok(&w));
    TEST_ASSERT_EQUAL_STRING("[1,\"a\\\"b\\nc\"]", buf);
    TEST_ASSERT_EQUAL_size_t(sizeof buf - 1 - strlen(buf), json_w_room(&w));

    /* in pieces: the nesting and commas carry on after a restart */
    json_w_init(&w, buf, sizeof buf);
    json_w_arr_begin(&w);
    json_w_int(&w, 1);
    json_w_restart(&w);
    TEST_ASSERT_EQUAL_STRING("", buf);
    json_w_int(&w, 2);
    json_w_arr_end(&w);
    TEST_ASSERT_TRUE(json_w_ok(&w));
    TEST_ASSERT_EQUAL_STRING(",2]", buf);

    json_w_init(&w, buf, 4);
    json_w_str(&w, "long");
    TEST_ASSERT_EQUAL_size_t(0, json_w_room(&w));
}

static void test_api_log_not_supported(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    tap_stop(); /* the members are there, the tap is not running (no memory, log v2) */
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/info"));
    has("\"profiles\":true,\"log\":false}");
    TEST_ASSERT_EQUAL(501, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log?n=5"));
    has("\"error\":\"NOT_SUPPORTED\"");
    TEST_ASSERT_EQUAL(501, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log.txt"));
    TEST_ASSERT_EQUAL(501, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log?n=x")); /* NOT_SUPPORTED before n */
}

static void test_api_log_lines(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    tap_start(64 * 1024, 4096);
    tap_log("I (%lu) %s: %s\n", 1234UL, "hub_ctl", "journal: cable hubctl start -> OK");
    tap_log("W (%lu) %s: link down \"A\"\n", 1300UL, "hub_link");
    tap_log("E (1400) hub_storage: card failed\n");
    tap_log("a line without the prefix\n");

    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/info"));
    has("\"profiles\":true,\"log\":true}");

    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log?n=3"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"lines\":["
                             "{\"ms\":1300,\"level\":\"W\",\"tag\":\"hub_link\",\"msg\":\"link down \\\"A\\\"\"},"
                             "{\"ms\":1400,\"level\":\"E\",\"tag\":\"hub_storage\",\"msg\":\"card failed\"},"
                             "{\"ms\":0,\"level\":\"I\",\"tag\":\"\",\"msg\":\"a line without the prefix\"}]}}",
                             answer);
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log")); /* default 200: all four */
    TEST_ASSERT_EQUAL_size_t(4, count(answer, "\"ms\":"));
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log?n=1000"));
    TEST_ASSERT_EQUAL_size_t(4, count(answer, "\"ms\":"));

    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log.txt"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":\"I (1234) hub_ctl: journal: cable hubctl start -> OK\\n"
                             "W (1300) hub_link: link down \\\"A\\\"\\nE (1400) hub_storage: card failed\\n"
                             "a line without the prefix\\n\"}",
                             answer);

    /* n: 1..1000, as api_sim; checked before the log is read */
    const char *bad[] = {"0", "1001", "-1", "x", "", "5.5", "1e3"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char req[64];
        snprintf(req, sizeof req, "GET /api/v1/log?n=%s", bad[i]);
        TEST_ASSERT_EQUAL_MESSAGE(400, ask_as(&FAKE_LOG, NULL, req), req);
        has("\"error\":\"BAD_ARG\",\"message\":\"n: 1..1000\",\"field\":\"n\"");
    }
    TEST_ASSERT_EQUAL(0, fake.calls);
    TEST_ASSERT_EQUAL(0, fake.journals); /* reads are not journaled */
    tap_stop();
}

static void test_api_log_fits_the_buffer(void)
{
    /* console_api_answer_as() (hub_web's LAN answers): the newest lines that fit, valid JSON */
    fake_reset(HUB_API_ON_AIR, 4);
    tap_start(512 * 1024, 0);
    tap_lines(0, 3000);
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log?n=1000"));
    TEST_ASSERT_TRUE(strlen(answer) < sizeof answer);
    has("line 002999 ");
    TEST_ASSERT_NULL(strstr(answer, "line 002000 "));
    TEST_ASSERT_TRUE(count(answer, "\"ms\":") > 100);

    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LOG, NULL, "GET /api/v1/log.txt"));
    has("{\"status\":200,\"body\":\"# ");
    has(" earlier line(s) left out: the answer is full\\nI (");
    has("line 002999 the quick brown fox jumps over the lazy dog, \\\"quoted\\\" and more\\n\"}");
    TEST_ASSERT_NULL(strstr(answer, "line 000000 "));

    /* a buffer too small for even one line: the envelope alone */
    char small[160];
    char line[] = "GET /api/v1/log?n=5";
    TEST_ASSERT_EQUAL(200, console_api_answer(&FAKE_LOG, &scratch, line, small, sizeof small));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"lines\":[]}}", small);
    tap_stop();
}

/* A sink that keeps what it gets: the whole answer, its pieces, and a reader that goes away. */
static struct {
    char *buf;
    size_t len;
    size_t cap;
    int pieces;
    size_t largest;
    int stop_after; /* 0 = never */
} sink;

static bool sink_write(void *arg, const char *data, size_t len)
{
    TEST_ASSERT_EQUAL_PTR(&sink, arg);
    TEST_ASSERT_TRUE(sink.len + len < sink.cap);
    memcpy(sink.buf + sink.len, data, len);
    sink.len += len;
    sink.buf[sink.len] = '\0';
    sink.pieces++;
    sink.largest = len > sink.largest ? len : sink.largest;
    return sink.stop_after == 0 || sink.pieces < sink.stop_after;
}

static const console_sink_t SINK = {sink_write, &sink};

static int ask_to(const console_hub_t *hub, const char *req, size_t cap)
{
    static char line[256];
    static char buf[20480];
    TEST_ASSERT_TRUE(cap <= sizeof buf);
    if (sink.buf == NULL) {
        sink.cap = 4 * 1024 * 1024;
        sink.buf = malloc(sink.cap);
        TEST_ASSERT_NOT_NULL(sink.buf);
    }
    sink.len = 0;
    sink.buf[0] = '\0';
    sink.pieces = 0;
    sink.largest = 0;
    snprintf(line, sizeof line, "%s", req);
    return console_api_answer_to(hub, &CONSOLE_WHO_CABLE, &scratch, line, buf, cap, &SINK);
}

static void test_api_log_streamed(void)
{
    /* console_api_answer_to() (the cable): the whole log in pieces of at most the buffer */
    fake_reset(HUB_API_ON_AIR, 4);
    tap_start(512 * 1024, 32 * 1024);
    tap_lines(0, 5000);
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log.txt", 20480));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(sink.buf), "log.txt");
    TEST_ASSERT_TRUE(sink.pieces > 10);
    TEST_ASSERT_TRUE(sink.largest < 20480);
    TEST_ASSERT_EQUAL_INT(0, strncmp(sink.buf, "{\"status\":200,\"body\":\"I (0) hub_ctl: line 000000 ", 45));
    TEST_ASSERT_EQUAL_size_t(5000, count(sink.buf, " the quick brown fox"));
    printf("log.txt of 5000 lines: %u bytes in %d pieces\n", (unsigned)sink.len, sink.pieces);

    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log?n=1000", 20480));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(sink.buf), "log");
    TEST_ASSERT_EQUAL_size_t(1000, count(sink.buf, "\"ms\":"));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "{\"status\":200,\"body\":{\"lines\":[{\"ms\":4000,"));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "line 004999 "));

    /* lines the tap no longer holds: log.txt says so where they were (hub_logtap's comment) */
    tap_start(16 * 1024, 2048);
    tap_lines(0, 1000);
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log.txt", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    TEST_ASSERT_TRUE(sink.largest < CONSOLE_STREAM_MIN);
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, " line(s) not kept: the hub keeps the first and the last lines of a boot\\n"));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "line 000999 "));

    /* every byte escaped: the longest lines still fit the smallest buffer */
    tap_start(64 * 1024, 0);
    char msg[HUB_LOGTAP_MSG_MAX + 1];
    memset(msg, '"', HUB_LOGTAP_MSG_MAX);
    msg[HUB_LOGTAP_MSG_MAX] = '\0';
    for (int i = 0; i < 50; i++) {
        tap_log("W (%d) tag_of_31_bytes_xxxxxxxxxxxx: %s\n", i, msg);
    }
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log.txt", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log?n=50", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    TEST_ASSERT_EQUAL_size_t(50, count(sink.buf, "\"level\":\"W\""));

    /* a reader that goes away: the hub stops reading its log */
    sink.stop_after = 2;
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log.txt", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(2, sink.pieces);
    sink.stop_after = 0;

    /* every other answer: one piece, as console_api_answer_as() writes it; errors too */
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/status", 20480));
    TEST_ASSERT_EQUAL(1, sink.pieces);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL_STRING(answer, sink.buf);
    TEST_ASSERT_EQUAL(400, ask_to(&FAKE_LOG, "GET /api/v1/log?n=0", 20480));
    TEST_ASSERT_EQUAL(1, sink.pieces);
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "\"field\":\"n\""));
    /* a buffer below the minimum: the log as console_api_answer_as() fits it, in one piece */
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LOG, "GET /api/v1/log.txt", 2048));
    TEST_ASSERT_EQUAL(1, sink.pieces);
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    tap_stop();
    TEST_ASSERT_EQUAL(501, ask_to(&FAKE_LOG, "GET /api/v1/log.txt", 20480));
    TEST_ASSERT_EQUAL(1, sink.pieces);
}

/* A body sink: the status and kind `begin` got, then the body alone in `sink`. */
static struct {
    int begins;
    int status;
    bool text;
    bool nobody; /* begin answers false */
} head;

static bool body_begin(void *arg, int status, bool text)
{
    TEST_ASSERT_EQUAL_PTR(&sink, arg);
    TEST_ASSERT_EQUAL_MESSAGE(0, sink.pieces, "begin comes before the first byte");
    head.begins++;
    head.status = status;
    head.text = text;
    return !head.nobody;
}

static const console_body_sink_t BODY = {body_begin, sink_write, &sink};

static int ask_body(const console_hub_t *hub, const char *req, size_t cap)
{
    static char line[256];
    static char buf[20480];
    TEST_ASSERT_TRUE(cap <= sizeof buf);
    if (sink.buf == NULL) {
        sink.cap = 4 * 1024 * 1024;
        sink.buf = malloc(sink.cap);
        TEST_ASSERT_NOT_NULL(sink.buf);
    }
    sink.len = 0;
    sink.buf[0] = '\0';
    sink.pieces = 0;
    sink.largest = 0;
    head.begins = 0;
    snprintf(line, sizeof line, "%s", req);
    const int st = console_api_answer_body_to(hub, &CONSOLE_WHO_CABLE, &scratch, line, buf, cap, &BODY);
    TEST_ASSERT_EQUAL(1, head.begins);
    TEST_ASSERT_EQUAL(st, head.status);
    return st;
}

/* The body of the answer line ask() left in `answer`, as HTTP carries it. */
static const char *line_body(void)
{
    static char body[sizeof answer];
    const size_t n = strlen(answer);
    TEST_ASSERT_TRUE(n > CONSOLE_ANSWER_OVERHEAD);
    memcpy(body, answer + CONSOLE_ANSWER_OVERHEAD - 1, n - CONSOLE_ANSWER_OVERHEAD);
    body[n - CONSOLE_ANSWER_OVERHEAD] = '\0';
    return body;
}

static void test_api_body_only(void)
{
    /* console_api_answer_body_to() (a transport that sends the HTTP body itself): the status first,
     * then the body alone; text answers as text */
    fake_reset(HUB_API_ON_AIR, 4);
    tap_start(512 * 1024, 32 * 1024);
    tap_lines(0, 5000);

    /* JSON answers: what the cable's line has after "body":, in one piece; errors too */
    const char *same[] = {"GET /api/v1/status", "GET /api/v1/info", "GET /api/v1/profiles", "GET /api/v1/nothing",
                          "GET /api/v1/log?n=0", "BREW /coffee"};
    for (size_t i = 0; i < sizeof same / sizeof same[0]; i++) {
        const int st = ask_as(&FAKE_LOG, NULL, same[i]);
        TEST_ASSERT_EQUAL_MESSAGE(st, ask_body(&FAKE_LOG, same[i], CONSOLE_STREAM_MIN * 4), same[i]);
        TEST_ASSERT_FALSE(head.text);
        TEST_ASSERT_EQUAL(1, sink.pieces);
        TEST_ASSERT_EQUAL_STRING(line_body(), sink.buf);
    }
    fake_answers(HUB_API_OK, NULL);
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "POST /api/v1/action/start", 20480));
    TEST_ASSERT_EQUAL_STRING("{\"ok\":true}", sink.buf);
    TEST_ASSERT_EQUAL(1, fake.calls); /* once: the action is not run again for the body */

    /* a profile file: the text as it is */
    fake.read_text = "[show]\nname = \"Gala\"\n";
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/profiles/profile.ini", 20480));
    TEST_ASSERT_TRUE(head.text);
    TEST_ASSERT_EQUAL_STRING(fake.read_text, sink.buf);
    static char crlf[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
    for (int i = 0; i < HUB_STORAGE_PROFILE_MAX_BYTES; i += 2) {
        crlf[i] = '\r';
        crlf[i + 1] = '\n';
    }
    fake.read_text = crlf; /* the largest file, with the smallest buffer: it goes out from the scratch */
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/profiles/crlf.ini", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_PROFILE_MAX_BYTES, sink.len);
    TEST_ASSERT_EQUAL_STRING(crlf, sink.buf);
    fake.read_err = HUB_API_ERR_NOT_FOUND; /* a refusal is JSON */
    TEST_ASSERT_EQUAL(404, ask_body(&FAKE_LOG, "GET /api/v1/profiles/gone.ini", 20480));
    TEST_ASSERT_FALSE(head.text);
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "\"error\":\"NOT_FOUND\""));

    /* log.txt: the whole boot as text, nothing escaped, in pieces */
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/log.txt", 20480));
    TEST_ASSERT_TRUE(head.text);
    TEST_ASSERT_TRUE(sink.pieces > 10);
    TEST_ASSERT_TRUE(sink.largest < 20480);
    TEST_ASSERT_EQUAL_INT(0, strncmp(sink.buf, "I (0) hub_ctl: line 000000 the quick", 36));
    TEST_ASSERT_EQUAL_size_t(5000, count(sink.buf, " the lazy dog, \"quoted\" and more\n"));
    TEST_ASSERT_EQUAL_size_t(5000, count(sink.buf, "\n"));
    printf("log.txt body of 5000 lines: %u bytes in %d pieces\n", (unsigned)sink.len, sink.pieces);
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/log.txt", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE(sink.largest < CONSOLE_STREAM_MIN);
    TEST_ASSERT_EQUAL_size_t(5000, count(sink.buf, "\n"));

    /* the log as JSON: the object alone */
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/log?n=1000", CONSOLE_STREAM_MIN));
    TEST_ASSERT_FALSE(head.text);
    TEST_ASSERT_TRUE_MESSAGE(valid_json(sink.buf), "log");
    TEST_ASSERT_EQUAL_INT(0, strncmp(sink.buf, "{\"lines\":[{\"ms\":4000,", 21));
    TEST_ASSERT_EQUAL_size_t(1000, count(sink.buf, "\"ms\":"));
    TEST_ASSERT_TRUE(sink.pieces > 10);

    /* a reader that goes away, before the first byte or after a piece: the hub stops reading */
    head.nobody = true;
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/log.txt", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(0, sink.pieces);
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/status", 20480));
    TEST_ASSERT_EQUAL(0, sink.pieces);
    head.nobody = false;
    sink.stop_after = 2;
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/log.txt", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(2, sink.pieces);
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LOG, "GET /api/v1/log?n=1000", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(2, sink.pieces);
    sink.stop_after = 0;

    /* a buffer below the minimum: BUSY, as JSON; no tap: NOT_SUPPORTED, as JSON */
    TEST_ASSERT_EQUAL(503, ask_body(&FAKE_LOG, "GET /api/v1/log.txt", 2048));
    TEST_ASSERT_FALSE(head.text);
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "\"error\":\"BUSY\""));
    tap_stop();
    TEST_ASSERT_EQUAL(501, ask_body(&FAKE_LOG, "GET /api/v1/log.txt", 20480));
    TEST_ASSERT_FALSE(head.text);
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "\"error\":\"NOT_SUPPORTED\""));
    TEST_ASSERT_EQUAL(0, fake.journals);
}

/* ADR-0019 (control-api.md "Phone-only streams"): the mono 8-channel layout, phone streams 1, 2 and 4 in use */
static void fake_mono8_phones(void)
{
    fake_reset(HUB_API_ON_AIR, 8);
    show_profile_t *p = &fake.snap.profile;
    show_profile_default_mono8(p, "Cinema");
    hub_api_profile_routes(p, 8, fake.snap.route);
    p->phone[0] = (show_phone_stream_t){.enabled = true, .name = "Cinema CLEAR", .lang = "ell",
                                        .program_info = "Clear dialogue", .usb_channel = 4};
    p->phone[1] = (show_phone_stream_t){
        .enabled = true, .name = "Cinema EASY", .lang = "eng", .usb_channel = 5, .mix = true, .mix_with = 6};
    p->phone[3] = (show_phone_stream_t){.enabled = true,
                                        .name = "Cinema COMM",
                                        .lang = "eng",
                                        .program_info = "\xce\xa3\xcf\x87\xcf\x8c\xce\xbb\xce\xb9\xce\xb1", /* Greek */
                                        .usb_channel = 7,
                                        .group = {{239, 255, 20, 8}, 6000}};
    fake.snap.phone_streams = true; /* hub_ctl_get_phone_streams() */
    fake.snap.phone[0] = (hub_api_phone_live_t){.air = HUB_API_PHONE_ON_AIR, .copies = 12, .packets = 5000,
                                                .errors = 0};
    fake.snap.phone[1] = (hub_api_phone_live_t){.air = HUB_API_PHONE_WAITING, .copies = 0, .packets = 0, .errors = 0};
    fake.snap.phone[2] = (hub_api_phone_live_t){.air = HUB_API_PHONE_OFF, .copies = 0, .packets = 0, .errors = 0};
    fake.snap.phone[3] = (hub_api_phone_live_t){.air = HUB_API_PHONE_ON_AIR, .copies = 3, .packets = 4800, .errors = 2};
}

static void test_api_phone_streams_status(void)
{
    fake_mono8_phones();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    /* status.phone_streams right after broadcasts, routing_check right after it */
    has("\"finding\":null}],\"phone_streams\":[{\"index\":1,\"stream\":5,\"enabled\":true,\"name\":\"Cinema CLEAR\","
        "\"lang\":\"ell\",\"program_info\":\"Clear dialogue\",\"usb_channel\":4,\"mix\":false,\"mix_with\":0,"
        "\"group\":\"239.255.10.5:5012\",\"air\":\"on_air\",\"copies\":12},"
        "{\"index\":2,\"stream\":6,\"enabled\":true,\"name\":\"Cinema EASY\",\"lang\":\"eng\",\"program_info\":\"\","
        "\"usb_channel\":5,\"mix\":true,\"mix_with\":6,\"group\":\"239.255.10.6:5014\",\"air\":\"waiting\",\"copies\":0},"
        "{\"index\":3,\"stream\":7,\"enabled\":false,\"name\":\"\",\"lang\":\"\",\"program_info\":\"\",\"usb_channel\":6,"
        "\"mix\":false,\"mix_with\":0,\"group\":\"239.255.10.7:5016\",\"air\":\"off\",\"copies\":0},"
        "{\"index\":4,\"stream\":8,\"enabled\":true,\"name\":\"Cinema COMM\",\"lang\":\"eng\",\"program_info\":\""
        "\xce\xa3\xcf\x87\xcf\x8c\xce\xbb\xce\xb9\xce\xb1\",\"usb_channel\":7,\"mix\":false,\"mix_with\":0,"
        "\"group\":\"239.255.20.8:6000\",\"air\":\"on_air\",\"copies\":3}],\"routing_check\":");
    /* status.multicast.phone_streams at its end */
    has("\"phone_streams\":[{\"enabled\":true,\"packets\":5000,\"errors\":0},{\"enabled\":true,\"packets\":0,"
        "\"errors\":0},{\"enabled\":false,\"packets\":0,\"errors\":0},{\"enabled\":true,\"packets\":4800,\"errors\":2}]},"
        "\"tools\":");
    /* status.profile.phone_streams right after its broadcasts, multicast.phone_groups at that object's end */
    has("\"broadcast_id\":0}],\"phone_streams\":[{\"enabled\":true,\"name\":\"Cinema CLEAR\",\"lang\":\"ell\",\"program_info\":"
        "\"Clear dialogue\",\"usb_channel\":4,\"mix\":false,\"mix_with\":0},{\"enabled\":true,\"name\":\"Cinema EASY\"");
    has("\"mix_with\":0}],\"multicast\":{\"enabled\":");
    has(",\"phone_groups\":[\"239.255.10.5:5012\",\"239.255.10.6:5014\",\"239.255.10.7:5016\",\"239.255.20.8:6000\"]},"
        "\"presentation_ms\":0},\"profile_source\":");
    /* status.direct.per_phone_stream at its end */
    has("\"send_errors\":0,\"per_phone_stream\":[12,0,0,3]},\"microsd\":");
    TEST_ASSERT_EQUAL(3, count(answer, "\"phone_streams\":"));

    /* none in use (hub_ctl_get_phone_streams() false): none of the five, the status as before */
    fake.snap.phone_streams = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "phone_streams"));
    TEST_ASSERT_NULL(strstr(answer, "phone_groups"));
    TEST_ASSERT_NULL(strstr(answer, "per_phone_stream"));
    has("\"double_send\":true},\"presentation_ms\":0},");
    has("\"send_errors\":0},\"microsd\":");
}

static void test_api_phone_changes(void)
{
    fake_reset(HUB_API_ON_AIR, 8);
    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "On air: confirm first.");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text, "%s",
             "Applying updates Cinema CLEAR and Cinema FR on the phones: no Auracast broadcast restarts; phones "
             "playing a stream that is switched off lose it.");
    fake.result.impact = HUB_API_IMPACT_PHONE;
    fake.result.phone_changes = 0x5;
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/profile_apply name=film-2.ini"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":409,\"body\":{\"ok\":false,\"error\":\"CONFIRM_REQUIRED\",\"message\":"
                             "\"On air: confirm first.\",\"confirm_text\":\"Applying updates Cinema CLEAR and Cinema FR on "
                             "the phones: no Auracast broadcast restarts; phones playing a stream that is switched off "
                             "lose it.\",\"impact\":[\"phone\"],\"restarts\":[],\"phone_changes\":[1,3]}}",
                             answer);

    fake_answers(HUB_API_OK, NULL);
    fake.result.impact = HUB_API_IMPACT_BCAST | HUB_API_IMPACT_PHONE;
    fake.result.restarts = 0x1;
    fake.result.apply_id = 5;
    fake.result.phone_changes = 0x2;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/profile_apply name=film-2.ini&confirm=1"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"bcast\",\"phone\"],\"apply\":5,\"phone_changes\":[2]}}",
        answer);
    fake.result.impact = HUB_API_IMPACT_PHONE;
    fake.result.apply_id = 0;
    fake.result.phone_changes = 0x8;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"phone\"],\"apply\":null,\"phone_changes\":[4]}}", answer);

    /* none changing: no phone_changes (the answer as before); never for another action */
    fake.result.phone_changes = 0;
    fake.result.impact = HUB_API_IMPACT_AUDIO;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"audio\"],\"apply\":null}}", answer);
    fake.result.phone_changes = 0x1;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/stop confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true}}", answer);
}

/* U16 (control-api.md "Names between films in show mode"): SHOW_MODE with `rule` after `message` */
static void test_api_show_mode_rule(void)
{
    static const hub_api_show_names_t RULES[] = {HUB_API_SHOW_NAMES_NOT_ONLY, HUB_API_SHOW_NAMES_FILM,
                                                 HUB_API_SHOW_NAMES_SOUND};
    static const char *const REQ[] = {"POST /api/v1/action/profile_apply name=film-2.ini&confirm=1",
                                      "POST /api/v1/action/reload_profile confirm=1",
                                      "POST /api/v1/action/profile_save name=film-2.ini&text=x"};
    fake_reset(HUB_API_SHOW, 8);
    for (size_t k = 0; k < sizeof RULES / sizeof RULES[0]; k++) {
        fake_answers(HUB_API_ERR_SHOW_MODE, hub_api_show_names_text(RULES[k]));
        fake.result.show_rule = hub_api_show_names_rule(RULES[k]);
        TEST_ASSERT_EQUAL(409, ask(REQ[k]));
        char want[320];
        snprintf(want, sizeof want,
                 "{\"status\":409,\"body\":{\"ok\":false,\"error\":\"SHOW_MODE\",\"message\":\"%s\",\"rule\":\"%s\"}}",
                 hub_api_show_names_text(RULES[k]), hub_api_show_names_rule(RULES[k]));
        TEST_ASSERT_EQUAL_STRING(want, answer);
    }
    has("\"message\":\"Show mode is on: names change only between films, and the USB input carries sound.\","
        "\"rule\":\"sound\"}}");

    /* any other refusal in show mode: no rule (an empty one neither) */
    fake_answers(HUB_API_ERR_SHOW_MODE, "");
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/profile_delete name=film-2.ini"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":409,\"body\":{\"ok\":false,\"error\":\"SHOW_MODE\",\"message\":"
                             "\"Show mode is on: leave show mode first.\"}}",
                             answer);
    fake.result.show_rule = "";
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/start"));
    TEST_ASSERT_NULL(strstr(answer, "rule"));
}

/* ------------------------------------------------------------------------- */
/* The film audio plan and laptop-encoded streams (ADR-0023, ADR-0025)       */
/* ------------------------------------------------------------------------- */

/* As console_hub.c fills them from hub_ctl_get_laptop_input() and hub_ctl_get_plan(): the mono8 kit with the
 * laptop input on, K 4, phone streams 5 and 6 from the laptop, 7 off, 8 quiet (nothing usable came). */
static void fake_plan(void)
{
    fake_mono8_phones();
    fake.snap.plan_fields = true;
    fake.snap.laptop_input = (hub_api_laptop_input_t){.accepts = true, .port = 5100, .hub_encode_max = 4};
    for (int i = 0; i < HUB_API_STREAMS; i++) {
        fake.snap.stream[i] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_HUB, .health = HUB_API_HEALTH_OK};
    }
    fake.snap.stream[4] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_LAPTOP, .health = HUB_API_HEALTH_OK};
    fake.snap.stream[5] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_LAPTOP, .health = HUB_API_HEALTH_LATE};
    fake.snap.stream[6] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_OFF, .health = HUB_API_HEALTH_OK};
    fake.snap.stream[7] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_NONE, .health = HUB_API_HEALTH_MISSING};
    fake.snap.laptop = (hub_api_laptop_t){.on = true, .present = true, .placed = true, .hub_encode_max = 4,
                                          .capacity = 8, .handoffs = 1, .quiet_streams = 1u << 7};
    fake.snap.plan = (hub_api_plan_t){.planned = 7, .bitrate_kbps = 128, .complexity = 2,
                                      .reason = HUB_API_PLAN_CPU, .laptop = HUB_API_LAPTOP_OK};
    hub_api_plan_count(fake.snap.stream, HUB_API_STREAMS, &fake.snap.plan);
    fake.snap.profile.mcast_hub_encode_max = 4;
    fake.snap.profile.mcast_quality_kbps = 0;
    snprintf(fake.snap.profile.ui_lang, sizeof fake.snap.profile.ui_lang, "ell");
}

static void test_api_plan_info(void)
{
    fake_plan();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"profiles\":true,\"log\":false,\"show_plan\":true},\"usb_port\":");
    has("\"line\":{\"on\":0,\"max_copies\":0,\"frames\":0}},"
        "\"laptop_input\":{\"accepts\":true,\"port\":5100,\"hub_encode_max\":4}}}");
    /* the input off (the build, or the phone streams not running yet): port and K 0 */
    fake.snap.laptop_input = (hub_api_laptop_input_t){.accepts = false, .port = 5100, .hub_encode_max = 4};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"laptop_input\":{\"accepts\":false,\"port\":0,\"hub_encode_max\":0}}}");
    /* a hub of before (plan_fields false): neither, the info as before */
    fake.snap.plan_fields = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "show_plan"));
    TEST_ASSERT_NULL(strstr(answer, "laptop_input"));
}

static void test_api_plan_status(void)
{
    fake_plan();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    /* source and health at the end of each multicast stream, the laptop at the end of multicast */
    has("\"streams\":[{\"enabled\":true,\"packets\":0,\"errors\":0,\"source\":\"hub\",\"health\":\"ok\"},");
    has("\"phone_streams\":[{\"enabled\":true,\"packets\":5000,\"errors\":0,\"source\":\"laptop\",\"health\":\"ok\"},"
        "{\"enabled\":true,\"packets\":0,\"errors\":0,\"source\":\"laptop\",\"health\":\"late\"},"
        "{\"enabled\":false,\"packets\":0,\"errors\":0,\"source\":\"off\",\"health\":\"ok\"},"
        "{\"enabled\":true,\"packets\":4800,\"errors\":2,\"source\":\"none\",\"health\":\"missing\"}],"
        "\"laptop\":{\"on\":true,\"present\":true,\"placed\":true,\"hub_encode_max\":4,\"capacity\":8,"
        "\"hub_overload\":false,\"handoffs\":1,\"quiet_streams\":[8]}},\"tools\":");
    /* the profile's plan keys: K and quality at the end of its multicast, ui_lang after presentation_ms */
    has("\"phone_groups\":[\"239.255.10.5:5012\",\"239.255.10.6:5014\",\"239.255.10.7:5016\",\"239.255.20.8:6000\"],"
        "\"hub_encode_max\":4,\"quality\":\"auto\"},\"presentation_ms\":0,\"ui_lang\":\"ell\"},\"profile_source\":");
    /* status.plan at the very end */
    const char *tail = ",\"plan\":{\"streams\":7,\"planned\":7,\"hub_encoded\":4,\"laptop_encoded\":2,\"quiet\":1,"
                       "\"bitrate_kbps\":128,\"complexity\":2,\"quality\":\"auto\",\"reason\":\"cpu\",\"laptop\":\"ok\","
                       "\"text\":\"7 phone streams - 128 kbit/s (by stream count); 4 by the hub, 2 by the laptop, "
                       "1 quiet: no laptop frames.\"}}}";
    const size_t n = strlen(answer), t = strlen(tail);
    TEST_ASSERT_TRUE(n > t);
    TEST_ASSERT_EQUAL_STRING(tail, answer + n - t);

    /* a forced quality, no phone-only streams in use, the input off */
    fake.snap.profile.mcast_quality_kbps = 96;
    fake.snap.profile.ui_lang[0] = '\0';
    fake.snap.phone_streams = false;
    memset(&fake.snap.laptop, 0, sizeof fake.snap.laptop);
    fake.snap.plan = (hub_api_plan_t){.streams = 4, .planned = 4, .hub_encoded = 4, .bitrate_kbps = 96,
                                      .complexity = 2, .quality_kbps = 96, .reason = HUB_API_PLAN_FORCED};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"double_send\":true,\"hub_encode_max\":4,\"quality\":\"96\"},\"presentation_ms\":0,\"ui_lang\":\"\"},");
    has("\"source\":\"hub\",\"health\":\"ok\"}],\"laptop\":{\"on\":false,\"present\":false,\"placed\":false,"
        "\"hub_encode_max\":0,\"capacity\":0,\"hub_overload\":false,\"handoffs\":0,\"quiet_streams\":[]}},\"tools\":");
    has(",\"plan\":{\"streams\":4,\"planned\":4,\"hub_encoded\":4,\"laptop_encoded\":0,\"quiet\":0,\"bitrate_kbps\":96,"
        "\"complexity\":2,\"quality\":\"96\",\"reason\":\"forced\",\"laptop\":\"off\",\"text\":\"4 phone streams - "
        "96 kbit/s (set in the profile).\"}}}");

    /* a hub of before (plan_fields false): none of them, the status as before */
    fake.snap.plan_fields = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"source\":\""));
    TEST_ASSERT_NULL(strstr(answer, "\"laptop\""));
    TEST_ASSERT_NULL(strstr(answer, "\"plan\""));
    TEST_ASSERT_NULL(strstr(answer, "hub_encode_max"));
    TEST_ASSERT_NULL(strstr(answer, "ui_lang"));
    has("\"double_send\":true},\"presentation_ms\":0},");
}

/* ADR-0035 (control-api.md "The encoder card in the plan", "Is there a card"): the card up with sixteen streams */
static void fake_encoder_card(hub_api_encoder_state_t state)
{
    fake_plan();
    console_snapshot_t *s = &fake.snap;
    const bool up = state == HUB_API_ENCODER_UP;
    s->encoder_fields = true;
    s->encoder_card = true;
    s->plan = (hub_api_plan_t){.streams = up ? 16 : 8, .planned = 16, .hub_encoded = up ? 0 : 8, .bitrate_kbps = 128,
                               .complexity = 2, .reason = HUB_API_PLAN_CPU, .laptop = HUB_API_LAPTOP_OFF};
    s->card = (hub_api_plan_card_t){.card_encoded = up ? 16 : 0, .card_kbps = up ? 128 : 0, .air_rate_mbps = 6};
    s->encoder = (hub_api_encoder_t){.state = state, .channels = 16, .streams = s->card.card_encoded,
                                     .kbps = s->card.card_kbps, .load_permille = up ? 420 : 0,
                                     .losses = state == HUB_API_ENCODER_LOST ? 1 : 0};
}

static void test_api_encoder_card(void)
{
    fake_encoder_card(HUB_API_ENCODER_UP);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"show_plan\":true,\"encoder_card\":true},\"usb_port\":"); /* at the end of features */
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    /* status.plan: the three fields after text, the line names the card's share */
    has(",\"plan\":{\"streams\":16,\"planned\":16,\"hub_encoded\":0,\"laptop_encoded\":0,\"quiet\":0,"
        "\"bitrate_kbps\":128,\"complexity\":2,\"quality\":\"auto\",\"reason\":\"cpu\",\"laptop\":\"off\","
        "\"text\":\"16 phone streams - 128 kbit/s (by stream count); 16 by the encoder card.\","
        "\"card_encoded\":16,\"card_kbps\":128,\"air_rate_mbps\":6,"
        "\"air_permille\":0,\"air_over\":false,\"air_since_ms\":0}}}");
    /* status.multicast.encoder: the last field of multicast */
    has("\"hub_overload\":false,\"handoffs\":1,\"quiet_streams\":[8]},\"encoder\":{\"state\":\"up\",\"channels\":16,"
        "\"streams\":16,\"kbps\":128,\"load_permille\":420,\"losses\":0}},\"tools\":");
    TEST_ASSERT_TRUE(valid_json(answer));

    /* the airtime guard at 6 Mbit/s (control-api.md "The airtime guard in the plan"): 64 kbit/s, 35.4 %, OVER */
    fake.snap.card.card_kbps = 64;
    fake.snap.card.air_permille = 354;
    fake.snap.card.air_over = true;
    fake.snap.card.air_since_ms = 86420;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"card_encoded\":16,\"card_kbps\":64,\"air_rate_mbps\":6,\"air_permille\":354,\"air_over\":true,"
        "\"air_since_ms\":86420}}}");
    TEST_ASSERT_TRUE(valid_json(answer));

    /* lost: the hub's streams 1..8, nothing from the card, one loss */
    fake_encoder_card(HUB_API_ENCODER_LOST);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"encoder\":{\"state\":\"lost\",\"channels\":16,\"streams\":0,\"kbps\":0,\"load_permille\":0,\"losses\":1}},");
    has("\"text\":\"8 phone streams - 128 kbit/s (by stream count).\",\"card_encoded\":0,"
        "\"card_kbps\":0,\"air_rate_mbps\":6,\"air_permille\":0,\"air_over\":false,\"air_since_ms\":0}}}");

    /* a firmware without the card's code: the fields of plan stay (zeros, the line as before), no flag, no object */
    fake_encoder_card(HUB_API_ENCODER_UP);
    fake.snap.encoder_card = false;
    fake.snap.card = (hub_api_plan_card_t){0};
    fake.snap.plan = (hub_api_plan_t){.streams = 4, .planned = 4, .hub_encoded = 4, .bitrate_kbps = 64,
                                      .complexity = 2, .reason = HUB_API_PLAN_BUILD};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "encoder_card"));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"encoder\""));
    has("\"text\":\"4 phone streams - 64 kbit/s (this firmware's fixed rate).\",\"card_encoded\":0,"
        "\"card_kbps\":0,\"air_rate_mbps\":0,\"air_permille\":0,\"air_over\":false,\"air_since_ms\":0}}}");

    /* a fake of before (encoder_fields false): none of it, the plan ends at text */
    fake.snap.encoder_fields = false;
    fake.snap.encoder_card = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "encoder_card"));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"encoder\""));
    TEST_ASSERT_NULL(strstr(answer, "card_encoded"));
    has("this firmware's fixed rate).\"}}}");
}

/* ADR-0020's sixteen versions (control-api.md "The profile's plan keys" > "On the hub", 2026-10-07): the 16-channel
 * card, four broadcasts and twelve phone-only streams on USB 5..16, the plan's fields */
static void fake_mono16_phones(void)
{
    fake_reset(HUB_API_ON_AIR, 8);
    console_snapshot_t *s = &fake.snap;
    s->usb_channels = 16;
    s->usb_card = "Inclusia Hub 16ch";
    show_profile_default_mono16(&s->profile, "Cinema");
    hub_api_profile_routes(&s->profile, 16, s->route);
    s->profile.mcast.enabled = true;
    s->mcast.running = true;
    for (int c = ROUTER_MAX_IN_CH; c < ROUTER_MAX_IN_CH_ALL; c++) { /* USB 9..16 from audio_hub's in16_* */
        s->in[c] = (console_meter_t){-30.0f, -15.5f, -12.0f, (uint32_t)c, false, false};
    }
    s->phone_streams = true; /* hub_ctl_get_phone_streams_all() */
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        show_phone_stream_t *ph = &s->profile.phone[i];
        ph->enabled = true;
        snprintf(ph->name, sizeof ph->name, "Cinema P%d", i + 1);
        snprintf(ph->lang, sizeof ph->lang, "eng");
        s->phone[i] = (hub_api_phone_live_t){.air = HUB_API_PHONE_ON_AIR, .copies = (uint16_t)(i + 1),
                                             .packets = 1000u + (uint32_t)i, .errors = 0};
    }
    s->plan_fields = true;
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        s->stream[i] = (hub_api_stream_src_t){.source = i < 8 ? HUB_API_SOURCE_HUB : HUB_API_SOURCE_LAPTOP,
                                              .health = HUB_API_HEALTH_OK};
    }
    s->stream[15] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_NONE, .health = HUB_API_HEALTH_MISSING};
    s->laptop = (hub_api_laptop_t){.on = true, .present = true, .placed = true, .hub_encode_max = 8,
                                   .capacity = 8, .quiet_streams = 1u << 15};
    s->plan = (hub_api_plan_t){.planned = 16, .bitrate_kbps = 64, .complexity = 2, .reason = HUB_API_PLAN_BUILD,
                               .laptop = HUB_API_LAPTOP_OK};
    hub_api_plan_count(s->stream, HUB_API_STREAMS_ALL, &s->plan);
}

static void test_api_phone_streams_twelve(void)
{
    fake_mono16_phones();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"usb_channels\":16,");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    /* sixteen USB inputs, USB 9..16 with their own meters */
    has("\"usb\":{\"mounted\":true,\"state\":\"streaming\",\"channels\":16,");
    TEST_ASSERT_NULL(strstr(answer, "{\"ch\":16,"));
    has("{\"ch\":15,\"rms_dbfs\":-30.0,\"peak_dbfs\":-15.5,\"hold_dbfs\":-12.0,\"clips\":15,");
    /* twelve entries in each of the five arrays: index 1..12, streams 5..16, groups up to 239.255.10.16:5034 */
    TEST_ASSERT_EQUAL(4 + 12, count(answer, "\"index\":")); /* the broadcasts' four, then the phone streams' */
    has("{\"index\":12,\"stream\":16,\"enabled\":true,\"name\":\"Cinema P12\",\"lang\":\"eng\",\"program_info\":\"\","
        "\"usb_channel\":15,\"mix\":false,\"mix_with\":0,\"group\":\"239.255.10.16:5034\",\"air\":\"on_air\","
        "\"copies\":12}],\"routing_check\":");
    has("{\"enabled\":true,\"packets\":1011,\"errors\":0,\"source\":\"none\",\"health\":\"missing\"}],"
        "\"laptop\":{\"on\":true,\"present\":true,\"placed\":true,\"hub_encode_max\":8,\"capacity\":8,"
        "\"hub_overload\":false,\"handoffs\":0,\"quiet_streams\":[16]}},\"tools\":");
    has("{\"enabled\":true,\"packets\":1004,\"errors\":0,\"source\":\"laptop\",\"health\":\"ok\"},");
    has("\"239.255.10.15:5032\",\"239.255.10.16:5034\"],\"hub_encode_max\":0,");
    TEST_ASSERT_EQUAL(12 * 2, count(answer, "\"name\":\"Cinema P")); /* status and profile */
    has("\"per_phone_stream\":[1,2,3,4,5,6,7,8,9,10,11,12]},\"microsd\":");
    has(",\"plan\":{\"streams\":16,\"planned\":16,\"hub_encoded\":8,\"laptop_encoded\":7,\"quiet\":1,");

    /* none in use: none of the fields, on this card too */
    fake.snap.phone_streams = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "phone_streams"));
    TEST_ASSERT_NULL(strstr(answer, "per_phone_stream"));
}

static void test_api_phone_streams_four_or_twelve(void)
{
    /* the 8-channel card with phone streams 5..12 unused: the four of before, plan fields or not */
    fake_plan();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL(4 + 4, count(answer, "\"index\":"));
    has("\"per_phone_stream\":[12,0,0,3]},");
    /* phone stream 11 named (in use, not enabled): all twelve */
    snprintf(fake.snap.profile.phone[6].name, sizeof fake.snap.profile.phone[6].name, "Cinema DE");
    fake.snap.phone[6] = (hub_api_phone_live_t){.air = HUB_API_PHONE_OFF, .copies = 0, .packets = 0, .errors = 0};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL(4 + 12, count(answer, "\"index\":"));
    has("{\"index\":7,\"stream\":11,\"enabled\":false,\"name\":\"Cinema DE\",");
    has("\"per_phone_stream\":[12,0,0,3,0,0,0,0,0,0,0,0]},");
    /* a hub of before (no plan fields): four, as every client written before expects */
    fake.snap.plan_fields = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL(4 + 4, count(answer, "\"index\":"));
    TEST_ASSERT_NULL(strstr(answer, "Cinema DE"));

    /* phone_changes name streams 1..12 (bits 0..11) */
    fake_answers(HUB_API_OK, NULL);
    fake.result.impact = HUB_API_IMPACT_PHONE;
    fake.result.phone_changes = 0x881;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"phone\"],\"apply\":null,\"phone_changes\":[1,8,12]}}",
        answer);
}

/* the 16-channel card with every text of the twelve phone streams and the four broadcasts at its longest and
 * escaped, every counter at its largest (test_api_status_largest_sixteen, test_api_captions_largest) */
static void fake_largest_sixteen(void)
{
    fake_mono16_phones();
    fake.snap.profile.mode = SHOW_MODE_SHOW;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &fake.snap.profile.bcast[i];
        memset(b->name, '"', sizeof b->name - 1);
        b->name[sizeof b->name - 1] = '\0';
        memset(b->program_info, '"', sizeof b->program_info - 1);
        b->program_info[sizeof b->program_info - 1] = '\0';
        fake.snap.finding[i] = (hub_api_finding_t){.kind = HUB_API_FINDING_MIX_NOT_PAIR, .ch = 2, .ch2 = 3, .other = -1,
                                                   .sug_ch = -1, .sug_ch2 = -1, .dismissed = true};
    }
    memset(fake.snap.profile.name, '"', sizeof fake.snap.profile.name - 1);
    fake.snap.profile.name[sizeof fake.snap.profile.name - 1] = '\0';
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        memset(fake.snap.tx[i].last_event, '\x01', sizeof fake.snap.tx[i].last_event);
        fake.snap.tx[i].status.slot_count = LINK_MAX_SLOTS;
    }
    memset(fake.snap.source, '"', sizeof fake.snap.source);
    fake.snap.apply = (console_apply_t){.id = 4294967295u, .started_ms = 4294967295u, .finished_ms = 4294967295u,
                                        .board = {"rejected", "rejected"}};
    memset(fake.snap.apply.what, '"', sizeof fake.snap.apply.what);
    fake.snap.pending = (console_pending_t){.id = 4294967295u, .cmd = HUB_API_CMD_SHOW_MODE, .expires_ms = 60000};
    memset(fake.snap.pending.what, '"', sizeof fake.snap.pending.what);
    memset(fake.snap.pending.who, '\x01', sizeof fake.snap.pending.who);
    fake.snap.result_id = 4294967295u;
    fake.snap.result = "confirmed";
    fake.snap.direct = (hub_api_direct_t){.on = true, .port = 65535, .copies = 65535, .peak = 65535, .cap = 65535,
                                          .full = true, .per_broadcast = {65535, 65535, 65535, 65535},
                                          .accepted = 4294967295u, .refused = 4294967295u, .refused_full = 4294967295u,
                                          .expired = 4294967295u, .send_errors = 4294967295u};
    for (int c = 0; c < ROUTER_MAX_IN_CH_ALL; c++) {
        fake.snap.in[c] = (console_meter_t){-120.5f, -120.5f, -120.5f, 4294967295u, true, true};
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        show_phone_stream_t *ph = &fake.snap.profile.phone[i];
        memset(ph->name, '"', sizeof ph->name - 1);
        ph->name[sizeof ph->name - 1] = '\0';
        memset(ph->program_info, '"', sizeof ph->program_info - 1);
        ph->program_info[sizeof ph->program_info - 1] = '\0';
        ph->mix = true;
        ph->mix_with = 14;
        ph->group = (show_mcast_group_t){{255, 255, 255, 255}, 65535};
        fake.snap.phone[i] = (hub_api_phone_live_t){.air = HUB_API_PHONE_WAITING, .copies = 65535,
                                                    .packets = 4294967295u, .errors = 4294967295u};
    }
    /* the panel's fields at their largest (2026-11-03) */
    fake.snap.panel_fields = true;
    fake.snap.change_count = 4294967295u;
    fake.snap.panel = (hub_api_panel_t){.present = false, .last_ms = INT32_MAX};
    fake.snap.querier = (hub_api_querier_t){.state = 1}; /* "standby", the longest state; its line at its byte limit */
    memset(fake.snap.querier.text, 'q', sizeof fake.snap.querier.text - 1);
    fake.snap.encoder_ended = 0xFFFFu;
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        fake.snap.encoder_late[i] = 4294967295u;
    }
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        fake.snap.stream[i] = (hub_api_stream_src_t){.source = HUB_API_SOURCE_LAPTOP,
                                                     .health = HUB_API_HEALTH_UNMAPPED};
    }
    fake.snap.laptop = (hub_api_laptop_t){.on = true, .present = true, .placed = true, .hub_overload = true,
                                          .hub_encode_max = 255, .capacity = 255, .handoffs = 4294967295u,
                                          .quiet_streams = 0xFFFFFFFFu};
    fake.snap.plan = (hub_api_plan_t){.streams = 255, .planned = 255, .hub_encoded = 255, .laptop_encoded = 255,
                                      .quiet = 255, .bitrate_kbps = 65535, .complexity = 255, .quality_kbps = 65535,
                                      .reason = HUB_API_PLAN_BUILD, .laptop = HUB_API_LAPTOP_UNMAPPED};
    fake.snap.profile.mcast_hub_encode_max = 255;
    fake.snap.profile.mcast_quality_kbps = 255;
    memset(fake.snap.profile.ui_lang, 'x', sizeof fake.snap.profile.ui_lang);
    /* ADR-0028: status.audio and status.load, every number at its largest, each stream shared */
    fake.snap.audio_fields = true;
    const hub_api_block_t blk = {.block_us = 4294967295u, .in_us = 4294967295u, .trim_us = 4294967295u,
                                 .route_us = 4294967295u, .taps_us = 4294967295u, .delay_us = 4294967295u,
                                 .tap_us = 4294967295u, .cause = "delay line", .tap = "local stream",
                                 .at_ms = 4294967295u};
    /* designated, so that fields added at the end of hub_api_stall_t (p4-ctl 2026-11-05) leave this as it is; followed
     * without the alarm (2026-11-05): the note, longer than the BEHIND line, and "alarm":false, the longest */
    fake.snap.stall = (hub_api_stall_t){.worst = blk, .now = blk, .blocks_per_s = 198, .load_pct = 255,
                                        .behind_s = 4294967295u, .slow_blocks = 4294967295u,
                                        .late_blocks = 4294967295u, .held_max_us = 4294967295u, .lean = true,
                                        .lean_s = 4294967295u, .followed = true, .alarm = false};
    fake.snap.load_fields = true;
    fake.snap.load = (hub_api_load_t){.cycle_pct = 255, .margin_pct = 255, .streams_with_sound = 255, .shared = 255,
                                      .asleep = 255, .not_sent = 255, .lost = 4294967295u, .short_ = true,
                                      .saving = true};
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        fake.snap.sound[i] = 4; /* not_sent, the longest name */
        fake.snap.shared_with[i] = 16;
    }
    fake.snap.tap_overruns = fake.snap.late_blocks = fake.snap.log_lines_lost = 4294967295u;
    /* ADR-0034: status.listeners with the longest line (every count at its largest) */
    fake.snap.listeners_fields = true;
    fake.snap.listeners_supported = true;
    fake.snap.listeners = (hub_api_lsn_summary_t){.on = true, .totals = {65535, 65535, 65535, 65535, 65535, 65535,
                                                                         4294967295u, 4294967295u, 4294967295u}};
    hub_api_lsn_text(&fake.snap.listeners.totals, true, fake.snap.listeners.text, sizeof fake.snap.listeners.text);
    /* the Auracast chain (2026-10-24): every number at its largest, the longest names and line, six slots a board */
    char msg[160];
    fake.snap.chain_fields = true;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_chan_map_set("1,13", &fake.snap.chan_map, msg, sizeof msg));
    fake.snap.chan_map.applied = HUB_API_CHAN_APPLIED_WAITING;
    /* the hub's address (2026-10-26): status.network with the longest addresses, a saved next start and its line */
    fake.snap.net_fields = true;
    fake.snap.net_supported = true;
    fake.snap.network = (hub_api_net_t){.now = {.mode = HUB_API_NET_DHCP_FIRST, .dhcp_wait_s = 120},
                                        .link_up = true,
                                        .ip = ip4("255.255.255.253"),
                                        .netmask = ip4("255.255.255.252"),
                                        .gw = ip4("255.255.255.254"),
                                        .from = HUB_API_NET_FROM_SETTING,
                                        .since_ms = 4294967295u,
                                        .has_next = true,
                                        .next = {.mode = HUB_API_NET_DHCP_FIRST, .ip = ip4("255.255.255.253"),
                                                 .netmask = ip4("255.255.255.252"), .gw = ip4("255.255.255.254"),
                                                 .dhcp_wait_s = 120}};
    const hub_api_path_t far = {.latency_us = 4294967295u, .source = HUB_API_PATH_ESTIMATE, .stored = true,
                                .delay_us = 4294967295u, .late_us = 4294967295u};
    fake.snap.presentation = (hub_api_presentation_t){.presentation_ms = 65535, .announced_ms = 65535, .paths = true,
                                                      .auracast = far, .local = far, .changing = true};
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        link_status_t *st = &fake.snap.tx[i].status;
        memset(st->chan_map, 0xff, sizeof st->chan_map);
        st->chan_map_hci = 255;
        st->level_window_ms = 65535;
        st->health_count = LINK_MAX_HEALTH;
        for (unsigned k = 0; k < LINK_MAX_HEALTH; k++) {
            st->health[k] = (link_slot_health_t){LINK_HEALTH_SOURCE_NONE, LINK_IN_NO_CLOCK, -1200, -1200, 0x0f,
                                                 4294967295u};
        }
    }
    /* ADR-0035: the encoder card's fields at their largest (the line with all four kinds is 139 bytes) */
    fake.snap.encoder_fields = true;
    fake.snap.encoder_card = true;
    fake.snap.card = (hub_api_plan_card_t){.card_encoded = 255, .card_kbps = 65535, .air_rate_mbps = 255,
                                           .air_permille = 65535, .air_over = true, .air_since_ms = 4294967295u};
    fake.snap.encoder = (hub_api_encoder_t){.state = HUB_API_ENCODER_LOST, .channels = 255, .streams = 255,
                                            .kbps = 65535, .load_permille = 65535, .losses = 4294967295u};
    /* each version's role (2026-10-29): the longest name on all 32 version objects, original_lang without its NUL */
    fake.snap.ad_fields = true;
    memset(fake.snap.roles.role, HUB_API_ROLE_COMMENTARY, sizeof fake.snap.roles.role);
    memset(fake.snap.roles.original_lang, 'x', sizeof fake.snap.roles.original_lang);
    /* stereo and the line out (ADR-0036, 2026-11-02): every version false / -1 (one byte longer than true, as long as
     * a right channel 10..15), the longest capacity line, the longest line out: a name of 32 quotes, -60 dB */
    fake.snap.stereo_fields = true;
    hub_api_stereo_mono(&fake.snap.stereo);
    fake.snap.stereo.cap = (hub_api_stereo_cap_t){.phone_streams = 16, .broadcasts = 4};
    /* the panel's mono_reason (2026-11-03) on every stream, the longest name; with the versions' "false" above this is
     * 32 bytes more than a real hub can write (a stream with a reason was announced stereo: "true") */
    memset(fake.snap.stereo.mono_reason, HUB_API_MONO_NO_LINK_CHANNEL, sizeof fake.snap.stereo.mono_reason);
    snprintf(fake.snap.hub_id, sizeof fake.snap.hub_id, "inclusia-a1b2c3d4e5f6");
    fake.snap.line_info = (hub_api_line_out_info_t){.present = true, .kind = HUB_API_LINE_KIND_STEREO, .outputs = 2,
                                                    .level = true};
    memset(fake.snap.line_info.chip, 'C', sizeof fake.snap.line_info.chip - 1);
    fake.snap.line_now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_STREAM, .stream = 16,
                                              .usb_channel = 14, .usb_channel_r = 15, .level_db = -60};
    memset(fake.snap.line_now.name, '"', sizeof fake.snap.line_now.name - 1);
    /* the hall's own pair (2026-11-04): status.profile.line_out at its longest, 108 bytes: source "stream" (longer
     * than "usb" by more than a USB channel 10..15 is longer than -1), stream 16, level_db null (one byte more than -60) */
    fake.snap.hall_fields = true;
    fake.snap.profile.line_out = (show_line_out_t){.source = SHOW_LINE_SRC_STREAM, .stream = 16,
                                                   .usb_channel = SHOW_LINE_NONE, .usb_channel_r = SHOW_LINE_NONE,
                                                   .other_usb_channel = SHOW_LINE_SAME,
                                                   .other_usb_channel_r = SHOW_LINE_SAME};
}

/* every text at its byte limit but none escaped (a show's names and texts) */
static void fake_texts_not_escaped(void)
{
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        memset(fake.snap.profile.phone[i].name, 'N', sizeof fake.snap.profile.phone[i].name - 1);
        memset(fake.snap.profile.phone[i].program_info, 'P', sizeof fake.snap.profile.phone[i].program_info - 1);
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        memset(fake.snap.profile.bcast[i].name, 'N', sizeof fake.snap.profile.bcast[i].name - 1);
        memset(fake.snap.profile.bcast[i].program_info, 'P', sizeof fake.snap.profile.bcast[i].program_info - 1);
    }
    memset(fake.snap.line_now.name, 'N', sizeof fake.snap.line_now.name - 1);
}

static void test_api_status_largest_sixteen(void)
{
    /* it still fits the cable's and hub_web's answers with the largest now_playing */
    fake_largest_sixteen();
    static char big[32768];
    static char req[32];
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(big), big);
    TEST_ASSERT_NOT_NULL(strstr(big, "\"encoder\":{\"state\":\"lost\",\"channels\":255,\"streams\":255,"
                                    "\"kbps\":65535,\"load_permille\":65535,\"losses\":4294967295}"));
    const size_t n = strlen(big);
    printf("largest status answer, sixteen versions: %u bytes; hub_web's event tick of it %u bytes\n", (unsigned)n,
           (unsigned)(n + 2 * np_largest_len() + 64));
    /* ... with the panel's fields (2026-11-03) at their largest, mono_reason on all sixteen streams included (512 bytes
     * of the 960): inside the 32 KB answers of the cable and hub_web with the largest now_playing written, no longer
     * with CONSOLE_NOW_PLAYING_JSON_MAX's room nor inside CONSOLE_STATUS_JSON_MAX (below: at most four reasons).
     * hub_web's event tick of it (a second copy of the now_playing written, np_largest_len(), and its two prefixes)
     * does not fit and answers 503 BUSY, as console_api.h says; with a show's texts it fits (below) */
    TEST_ASSERT_TRUE(n + np_largest_len() <= 32768);
    TEST_ASSERT_EQUAL(4 + 12, count(big, "\"channels\":1,\"mono_reason\":\"no_link_channel\"}"));
    TEST_ASSERT_EQUAL(4 + 12, count(big, "\"index\":"));
    TEST_ASSERT_EQUAL(2 * (4 + 12), count(big, "\"role\":\"commentary\"}"));
    TEST_ASSERT_EQUAL(2 * (4 + 12), count(big, "\"stereo\":false,\"usb_channel_r\":-1"));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"level_db\":-60,\"muted\":false,\"text\":\"Line out: \\\""));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"original_lang\":\"xxxx\",\"auracast_layout\":\"A\",\"line_out\":{\"source\":"
                                    "\"stream\",\"stream\":16,\"usb_channel\":-1,\"usb_channel_r\":-1,\"mono\":false,"
                                    "\"level_db\":null}},\"profile_source\":"));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"quiet_streams\":[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16]}"));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"encoder_late\":[4294967295,4294967295,4294967295,4294967295,4294967295,"));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"panel\":{\"present\":false,\"last_ms\":2147483647},\"change_count\":4294967295}"));

    /* CONSOLE_STATUS_JSON_MAX: the same status with at most four streams that have a mono_reason (every text escaped),
     * and with CONSOLE_NOW_PLAYING_JSON_MAX's room inside the 32 KB answers */
    memset(fake.snap.stereo.mono_reason + 4, HUB_API_MONO_NONE, sizeof fake.snap.stereo.mono_reason - 4);
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    TEST_ASSERT_EQUAL(4, count(big, "\"mono_reason\""));
    printf("largest status answer, sixteen versions, four mono_reason: %u bytes\n", (unsigned)strlen(big));
    TEST_ASSERT_TRUE(strlen(big) < CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD);
    TEST_ASSERT_TRUE(strlen(big) + CONSOLE_NOW_PLAYING_JSON_MAX + CONSOLE_ANSWER_OVERHEAD <= 32768);
    /* hub_web.c's second static assert (its event buffer: the constant, CONSOLE_NOW_PLAYING_JSON_MAX, both event
     * prefixes of web_core.h and their blank lines within WEB_ANSWER_MAX), here so the PC sees it before a firmware
     * build: 30080 + 2560 + 26 + 21 + 4 = 32691 of 32768 */
    TEST_ASSERT_TRUE(CONSOLE_STATUS_JSON_MAX + CONSOLE_NOW_PLAYING_JSON_MAX + sizeof "event: now_playing\ndata: " +
                         sizeof "event: status\ndata: " + 4 <=
                     32768);
    memset(fake.snap.stereo.mono_reason, HUB_API_MONO_NO_LINK_CHANNEL, sizeof fake.snap.stereo.mono_reason);

    /* every text at its byte limit but none escaped (a show's names and texts) and every counter at its largest: with
     * the Auracast chain's six slots a board (2026-10-24) above the 20 KB of before, with the stereo fields (2026-11-02)
     * 26.2 KB, well inside the 32 KB answers */
    fake_texts_not_escaped();
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    printf("largest status answer, sixteen versions, texts not escaped: %u bytes\n", (unsigned)strlen(big));
    TEST_ASSERT_TRUE(strlen(big) < 27264); /* 26624 before the panel's fields (2026-11-03), 27136 before the hall's pair */
    TEST_ASSERT_TRUE(strlen(big) + 2 * np_largest_len() + 64 <= 32768); /* hub_web's event tick, with a show's texts */
}

/* our show case (2026-11-03): the encoder card lost during a film, the phone streams gone mono with a reason, a
 * show's names at their byte limit, eight caption lists, the largest now_playing reported, every encoder stream ended and
 * late. That is when the operator and the panel need the status: it must come whole (an answer that does not fit the
 * buffer is a 503 BUSY, never cut short), and so must hub_web's event tick of it. */
static void fake_captions_largest(char label);

static void test_api_status_card_lost_in_a_film(void)
{
    static char big[32768];
    static char req[32];
    fake_largest_sixteen();      /* every stream with the longest mono_reason, encoder_ended all, encoder_late at max */
    fake_captions_largest('L');  /* eight caption lists, labels at their byte limit */
    fake_texts_not_escaped();    /* a show's names and texts at their byte limit */
    fake.snap.encoder.state = HUB_API_ENCODER_LOST;
    fake.snap.now_playing = true;
    memset(&fake.snap.np, 0, sizeof fake.snap.np);
    fill_np_largest(&fake.snap.np); /* its texts all quotes: more than any player sends */
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(big), big);
    TEST_ASSERT_EQUAL(16, count(big, "\"mono_reason\":\"no_link_channel\""));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"encoder_ended\":[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16]"));
    TEST_ASSERT_NOT_NULL(strstr(big, "\"change_count\":4294967295}}"));
    const size_t n = strlen(big);
    printf("card lost in a film (16 reasons, a show's texts, 8 caption lists, now_playing): %u bytes, event tick %u\n",
           (unsigned)n, (unsigned)(n + np_largest_len() + 64));
    TEST_ASSERT_TRUE(n + np_largest_len() + 64 <= 32768); /* hub_web's tick: this status + a second now_playing */
}

/* ---- Captions on phones (ADR-0026; control-api.md "Captions on phones"; the transport since 2026-10-29) ---- */

/* control-api.md's example of status.captions: Greek subtitles of film 7 stored and playing, Greek SDH uploading,
 * an English live session */
static void fake_captions(void)
{
    console_captions_t *cc = &fake.snap.captions;
    fake.snap.captions_fields = true;
    cc->accepts = true;
    cc->stored_bytes = 85320;
    cc->session[0] = (console_cc_session_t){.used = true, .kind = HUB_API_CC_SUBTITLES, .lang = "ell",
                                            .label = "\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac",
                                            .film = 7, .hash = 0x1f2e3d4c5b6a7980ull, .bytes = 85320, .cues = 1412,
                                            .pieces = 87, .plays = true};
    cc->session[3] = (console_cc_session_t){.used = true, .kind = HUB_API_CC_LIVE, .lang = "eng", .label = "English"};
    cc->upload = true;
    cc->upload_session = 2;
    cc->upload_received = 16384;
    cc->upload_size = 85320;
    cc->have_timeline = true;
    cc->timeline = (hub_api_cc_timeline_t){.film = 7, .state = 1, .position_ms = 3725000, .rate = 65536};
}

static void test_api_captions_info_status(void)
{
    /* a fake of before (no captions_fields): neither field, byte for byte as before */
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "\"captions\""));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"captions\""));

    /* the hub before any list or report: accepts, nothing stored, upload and timeline null */
    fake_reset(HUB_API_ON_AIR, 4);
    fake.snap.captions_fields = true;
    fake.snap.captions.accepts = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    const char *ci = "\"captions\":{\"accepts\":true,\"sessions\":8,\"list_max\":204800,\"chunk_max\":8192,"
                     "\"on_air\":false}}}";
    has(ci);
    TEST_ASSERT_EQUAL_STRING(ci, answer + strlen(answer) - strlen(ci)); /* info's last field */
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    const char *empty = "\"captions\":{\"on_air\":false,\"stored_bytes\":0,\"sessions\":[],\"upload\":null,"
                        "\"timeline\":null}}}";
    TEST_ASSERT_EQUAL_STRING(empty, answer + strlen(answer) - strlen(empty)); /* status's last field here */

    /* the contract's example, after plan and before audio, load, listeners, chan_map, network */
    fake_captions();
    fake.snap.plan_fields = true;
    fake.snap.audio_fields = true;
    fake.snap.net_fields = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"captions\":{\"on_air\":false,\"stored_bytes\":85320,\"sessions\":["
        "{\"session\":1,\"kind\":\"subtitles\",\"lang\":\"ell\","
        "\"label\":\"\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac\",\"film\":7,"
        "\"hash\":\"1f2e3d4c5b6a7980\",\"bytes\":85320,\"cues\":1412,\"pieces\":87,\"air\":\"waiting\",\"plays\":true},"
        "{\"session\":4,\"kind\":\"live\",\"lang\":\"eng\",\"label\":\"English\",\"film\":0,"
        "\"hash\":\"0000000000000000\",\"bytes\":0,\"cues\":0,\"pieces\":0,\"air\":\"waiting\",\"plays\":false}],"
        "\"upload\":{\"session\":2,\"received\":16384,\"size\":85320},"
        "\"timeline\":{\"film\":7,\"state\":\"playing\",\"position_ms\":3725000,\"rate\":65536,\"approx\":false,"
        "\"stale\":false}},\"audio\":{");
    const char *plan = strstr(answer, "\"plan\":{");
    const char *caps = strstr(answer, "\"captions\":{");
    const char *net = strstr(answer, "\"network\":{");
    TEST_ASSERT_TRUE(plan != NULL && caps != NULL && net != NULL && plan < caps && caps < net);

    /* on air: info and status say so, each session's air from hub_ctl */
    fake.snap.captions.on_air = true;
    fake.snap.captions.session[0].air = 1;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"chunk_max\":8192,\"on_air\":true}");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"captions\":{\"on_air\":true,");
    has("\"pieces\":87,\"air\":\"on_air\",\"plays\":true}");
}

/* Stereo, the hub's id and the line out (ADR-0036, 2026-11-02; control-api.md, all or none): each in its documented
 * place, from the getters' fakes and the profile */
/* ---- The panel (ADR-0041; control-api.md "The panel"; 2026-11-03) ---- */

static void test_api_pending_answer(void)
{
    static const hub_api_who_t panel = {.from = HUB_API_FROM_TOUCH, .client = "panel", .addr = NULL};
    static char line[96];
    static char out[4096];
    fake_answers(HUB_API_OK, NULL);
    snprintf(line, sizeof line, "POST /api/v1/action/pending_answer id=7&confirm=1");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &panel, &scratch, line, out, sizeof out));
    TEST_ASSERT_EQUAL(HUB_API_CMD_PENDING_ANSWER, fake.rq.cmd);
    TEST_ASSERT_EQUAL_UINT32(7, fake.rq.pending_id);
    TEST_ASSERT_TRUE(fake.rq.confirmed);
    TEST_ASSERT_EQUAL_STRING("touch panel", fake.who);
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true}}", out);

    snprintf(line, sizeof line, "POST /api/v1/action/pending_answer id=4294967295&confirm=0");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &panel, &scratch, line, out, sizeof out));
    TEST_ASSERT_EQUAL_UINT32(4294967295u, fake.rq.pending_id);
    TEST_ASSERT_FALSE_MESSAGE(fake.rq.confirmed, "0 declines");

    /* the fields: refused here, hub_ctl never asked; a missing confirm must not decline */
    const int calls = fake.calls;
    static const struct {
        const char *body, *field;
    } bad[] = {
        {"confirm=1", "id"},          {"id=&confirm=1", "id"},       {"id=0&confirm=1", "id"},
        {"id=x&confirm=1", "id"},     {"id=-1&confirm=1", "id"},     {"id=4294967296&confirm=1", "id"},
        {"id=12345678901&confirm=1", "id"}, {"id=7", "confirm"},     {"id=7&confirm=", "confirm"},
        {"id=7&confirm=2", "confirm"}, {"id=7&confirm=yes", "confirm"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        snprintf(line, sizeof line, "POST /api/v1/action/pending_answer %s", bad[i].body);
        TEST_ASSERT_EQUAL_MESSAGE(400, console_api_answer_as(&FAKE, &panel, &scratch, line, out, sizeof out), bad[i].body);
        char want[32];
        snprintf(want, sizeof want, "\"field\":\"%s\"", bad[i].field);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, want), out);
    }
    TEST_ASSERT_EQUAL(calls, fake.calls);

    /* hub_ctl's refusals reach the client: from the cable, or nothing waits */
    fake_answers(HUB_API_ERR_NOT_SUPPORTED, HUB_API_PENDING_TOUCH_ONLY_TEXT);
    TEST_ASSERT_EQUAL(501, ask("POST /api/v1/action/pending_answer id=7&confirm=1"));
    has("\"error\":\"NOT_SUPPORTED\",\"message\":\"Only the hub's touchscreen can answer a hub confirmation.\"");
    TEST_ASSERT_EQUAL_STRING("cable hubctl", fake.who);
    fake_answers(HUB_API_ERR_NOT_FOUND, HUB_API_PENDING_GONE_TEXT);
    TEST_ASSERT_EQUAL(404, ask("POST /api/v1/action/pending_answer id=7&confirm=1"));
    has("\"error\":\"NOT_FOUND\",\"message\":\"That request no longer waits.\"");
}

static void test_api_panel_fields(void)
{
    fake_mono16_phones();
    fake.snap.stereo_fields = true;
    hub_api_stereo_mono(&fake.snap.stereo);
    hub_api_line_out_none(&fake.snap.line_info, &fake.snap.line_now);
    fake.snap.net_fields = true;
    fake.snap.encoder_fields = true;
    fake.snap.encoder_card = true;

    /* off (a fake of before): none of them */
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    TEST_ASSERT_NULL(strstr(answer, "change_count"));
    TEST_ASSERT_NULL(strstr(answer, "\"panel\""));
    TEST_ASSERT_NULL(strstr(answer, "querier"));
    TEST_ASSERT_NULL(strstr(answer, "auracast_layout"));
    TEST_ASSERT_NULL(strstr(answer, "encoder_ended"));
    TEST_ASSERT_NULL(strstr(answer, "mono_reason"));

    /* on: the places, in the contract's order */
    fake.snap.panel_fields = true;
    fake.snap.change_count = 42;
    fake.snap.panel = (hub_api_panel_t){.present = false, .last_ms = -1};
    fake.snap.querier = (hub_api_querier_t){.state = 1, .text = "querier: standby (heard 192.168.50.1, 12 s ago)"};
    fake.snap.encoder_ended = 0xC000u;
    fake.snap.encoder_late[1] = 3;
    fake.snap.stereo.mono_reason[0] = HUB_API_MONO_CARD_FULL;
    fake.snap.profile.auracast_layout = SHOW_AURACAST_LAYOUT_S;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    has("\"panel\":{\"present\":false,\"last_ms\":-1},\"change_count\":42}}");
    has("\"querier\":{\"state\":\"standby\",\"text\":\"querier: standby (heard 192.168.50.1, 12 s ago)\"}},");
    has("\"auracast_layout\":\"S\"},\"profile_source\":");
    has("\"encoder_ended\":[15,16],\"encoder_late\":[0,3,0,0,0,0,0,0,0,0,0,0,0,0,0,0]},\"tools\":");
    has("\"channels\":1,\"mono_reason\":\"card_full\"}");
    TEST_ASSERT_EQUAL(1, count(answer, "\"mono_reason\""));
    /* a reason this build has no name for: no field, never an empty one */
    fake.snap.stereo.mono_reason[0] = 200;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "mono_reason"));
    fake.snap.stereo.mono_reason[0] = HUB_API_MONO_CARD_FULL;

    /* without the encoder card's code: no encoder_ended or encoder_late, as no encoder */
    fake.snap.encoder_card = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "encoder_ended"));
    TEST_ASSERT_NULL(strstr(answer, "encoder_late"));
    /* a panel heard */
    fake.snap.panel = (hub_api_panel_t){.present = true, .last_ms = 80};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"panel\":{\"present\":true,\"last_ms\":80},\"change_count\":42}}");
}

/* the hall's own pair (control-api.md "The hall's own pair: the profile's [line_out]", 2026-11-04) */
static void test_api_hall_fields(void)
{
    fake_mono16_phones();
    fake.snap.stereo_fields = true;
    hub_api_stereo_mono(&fake.snap.stereo);
    hub_api_line_out_none(&fake.snap.line_info, &fake.snap.line_now);
    fake.snap.panel_fields = true;

    /* off (a fake of before): no status.profile.line_out, status.line_out as before */
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    has("\"auracast_layout\":\"A\"},\"profile_source\":");
    TEST_ASSERT_EQUAL(1, count(answer, "\"line_out\":"));

    /* on, no section: stream 1 at the build's level, after auracast_layout */
    fake.snap.hall_fields = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    has("\"auracast_layout\":\"A\",\"line_out\":{\"source\":\"stream\",\"stream\":1,\"usb_channel\":-1,"
        "\"usb_channel_r\":-1,\"mono\":false,\"level_db\":null}},\"profile_source\":");
    TEST_ASSERT_EQUAL(2, count(answer, "\"line_out\":"));
    /* zero-filled (a caller that memsets the profile): stream 0 = 1 */
    memset(&fake.snap.profile.line_out, 0, sizeof fake.snap.profile.line_out);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"line_out\":{\"source\":\"stream\",\"stream\":1,\"usb_channel\":-1,\"usb_channel_r\":-1,\"mono\":false,"
        "\"level_db\":null}},\"profile_source\":");

    /* our hall pair: USB 1+2 in stereo at -6 dB, and the line out playing it */
    show_line_out_t *lo = &fake.snap.profile.line_out;
    *lo = (show_line_out_t){.source = SHOW_LINE_SRC_USB, .stream = 3, .usb_channel = 0, .usb_channel_r = 1,
                            .level_set = true, .level_db = -6, .other_usb_channel = SHOW_LINE_SAME,
                            .other_usb_channel_r = SHOW_LINE_SAME};
    fake.snap.line_info = (hub_api_line_out_info_t){.present = true, .kind = HUB_API_LINE_KIND_STEREO, .outputs = 2,
                                                    .chip = "PCM5122", .level = true};
    fake.snap.line_now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_USB,
                                              .usb_channel = 0, .usb_channel_r = 1, .level_db = -6};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    has("\"line_out\":{\"source\":\"usb\",\"stream\":3,\"usb_channel\":0,\"usb_channel_r\":1,\"mono\":false,"
        "\"level_db\":-6}},\"profile_source\":");
    has("\"line_out\":{\"state\":\"on\",\"source\":\"usb\",\"stream\":0,\"name\":\"\",\"usb_channel\":0,"
        "\"usb_channel_r\":1,\"mono\":false,\"level_db\":-6,\"muted\":false,"
        "\"text\":\"Line out: USB 1+2 in stereo, -6 dB.\"}");
    /* the pair's mix; one channel on both sides (mono false: no right channel), at 0 dB */
    lo->mono = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"usb_channel\":0,\"usb_channel_r\":1,\"mono\":true,\"level_db\":-6}},\"profile_source\":");
    lo->usb_channel = 2;
    lo->usb_channel_r = SHOW_LINE_NONE;
    lo->level_db = 0;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"line_out\":{\"source\":\"usb\",\"stream\":3,\"usb_channel\":2,\"usb_channel_r\":-1,\"mono\":false,"
        "\"level_db\":0}},\"profile_source\":");
    /* off and stream: no USB channels, the file's stream; level not set = null */
    lo->source = SHOW_LINE_SRC_OFF;
    lo->level_set = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"line_out\":{\"source\":\"off\",\"stream\":3,\"usb_channel\":-1,\"usb_channel_r\":-1,\"mono\":false,"
        "\"level_db\":null}},\"profile_source\":");
    lo->source = SHOW_LINE_SRC_STREAM;
    lo->stream = 16;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"line_out\":{\"source\":\"stream\",\"stream\":16,\"usb_channel\":-1,\"usb_channel_r\":-1,\"mono\":false,"
        "\"level_db\":null}},\"profile_source\":");
}

static void test_api_stereo_fields(void)
{
    /* a fake of before: none of them */
    fake_mono8_phones();
    fake.snap.ad_fields = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "\"stereo\""));
    TEST_ASSERT_NULL(strstr(answer, "\"hub_id\""));
    TEST_ASSERT_NULL(strstr(answer, "\"line_out\""));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"stereo\""));
    TEST_ASSERT_NULL(strstr(answer, "\"usb_channel_r\""));
    TEST_ASSERT_NULL(strstr(answer, "\"air_stereo\""));
    TEST_ASSERT_NULL(strstr(answer, "\"line_out\""));
    const int channels_before = count(answer, "\"channels\":");

    /* today's getters: everything mono, no line out, on four broadcasts and four phone streams */
    fake.snap.stereo_fields = true;
    hub_api_stereo_mono(&fake.snap.stereo);
    snprintf(fake.snap.hub_id, sizeof fake.snap.hub_id, "inclusia-a1b2c3d4e5f6");
    hub_api_line_out_none(&fake.snap.line_info, &fake.snap.line_now);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    has("\"stereo\":{\"phone_streams\":0,\"broadcasts\":0,\"text\":\"This firmware sends every version in mono.\"},"
        "\"hub_id\":\"inclusia-a1b2c3d4e5f6\",\"line_out\":{\"present\":false,\"kind\":\"none\",\"outputs\":0,"
        "\"chip\":\"\",\"level\":false,\"text\":\"No line out.\"}}}");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    has("\"line_out\":{\"state\":\"absent\",\"source\":\"none\",\"stream\":0,\"name\":\"\",\"usb_channel\":-1,"
        "\"usb_channel_r\":-1,\"mono\":false,\"level_db\":0,\"muted\":false,\"text\":\"No line out.\"}}}");
    TEST_ASSERT_EQUAL(2 * (4 + 4), count(answer, "\"stereo\":false,\"usb_channel_r\":-1"));
    TEST_ASSERT_EQUAL(4, count(answer, "\"usb_channel_r\":-1,\"air_stereo\":false"));
    TEST_ASSERT_EQUAL(channels_before + 4 + 4, count(answer, "\"channels\":"));
    TEST_ASSERT_EQUAL(4 + 4, count(answer, "\"channels\":1}"));
    /* the places: after finding, copies, broadcast_id, mix_with; before role */
    has("\"finding\":null,\"stereo\":false,\"usb_channel_r\":-1,\"air_stereo\":false,\"role\":\"unknown\"}");
    has("\"copies\":0,\"stereo\":false,\"usb_channel_r\":-1,\"role\":\"unknown\"}");
    has("\"broadcast_id\":");
    has(",\"stereo\":false,\"usb_channel_r\":-1,\"role\":\"unknown\"},{\"enabled\":");
    has("\"mix_with\":0,\"stereo\":false,\"usb_channel_r\":-1,\"role\":\"unknown\"}");

    /* a stereo plan: broadcast 3 on USB 3+4, phone stream 1 (stream 5) on USB 5+6; the plan is the profile, the air
     * the getter: phone stream 1 in two channels, broadcast 3 a stereo BIG once it is on air */
    show_broadcast_t *b = &fake.snap.profile.bcast[2];
    b->usb_channel = 2;
    b->mix = true;
    b->mix_with = 3;
    b->stereo = true;
    show_phone_stream_t *ph = &fake.snap.profile.phone[0];
    ph->usb_channel = 4;
    ph->mix = true;
    ph->mix_with = 5;
    ph->stereo = true;
    fake.snap.stereo.cap = (hub_api_stereo_cap_t){.phone_streams = 4, .broadcasts = 1};
    fake.snap.stereo.channels[4] = 2;
    fake.snap.stereo.air_stereo[2] = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    TEST_ASSERT_EQUAL(2, count(answer, "\"usb_channel\":2,\"mix\":true,\"mix_with\":3,"));
    TEST_ASSERT_EQUAL(2 + 2, count(answer, "\"stereo\":true,"));
    TEST_ASSERT_EQUAL(2, count(answer, "\"stereo\":true,\"usb_channel_r\":3"));
    TEST_ASSERT_EQUAL(2, count(answer, "\"stereo\":true,\"usb_channel_r\":5"));
    TEST_ASSERT_EQUAL(1, count(answer, "\"channels\":2}"));
    /* its board's link down, or the slot not on air: false, whatever the getter holds; on air: true */
    console_tx_t *tx = &fake.snap.tx[b->board - 'A'];
    tx->link_up = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL(0, count(answer, "\"air_stereo\":true"));
    tx->link_up = tx->have_status = true;
    tx->status.slot_count = LINK_MAX_SLOTS;
    tx->status.slot[b->slot].state = LINK_SLOT_STARTING;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL(0, count(answer, "\"air_stereo\":true"));
    tx->status.slot[b->slot].state = LINK_SLOT_ON_AIR;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"stereo\":true,\"usb_channel_r\":3,\"air_stereo\":true,\"role\":\"unknown\"}");

    /* a stereo key the rule does not take (not a pair): the mono mix, false / -1 */
    b->mix_with = 5;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_EQUAL(0, count(answer, "\"stereo\":true,\"usb_channel_r\":3"));
    b->mix_with = 3;

    /* the capacity's line, the HAT in info and each line of status.line_out */
    fake.snap.line_info = (hub_api_line_out_info_t){.present = true, .kind = HUB_API_LINE_KIND_STEREO, .outputs = 2,
                                                    .chip = "PCM5122", .level = true};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"stereo\":{\"phone_streams\":4,\"broadcasts\":1,\"text\":\"Stereo: up to 4 phone streams and 1 Auracast "
        "broadcast (with its mono copy).\"}");
    has("\"line_out\":{\"present\":true,\"kind\":\"line_stereo\",\"outputs\":2,\"chip\":\"PCM5122\",\"level\":true,"
        "\"text\":\"Line out, stereo (PCM5122).\"}}}");
    fake.snap.line_now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_STREAM, .stream = 3,
                                              .name = "Cinema EL", .usb_channel = 2, .usb_channel_r = 3, .level_db = -6};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"line_out\":{\"state\":\"on\",\"source\":\"stream\",\"stream\":3,\"name\":\"Cinema EL\",\"usb_channel\":2,"
        "\"usb_channel_r\":3,\"mono\":false,\"level_db\":-6,\"muted\":false,"
        "\"text\":\"Line out: Cinema EL in stereo, -6 dB.\"}}}");
    fake.snap.line_now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_USB, .usb_channel = 2,
                                              .usb_channel_r = 3, .muted = true};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"source\":\"usb\",\"stream\":0,\"name\":\"\",\"usb_channel\":2,\"usb_channel_r\":3,\"mono\":false,"
        "\"level_db\":0,\"muted\":true,\"text\":\"Line out: USB 3+4 in stereo, muted.\"}}}");
    hub_api_line_out_none(NULL, &fake.snap.line_now);
    fake.snap.line_now.state = HUB_API_LINE_OFF;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"state\":\"off\",\"source\":\"none\",");
    has("\"text\":\"Line out: off.\"}}}");
    fake.snap.line_now.state = HUB_API_LINE_ERROR;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"text\":\"Line out: the board does not answer.\"}}}");
}

/* Audio description lists and each version's role (2026-10-29, contract/p4-ctl-captions-ad): info.captions.kinds,
 * role at the end of every version object, status.profile.original_lang last, an AD list's kind */
static void test_api_ad_fields(void)
{
    /* a fake of before (captions but no ad_fields): neither kinds, role nor original_lang */
    fake_mono8_phones();
    fake.snap.captions_fields = true;
    fake.snap.captions.accepts = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"chunk_max\":8192,\"on_air\":false}}}");
    TEST_ASSERT_NULL(strstr(answer, "\"kinds\""));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    const int board_roles = count(answer, "\"role\":"); /* the transmitters' own (a, b) */
    TEST_ASSERT_NULL(strstr(answer, "\"role\":\"unknown\""));
    TEST_ASSERT_NULL(strstr(answer, "\"original_lang\""));

    /* a firmware that cannot send AD lists: kinds without ad, info.captions' last field */
    fake.snap.ad_fields = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"chunk_max\":8192,\"on_air\":false,\"kinds\":[\"subtitles\",\"sdh\"]}}}");
    fake.snap.captions.kind_ad = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"chunk_max\":8192,\"on_air\":false,\"kinds\":[\"subtitles\",\"sdh\",\"ad\"]}}}");

    /* today's hub_ctl_get_roles(): every version unknown, original_lang "" (four broadcasts, four phone streams) */
    hub_api_roles_unknown(&fake.snap.roles);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    TEST_ASSERT_EQUAL(2 * (4 + 4), count(answer, "\"role\":\"unknown\"}"));
    TEST_ASSERT_EQUAL(board_roles + 2 * (4 + 4), count(answer, "\"role\":"));
    has("\"original_lang\":\"\"},\"profile_source\":");

    /* the roles by hub stream: broadcast 1 original, broadcast 3 ad, phone stream 2 (stream 6) dub, Greek film */
    fake.snap.roles.role[0] = HUB_API_ROLE_ORIGINAL;
    fake.snap.roles.role[2] = HUB_API_ROLE_AD;
    fake.snap.roles.role[5] = HUB_API_ROLE_DUB;
    snprintf(fake.snap.roles.original_lang, sizeof fake.snap.roles.original_lang, "ell");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(answer), answer);
    /* status.broadcasts[]: after finding; status.phone_streams[]: after copies */
    has("\"finding\":null,\"role\":\"original\"},{\"index\":2,");
    has("\"finding\":null,\"role\":\"unknown\"}],\"phone_streams\":[{\"index\":1,");
    TEST_ASSERT_EQUAL(2, count(answer, "\"role\":\"original\"}"));
    TEST_ASSERT_EQUAL(2, count(answer, "\"role\":\"ad\"}"));
    has("\"stream\":6,\"enabled\":true,\"name\":\"Cinema EASY\"");
    has("\"copies\":0,\"role\":\"dub\"}");
    /* status.profile.broadcasts[]: after broadcast_id; .phone_streams[]: after mix_with; original_lang last */
    has("\"usb_channel\":5,\"mix\":true,\"mix_with\":6,\"role\":\"dub\"}");
    TEST_ASSERT_EQUAL(2, count(answer, "\"role\":\"dub\"}"));
    TEST_ASSERT_EQUAL(2 * (4 + 4) - 6, count(answer, "\"role\":\"unknown\"}"));
    has("\"original_lang\":\"ell\"},\"profile_source\":");

    /* an AD list in status.captions and in the upload's answer: kind ad */
    fake.snap.captions.session[7] = (console_cc_session_t){.used = true, .kind = HUB_API_CC_AD, .lang = "ell",
                                                           .label = "EL AD", .film = 7, .hash = 1, .bytes = 2000,
                                                           .cues = 40, .pieces = 3};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("{\"session\":8,\"kind\":\"ad\",\"lang\":\"ell\",\"label\":\"EL AD\",\"film\":7,");
    fake_answers(HUB_API_OK, NULL);
    fake.result = (console_result_t){.cc_complete = true, .cc_received = 2000, .cc_session = 8, .cc_film = 7,
                                     .cc_lang = "ell", .cc_kind = HUB_API_CC_AD, .cc_cues = 40, .cc_pieces = 3};
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/caption_upload session=8&label=EL+AD&size=40&"
                               "hash=0000000000000001&offset=0&data=AAAA"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"complete\":true,\"session\":8,\"film\":7,"
                             "\"lang\":\"ell\",\"kind\":\"ad\",\"cues\":40,\"pieces\":3}}",
                             answer);
    /* hub_ctl's refusal of an AD list in a firmware without AD passes through as it is */
    fake_answers(HUB_API_ERR_NOT_SUPPORTED, "Captions: this hub's firmware does not send audio description lists "
                                            "(kind ad).");
    TEST_ASSERT_EQUAL(501, ask("POST /api/v1/action/caption_upload session=8&label=EL+AD&size=40&"
                               "hash=0000000000000001&offset=0&data=AAAA"));
    has("\"error\":\"NOT_SUPPORTED\",\"message\":\"Captions: this hub's firmware does not send audio description "
        "lists (kind ad).\"");
}

/* POST caption_upload's request line for `n` bytes of `data` at `offset` */
static const char *cc_upload_line(const uint8_t *data, size_t n, unsigned offset, unsigned size, const char *extra)
{
    static char line[25600];
    static char b64[HUB_API_CC_CHUNK_MAX * 4 / 3 + 4];
    TEST_ASSERT_TRUE(hub_api_b64url_encode(data, n, b64, sizeof b64) >= 0);
    snprintf(line, sizeof line,
             "POST /api/v1/action/caption_upload session=1&label=%%CE%%95%%CE%%BB&size=%u&hash=1f2e3d4c5b6a7980&"
             "offset=%u&data=%s%s",
             size, offset, b64, extra);
    return line;
}

static void test_api_caption_actions(void)
{
    static uint8_t chunk[HUB_API_CC_CHUNK_MAX];
    for (size_t i = 0; i < sizeof chunk; i++) {
        chunk[i] = (uint8_t)(i * 7 + 3);
    }
    /* the first chunk, 8192 bytes (10 923 characters): every field to hub_ctl through rq->cc, the data decoded */
    fake_reset(HUB_API_ON_AIR, 4);
    fake_answers(HUB_API_OK, NULL);
    fake.result.cc_received = 8192;
    const char *line = cc_upload_line(chunk, sizeof chunk, 0, 85320, "");
    TEST_ASSERT_TRUE(strlen(line) < 25600 - 256); /* inside hub_web's body and the cable's line */
    TEST_ASSERT_EQUAL(200, ask(line));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"complete\":false,\"received\":8192}}", answer);
    TEST_ASSERT_EQUAL(1, fake.calls);
    TEST_ASSERT_EQUAL(HUB_API_CMD_CAPTION_UPLOAD, fake.rq.cmd);
    TEST_ASSERT_TRUE(fake.have_cc);
    TEST_ASSERT_EQUAL(1, fake.cc.session);
    TEST_ASSERT_EQUAL_STRING("\xce\x95\xce\xbb", fake.cc.label);
    TEST_ASSERT_EQUAL_UINT32(85320, fake.cc.size);
    TEST_ASSERT_TRUE(fake.cc.hash == 0x1f2e3d4c5b6a7980ull);
    TEST_ASSERT_EQUAL_UINT32(0, fake.cc.offset);
    TEST_ASSERT_EQUAL(sizeof chunk, fake.cc.data_len);
    TEST_ASSERT_EQUAL_MEMORY(chunk, fake.cc_data, sizeof chunk);
    TEST_ASSERT_EQUAL(0, fake.journals); /* hub_ctl journals the start and the end */

    /* the last chunk completes the list: the answer of control-api.md */
    fake_answers(HUB_API_OK, NULL);
    fake.result = (console_result_t){.cc_complete = true, .cc_received = 85320, .cc_session = 1, .cc_film = 7,
                                     .cc_lang = "ell", .cc_kind = HUB_API_CC_SUBTITLES, .cc_cues = 1412,
                                     .cc_pieces = 87};
    TEST_ASSERT_EQUAL(200, ask(cc_upload_line(chunk, 85320 - 81920, 81920, 85320, "")));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"complete\":true,\"session\":1,\"film\":7,"
                             "\"lang\":\"ell\",\"kind\":\"subtitles\",\"cues\":1412,\"pieces\":87}}",
                             answer);
    TEST_ASSERT_EQUAL(85320 - 81920, fake.cc.data_len);
    TEST_ASSERT_EQUAL_UINT32(81920, fake.cc.offset);

    /* hub_ctl's refusals: the rule during a film (rule film), a broken list (INVALID, line 0), the offset it waits for */
    fake_answers(HUB_API_ERR_FILM_PLAYING, HUB_API_CC_FILM_TEXT);
    fake.result.show_rule = "film";
    TEST_ASSERT_EQUAL(409, ask(cc_upload_line(chunk, 100, 81920, 82020, "")));
    has("\"error\":\"FILM_PLAYING\",\"message\":\"" HUB_API_CC_FILM_TEXT "\",\"rule\":\"film\"}");
    fake_answers(HUB_API_ERR_INVALID, "caption list: times at byte 16");
    TEST_ASSERT_EQUAL(422, ask(cc_upload_line(chunk, 100, 0, 100, "")));
    has("\"error\":\"INVALID\",\"message\":\"caption list: times at byte 16\",\"line\":0}");
    fake_answers(HUB_API_ERR_BAD_ARG, "offset: 16384");
    fake.result.field = "offset";
    TEST_ASSERT_EQUAL(400, ask(cc_upload_line(chunk, sizeof chunk, 24576, 85320, "")));
    has("\"message\":\"offset: 16384\",\"field\":\"offset\"}");

    /* hub_api_cc_parse()'s refusals never reach hub_ctl; journaled by console_api with the data as its size */
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_upload session=9&label=x&size=40&hash=1f2e3d4c5b6a7980&"
                               "offset=0&data=AAAA"));
    has("\"field\":\"session\"");
    TEST_ASSERT_EQUAL_STRING("cable hubctl caption_upload session=9 label=x size=40 hash=1f2e3d4c5b6a7980 offset=0 "
                             "data=<4 bytes> -> BAD_ARG",
                             fake.journal);
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_upload session=1&label=x&size=40&hash=1f2e3d4c5b6a7980&"
                               "offset=0&data=AA%2BA"));
    has("\"field\":\"data\"");
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_upload session=1&label=x&size=40&hash=1F2E3D4C5B6A7980&"
                               "offset=0&data=AAAA"));
    has("\"field\":\"hash\"");
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_upload session=1&label=x&size=40&hash=1f2e3d4c5b6a7980&"
                               "offset=100&data=AAAA"));
    has("\"field\":\"offset\"");
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_upload session=1&size=40&hash=1f2e3d4c5b6a7980&"
                               "offset=0&data=AAAA"));
    has("\"field\":\"label\"");
    /* a chunk over 8192 bytes (8193: 10 924 characters) */
    static uint8_t over[HUB_API_CC_CHUNK_MAX + 1];
    static char big[25600];
    static char b64[sizeof over * 4 / 3 + 4];
    TEST_ASSERT_TRUE(hub_api_b64url_encode(over, sizeof over, b64, sizeof b64) > 0);
    snprintf(big, sizeof big,
             "POST /api/v1/action/caption_upload session=1&label=x&size=9000&hash=1f2e3d4c5b6a7980&offset=0&data=%s",
             b64);
    TEST_ASSERT_EQUAL(400, ask(big));
    has("\"field\":\"data\"");
    TEST_ASSERT_EQUAL(0, fake.calls);

    /* caption_delete: a session, or all (session 0) */
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/caption_delete session=3"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true}}", answer);
    TEST_ASSERT_EQUAL(HUB_API_CMD_CAPTION_DELETE, fake.rq.cmd);
    TEST_ASSERT_EQUAL(3, fake.cc.session);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/caption_delete session=all"));
    TEST_ASSERT_EQUAL(0, fake.cc.session);
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_delete session=9"));
    has("\"message\":\"session: 1..8 or all\",\"field\":\"session\"}");
    TEST_ASSERT_EQUAL(2, fake.calls);

    /* caption_live: the cue's fields, its number; a refused one is journaled without its text */
    fake_reset(HUB_API_ON_AIR, 4);
    fake_answers(HUB_API_OK, NULL);
    fake.result.cc_live_id = 3;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/caption_live session=4&lang=eng&label=English&"
                               "line1=Welcome+to+the+festival.&line2=&speaker=Host&kind=sound&show_ms=5000"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"id\":3}}", answer);
    TEST_ASSERT_EQUAL(HUB_API_CMD_CAPTION_LIVE, fake.rq.cmd);
    TEST_ASSERT_EQUAL(4, fake.cc.session);
    TEST_ASSERT_EQUAL_STRING("eng", fake.cc.lang);
    TEST_ASSERT_EQUAL_STRING("English", fake.cc.label);
    TEST_ASSERT_EQUAL_STRING("Welcome to the festival.", fake.cc.line1);
    TEST_ASSERT_EQUAL_STRING("", fake.cc.line2);
    TEST_ASSERT_EQUAL_STRING("Host", fake.cc.speaker);
    TEST_ASSERT_EQUAL(1, fake.cc.cue_kind);
    TEST_ASSERT_EQUAL_UINT32(5000, fake.cc.show_ms);
    TEST_ASSERT_FALSE(fake.cc.clear);
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/caption_live session=4&clear=1"));
    TEST_ASSERT_TRUE(fake.cc.clear);
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_live session=1&line1=Secret+words&kind=whisper"));
    has("\"field\":\"kind\"");
    TEST_ASSERT_EQUAL_STRING("cable hubctl caption_live session=1 kind=whisper -> BAD_ARG", fake.journal);
    TEST_ASSERT_EQUAL(400, ask("POST /api/v1/action/caption_live session=1&line1=&show_ms=5000"));
    has("\"field\":\"line1\"");
    TEST_ASSERT_EQUAL(2, fake.calls);

    /* a request without caption fields never carries rq->cc */
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/start"));
    TEST_ASSERT_FALSE(fake.have_cc);
}

/* eight caption lists at their largest (labels of 64 bytes of `label`, every number at its largest), an upload and a
 * timeline */
static void fake_captions_largest(char label)
{
    fake.snap.captions_fields = true;
    console_captions_t *cc = &fake.snap.captions;
    cc->accepts = cc->on_air = true;
    cc->stored_bytes = HUB_API_CC_SESSIONS * HUB_API_CC_LIST_MAX;
    for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
        console_cc_session_t *x = &cc->session[i];
        *x = (console_cc_session_t){.used = true, .kind = HUB_API_CC_SUBTITLES, .lang = "ell", .film = 4294967295u,
                                    .hash = 0xffffffffffffffffull, .bytes = HUB_API_CC_LIST_MAX, .cues = 4294967295u,
                                    .pieces = 4294967295u, .air = 0, .plays = false};
        memset(x->label, label, sizeof x->label); /* no NUL: bounded */
    }
    cc->upload = true;
    cc->upload_session = 8;
    cc->upload_received = 196608;
    cc->upload_size = HUB_API_CC_LIST_MAX;
    cc->have_timeline = true;
    cc->timeline = (hub_api_cc_timeline_t){.film = 4294967295u, .state = 2, .position_ms = 4294967295u,
                                           .rate = HUB_API_CC_RATE_MAX, .approx = true, .stale = true};
}

static void test_api_captions_largest(void)
{
    static char big[32768];
    static char req[32];

    /* a show's names, texts and labels (not escaped): with the largest now_playing inside CONSOLE_STATUS_JSON_MAX */
    fake_largest_sixteen();
    fake_captions_largest('L');
    fake_texts_not_escaped();
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(big), big);
    TEST_ASSERT_EQUAL(8, count(big, "\"label\":\"LLLL"));
    size_t n = strlen(big);
    printf("largest status answer, sixteen versions and eight caption lists: %u bytes\n", (unsigned)n);
    /* since the stereo fields (2026-11-02): inside the 32 KB answers with the largest now_playing's room and inside
     * hub_web's event tick with the one written, no longer inside CONSOLE_STATUS_JSON_MAX with it */
    TEST_ASSERT_TRUE(n + CONSOLE_NOW_PLAYING_JSON_MAX <= sizeof big);
    TEST_ASSERT_TRUE(n + 2 * np_largest_len() + 64 <= sizeof big);

    /* every label all quotes too (escaped) on top of fake_largest_sixteen()'s escaped texts: with a mono_reason on all
     * sixteen streams (the panel's fields, 2026-11-03) above the 32 KB answers, 503 BUSY (docs/hubctl.md, as any answer
     * that does not fit; no show's texts are all quotes) */
    fake_largest_sixteen();
    fake_captions_largest('"');
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(503, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    /* with at most four (CONSOLE_STATUS_JSON_MAX's case): since the hall's pair (2026-11-04, 108 bytes) 32814 bytes,
     * since the stall alarm (2026-11-05, 22 bytes) 32836, none 32708,
     * above them too, 503 BUSY; with none inside them without a now_playing; with one, or on hub_web's event tick, not */
    memset(fake.snap.stereo.mono_reason + 4, HUB_API_MONO_NONE, sizeof fake.snap.stereo.mono_reason - 4);
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(503, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    memset(fake.snap.stereo.mono_reason, HUB_API_MONO_NONE, sizeof fake.snap.stereo.mono_reason);
    snprintf(req, sizeof req, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(200, console_api_answer_as(&FAKE, &CONSOLE_WHO_CABLE, &scratch, req, big, sizeof big));
    TEST_ASSERT_NULL(strstr(big, "\"mono_reason\""));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(big), big);
    n = strlen(big);
    printf("largest status answer, sixteen versions and eight caption lists, every text escaped: %u bytes, %u with "
           "the largest now_playing\n",
           (unsigned)n, (unsigned)(n + np_largest_len()));
    TEST_ASSERT_TRUE(n <= sizeof big);
}

/* ADR-0028 (control-api.md "status.audio", "status.load"): the night of 2026-10-07's slowest block, on time now;
 * mono8 with streams 1 and 2 sounding, 3 asleep, 5 sharing stream 1's encode, 8 shed by the governor */
static void fake_stall_load(void)
{
    fake_plan();
    console_snapshot_t *s = &fake.snap;
    s->audio_fields = true;
    s->stall = (hub_api_stall_t){
        .worst = {.block_us = 116060, .in_us = 900, .trim_us = 0, .route_us = 1400, .taps_us = 113600, .delay_us = 160,
                  .tap_us = 112900, .cause = "taps", .tap = "stream", .at_ms = 4123456},
        .now = {.block_us = 2300, .cause = "router", .tap = "none", .at_ms = 8100000},
        .blocks_per_s = 200,
        .load_pct = 38,
        .behind_s = 41,
        .slow_blocks = 1207,
        .late_blocks = 233,
        .held_max_us = 9000,
    };
    s->load_fields = true;
    s->load = (hub_api_load_t){.cycle_pct = 35, .margin_pct = 70, .streams_with_sound = 2, .shared = 1, .asleep = 1,
                               .not_sent = 1, .lost = 12, .short_ = true, .saving = true};
    static const uint8_t SOUND[HUB_API_STREAMS_ALL] = {1, 1, 3, 0, 2, 1, 0, 4};
    memcpy(s->sound, SOUND, sizeof s->sound);
    s->shared_with[4] = 1;
    s->tap_overruns = 3;
    s->late_blocks = 1;
    s->log_lines_lost = 7;
}

static void test_api_audio_and_load_status(void)
{
    fake_stall_load();
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    /* sound and shared_with at the end of each multicast stream, after source and health */
    has("\"streams\":[{\"enabled\":true,\"packets\":0,\"errors\":0,\"source\":\"hub\",\"health\":\"ok\",\"sound\":\"active\","
        "\"shared_with\":0},");
    has("{\"enabled\":true,\"packets\":0,\"errors\":0,\"source\":\"hub\",\"health\":\"ok\",\"sound\":\"off\",\"shared_with\":0}],"
        "\"phone_streams\":[{\"enabled\":true,\"packets\":5000,\"errors\":0,\"source\":\"laptop\",\"health\":\"ok\","
        "\"sound\":\"shared\",\"shared_with\":1},");
    has("\"source\":\"none\",\"health\":\"missing\",\"sound\":\"not_sent\",\"shared_with\":0}],");
    TEST_ASSERT_EQUAL(8, count(answer, "\"shared_with\":"));
    /* the sender's counters at the end of multicast, after the laptop */
    has("\"quiet_streams\":[8]},\"tap_overruns\":3,\"late_blocks\":1,\"log_lines_lost\":7},\"tools\":");
    /* audio after plan, load after audio: the very end */
    const char *tail =
        "\"laptop\":\"ok\",\"text\":\"7 phone streams - 128 kbit/s (by stream count); 4 by the hub, 2 by the laptop, "
        "1 quiet: no laptop frames.\"},"
        "\"audio\":{\"stall\":{\"block_max_us\":116060,\"cause\":\"taps\",\"at_ms\":4123456,\"parts_us\":{\"input\":900,"
        "\"trim\":0,\"router\":1400,\"taps\":113600,\"delay_line\":160},\"tap\":\"stream\",\"tap_us\":112900,"
        "\"now\":{\"block_us\":2300,\"cause\":\"router\",\"at_ms\":8100000},\"blocks_per_s\":200,\"load_pct\":38,"
        "\"behind_s\":41,\"slow_blocks\":1207,\"late_blocks\":233,\"held_max_us\":9000,\"lean\":false,\"lean_s\":0,"
        "\"text\":\"Audio: on time, load 38 %; the slowest block took 116 ms (taps: stream).\",\"alarm\":false}},"
        "\"load\":{\"cycle_pct\":35,\"margin_pct\":70,\"streams_with_sound\":2,\"shared\":1,\"asleep\":1,\"not_sent\":1,"
        "\"lost\":12,\"short\":true,\"saving\":true,"
        "\"text\":\"Kit load 35 %: 2 streams with sound, 1 shared, 1 asleep; 1 not sent; 12 lost.\"}}}";
    const size_t n = strlen(answer), t = strlen(tail);
    TEST_ASSERT_TRUE(n > t);
    TEST_ASSERT_EQUAL_STRING(tail, answer + n - t);

    /* behind real time: the alarm line; without the follower (followed false) 1..198 is the alarm, as before */
    fake.snap.stall.blocks_per_s = 147;
    fake.snap.stall.lean = true;
    fake.snap.stall.lean_s = 12;
    fake.snap.stall.now = (hub_api_block_t){.block_us = 30000, .cause = "taps", .tap = "stream", .at_ms = 8200000};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"lean\":true,\"lean_s\":12,\"text\":\"Audio: BEHIND real time (147 blocks a second): every output breaks up; "
        "cause taps: stream.\",\"alarm\":true}},\"load\":");
    /* control-api.md "When the line is an alarm" (2026-11-05): the follower says behind, the same line */
    fake.snap.stall.followed = true;
    fake.snap.stall.alarm = true;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"text\":\"Audio: BEHIND real time (147 blocks a second): every output breaks up; cause taps: stream.\","
        "\"alarm\":true}},\"load\":");
    /* ... a second seen on the kit of 2026-11-05: 198 blocks, nothing grew: the note, alarm false */
    fake.snap.stall.alarm = false;
    fake.snap.stall.blocks_per_s = 198;
    fake.snap.stall.now = (hub_api_block_t){.block_us = 7700, .cause = "router", .tap = "none", .at_ms = 8300000};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"text\":\"Audio: slow for a moment (198 blocks a second); the output buffers covered it; cause router.\","
        "\"alarm\":false}},\"load\":");
    /* ... on time again: the follower's alarm (stale or not) never makes 200 blocks an alarm */
    fake.snap.stall.alarm = true;
    fake.snap.stall.blocks_per_s = 200;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"text\":\"Audio: on time, load 38 %; the slowest block took 116 ms (taps: stream).\",\"alarm\":false}},");

    /* a hub of before (no names yet: NULL reads none) */
    memset(&fake.snap.stall, 0, sizeof fake.snap.stall);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"cause\":\"none\",\"at_ms\":0,\"parts_us\":");
    has("\"text\":\"Audio: not measured yet.\",\"alarm\":false}}");

    /* a fake of before: none of them, the status as before */
    fake.snap.audio_fields = false;
    fake.snap.load_fields = false;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"audio\""));
    TEST_ASSERT_NULL(strstr(answer, "\"load\""));
    TEST_ASSERT_NULL(strstr(answer, "\"sound\""));
    TEST_ASSERT_NULL(strstr(answer, "shared_with"));
    TEST_ASSERT_NULL(strstr(answer, "tap_overruns"));
    has("\"quiet_streams\":[8]}},\"tools\":");
}

static void test_api_laptop_key(void)
{
    const hub_api_who_t lan = {.from = HUB_API_FROM_LAN, .client = "show-player/0.30", .addr = "192.168.50.20"};
    fake_plan();
    fake.key = (hub_api_laptop_key_t){.port = 5100, .hub_encode_max = 4, .key = "000102030405060708090a0b0c0d0e0f"};
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/laptop-input"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"port\":5100,\"key\":\"000102030405060708090a0b0c0d0e0f\","
                             "\"hub_encode_max\":4}}",
                             answer);
    TEST_ASSERT_EQUAL_STRING("cable hubctl", fake.who); /* hub_ctl journals the read with who asks */
    TEST_ASSERT_EQUAL(0, fake.journals);                /* console_api never: the key stays in the answer */

    /* over the LAN only once the transport checks the read as a change (hub_web: X-Hub-Client, the PIN) */
    TEST_ASSERT_EQUAL(501, ask_as(&FAKE, &lan, "GET /api/v1/laptop-input"));
    has("\"error\":\"NOT_SUPPORTED\",\"message\":\"This hub gives the laptop key over the laptop cable only "
        "(hubctl serve).\"}}");
    TEST_ASSERT_EQUAL(1, fake.key_reads);
    console_api_lan_key_checked(true);
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE, &lan, "GET /api/v1/laptop-input"));
    has("\"key\":\"000102030405060708090a0b0c0d0e0f\"");
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 show-player/0.30", fake.who);
    console_api_lan_key_checked(false);

    /* the hub takes no laptop frames now */
    fake.key_err = HUB_API_ERR_NOT_SUPPORTED;
    TEST_ASSERT_EQUAL(501, ask("GET /api/v1/laptop-input"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":501,\"body\":{\"ok\":false,\"error\":\"NOT_SUPPORTED\",\"message\":"
                             "\"The hub takes no laptop-encoded streams now.\"}}",
                             answer);
    /* never in info or status */
    fake.key_err = HUB_API_OK;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "0a0b0c0d"));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "0a0b0c0d"));
    /* a hub without the reader (a fake of before): an unknown request, as an older hub */
    TEST_ASSERT_EQUAL(404, ask_as(&OLD, NULL, "GET /api/v1/laptop-input"));
}

/* ADR-0025: a reload or apply taken in show mode names its rule (names, plan) after phone_changes; impact encode */
static void test_api_taken_rule(void)
{
    fake_reset(HUB_API_SHOW, 8);
    fake_answers(HUB_API_ERR_CONFIRM_REQUIRED, "On air: confirm first.");
    snprintf(fake.result.confirm_text, sizeof fake.result.confirm_text, "%s",
             "Applying changes which phone streams the hub encodes and their quality: a phone stream may lose sound "
             "for a moment.");
    fake.result.impact = HUB_API_IMPACT_PHONE | HUB_API_IMPACT_ENCODE;
    fake.result.phone_changes = 0x3;
    fake.result.show_rule = "plan";
    TEST_ASSERT_EQUAL(409, ask("POST /api/v1/action/profile_apply name=film-2.ini"));
    has("\"impact\":[\"phone\",\"encode\"],\"restarts\":[],\"phone_changes\":[1,2],\"rule\":\"plan\"}}");

    fake_answers(HUB_API_OK, NULL);
    fake.result.impact = HUB_API_IMPACT_LIVE;
    fake.result.show_rule = "names";
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"live\"],\"apply\":null,\"rule\":\"names\"}}", answer);
    /* outside show mode hub_ctl gives none: the answer as before; never for another action */
    fake.result.show_rule = NULL;
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/reload_profile confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true,\"impact\":[\"live\"],\"apply\":null}}", answer);
    fake.result.show_rule = "plan";
    TEST_ASSERT_EQUAL(200, ask("POST /api/v1/action/stop confirm=1"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":200,\"body\":{\"ok\":true}}", answer);
}

/* ------------------------------------------------------------------------- */
/* Listeners: the phones' reports (ADR-0034, control-api.md "Listeners")      */
/* ------------------------------------------------------------------------- */

#define LSN_NOW 1000000u
#define LSN_PHONE_MAX_TEST 640 /* console_api.c's LSN_PHONE_MAX: the room kept free for one phone */

/* What hub_ctl_get_listeners() works from: net_mcast's table (a copy) and its counters; err = what it answers. */
static struct {
    hub_api_err_t err;
    hub_api_lsn_phone_t ph[HUB_API_LSN_PHONES_MAX];
    size_t n;
    hub_api_lsn_source_t src;
    int calls, stream;
    unsigned asked_n;
} lsn;

static hub_api_err_t fake_listeners(int stream, unsigned n, hub_api_lsn_answer_t *out)
{
    lsn.calls++;
    lsn.stream = stream;
    lsn.asked_n = n;
    if (lsn.err != HUB_API_OK) {
        hub_api_lsn_answer(NULL, 0, NULL, NULL, 0, 0, out); /* off, empty */
        return lsn.err;
    }
    hub_api_lsn_answer(lsn.ph, lsn.n, &lsn.src, &fake.snap.profile, stream, n, out);
    return HUB_API_OK;
}

static const console_hub_t FAKE_LSN = {
    .snapshot = fake_snapshot,
    .journal = f_journal,
    .act = fake_act,
    .profile_list = fake_list,
    .profile_read = fake_read,
    .laptop_key = fake_key,
    .listeners = fake_listeners,
};

/* The table of hub_api's test_lsn.c and api_sim's sim_listeners.VECTOR, at LSN_NOW: 12 phones, 11 kept. */
static void lsn_vector(void)
{
    static const struct {
        uint32_t id;
        uint8_t stream, path, reason;
        uint16_t received, lost, late;
        int16_t behind;
        uint32_t last;
        bool left;
    } V[] = {
        {0x0000000a, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 995000, false},
        {0x0000000b, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 4, 2, 140, 998000, false},
        {0x0000000c, 1, HUB_API_LSN_PATH_MULTICAST, 1, 500, 2, 0, 0, 999000, false},
        {0x00000001, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 60, 997000, false},
        {0x00000002, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 10, 996000, false},
        {0x00000003, 1, HUB_API_LSN_PATH_MULTICAST, 16, 500, 2, 0, 0, 990000, false},
        {0x00000004, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 970000, false},
        {0x00000005, 2, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 999500, true},
        {0x00000006, 2, HUB_API_LSN_PATH_DIRECT, 0, 0, 0, 0, 0, 999999, false},
        {0x00000007, 0, HUB_API_LSN_PATH_MULTICAST, 3, 500, 0, 0, 0, 999000, false},
        {0x00000008, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 399999, false},
        {0x00000009, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 960000, false},
    };
    memset(&lsn, 0, sizeof lsn);
    for (size_t i = 0; i < sizeof V / sizeof V[0]; i++) {
        lsn.ph[i] = (hub_api_lsn_phone_t){.id = V[i].id, .last_ms = V[i].last, .stream = V[i].stream,
                                          .path = V[i].path, .reason = V[i].reason, .clock = HUB_API_LSN_CLOCK_OK,
                                          .frames = V[i].path == HUB_API_LSN_PATH_DIRECT ? 1 : 0, .left = V[i].left,
                                          .window_ms = 10000, .received = V[i].received, .lost = V[i].lost,
                                          .concealed = (uint16_t)(V[i].lost + V[i].late), .late = V[i].late,
                                          .behind_ms = V[i].behind, .output_ms = -1, .delay_ms = 150,
                                          .clock_ppm10 = HUB_API_LSN_PPM_UNKNOWN};
    }
    lsn.n = sizeof V / sizeof V[0];
    lsn.src.on = true;
    lsn.src.reports = 1830;
    lsn.src.rejected = 2;
    lsn.src.dropped = 1;
    lsn.src.now_ms = LSN_NOW;
    for (unsigned s = 1; s <= 4; s++) {
        lsn.src.sent[s] = true;
    }
}

/* n phones on streams 1..4, varied: the table at its 500-phone limit when n is 500. */
static void lsn_crowd(unsigned n)
{
    memset(&lsn, 0, sizeof lsn);
    for (unsigned i = 0; i < n; i++) {
        const bool direct = i % 3 != 0;
        lsn.ph[i] = (hub_api_lsn_phone_t){.id = 0x10000u + i * 7919u, .last_ms = LSN_NOW - 1000u - i * 10u,
                                          .stream = (uint8_t)(1 + i % 4),
                                          .path = direct ? HUB_API_LSN_PATH_DIRECT : HUB_API_LSN_PATH_MULTICAST,
                                          .reason = direct ? 0 : HUB_API_LSN_REASON_FULL,
                                          .timing = HUB_API_LSN_TIMING_LATE_WIFI, .clock = HUB_API_LSN_CLOCK_OK,
                                          .frames = direct ? 1 : 0, .window_ms = 10000, .received = 500,
                                          .lost = (uint16_t)(i % 5), .concealed = (uint16_t)(i % 5),
                                          .late = (uint16_t)(i % 3), .behind_ms = (int16_t)((int)(i % 7) * 20 - 20),
                                          .output_ms = 45, .delay_ms = 150, .clock_ppm10 = (int16_t)(i % 201) - 100,
                                          .app = "1.0.0+52"};
    }
    lsn.n = n;
    lsn.src.on = true;
    lsn.src.reports = 100000;
    lsn.src.now_ms = LSN_NOW;
    for (unsigned s = 1; s <= 4; s++) {
        lsn.src.sent[s] = true;
    }
}

/* The ids appear in this order in the answer (as phones, not as a stream's worst). */
static void lsn_order(const char *const *ids, int n)
{
    const char *at = answer;
    for (int i = 0; i < n; i++) {
        char key[48];
        snprintf(key, sizeof key, "{\"id\":\"%s\",\"stream\":", ids[i]);
        const char *p = strstr(at, key);
        TEST_ASSERT_NOT_NULL_MESSAGE(p, key);
        at = p + 1;
    }
}

static void test_api_listeners_query_and_off(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    /* a hub without the member answers as a hub of before this addition */
    TEST_ASSERT_EQUAL(404, ask("GET /api/v1/listeners"));
    has("\"error\":\"NOT_FOUND\"");
    has("\"message\":\"Unknown request /api/v1/listeners.\"");

    lsn_vector();
    static const char *const BAD[][3] = {{"stream=0", "stream", "stream: 1..16"},
                                         {"stream=17", "stream", "stream: 1..16"},
                                         {"stream=", "stream", "stream: 1..16"},
                                         {"stream=x&n=5", "stream", "stream: 1..16"},
                                         {"n=201", "n", "n: 0..200"},
                                         {"n=", "n", "n: 0..200"},
                                         {"n=abc", "n", "n: 0..200"},
                                         {"n=-1", "n", "n: 0..200"},
                                         {"n=1e1", "n", "n: 0..200"}};
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        char req[64];
        snprintf(req, sizeof req, "GET /api/v1/listeners?%s", BAD[i][0]);
        TEST_ASSERT_EQUAL_MESSAGE(400, ask_as(&FAKE_LSN, NULL, req), req);
        char want[128];
        snprintf(want, sizeof want, "\"error\":\"BAD_ARG\",\"message\":\"%s\"", BAD[i][2]);
        has(want);
        snprintf(want, sizeof want, "\"field\":\"%s\"", BAD[i][1]);
        has(want);
    }
    TEST_ASSERT_EQUAL_MESSAGE(0, lsn.calls, "a bad query never reaches hub_ctl");
    TEST_ASSERT_EQUAL(0, fake.journals);

    /* a build without phone streams: 501 with the contract's sentence */
    lsn.err = HUB_API_ERR_NOT_SUPPORTED;
    TEST_ASSERT_EQUAL(501, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners"));
    TEST_ASSERT_EQUAL_STRING("{\"status\":501,\"body\":{\"ok\":false,\"error\":\"NOT_SUPPORTED\",\"message\":"
                             "\"This hub's build has no phone streams: no listener reports.\"}}",
                             answer);
    TEST_ASSERT_EQUAL(1, lsn.calls);
    TEST_ASSERT_EQUAL(501, ask_to(&FAKE_LSN, "GET /api/v1/listeners", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(1, sink.pieces);
    TEST_ASSERT_TRUE(valid_json(sink.buf));
}

static void test_api_listeners_answer(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    lsn_vector();
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners"));
    TEST_ASSERT_EQUAL(0, lsn.stream);
    TEST_ASSERT_EQUAL_UINT(HUB_API_LSN_LIST_DEFAULT, lsn.asked_n);
    has("{\"status\":200,\"body\":{\"on\":true,\"uptime_ms\":1000000,\"window_ms\":10000,\"silent_ms\":25000,"
        "\"keep_ms\":600000,\"phones_max\":500,\"totals\":{\"phones\":8,\"direct\":5,\"multicast\":3,\"left\":1,"
        "\"silent\":2,\"known\":11,\"reports\":1830,\"rejected\":2,\"dropped\":1},\"streams\":[{\"stream\":1,\"name\":\"");
    /* stream 1 in full: 6 playing, 2 silent; the worst three by the listing order */
    char want[1024];
    snprintf(want, sizeof want,
             "{\"stream\":1,\"name\":\"%s\",\"phones\":6,\"direct\":4,\"multicast\":2,\"left\":0,\"silent\":2,"
             "\"loss_pct\":{\"median\":0.0,\"p95\":1.2},\"behind_ms\":{\"median\":0,\"p95\":140},\"worst\":["
             "{\"id\":\"0000000b\",\"loss_pct\":1.2,\"behind_ms\":140},{\"id\":\"00000003\",\"loss_pct\":0.4,"
             "\"behind_ms\":0},{\"id\":\"0000000c\",\"loss_pct\":0.4,\"behind_ms\":0}]},",
             hub_api_lsn_stream_name(&fake.snap.profile, 1));
    has(want);
    /* streams 1..4 as sent, then 0: a stream with no phone has null figures and no worst */
    snprintf(want, sizeof want,
             "{\"stream\":3,\"name\":\"%s\",\"phones\":0,\"direct\":0,\"multicast\":0,\"left\":0,\"silent\":0,"
             "\"loss_pct\":null,\"behind_ms\":null,\"worst\":[]},",
             hub_api_lsn_stream_name(&fake.snap.profile, 3));
    has(want);
    has("{\"stream\":0,\"name\":\"\",\"phones\":1,\"direct\":0,\"multicast\":1,\"left\":0,\"silent\":0,"
        "\"loss_pct\":{\"median\":0.0,\"p95\":0.0},\"behind_ms\":{\"median\":0,\"p95\":0},\"worst\":[]}],\"phones\":[");
    /* the phones in the listing order: playing, the worst first; silent; left. The expired one is not kept. */
    static const char *const ORDER[] = {"0000000b", "00000003", "0000000c", "00000001", "00000002", "00000006",
                                        "00000007", "0000000a", "00000004", "00000009", "00000005"};
    lsn_order(ORDER, 11);
    TEST_ASSERT_NULL(strstr(answer, "{\"id\":\"00000008\",\"stream\""));
    TEST_ASSERT_EQUAL_size_t(11, count(answer, "\"reports_lost\":"));
    has("{\"id\":\"0000000b\",\"stream\":1,\"state\":\"playing\",\"path\":\"direct\",\"reason\":\"none\",\"age_ms\":2000,"
        "\"app\":\"\",\"window_ms\":10000,\"received\":500,\"lost\":4,\"concealed\":6,\"late\":2,\"loss_pct\":1.2,"
        "\"behind_ms\":140,\"output_ms\":-1,\"delay_ms\":150,\"timing\":\"off\",\"clock\":\"ok\",\"clock_ppm\":null,"
        "\"frames\":1,\"captions\":false,\"voice\":false,\"screen_off\":false,\"reports_lost\":0}");
    has("{\"id\":\"0000000c\",\"stream\":1,\"state\":\"playing\",\"path\":\"multicast\",\"reason\":\"full\"");
    has("{\"id\":\"00000003\",\"stream\":1,\"state\":\"playing\",\"path\":\"multicast\",\"reason\":\"no_offer\"");
    has("{\"id\":\"00000007\",\"stream\":0,\"state\":\"playing\",\"path\":\"multicast\",\"reason\":\"unknown_stream\"");
    has("{\"id\":\"00000004\",\"stream\":1,\"state\":\"silent\"");
    has("{\"id\":\"00000005\",\"stream\":2,\"state\":\"left\"");
    has("\"listed\":11,\"more\":0,\"text\":\"Listeners: 8 phones (5 direct copy, 3 shared stream); 2 stopped reporting.\"}}");
    TEST_ASSERT_EQUAL(0, fake.journals); /* a read: not journaled */

    /* ?n=0: the figures only; ?stream=2&n=1: that stream (the totals stay over all), its first phone, the rest in more */
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=0"));
    has("\"phones\":[],\"listed\":0,\"more\":11,");
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=1&stream=2"));
    TEST_ASSERT_EQUAL(2, lsn.stream);
    TEST_ASSERT_EQUAL_UINT(1, lsn.asked_n);
    has("\"totals\":{\"phones\":8,");
    TEST_ASSERT_EQUAL_size_t(1, count(answer, "{\"stream\":"));
    has("\"streams\":[{\"stream\":2,");
    has("\"phones\":[{\"id\":\"00000006\",\"stream\":2,\"state\":\"playing\"");
    has("\"listed\":1,\"more\":1,");

    /* off (the phone streams do not run): no streams, no phones, the counters kept */
    lsn.src.on = false;
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners"));
    has("{\"on\":false,\"uptime_ms\":1000000,");
    has("\"totals\":{\"phones\":0,\"direct\":0,\"multicast\":0,\"left\":0,\"silent\":0,\"known\":0,\"reports\":1830,"
        "\"rejected\":2,\"dropped\":1},\"streams\":[],\"phones\":[],\"listed\":0,\"more\":0,"
        "\"text\":\"Listener reports: off (the phone streams do not run).\"}}");
    /* on, nobody has reported */
    lsn.src.on = true;
    lsn.n = 0;
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners"));
    has("\"streams\":[{\"stream\":1,");
    has("\"phones\":[],\"listed\":0,\"more\":0,\"text\":\"Listeners: no phone has reported yet.\"}}");
}

/* hub_api_lsn_pct() / hub_api_lsn_ppm() are the contract's text: the JSON numbers equal it for every value */
static void test_api_listeners_numbers(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    lsn_vector();
    lsn.n = 1;
    for (unsigned pml = 0; pml <= 1000; pml++) { /* loss_pct = 100 * (lost + late) / (received + lost): pml per mille */
        lsn.ph[0].received = (uint16_t)(1000 - pml);
        lsn.ph[0].lost = (uint16_t)pml;
        lsn.ph[0].late = 0;
        lsn.ph[0].last_ms = LSN_NOW - 1;
        TEST_ASSERT_EQUAL_UINT16(pml, hub_api_lsn_loss_pml(&lsn.ph[0]));
        TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=1"));
        char text[8], want[48];
        snprintf(want, sizeof want, "\"loss_pct\":%s,\"behind_ms\"", hub_api_lsn_pct((uint16_t)pml, text));
        has(want);
    }
    static const int16_t PPM[] = {-32767, -3276, -1000, -101, -10, -9, -1, 0, 1, 9, 10, 100, 2000, 32767};
    for (size_t i = 0; i < sizeof PPM / sizeof PPM[0]; i++) {
        lsn.ph[0].clock_ppm10 = PPM[i];
        TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=1"));
        char text[8], want[48];
        TEST_ASSERT_TRUE(hub_api_lsn_ppm(PPM[i], text));
        snprintf(want, sizeof want, "\"clock_ppm\":%s,\"frames\"", text);
        has(want);
    }
}

static void test_api_listeners_pieces(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    lsn_crowd(HUB_API_LSN_PHONES_MAX);

    /* the cable: every phone asked for (200 of the 500), in pieces of at most the buffer */
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(sink.buf), "listeners n=200");
    TEST_ASSERT_EQUAL_INT(0, strncmp(sink.buf, "{\"status\":200,\"body\":{\"on\":true,\"uptime_ms\":1000000,", 50));
    TEST_ASSERT_EQUAL_size_t(200, count(sink.buf, "\"reports_lost\":"));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "\"listed\":200,\"more\":300,\"text\":\"Listeners: "));
    TEST_ASSERT_TRUE(sink.pieces > 15);
    TEST_ASSERT_TRUE(sink.largest < CONSOLE_STREAM_MIN);
    printf("listeners n=200 of 500: %u bytes in %d pieces\n", (unsigned)sink.len, sink.pieces);
    const size_t whole = sink.len;

    /* a bigger buffer: the same answer in fewer pieces; the HTTP body is the cable's line after "body": */
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LSN, "GET /api/v1/listeners?n=200", 20480));
    TEST_ASSERT_EQUAL_size_t(whole, sink.len);
    TEST_ASSERT_TRUE(sink.pieces < 8);
    static char line[400 * 1024];
    TEST_ASSERT_TRUE(whole < sizeof line);
    memcpy(line, sink.buf, whole + 1);
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    TEST_ASSERT_FALSE(head.text);
    TEST_ASSERT_EQUAL_size_t(whole - (CONSOLE_ANSWER_OVERHEAD - 1) - 1, sink.len);
    TEST_ASSERT_EQUAL_INT(0, memcmp(line + CONSOLE_ANSWER_OVERHEAD - 1, sink.buf, sink.len));
    TEST_ASSERT_TRUE(valid_json(sink.buf));

    /* the stream asked for and its phones only: stream 3 has 125 of the 500 */
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LSN, "GET /api/v1/listeners?stream=3&n=100", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE(valid_json(sink.buf));
    TEST_ASSERT_EQUAL_size_t(100, count(sink.buf, "\"reports_lost\":"));
    TEST_ASSERT_EQUAL_size_t(100, count(sink.buf, "\"stream\":3,\"state\""));
    TEST_ASSERT_NOT_NULL(strstr(sink.buf, "\"listed\":100,\"more\":25,"));

    /* into one buffer (console_api_answer_as): the first phones that fit, the rest counted in `more` */
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=200"));
    const size_t listed = count(answer, "\"reports_lost\":");
    TEST_ASSERT_TRUE(listed > 30 && listed < 200);
    char tail[64];
    snprintf(tail, sizeof tail, "\"listed\":%u,\"more\":%u,", (unsigned)listed, (unsigned)(500 - listed));
    has(tail);
    /* ... the same phones as the pieces' first ones */
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    const char *a = strstr(answer, "\"phones\":[");
    const char *b = strstr(sink.buf, "\"phones\":[");
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    const char *end = strstr(a, "],\"listed\"");
    TEST_ASSERT_NOT_NULL(end);
    TEST_ASSERT_EQUAL_INT(0, strncmp(a, b, (size_t)(end - a)));

    /* a reader that goes away: the hub stops writing; a body sink that refuses before the first byte gets nothing */
    sink.stop_after = 3;
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(3, sink.pieces);
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(3, sink.pieces);
    sink.stop_after = 0;
    head.nobody = true;
    TEST_ASSERT_EQUAL(200, ask_body(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    TEST_ASSERT_EQUAL(0, sink.pieces);
    head.nobody = false;

    /* a buffer below the minimum: BUSY for the body */
    TEST_ASSERT_EQUAL(503, ask_body(&FAKE_LSN, "GET /api/v1/listeners", 2048));
}

/* Every field at its largest and every text escaped: one phone and one stream stay inside the room kept free. */
static void test_api_listeners_largest(void)
{
    fake_reset(HUB_API_ON_AIR, 4);
    lsn_vector();
    memset(fake.snap.profile.bcast[0].name, '"', sizeof fake.snap.profile.bcast[0].name - 1);
    fake.snap.profile.bcast[0].enabled = true;
    hub_api_lsn_phone_t big = {.id = 0xffffffffu, .last_ms = 1, .stream = 1, .path = HUB_API_LSN_PATH_MULTICAST,
                               .reason = HUB_API_LSN_REASON_UNKNOWN_STREAM, .timing = HUB_API_LSN_TIMING_LATE_OUTPUT,
                               .clock = HUB_API_LSN_CLOCK_UNKNOWN, .frames = 255, .captions = true, .voice = true,
                               .screen_off = true, .window_ms = 65535, .received = 1, .lost = 65535, .concealed = 65535,
                               .late = 65535, .behind_ms = -32768, .output_ms = -32768, .delay_ms = 65535,
                               .clock_ppm10 = -32767, .reports_lost = 65535};
    memset(big.app, '"', HUB_API_LSN_APP_MAX);
    lsn.n = 1;
    big.last_ms = 4294967295u - 599999u; /* the oldest report the hub still keeps: silent, 6 digits of age */
    lsn.ph[0] = big;
    lsn.src.now_ms = 4294967295u;
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=0"));
    const size_t none = strlen(answer);
    TEST_ASSERT_EQUAL(200, ask_as(&FAKE_LSN, NULL, "GET /api/v1/listeners?n=1"));
    const size_t one = strlen(answer);
    printf("listeners: largest phone about %u bytes, room kept free %u\n", (unsigned)(one - none),
           (unsigned)LSN_PHONE_MAX_TEST);
    TEST_ASSERT_TRUE(one - none < LSN_PHONE_MAX_TEST);
    has("\"loss_pct\":100.0,\"behind_ms\":-32768,\"output_ms\":-32768,\"delay_ms\":65535,\"timing\":\"late_output\","
        "\"clock\":\"unknown\",\"clock_ppm\":-3276.7,\"frames\":255,\"captions\":true,\"voice\":true,\"screen_off\":true,"
        "\"reports_lost\":65535}");
    has("\"app\":\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\"");
    /* the 17 streams a phone may name, 200 such phones through the smallest buffer: complete JSON */
    lsn_crowd(HUB_API_LSN_PHONES_MAX);
    for (unsigned i = 0; i < HUB_API_LSN_PHONES_MAX; i++) {
        lsn.ph[i].stream = (uint8_t)(i % 17);
        lsn.ph[i].lost = 65535;
        lsn.ph[i].late = 65535;
        lsn.ph[i].behind_ms = -32768;
        memset(lsn.ph[i].app, '"', HUB_API_LSN_APP_MAX);
    }
    for (unsigned s = 1; s <= 16; s++) {
        lsn.src.sent[s] = true;
    }
    TEST_ASSERT_EQUAL(200, ask_to(&FAKE_LSN, "GET /api/v1/listeners?n=200", CONSOLE_STREAM_MIN));
    TEST_ASSERT_TRUE_MESSAGE(valid_json(sink.buf), "17 streams, 200 phones, everything escaped");
    TEST_ASSERT_EQUAL_size_t(17, count(sink.buf, "{\"stream\":"));
    TEST_ASSERT_EQUAL_size_t(200, count(sink.buf, "\"reports_lost\":"));
    TEST_ASSERT_TRUE(sink.largest < CONSOLE_STREAM_MIN);
}

static void test_api_listeners_status(void)
{
    /* a fake of before: no status.listeners, no feature flag */
    fake_reset(HUB_API_ON_AIR, 4);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_NULL(strstr(answer, "\"listeners\""));
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    TEST_ASSERT_NULL(strstr(answer, "\"listeners\""));

    /* the hub: the last field of status, and the last feature */
    fake.snap.listeners_fields = true;
    fake.snap.listeners_supported = true;
    hub_api_lsn_summary_t *l = &fake.snap.listeners;
    l->on = true;
    l->totals = (hub_api_lsn_totals_t){.phones = 37, .direct = 30, .multicast = 7, .left = 2, .silent = 1, .known = 40};
    hub_api_lsn_text(&l->totals, true, l->text, sizeof l->text);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"log\":false,\"listeners\":true},");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    static const char TAIL[] = "\"listeners\":{\"on\":true,\"phones\":37,\"direct\":30,\"multicast\":7,\"silent\":1,"
                               "\"text\":\"Listeners: 37 phones (30 direct copy, 7 shared stream); 1 stopped reporting.\"}}}";
    TEST_ASSERT_EQUAL_STRING(TAIL, answer + strlen(answer) - (sizeof TAIL - 1));
    /* after load, with the earlier additions */
    const hub_api_lsn_summary_t on = *l;
    fake_stall_load(); /* resets the fake */
    fake.snap.listeners_fields = true;
    fake.snap.listeners = on;
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"saving\":true,\"text\":\"");
    TEST_ASSERT_EQUAL_STRING(TAIL, answer + strlen(answer) - (sizeof TAIL - 1));
    has("},\"listeners\":{\"on\":true,");
    TEST_ASSERT_TRUE(valid_json(answer));

    /* a build without phone streams: the flag false, status.listeners off with zeros */
    fake.snap.listeners_supported = false;
    memset(&fake.snap.listeners, 0, sizeof fake.snap.listeners);
    hub_api_lsn_text(&fake.snap.listeners.totals, false, fake.snap.listeners.text, sizeof fake.snap.listeners.text);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
    has("\"show_plan\":true,\"listeners\":false}");
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    has("\"listeners\":{\"on\":false,\"phones\":0,\"direct\":0,\"multicast\":0,\"silent\":0,"
        "\"text\":\"Listener reports: off (the phone streams do not run).\"}}}");

    /* the largest status stays inside its room with the longest line */
    fake_mono16_phones();
    fake.snap.listeners_fields = true;
    fake.snap.listeners = (hub_api_lsn_summary_t){.on = true, .totals = {65535, 65535, 65535, 65535, 65535, 65535,
                                                                         4294967295u, 4294967295u, 4294967295u}};
    hub_api_lsn_text(&fake.snap.listeners.totals, true, fake.snap.listeners.text, sizeof fake.snap.listeners.text);
    TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
    TEST_ASSERT_TRUE(valid_json(answer));
}

/* ---- The answer cache of GET status and info (console_hub_t.cached, 2026-10-26) ---- */

/* hub_ctl_answer_cached() on the host: hub_api's cache with the test's clock and generation. */
static struct {
    hub_api_cache_t c[HUB_API_CACHES];
    char buf[HUB_API_CACHES][24576];
    uint32_t now_ms, gen;
} cache;

static size_t fake_cached(hub_api_cache_id_t id, hub_api_cache_build_fn build, void *ctx, char *out, size_t cap,
                          int *status)
{
    return hub_api_cache_answer(&cache.c[id], cache.now_ms, cache.gen, hub_api_cache_max_age_ms(id), build, ctx, out,
                                cap, status, NULL);
}

static void fake_source(char *out, size_t cap)
{
    snprintf(out, cap, "%s", fake.snap.source); /* hub_ctl_get_profile_source(): the file, or "default" */
}

static void cache_reset(void)
{
    memset(&cache, 0, sizeof cache);
    for (int i = 0; i < HUB_API_CACHES; i++) {
        hub_api_cache_init(&cache.c[i], cache.buf[i], sizeof cache.buf[i], NULL);
    }
    cache.now_ms = 5000;
}

static void test_api_cache_same_bytes(void)
{
    console_hub_t cached = FAKE;
    cached.cached = fake_cached;
    static char plain[sizeof answer];
    static const char *const READS[] = {"GET /api/v1/status", "GET /api/v1/info"};
    for (int r = 0; r < 2; r++) {
        fake_mono16_phones(); /* the largest status the tests know */
        fake_chain();
        fake_net(); /* ... with the hub's address (2026-10-26): its keys, status.network */
        cache_reset();
        /* the same state: the answer through the cache is the answer of today, byte for byte */
        TEST_ASSERT_EQUAL(200, ask(READS[r]));
        memcpy(plain, answer, sizeof answer);
        snapshots = 0;
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, READS[r]));
        TEST_ASSERT_EQUAL_STRING(plain, answer);
        TEST_ASSERT_EQUAL(1, snapshots);

        /* within the age, a counter moved: the polls copy the first answer, no snapshot */
        fake.snap.uptime_ms += 100;
        fake.snap.pin_set = !fake.snap.pin_set;
        cache.now_ms += hub_api_cache_max_age_ms((hub_api_cache_id_t)r) - 1;
        memset(answer, 'x', sizeof answer);
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, READS[r]));
        TEST_ASSERT_EQUAL_STRING(plain, answer);
        TEST_ASSERT_EQUAL(1, snapshots);
        /* the body alone (hub_web's way) from the copy: today's body */
        TEST_ASSERT_EQUAL(200, ask_body(&cached, READS[r], sizeof answer));
        TEST_ASSERT_EQUAL(1, snapshots);
        TEST_ASSERT_EQUAL_MEMORY(plain + strlen("{\"status\":200,\"body\":"), sink.buf, sink.len);

        /* its age reached: built anew, with the new state */
        cache.now_ms += 1;
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, READS[r]));
        TEST_ASSERT_EQUAL(2, snapshots);
        memcpy(plain, answer, sizeof answer);
        TEST_ASSERT_EQUAL(200, ask(READS[r])); /* = what an uncached hub answers for this state */
        TEST_ASSERT_EQUAL_STRING(plain, answer);
    }
}

/* The encoder card's fields (ADR-0035, the airtime guard) through the cache: the same bytes as the uncached answer, in
 * the largest status the tests know, and a change of the guard (hub_ctl's generation moved) at once. */
static void test_api_cache_card_fields(void)
{
    console_hub_t cached = FAKE;
    cached.cached = fake_cached;
    static char plain[sizeof answer];
    static const hub_api_encoder_state_t STATES[] = {HUB_API_ENCODER_UP, HUB_API_ENCODER_LOST};
    for (int k = 0; k < 2; k++) {
        const bool up = STATES[k] == HUB_API_ENCODER_UP;
        fake_mono16_phones();
        fake_net(); /* both additions at once: the card's fields and the hub's address (2026-10-26) */
        console_snapshot_t *s = &fake.snap;
        s->encoder_fields = true;
        s->encoder_card = true;
        s->card = (hub_api_plan_card_t){.card_encoded = up ? 16 : 0, .card_kbps = up ? 64 : 0, .air_rate_mbps = 6,
                                        .air_permille = up ? 354 : 0, .air_over = up, .air_since_ms = up ? 86420 : 0};
        s->encoder = (hub_api_encoder_t){.state = STATES[k], .channels = 16, .streams = s->card.card_encoded,
                                         .kbps = s->card.card_kbps, .load_permille = up ? 420 : 0,
                                         .losses = up ? 0 : 1};
        cache_reset();
        TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
        memcpy(plain, answer, sizeof answer);
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
        TEST_ASSERT_EQUAL_STRING(plain, answer);
        has(up ? "\"card_encoded\":16,\"card_kbps\":64,\"air_rate_mbps\":6,\"air_permille\":354,\"air_over\":true,"
                 "\"air_since_ms\":86420},\"network\":{"
               : "\"card_encoded\":0,\"card_kbps\":0,\"air_rate_mbps\":6,\"air_permille\":0,\"air_over\":false,"
                 "\"air_since_ms\":0},\"network\":{");
        has(up ? "\"encoder\":{\"state\":\"up\",\"channels\":16,\"streams\":16,\"kbps\":64,\"load_permille\":420,"
                 "\"losses\":0}},\"tools\":"
               : "\"encoder\":{\"state\":\"lost\",\"channels\":16,\"streams\":0,\"kbps\":0,\"load_permille\":0,"
                 "\"losses\":1}},\"tools\":");
        TEST_ASSERT_TRUE(valid_json(answer));
        /* info: the card's flag, then the address's two (the contract's order), the same bytes */
        TEST_ASSERT_EQUAL(200, ask("GET /api/v1/info"));
        memcpy(plain, answer, sizeof answer);
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/info"));
        TEST_ASSERT_EQUAL_STRING(plain, answer);
        has("\"encoder_card\":true,\"hub_address\":true,\"restart\":true},\"usb_port\":");

        /* the guard moved and hub_ctl's generation with it: the next status, 1 ms later, shows it */
        s->card.air_permille = 120;
        s->card.air_over = false;
        s->card.air_since_ms = 0;
        cache.gen++;
        cache.now_ms += 1;
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
        has("\"air_permille\":120,\"air_over\":false,\"air_since_ms\":0},\"network\":{");
        TEST_ASSERT_EQUAL(200, ask("GET /api/v1/status"));
        memcpy(plain, answer, sizeof answer);
        TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
        TEST_ASSERT_EQUAL_STRING(plain, answer);
    }
}

static void test_api_cache_change_at_once(void)
{
    console_hub_t cached = FAKE;
    cached.cached = fake_cached;
    fake_reset(HUB_API_ON_AIR, 8);
    cache_reset();
    TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
    has("\"state\":\"on_air\"");
    /* STOP went through hub_ctl (its generation moved): the next status, 1 ms later, shows it */
    fake.snap.state = HUB_API_SETUP;
    fake.snap.on_air = false;
    cache.gen++;
    cache.now_ms += 1;
    TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
    has("\"state\":\"setup\"");

    /* hub_address went through hub_ctl (its generation moved): the next status, 1 ms later, has next_start */
    fake_net();
    cache.gen++;
    cache.now_ms += 1;
    TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
    has("\"next_start\":null");
    fake.snap.network.has_next = true;
    fake.snap.network.next = net_plan(HUB_API_NET_BUILD, "192.168.50.10", "255.255.255.0", NULL, 0);
    cache.gen++;
    cache.now_ms += 1;
    TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/status"));
    has("\"next_start\":{\"mode\":\"build\",\"address\":\"192.168.50.10\"");

    /* an answer the cache cannot keep (too long for the line): today's 503, every time */
    fake_reset(HUB_API_SETUP, 8);
    cache_reset();
    static char line[64];
    static char tiny[600];
    snprintf(line, sizeof line, "GET /api/v1/status");
    TEST_ASSERT_EQUAL(503, console_api_answer_as(&cached, &CONSOLE_WHO_CABLE, &scratch, line, tiny, sizeof tiny));
    TEST_ASSERT_NOT_NULL(strstr(tiny, "too long"));
    snprintf(line, sizeof line, "GET /api/v1/status"); /* the parser cuts the line in place */
    TEST_ASSERT_EQUAL(503, console_api_answer_as(&cached, &CONSOLE_WHO_CABLE, &scratch, line, tiny, sizeof tiny));
    TEST_ASSERT_EQUAL_UINT32(0, cache.c[HUB_API_CACHE_STATUS].hits);

    /* other reads and every action never go through the cache */
    TEST_ASSERT_EQUAL(200, ask_as(&cached, &CONSOLE_WHO_CABLE, "GET /api/v1/profiles"));
    fake_answers(HUB_API_OK, NULL);
    ask_as(&cached, &CONSOLE_WHO_CABLE, "POST /api/v1/action/stop");
    TEST_ASSERT_EQUAL_UINT32(0, cache.c[HUB_API_CACHE_STATUS].hits + cache.c[HUB_API_CACHE_INFO].hits);
    TEST_ASSERT_EQUAL_UINT32(2, cache.c[HUB_API_CACHE_STATUS].builds);
    TEST_ASSERT_EQUAL_UINT32(0, cache.c[HUB_API_CACHE_INFO].builds);
}

/* GET /profiles with hub_ctl's profile source: the answer of today, without a status snapshot. */
static void test_api_profiles_without_snapshot(void)
{
    console_hub_t src = FAKE;
    src.profile_source = fake_source;
    static char plain[sizeof answer];
    static const char *const SOURCES[] = {"cinema.ini", "default", ""};
    for (int k = 0; k < 3; k++) {
        fake_reset(HUB_API_SHOW, 4);
        snprintf(fake.snap.source, sizeof fake.snap.source, "%s", SOURCES[k]);
        fake.n_files = 2;
        snprintf(fake.files[0].name, sizeof fake.files[0].name, "cinema.ini");
        fake.files[0].bytes = 812;
        snprintf(fake.files[1].name, sizeof fake.files[1].name, "gala_8ch.ini");
        fake.files[1].bytes = 1024;
        TEST_ASSERT_EQUAL(200, ask("GET /api/v1/profiles"));
        memcpy(plain, answer, sizeof answer);
        snapshots = 0;
        TEST_ASSERT_EQUAL(200, ask_as(&src, &CONSOLE_WHO_CABLE, "GET /api/v1/profiles"));
        TEST_ASSERT_EQUAL_STRING(plain, answer);
        TEST_ASSERT_EQUAL(0, snapshots);
    }
}

void run_hub_console_tests(void)
{
    RUN_TEST(test_json_nesting_and_commas);
    RUN_TEST(test_json_escapes);
    RUN_TEST(test_json_numbers);
    RUN_TEST(test_json_overflow);
    RUN_TEST(test_json_string_in_parts);
    RUN_TEST(test_req_get_with_query);
    RUN_TEST(test_req_post_with_body);
    RUN_TEST(test_req_bad_lines);
    RUN_TEST(test_req_int);
    RUN_TEST(test_api_info);
    RUN_TEST(test_api_info_card_venue_lan_open);
    RUN_TEST(test_api_direct_and_card);
    RUN_TEST(test_api_presentation);
    RUN_TEST(test_api_now_playing_report);
    RUN_TEST(test_api_now_playing_status);
    RUN_TEST(test_api_now_playing_largest);
    RUN_TEST(test_api_status);
    RUN_TEST(test_api_status_from_hub_ctl);
    RUN_TEST(test_api_encoder_card);
    RUN_TEST(test_api_status_largest);
    RUN_TEST(test_api_answer_too_long);
    RUN_TEST(test_api_errors);
    RUN_TEST(test_api_fields_to_requests);
    RUN_TEST(test_api_fields_refused_before_hub_ctl);
    RUN_TEST(test_api_answers_from_the_result);
    RUN_TEST(test_api_chain_fields);
    RUN_TEST(test_api_chain_status);
    RUN_TEST(test_api_hub_address_info);
    RUN_TEST(test_api_hub_address_status);
    RUN_TEST(test_api_hub_address_action);
    RUN_TEST(test_api_restart_action);
    RUN_TEST(test_api_leave_show_mode_waits_for_the_hub);
    RUN_TEST(test_api_profile_loads);
    RUN_TEST(test_api_phone_streams_status);
    RUN_TEST(test_api_phone_changes);
    RUN_TEST(test_api_show_mode_rule);
    RUN_TEST(test_api_plan_info);
    RUN_TEST(test_api_plan_status);
    RUN_TEST(test_api_laptop_key);
    RUN_TEST(test_api_taken_rule);
    RUN_TEST(test_api_phone_streams_twelve);
    RUN_TEST(test_api_phone_streams_four_or_twelve);
    RUN_TEST(test_api_pending_answer);
    RUN_TEST(test_api_panel_fields);
    RUN_TEST(test_api_hall_fields);
    RUN_TEST(test_api_status_largest_sixteen);
    RUN_TEST(test_api_status_card_lost_in_a_film);
    RUN_TEST(test_api_captions_info_status);
    RUN_TEST(test_api_caption_actions);
    RUN_TEST(test_api_captions_largest);
    RUN_TEST(test_api_ad_fields);
    RUN_TEST(test_api_stereo_fields);
    RUN_TEST(test_api_audio_and_load_status);
    RUN_TEST(test_api_profile_files);
    RUN_TEST(test_api_profile_library_reads);
    RUN_TEST(test_api_cache_same_bytes);
    RUN_TEST(test_api_cache_card_fields);
    RUN_TEST(test_api_cache_change_at_once);
    RUN_TEST(test_api_profiles_without_snapshot);
    RUN_TEST(test_api_lan_caller);
    RUN_TEST(test_api_without_act);
    RUN_TEST(test_api_log_not_supported);
    RUN_TEST(test_api_log_lines);
    RUN_TEST(test_api_log_fits_the_buffer);
    RUN_TEST(test_api_log_streamed);
    RUN_TEST(test_api_body_only);
    RUN_TEST(test_api_listeners_query_and_off);
    RUN_TEST(test_api_listeners_answer);
    RUN_TEST(test_api_listeners_numbers);
    RUN_TEST(test_api_listeners_pieces);
    RUN_TEST(test_api_listeners_largest);
    RUN_TEST(test_api_listeners_status);
}
