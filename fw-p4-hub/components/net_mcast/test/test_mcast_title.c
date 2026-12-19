/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast's film title (docs/multicast.md "Film title"): what net_mcast_set_title() stores, the sender task's
 * step (a new version only when the announced title changes), the SDPs it gives, and the hand-over between a caller's
 * task and the sender task under a lock (a pthread mutex stands in for the portMUX).
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mcast_title.h"
#include "net_proto.h"
#include "unity.h"

static mcast_title_t prep(const char *s)
{
    mcast_title_t t;
    memset(&t, 0xA5, sizeof t); /* no leftovers count */
    mcast_title_prepare(&t, s);
    return t;
}

static void test_prepare(void)
{
    mcast_title_t t = prep(NULL);
    TEST_ASSERT_EQUAL_STRING("", t.text);
    TEST_ASSERT_EQUAL_size_t(0, t.given);
    t = prep("");
    TEST_ASSERT_EQUAL_STRING("", t.text);
    t = prep("The Great Green Wall");
    TEST_ASSERT_EQUAL_STRING("The Great Green Wall", t.text);
    TEST_ASSERT_EQUAL_size_t(20, t.given);
    t = prep(" Film\r\nPart\t2 ");
    TEST_ASSERT_EQUAL_STRING("Film Part 2", t.text);
    TEST_ASSERT_EQUAL_size_t(14, t.given);
    t = prep("Caf\xE9");
    TEST_ASSERT_EQUAL_STRING("Caf\xEF\xBF\xBD", t.text);
    char big[600];
    memset(big, 'x', sizeof big - 1), big[sizeof big - 1] = '\0';
    t = prep(big);
    TEST_ASSERT_EQUAL_size_t(NP_TITLE_MAX, strlen(t.text));
    TEST_ASSERT_EQUAL_STRING("\xE2\x80\xA6", t.text + NP_TITLE_MAX - 3);
    TEST_ASSERT_EQUAL_size_t(599, t.given);
}

/* Random bytes never reach the SDP as CR, LF, NUL or another control character, nor above 160 bytes. */
static void test_prepare_random_bytes(void)
{
    uint32_t x = 12345;
    for (int round = 0; round < 2000; round++) {
        char in[300];
        size_t n = 1 + (size_t)(round % 299);
        for (size_t i = 0; i < n; i++) {
            x = x * 1664525u + 1013904223u;
            uint8_t b = (uint8_t)(x >> 24);
            in[i] = (char)(b == 0 ? 0x0A : b); /* a C string: NUL ends it, so LF instead */
        }
        in[n] = '\0';
        mcast_title_t t = prep(in);
        size_t len = strlen(t.text);
        TEST_ASSERT_LESS_OR_EQUAL_size_t(NP_TITLE_MAX, len);
        for (size_t i = 0; i < len; i++) {
            TEST_ASSERT_TRUE((uint8_t)t.text[i] >= 0x20 && (uint8_t)t.text[i] != 0x7F);
        }
        TEST_ASSERT_TRUE(len == 0 || np_title_ok(t.text, len));
    }
}

static void test_follow_and_log(void)
{
    mcast_title_t cur = prep(NULL), next;
    char log[MCAST_TITLE_LOG_CAP];
    next = prep(NULL);
    TEST_ASSERT_FALSE(mcast_title_follow(&cur, &next, log, sizeof log)); /* none at boot: nothing changes */
    next = prep("Film one");
    TEST_ASSERT_TRUE(mcast_title_follow(&cur, &next, log, sizeof log));
    TEST_ASSERT_EQUAL_STRING("title: \"Film one\" (a=x-title)", log);
    TEST_ASSERT_FALSE(mcast_title_follow(&cur, &next, log, sizeof log)); /* the same report again */
    next = prep("  Film one  ");
    TEST_ASSERT_FALSE(mcast_title_follow(&cur, &next, log, sizeof log)); /* announced the same: no new version */
    next = prep("Film\ttwo");
    TEST_ASSERT_TRUE(mcast_title_follow(&cur, &next, log, sizeof log));
    TEST_ASSERT_EQUAL_STRING("title: \"Film two\" (a=x-title; cleaned from 8 bytes)", log);
    next = prep(NULL);
    TEST_ASSERT_TRUE(mcast_title_follow(&cur, &next, log, sizeof log));
    TEST_ASSERT_EQUAL_STRING("title: none (no a=x-title)", log);
    TEST_ASSERT_EQUAL_STRING("", cur.text);
    char big[400];
    memset(big, 'y', sizeof big - 1), big[sizeof big - 1] = '\0';
    next = prep(big);
    TEST_ASSERT_TRUE(mcast_title_follow(&cur, &next, log, sizeof log));
    TEST_ASSERT_NOT_NULL(strstr(log, "\xE2\x80\xA6\" (a=x-title; cleaned from 399 bytes)"));
}

