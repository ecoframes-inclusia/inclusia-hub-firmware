/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_link_core on the host: against recorded frames (link's vectors, tools/linkctl/vectors/vectors.json, copied below as
 * they are on the wire), recorded answers (panel_model's test/answers) cut into pieces as the hub cuts them, and, when the
 * build has the hub's side (PANEL_LINK_WITH_HUB_PANEL: fw-p4-hub/components/hub_panel), the two cores on one simulated
 * wire with link_session as link_uart runs it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "link_proto.h"
#include "link_session.h"
#include "panel_link_core.h"
#include "unity.h"

#ifdef PANEL_LINK_WITH_HUB_PANEL
#include "hub_panel_core.h"
#endif

#ifndef PANEL_LINK_ANSWERS
#error "the CMakeLists.txt defines PANEL_LINK_ANSWERS: panel_model's recorded answers"
#endif

/* Recorded frames, from vectors.json (link's contract/link-panel-family). */
#define V_HELLO_PAYLOAD "0170342d68756220302e312e30000000000000000000000000efbeadde"
#define V_HELLO_ACK_HUB                                                                                                \
    "080102130227010303010301010101010b70342d68756220302e390101010101010101010101010107af69af28765d00"
#define V_PANEL_REQUEST "0401501418140201474554202f6170692f76312f737461747573ab3a00"
#define V_PANEL_ANSWER  "09015115020e020102010c7b2261223a22ce95ced94100"
#define V_PANEL_LEVELS  "04015217051e87d61202070101040402020208020102020753705078ffff0103507801034b9100"

#define BUF_CAP    (40 * 1024)
#define ANSWER_MAX (36 * 1024)

static char s_buf[BUF_CAP];
static char s_answer[ANSWER_MAX];
static panel_link_core_t s_c;
static uint32_t s_now;

static size_t unhex(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (; hex[0] && hex[1] && n < cap; hex += 2) {
        unsigned v;
        TEST_ASSERT_EQUAL_INT(1, sscanf(hex, "%2x", &v));
        out[n++] = (uint8_t)v;
    }
    return n;
}

static size_t load(const char *name, char *buf, size_t cap)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", PANEL_LINK_ANSWERS, name);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    const size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return n;
}

/* The answer line console_api writes on the cable: {"status":NNN,"body":<the body>}. */
static size_t envelope(int status, const char *body, char *out, size_t cap)
{
    const int n = snprintf(out, cap, "{\"status\":%03d,\"body\":%s}", status, body);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < cap);
    return (size_t)n;
}

static link_hello_t our_hello(void)
{
    link_hello_t h;
    uint8_t p[LINK_HELLO_SIZE];
    TEST_ASSERT_EQUAL_size_t(LINK_HELLO_SIZE, unhex(V_HELLO_PAYLOAD, p, sizeof p));
    TEST_ASSERT_TRUE(link_unpack_hello(p, sizeof p, &h));
    return h;
}

static void core_frame(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    panel_link_core_frame(ctx, hdr, payload, len, s_now);
}

/* Bytes as they come off the wire, through link_proto's decoder. */
static void wire_in(const char *hex)
{
    uint8_t bytes[300];
    const size_t n = unhex(hex, bytes, sizeof bytes);
    link_rx_t rx;
    link_rx_init(&rx);
    link_rx_feed(&rx, bytes, n, core_frame, &s_c);
    TEST_ASSERT_EQUAL_UINT32(1, rx.stats.frames_ok);
}

static void frame_in(uint8_t type, const uint8_t *payload, size_t len)
{
    const link_header_t h = {LINK_PROTO_VERSION, type, 0, LINK_FLAG_RESPONSE, (uint8_t)len};
    panel_link_core_frame(&s_c, &h, payload, len, s_now);
}

/* One tick that must hand nothing back; the outbox is in s_c.out. */
static void tick_quiet(void)
{
    panel_link_result_t r;
    TEST_ASSERT_FALSE(panel_link_core_tick(&s_c, s_now, &r));
}

static panel_link_result_t tick_result(void)
{
    panel_link_result_t r;
    TEST_ASSERT_TRUE(panel_link_core_tick(&s_c, s_now, &r));
    return r;
}

/* The request in the outbox: its id and line. */
static uint16_t out_request(const char *want_line)
{
    TEST_ASSERT_EQUAL_UINT(1, s_c.out_n);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_PANEL_REQUEST, s_c.out[0].type);
    link_panel_request_t rq;
    TEST_ASSERT_TRUE(link_unpack_panel_request(s_c.out[0].payload, s_c.out[0].len, &rq));
    if (want_line != NULL) {
        TEST_ASSERT_EQUAL_STRING(want_line, rq.line);
    }
    return rq.id;
}

/* The hub's answer to id, in pieces of LINK_PANEL_ANSWER_MAX as hub_panel_core cuts them (the last one carries LAST). */
static void answer_in(uint16_t id, const char *text, size_t len)
{
    uint16_t piece = 0;
    do {
        const size_t take = len > LINK_PANEL_ANSWER_MAX ? LINK_PANEL_ANSWER_MAX : len;
        const bool last = take == len;
        const link_panel_answer_t a = {id, piece++, last ? LINK_PANEL_ANSWER_LAST : 0, (uint8_t)take,
                                       (const uint8_t *)text};
        uint8_t p[LINK_MAX_PAYLOAD];
        const int n = link_pack_panel_answer(&a, p, sizeof p);
        TEST_ASSERT_TRUE(n > 0);
        frame_in(LINK_MSG_PANEL_ANSWER, p, (size_t)n);
        text += take;
        len -= take;
        if (last) {
            break;
        }
    } while (true);
}

static void levels_in(uint32_t change, uint32_t pending_id)
{
    link_panel_levels_t lv;
    memset(&lv, 0, sizeof lv);
    lv.change = change;
    lv.pending_id = pending_id;
    uint8_t p[LINK_MAX_PAYLOAD];
    const int n = link_pack_panel_levels(&lv, p, sizeof p);
    TEST_ASSERT_TRUE(n > 0);
    frame_in(LINK_MSG_PANEL_LEVELS, p, (size_t)n);
}

