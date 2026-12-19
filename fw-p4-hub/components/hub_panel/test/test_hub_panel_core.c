/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_panel_core: the wire rules of docs/link-protocol.md "The panel link" and plan section 4, with a fake
 * UART whose every frame takes time. What they cannot show is the driver and the wire: that is T3 on the bench.
 */
#include <string.h>

#include "hub_panel_core.h"
#include "unity.h"

#define IN_MAX 65536u
#define OUT_MAX 2048u

typedef struct {
    uint8_t type;
    uint8_t flags;
    uint32_t t;
    uint16_t len;
    uint8_t payload[LINK_MAX_PAYLOAD];
} sent_t;

static hub_panel_core_t c;
static uint32_t now;
static uint32_t frame_ms; /* how long the fake UART takes per frame */
static uint8_t in[IN_MAX];
static size_t in_len, in_read;
static sent_t out[OUT_MAX];
static unsigned n_out;
static link_rx_t out_rx;
static bool write_fails;
static unsigned connects, releases, rx_offs, rx_ons, reads_while_off;
static bool tx_pin, rx_on_now;
static link_panel_levels_t next_levels;

/* What the fake control API answers, and what it does while answering. */
static const char *answer_text;
static size_t answer_len;
static size_t answer_chunk;
static uint32_t build_ms;
static char last_line[LINK_PANEL_REQUEST_MAX + 1u];
static unsigned n_answers;
static void (*during_answer)(unsigned chunk_no);

static void on_out(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    TEST_ASSERT_TRUE(n_out < OUT_MAX);
    sent_t *s = &out[n_out++];
    s->type = hdr->type;
    s->flags = hdr->flags;
    s->t = now;
    s->len = (uint16_t)len;
    memcpy(s->payload, payload, len);
}

static void io_connect(void *arg)
{
    tx_pin = true;
    connects++;
}

static uint32_t t_release_at, t_rx_on_at; /* when the last release / RX on happened */

static void io_release(void *arg)
{
    tx_pin = false;
    releases++;
    t_release_at = now;
}

static void io_rx_off(void *arg)
{
    rx_on_now = false;
    rx_offs++;
}

static void io_rx_on(void *arg)
{
    rx_on_now = true;
    rx_ons++;
    t_rx_on_at = now;
    in_read = in_len; /* the flush */
}

static bool io_write(void *arg, const uint8_t *data, size_t len)
{
    TEST_ASSERT_TRUE_MESSAGE(tx_pin, "a frame went out with the TX pin an input");
    if (write_fails) {
        return false;
    }
    now += frame_ms;
    link_rx_feed(&out_rx, data, len, on_out, NULL);
    return true;
}

static size_t io_read(void *arg, uint8_t *data, size_t cap)
{
    if (!rx_on_now) {
        reads_while_off++;
    }
    size_t n = in_len - in_read;
    if (n > cap) {
        n = cap;
    }
    memcpy(data, &in[in_read], n);
    in_read += n;
    return n;
}

static void io_answer(void *arg, char *line)
{
    n_answers++;
    strcpy(last_line, line);
    now += build_ms;
    size_t left = answer_len;
    const char *p = answer_text;
    unsigned chunk_no = 0;
    while (left > 0) {
        const size_t n = left < answer_chunk ? left : answer_chunk;
        if (during_answer != NULL) {
            during_answer(chunk_no);
        }
        chunk_no++;
        if (!hub_panel_core_answer_write(&c, p, n)) {
            return;
        }
        p += n;
        left -= n;
    }
}

static void io_levels(void *arg, link_panel_levels_t *m)
{
    *m = next_levels;
}

static void io_hello_ack(void *arg, link_hello_ack_t *m)
{
    m->chip_rev_major = 1;
    m->chip_rev_minor = 3;
    strcpy(m->fw_version, "abcd1234");
    m->git_hash = 0xabcd1234u;
}

static uint32_t io_now(void *arg)
{
    return now;
}

static void rig(void)
{
    now = 5000u;
    frame_ms = 0;
    in_len = 0;
    in_read = 0;
    n_out = 0;
    link_rx_init(&out_rx);
    write_fails = false;
    connects = releases = rx_offs = rx_ons = reads_while_off = 0;
    t_release_at = t_rx_on_at = 0;
    tx_pin = false;
    rx_on_now = true;
    memset(&next_levels, 0, sizeof next_levels);
    answer_text = "{\"status\":200,\"body\":{}}";
    answer_len = strlen(answer_text);
    answer_chunk = 100000u;
    build_ms = 0;
    n_answers = 0;
    during_answer = NULL;
    const hub_panel_io_t io = {io_connect, io_release, io_rx_off, io_rx_on,     io_write, io_read,
                               io_answer,  io_levels,  io_hello_ack, io_now, NULL};
    hub_panel_core_init(&c, &io);
}

static void arrive(const uint8_t *data, size_t len)
{
    TEST_ASSERT_TRUE(in_len + len <= IN_MAX);
    memcpy(&in[in_len], data, len);
    in_len += len;
}

static void arrive_frame_v(uint8_t type, const uint8_t *payload, size_t len)
{
    uint8_t f[LINK_MAX_ENCODED];
    const size_t n = link_encode(f, sizeof f, type, 1, 0, payload, len);
    TEST_ASSERT_TRUE(n > 0);
    arrive(f, n);
}

