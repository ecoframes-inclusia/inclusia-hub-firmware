/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Framing tests (CRC, COBS, encoder, streaming decoder) + suite runner for link_proto. */
#include "link_proto.h"
#include "unity.h"

#include <string.h>

void run_link_msg_tests(void);
void run_link_session_tests(void);

/* ---- capture helper -------------------------------------------------------------------- */

typedef struct {
    int count;
    link_header_t hdr[8];
    uint8_t payload[8][LINK_MAX_PAYLOAD];
    size_t len[8];
} capture_t;

static void on_frame(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    capture_t *c = ctx;
    int i = c->count < 8 ? c->count : 7;
    c->hdr[i] = *hdr;
    memcpy(c->payload[i], payload, len);
    c->len[i] = len;
    c->count++;
}

/* Build an encoded frame from an arbitrary raw header (lets tests forge bad versions/lengths). */
static size_t forge(uint8_t *out, size_t cap, const uint8_t *hdr5, const uint8_t *payload, size_t len, bool bad_crc)
{
    uint8_t raw[LINK_MAX_RAW + 8];
    memcpy(raw, hdr5, 5);
    memcpy(raw + 5, payload, len);
    size_t n = 5 + len;
    uint16_t crc = link_crc16(raw, n);
    if (bad_crc) {
        crc ^= 0x0100u;
    }
    raw[n++] = (uint8_t)crc;
    raw[n++] = (uint8_t)(crc >> 8);
    size_t e = link_cobs_encode(raw, n, out, cap - 1);
    TEST_ASSERT_TRUE(e > 0);
    out[e++] = 0;
    return e;
}

static uint32_t total_errors(const link_rx_stats_t *s)
{
    return s->err_cobs + s->err_crc + s->err_overflow + s->err_short + s->err_length + s->err_version;
}

/* ---- CRC ------------------------------------------------------------------------------- */

static void test_crc16_check_value(void)
{
    const uint8_t v[] = "123456789";
    TEST_ASSERT_EQUAL_HEX16(0x29B1, link_crc16(v, 9));
    /* Incremental update gives the same result. */
    uint16_t c = link_crc16_update(0xFFFF, v, 4);
    TEST_ASSERT_EQUAL_HEX16(0x29B1, link_crc16_update(c, v + 4, 5));
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, link_crc16(v, 0));
}

/* ---- COBS ------------------------------------------------------------------------------ */

static void cobs_case(const uint8_t *in, size_t len, const uint8_t *expect, size_t expect_len)
{
    uint8_t enc[600], dec[600];
    size_t e = link_cobs_encode(in, len, enc, sizeof enc);
    TEST_ASSERT_EQUAL_size_t(expect_len, e);
    if (expect != NULL) {
        TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, enc, expect_len);
    }
    for (size_t i = 0; i < e; i++) {
        TEST_ASSERT_NOT_EQUAL_UINT8(0, enc[i]);
    }
    size_t d = 0;
    TEST_ASSERT_TRUE(link_cobs_decode(enc, e, dec, sizeof dec, &d));
    TEST_ASSERT_EQUAL_size_t(len, d);
    if (len > 0) {
        TEST_ASSERT_EQUAL_UINT8_ARRAY(in, dec, len);
    }
}

static void test_cobs_small_vectors(void)
{
    const uint8_t e0[] = {0x01};
    cobs_case(NULL, 0, e0, 1);

    const uint8_t i1[] = {0x00}, e1[] = {0x01, 0x01};
    cobs_case(i1, 1, e1, 2);

    const uint8_t i2[] = {0x00, 0x00}, e2[] = {0x01, 0x01, 0x01};
    cobs_case(i2, 2, e2, 3);

    const uint8_t i3[] = {0x11, 0x22, 0x00, 0x33}, e3[] = {0x03, 0x11, 0x22, 0x02, 0x33};
    cobs_case(i3, 4, e3, 5);

    const uint8_t i4[] = {0x11, 0x00, 0x00, 0x00}, e4[] = {0x02, 0x11, 0x01, 0x01, 0x01};
    cobs_case(i4, 4, e4, 5);
}