static void start(void)
{
    const link_hello_t h = our_hello();
    s_now = 1000;
    panel_link_core_init(&s_c, s_buf, sizeof s_buf, &h, s_now);
}

/* Started, the hub answered the hello, and its first status and info read; the clock just past them. */
static void connected(void)
{
    start();
    tick_quiet();
    wire_in(V_HELLO_ACK_HUB);
    s_now += 1;
    tick_quiet();
    uint16_t id = out_request("GET /api/v1/status");
    const char *ok = "{\"status\":200,\"body\":{\"uptime_ms\":1}}";
    answer_in(id, ok, strlen(ok));
    panel_link_result_t r = tick_result();
    TEST_ASSERT_EQUAL_INT(PANEL_LINK_STATUS, r.kind);
    s_now += PANEL_LINK_GAP_MS;
    tick_quiet();
    id = out_request("GET /api/v1/info");
    const char *info = "{\"status\":200,\"body\":{\"firmware\":\"x\"}}";
    answer_in(id, info, strlen(info));
    r = tick_result();
    TEST_ASSERT_EQUAL_INT(PANEL_LINK_INFO, r.kind);
    s_now += PANEL_LINK_GAP_MS;
}

/* ---- the hello rule ---- */

static void test_hello_only_until_the_hub_answers(void)
{
    start();
    tick_quiet();
    TEST_ASSERT_EQUAL_UINT(1, s_c.out_n);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_HELLO, s_c.out[0].type);
    uint8_t want[LINK_HELLO_SIZE];
    unhex(V_HELLO_PAYLOAD, want, sizeof want);
    TEST_ASSERT_EQUAL_UINT8(sizeof want, s_c.out[0].len);
    TEST_ASSERT_EQUAL_MEMORY(want, s_c.out[0].payload, sizeof want); /* the recorded HELLO, byte for byte */

    /* Nothing else for 10 s: no request, no action; a HELLO every 1000 ms, not one before. */
    TEST_ASSERT_EQUAL_UINT32(0, panel_link_core_action(&s_c, "POST /api/v1/action/start", 25, s_now));
    panel_link_core_want_listeners(&s_c, s_now);
    unsigned hellos = 0;
    for (uint32_t t = 1; t <= 10000; t++) {
        s_now++;
        tick_quiet();
        if (s_c.out_n > 0) {
            TEST_ASSERT_EQUAL_UINT(1, s_c.out_n);
            TEST_ASSERT_EQUAL_UINT8(LINK_MSG_HELLO, s_c.out[0].type);
            TEST_ASSERT_EQUAL_UINT32(0, t % PANEL_LINK_HELLO_MS);
            hellos++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(10, hellos);
    TEST_ASSERT_EQUAL_UINT32(0, s_c.stats.requests[PANEL_LINK_STATUS] + s_c.stats.requests[PANEL_LINK_ACTION]);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.actions_refused);

    /* The recorded HELLO_ACK of the hub: the status goes at once, then nothing but requests (no more HELLO). */
    wire_in(V_HELLO_ACK_HUB);
    TEST_ASSERT_TRUE(s_c.hub_known);
    TEST_ASSERT_EQUAL_UINT8(LINK_ROLE_HUB, s_c.hub.board_role);
    TEST_ASSERT_EQUAL_STRING("p4-hub 0.9", s_c.hub.fw_version);
    tick_quiet();
    out_request("GET /api/v1/status");
    s_now += 3 * PANEL_LINK_HELLO_MS;
    tick_quiet();
    for (unsigned i = 0; i < s_c.out_n; i++) {
        TEST_ASSERT_NOT_EQUAL(LINK_MSG_HELLO, s_c.out[i].type);
    }
}

static void test_a_foreign_version_starts_nothing(void)
{
    start();
    tick_quiet();
    uint8_t p[LINK_HELLO_ACK_SIZE];
    link_hello_ack_t ack = {.proto_ver = 2, .board_role = LINK_ROLE_HUB};
    TEST_ASSERT_TRUE(link_pack_hello_ack(&ack, p, sizeof p) > 0);
    const link_header_t h = {2, LINK_MSG_HELLO_ACK, 0, LINK_FLAG_RESPONSE, sizeof p};
    panel_link_core_frame(&s_c, &h, p, sizeof p, s_now);
    TEST_ASSERT_TRUE(s_c.version_mismatch);
    TEST_ASSERT_FALSE(s_c.hub_known);
    /* Nor does a HELLO_ACK from an S31 (role A) */
    ack.proto_ver = LINK_PROTO_VERSION;
    ack.board_role = LINK_ROLE_A;
    TEST_ASSERT_TRUE(link_pack_hello_ack(&ack, p, sizeof p) > 0);
    frame_in(LINK_MSG_HELLO_ACK, p, sizeof p);
    TEST_ASSERT_FALSE(s_c.hub_known);
    s_now += PANEL_LINK_HELLO_MS;
    tick_quiet();
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_HELLO, s_c.out[0].type);
}

/* ---- answers ---- */

static void test_the_recorded_request_and_piece(void)
{
    /* Our request for the status is the recorded PANEL_REQUEST's line; only its id (and seq) differ. */
    start();
    tick_quiet();
    wire_in(V_HELLO_ACK_HUB);
    tick_quiet();
    const uint16_t id = out_request(NULL);
    uint8_t frame[300];
    const size_t n = unhex(V_PANEL_REQUEST, frame, sizeof frame);
    uint8_t raw[LINK_MAX_RAW];
    size_t raw_len;
    TEST_ASSERT_TRUE(link_cobs_decode(frame, n - 1, raw, sizeof raw, &raw_len));
    TEST_ASSERT_EQUAL_size_t(LINK_HEADER_LEN + s_c.out[0].len + LINK_CRC_LEN, raw_len);
    TEST_ASSERT_EQUAL_MEMORY(raw + LINK_HEADER_LEN + 2, s_c.out[0].payload + 2, s_c.out[0].len - 2u);

    /* The recorded PANEL_ANSWER (id 0x0102, piece 2, cut inside a Greek letter) is no piece of ours. */
    wire_in(V_PANEL_ANSWER);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.foreign_pieces);
    TEST_ASSERT_TRUE(s_c.busy);
    TEST_ASSERT_FALSE(s_c.lost);
    (void)id;
}