static void arrive_hello(void)
{
    const link_hello_t h = {LINK_PROTO_VERSION, "panel", 0x11223344u};
    uint8_t p[LINK_HELLO_SIZE];
    const int n = link_pack_hello(&h, p, sizeof p);
    arrive_frame_v(LINK_MSG_HELLO, p, (size_t)n);
}

static void arrive_ping(uint32_t t_ms)
{
    const link_ping_t m = {t_ms};
    uint8_t p[LINK_PING_SIZE];
    const int n = link_pack_ping(&m, p, sizeof p);
    arrive_frame_v(LINK_MSG_PING, p, (size_t)n);
}

static void arrive_request(uint16_t id, const char *line)
{
    link_panel_request_t r;
    r.id = id;
    r.len = (uint8_t)strlen(line);
    strcpy(r.line, line);
    uint8_t p[LINK_MAX_PAYLOAD];
    const int n = link_pack_panel_request(&r, p, sizeof p);
    TEST_ASSERT_TRUE(n > 0);
    arrive_frame_v(LINK_MSG_PANEL_REQUEST, p, (size_t)n);
}

static void poll_for(uint32_t ms)
{
    const uint32_t end = now + ms;
    while ((int32_t)(now - end) < 0) {
        hub_panel_core_poll(&c);
        now += 10u;
    }
    hub_panel_core_poll(&c);
}

/* The panel's heartbeat for ms, so the hub keeps hearing it. */
static void poll_with_pings(uint32_t ms)
{
    const uint32_t end = now + ms;
    while ((int32_t)(now - end) < 0) {
        arrive_ping(now);
        poll_for(500u);
    }
}

static unsigned count_type(uint8_t type)
{
    unsigned n = 0;
    for (unsigned i = 0; i < n_out; i++) {
        n += out[i].type == type;
    }
    return n;
}

static const sent_t *first_type(uint8_t type)
{
    for (unsigned i = 0; i < n_out; i++) {
        if (out[i].type == type) {
            return &out[i];
        }
    }
    TEST_FAIL_MESSAGE("no such frame");
    return NULL;
}

/* Joins the pieces of answer `id` in order; asserts the numbering. *last: a LAST piece came. */
static size_t join_answer(uint16_t id, char *buf, size_t cap, bool *last)
{
    size_t len = 0;
    uint16_t next = 0;
    *last = false;
    for (unsigned i = 0; i < n_out; i++) {
        if (out[i].type != LINK_MSG_PANEL_ANSWER) {
            continue;
        }
        link_panel_answer_t a;
        TEST_ASSERT_TRUE(link_unpack_panel_answer(out[i].payload, out[i].len, &a));
        if (a.id != id) {
            continue;
        }
        TEST_ASSERT_TRUE_MESSAGE(out[i].flags & LINK_FLAG_RESPONSE, "PANEL_ANSWER goes with flag RESPONSE");
        TEST_ASSERT_FALSE_MESSAGE(*last, "a piece after LAST");
        TEST_ASSERT_EQUAL_UINT16(next, a.piece);
        next++;
        TEST_ASSERT_TRUE(len + a.len <= cap);
        memcpy(&buf[len], a.data, a.len);
        len += a.len;
        *last = (a.flags & LINK_PANEL_ANSWER_LAST) != 0;
    }
    return len;
}

/* ---------------------------------------------------------------- nothing drives until the panel has spoken */

static void test_panel_never_fitted_costs_nothing(void)
{
    rig();
    poll_for(60000u);
    TEST_ASSERT_EQUAL_UINT(0, connects);
    TEST_ASSERT_FALSE(tx_pin);
    TEST_ASSERT_EQUAL_UINT(0, n_out);
    TEST_ASSERT_EQUAL_UINT32(0, c.stats.frames_dropped);
    TEST_ASSERT_EQUAL_UINT32(0, c.stats.levels);
}

static void test_noise_alone_never_drives_the_wire(void)
{
    rig();
    static const uint8_t noise[] = {0x13, 0x77, 0x00, 0x7F, 0x02, 0xAA, 0x00, 0xFF, 0xFF, 0x00};
    for (unsigned i = 0; i < 15u; i++) {
        arrive(noise, sizeof noise);
        poll_for(100u);
    }
    TEST_ASSERT_EQUAL_UINT(0, connects);
    TEST_ASSERT_FALSE(tx_pin);
    TEST_ASSERT_EQUAL_UINT(0, n_out);
}

static void test_a_damaged_frame_does_not_count_as_heard(void)
{
    rig();
    uint8_t f[LINK_MAX_ENCODED];
    const link_ping_t m = {1};
    uint8_t p[LINK_PING_SIZE];
    link_pack_ping(&m, p, sizeof p);
    const size_t n = link_encode(f, sizeof f, LINK_MSG_PING, 1, 0, p, sizeof p);
    f[3] ^= 0x40u;
    arrive(f, n);
    poll_for(50u);
    TEST_ASSERT_EQUAL_UINT(0, connects);
    TEST_ASSERT_EQUAL_UINT32(1, c.rx.stats.err_crc + c.rx.stats.err_cobs);
}