static void test_cobs_long_runs(void)
{
    uint8_t in[600];
    for (size_t i = 0; i < sizeof in; i++) {
        in[i] = (uint8_t)(1 + i % 255);
    }
    /* 254 non-zero bytes: one full block (0xFF) plus a final empty block. */
    cobs_case(in, 254, NULL, 256);
    /* 255 non-zero bytes: full block, then a 1-byte block. */
    cobs_case(in, 255, NULL, 257);
    /* Longer runs and a zero right at a block boundary. */
    cobs_case(in, 510, NULL, LINK_COBS_MAX(510));
    in[254] = 0;
    uint8_t enc[700];
    size_t e = link_cobs_encode(in, 300, enc, sizeof enc);
    TEST_ASSERT_TRUE(e > 0 && e <= LINK_COBS_MAX(300));
    cobs_case(in, 300, NULL, e);
}

static void test_cobs_rejects_bad_input(void)
{
    uint8_t out[16];
    size_t n;
    const uint8_t past_end[] = {0x05, 0x11, 0x22};
    TEST_ASSERT_FALSE(link_cobs_decode(past_end, sizeof past_end, out, sizeof out, &n));
    const uint8_t zero_code[] = {0x02, 0x11, 0x00};
    TEST_ASSERT_FALSE(link_cobs_decode(zero_code, sizeof zero_code, out, sizeof out, &n));
    const uint8_t fits[] = {0x04, 1, 2, 3};
    TEST_ASSERT_FALSE(link_cobs_decode(fits, sizeof fits, out, 2, &n)); /* output too small */
    uint8_t in[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    TEST_ASSERT_EQUAL_size_t(0, link_cobs_encode(in, 10, out, 10)); /* needs 11 */
}

/* ---- Encoder / decoder ----------------------------------------------------------------- */

static void test_encode_decode_roundtrip_and_empty_payload(void)
{
    uint8_t buf[LINK_MAX_ENCODED];
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);

    size_t n = link_encode(buf, sizeof buf, LINK_MSG_GET_STATUS, 7, 0, NULL, 0);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_UINT8(0, buf[n - 1]);
    link_rx_feed(&rx, buf, n, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8(LINK_PROTO_VERSION, cap.hdr[0].proto_ver);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_GET_STATUS, cap.hdr[0].type);
    TEST_ASSERT_EQUAL_UINT8(7, cap.hdr[0].seq);
    TEST_ASSERT_EQUAL_size_t(0, cap.len[0]);
    TEST_ASSERT_EQUAL_UINT32(1, rx.stats.frames_ok);
    TEST_ASSERT_EQUAL_UINT32(0, total_errors(&rx.stats));
}

static void test_max_payload_worst_cases(void)
{
    uint8_t buf[LINK_MAX_ENCODED], payload[LINK_MAX_PAYLOAD];
    const uint8_t fills[] = {0x00, 0xFF, 0x5A};
    for (size_t f = 0; f < sizeof fills; f++) {
        memset(payload, fills[f], sizeof payload);
        capture_t cap = {0};
        link_rx_t rx;
        link_rx_init(&rx);
        size_t n = link_encode(buf, sizeof buf, LINK_MSG_EVENT, 1, LINK_FLAG_ACK_REQUESTED, payload, sizeof payload);
        TEST_ASSERT_TRUE(n > 0 && n <= LINK_MAX_ENCODED);
        link_rx_feed(&rx, buf, n, on_frame, &cap);
        TEST_ASSERT_EQUAL_INT(1, cap.count);
        TEST_ASSERT_EQUAL_size_t(LINK_MAX_PAYLOAD, cap.len[0]);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, cap.payload[0], LINK_MAX_PAYLOAD);
        TEST_ASSERT_EQUAL_UINT8(LINK_FLAG_ACK_REQUESTED, cap.hdr[0].flags);
    }
    /* Too long, or buffer too small. */
    TEST_ASSERT_EQUAL_size_t(0, link_encode(buf, sizeof buf, 1, 0, 0, payload, LINK_MAX_PAYLOAD + 1));
    TEST_ASSERT_EQUAL_size_t(0, link_encode(buf, 8, 1, 0, 0, payload, 20));
}

static void test_crc_corruption_is_rejected(void)
{
    uint8_t buf[64];
    const uint8_t hdr[5] = {LINK_PROTO_VERSION, LINK_MSG_PING, 1, 0, 4};
    const uint8_t pl[4] = {1, 2, 3, 4};
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);
    size_t n = forge(buf, sizeof buf, hdr, pl, 4, true);
    link_rx_feed(&rx, buf, n, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
    TEST_ASSERT_EQUAL_UINT32(1, rx.stats.err_crc);
}