static void test_a_whole_status_in_pieces(void)
{
    connected();
    static char body[ANSWER_MAX];
    load("largest_status.json", body, sizeof body);
    const size_t n = envelope(200, body, s_answer, sizeof s_answer);
    TEST_ASSERT_TRUE(n > 29000); /* the hub's C writer at its largest: 125 pieces and more */
    levels_in(7, 0);
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    answer_in(id, s_answer, n);
    const panel_link_result_t r = tick_result();
    TEST_ASSERT_EQUAL_INT(PANEL_LINK_STATUS, r.kind);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_size_t(n, r.len);
    TEST_ASSERT_EQUAL_MEMORY(s_answer, r.text, n);
    TEST_ASSERT_EQUAL_CHAR('\0', r.text[n]);
    TEST_ASSERT_EQUAL_UINT32(7, s_c.status_change);
}

static void test_a_gap_drops_the_answer_and_the_read_goes_again(void)
{
    connected();
    load("show_info.json", s_buf + BUF_CAP / 2, BUF_CAP / 2); /* any text over two pieces */
    const size_t n = envelope(200, s_buf + BUF_CAP / 2, s_answer, sizeof s_answer);
    TEST_ASSERT_TRUE(n > 2 * LINK_PANEL_ANSWER_MAX);
    levels_in(9, 0);
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    /* piece 0, then piece 2 */
    const link_panel_answer_t a0 = {id, 0, 0, LINK_PANEL_ANSWER_MAX, (const uint8_t *)s_answer};
    const link_panel_answer_t a2 = {id, 2, LINK_PANEL_ANSWER_LAST, 10, (const uint8_t *)s_answer};
    uint8_t p[LINK_MAX_PAYLOAD];
    frame_in(LINK_MSG_PANEL_ANSWER, p, (size_t)link_pack_panel_answer(&a0, p, sizeof p));
    frame_in(LINK_MSG_PANEL_ANSWER, p, (size_t)link_pack_panel_answer(&a2, p, sizeof p));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.gaps);
    tick_quiet(); /* nothing handed back: a read that broke is only asked again */
    TEST_ASSERT_EQUAL_UINT(0, s_c.out_n);
    s_now += PANEL_LINK_RETRY_MS - 1;
    tick_quiet();
    TEST_ASSERT_EQUAL_UINT(0, s_c.out_n);
    s_now += 1;
    tick_quiet();
    const uint16_t id2 = out_request("GET /api/v1/status");
    TEST_ASSERT_NOT_EQUAL(id, id2); /* a new id for every retry */
    /* the late rest of the first answer is foreign now */
    frame_in(LINK_MSG_PANEL_ANSWER, p, (size_t)link_pack_panel_answer(&a2, p, sizeof p));
    TEST_ASSERT_FALSE(s_c.lost);
}

static void test_too_long_is_dropped(void)
{
    const link_hello_t h = our_hello();
    static char small[600];
    s_now = 1000;
    panel_link_core_init(&s_c, small, sizeof small, &h, s_now);
    tick_quiet();
    wire_in(V_HELLO_ACK_HUB);
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    memset(s_answer, 'x', 2000);
    answer_in(id, s_answer, 2000);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.too_long);
    tick_quiet();
    TEST_ASSERT_FALSE(s_c.busy);
}

static void test_a_read_without_answer_goes_again(void)
{
    connected();
    levels_in(3, 0);
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    s_now += PANEL_LINK_READ_MS - 1;
    tick_quiet();
    TEST_ASSERT_EQUAL_UINT(0, s_c.out_n);
    s_now += 1;
    tick_quiet(); /* timed out */
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.read_timeouts);
    s_now += PANEL_LINK_RETRY_MS;
    tick_quiet();
    TEST_ASSERT_NOT_EQUAL(id, out_request("GET /api/v1/status"));
}

static void test_a_refused_read_is_not_fresh(void)
{
    connected();
    levels_in(4, 0);
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    const char *busy = "{\"status\":503,\"body\":{\"ok\":false,\"error\":\"BUSY\",\"message\":\"Too many requests: slow down.\"}}";
    answer_in(id, busy, strlen(busy));
    const panel_link_result_t r = tick_result();
    TEST_ASSERT_TRUE(r.ok); /* a whole answer: panel_model refuses it */
    TEST_ASSERT_NOT_EQUAL_UINT32(4, s_c.status_change);
    s_now += PANEL_LINK_RETRY_MS;
    tick_quiet();
    out_request("GET /api/v1/status");
}

/* ---- what is read when ---- */

static void test_status_when_the_counter_moves_and_every_5_s(void)
{
    connected();
    levels_in(1, 0); /* the counter the hub had when the status above was asked: 0 then (no LEVELS yet) */
    tick_quiet();
    uint16_t id = out_request("GET /api/v1/status");
    const char *ok = "{\"status\":200,\"body\":{\"uptime_ms\":2}}";
    answer_in(id, ok, strlen(ok));
    tick_result();
    const uint32_t t0 = s_now;
    /* Same counter: nothing for 5 s, then the safety read. */
    for (s_now = t0 + 1; s_now < t0 + PANEL_LINK_STATUS_EVERY_MS; s_now += 10) {
        levels_in(1, 0);
        tick_quiet();
        TEST_ASSERT_EQUAL_UINT(0, s_c.out_n);
    }
    s_now = t0 + PANEL_LINK_STATUS_EVERY_MS;
    tick_quiet();
    id = out_request("GET /api/v1/status");
    answer_in(id, ok, strlen(ok));
    tick_result();
    /* "Different", never "greater": back to 1 after a hub restart is a change too. */
    static const uint32_t COUNTERS[] = {2, 3, 1, 0xFFFFFFFFu, 5};
    for (size_t k = 0; k < sizeof COUNTERS / sizeof COUNTERS[0]; k++) {
        s_now += PANEL_LINK_GAP_MS;
        levels_in(COUNTERS[k], 0);
        tick_quiet();
        id = out_request("GET /api/v1/status");
        answer_in(id, ok, strlen(ok));
        tick_result();
        TEST_ASSERT_EQUAL_UINT32(COUNTERS[k], s_c.status_change);
    }
    /* A hub confirmation: pending_id moves, the status follows at once. */
    s_now += PANEL_LINK_GAP_MS;
    levels_in(5, 42);
    tick_quiet();
    out_request("GET /api/v1/status");
}

