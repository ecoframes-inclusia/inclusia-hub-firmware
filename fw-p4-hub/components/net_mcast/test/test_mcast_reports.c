/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast's phone table (ADR-0034; docs/multicast.md "Reports from the phones: the hub's side"): a REPORT into a
 * phone's entry, the tags, ageing (playing, silent, left, forgotten), the limit of 500 phones, a burst of 500 phones
 * through hub_api's aggregation (nearest-rank median and 95th percentile, the worst three), the copy for hub_ctl while
 * the writer runs (a pthread mutex stands in for the portMUX), the per-stream sums and the log lines; and the whole path
 * as net_mcast runs it (bytes -> np_direct_hub_rx's checks and rate limits -> the table -> the copy hub_ctl reads): every
 * field, one laptop address sending 500 phones with the show's and the bench's per-address limit, the limit for all
 * phones, phones leaving / going silent / changing stream against hub_api's per-stream counts (2026-10-27).
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "hub_api.h"
#include "mcast_reports.h"
#include "net_proto.h"
#include "unity.h"

static hub_api_lsn_phone_t s_ph[MCAST_REPORTS_MAX];
static uint32_t s_ids[MCAST_REPORTS_MAX];
static uint16_t s_tags[MCAST_REPORTS_MAX];
static hub_api_lsn_phone_t s_out[MCAST_REPORTS_MAX];
static mcast_reports_t s_t;
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;

static void mu_lock(void *ctx)
{
    pthread_mutex_lock(ctx);
}

static void mu_unlock(void *ctx)
{
    pthread_mutex_unlock(ctx);
}

static void setup(void)
{
    mcast_reports_init(&s_t, s_ph, s_ids, s_tags, MCAST_REPORTS_MAX, mu_lock, mu_unlock, &s_mu);
}

static np_direct_report_t rep(uint32_t id, uint16_t tag)
{
    np_direct_report_t r = {
        .version = NP_DIRECT_VERSION,
        .tag = tag,
        .group = 0xEFFF0A01u,
        .port = 5004,
        .report_version = NP_DIRECT_REPORT_VERSION,
        .path = NP_DIRECT_PATH_MULTICAST,
        .reason = NP_DIRECT_REASON_NO_OFFER,
        .timing = NP_DIRECT_TIMING_ON_TIME,
        .clock = NP_DIRECT_CLOCK_OK,
        .window_ms = 10000,
        .show_id = id,
        .sdp_id = 1001,
        .received = 500,
        .delay_ms = 150,
        .output_ms = 45,
        .clock_ppm10 = -21,
    };
    strcpy(r.app, "1.0.0+52");
    return r;
}

static void test_one_report(void)
{
    setup();
    np_direct_report_t r = rep(0x9f3ac210u, 1);
    r.path = NP_DIRECT_PATH_DIRECT;
    r.reason = 0;
    r.frames = 2;
    r.flags = NP_DIRECT_REPORT_F_CAPTIONS | NP_DIRECT_REPORT_F_SCREEN_OFF;
    r.lost = 4;
    r.concealed = 4;
    r.late = 2;
    r.behind_ms = 140;
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 1000));
    TEST_ASSERT_EQUAL_size_t(1, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 1000));
    const hub_api_lsn_phone_t *p = &s_out[0];
    TEST_ASSERT_EQUAL_HEX32(0x9f3ac210u, p->id);
    TEST_ASSERT_EQUAL_UINT32(1000, p->last_ms);
    TEST_ASSERT_EQUAL_UINT8(1, p->stream);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_PATH_DIRECT, p->path);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_REASON_NONE, p->reason);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_TIMING_ON_TIME, p->timing);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_CLOCK_OK, p->clock);
    TEST_ASSERT_EQUAL_UINT8(2, p->frames);
    TEST_ASSERT_TRUE(p->captions);
    TEST_ASSERT_FALSE(p->voice);
    TEST_ASSERT_TRUE(p->screen_off);
    TEST_ASSERT_FALSE(p->left);
    TEST_ASSERT_EQUAL_UINT16(10000, p->window_ms);
    TEST_ASSERT_EQUAL_UINT16(500, p->received);
    TEST_ASSERT_EQUAL_UINT16(4, p->lost);
    TEST_ASSERT_EQUAL_UINT16(4, p->concealed);
    TEST_ASSERT_EQUAL_UINT16(2, p->late);
    TEST_ASSERT_EQUAL_INT16(140, p->behind_ms);
    TEST_ASSERT_EQUAL_INT16(45, p->output_ms);
    TEST_ASSERT_EQUAL_UINT16(150, p->delay_ms);
    TEST_ASSERT_EQUAL_INT16(-21, p->clock_ppm10);
    TEST_ASSERT_EQUAL_UINT16(0, p->reports_lost);
    TEST_ASSERT_EQUAL_STRING("1.0.0+52", p->app);
    TEST_ASSERT_EQUAL_UINT16(12, hub_api_lsn_loss_pml(p)); /* (4 + 2) / 504 = 1.2 % */
    TEST_ASSERT_EQUAL_UINT32(1, s_t.reports);

    /* Not measured, the read-aloud and last flags, a stream the hub does not send, a newer app's reason */
    r = rep(0x04b1e7aau, 1);
    r.clock_ppm10 = NP_DIRECT_REPORT_PPM_UNKNOWN;
    r.flags = NP_DIRECT_REPORT_F_READ_ALOUD | NP_DIRECT_REPORT_F_LAST;
    r.reason = 99;
    r.app[0] = '\0';
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 0, 2000));
    TEST_ASSERT_EQUAL(MCAST_REPORTS_KEPT, mcast_reports_take(&s_t, &r, 40, 2000)); /* out of range: read as 0 */
    TEST_ASSERT_EQUAL_size_t(2, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 2000));
    p = &s_out[1];
    TEST_ASSERT_EQUAL_INT16(HUB_API_LSN_PPM_UNKNOWN, p->clock_ppm10);
    TEST_ASSERT_TRUE(p->voice);
    TEST_ASSERT_TRUE(p->left);
    TEST_ASSERT_EQUAL_UINT8(0, p->stream);
    TEST_ASSERT_EQUAL_STRING("unknown", hub_api_lsn_reason_name(p->reason));
    TEST_ASSERT_EQUAL_STRING("", p->app);
    TEST_ASSERT_EQUAL(HUB_API_LSN_LEFT, hub_api_lsn_state(p, 2000));
}