static void test_hello_connects_and_gets_a_hub_hello_ack(void)
{
    rig();
    arrive_hello();
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, connects);
    TEST_ASSERT_TRUE(tx_pin);
    const sent_t *s = first_type(LINK_MSG_HELLO_ACK);
    TEST_ASSERT_TRUE(s->flags & LINK_FLAG_RESPONSE);
    link_hello_ack_t a;
    TEST_ASSERT_TRUE(link_unpack_hello_ack(s->payload, s->len, &a));
    TEST_ASSERT_EQUAL_UINT8(LINK_ROLE_HUB, a.board_role);
    TEST_ASSERT_EQUAL_UINT8(0, a.slot_count);
    TEST_ASSERT_EQUAL_UINT8(LINK_PROTO_VERSION, a.proto_ver);
    TEST_ASSERT_EQUAL_UINT8(1, a.chip_rev_major);
    TEST_ASSERT_EQUAL_UINT8(3, a.chip_rev_minor);
    TEST_ASSERT_EQUAL_STRING("abcd1234", a.fw_version);
    TEST_ASSERT_EQUAL_HEX32(0xabcd1234u, a.git_hash);
    const uint8_t zero[6] = {0};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(zero, a.bd_addr, 6);
}

/* A raw frame with another protocol version; the receiver rules deliver only HELLO and HELLO_ACK of these. */
static void arrive_foreign(uint8_t type)
{
    uint8_t raw[LINK_HEADER_LEN + LINK_HELLO_SIZE + LINK_CRC_LEN];
    memset(raw, 0, sizeof raw);
    raw[0] = LINK_PROTO_VERSION + 1u;
    raw[1] = type;
    raw[4] = LINK_HELLO_SIZE;
    const uint16_t crc = link_crc16(raw, LINK_HEADER_LEN + LINK_HELLO_SIZE);
    raw[LINK_HEADER_LEN + LINK_HELLO_SIZE] = (uint8_t)crc;
    raw[LINK_HEADER_LEN + LINK_HELLO_SIZE + 1u] = (uint8_t)(crc >> 8);
    uint8_t f[LINK_MAX_ENCODED];
    const size_t n = link_cobs_encode(raw, sizeof raw, f, sizeof f - 1u);
    TEST_ASSERT_TRUE(n > 0);
    f[n] = 0;
    arrive(f, n + 1u);
}

static void test_foreign_version_hello_gets_an_ack_and_nothing_else(void)
{
    rig();
    arrive_foreign(LINK_MSG_HELLO);
    poll_for(500u);
    TEST_ASSERT_EQUAL_UINT(1, count_type(LINK_MSG_HELLO_ACK));
    TEST_ASSERT_EQUAL_UINT32(1, c.stats.foreign_hellos);
    TEST_ASSERT_EQUAL_UINT(0, count_type(LINK_MSG_PANEL_LEVELS));
    TEST_ASSERT_FALSE(c.session);
}

static void test_ping_gets_its_pong(void)
{
    rig();
    arrive_ping(0x01020304u);
    hub_panel_core_poll(&c);
    const sent_t *s = first_type(LINK_MSG_PONG);
    TEST_ASSERT_TRUE(s->flags & LINK_FLAG_RESPONSE);
    link_ping_t m;
    TEST_ASSERT_TRUE(link_unpack_ping(s->payload, s->len, &m));
    TEST_ASSERT_EQUAL_HEX32(0x01020304u, m.t_ms);
}

static void test_other_types_count_as_heard_and_nothing_more(void)
{
    rig();
    const uint8_t p[1] = {0};
    arrive_frame_v(LINK_MSG_START, p, sizeof p);
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, connects);
    TEST_ASSERT_EQUAL_UINT(0, count_type(LINK_MSG_ACK));
    TEST_ASSERT_EQUAL_UINT(0, count_type(LINK_MSG_PANEL_ANSWER));
}

/* ---------------------------------------------------------------- the meters */

static void test_levels_at_10_hz_only_while_the_panel_is_heard(void)
{
    rig();
    arrive_hello();
    next_levels.change = 7u;
    next_levels.stream_count = 1u;
    next_levels.stream[0].rms = 90u;
    poll_with_pings(2000u);
    const unsigned n = count_type(LINK_MSG_PANEL_LEVELS);
    TEST_ASSERT_TRUE_MESSAGE(n >= 19u && n <= 21u, "about 20 in 2 s");
    link_panel_levels_t m;
    const sent_t *s = first_type(LINK_MSG_PANEL_LEVELS);
    TEST_ASSERT_TRUE(link_unpack_panel_levels(s->payload, s->len, &m));
    TEST_ASSERT_EQUAL_UINT32(7u, m.change);
    TEST_ASSERT_EQUAL_UINT8(90u, m.stream[0].rms);
}

static void test_two_seconds_of_silence_release_the_pin_and_stop_the_meters(void)
{
    rig();
    arrive_hello();
    poll_for(1900u);
    TEST_ASSERT_TRUE(tx_pin);
    TEST_ASSERT_EQUAL_UINT(0, releases);
    poll_for(200u);
    TEST_ASSERT_FALSE(tx_pin);
    TEST_ASSERT_EQUAL_UINT(1, releases);
    const unsigned n = n_out;
    poll_for(5000u);
    TEST_ASSERT_EQUAL_UINT(n, n_out);
    TEST_ASSERT_EQUAL_UINT(1, releases);
    TEST_ASSERT_EQUAL_UINT32(0, c.stats.frames_dropped);
}

