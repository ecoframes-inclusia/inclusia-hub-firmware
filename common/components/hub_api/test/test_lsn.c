/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's listeners (docs/control-api.md "Listeners", ADR-0034): the names, a phone's state and
 * loss, the per-stream figures and totals, the listing order, the query and the line. The table below is also
 * tools/api_sim/contract_test.py's check_listeners vector (LSN_VECTOR): keep both in step.
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "unity.h"

#define NOW 1000000u

/* id, stream, path, reason, received, lost, late, behind_ms, last_ms, left */
static const struct {
    uint32_t id;
    uint8_t stream, path, reason;
    uint16_t received, lost, late;
    int16_t behind;
    uint32_t last;
    bool left;
} V[] = {
    {0x0000000a, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 995000, false},     /* 0 */
    {0x0000000b, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 4, 2, 140, 998000, false},   /* 1: 12 pml, 140 ms */
    {0x0000000c, 1, HUB_API_LSN_PATH_MULTICAST, 1, 500, 2, 0, 0, 999000, false},  /* 2: 4 pml, full */
    {0x00000001, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 60, 997000, false},    /* 3: 60 ms */
    {0x00000002, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 10, 996000, false},    /* 4: 10 ms: never worst */
    {0x00000003, 1, HUB_API_LSN_PATH_MULTICAST, 16, 500, 2, 0, 0, 990000, false}, /* 5: 4 pml, before 2 by id */
    {0x00000004, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 970000, false},     /* 6: silent (30 s) */
    {0x00000005, 2, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 999500, true},      /* 7: left */
    {0x00000006, 2, HUB_API_LSN_PATH_DIRECT, 0, 0, 0, 0, 0, 999999, false},       /* 8: no packets: 0 */
    {0x00000007, 0, HUB_API_LSN_PATH_MULTICAST, 3, 500, 0, 0, 0, 999000, false},  /* 9: a stream not sent */
    {0x00000008, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 399999, false},     /* 10: expired */
    {0x00000009, 1, HUB_API_LSN_PATH_DIRECT, 0, 500, 0, 0, 0, 960000, false},     /* 11: silent (40 s) */
};
#define NV (sizeof V / sizeof V[0])

static hub_api_lsn_phone_t ph[NV];

static void load(void)
{
    memset(ph, 0, sizeof ph);
    for (size_t i = 0; i < NV; i++) {
        ph[i].id = V[i].id;
        ph[i].stream = V[i].stream;
        ph[i].path = V[i].path;
        ph[i].reason = V[i].reason;
        ph[i].received = V[i].received;
        ph[i].lost = V[i].lost;
        ph[i].late = V[i].late;
        ph[i].concealed = (uint16_t)(V[i].lost + V[i].late);
        ph[i].behind_ms = V[i].behind;
        ph[i].last_ms = V[i].last;
        ph[i].left = V[i].left;
        ph[i].output_ms = -1;
    }
}

static void test_lsn_names(void)
{
    TEST_ASSERT_EQUAL_STRING("direct", hub_api_lsn_path_name(HUB_API_LSN_PATH_DIRECT));
    TEST_ASSERT_EQUAL_STRING("multicast", hub_api_lsn_path_name(1));
    TEST_ASSERT_EQUAL_STRING("none", hub_api_lsn_path_name(9));
    const char *reasons[] = {"none", "full", "not_local", "unknown_stream", "off", "version", "on_request", "expired",
                             "replaced"};
    for (int i = 0; i < 9; i++) {
        TEST_ASSERT_EQUAL_STRING(reasons[i], hub_api_lsn_reason_name(i));
    }
    TEST_ASSERT_EQUAL_STRING("off", hub_api_lsn_reason_name(HUB_API_LSN_REASON_OFF));
    TEST_ASSERT_EQUAL_STRING("replaced", hub_api_lsn_reason_name(HUB_API_LSN_REASON_REPLACED));
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_reason_name(9));
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_reason_name(15));
    TEST_ASSERT_EQUAL_STRING("no_offer", hub_api_lsn_reason_name(HUB_API_LSN_REASON_NO_OFFER));
    TEST_ASSERT_EQUAL_STRING("app_off", hub_api_lsn_reason_name(17));
    TEST_ASSERT_EQUAL_STRING("asking", hub_api_lsn_reason_name(18));
    TEST_ASSERT_EQUAL_STRING("not_arriving", hub_api_lsn_reason_name(19));
    TEST_ASSERT_EQUAL_STRING("no_answer", hub_api_lsn_reason_name(HUB_API_LSN_REASON_NO_ANSWER));
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_reason_name(21));
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_reason_name(-1));
    TEST_ASSERT_EQUAL_STRING("late_wifi", hub_api_lsn_timing_name(HUB_API_LSN_TIMING_LATE_WIFI));
    TEST_ASSERT_EQUAL_STRING("early", hub_api_lsn_timing_name(5));
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_timing_name(6));
    TEST_ASSERT_EQUAL_STRING("off", hub_api_lsn_clock_name(HUB_API_LSN_CLOCK_OFF));
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_clock_name(3));
    TEST_ASSERT_EQUAL_STRING("silent", hub_api_lsn_state_name(HUB_API_LSN_SILENT));
    TEST_ASSERT_EQUAL_STRING("left", hub_api_lsn_state_name(HUB_API_LSN_LEFT));
}