static void test_tags_and_repeats(void)
{
    setup();
    np_direct_report_t r = rep(7, 1);
    r.lost = 10;
    mcast_reports_take(&s_t, &r, 2, 0);
    r.tag = 2;
    mcast_reports_take(&s_t, &r, 2, 10000);
    r.tag = 5; /* 3 and 4 lost on the way */
    mcast_reports_take(&s_t, &r, 2, 40000);
    mcast_reports_take(&s_t, &r, 2, 40010); /* the same REPORT twice (a doubled packet) */
    TEST_ASSERT_EQUAL_size_t(1, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 40010));
    TEST_ASSERT_EQUAL_UINT16(2, s_out[0].reports_lost);
    TEST_ASSERT_EQUAL_UINT32(4, s_t.reports);
    TEST_ASSERT_EQUAL_UINT32(1, s_t.repeats);
    TEST_ASSERT_EQUAL_UINT32(3, s_t.win[2].reports); /* the repeat is not summed */
    TEST_ASSERT_EQUAL_UINT32(1500, s_t.win[2].received);
    TEST_ASSERT_EQUAL_UINT32(30, s_t.film[2].lost);
    r.tag = 30000;
    mcast_reports_take(&s_t, &r, 2, 50000); /* 6..29999 missing */
    r.tag = 59000;
    mcast_reports_take(&s_t, &r, 2, 60000); /* 30001..58999 missing */
    r.tag = 25000; /* past 65535 and 1: 59001..65535 and 1..24999 missing */
    mcast_reports_take(&s_t, &r, 2, 60001);
    mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 60001);
    TEST_ASSERT_EQUAL_UINT16(UINT16_MAX, s_out[0].reports_lost); /* 2 + 29994 + 28999 + 31534 saturates */
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_lsn_tag_gap(65535, 1)); /* the ring: 65535 is followed by 1 */
}

static void test_ageing(void)
{
    setup();
    np_direct_report_t r = rep(1, 1);
    mcast_reports_take(&s_t, &r, 1, 100000);
    TEST_ASSERT_EQUAL_size_t(1, mcast_reports_copy(&s_t, s_out, 10, 100000 + 24999));
    TEST_ASSERT_EQUAL(HUB_API_LSN_PLAYING, hub_api_lsn_state(&s_out[0], 100000 + 24999));
    TEST_ASSERT_EQUAL(HUB_API_LSN_SILENT, hub_api_lsn_state(&s_out[0], 100000 + HUB_API_LSN_SILENT_MS));
    mcast_reports_count_t c[MCAST_REPORTS_STREAMS];
    mcast_reports_count(&s_t, 100000 + HUB_API_LSN_SILENT_MS, c);
    TEST_ASSERT_EQUAL_UINT16(0, c[1].phones);
    TEST_ASSERT_EQUAL_UINT16(1, c[1].silent);
    /* A report after silent: playing again, same id */
    r.tag = 4;
    mcast_reports_take(&s_t, &r, 1, 200000);
    mcast_reports_count(&s_t, 200000, c);
    TEST_ASSERT_EQUAL_UINT16(1, c[1].phones);
    /* Kept for 10 minutes after its last REPORT, then forgotten: not copied, the slot cleared by the sweep */
    TEST_ASSERT_EQUAL_size_t(1, mcast_reports_copy(&s_t, s_out, 10, 200000 + HUB_API_LSN_KEEP_MS));
    TEST_ASSERT_EQUAL_size_t(0, mcast_reports_copy(&s_t, s_out, 10, 200000 + HUB_API_LSN_KEEP_MS + 1));
    TEST_ASSERT_EQUAL_UINT(0, mcast_reports_sweep(&s_t, 200000 + HUB_API_LSN_KEEP_MS));
    TEST_ASSERT_EQUAL_UINT(1, mcast_reports_sweep(&s_t, 200000 + HUB_API_LSN_KEEP_MS + 1));
    TEST_ASSERT_EQUAL_UINT32(0, s_ids[0]);
    TEST_ASSERT_EQUAL_UINT32(0, s_ph[0].id); /* nothing of the phone stays in RAM */
    TEST_ASSERT_EQUAL_UINT16(0, s_t.hi);
    /* The same id afterwards is a new phone (its lost REPORTs start again) */
    r.tag = 9;
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 900000));
    mcast_reports_copy(&s_t, s_out, 10, 900000);
    TEST_ASSERT_EQUAL_UINT16(0, s_out[0].reports_lost);
    /* A forgotten phone that reports again before the sweep takes its own slot back, as a new phone */
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 900000 + HUB_API_LSN_KEEP_MS + 5));
    TEST_ASSERT_EQUAL_UINT16(1, s_t.hi);
    /* The hub's clock wraps (uint32 ms, 49.7 days): ages still right */
    setup();
    mcast_reports_take(&s_t, &r, 1, UINT32_MAX - 1000);
    TEST_ASSERT_EQUAL_size_t(1, mcast_reports_copy(&s_t, s_out, 10, 5000));
    TEST_ASSERT_EQUAL(HUB_API_LSN_PLAYING, hub_api_lsn_state(&s_out[0], 5000));
}