static void test_the_change_during_a_read_reads_again(void)
{
    connected();
    levels_in(10, 0);
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    levels_in(11, 0); /* moved while the status was on its way */
    const char *ok = "{\"status\":200,\"body\":{\"uptime_ms\":2}}";
    answer_in(id, ok, strlen(ok));
    tick_result();
    TEST_ASSERT_EQUAL_UINT32(10, s_c.status_change);
    s_now += PANEL_LINK_GAP_MS;
    tick_quiet();
    out_request("GET /api/v1/status"); /* one read too many, never one too few */
}

static void test_info_every_30_s_and_listeners_only_when_wanted(void)
{
    connected();
    const uint32_t t0 = s_now;
    const char *ok = "{\"status\":200,\"body\":{\"uptime_ms\":2}}";
    unsigned lsn = 0, info = 0, status = 0;
    /* 40 s, a page wanting the listeners from 10 s to 20 s; the hub answers every read at once */
    for (s_now = t0; s_now < t0 + 40000; s_now += 10) {
        if (s_now - t0 >= 10000 && s_now - t0 < 20000) {
            panel_link_core_want_listeners(&s_c, s_now);
        }
        levels_in(1, 0);
        tick_quiet();
        if (s_c.out_n == 0) {
            continue;
        }
        link_panel_request_t rq;
        TEST_ASSERT_TRUE(link_unpack_panel_request(s_c.out[0].payload, s_c.out[0].len, &rq));
        if (strcmp(rq.line, "GET /api/v1/listeners?n=0") == 0) {
            lsn++;
            TEST_ASSERT_TRUE(s_now - t0 >= 10000 && s_now - t0 < 20000 + PANEL_LINK_LSN_WANTED_MS);
        } else if (strcmp(rq.line, "GET /api/v1/info") == 0) {
            info++;
        } else {
            status++;
        }
        answer_in(rq.id, ok, strlen(ok));
        tick_result();
    }
    TEST_ASSERT_TRUE(lsn >= 2 && lsn <= 3); /* every 5 s for 10 s, and up to 2 s after the page stopped asking */
    TEST_ASSERT_EQUAL_UINT(1, info);        /* 30 s after the one at connect */
    TEST_ASSERT_TRUE(status >= 8 && status <= 9);
}

/* hub_ui's slow tick asks for the listeners every second on every page (ui_ov.c's chips). At 1 s the hub built that answer
 * about once a second for a whole show (bench 2026-11-11 step f); the panel reads them every 5 s at most, and at once when a
 * page starts asking again (the screen back from dark). */
static void test_listeners_every_5_s_while_a_page_asks_every_second(void)
{
    TEST_ASSERT_TRUE(PANEL_LINK_LSN_EVERY_MS >= 5000u);
    connected();
    const uint32_t t0 = s_now;
    const char *ok = "{\"status\":200,\"body\":{\"uptime_ms\":3}}";
    unsigned lsn = 0, reads = 0, lsn_back = 0;
    uint32_t t_last = 0, t_back = 0;
    /* 60 s of a page asking every second, 20 s of none (the screen dark), then 10 s of asking again; the hub answers every
     * read at once and its change counter stays still */
    for (s_now = t0; s_now < t0 + 90000; s_now += 10) {
        const uint32_t t = s_now - t0;
        const bool asking = t < 60000 || t >= 80000;
        if (asking && t % 1000 == 0) {
            panel_link_core_want_listeners(&s_c, s_now);
        }
        levels_in(1, 0);
        tick_quiet();
        if (s_c.out_n == 0) {
            continue;
        }
        link_panel_request_t rq;
        TEST_ASSERT_TRUE(link_unpack_panel_request(s_c.out[0].payload, s_c.out[0].len, &rq));
        if (strcmp(rq.line, "GET /api/v1/listeners?n=0") == 0) {
            TEST_ASSERT_TRUE(t < 60000 + PANEL_LINK_LSN_WANTED_MS || t >= 80000); /* never while nobody asks */
            if (t < 60000 + PANEL_LINK_LSN_WANTED_MS) {
                if (lsn == 0) {
                    TEST_ASSERT_TRUE(t < 2 * PANEL_LINK_GAP_MS + 20); /* the first at once (after a status due) */
                } else {
                    TEST_ASSERT_TRUE(s_now - t_last >= PANEL_LINK_LSN_EVERY_MS); /* never closer than 5 s */
                }
                lsn++;
                t_last = s_now;
            } else {
                if (lsn_back == 0) {
                    t_back = t;
                }
                lsn_back++;
            }
        }
        if (t < 60000) {
            reads++;
        }
        answer_in(rq.id, ok, strlen(ok));
        tick_result();
    }
    TEST_ASSERT_TRUE(lsn >= 12 && lsn <= 13); /* 60 s at 5 s (it was 60 at 1 s) */
    TEST_ASSERT_TRUE(reads <= 28);            /* with a status every 5 s and the info at 30 s: about one read in 2.3 s (73 at 1 s) */
    TEST_ASSERT_TRUE(t_back >= 80000 && t_back < 80000 + 2 * PANEL_LINK_GAP_MS + 20); /* back from dark: at once */
    TEST_ASSERT_TRUE(lsn_back >= 2 && lsn_back <= 3);
}

/* ---- actions ---- */

static const char ACT[] = "POST /api/v1/action/monitor channel=3";