static void test_lsn_phone(void)
{
    load();
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_loss_pml(&ph[0]));
    TEST_ASSERT_EQUAL_UINT16(12, hub_api_lsn_loss_pml(&ph[1])); /* 6000 / 504 = 11.9 */
    TEST_ASSERT_EQUAL_UINT16(4, hub_api_lsn_loss_pml(&ph[2]));  /* 2000 / 502 = 3.98 */
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_loss_pml(&ph[8]));  /* no packets */
    hub_api_lsn_phone_t p = {.received = 1, .lost = 1}; /* 500 pml */
    TEST_ASSERT_EQUAL_UINT16(500, hub_api_lsn_loss_pml(&p));
    p.late = 9; /* more late than arrived: capped */
    TEST_ASSERT_EQUAL_UINT16(1000, hub_api_lsn_loss_pml(&p));
    p = (hub_api_lsn_phone_t){.received = 1999, .lost = 1}; /* 0.5 pml: rounded half up */
    TEST_ASSERT_EQUAL_UINT16(1, hub_api_lsn_loss_pml(&p));

    TEST_ASSERT_EQUAL(HUB_API_LSN_PLAYING, hub_api_lsn_state(&ph[0], NOW));
    TEST_ASSERT_EQUAL(HUB_API_LSN_SILENT, hub_api_lsn_state(&ph[6], NOW));
    TEST_ASSERT_EQUAL(HUB_API_LSN_LEFT, hub_api_lsn_state(&ph[7], NOW));
    p = (hub_api_lsn_phone_t){.last_ms = NOW - HUB_API_LSN_SILENT_MS + 1};
    TEST_ASSERT_EQUAL(HUB_API_LSN_PLAYING, hub_api_lsn_state(&p, NOW));
    p.last_ms = NOW - HUB_API_LSN_SILENT_MS;
    TEST_ASSERT_EQUAL(HUB_API_LSN_SILENT, hub_api_lsn_state(&p, NOW));
    p.last_ms = NOW - HUB_API_LSN_KEEP_MS;
    TEST_ASSERT_FALSE(hub_api_lsn_expired(&p, NOW));
    p.last_ms--;
    TEST_ASSERT_TRUE(hub_api_lsn_expired(&p, NOW));

    char id[9], pct[8];
    TEST_ASSERT_EQUAL_STRING("9f3ac210", hub_api_lsn_id_hex(0x9f3ac210u, id));
    TEST_ASSERT_EQUAL_STRING("0000000a", hub_api_lsn_id_hex(10, id));
    TEST_ASSERT_EQUAL_STRING("0.0", hub_api_lsn_pct(0, pct));
    TEST_ASSERT_EQUAL_STRING("1.2", hub_api_lsn_pct(12, pct));
    TEST_ASSERT_EQUAL_STRING("100.0", hub_api_lsn_pct(1000, pct));
    TEST_ASSERT_TRUE(hub_api_lsn_ppm(123, pct));
    TEST_ASSERT_EQUAL_STRING("12.3", pct);
    TEST_ASSERT_TRUE(hub_api_lsn_ppm(-5, pct));
    TEST_ASSERT_EQUAL_STRING("-0.5", pct);
    TEST_ASSERT_TRUE(hub_api_lsn_ppm(-32767, pct));
    TEST_ASSERT_EQUAL_STRING("-3276.7", pct);
    TEST_ASSERT_TRUE(hub_api_lsn_ppm(0, pct));
    TEST_ASSERT_EQUAL_STRING("0.0", pct);
    TEST_ASSERT_FALSE(hub_api_lsn_ppm(HUB_API_LSN_PPM_UNKNOWN, pct));
    TEST_ASSERT_EQUAL_STRING("", pct);

    /* REPORT tags: 1..65535, then 1 again */
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_tag_gap(0, 7));     /* the first one kept */
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_tag_gap(7, 8));
    TEST_ASSERT_EQUAL_UINT16(2, hub_api_lsn_tag_gap(5, 8));
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_tag_gap(8, 8));     /* a repeat */
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_tag_gap(65535, 1)); /* the wrap */
    TEST_ASSERT_EQUAL_UINT16(1, hub_api_lsn_tag_gap(65534, 1));
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_tag_gap(8, 5));     /* an older one, late */
}