static void test_limit(void)
{
    setup();
    for (uint32_t i = 1; i <= MCAST_REPORTS_MAX; i++) {
        np_direct_report_t r = rep(i, 1);
        TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1 + i % 16, i));
    }
    np_direct_report_t r = rep(100000, 1);
    TEST_ASSERT_EQUAL(MCAST_REPORTS_DROPPED, mcast_reports_take(&s_t, &r, 1, 1000));
    TEST_ASSERT_EQUAL(MCAST_REPORTS_DROPPED, mcast_reports_take(&s_t, &r, 1, 1001));
    TEST_ASSERT_EQUAL_UINT32(2, s_t.dropped);
    TEST_ASSERT_EQUAL_UINT32(MCAST_REPORTS_MAX + 2, s_t.reports);
    r = rep(250, 2); /* a known phone still reports */
    TEST_ASSERT_EQUAL(MCAST_REPORTS_KEPT, mcast_reports_take(&s_t, &r, 3, 2000));
    TEST_ASSERT_EQUAL_size_t(MCAST_REPORTS_MAX, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 2000));
    TEST_ASSERT_EQUAL_size_t(37, mcast_reports_copy(&s_t, s_out, 37, 2000)); /* the caller's limit */
    /* Phone 1 (last REPORT at 1 ms) is forgotten first: the new phone takes its slot */
    r = rep(100000, 1);
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 1 + HUB_API_LSN_KEEP_MS + 1));
    TEST_ASSERT_EQUAL_UINT32(100000, s_ids[0]);
    TEST_ASSERT_EQUAL_UINT32(2, s_t.dropped);
}

/* 500 phones on 4 streams at once, through hub_api's view: counts, nearest-rank median / p95, the worst three. */
static void test_burst_500(void)
{
    setup();
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (uint32_t i = 0; i < MCAST_REPORTS_MAX; i++) {
        np_direct_report_t r = rep(0x1000u + i, 1);
        const unsigned stream = 1 + i % 4;  /* 125 phones each */
        const unsigned k = i / 4;           /* 0..124 within the stream */
        r.path = k % 5 == 0 ? NP_DIRECT_PATH_MULTICAST : NP_DIRECT_PATH_DIRECT;
        r.received = 1000;
        r.lost = (uint16_t)(k < 100 ? 0 : k - 99); /* 100 phones without loss, then 1..25 lost of 1001..1025 */
        r.behind_ms = (int16_t)(k - 20);           /* -20 .. 104 ms */
        if (stream == 4 && k >= 120) {
            r.flags = NP_DIRECT_REPORT_F_LAST;     /* 5 phones of stream 4 left */
        }
        mcast_reports_take(&s_t, &r, stream, 50000 + i);
    }
    /* ... and every one reports again, 10 s later */
    for (uint32_t i = 0; i < MCAST_REPORTS_MAX; i++) {
        uint16_t tag = s_tags[i];
        np_direct_report_t r = rep(s_ids[i], (uint16_t)(tag + 1));
        r.received = s_ph[i].received;
        r.lost = s_ph[i].lost;
        r.behind_ms = s_ph[i].behind_ms;
        r.path = s_ph[i].path;
        r.flags = s_ph[i].left ? NP_DIRECT_REPORT_F_LAST : 0;
        TEST_ASSERT_EQUAL(MCAST_REPORTS_KEPT, mcast_reports_take(&s_t, &r, s_ph[i].stream, 60000 + i));
    }
    clock_gettime(CLOCK_MONOTONIC, &b);
    const double us = ((double)(b.tv_sec - a.tv_sec) * 1e6 + (double)(b.tv_nsec - a.tv_nsec) / 1e3) / 1000.0;
    printf("mcast_reports: 1000 REPORTs into a table of 500 phones: %.2f us each on this PC\n", us);
    TEST_ASSERT_EQUAL_UINT32(1000, s_t.reports);
    TEST_ASSERT_EQUAL_UINT32(0, s_t.dropped);

    const uint32_t now = 61000;
    size_t n = mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, now);
    TEST_ASSERT_EQUAL_size_t(500, n);
    bool sent[HUB_API_LSN_STREAMS] = {false, true, true, true, true};
    hub_api_lsn_view_t v;
    hub_api_lsn_aggregate(s_out, n, now, true, sent, &v);
    TEST_ASSERT_EQUAL_UINT16(495, v.totals.phones);
    TEST_ASSERT_EQUAL_UINT16(5, v.totals.left);
    TEST_ASSERT_EQUAL_UINT16(500, v.totals.known);
    for (unsigned s = 1; s <= 4; s++) {
        const hub_api_lsn_stream_t *st = &v.stream[s];
        const unsigned m = s == 4 ? 120 : 125;
        TEST_ASSERT_EQUAL_UINT16(m, st->phones);
        TEST_ASSERT_EQUAL_UINT16((m + 4) / 5, st->multicast); /* k = 0, 5, 10 ... */
        TEST_ASSERT_EQUAL_UINT16(m - (m + 4) / 5, st->direct);
        /* loss: m - 100 phones lose 1..m-100; nearest rank: ceil(m/2) is a 0, ceil(95m/100) */
        const unsigned p95 = (95 * m + 99) / 100; /* 119 (125 phones) or 114 (120) */
        const unsigned lost95 = p95 - 100;        /* rank r > 100 has lost r - 100 */
        TEST_ASSERT_EQUAL_UINT16(0, st->loss_median_pml);
        TEST_ASSERT_EQUAL_UINT16((1000 * lost95 + (1000 + lost95) / 2) / (1000 + lost95), st->loss_p95_pml);
        /* behind: k - 20 sorted, the r-th smallest is r - 21 */
        TEST_ASSERT_EQUAL_INT16((int)((m + 1) / 2) - 21, st->behind_median_ms);
        TEST_ASSERT_EQUAL_INT16((int)p95 - 21, st->behind_p95_ms);
        TEST_ASSERT_EQUAL_UINT8(3, st->worst_n);
        TEST_ASSERT_EQUAL_UINT16(m - 100, s_out[st->worst[0]].lost); /* the most loss first */
    }
    /* What hub_ctl does with the copy: the ten phones staff look at, the worst first */
    uint16_t idx[10];
    size_t matching = 0;
    TEST_ASSERT_EQUAL_size_t(10, hub_api_lsn_list(s_out, n, now, 0, idx, 10, &matching));
    TEST_ASSERT_EQUAL_size_t(500, matching);
    TEST_ASSERT_EQUAL_UINT16(25, s_out[idx[0]].lost);

    /* The log's counts agree with the view */
    mcast_reports_count_t c[MCAST_REPORTS_STREAMS];
    mcast_reports_count(&s_t, now, c);
    TEST_ASSERT_EQUAL_UINT16(125, c[1].phones);
    TEST_ASSERT_EQUAL_UINT16(100, c[1].direct);
    TEST_ASSERT_EQUAL_UINT16(5, c[4].left);
    TEST_ASSERT_EQUAL_UINT16(125 - 60, c[1].late40); /* behind 40.. : k >= 60 */
}