static void test_an_action_replaces_a_read(void)
{
    connected();
    levels_in(2, 0);
    tick_quiet();
    const uint16_t read_id = out_request("GET /api/v1/status");
    const uint32_t t = panel_link_core_action(&s_c, ACT, strlen(ACT), s_now);
    TEST_ASSERT_NOT_EQUAL_UINT32(0, t);
    tick_quiet();
    const uint16_t id = out_request(ACT);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.replaced);
    const char *read_rest = "{\"status\":200,\"body\":{}}";
    answer_in(read_id, read_rest, strlen(read_rest)); /* the hub stopped it; any late piece is foreign */
    const char *ok = "{\"status\":200,\"body\":{\"ok\":true}}";
    answer_in(id, ok, strlen(ok));
    const panel_link_result_t r = tick_result();
    TEST_ASSERT_EQUAL_INT(PANEL_LINK_ACTION, r.kind);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT32(t, r.ticket);
    TEST_ASSERT_EQUAL_STRING(ok, r.text);
    s_now += PANEL_LINK_GAP_MS;
    tick_quiet();
    out_request("GET /api/v1/status"); /* the read that gave way goes again */
}

static void test_an_action_is_never_sent_twice(void)
{
    connected();
    const uint32_t t = panel_link_core_action(&s_c, ACT, strlen(ACT), s_now);
    tick_quiet();
    out_request(ACT);
    const uint32_t tap = s_now;
    for (s_now = tap + 1; s_now < tap + PANEL_LINK_ACTION_MS; s_now++) {
        tick_quiet();
        for (unsigned i = 0; i < s_c.out_n; i++) {
            link_panel_request_t rq;
            TEST_ASSERT_TRUE(link_unpack_panel_request(s_c.out[i].payload, s_c.out[i].len, &rq));
            TEST_ASSERT_NOT_EQUAL(0, strcmp(rq.line, ACT));
        }
    }
    const panel_link_result_t r = tick_result();
    TEST_ASSERT_EQUAL_INT(PANEL_LINK_ACTION, r.kind);
    TEST_ASSERT_FALSE(r.ok);
    TEST_ASSERT_EQUAL_UINT32(t, r.ticket);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.requests[PANEL_LINK_ACTION]);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.actions_failed);
}

static void test_actions_in_turn_and_refused(void)
{
    connected();
    char line[LINK_PANEL_REQUEST_MAX + 2];
    memset(line, 'a', sizeof line);
    TEST_ASSERT_EQUAL_UINT32(0, panel_link_core_action(&s_c, line, LINK_PANEL_REQUEST_MAX + 1, s_now)); /* too long */
    uint32_t t[PANEL_LINK_ACTIONS];
    for (unsigned k = 0; k < PANEL_LINK_ACTIONS; k++) {
        t[k] = panel_link_core_action(&s_c, ACT, strlen(ACT), s_now);
        TEST_ASSERT_NOT_EQUAL_UINT32(0, t[k]);
    }
    TEST_ASSERT_EQUAL_UINT32(0, panel_link_core_action(&s_c, ACT, strlen(ACT), s_now)); /* all slots taken */
    const char *ok = "{\"status\":400,\"body\":{\"ok\":false,\"error\":\"BAD_ARG\",\"message\":\"channel: 0..15\"}}";
    for (unsigned k = 0; k < PANEL_LINK_ACTIONS; k++) {
        tick_quiet();
        const uint16_t id = out_request(ACT);
        answer_in(id, ok, strlen(ok));
        const panel_link_result_t r = tick_result();
        TEST_ASSERT_EQUAL_UINT32(t[k], r.ticket); /* in the order of the taps */
        TEST_ASSERT_TRUE(r.ok);
    }
    TEST_ASSERT_EQUAL_UINT32(2, s_c.stats.actions_refused);
}

static void test_link_down_fails_the_action_and_says_hello_again(void)
{
    connected();
    const uint32_t t = panel_link_core_action(&s_c, ACT, strlen(ACT), s_now);
    tick_quiet();
    out_request(ACT);
    panel_link_core_event(&s_c, LINK_ACT_LINK_DOWN);
    const panel_link_result_t r = tick_result();
    TEST_ASSERT_FALSE(r.ok);
    TEST_ASSERT_EQUAL_UINT32(t, r.ticket);
    tick_quiet();
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_HELLO, s_c.out[0].type);
    TEST_ASSERT_EQUAL_UINT32(0, panel_link_core_action(&s_c, ACT, strlen(ACT), s_now));
    /* back: the status at once, the info only if the hub's firmware changed */
    wire_in(V_HELLO_ACK_HUB);
    s_now += PANEL_LINK_GAP_MS;
    tick_quiet();
    const uint16_t id = out_request("GET /api/v1/status");
    const char *ok = "{\"status\":200,\"body\":{\"uptime_ms\":2}}";
    answer_in(id, ok, strlen(ok));
    tick_result();
    s_now += PANEL_LINK_GAP_MS;
    tick_quiet();
    TEST_ASSERT_EQUAL_UINT(0, s_c.out_n);
}

/* ---- the meters ---- */

static void test_levels_and_their_silence(void)
{
    connected();
    link_panel_levels_t lv;
    bool stale;
    TEST_ASSERT_FALSE(panel_link_core_levels(&s_c, s_now, &lv, &stale));
    wire_in(V_PANEL_LEVELS); /* the recorded one: 2 streams, 2 inputs */
    TEST_ASSERT_TRUE(panel_link_core_levels(&s_c, s_now, &lv, &stale));
    TEST_ASSERT_FALSE(stale);
    TEST_ASSERT_EQUAL_UINT32(0x0012D687u, lv.change);
    TEST_ASSERT_EQUAL_UINT32(7, lv.pending_id);
    TEST_ASSERT_EQUAL_UINT8(4, lv.stream_count);
    TEST_ASSERT_EQUAL_UINT8(2, lv.input_count);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_LEVEL_NONE, lv.stream[2].rms);
    TEST_ASSERT_FALSE(panel_link_core_levels(&s_c, s_now, &lv, &stale)); /* taken */
    s_now += PANEL_LINK_LEVELS_STALE_MS;
    TEST_ASSERT_TRUE(panel_link_core_levels(&s_c, s_now, &lv, &stale));
    TEST_ASSERT_TRUE(stale);
    TEST_ASSERT_FALSE(panel_link_core_levels(&s_c, s_now + 5000, &lv, &stale)); /* said once */
    /* a damaged one is counted and changes nothing */
    uint8_t p[4] = {1, 2, 3, 4};
    frame_in(LINK_MSG_PANEL_LEVELS, p, sizeof p);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.stats.levels_bad);
    TEST_ASSERT_FALSE(panel_link_core_levels(&s_c, s_now + 5000, &lv, &stale));
}