static void test_the_panel_coming_back_connects_again(void)
{
    rig();
    arrive_hello();
    poll_for(2500u);
    TEST_ASSERT_FALSE(tx_pin);
    arrive_hello();
    poll_for(300u);
    TEST_ASSERT_TRUE(tx_pin);
    TEST_ASSERT_EQUAL_UINT(2, connects);
    TEST_ASSERT_TRUE(c.session);
}

static void test_levels_fill_codes_flags_and_stream_off(void)
{
    const hub_panel_meter_t streams[3] = {
        {true, -18.3f, -6.0f, true, false},
        {false, -10.0f, -10.0f, true, true}, /* off: no meter, no lights */
        {true, -200.0f, 3.0f, false, true},
    };
    const hub_panel_meter_t inputs[1] = {{true, 0.0f, -60.0f, false, true}};
    link_panel_levels_t m;
    hub_panel_levels_fill(&m, streams, 3, inputs, 1, 42u, 9u);
    TEST_ASSERT_EQUAL_UINT32(42u, m.change);
    TEST_ASSERT_EQUAL_UINT32(9u, m.pending_id);
    TEST_ASSERT_EQUAL_UINT8(3, m.stream_count);
    TEST_ASSERT_EQUAL_UINT8(1, m.input_count);
    TEST_ASSERT_EQUAL_UINT8(link_panel_level_from_x10(-183), m.stream[0].rms);
    TEST_ASSERT_EQUAL_UINT8(link_panel_level_from_x10(-60), m.stream[0].peak);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_LEVEL_NONE, m.stream[1].rms);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_LEVEL_NONE, m.stream[1].peak);
    TEST_ASSERT_EQUAL_UINT8(0, m.stream[2].rms);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_LEVEL_MAX, m.stream[2].peak);
    TEST_ASSERT_EQUAL_HEX16(0x0001, m.stream_clip);
    TEST_ASSERT_EQUAL_HEX16(0x0004, m.stream_silent);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_LEVEL_MAX, m.input[0].rms);
    TEST_ASSERT_EQUAL_UINT8(0, m.input[0].peak);
    TEST_ASSERT_EQUAL_HEX16(0x0001, m.input_silent);
}

static void test_levels_fill_nan_and_too_many_counts(void)
{
    hub_panel_meter_t many[20];
    memset(many, 0, sizeof many);
    for (unsigned i = 0; i < 20u; i++) {
        many[i].on = true;
        many[i].rms_dbfs = 0.0f / 0.0f;
        many[i].peak_dbfs = -1.0f / 0.0f;
    }
    link_panel_levels_t m;
    hub_panel_levels_fill(&m, many, 20, many, 20, 0, 0);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_MAX_STREAMS, m.stream_count);
    TEST_ASSERT_EQUAL_UINT8(LINK_PANEL_MAX_INPUTS, m.input_count);
    TEST_ASSERT_EQUAL_UINT8(0, m.stream[0].rms);
    TEST_ASSERT_EQUAL_UINT8(0, m.stream[0].peak);
    uint8_t p[LINK_MAX_PAYLOAD];
    TEST_ASSERT_TRUE(link_pack_panel_levels(&m, p, sizeof p) > 0);
}

/* ---------------------------------------------------------------- answers */

static char big[33000];
static char joined[33000];

static void fill_big(size_t len)
{
    for (size_t i = 0; i < len; i++) {
        big[i] = (char)('a' + (i % 23u));
    }
    answer_text = big;
    answer_len = len;
}

static void expect_whole_answer(uint16_t id, size_t len)
{
    bool last = false;
    const size_t got = join_answer(id, joined, sizeof joined, &last);
    TEST_ASSERT_TRUE_MESSAGE(last, "no LAST piece");
    TEST_ASSERT_EQUAL_size_t(len, got);
    if (len > 0) {
        TEST_ASSERT_EQUAL_MEMORY(answer_text, joined, len);
    }
}

static void test_a_short_request_is_answered_with_the_line_as_sent(void)
{
    rig();
    arrive_request(77u, "GET /api/v1/info");
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/info", last_line);
    expect_whole_answer(77u, answer_len);
    TEST_ASSERT_EQUAL_UINT32(1u, c.stats.answers);
}

static void test_a_status_in_pieces_of_235_joins_exactly(void)
{
    rig();
    fill_big(31000u);
    arrive_request(1000u, "GET /api/v1/status");
    hub_panel_core_poll(&c);
    expect_whole_answer(1000u, 31000u);
    /* 132 pieces, as link-protocol.md's table: 31000 / 235 rounded up. */
    TEST_ASSERT_EQUAL_UINT(132u, count_type(LINK_MSG_PANEL_ANSWER));
}

static void test_exact_multiple_of_a_piece_has_no_empty_last(void)
{
    rig();
    fill_big(235u * 2u);
    arrive_request(5u, "GET /x");
    hub_panel_core_poll(&c);
    expect_whole_answer(5u, 235u * 2u);
    TEST_ASSERT_EQUAL_UINT(2u, count_type(LINK_MSG_PANEL_ANSWER));
}

static void test_an_answer_written_in_small_chunks_cuts_the_same(void)
{
    rig();
    fill_big(1000u);
    answer_chunk = 7u;
    arrive_request(6u, "GET /log");
    hub_panel_core_poll(&c);
    expect_whole_answer(6u, 1000u);
    TEST_ASSERT_EQUAL_UINT(5u, count_type(LINK_MSG_PANEL_ANSWER));
}