/* The writer changes phones while a reader copies: every phone copied is whole (its fields agree with its id). */
static atomic_int s_stop;

static void *writer(void *arg)
{
    (void)arg;
    uint16_t tag = 1;
    while (!atomic_load(&s_stop)) {
        for (uint32_t i = 1; i <= 300; i++) {
            np_direct_report_t r = rep(i, tag);
            r.received = (uint16_t)(i * 3 + tag);
            r.lost = (uint16_t)(i + tag);
            r.delay_ms = tag;
            mcast_reports_take(&s_t, &r, 1 + i % 16, 1000);
        }
        tag = (uint16_t)(tag % 65535u + 1u);
    }
    return NULL;
}

static void test_copy_while_writing(void)
{
    setup();
    atomic_store(&s_stop, 0);
    pthread_t w;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&w, NULL, writer, NULL));
    unsigned bad = 0, copies = 0;
    while (mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 1000) < 300) {
        /* the writer's first round */
    }
    for (int k = 0; k < 2000; k++) {
        size_t n = mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 1000);
        for (size_t j = 0; j < n; j++) {
            const hub_api_lsn_phone_t *p = &s_out[j];
            const uint16_t tag = p->delay_ms;
            if (p->received != (uint16_t)(p->id * 3 + tag) || p->lost != (uint16_t)(p->id + tag) ||
                p->stream != 1 + p->id % 16) {
                bad++;
            }
        }
        copies += n > 0;
    }
    atomic_store(&s_stop, 1);
    pthread_join(w, NULL);
    TEST_ASSERT_EQUAL_UINT(0, bad);
    TEST_ASSERT_TRUE(copies > 0);
}