/* ---- both ends: the hub's hub_panel_core on the same simulated wire ---- */

#ifdef PANEL_LINK_WITH_HUB_PANEL

#define BAUD     921600u
#define PIPE_CAP (128 * 1024)

typedef struct {
    uint8_t b[PIPE_CAP];
    size_t head, tail;
} pipe_t;

static struct {
    uint64_t us;      /* the one clock of both boards */
    pipe_t to_panel, to_hub;
    bool cut;         /* the wire pulled: every byte lost */
    bool hub_tx;      /* the hub drives its TX pin */
    unsigned connects, releases;
    hub_panel_core_t hub;
    uint32_t change;
    char last_action[LINK_PANEL_REQUEST_MAX + 1];
    unsigned actions;
    link_rx_t prx;    /* the panel's side, as link_uart runs it */
    link_session_t sess;
    const char *status, *info, *listeners;
    size_t status_len, info_len, listeners_len;
} w;

static uint32_t w_now(void)
{
    return (uint32_t)(w.us / 1000u);
}

static void pipe_put(pipe_t *p, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        p->b[p->head++ % PIPE_CAP] = d[i];
    }
}

static size_t pipe_get(pipe_t *p, uint8_t *d, size_t cap)
{
    size_t n = 0;
    while (p->tail != p->head && n < cap) {
        d[n++] = p->b[p->tail++ % PIPE_CAP];
    }
    return n;
}

static void io_connect_tx(void *arg)
{
    w.hub_tx = true;
    w.connects++;
}
static void io_release_tx(void *arg)
{
    w.hub_tx = false;
    w.releases++;
}
static void io_rx_off(void *arg)
{
}
static void io_rx_on(void *arg)
{
}

/* The hub's UART: no TX ring, so writing takes the frame's time on the wire. */
static bool io_write(void *arg, const uint8_t *data, size_t len)
{
    TEST_ASSERT_TRUE(w.hub_tx); /* the first wire rule */
    if (!w.cut) {
        pipe_put(&w.to_panel, data, len);
    }
    w.us += (uint64_t)len * 10u * 1000000u / BAUD;
    return true;
}

static size_t io_read(void *arg, uint8_t *data, size_t cap)
{
    return pipe_get(&w.to_hub, data, cap);
}

static void io_answer(void *arg, char *line)
{
    char head[32];
    const char *body = "{\"ok\":true}";
    size_t body_len = strlen(body);
    if (strcmp(line, "GET /api/v1/status") == 0) {
        body = w.status;
        body_len = w.status_len;
        w.us += 20000; /* building it */
    } else if (strcmp(line, "GET /api/v1/info") == 0) {
        body = w.info;
        body_len = w.info_len;
    } else if (strncmp(line, "GET /api/v1/listeners", 21) == 0) {
        body = w.listeners;
        body_len = w.listeners_len;
    } else {
        snprintf(w.last_action, sizeof w.last_action, "%s", line);
        w.actions++;
        w.change++; /* a taken action moves the counter */
    }
    snprintf(head, sizeof head, "{\"status\":200,\"body\":");
    /* As console_api's sink: in chunks. */
    if (!hub_panel_core_answer_write(&w.hub, head, strlen(head))) {
        return;
    }
    for (size_t off = 0; off < body_len; off += 1000) {
        const size_t n = body_len - off < 1000 ? body_len - off : 1000;
        if (!hub_panel_core_answer_write(&w.hub, body + off, n)) {
            return;
        }
    }
    (void)hub_panel_core_answer_write(&w.hub, "}", 1);
}

static void io_levels(void *arg, link_panel_levels_t *out)
{
    hub_panel_meter_t st[2] = {{true, -20.0f, -6.0f, false, false}, {false, 0, 0, false, false}};
    hub_panel_meter_t in[2] = {{true, -30.0f, -10.0f, true, false}, {true, -120.0f, -120.0f, false, true}};
    hub_panel_levels_fill(out, st, 2, in, 2, w.change, 0);
}

static void io_hello_ack(void *arg, link_hello_ack_t *out)
{
    snprintf(out->fw_version, sizeof out->fw_version, "hub-test");
    out->git_hash = 0x12345678u;
}

static uint32_t io_now(void *arg)
{
    return w_now();
}

static bool panel_tx(void *ctx, const uint8_t *frame, size_t len)
{
    if (!w.cut) {
        pipe_put(&w.to_hub, frame, len);
    }
    return true;
}

static void panel_event(uint32_t act)
{
    act &= ~(LINK_ACT_DELIVER | LINK_ACT_PING_SENT | LINK_ACT_RETRANSMIT);
    if (act) {
        panel_link_core_event(&s_c, act);
    }
}

static void panel_rx(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    const uint32_t act = link_session_on_rx(&w.sess, hdr, payload, len, w_now());
    if (act & LINK_ACT_DELIVER) {
        panel_link_core_frame(&s_c, hdr, payload, len, w_now());
    }
    panel_event(act);
}

typedef struct {
    unsigned status, info, listeners, actions_ok, actions_failed;
    uint32_t last_ticket;
    bool status_exact;
    unsigned levels, stale; /* taken by panel_link_core_levels(), as panel_link.c's task does */
} seen_t;