static void test_lsn_aggregate(void)
{
    load();
    bool sent[HUB_API_LSN_STREAMS] = {false};
    sent[1] = sent[2] = sent[3] = true;
    hub_api_lsn_view_t v;
    hub_api_lsn_aggregate(ph, NV, NOW, true, sent, &v);
    const hub_api_lsn_totals_t *t = &v.totals;
    TEST_ASSERT_EQUAL_UINT16(8, t->phones);
    TEST_ASSERT_EQUAL_UINT16(5, t->direct);
    TEST_ASSERT_EQUAL_UINT16(3, t->multicast);
    TEST_ASSERT_EQUAL_UINT16(1, t->left);
    TEST_ASSERT_EQUAL_UINT16(2, t->silent);
    TEST_ASSERT_EQUAL_UINT16(11, t->known); /* phone 10 forgotten */

    const hub_api_lsn_stream_t *s1 = &v.stream[1];
    TEST_ASSERT_TRUE(s1->shown);
    TEST_ASSERT_EQUAL_UINT16(6, s1->phones);
    TEST_ASSERT_EQUAL_UINT16(4, s1->direct);
    TEST_ASSERT_EQUAL_UINT16(2, s1->multicast);
    TEST_ASSERT_EQUAL_UINT16(2, s1->silent);
    TEST_ASSERT_EQUAL_UINT16(0, s1->left);
    TEST_ASSERT_EQUAL_UINT16(0, s1->loss_median_pml); /* 0 0 0 4 4 12: the 3rd and the 6th */
    TEST_ASSERT_EQUAL_UINT16(12, s1->loss_p95_pml);
    TEST_ASSERT_EQUAL_INT16(0, s1->behind_median_ms); /* 0 0 0 10 60 140 */
    TEST_ASSERT_EQUAL_INT16(140, s1->behind_p95_ms);
    TEST_ASSERT_EQUAL_UINT8(3, s1->worst_n);
    TEST_ASSERT_EQUAL_UINT16(1, s1->worst[0]);
    TEST_ASSERT_EQUAL_UINT16(5, s1->worst[1]); /* 4 pml, 0 ms, id 3 before id c */
    TEST_ASSERT_EQUAL_UINT16(2, s1->worst[2]);

    const hub_api_lsn_stream_t *s2 = &v.stream[2];
    TEST_ASSERT_TRUE(s2->shown);
    TEST_ASSERT_EQUAL_UINT16(1, s2->phones);
    TEST_ASSERT_EQUAL_UINT16(1, s2->left);
    TEST_ASSERT_EQUAL_UINT8(0, s2->worst_n);
    TEST_ASSERT_TRUE(v.stream[3].shown); /* sent, no phone */
    TEST_ASSERT_EQUAL_UINT16(0, v.stream[3].phones);
    TEST_ASSERT_FALSE(v.stream[4].shown);
    TEST_ASSERT_TRUE(v.stream[0].shown); /* a phone names a stream the hub does not send */
    TEST_ASSERT_EQUAL_UINT16(1, v.stream[0].multicast);

    char buf[112];
    TEST_ASSERT_EQUAL_STRING("Listeners: 8 phones (5 direct copy, 3 shared stream); 2 stopped reporting.",
                             hub_api_lsn_text(t, true, buf, sizeof buf));

    /* Earlier than P (timing early): a negative behind_ms sorts low and is never worst. */
    hub_api_lsn_phone_t early[3] = {
        {.id = 1, .stream = 4, .path = HUB_API_LSN_PATH_DIRECT, .received = 500, .behind_ms = -120, .last_ms = NOW},
        {.id = 2, .stream = 4, .path = HUB_API_LSN_PATH_DIRECT, .received = 500, .behind_ms = 0, .last_ms = NOW},
        {.id = 3, .stream = 4, .path = HUB_API_LSN_PATH_DIRECT, .received = 500, .behind_ms = 45, .last_ms = NOW},
    };
    hub_api_lsn_aggregate(early, 3, NOW, true, NULL, &v);
    TEST_ASSERT_EQUAL_INT16(0, v.stream[4].behind_median_ms);
    TEST_ASSERT_EQUAL_INT16(45, v.stream[4].behind_p95_ms);
    TEST_ASSERT_EQUAL_UINT8(1, v.stream[4].worst_n);
    TEST_ASSERT_EQUAL_UINT16(2, v.stream[4].worst[0]);
    uint16_t order[3];
    TEST_ASSERT_EQUAL(3, hub_api_lsn_list(early, 3, NOW, 4, order, 3, NULL));
    TEST_ASSERT_EQUAL_UINT16(2, order[0]);
    TEST_ASSERT_EQUAL_UINT16(1, order[1]);
    TEST_ASSERT_EQUAL_UINT16(0, order[2]);

    /* One phone: its value is the median and the 95th percentile; 20 phones: the 10th and the 19th. */
    hub_api_lsn_phone_t many[20];
    memset(many, 0, sizeof many);
    for (int i = 0; i < 20; i++) {
        many[i] = (hub_api_lsn_phone_t){.id = (uint32_t)(100 + i), .stream = 5, .path = HUB_API_LSN_PATH_DIRECT,
                                        .received = 1000, .lost = (uint16_t)i, .behind_ms = (int16_t)(10 * (19 - i)),
                                        .last_ms = NOW};
    }
    hub_api_lsn_aggregate(many, 1, NOW, true, NULL, &v);
    TEST_ASSERT_EQUAL_UINT16(0, v.stream[5].loss_p95_pml);
    TEST_ASSERT_EQUAL_INT16(190, v.stream[5].behind_median_ms);
    TEST_ASSERT_EQUAL_INT16(190, v.stream[5].behind_p95_ms);
    TEST_ASSERT_EQUAL_UINT8(1, v.stream[5].worst_n); /* 190 ms late */
    hub_api_lsn_aggregate(many, 20, NOW, true, NULL, &v);
    /* lost i of 1000 + i: 0 1 2 3 ... 19 pml (rounded); the 10th is 9, the 19th 18 */
    TEST_ASSERT_EQUAL_UINT16(9, v.stream[5].loss_median_pml);
    TEST_ASSERT_EQUAL_UINT16(18, v.stream[5].loss_p95_pml);
    TEST_ASSERT_EQUAL_INT16(90, v.stream[5].behind_median_ms);
    TEST_ASSERT_EQUAL_INT16(180, v.stream[5].behind_p95_ms);
    TEST_ASSERT_EQUAL_UINT16(19, v.stream[5].worst[0]); /* the most loss */
    TEST_ASSERT_EQUAL_UINT16(18, v.stream[5].worst[1]);
    TEST_ASSERT_EQUAL_UINT16(17, v.stream[5].worst[2]);

    /* Off: nothing, whatever the table holds. */
    hub_api_lsn_aggregate(ph, NV, NOW, false, sent, &v);
    TEST_ASSERT_EQUAL_UINT16(0, v.totals.known);
    TEST_ASSERT_FALSE(v.stream[1].shown);
    TEST_ASSERT_EQUAL_STRING("Listener reports: off (the phone streams do not run).",
                             hub_api_lsn_text(&v.totals, false, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Listeners: no phone has reported yet.", hub_api_lsn_text(&v.totals, true, buf, sizeof buf));
    hub_api_lsn_totals_t one = {.phones = 1, .direct = 1, .known = 1};
    TEST_ASSERT_EQUAL_STRING("Listeners: 1 phone (1 direct copy, 0 shared stream).",
                             hub_api_lsn_text(&one, true, buf, sizeof buf));
}

static void test_lsn_list(void)
{
    load();
    uint16_t idx[HUB_API_LSN_LIST_MAX];
    size_t matching = 0;
    const uint16_t all[] = {1, 5, 2, 3, 4, 8, 9, 0, 6, 11, 7};
    size_t got = hub_api_lsn_list(ph, NV, NOW, 0, idx, HUB_API_LSN_LIST_MAX, &matching);
    TEST_ASSERT_EQUAL(11, got);
    TEST_ASSERT_EQUAL(11, matching);
    TEST_ASSERT_EQUAL_UINT16_ARRAY(all, idx, 11);

    got = hub_api_lsn_list(ph, NV, NOW, 1, idx, 3, &matching);
    TEST_ASSERT_EQUAL(3, got);
    TEST_ASSERT_EQUAL(8, matching); /* 6 playing, 2 silent */
    TEST_ASSERT_EQUAL_UINT16_ARRAY(all, idx, 3);

    const uint16_t two[] = {8, 7};
    got = hub_api_lsn_list(ph, NV, NOW, 2, idx, 50, NULL);
    TEST_ASSERT_EQUAL(2, got);
    TEST_ASSERT_EQUAL_UINT16_ARRAY(two, idx, 2);

    TEST_ASSERT_EQUAL(0, hub_api_lsn_list(ph, NV, NOW, 0, idx, 0, &matching));
    TEST_ASSERT_EQUAL(11, matching);
    TEST_ASSERT_EQUAL(0, hub_api_lsn_list(ph, NV, NOW, 7, idx, 50, &matching));
    TEST_ASSERT_EQUAL(0, matching);

    /* The same id twice: table order. */
    ph[3].id = ph[4].id;
    ph[3].behind_ms = ph[4].behind_ms;
    TEST_ASSERT_EQUAL(8, hub_api_lsn_list(ph, NV, NOW, 1, idx, 8, NULL));
    TEST_ASSERT_EQUAL_UINT16(3, idx[3]);
    TEST_ASSERT_EQUAL_UINT16(4, idx[4]);
}

static void test_lsn_query(void)
{
    int s = -1;
    unsigned n = 0;
    const char *field = NULL, *msg = NULL;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lsn_query(NULL, NULL, &s, &n, &field, &msg));
    TEST_ASSERT_EQUAL(0, s);
    TEST_ASSERT_EQUAL(HUB_API_LSN_LIST_DEFAULT, n);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lsn_query("16", "0", &s, &n, &field, &msg));
    TEST_ASSERT_EQUAL(16, s);
    TEST_ASSERT_EQUAL(0, n);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lsn_query("1", "200", &s, &n, &field, &msg));
    TEST_ASSERT_EQUAL(200, n);
    const char *bad_stream[] = {"", "0", "17", "-1", "+1", " 1", "1x", "99999999999"};
    for (size_t i = 0; i < sizeof bad_stream / sizeof bad_stream[0]; i++) {
        field = msg = NULL;
        TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_lsn_query(bad_stream[i], NULL, &s, &n, &field, &msg));
        TEST_ASSERT_EQUAL_STRING("stream", field);
        TEST_ASSERT_EQUAL_STRING("stream: 1..16", msg);
    }
    const char *bad_n[] = {"", "201", "-1", "1.5", "abc", "99999999999"};
    for (size_t i = 0; i < sizeof bad_n / sizeof bad_n[0]; i++) {
        field = msg = NULL;
        TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_lsn_query(NULL, bad_n[i], &s, &n, &field, &msg));
        TEST_ASSERT_EQUAL_STRING("n", field);
        TEST_ASSERT_EQUAL_STRING("n: 0..200", msg);
    }
}

