/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* link_session tests: heartbeat, link up/down, acknowledged requests, retries. */
#include "link_session.h"
#include "unity.h"

#include <string.h>

void run_link_session_tests(void);

/* ---- fake UART: decodes everything the session transmits ------------------------------- */

typedef struct {
    link_rx_t rx;
    int count;
    link_header_t hdr[64];
    uint8_t payload[64][16];
    size_t len[64];
    bool fail;
} wire_t;

static void on_wire_frame(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    wire_t *w = ctx;
    if (w->count < 64) {
        w->hdr[w->count] = *hdr;
        memcpy(w->payload[w->count], payload, len < 16 ? len : 16);
        w->len[w->count] = len;
    }
    w->count++;
}

static bool fake_tx(void *ctx, const uint8_t *frame, size_t len)
{
    wire_t *w = ctx;
    if (w->fail) {
        return false;
    }
    link_rx_feed(&w->rx, frame, len, on_wire_frame, w);
    return true;
}

static wire_t wire;
static link_session_t sess;

static void reset(link_session_role_t role, uint32_t now)
{
    memset(&wire, 0, sizeof wire);
    link_rx_init(&wire.rx);
    link_session_init(&sess, role, fake_tx, &wire, now);
}

static int count_type(uint8_t type)
{
    int n = 0;
    for (int i = 0; i < wire.count && i < 64; i++) {
        n += wire.hdr[i].type == type;
    }
    return n;
}

static uint32_t rx_msg(uint8_t type, uint8_t seq, uint8_t flags, const uint8_t *payload, size_t len, uint32_t now)
{
    link_header_t h = {.proto_ver = LINK_PROTO_VERSION, .type = type, .seq = seq, .flags = flags,
                       .payload_len = (uint8_t)len};
    return link_session_on_rx(&sess, &h, payload, len, now);
}

/* ---- tests ----------------------------------------------------------------------------- */

static void test_master_heartbeat_cadence(void)
{
    reset(LINK_SESSION_MASTER, 0);
    TEST_ASSERT_TRUE(link_session_tick(&sess, 0) & LINK_ACT_PING_SENT);
    TEST_ASSERT_FALSE(link_session_tick(&sess, 999) & LINK_ACT_PING_SENT);
    TEST_ASSERT_TRUE(link_session_tick(&sess, 1000) & LINK_ACT_PING_SENT);
    for (uint32_t t = 1100; t <= 10000; t += 100) {
        link_session_tick(&sess, t);
    }
    TEST_ASSERT_EQUAL_INT(11, count_type(LINK_MSG_PING)); /* t = 0, 1000, ..., 10000 */
    /* Seq numbers increase by one per frame. */
    TEST_ASSERT_EQUAL_UINT8(0, wire.hdr[0].seq);
    TEST_ASSERT_EQUAL_UINT8(1, wire.hdr[1].seq);
}

static void test_slave_never_pings_but_answers(void)
{
    reset(LINK_SESSION_SLAVE, 0);
    for (uint32_t t = 0; t <= 5000; t += 100) {
        link_session_tick(&sess, t);
    }
    TEST_ASSERT_EQUAL_INT(0, wire.count);

    const uint8_t t_ms[4] = {0xD2, 0x04, 0x00, 0x00}; /* 1234 */
    uint32_t act = rx_msg(LINK_MSG_PING, 5, 0, t_ms, 4, 6000);
    TEST_ASSERT_TRUE(act & LINK_ACT_LINK_UP);
    TEST_ASSERT_FALSE(act & LINK_ACT_DELIVER);
    TEST_ASSERT_EQUAL_INT(1, wire.count);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_PONG, wire.hdr[0].type);
    TEST_ASSERT_EQUAL_UINT8(LINK_FLAG_RESPONSE, wire.hdr[0].flags);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(t_ms, wire.payload[0], 4);
}