/* One millisecond of both boards. */
static void step(seen_t *seen)
{
    hub_panel_core_poll(&w.hub);
    uint8_t chunk[512];
    size_t n;
    while ((n = pipe_get(&w.to_panel, chunk, sizeof chunk)) > 0) {
        link_rx_feed(&w.prx, chunk, n, panel_rx, NULL);
    }
    panel_event(link_session_tick(&w.sess, w_now()));
    for (int guard = 0; guard < 8; guard++) {
        panel_link_result_t r;
        const bool got = panel_link_core_tick(&s_c, w_now(), &r);
        for (unsigned i = 0; i < s_c.out_n; i++) {
            TEST_ASSERT_TRUE(link_session_send(&w.sess, s_c.out[i].type, s_c.out[i].payload, s_c.out[i].len) >= 0);
        }
        if (!got) {
            break;
        }
        switch (r.kind) {
            case PANEL_LINK_STATUS:
                seen->status++;
                seen->status_exact = r.len == w.status_len + 22u && memcmp(r.text + 21, w.status, w.status_len) == 0;
                break;
            case PANEL_LINK_INFO:
                seen->info++;
                break;
            case PANEL_LINK_LISTENERS:
                seen->listeners++;
                break;
            default:
                if (r.ok) {
                    seen->actions_ok++;
                } else {
                    seen->actions_failed++;
                }
                seen->last_ticket = r.ticket;
                break;
        }
    }
    link_panel_levels_t lv;
    bool stale;
    if (panel_link_core_levels(&s_c, w_now(), &lv, &stale)) {
        if (stale) {
            seen->stale++;
        } else {
            seen->levels++;
        }
    }
    w.us += 1000;
}

static void run_ms(seen_t *seen, uint32_t ms)
{
    const uint32_t end = w_now() + ms;
    while ((int32_t)(w_now() - end) < 0) {
        step(seen);
    }
}

static void test_both_ends_on_one_wire(void)
{
    static char status[ANSWER_MAX], info[8192], listeners[16384];
    memset(&w, 0, sizeof w);
    w.status_len = load("show_status.json", status, sizeof status);
    w.info_len = load("show_info.json", info, sizeof info);
    w.listeners_len = load("show_listeners.json", listeners, sizeof listeners);
    w.status = status;
    w.info = info;
    w.listeners = listeners;
    w.change = 1;
    w.us = 5000000;
    const hub_panel_io_t io = {io_connect_tx, io_release_tx, io_rx_off, io_rx_on, io_write, io_read,
                               io_answer,     io_levels,     io_hello_ack, io_now, NULL};
    hub_panel_core_init(&w.hub, &io);
    const link_hello_t h = our_hello();
    panel_link_core_init(&s_c, s_buf, sizeof s_buf, &h, w_now());
    link_rx_init(&w.prx);
    link_session_init(&w.sess, LINK_SESSION_MASTER, panel_tx, NULL, w_now());

    /* Nothing from the hub before the panel spoke; then the hello, the status (byte for byte), the info, the meters. */
    seen_t seen = {0};
    hub_panel_core_poll(&w.hub);
    TEST_ASSERT_FALSE(w.hub_tx);
    run_ms(&seen, 2000);
    TEST_ASSERT_EQUAL_UINT(1, w.connects);
    TEST_ASSERT_TRUE(s_c.hub_known);
    TEST_ASSERT_EQUAL_STRING("hub-test", s_c.hub.fw_version);
    TEST_ASSERT_EQUAL_UINT(1, seen.status);
    TEST_ASSERT_TRUE(seen.status_exact);
    TEST_ASSERT_EQUAL_UINT(1, seen.info);
    TEST_ASSERT_TRUE(s_c.stats.levels >= 15);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.levels.change);
    TEST_ASSERT_EQUAL_UINT8(2, s_c.levels.stream_count);
    TEST_ASSERT_EQUAL_UINT8(80, s_c.levels.stream[0].rms); /* -20 dBFS */
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_LEVEL_NONE, s_c.levels.stream[1].rms);
    TEST_ASSERT_EQUAL_UINT16(1, s_c.levels.input_clip);
    TEST_ASSERT_EQUAL_UINT16(2, s_c.levels.input_silent);
    TEST_ASSERT_TRUE(s_c.stats.answer_ms_max < 300); /* 13 KB at 921600 and a 20 ms build */

    /* Quiet hub: a status every 5 s only; a page wanting the listeners: one every 5 s at most. */
    seen = (seen_t){0};
    const uint32_t t0 = w_now();
    while (w_now() - t0 < 10000) {
        if (w_now() - t0 < 5000) {
            panel_link_core_want_listeners(&s_c, w_now());
        }
        step(&seen);
    }
    TEST_ASSERT_TRUE(seen.status >= 1 && seen.status <= 2);
    TEST_ASSERT_TRUE(seen.listeners >= 1 && seen.listeners <= 2); /* every 5 s while wanted, and up to 2 s after */
    TEST_ASSERT_EQUAL_UINT32(0, w.hub.stats.requests_dropped); /* under the hub's 10 a second */

    /* An action: once, answered, and the counter it moved brings a status. */
    const char *act = "POST /api/v1/action/monitor channel=3";
    const uint32_t t = panel_link_core_action(&s_c, act, strlen(act), w_now());
    seen = (seen_t){0};
    run_ms(&seen, 600);
    TEST_ASSERT_EQUAL_UINT(1, seen.actions_ok);
    TEST_ASSERT_EQUAL_UINT32(t, seen.last_ticket);
    TEST_ASSERT_EQUAL_STRING(act, w.last_action);
    TEST_ASSERT_EQUAL_UINT(1, w.actions);
    TEST_ASSERT_EQUAL_UINT(1, seen.status);

    /* The wire pulled: the action fails within its second and is not sent again; the hub lets go of its pin after 2 s,
     * the panel says hello again after 3 s. */
    w.cut = true;
    const uint32_t t2 = panel_link_core_action(&s_c, act, strlen(act), w_now());
    TEST_ASSERT_NOT_EQUAL_UINT32(0, t2);
    seen = (seen_t){0};
    run_ms(&seen, PANEL_LINK_ACTION_MS + 5);
    TEST_ASSERT_EQUAL_UINT(1, seen.actions_failed);
    run_ms(&seen, 3000);
    TEST_ASSERT_FALSE(w.hub_tx);
    TEST_ASSERT_EQUAL_UINT(1, w.releases);
    TEST_ASSERT_FALSE(s_c.hub_known);
    TEST_ASSERT_EQUAL_UINT(1, w.actions);
    TEST_ASSERT_EQUAL_UINT(1, seen.stale); /* the meters went to the floor, once */

    /* Back: the hub hears the next frame, the hello is answered, the status comes again. */
    w.cut = false;
    seen = (seen_t){0};
    run_ms(&seen, 3000);
    TEST_ASSERT_EQUAL_UINT(2, w.connects);
    TEST_ASSERT_TRUE(s_c.hub_known);
    TEST_ASSERT_EQUAL_UINT(1, seen.status);
    TEST_ASSERT_TRUE(seen.status_exact);
    TEST_ASSERT_EQUAL_UINT(1, w.actions);
}