/* ---- The hub's answer against a fake keeper (added 2026-10-19). The fake copies the table the way p4-mcast's
 * net_mcast_get_reports() does (chunks of 8 phones, the counters, the moment, the streams sent); the expected
 * figures are sim_listeners.answer(VECTOR, ...)'s, the api_sim side of the same contract. ---- */

static hub_api_lsn_source_t fake_src;

static size_t fake_get_reports(hub_api_lsn_phone_t *out, size_t max, hub_api_lsn_source_t *c)
{
    size_t got = 0;
    for (size_t at = 0; at < NV && got < max; at += 8u) { /* the keeper's chunks: each phone whole */
        for (size_t i = at; i < at + 8u && i < NV && got < max; i++) {
            out[got++] = ph[i];
        }
    }
    if (c != NULL) {
        *c = fake_src;
    }
    return got;
}

static hub_api_lsn_phone_t copy_buf[HUB_API_LSN_PHONES_MAX];
static hub_api_lsn_answer_t ans;
static show_profile_t prof;

static void fake_setup(bool on)
{
    load();
    memset(&fake_src, 0, sizeof fake_src);
    fake_src.on = on;
    fake_src.now_ms = NOW;
    fake_src.reports = 1830;
    fake_src.rejected = 2;
    fake_src.dropped = 1;
    fake_src.sent[1] = fake_src.sent[2] = fake_src.sent[3] = true;
    show_profile_default(&prof, "Test");
    snprintf(prof.bcast[0].name, sizeof prof.bcast[0].name, "Cinema INT");
    snprintf(prof.bcast[1].name, sizeof prof.bcast[1].name, "Cinema EL");
    snprintf(prof.bcast[2].name, sizeof prof.bcast[2].name, "Cinema AD");
    prof.bcast[3].enabled = false; /* a stream the profile does not send is never named */
}