static void test_sums_and_log(void)
{
    setup();
    np_direct_report_t r = rep(1, 1);
    r.path = NP_DIRECT_PATH_DIRECT;
    r.lost = 12;
    r.late = 3;
    r.received = 49988; /* 50000 sent */
    r.behind_ms = 140;
    mcast_reports_take(&s_t, &r, 1, 1000);
    r = rep(2, 1);
    r.behind_ms = -5;
    mcast_reports_take(&s_t, &r, 1, 1000);
    r = rep(3, 1);
    r.flags = NP_DIRECT_REPORT_F_LAST;
    mcast_reports_take(&s_t, &r, 0, 1000);
    mcast_reports_count_t c[MCAST_REPORTS_STREAMS];
    mcast_reports_count(&s_t, 1000, c);
    char line[MCAST_REPORTS_LINE_CAP];
    TEST_ASSERT_TRUE(mcast_reports_log_line(c, s_t.win, "last 60 s:", 0, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("listeners: 2 phones (1 direct, 1 multicast), 0 silent, 1 left; last 60 s: 3 REPORTs", line);
    TEST_ASSERT_TRUE(mcast_reports_log_line(c, s_t.win, "last 60 s:", 1, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("listeners: stream 1: 2 phones (1 direct, 1 multicast), 0 silent, 0 left, 1 late by 40 ms "
                             "or more; 2 REPORTs, loss 0.0 % (lost 12, late 3 of 50500), behind max 140 ms",
                             line);
    TEST_ASSERT_TRUE(mcast_reports_log_line(c, s_t.win, "last 60 s:", 2, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("listeners: stream -: 0 phones (0 direct, 0 multicast), 0 silent, 1 left, 0 late by 40 "
                             "ms or more; 1 REPORT, loss 0.0 % (lost 0, late 0 of 500), behind max 0 ms",
                             line);
    TEST_ASSERT_FALSE(mcast_reports_log_line(c, s_t.win, "last 60 s:", 3, line, sizeof line));
    TEST_ASSERT_TRUE(strlen(line) < MCAST_REPORTS_LINE_CAP - 1);
    TEST_ASSERT_EQUAL_UINT16(0, mcast_reports_sum_loss_pml(&s_t.win[1])); /* 15 / 50500 = 0.03 % */
    mcast_reports_sum_t big = {.reports = 1, .received = 900, .lost = 100, .late = 50};
    TEST_ASSERT_EQUAL_UINT16(150, mcast_reports_sum_loss_pml(&big));
    TEST_ASSERT_TRUE(mcast_reports_sums_any(s_t.win));
    mcast_reports_sums_reset(s_t.win);
    TEST_ASSERT_FALSE(mcast_reports_sums_any(s_t.win));
    TEST_ASSERT_TRUE(mcast_reports_sums_any(s_t.film)); /* the film's go on */
    /* No phone, no REPORT: the head only, and it says so */
    mcast_reports_clear(&s_t);
    mcast_reports_count(&s_t, 1000, c);
    TEST_ASSERT_TRUE(mcast_reports_log_line(c, s_t.win, "film ended:", 0, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("listeners: 0 phones (0 direct, 0 multicast), 0 silent, 0 left; film ended: 0 REPORTs", line);
    TEST_ASSERT_FALSE(mcast_reports_log_line(c, s_t.win, "film ended:", 1, line, sizeof line));
}

/* ---- The whole report path as net_mcast runs it: bytes on the direct port -> np_direct_hub_rx (its checks and rate
 * limits) -> the report callback -> the table -> the copy hub_ctl reads (2026-10-27, p4-mcast/listener-reports2) ---- */

#define HUB_IP   0xC0A80103u /* 192.168.1.3/24 */
#define NETMASK  0xFFFFFF00u
#define LAPTOP   0xC0A80114u /* 192.168.1.20: report_load.py's simulated phones, all from one address */
#define PHONE    0xC0A80132u /* 192.168.1.50: the real phone */

static np_direct_sub_t s_subs[8];
static np_direct_hub_t s_hub;
static unsigned s_answers; /* the hub never answers a REPORT */

static void hub_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len)
{
    (void)ctx, (void)ip, (void)port, (void)msg, (void)len;
    s_answers++;
}

/* net_mcast's reports_cb: the hub's list index -> the stream number (here the list is streams 1 and 2 in order). */
static void hub_report(void *ctx, const np_direct_report_t *r, int hub_index, bool has_copy, uint32_t now_ms)
{
    (void)ctx, (void)has_copy;
    mcast_reports_take(&s_t, r, hub_index >= 0 ? (unsigned)hub_index + 1u : 0u, now_ms);
}

/* A hub with reports on and copies off (the show image's start), rate_source as the build sets it (0 = net_proto's 5). */
static void hub_setup(uint16_t rate_source)
{
    setup();
    static const uint8_t key[16] = {1, 2, 3};
    np_direct_hub_init(&s_hub, s_subs, 8, key, hub_send, NULL);
    s_hub.rate_source = rate_source;
    s_hub.burst_source = (uint16_t)(2u * rate_source);
    s_hub.report = hub_report;
    const np_direct_stream_t st[2] = {{.group = 0xEFFF0A01u, .port = 5004}, {.group = 0xEFFF0A02u, .port = 5004}};
    np_direct_hub_set_streams(&s_hub, st, 2);
    np_direct_hub_set_net(&s_hub, HUB_IP, NETMASK);
    np_direct_hub_set_on(&s_hub, false);
    s_answers = 0;
}

static void hub_rx(const np_direct_report_t *r, uint32_t src_ip, uint32_t now_ms)
{
    uint8_t buf[NP_DIRECT_REPORT_LEN];
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(r, buf, sizeof buf));
    np_direct_hub_rx(&s_hub, buf, sizeof buf, src_ip, 40000, now_ms);
}

static unsigned bucket_of(uint32_t ip)
{
    return (uint32_t)(ip * 2654435761u) >> 24; /* np_direct.c's per-address bucket */
}

/* Every field of a REPORT's bytes reaches the copy hub_ctl reads; the stream by group and port; nothing answers. */
static void test_path_every_field(void)
{
    hub_setup(0);
    np_direct_report_t r = rep(0xA1B2C3D4u, 77);
    r.group = 0xEFFF0A02u; /* the hub's second stream: number 2 */
    r.path = NP_DIRECT_PATH_DIRECT;
    r.reason = NP_DIRECT_REASON_NO_OFFER;
    r.timing = NP_DIRECT_TIMING_ON_TIME;
    r.clock = NP_DIRECT_CLOCK_OK;
    r.frames = 3;
    r.flags = NP_DIRECT_REPORT_F_CAPTIONS | NP_DIRECT_REPORT_F_READ_ALOUD | NP_DIRECT_REPORT_F_SCREEN_OFF;
    r.window_ms = 9876;
    r.received = 491;
    r.lost = 7;
    r.concealed = 6;
    r.late = 5;
    r.behind_ms = -33;
    r.output_ms = 61;
    r.delay_ms = 468;
    r.clock_ppm10 = 1234;
    strcpy(r.app, "1.14.0+52xyzABC"); /* 15 bytes: the longest */
    hub_rx(&r, PHONE, 5000);
    TEST_ASSERT_EQUAL_UINT32(1, s_hub.cnt.reports);
    TEST_ASSERT_EQUAL_size_t(1, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 5000));
    const hub_api_lsn_phone_t *p = &s_out[0];
    TEST_ASSERT_EQUAL_HEX32(0xA1B2C3D4u, p->id);
    TEST_ASSERT_EQUAL_UINT32(5000, p->last_ms);
    TEST_ASSERT_EQUAL_UINT8(2, p->stream);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_PATH_DIRECT, p->path);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REASON_NO_OFFER, p->reason);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_TIMING_ON_TIME, p->timing);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LSN_CLOCK_OK, p->clock);
    TEST_ASSERT_EQUAL_UINT8(3, p->frames);
    TEST_ASSERT_TRUE(p->captions);
    TEST_ASSERT_TRUE(p->voice);
    TEST_ASSERT_TRUE(p->screen_off);
    TEST_ASSERT_FALSE(p->left);
    TEST_ASSERT_EQUAL_UINT16(9876, p->window_ms);
    TEST_ASSERT_EQUAL_UINT16(491, p->received);
    TEST_ASSERT_EQUAL_UINT16(7, p->lost);
    TEST_ASSERT_EQUAL_UINT16(6, p->concealed);
    TEST_ASSERT_EQUAL_UINT16(5, p->late);
    TEST_ASSERT_EQUAL_INT16(-33, p->behind_ms);
    TEST_ASSERT_EQUAL_INT16(61, p->output_ms);
    TEST_ASSERT_EQUAL_UINT16(468, p->delay_ms);
    TEST_ASSERT_EQUAL_INT16(1234, p->clock_ppm10);
    TEST_ASSERT_EQUAL_UINT16(0, p->reports_lost);
    TEST_ASSERT_EQUAL_STRING("1.14.0+52xyzABC", p->app);
    /* A group the hub does not send: stream 0 ("stream -"); the last flag: left */
    r = rep(0x0000BEEFu, 1);
    r.group = 0xEFFF0A09u;
    r.flags = NP_DIRECT_REPORT_F_LAST;
    hub_rx(&r, PHONE + 1, 5001);
    TEST_ASSERT_EQUAL_size_t(2, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 5001));
    TEST_ASSERT_EQUAL_UINT8(0, s_out[1].stream);
    TEST_ASSERT_TRUE(s_out[1].left);
    /* Not taken: another network, another version, a cut REPORT (no table change, no answer) */
    r = rep(0x0000CAFEu, 1);
    hub_rx(&r, 0x0A000005u, 5002); /* 10.0.0.5 */
    uint8_t buf[NP_DIRECT_REPORT_LEN];
    np_direct_report_build(&r, buf, sizeof buf);
    buf[3] = 2;
    np_direct_hub_rx(&s_hub, buf, sizeof buf, PHONE + 2, 40000, 5003);
    np_direct_report_build(&r, buf, sizeof buf);
    np_direct_hub_rx(&s_hub, buf, NP_DIRECT_REPORT_LEN - 1, PHONE + 3, 40000, 5004);
    TEST_ASSERT_EQUAL_UINT32(2, s_hub.cnt.reports);
    TEST_ASSERT_EQUAL_UINT32(2, s_hub.cnt.reports_dropped);
    TEST_ASSERT_EQUAL_UINT32(1, s_hub.cnt.malformed);
    TEST_ASSERT_EQUAL_UINT32(2, s_t.reports);
    TEST_ASSERT_EQUAL_UINT(0, s_answers);
}