/* The sender's SDP for a sequence of reports: the line, a new version and a new SAP hash on each change only. */
static void test_sdps_follow_the_title(void)
{
    static const char *const reports[] = {NULL, "Film one", "Film one", "Film\r\none", "Film two", "", NULL, "Film two"};
    static const uint32_t want_version[] = {1, 2, 2, 2, 3, 4, 4, 5}; /* "Film\r\none" is announced as "Film one" */
    mcast_title_t cur = prep(NULL);
    uint32_t version = 1;
    uint16_t last_hash = 0;
    char log[MCAST_TITLE_LOG_CAP], sdp[NP_SAP_MAX_LEN];
    for (size_t i = 0; i < sizeof reports / sizeof reports[0]; i++) {
        mcast_title_t next = prep(reports[i]);
        bool changed = mcast_title_follow(&cur, &next, log, sizeof log);
        version += changed ? 1u : 0u;
        TEST_ASSERT_EQUAL_UINT32(want_version[i], version);
        np_sdp_params_t p = {.session_id = 1002, .session_version = version, .origin_ip = NP_IPV4(192, 168, 50, 10),
                             .name = "Cinema EL", .group = NP_IPV4(239, 255, 10, 2), .ttl = 1, .language = "ell",
                             .port = 5006, .payload_type = NP_RTP_PT_OPUS, .ptime_ms = 20,
                             .title = cur.text[0] ? cur.text : NULL};
        int n = np_sdp_build(&p, sdp, sizeof sdp);
        TEST_ASSERT_GREATER_THAN_INT(0, n);
        TEST_ASSERT_EQUAL(cur.text[0] != '\0', strstr(sdp, "a=x-title:") != NULL);
        np_sdp_desc_t d;
        TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, (size_t)n, &d));
        TEST_ASSERT_EQUAL_STRING(cur.text, d.title);
        uint16_t h = np_sap_msg_id_hash(sdp, (size_t)n);
        if (i > 0) {
            TEST_ASSERT_EQUAL(changed, h != last_hash);
        }
        last_hash = h;
    }
}

/* The hand-over as net_mcast does it: the caller cleans outside the lock and copies under it; the sender copies
 * under the lock and compares outside it. The sender never sees a mix of two titles. */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static mcast_title_t s_slot;
static volatile int s_done;
static const char *const s_titles[3] = {
    "Film one",
    "\xCE\xA4\xCE\xBF \xCE\x9C\xCE\xB5\xCE\xB3\xCE\xAC\xCE\xBB\xCE\xBF \xCE\xA0\xCF\x81\xCE\xAC\xCF\x83\xCE\xB9\xCE\xBD"
    "\xCE\xBF \xCE\xA4\xCE\xB5\xCE\xAF\xCF\x87\xCE\xBF\xCF\x82 / The Great Green Wall, a film by Orlando von Einsiedel",
    NULL,
};

static void *writer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 20000; i++) {
        mcast_title_t t;
        mcast_title_prepare(&t, s_titles[i % 3]);
        pthread_mutex_lock(&s_lock);
        s_slot = t;
        pthread_mutex_unlock(&s_lock);
    }
    s_done = 1;
    return NULL;
}

static void test_handover_between_tasks(void)
{
    mcast_title_t want[3], cur = prep(NULL);
    for (int k = 0; k < 3; k++) {
        mcast_title_prepare(&want[k], s_titles[k]);
    }
    pthread_t th;
    s_done = 0;
    mcast_title_prepare(&s_slot, NULL);
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&th, NULL, writer, NULL));
    unsigned changes = 0, steps = 0;
    char log[MCAST_TITLE_LOG_CAP];
    while (!s_done || steps < 10) {
        mcast_title_t next;
        pthread_mutex_lock(&s_lock);
        next = s_slot;
        pthread_mutex_unlock(&s_lock);
        changes += mcast_title_follow(&cur, &next, log, sizeof log);
        steps++;
        TEST_ASSERT_TRUE(strcmp(cur.text, want[0].text) == 0 || strcmp(cur.text, want[1].text) == 0 ||
                         strcmp(cur.text, want[2].text) == 0);
    }
    pthread_join(th, NULL);
    mcast_title_t last;
    pthread_mutex_lock(&s_lock);
    last = s_slot;
    pthread_mutex_unlock(&s_lock);
    mcast_title_follow(&cur, &last, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING(want[(20000 - 1) % 3].text, cur.text); /* the last call wins */
    TEST_ASSERT_LESS_OR_EQUAL_UINT(steps, changes);
}

void run_mcast_load_tests(void); /* test_mcast_load.c */
void run_mcast_live_tests(void); /* test_mcast_live.c */
void run_mcast_bench_tests(void); /* test_mcast_bench.c */
void run_mcast_laptop_tests(void); /* test_mcast_laptop.c */
void run_mcast_quality_tests(void); /* test_mcast_quality.c */
void run_mcast_captions_tests(void); /* test_mcast_captions.c */
void run_mcast_sound_tests(void); /* test_mcast_sound.c */
void run_mcast_cost_tests(void);  /* test_mcast_cost.c */
void run_mcast_reports_tests(void); /* test_mcast_reports.c */
void run_mcast_encsrc_tests(void); /* test_mcast_encsrc.c */
void run_mcast_tap_tests(void); /* test_mcast_tap.c */
void run_mcast_dhcp_tests(void); /* test_mcast_dhcp.c */
void run_mcast_addr_tests(void); /* test_mcast_addr.c */
void run_mcast_stereo_tests(void); /* test_mcast_stereo.c */

void run_net_mcast_tests(void)
{
    RUN_TEST(test_prepare);
    RUN_TEST(test_prepare_random_bytes);
    RUN_TEST(test_follow_and_log);
    RUN_TEST(test_sdps_follow_the_title);
    RUN_TEST(test_handover_between_tasks);
    run_mcast_load_tests();
    run_mcast_live_tests();
    run_mcast_bench_tests();
    run_mcast_laptop_tests();
    run_mcast_quality_tests();
    run_mcast_captions_tests();
    run_mcast_sound_tests();
    run_mcast_cost_tests();
    run_mcast_reports_tests();
    run_mcast_encsrc_tests();
    run_mcast_tap_tests();
    run_mcast_dhcp_tests();
    run_mcast_addr_tests();
    run_mcast_stereo_tests();
}