static void test_lsn_answer(void)
{
    fake_setup(true);
    hub_api_lsn_source_t src;
    const size_t n = fake_get_reports(copy_buf, HUB_API_LSN_PHONES_MAX, &src);
    TEST_ASSERT_EQUAL(NV, n);
    hub_api_lsn_answer(copy_buf, n, &src, &prof, 0, HUB_API_LSN_LIST_DEFAULT, &ans);
    TEST_ASSERT_TRUE(ans.on);
    TEST_ASSERT_EQUAL_UINT32(NOW, ans.uptime_ms);
    const hub_api_lsn_totals_t *t = &ans.view.totals;
    TEST_ASSERT_EQUAL_UINT16(8, t->phones);
    TEST_ASSERT_EQUAL_UINT16(11, t->known);
    TEST_ASSERT_EQUAL_UINT32(1830, t->reports);
    TEST_ASSERT_EQUAL_UINT32(2, t->rejected);
    TEST_ASSERT_EQUAL_UINT32(1, t->dropped);
    TEST_ASSERT_EQUAL_STRING("Listeners: 8 phones (5 direct copy, 3 shared stream); 2 stopped reporting.", ans.text);
    /* streams 1, 2, 3 (sent), 0 (named by a phone); not 4 */
    TEST_ASSERT_TRUE(ans.view.stream[1].shown && ans.view.stream[2].shown && ans.view.stream[3].shown);
    TEST_ASSERT_TRUE(ans.view.stream[0].shown);
    TEST_ASSERT_FALSE(ans.view.stream[4].shown);
    TEST_ASSERT_EQUAL_STRING("Cinema INT", ans.name[1]);
    TEST_ASSERT_EQUAL_STRING("Cinema EL", ans.name[2]);
    TEST_ASSERT_EQUAL_STRING("Cinema AD", ans.name[3]);
    TEST_ASSERT_EQUAL_STRING("", ans.name[0]);
    /* stream 1's worst: 0000000b 1.2 % 140 ms, 00000003 0.4 % 0, 0000000c 0.4 % 0 (copies, not indices) */
    TEST_ASSERT_EQUAL_UINT8(3, ans.view.stream[1].worst_n);
    TEST_ASSERT_EQUAL_HEX32(0x0b, ans.worst[1][0].id);
    TEST_ASSERT_EQUAL_UINT16(12, ans.worst[1][0].loss_pml);
    TEST_ASSERT_EQUAL_INT16(140, ans.worst[1][0].behind_ms);
    TEST_ASSERT_EQUAL_HEX32(0x03, ans.worst[1][1].id);
    TEST_ASSERT_EQUAL_UINT16(4, ans.worst[1][1].loss_pml);
    TEST_ASSERT_EQUAL_HEX32(0x0c, ans.worst[1][2].id);
    TEST_ASSERT_EQUAL_UINT16(12, ans.view.stream[1].loss_p95_pml);
    TEST_ASSERT_EQUAL_INT16(140, ans.view.stream[1].behind_p95_ms);
    TEST_ASSERT_EQUAL_UINT8(0, ans.view.stream[2].worst_n);
    /* the listing: b 3 c 1 2 6 7 a (playing), 4 9 (silent), 5 (left) */
    const uint32_t ids[] = {0x0b, 0x03, 0x0c, 0x01, 0x02, 0x06, 0x07, 0x0a, 0x04, 0x09, 0x05};
    TEST_ASSERT_EQUAL_UINT16(11, ans.listed);
    TEST_ASSERT_EQUAL_UINT16(0, ans.more);
    for (size_t i = 0; i < 11; i++) {
        TEST_ASSERT_EQUAL_HEX32(ids[i], ans.phone[i].id);
    }
    TEST_ASSERT_EQUAL(HUB_API_LSN_SILENT, hub_api_lsn_state(&ans.phone[8], ans.uptime_ms));
    TEST_ASSERT_EQUAL(HUB_API_LSN_LEFT, hub_api_lsn_state(&ans.phone[10], ans.uptime_ms));

    /* ?stream=1&n=3: stream 1 alone, three phones, five more; the totals over every stream */
    hub_api_lsn_answer(copy_buf, n, &src, &prof, 1, 3, &ans);
    for (unsigned s = 0; s < HUB_API_LSN_STREAMS; s++) {
        TEST_ASSERT_EQUAL(s == 1, ans.view.stream[s].shown);
    }
    TEST_ASSERT_EQUAL_UINT16(8, ans.view.totals.phones);
    TEST_ASSERT_EQUAL_UINT16(3, ans.listed);
    TEST_ASSERT_EQUAL_UINT16(5, ans.more);
    TEST_ASSERT_EQUAL_HEX32(0x0c, ans.phone[2].id);
    /* ?stream=4: sent by nobody, no phone: no stream, no phone */
    hub_api_lsn_answer(copy_buf, n, &src, &prof, 4, 50, &ans);
    TEST_ASSERT_FALSE(ans.view.stream[4].shown);
    TEST_ASSERT_EQUAL_UINT16(0, ans.listed);
    TEST_ASSERT_EQUAL_UINT16(0, ans.more);
    /* n=0: the figures only */
    hub_api_lsn_answer(copy_buf, n, &src, &prof, 0, 0, &ans);
    TEST_ASSERT_EQUAL_UINT16(0, ans.listed);
    TEST_ASSERT_EQUAL_UINT16(11, ans.more);
    /* no profile: no names */
    hub_api_lsn_answer(copy_buf, n, &src, NULL, 0, 50, &ans);
    TEST_ASSERT_EQUAL_STRING("", ans.name[1]);

    /* status.listeners: the same totals, in one pass */
    hub_api_lsn_summary_t sum;
    hub_api_lsn_summary(copy_buf, n, &src, &sum);
    TEST_ASSERT_TRUE(sum.on);
    TEST_ASSERT_EQUAL_MEMORY(&ans.view.totals, &sum.totals, sizeof sum.totals);
    TEST_ASSERT_EQUAL_STRING(ans.text, sum.text);
}