static void test_an_empty_answer_is_one_empty_last_piece(void)
{
    rig();
    answer_len = 0;
    arrive_request(8u, "GET /x");
    hub_panel_core_poll(&c);
    expect_whole_answer(8u, 0);
    TEST_ASSERT_EQUAL_UINT(1u, count_type(LINK_MSG_PANEL_ANSWER));
}

static void test_meters_go_between_the_frames_of_a_large_answer(void)
{
    rig();
    arrive_hello();
    hub_panel_core_poll(&c);
    n_out = 0;
    frame_ms = 3u; /* a full frame at 921600 */
    fill_big(31000u);
    arrive_request(9u, "GET /api/v1/status");
    hub_panel_core_poll(&c);
    expect_whole_answer(9u, 31000u);
    uint32_t last_t = 0;
    unsigned n = 0;
    for (unsigned i = 0; i < n_out; i++) {
        if (out[i].type == LINK_MSG_PANEL_LEVELS) {
            if (n > 0) {
                TEST_ASSERT_TRUE_MESSAGE(out[i].t - last_t <= LINK_PANEL_LEVELS_MS + 2u * frame_ms,
                                         "meters waited for more than one frame");
            }
            last_t = out[i].t;
            n++;
        }
    }
    TEST_ASSERT_TRUE(n >= 3u);
}

static void test_a_slow_build_is_counted_and_the_meters_go_on_after_it(void)
{
    rig();
    arrive_hello();
    hub_panel_core_poll(&c);
    build_ms = 250u;
    arrive_request(10u, "GET /api/v1/status");
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT32(250u, c.stats.build_ms_max);
    /* Late by more than a period: the next is a full period later, not a catch-up burst. */
    TEST_ASSERT_TRUE(c.stats.levels_late_ms_max >= 100u);
    const unsigned n = count_type(LINK_MSG_PANEL_LEVELS);
    poll_for(50u);
    TEST_ASSERT_EQUAL_UINT(n, count_type(LINK_MSG_PANEL_LEVELS));
}

static bool replaced_once;

static void new_request_mid_answer(unsigned chunk_no)
{
    if (chunk_no == 20u && !replaced_once) {
        replaced_once = true;
        arrive_request(200u, "GET /api/v1/info");
    }
}

static void test_a_request_mid_answer_replaces_it(void)
{
    rig();
    fill_big(10000u);
    answer_chunk = 100u;
    replaced_once = false;
    during_answer = new_request_mid_answer;
    arrive_request(100u, "GET /api/v1/status");
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(2u, n_answers);
    TEST_ASSERT_EQUAL_UINT32(1u, c.stats.replaced);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/info", last_line);
    bool last = true;
    (void)join_answer(100u, joined, sizeof joined, &last);
    TEST_ASSERT_FALSE_MESSAGE(last, "the replaced answer must have no LAST");
    /* Whole for the new id: the fake answers the same text for both. */
    expect_whole_answer(200u, 10000u);
}

static void test_a_waiting_request_is_replaced_by_a_newer_one(void)
{
    rig();
    arrive_request(1u, "GET /one");
    arrive_request(2u, "GET /two");
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1u, n_answers);
    TEST_ASSERT_EQUAL_STRING("GET /two", last_line);
    TEST_ASSERT_EQUAL_UINT(0, count_type(LINK_MSG_ACK));
}

static void ping_mid_answer(unsigned chunk_no)
{
    if (chunk_no % 20u == 5u) { /* 2000 bytes apart: under a second at this test's frame time */
        arrive_ping(chunk_no);
    }
}

static void test_a_long_answer_keeps_answering_pings_and_keeps_the_pin(void)
{
    rig();
    frame_ms = 100u; /* slow enough that this answer outlasts the silence limit */
    fill_big(30000u);
    answer_chunk = 100u;
    during_answer = ping_mid_answer;
    arrive_request(3u, "GET /api/v1/log");
    hub_panel_core_poll(&c);
    expect_whole_answer(3u, 30000u);
    TEST_ASSERT_EQUAL_UINT(0, releases);
    TEST_ASSERT_TRUE(count_type(LINK_MSG_PONG) >= 3u);
}

static void test_silence_mid_answer_stops_it(void)
{
    rig();
    frame_ms = 100u;
    fill_big(30000u);
    answer_chunk = 100u;
    arrive_request(4u, "GET /api/v1/log");
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, releases);
    TEST_ASSERT_FALSE(tx_pin);
    bool last = true;
    const size_t got = join_answer(4u, joined, sizeof joined, &last);
    TEST_ASSERT_FALSE(last);
    TEST_ASSERT_TRUE(got < 30000u);
    TEST_ASSERT_EQUAL_UINT32(0, c.stats.answers);
}

static void test_a_full_send_buffer_drops_the_frame_and_never_stops_the_task(void)
{
    rig();
    arrive_hello();
    hub_panel_core_poll(&c);
    write_fails = true;
    fill_big(5000u);
    arrive_request(11u, "GET /api/v1/status");
    hub_panel_core_poll(&c);
    TEST_ASSERT_TRUE(c.stats.frames_dropped >= 1u);
    TEST_ASSERT_EQUAL_UINT32(0, c.stats.answers);
    poll_for(100u);
    write_fails = false;
    /* The next request goes through as if nothing happened. */
    answer_text = "{}";
    answer_len = 2u;
    arrive_request(12u, "GET /x");
    hub_panel_core_poll(&c);
    expect_whole_answer(12u, 2u);
}