/* report_load.py's 500 phones from ONE laptop address, one REPORT each per 10 s (50 a second, evenly spread), and the
 * real phone at its own address. The show's limit (5 a second from one address, bursts of 10) keeps about 60 of the
 * laptop's 500 in 10 s and never touches the real phone; the bench value (HUB_MCAST_DIRECT_RATE_SOURCE 500, bursts of
 * 1000) keeps all 500, and the 501st phone is not kept (the table full). */
static unsigned run_laptop(unsigned phones, uint32_t t0, uint16_t tag)
{
    const uint32_t before = s_t.reports;
    for (unsigned i = 0; i < phones; i++) {
        np_direct_report_t r = rep(0x10000u + i, tag);
        r.group = i % 2 ? 0xEFFF0A02u : 0xEFFF0A01u;
        hub_rx(&r, LAPTOP, t0 + i * 20u); /* 50 a second */
        if (i % 500 == 0) {
            np_direct_report_t me = rep(0xFEEDu, tag);
            hub_rx(&me, PHONE, t0 + i * 20u + 1u);
        }
    }
    return (unsigned)(s_t.reports - before);
}

static void test_rate_one_address(void)
{
    TEST_ASSERT_NOT_EQUAL(bucket_of(LAPTOP), bucket_of(PHONE)); /* the two addresses have their own buckets */
    /* The show build: 5 a second from one address */
    hub_setup(0);
    unsigned taken = run_laptop(500, 1000, 1);
    TEST_ASSERT_TRUE_MESSAGE(taken >= 55 && taken <= 62, "10 at once, then 5 a second over 10 s (+ the real phone)");
    TEST_ASSERT_EQUAL_UINT32(500 + 1 - taken, s_hub.cnt.rate_limited); /* net_mcast counts these as "rejected" */
    const size_t n = mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 11000);
    bool real = false;
    for (size_t i = 0; i < n; i++) {
        real = real || s_out[i].id == 0xFEEDu;
    }
    TEST_ASSERT_TRUE(real); /* the real phone is never limited by the laptop's flood */
    /* The bench variant: 500 a second from one address */
    hub_setup(500);
    TEST_ASSERT_EQUAL_UINT(501, run_laptop(500, 1000, 1));
    TEST_ASSERT_EQUAL_UINT32(0, s_hub.cnt.rate_limited);
    TEST_ASSERT_EQUAL_size_t(500, mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, 11000)); /* 500 = the table */
    TEST_ASSERT_EQUAL_UINT32(1, s_t.dropped); /* 500 simulated + the real phone: the laptop's last phone not kept */
    /* The next round, 10 s later: the 500 kept report again, the table stays full, the one left out is dropped again */
    TEST_ASSERT_EQUAL_UINT(501, run_laptop(500, 11000, 2));
    TEST_ASSERT_EQUAL_UINT32(2, s_t.dropped);
    TEST_ASSERT_EQUAL_UINT(0, s_answers);
}