static void test_lsn_answer_off(void)
{
    /* The keeper's switch off or the phone streams stopped: no streams, no phones, the counters kept */
    fake_setup(false);
    fake_src.reports = 7;
    fake_src.rejected = fake_src.dropped = 0;
    hub_api_lsn_source_t src;
    const size_t n = fake_get_reports(copy_buf, HUB_API_LSN_PHONES_MAX, &src);
    hub_api_lsn_answer(copy_buf, n, &src, &prof, 0, 50, &ans);
    TEST_ASSERT_FALSE(ans.on);
    for (unsigned s = 0; s < HUB_API_LSN_STREAMS; s++) {
        TEST_ASSERT_FALSE(ans.view.stream[s].shown);
    }
    TEST_ASSERT_EQUAL_UINT16(0, ans.view.totals.known);
    TEST_ASSERT_EQUAL_UINT32(7, ans.view.totals.reports);
    TEST_ASSERT_EQUAL_UINT16(0, ans.listed);
    TEST_ASSERT_EQUAL_UINT16(0, ans.more);
    TEST_ASSERT_EQUAL_STRING("Listener reports: off (the phone streams do not run).", ans.text);
    hub_api_lsn_summary_t sum;
    hub_api_lsn_summary(copy_buf, n, &src, &sum);
    TEST_ASSERT_FALSE(sum.on);
    TEST_ASSERT_EQUAL_UINT16(0, sum.totals.phones);
    TEST_ASSERT_EQUAL_UINT32(7, sum.totals.reports);
    /* No source at all (a build without the keeper): off, zeros */
    hub_api_lsn_summary(NULL, 0, NULL, &sum);
    TEST_ASSERT_FALSE(sum.on);
    TEST_ASSERT_EQUAL_STRING("Listener reports: off (the phone streams do not run).", sum.text);
    hub_api_lsn_answer(NULL, 0, NULL, NULL, 0, 50, &ans);
    TEST_ASSERT_FALSE(ans.on);
    TEST_ASSERT_EQUAL_UINT16(0, ans.listed);
}