static void test_a_dropped_meter_frame_costs_only_that_frame(void)
{
    rig();
    arrive_hello();
    hub_panel_core_poll(&c);
    write_fails = true;
    poll_for(350u);
    write_fails = false;
    const uint32_t dropped = c.stats.frames_dropped;
    TEST_ASSERT_TRUE(dropped >= 3u);
    arrive_ping(1);
    poll_for(300u);
    TEST_ASSERT_EQUAL_UINT32(dropped, c.stats.frames_dropped);
    TEST_ASSERT_TRUE(c.stats.levels >= 2u);
}

/* ---------------------------------------------------------------- the ceiling */

static void test_too_many_bad_frames_turn_rx_off_for_a_second(void)
{
    rig();
    static const uint8_t bad[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x00};
    for (unsigned i = 0; i < 22u; i++) {
        arrive(bad, sizeof bad);
    }
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, rx_offs);
    TEST_ASSERT_FALSE(rx_on_now);
    TEST_ASSERT_EQUAL_UINT32(1, c.stats.rx_offs);
    poll_for(900u);
    TEST_ASSERT_EQUAL_UINT(0, reads_while_off);
    TEST_ASSERT_EQUAL_UINT(0, rx_ons);
    poll_for(200u);
    TEST_ASSERT_EQUAL_UINT(1, rx_ons);
    TEST_ASSERT_TRUE(rx_on_now);
    /* And it goes on: a good frame is heard again. */
    arrive_hello();
    hub_panel_core_poll(&c);
    TEST_ASSERT_TRUE(tx_pin);
}

static void test_twenty_bad_frames_a_second_are_within_the_limit(void)
{
    rig();
    static const uint8_t bad[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x00};
    for (unsigned s = 0; s < 3u; s++) {
        for (unsigned i = 0; i < 20u; i++) {
            arrive(bad, sizeof bad);
        }
        poll_for(1000u);
    }
    TEST_ASSERT_EQUAL_UINT(0, rx_offs);
}

static void test_a_line_of_zero_bytes_is_stopped_by_the_byte_limit(void)
{
    rig();
    static uint8_t zeros[5000];
    arrive(zeros, sizeof zeros);
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, rx_offs);
    TEST_ASSERT_EQUAL_UINT32(0, c.rx.stats.err_cobs + c.rx.stats.err_crc + c.rx.stats.err_short);
}

static void test_noise_mid_frame_does_not_spoil_the_first_frame_after_rx_on(void)
{
    rig();
    static uint8_t junk[5000];
    memset(junk, 0x55, sizeof junk); /* no delimiter at all */
    arrive(junk, sizeof junk);
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, rx_offs);
    poll_for(1100u);
    arrive_ping(5);
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, count_type(LINK_MSG_PONG));
}

static void test_a_flood_of_requests_is_limited(void)
{
    rig();
    for (unsigned i = 0; i < 40u; i++) {
        arrive_request((uint16_t)i, "GET /f");
        hub_panel_core_poll(&c);
    }
    TEST_ASSERT_EQUAL_UINT(HUB_PANEL_REQUESTS_PER_S, n_answers);
    TEST_ASSERT_EQUAL_UINT32(30u, c.stats.requests_dropped);
    now += 1100u;
    hub_panel_core_poll(&c);
    arrive_request(99u, "GET /again");
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_STRING("GET /again", last_line);
}

static void test_a_request_that_is_not_valid_is_dropped(void)
{
    rig();
    const uint8_t empty[2] = {1, 0}; /* an id and no line */
    arrive_frame_v(LINK_MSG_PANEL_REQUEST, empty, sizeof empty);
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(0, n_answers);
    TEST_ASSERT_EQUAL_UINT32(1u, c.stats.requests_dropped);
}

/* ---------------------------------------------------------------- sleeping instead of polling (fwrefactor Q4) */

#define WAIT_CAP 1000u /* hub_panel.c's IDLE_WAIT_MAX_MS */

static unsigned n_polls;

/* As the task: poll, then sleep for the core's wait (at least 1 ms). Bytes that arrive() queued before the call are
 * read by its first poll, as the UART's event wakes the task for them. Stops at exactly now + ms, as poll_for(). */
static void poll_sleeping_for(uint32_t ms)
{
    const uint32_t end = now + ms;
    while ((int32_t)(now - end) < 0) {
        hub_panel_core_poll(&c);
        n_polls++;
        uint32_t w = hub_panel_core_wait_ms(&c, now, WAIT_CAP);
        if (w < 1u) {
            w = 1u;
        }
        if ((int32_t)(now + w - end) > 0) {
            w = end - now;
        }
        now += w;
    }
    hub_panel_core_poll(&c);
    n_polls++;
}

typedef void (*poller_t)(uint32_t ms);

static sent_t ref[OUT_MAX];
static unsigned n_ref;

static void keep_as_reference(void)
{
    memcpy(ref, out, n_out * sizeof out[0]);
    n_ref = n_out;
}