static void test_flipped_wire_byte_never_delivers(void)
{
    uint8_t good[64], bad[64];
    const uint8_t pl[6] = {9, 8, 7, 6, 5, 4};
    size_t n = link_encode(good, sizeof good, LINK_MSG_EVENT, 3, 0, pl, 6);
    for (size_t i = 0; i + 1 < n; i++) {
        memcpy(bad, good, n);
        bad[i] ^= 0x40;
        if (bad[i] == 0) {
            bad[i] = 0x01;
        }
        capture_t cap = {0};
        link_rx_t rx;
        link_rx_init(&rx);
        link_rx_feed(&rx, bad, n, on_frame, &cap);
        TEST_ASSERT_EQUAL_INT(0, cap.count);
        TEST_ASSERT_EQUAL_UINT32(1, total_errors(&rx.stats));
    }
}

static void test_garbage_before_frame_resyncs(void)
{
    uint8_t f1[64], f2[64];
    size_t n1 = link_encode(f1, sizeof f1, LINK_MSG_PING, 1, 0, (const uint8_t *)"\x01\x02\x03\x04", 4);
    size_t n2 = link_encode(f2, sizeof f2, LINK_MSG_PONG, 2, 0, (const uint8_t *)"\x01\x02\x03\x04", 4);
    const uint8_t garbage[] = {0x13, 0x37, 0xFE, 0x42};
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);

    /* Garbage glued to the first frame spoils it; the next frame is clean. */
    link_rx_feed(&rx, garbage, sizeof garbage, on_frame, &cap);
    link_rx_feed(&rx, f1, n1, on_frame, &cap);
    link_rx_feed(&rx, f2, n2, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_PONG, cap.hdr[0].type);
    TEST_ASSERT_EQUAL_UINT32(1, total_errors(&rx.stats));

    /* Garbage terminated by a delimiter (what a sender emits on startup) costs nothing. */
    const uint8_t noisy_start[] = {0x55, 0xAA, 0x00};
    cap.count = 0;
    link_rx_feed(&rx, noisy_start, sizeof noisy_start, on_frame, &cap);
    link_rx_feed(&rx, f1, n1, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_PING, cap.hdr[0].type);
}

static void test_several_frames_in_one_feed_and_padding(void)
{
    uint8_t stream[256];
    size_t pos = 0;
    stream[pos++] = 0x00; /* leading padding */
    for (uint8_t i = 0; i < 3; i++) {
        uint8_t pl[3] = {i, (uint8_t)(i + 1), 0};
        pos += link_encode(stream + pos, sizeof stream - pos, LINK_MSG_EVENT, i, 0, pl, 3);
        stream[pos++] = 0x00; /* extra delimiters are ignored */
    }
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);
    link_rx_feed(&rx, stream, pos, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(3, cap.count);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_UINT8(i, cap.hdr[i].seq);
        TEST_ASSERT_EQUAL_UINT8(i, cap.payload[i][0]);
    }
    TEST_ASSERT_EQUAL_UINT32(0, total_errors(&rx.stats));
}

static void test_byte_by_byte_feed(void)
{
    uint8_t buf[LINK_MAX_ENCODED], pl[100];
    for (size_t i = 0; i < sizeof pl; i++) {
        pl[i] = (uint8_t)(i * 7);
    }
    size_t n = link_encode(buf, sizeof buf, LINK_MSG_STATUS, 200, LINK_FLAG_RESPONSE, pl, sizeof pl);
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);
    for (size_t i = 0; i < n; i++) {
        link_rx_feed(&rx, &buf[i], 1, on_frame, &cap);
    }
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pl, cap.payload[0], sizeof pl);
}

static void test_overflow_then_recovery(void)
{
    uint8_t junk[LINK_MAX_ENCODED + 10];
    memset(junk, 0x77, sizeof junk);
    uint8_t zero = 0, f[32];
    size_t n = link_encode(f, sizeof f, LINK_MSG_PING, 9, 0, (const uint8_t *)"\x00\x00\x00\x00", 4);
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);
    link_rx_feed(&rx, junk, sizeof junk, on_frame, &cap);
    link_rx_feed(&rx, &zero, 1, on_frame, &cap);
    TEST_ASSERT_EQUAL_UINT32(1, rx.stats.err_overflow);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
    link_rx_feed(&rx, f, n, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
}