/* All phones together: 500 a second (bursts of 500) in every build, whatever one address may send. */
static void test_rate_all_phones(void)
{
    hub_setup(500);
    for (unsigned i = 0; i < 1000; i++) {
        np_direct_report_t r = rep(0x20000u + i, 1);
        hub_rx(&r, i % 2 ? LAPTOP : PHONE, 1000); /* 1000 in the same millisecond */
    }
    TEST_ASSERT_EQUAL_UINT32(500, s_hub.cnt.reports);
    TEST_ASSERT_EQUAL_UINT32(500, s_hub.cnt.rate_limited);
    /* one second later 500 more tokens */
    np_direct_report_t r = rep(0x30000u, 1);
    for (unsigned i = 0; i < 600; i++) {
        r.show_id = 0x30000u + i;
        hub_rx(&r, LAPTOP, 2000);
    }
    TEST_ASSERT_EQUAL_UINT32(1000, s_hub.cnt.reports);
}

/* Phones leaving, going silent, changing stream and coming back: the log's counts (mcast_reports_count) and the API's
 * per-stream counts (hub_api_lsn_aggregate over the copy hub_ctl takes) agree at every step. */
static void check_counts(uint32_t now, const uint16_t want[][3], unsigned streams)
{
    mcast_reports_count_t c[MCAST_REPORTS_STREAMS];
    mcast_reports_count(&s_t, now, c);
    const size_t n = mcast_reports_copy(&s_t, s_out, MCAST_REPORTS_MAX, now);
    bool sent[HUB_API_LSN_STREAMS] = {false, true, true};
    hub_api_lsn_view_t v;
    hub_api_lsn_aggregate(s_out, n, now, true, sent, &v);
    for (unsigned s = 0; s < streams; s++) {
        TEST_ASSERT_EQUAL_UINT16(want[s][0], c[s].phones);
        TEST_ASSERT_EQUAL_UINT16(want[s][1], c[s].silent);
        TEST_ASSERT_EQUAL_UINT16(want[s][2], c[s].left);
        TEST_ASSERT_EQUAL_UINT16(c[s].phones, v.stream[s].phones);
        TEST_ASSERT_EQUAL_UINT16(c[s].silent, v.stream[s].silent);
        TEST_ASSERT_EQUAL_UINT16(c[s].left, v.stream[s].left);
        TEST_ASSERT_EQUAL_UINT16(c[s].direct, v.stream[s].direct);
        TEST_ASSERT_EQUAL_UINT16(c[s].multicast, v.stream[s].multicast);
    }
}