/* The same frames in the same order, byte for byte (their times may differ by less than a poll). */
static void expect_same_frames_as_reference(void)
{
    TEST_ASSERT_EQUAL_UINT(n_ref, n_out);
    for (unsigned i = 0; i < n_out; i++) {
        TEST_ASSERT_EQUAL_UINT8(ref[i].type, out[i].type);
        TEST_ASSERT_EQUAL_UINT8(ref[i].flags, out[i].flags);
        TEST_ASSERT_EQUAL_UINT16(ref[i].len, out[i].len);
        TEST_ASSERT_EQUAL_MEMORY(ref[i].payload, out[i].payload, out[i].len);
    }
}

static void scenario_hello_and_pings(poller_t p)
{
    rig();
    next_levels.change = 7u;
    next_levels.stream_count = 1u;
    next_levels.stream[0].rms = 90u;
    arrive_hello();
    for (unsigned i = 0; i < 4u; i++) {
        arrive_ping(now);
        p(500u);
    }
}

static void scenario_status_request(poller_t p)
{
    rig();
    arrive_hello();
    p(250u);
    fill_big(5000u);
    arrive_request(41u, "GET /api/v1/status");
    p(300u);
}

static void scenario_silence(poller_t p)
{
    rig();
    arrive_hello();
    p(2500u);
}

static void scenario_flood(poller_t p)
{
    rig();
    static const uint8_t bad[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x00};
    for (unsigned i = 0; i < 22u; i++) {
        arrive(bad, sizeof bad);
    }
    p(1500u);
    arrive_hello();
    p(50u);
}

static void test_wait_is_the_cap_with_no_panel(void)
{
    rig();
    TEST_ASSERT_EQUAL_UINT32(WAIT_CAP, hub_panel_core_wait_ms(&c, now, WAIT_CAP));
    hub_panel_core_poll(&c);
    now += 1000u;
    hub_panel_core_poll(&c); /* a new flood window starts here */
    TEST_ASSERT_EQUAL_UINT32(WAIT_CAP, hub_panel_core_wait_ms(&c, now, WAIT_CAP));
    now += 400u;
    TEST_ASSERT_EQUAL_UINT32(600u, hub_panel_core_wait_ms(&c, now, WAIT_CAP)); /* the window's end */
}

static void test_wait_in_a_session_is_the_next_levels(void)
{
    rig();
    arrive_hello();
    hub_panel_core_poll(&c); /* HELLO_ACK and the first LEVELS at 5000 */
    now += 30u;
    const uint32_t w = hub_panel_core_wait_ms(&c, now, WAIT_CAP);
    TEST_ASSERT_EQUAL_UINT32(70u, w);
    const unsigned before = count_type(LINK_MSG_PANEL_LEVELS);
    now += w;
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(before + 1u, count_type(LINK_MSG_PANEL_LEVELS));
}

static void test_wait_after_a_flood_ends_at_rx_on(void)
{
    rig();
    static const uint8_t bad[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x00};
    for (unsigned i = 0; i < 22u; i++) {
        arrive(bad, sizeof bad);
    }
    hub_panel_core_poll(&c);
    TEST_ASSERT_TRUE(c.rx_is_off);
    now += 300u;
    const uint32_t w = hub_panel_core_wait_ms(&c, now, WAIT_CAP);
    TEST_ASSERT_EQUAL_UINT32(LINK_PANEL_RX_OFF_MS - 300u, w);
    now += w;
    hub_panel_core_poll(&c);
    TEST_ASSERT_EQUAL_UINT(1, rx_ons);
}

static void test_wait_never_passes_the_silence_release(void)
{
    rig();
    arrive_foreign(LINK_MSG_HELLO); /* TX on, no session: no LEVELS to wake for */
    hub_panel_core_poll(&c);
    TEST_ASSERT_TRUE(tx_pin);
    TEST_ASSERT_FALSE(c.session);
    now += 1500u;
    hub_panel_core_poll(&c); /* the flood window restarts at 6500 */
    TEST_ASSERT_EQUAL_UINT32(LINK_PANEL_SILENCE_MS - 1500u, hub_panel_core_wait_ms(&c, now, 5000u));
}

static void test_wait_is_zero_when_a_request_waits(void)
{
    rig();
    c.has_waiting = true;
    c.session = true;
    c.tx_on = true;
    c.t_heard = now;
    c.t_levels = now + 50u;
    TEST_ASSERT_EQUAL_UINT32(0u, hub_panel_core_wait_ms(&c, now, WAIT_CAP));
}

static void test_wait_across_the_clock_wrap(void)
{
    rig();
    now = 0xFFFFFFF0u;
    c.session = true;
    c.tx_on = true;
    c.t_heard = now;
    c.t_window = now;
    c.t_levels = now + 50u; /* past the wrap */
    TEST_ASSERT_EQUAL_UINT32(50u, hub_panel_core_wait_ms(&c, now, WAIT_CAP));
}