static void test_link_up_down_up(void)
{
    reset(LINK_SESSION_MASTER, 0);
    TEST_ASSERT_FALSE(link_session_is_up(&sess));
    TEST_ASSERT_TRUE(rx_msg(LINK_MSG_PONG, 0, LINK_FLAG_RESPONSE, (const uint8_t *)"\0\0\0\0", 4, 100) &
                     LINK_ACT_LINK_UP);
    TEST_ASSERT_TRUE(link_session_is_up(&sess));
    TEST_ASSERT_FALSE(rx_msg(LINK_MSG_PONG, 1, 0, (const uint8_t *)"\0\0\0\0", 4, 200) & LINK_ACT_LINK_UP);

    TEST_ASSERT_FALSE(link_session_tick(&sess, 3199) & LINK_ACT_LINK_DOWN);
    TEST_ASSERT_TRUE(link_session_tick(&sess, 3200) & LINK_ACT_LINK_DOWN);
    TEST_ASSERT_FALSE(link_session_is_up(&sess));
    TEST_ASSERT_EQUAL_UINT32(1, sess.link_downs);
    /* DOWN is reported once. */
    TEST_ASSERT_FALSE(link_session_tick(&sess, 9000) & LINK_ACT_LINK_DOWN);

    TEST_ASSERT_TRUE(rx_msg(LINK_MSG_STATUS, 9, 0, NULL, 0, 9500) & (LINK_ACT_LINK_UP | LINK_ACT_DELIVER));
    TEST_ASSERT_TRUE(link_session_is_up(&sess));
}

static void test_reliable_retries_then_fails(void)
{
    reset(LINK_SESSION_SLAVE, 0); /* slave: no pings to muddle the frame count */
    const uint8_t pl[1] = {0x03};
    int seq = link_session_send_reliable(&sess, LINK_MSG_START, pl, 1, 0);
    TEST_ASSERT_TRUE(seq >= 0);
    TEST_ASSERT_TRUE(link_session_busy(&sess));
    TEST_ASSERT_EQUAL_UINT8(LINK_FLAG_ACK_REQUESTED, wire.hdr[0].flags);
    TEST_ASSERT_EQUAL_INT(-1, link_session_send_reliable(&sess, LINK_MSG_STOP, pl, 1, 10));

    TEST_ASSERT_EQUAL_UINT32(0, link_session_tick(&sess, 199));
    TEST_ASSERT_TRUE(link_session_tick(&sess, 200) & LINK_ACT_RETRANSMIT);
    TEST_ASSERT_TRUE(link_session_tick(&sess, 400) & LINK_ACT_RETRANSMIT);
    TEST_ASSERT_TRUE(link_session_tick(&sess, 600) & LINK_ACT_RETRANSMIT);
    TEST_ASSERT_TRUE(link_session_tick(&sess, 800) & LINK_ACT_ACK_FAILED);
    TEST_ASSERT_FALSE(link_session_busy(&sess));
    TEST_ASSERT_EQUAL_UINT32(3, sess.retransmits);
    TEST_ASSERT_EQUAL_UINT32(1, sess.ack_failures);

    /* 1 original + 3 retries, all with the same seq. */
    TEST_ASSERT_EQUAL_INT(4, wire.count);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_UINT8(LINK_MSG_START, wire.hdr[i].type);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)seq, wire.hdr[i].seq);
    }
    TEST_ASSERT_EQUAL_UINT32(0, link_session_tick(&sess, 2000));
    TEST_ASSERT_TRUE(link_session_send_reliable(&sess, LINK_MSG_STOP, pl, 1, 2000) >= 0);
}

static void test_reliable_acknowledged(void)
{
    reset(LINK_SESSION_SLAVE, 0);
    const uint8_t pl[1] = {0x01};
    int seq = link_session_send_reliable(&sess, LINK_MSG_SET_MODE, pl, 1, 0);
    TEST_ASSERT_TRUE(seq >= 0);

    /* An ACK for another seq does not complete the request. */
    uint8_t ack[3] = {(uint8_t)(seq + 1), LINK_MSG_SET_MODE, LINK_ACK_OK};
    TEST_ASSERT_FALSE(rx_msg(LINK_MSG_ACK, 0, LINK_FLAG_RESPONSE, ack, 3, 50) & LINK_ACT_ACK_DONE);
    TEST_ASSERT_TRUE(link_session_busy(&sess));

    ack[0] = (uint8_t)seq;
    ack[2] = LINK_ACK_LOCKED;
    uint32_t act = rx_msg(LINK_MSG_ACK, 1, LINK_FLAG_RESPONSE, ack, 3, 60);
    TEST_ASSERT_TRUE(act & LINK_ACT_ACK_DONE);
    TEST_ASSERT_FALSE(act & LINK_ACT_DELIVER);
    TEST_ASSERT_FALSE(link_session_busy(&sess));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_LOCKED, sess.last_ack_result);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_SET_MODE, sess.last_ack_type);
    /* No retransmission after the ACK. */
    TEST_ASSERT_EQUAL_UINT32(0, link_session_tick(&sess, 500) & LINK_ACT_RETRANSMIT);
}