static void test_leave_silent_change(void)
{
    setup();
    for (uint32_t id = 1; id <= 6; id++) { /* phones 1-3 on stream 1, 4-6 on stream 2 */
        np_direct_report_t r = rep(id, 1);
        r.path = id % 2 ? NP_DIRECT_PATH_DIRECT : NP_DIRECT_PATH_MULTICAST;
        mcast_reports_take(&s_t, &r, id <= 3 ? 1 : 2, 1000);
    }
    check_counts(1000, (const uint16_t[][3]){{0, 0, 0}, {3, 0, 0}, {3, 0, 0}}, 3);
    /* 10 s later: phone 1 stops (its last REPORT), phone 2 moves to stream 2, phone 4 says nothing any more */
    np_direct_report_t r = rep(1, 2);
    r.flags = NP_DIRECT_REPORT_F_LAST;
    mcast_reports_take(&s_t, &r, 1, 11000);
    r = rep(2, 2);
    mcast_reports_take(&s_t, &r, 2, 11000);
    for (uint32_t id = 3; id <= 6; id++) {
        if (id != 4) {
            r = rep(id, 2);
            mcast_reports_take(&s_t, &r, id <= 3 ? 1 : 2, 11000);
        }
    }
    check_counts(11000, (const uint16_t[][3]){{0, 0, 0}, {1, 0, 1}, {4, 0, 0}}, 3); /* 4: 10 s, still playing */
    /* Phones 2, 3, 5, 6 report at 21 s; 25 s after phone 4's last REPORT it counts silent */
    for (uint32_t id = 2; id <= 6; id++) {
        if (id != 4) {
            r = rep(id, 3);
            mcast_reports_take(&s_t, &r, id == 3 ? 1 : 2, 21000);
        }
    }
    check_counts(1000 + HUB_API_LSN_SILENT_MS - 1, (const uint16_t[][3]){{0, 0, 0}, {1, 0, 1}, {4, 0, 0}}, 3);
    check_counts(1000 + HUB_API_LSN_SILENT_MS, (const uint16_t[][3]){{0, 0, 0}, {1, 0, 1}, {3, 1, 0}}, 3);
    /* Phone 1 starts again (a REPORT without the last flag): playing; phone 4 comes back, on stream 1 */
    r = rep(1, 5);
    mcast_reports_take(&s_t, &r, 1, 40000);
    r = rep(4, 5);
    mcast_reports_take(&s_t, &r, 1, 40000);
    check_counts(40000, (const uint16_t[][3]){{0, 0, 0}, {3, 0, 0}, {3, 0, 0}}, 3);
    /* A phone that left is forgotten 10 minutes after its last REPORT like any other */
    r = rep(5, 6);
    r.flags = NP_DIRECT_REPORT_F_LAST;
    mcast_reports_take(&s_t, &r, 2, 41000);
    TEST_ASSERT_EQUAL_UINT(5, mcast_reports_sweep(&s_t, 41000 + HUB_API_LSN_KEEP_MS)); /* the others: older */
    TEST_ASSERT_EQUAL_UINT16(5, s_t.hi);                                                   /* phone 5: slot 4 */
    TEST_ASSERT_EQUAL_UINT(1, mcast_reports_sweep(&s_t, 41000 + HUB_API_LSN_KEEP_MS + 1));
    TEST_ASSERT_EQUAL_UINT16(0, s_t.hi);
    /* The sums: one per REPORT taken, on the stream it was taken on (stream 1: 1-3, then 1 and 3, 3, then 1 and 4) */
    TEST_ASSERT_EQUAL_UINT32(3 + 2 + 1 + 2, s_t.film[1].reports);
    TEST_ASSERT_EQUAL_UINT32(3 + 3 + 3 + 1, s_t.film[2].reports);
}

/* A new phone takes the first free or forgotten slot (the search of 2026-10-27 reads the entries only for a new
 * phone; the choice is the same as before). */
static void test_free_slot(void)
{
    setup();
    for (uint32_t id = 1; id <= 5; id++) { /* slots 0-4 */
        np_direct_report_t r = rep(id, 1);
        mcast_reports_take(&s_t, &r, 1, 100);
    }
    for (uint32_t id = 1; id <= 5; id++) { /* all but phone 4 report again: phone 4 is forgotten first */
        np_direct_report_t r = rep(id, 2);
        if (id != 4) {
            TEST_ASSERT_EQUAL(MCAST_REPORTS_KEPT, mcast_reports_take(&s_t, &r, 1, 5000));
        }
    }
    s_ids[1] = 0; /* slot 1 free (as the sweep leaves it) */
    memset(&s_ph[1], 0, sizeof s_ph[1]);
    np_direct_report_t r = rep(50, 1);
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 6000));
    TEST_ASSERT_EQUAL_UINT32(50, s_ids[1]);
    /* With phone 4 forgotten (slot 3) and no free slot before it: slot 3 */
    r = rep(51, 1);
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 100 + HUB_API_LSN_KEEP_MS + 1));
    TEST_ASSERT_EQUAL_UINT32(51, s_ids[3]);
    /* No free or forgotten slot below hi: the next slot after hi */
    r = rep(52, 1);
    TEST_ASSERT_EQUAL(MCAST_REPORTS_NEW, mcast_reports_take(&s_t, &r, 1, 100 + HUB_API_LSN_KEEP_MS + 2));
    TEST_ASSERT_EQUAL_UINT32(52, s_ids[5]);
    TEST_ASSERT_EQUAL_UINT16(6, s_t.hi);
    /* A known phone found after a forgotten slot keeps its own slot */
    r = rep(5, 2);
    TEST_ASSERT_EQUAL(MCAST_REPORTS_KEPT, mcast_reports_take(&s_t, &r, 1, 100 + HUB_API_LSN_KEEP_MS + 3));
    TEST_ASSERT_EQUAL_UINT32(5, s_ids[4]);
}

static void test_memory(void)
{
    printf("mcast_reports: %u bytes per phone (hub_api_lsn_phone_t %u + id %u + tag %u), %u phones = %u bytes, "
           "the rest of the table %u bytes\n",
           (unsigned)MCAST_REPORTS_BYTES_PER_PHONE, (unsigned)sizeof(hub_api_lsn_phone_t), (unsigned)sizeof(uint32_t),
           (unsigned)sizeof(uint16_t), (unsigned)MCAST_REPORTS_MAX,
           (unsigned)(MCAST_REPORTS_MAX * MCAST_REPORTS_BYTES_PER_PHONE), (unsigned)sizeof(mcast_reports_t));
    TEST_ASSERT_TRUE(MCAST_REPORTS_BYTES_PER_PHONE <= 64); /* docs/multicast.md writes the cost down */
}

void run_mcast_reports_tests(void)
{
    RUN_TEST(test_one_report);
    RUN_TEST(test_tags_and_repeats);
    RUN_TEST(test_ageing);
    RUN_TEST(test_limit);
    RUN_TEST(test_burst_500);
    RUN_TEST(test_copy_while_writing);
    RUN_TEST(test_sums_and_log);
    RUN_TEST(test_path_every_field);
    RUN_TEST(test_rate_one_address);
    RUN_TEST(test_rate_all_phones);
    RUN_TEST(test_leave_silent_change);
    RUN_TEST(test_free_slot);
    RUN_TEST(test_memory);
}