static void test_sleeping_sends_the_same_frames_as_the_10ms_poll(void)
{
    static const poller_t polled = poll_for;
    static const poller_t sleeping = poll_sleeping_for;
    void (*const scenarios[])(poller_t) = {scenario_hello_and_pings, scenario_status_request, scenario_silence,
                                           scenario_flood};
    for (unsigned i = 0; i < sizeof scenarios / sizeof scenarios[0]; i++) {
        scenarios[i](polled);
        keep_as_reference();
        const unsigned releases_ref = releases, rx_ons_ref = rx_ons, answers_ref = n_answers;
        const uint32_t t_release_ref = t_release_at, t_rx_on_ref = t_rx_on_at;
        scenarios[i](sleeping);
        expect_same_frames_as_reference();
        TEST_ASSERT_EQUAL_UINT(releases_ref, releases);
        TEST_ASSERT_EQUAL_UINT(rx_ons_ref, rx_ons);
        TEST_ASSERT_EQUAL_UINT(answers_ref, n_answers);
        TEST_ASSERT_EQUAL_UINT32(t_release_ref, t_release_at); /* to the millisecond */
        TEST_ASSERT_EQUAL_UINT32(t_rx_on_ref, t_rx_on_at);
    }
    /* The status answer arrived whole, and the silence release happened, in the sleeping runs too. */
    scenario_status_request(sleeping);
    expect_whole_answer(41u, 5000u);
    scenario_silence(sleeping);
    TEST_ASSERT_EQUAL_UINT(1, releases);
}

static void test_sleeping_wakes_about_once_a_second_with_no_panel(void)
{
    rig();
    n_polls = 0;
    poll_sleeping_for(60000u);
    TEST_ASSERT_TRUE_MESSAGE(n_polls <= 2u * 60u, "at most 2 wakes a second with no panel");
    TEST_ASSERT_EQUAL_UINT(0, n_out);
    TEST_ASSERT_EQUAL_UINT(0, connects);
}

static void test_sleeping_wakes_at_most_15_times_a_second_in_a_session(void)
{
    rig();
    arrive_hello();
    n_polls = 0;
    for (unsigned i = 0; i < 20u; i++) { /* 10 s, a ping every 500 ms */
        arrive_ping(now);
        poll_sleeping_for(500u);
    }
    TEST_ASSERT_TRUE_MESSAGE(n_polls <= 15u * 10u, "at most 15 wakes a second in a session");
    const unsigned n = count_type(LINK_MSG_PANEL_LEVELS);
    TEST_ASSERT_TRUE_MESSAGE(n >= 99u && n <= 101u, "LEVELS at 10 Hz");
    TEST_ASSERT_EQUAL_UINT32(0u, c.stats.levels_late_ms_max);
}

void run_hub_panel_core_tests(void)
{
    RUN_TEST(test_panel_never_fitted_costs_nothing);
    RUN_TEST(test_noise_alone_never_drives_the_wire);
    RUN_TEST(test_a_damaged_frame_does_not_count_as_heard);
    RUN_TEST(test_hello_connects_and_gets_a_hub_hello_ack);
    RUN_TEST(test_foreign_version_hello_gets_an_ack_and_nothing_else);
    RUN_TEST(test_ping_gets_its_pong);
    RUN_TEST(test_other_types_count_as_heard_and_nothing_more);
    RUN_TEST(test_levels_at_10_hz_only_while_the_panel_is_heard);
    RUN_TEST(test_two_seconds_of_silence_release_the_pin_and_stop_the_meters);
    RUN_TEST(test_the_panel_coming_back_connects_again);
    RUN_TEST(test_levels_fill_codes_flags_and_stream_off);
    RUN_TEST(test_levels_fill_nan_and_too_many_counts);
    RUN_TEST(test_a_short_request_is_answered_with_the_line_as_sent);
    RUN_TEST(test_a_status_in_pieces_of_235_joins_exactly);
    RUN_TEST(test_exact_multiple_of_a_piece_has_no_empty_last);
    RUN_TEST(test_an_answer_written_in_small_chunks_cuts_the_same);
    RUN_TEST(test_an_empty_answer_is_one_empty_last_piece);
    RUN_TEST(test_meters_go_between_the_frames_of_a_large_answer);
    RUN_TEST(test_a_slow_build_is_counted_and_the_meters_go_on_after_it);
    RUN_TEST(test_a_request_mid_answer_replaces_it);
    RUN_TEST(test_a_waiting_request_is_replaced_by_a_newer_one);
    RUN_TEST(test_a_long_answer_keeps_answering_pings_and_keeps_the_pin);
    RUN_TEST(test_silence_mid_answer_stops_it);
    RUN_TEST(test_a_full_send_buffer_drops_the_frame_and_never_stops_the_task);
    RUN_TEST(test_a_dropped_meter_frame_costs_only_that_frame);
    RUN_TEST(test_too_many_bad_frames_turn_rx_off_for_a_second);
    RUN_TEST(test_twenty_bad_frames_a_second_are_within_the_limit);
    RUN_TEST(test_a_line_of_zero_bytes_is_stopped_by_the_byte_limit);
    RUN_TEST(test_noise_mid_frame_does_not_spoil_the_first_frame_after_rx_on);
    RUN_TEST(test_a_flood_of_requests_is_limited);
    RUN_TEST(test_a_request_that_is_not_valid_is_dropped);
    RUN_TEST(test_wait_is_the_cap_with_no_panel);
    RUN_TEST(test_wait_in_a_session_is_the_next_levels);
    RUN_TEST(test_wait_after_a_flood_ends_at_rx_on);
    RUN_TEST(test_wait_never_passes_the_silence_release);
    RUN_TEST(test_wait_is_zero_when_a_request_waits);
    RUN_TEST(test_wait_across_the_clock_wrap);
    RUN_TEST(test_sleeping_sends_the_same_frames_as_the_10ms_poll);
    RUN_TEST(test_sleeping_wakes_about_once_a_second_with_no_panel);
    RUN_TEST(test_sleeping_wakes_at_most_15_times_a_second_in_a_session);
}