/* A full table: 500 phones on 16 streams. The first 200 of the listing are the first 200 of the whole order, every
 * stream's phones add up to the totals, and the summary equals the aggregate. */
static void test_lsn_answer_full(void)
{
    memset(copy_buf, 0, sizeof copy_buf);
    uint32_t r = 12345u;
    for (size_t i = 0; i < HUB_API_LSN_PHONES_MAX; i++) {
        r = r * 1103515245u + 12345u;
        hub_api_lsn_phone_t *p = &copy_buf[i];
        p->id = r ^ 0x5a5a5a5au;
        p->stream = (uint8_t)(1u + (r >> 8) % 16u);
        p->path = (uint8_t)((r >> 12) % 3u);
        p->received = 500;
        p->lost = (uint16_t)((r >> 16) % 4u == 0 ? (r >> 20) % 30u : 0u);
        p->behind_ms = (int16_t)((int)((r >> 4) % 300u) - 50);
        p->last_ms = NOW - (r >> 3) % 700000u; /* some silent, some forgotten */
        p->left = (r >> 24) % 9u == 0;
    }
    hub_api_lsn_source_t src = {.on = true, .now_ms = NOW, .reports = 99};
    for (unsigned s = 1; s < HUB_API_LSN_STREAMS; s++) {
        src.sent[s] = true;
    }
    static uint16_t whole[HUB_API_LSN_PHONES_MAX], first[HUB_API_LSN_LIST_MAX];
    size_t matching = 0;
    const size_t all =
        hub_api_lsn_list(copy_buf, HUB_API_LSN_PHONES_MAX, NOW, 0, whole, HUB_API_LSN_PHONES_MAX, &matching);
    TEST_ASSERT_EQUAL(matching, all);
    TEST_ASSERT_TRUE(all > HUB_API_LSN_LIST_MAX && all < HUB_API_LSN_PHONES_MAX);
    TEST_ASSERT_EQUAL(HUB_API_LSN_LIST_MAX,
                      hub_api_lsn_list(copy_buf, HUB_API_LSN_PHONES_MAX, NOW, 0, first, HUB_API_LSN_LIST_MAX, NULL));
    TEST_ASSERT_EQUAL_UINT16_ARRAY(whole, first, HUB_API_LSN_LIST_MAX);
    hub_api_lsn_answer(copy_buf, HUB_API_LSN_PHONES_MAX, &src, NULL, 0, HUB_API_LSN_LIST_MAX, &ans);
    TEST_ASSERT_EQUAL_UINT16(HUB_API_LSN_LIST_MAX, ans.listed);
    TEST_ASSERT_EQUAL_UINT16(all - HUB_API_LSN_LIST_MAX, ans.more);
    TEST_ASSERT_EQUAL_UINT16(all, ans.view.totals.known);
    unsigned phones = 0;
    for (unsigned s = 0; s < HUB_API_LSN_STREAMS; s++) {
        phones += ans.view.stream[s].phones;
    }
    TEST_ASSERT_EQUAL(ans.view.totals.phones, phones);
    for (size_t k = 1; k < ans.listed; k++) { /* states never go back: playing, silent, left */
        TEST_ASSERT_TRUE(hub_api_lsn_state(&ans.phone[k - 1], NOW) <= hub_api_lsn_state(&ans.phone[k], NOW));
    }
    hub_api_lsn_summary_t sum;
    hub_api_lsn_summary(copy_buf, HUB_API_LSN_PHONES_MAX, &src, &sum);
    TEST_ASSERT_EQUAL_MEMORY(&ans.view.totals, &sum.totals, sizeof sum.totals);
}

void run_lsn_tests(void)
{
    RUN_TEST(test_lsn_names);
    RUN_TEST(test_lsn_phone);
    RUN_TEST(test_lsn_aggregate);
    RUN_TEST(test_lsn_list);
    RUN_TEST(test_lsn_query);
    RUN_TEST(test_lsn_answer);
    RUN_TEST(test_lsn_answer_off);
    RUN_TEST(test_lsn_answer_full);
}