static void test_send_ack_reply(void)
{
    reset(LINK_SESSION_SLAVE, 0);
    link_header_t req = {.proto_ver = LINK_PROTO_VERSION, .type = LINK_MSG_SET_BROADCAST, .seq = 42,
                         .flags = LINK_FLAG_ACK_REQUESTED};
    TEST_ASSERT_TRUE(link_session_send_ack(&sess, &req, LINK_ACK_BAD_ARGS) >= 0);
    TEST_ASSERT_EQUAL_INT(1, wire.count);
    TEST_ASSERT_EQUAL_UINT8(LINK_MSG_ACK, wire.hdr[0].type);
    TEST_ASSERT_EQUAL_UINT8(LINK_FLAG_RESPONSE, wire.hdr[0].flags);
    const uint8_t expect[3] = {42, LINK_MSG_SET_BROADCAST, LINK_ACK_BAD_ARGS};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, wire.payload[0], 3);
}

static void test_version_mismatch_does_not_bring_link_up(void)
{
    reset(LINK_SESSION_MASTER, 0);
    link_header_t h = {.proto_ver = 2, .type = LINK_MSG_HELLO_ACK, .seq = 0, .flags = 0, .payload_len = 0};
    uint32_t act = link_session_on_rx(&sess, &h, NULL, 0, 10);
    TEST_ASSERT_TRUE(act & LINK_ACT_VERSION_MISMATCH);
    TEST_ASSERT_TRUE(act & LINK_ACT_DELIVER);
    TEST_ASSERT_FALSE(link_session_is_up(&sess));
    TEST_ASSERT_EQUAL_UINT8(2, sess.peer_proto_ver);
}

static void test_application_frames_are_delivered(void)
{
    reset(LINK_SESSION_SLAVE, 0);
    TEST_ASSERT_TRUE(rx_msg(LINK_MSG_SET_BROADCAST, 3, LINK_FLAG_ACK_REQUESTED, NULL, 0, 5) & LINK_ACT_DELIVER);
    TEST_ASSERT_TRUE(rx_msg(LINK_MSG_HELLO, 4, 0, NULL, 0, 6) & LINK_ACT_DELIVER);
    TEST_ASSERT_EQUAL_UINT8(LINK_PROTO_VERSION, sess.peer_proto_ver);
}

static void test_time_wraparound(void)
{
    const uint32_t t0 = 0xFFFFFF00u;
    reset(LINK_SESSION_MASTER, t0);
    TEST_ASSERT_TRUE(link_session_tick(&sess, t0) & LINK_ACT_PING_SENT);
    TEST_ASSERT_FALSE(link_session_tick(&sess, t0 + 999u) & LINK_ACT_PING_SENT);
    TEST_ASSERT_TRUE(link_session_tick(&sess, t0 + 1000u) & LINK_ACT_PING_SENT); /* wrapped past 0 */
    rx_msg(LINK_MSG_PONG, 0, 0, (const uint8_t *)"\0\0\0\0", 4, t0 + 1000u);
    TEST_ASSERT_FALSE(link_session_tick(&sess, t0 + 3999u) & LINK_ACT_LINK_DOWN);
    TEST_ASSERT_TRUE(link_session_tick(&sess, t0 + 4000u) & LINK_ACT_LINK_DOWN);
}

static void test_tx_failure_is_counted(void)
{
    reset(LINK_SESSION_MASTER, 0);
    wire.fail = true;
    TEST_ASSERT_EQUAL_INT(-1, link_session_send(&sess, LINK_MSG_GET_STATUS, NULL, 0));
    TEST_ASSERT_EQUAL_UINT32(1, sess.tx_errors);
    /* A reliable request whose first tx fails is still retried. */
    TEST_ASSERT_TRUE(link_session_send_reliable(&sess, LINK_MSG_STOP, (const uint8_t *)"\x01", 1, 0) >= 0);
    wire.fail = false;
    TEST_ASSERT_TRUE(link_session_tick(&sess, 200) & LINK_ACT_RETRANSMIT);
    TEST_ASSERT_EQUAL_INT(1, count_type(LINK_MSG_STOP));
}

void run_link_session_tests(void)
{
    RUN_TEST(test_master_heartbeat_cadence);
    RUN_TEST(test_slave_never_pings_but_answers);
    RUN_TEST(test_link_up_down_up);
    RUN_TEST(test_reliable_retries_then_fails);
    RUN_TEST(test_reliable_acknowledged);
    RUN_TEST(test_send_ack_reply);
    RUN_TEST(test_version_mismatch_does_not_bring_link_up);
    RUN_TEST(test_application_frames_are_delivered);
    RUN_TEST(test_time_wraparound);
    RUN_TEST(test_tx_failure_is_counted);
}