#endif /* PANEL_LINK_WITH_HUB_PANEL */

/* ---- the meters, delayed to what the audience hears (2026-11-12) ---- */

static panel_levels_delay_t s_delay;

static link_panel_levels_t lv_marked(uint32_t mark)
{
    link_panel_levels_t lv;
    memset(&lv, 0, sizeof lv);
    lv.change = mark; /* which frame it is */
    lv.stream_count = 1;
    lv.stream[0].rms = (uint8_t)(mark & 0xFFu);
    return lv;
}

static void test_meters_wait_for_the_presentation_time(void)
{
    panel_levels_delay_reset(&s_delay);
    link_panel_levels_t out;
    /* 10 Hz from 1000 ms, T 800. */
    for (uint32_t k = 0; k < 10; k++) {
        const link_panel_levels_t lv = lv_marked(k);
        panel_levels_delay_push(&s_delay, &lv, 1000u + 100u * k);
    }
    TEST_ASSERT_FALSE(panel_levels_delay_due(&s_delay, 1799u, 800u, &out)); /* the first is due at 1800 */
    TEST_ASSERT_TRUE(panel_levels_delay_due(&s_delay, 1800u, 800u, &out));
    TEST_ASSERT_EQUAL_UINT32(0u, out.change);
    TEST_ASSERT_FALSE(panel_levels_delay_due(&s_delay, 1850u, 800u, &out)); /* nothing new until 1900 */
    TEST_ASSERT_TRUE(panel_levels_delay_due(&s_delay, 1900u, 800u, &out));
    TEST_ASSERT_EQUAL_UINT32(1u, out.change);
    /* A late look takes the newest due frame and drops the older ones: never shows the past twice. */
    TEST_ASSERT_TRUE(panel_levels_delay_due(&s_delay, 2350u, 800u, &out));
    TEST_ASSERT_EQUAL_UINT32(5u, out.change);
    TEST_ASSERT_EQUAL_UINT(4u, s_delay.count);
    TEST_ASSERT_TRUE(panel_levels_delay_due(&s_delay, 9999u, 800u, &out));
    TEST_ASSERT_EQUAL_UINT32(9u, out.change);
    TEST_ASSERT_EQUAL_UINT(0u, s_delay.count);
    TEST_ASSERT_FALSE(panel_levels_delay_due(&s_delay, 9999u, 800u, &out));
}

static void test_meters_without_a_presentation_time_show_at_once(void)
{
    panel_levels_delay_reset(&s_delay);
    link_panel_levels_t out;
    const link_panel_levels_t a = lv_marked(7), b = lv_marked(8);
    panel_levels_delay_push(&s_delay, &a, 500u);
    panel_levels_delay_push(&s_delay, &b, 600u);
    TEST_ASSERT_TRUE(panel_levels_delay_due(&s_delay, 600u, 0u, &out));
    TEST_ASSERT_EQUAL_UINT32(8u, out.change);
    TEST_ASSERT_EQUAL_UINT8(8u, out.stream[0].rms);
    TEST_ASSERT_EQUAL_UINT(0u, s_delay.count);
}

static void test_meters_delay_full_drops_the_oldest_and_wraps_the_clock(void)
{
    panel_levels_delay_reset(&s_delay);
    link_panel_levels_t out;
    const uint32_t t0 = 0xFFFFFF00u; /* the millisecond clock wraps during these frames */
    for (uint32_t k = 0; k < PANEL_LEVELS_DELAY_SLOTS + 5u; k++) {
        const link_panel_levels_t lv = lv_marked(k);
        panel_levels_delay_push(&s_delay, &lv, t0 + 100u * k);
    }
    TEST_ASSERT_EQUAL_UINT(PANEL_LEVELS_DELAY_SLOTS, s_delay.count);
    /* Frame 5 (the oldest kept) is due at t0 + 500 + 2000. */
    TEST_ASSERT_FALSE(panel_levels_delay_due(&s_delay, t0 + 2499u, 2000u, &out));
    TEST_ASSERT_TRUE(panel_levels_delay_due(&s_delay, t0 + 2500u, 2000u, &out));
    TEST_ASSERT_EQUAL_UINT32(5u, out.change);
}

void run_panel_link_tests(void)
{
    RUN_TEST(test_hello_only_until_the_hub_answers);
    RUN_TEST(test_a_foreign_version_starts_nothing);
    RUN_TEST(test_the_recorded_request_and_piece);
    RUN_TEST(test_a_whole_status_in_pieces);
    RUN_TEST(test_a_gap_drops_the_answer_and_the_read_goes_again);
    RUN_TEST(test_too_long_is_dropped);
    RUN_TEST(test_a_read_without_answer_goes_again);
    RUN_TEST(test_a_refused_read_is_not_fresh);
    RUN_TEST(test_status_when_the_counter_moves_and_every_5_s);
    RUN_TEST(test_the_change_during_a_read_reads_again);
    RUN_TEST(test_info_every_30_s_and_listeners_only_when_wanted);
    RUN_TEST(test_listeners_every_5_s_while_a_page_asks_every_second);
    RUN_TEST(test_an_action_replaces_a_read);
    RUN_TEST(test_an_action_is_never_sent_twice);
    RUN_TEST(test_actions_in_turn_and_refused);
    RUN_TEST(test_link_down_fails_the_action_and_says_hello_again);
    RUN_TEST(test_levels_and_their_silence);
    RUN_TEST(test_meters_wait_for_the_presentation_time);
    RUN_TEST(test_meters_without_a_presentation_time_show_at_once);
    RUN_TEST(test_meters_delay_full_drops_the_oldest_and_wraps_the_clock);
#ifdef PANEL_LINK_WITH_HUB_PANEL
    RUN_TEST(test_both_ends_on_one_wire);
#else
    printf("panel_link: hub_panel is not in this build (p4-link's branch not merged): the two-ends test is skipped\n");
#endif
}