static void test_version_length_and_short_errors(void)
{
    uint8_t buf[64];
    const uint8_t pl[4] = {0};
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);

    /* Foreign version: PING dropped, HELLO delivered with its own proto_ver. */
    const uint8_t ping_v2[5] = {2, LINK_MSG_PING, 0, 0, 4};
    link_rx_feed(&rx, buf, forge(buf, sizeof buf, ping_v2, pl, 4, false), on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
    const uint8_t hello_v2[5] = {2, LINK_MSG_HELLO, 0, 0, 4};
    link_rx_feed(&rx, buf, forge(buf, sizeof buf, hello_v2, pl, 4, false), on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_FALSE(link_header_version_ok(&cap.hdr[0]));
    TEST_ASSERT_EQUAL_UINT32(2, rx.stats.err_version);
    TEST_ASSERT_EQUAL_UINT32(0, rx.stats.frames_ok);

    /* payload_len disagrees with the actual frame length. */
    const uint8_t lying[5] = {LINK_PROTO_VERSION, LINK_MSG_PING, 0, 0, 3};
    link_rx_feed(&rx, buf, forge(buf, sizeof buf, lying, pl, 4, false), on_frame, &cap);
    TEST_ASSERT_EQUAL_UINT32(1, rx.stats.err_length);

    /* Shorter than header + CRC. */
    const uint8_t tiny[] = {0x05, 1, 2, 3, 4, 0x00};
    link_rx_feed(&rx, tiny, sizeof tiny, on_frame, &cap);
    TEST_ASSERT_EQUAL_UINT32(1, rx.stats.err_short);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
}

static void test_fuzz_random_bytes(void)
{
    static uint8_t noise[4096];
    uint32_t lcg = 0xC0FFEEu;
    capture_t cap = {0};
    link_rx_t rx;
    link_rx_init(&rx);
    size_t fed = 0;
    while (fed < 200000u) {
        for (size_t i = 0; i < sizeof noise; i++) {
            lcg = lcg * 1664525u + 1013904223u;
            uint8_t b = (uint8_t)(lcg >> 24);
            noise[i] = ((lcg >> 8) & 0x1Fu) == 0 ? 0x00 : b; /* ~1/32 delimiters */
        }
        lcg = lcg * 1664525u + 1013904223u;
        size_t chunk = 1 + (lcg >> 20) % sizeof noise;
        link_rx_feed(&rx, noise, chunk, on_frame, &cap);
        fed += chunk;
    }
    /* After the noise, a delimiter and a valid frame must still get through. */
    uint8_t f[32], zero = 0;
    size_t n = link_encode(f, sizeof f, LINK_MSG_ACK, 42, 0, (const uint8_t *)"\x01\x02\x00", 3);
    int before = cap.count;
    link_rx_feed(&rx, &zero, 1, on_frame, &cap);
    link_rx_feed(&rx, f, n, on_frame, &cap);
    TEST_ASSERT_EQUAL_INT(before + 1, cap.count);
    TEST_ASSERT_EQUAL_UINT8(42, cap.hdr[cap.count > 8 ? 7 : cap.count - 1].seq);
    TEST_ASSERT_TRUE(total_errors(&rx.stats) > 0);
}

void run_link_proto_tests(void)
{
    RUN_TEST(test_crc16_check_value);
    RUN_TEST(test_cobs_small_vectors);
    RUN_TEST(test_cobs_long_runs);
    RUN_TEST(test_cobs_rejects_bad_input);
    RUN_TEST(test_encode_decode_roundtrip_and_empty_payload);
    RUN_TEST(test_max_payload_worst_cases);
    RUN_TEST(test_crc_corruption_is_rejected);
    RUN_TEST(test_flipped_wire_byte_never_delivers);
    RUN_TEST(test_garbage_before_frame_resyncs);
    RUN_TEST(test_several_frames_in_one_feed_and_padding);
    RUN_TEST(test_byte_by_byte_feed);
    RUN_TEST(test_overflow_then_recovery);
    RUN_TEST(test_version_length_and_short_errors);
    RUN_TEST(test_fuzz_random_bytes);
    run_link_msg_tests();
    run_link_session_tests();
}
