/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Message pack/unpack tests for link_proto. */
#include "link_proto.h"
#include "unity.h"

#include <string.h>

void run_link_msg_tests(void);

static uint8_t buf[LINK_MAX_PAYLOAD];

static void test_hello_roundtrip_and_string_truncation(void)
{
    link_hello_t in = {.proto_ver = 1, .git_hash = 0xDEADBEEFu}, out;
    strcpy(in.fw_version, "fw-p4-hub 0.1.0");
    TEST_ASSERT_EQUAL_INT(LINK_HELLO_SIZE, link_pack_hello(&in, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_hello(buf, LINK_HELLO_SIZE, &out));
    TEST_ASSERT_EQUAL_UINT8(1, out.proto_ver);
    TEST_ASSERT_EQUAL_STRING("fw-p4-hub 0.1.0", out.fw_version);
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEFu, out.git_hash);
    TEST_ASSERT_FALSE(link_unpack_hello(buf, LINK_HELLO_SIZE - 1, &out));
    TEST_ASSERT_EQUAL_INT(-1, link_pack_hello(&in, buf, LINK_HELLO_SIZE - 1));

    /* A field that is not NUL-terminated on the wire is terminated on unpack. */
    memset(buf + 1, 'x', LINK_FW_VERSION_LEN);
    TEST_ASSERT_TRUE(link_unpack_hello(buf, LINK_HELLO_SIZE, &out));
    TEST_ASSERT_EQUAL_size_t(LINK_FW_VERSION_LEN - 1, strlen(out.fw_version));
}

static void test_hello_ack_roundtrip(void)
{
    link_hello_ack_t in = {
        .proto_ver = 1,
        .board_role = LINK_ROLE_B,
        .slot_count = 2,
        .chip_rev_major = 0,
        .chip_rev_minor = 1,
        .bd_addr = {0xC0, 0x11, 0x22, 0x33, 0x44, 0x55},
        .git_hash = 0x01234567u,
    };
    strcpy(in.fw_version, "fw-s31-tx 0.1.0");
    link_hello_ack_t out;
    TEST_ASSERT_EQUAL_INT(LINK_HELLO_ACK_SIZE, link_pack_hello_ack(&in, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_hello_ack(buf, LINK_HELLO_ACK_SIZE, &out));
    TEST_ASSERT_EQUAL_UINT8(LINK_ROLE_B, out.board_role);
    TEST_ASSERT_EQUAL_UINT8(2, out.slot_count);
    TEST_ASSERT_EQUAL_UINT8(1, out.chip_rev_minor);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in.bd_addr, out.bd_addr, 6);
    TEST_ASSERT_EQUAL_STRING("fw-s31-tx 0.1.0", out.fw_version);
    TEST_ASSERT_EQUAL_HEX32(0x01234567u, out.git_hash);
    TEST_ASSERT_FALSE(link_unpack_hello_ack(buf, LINK_HELLO_ACK_SIZE - 1, &out));
}

static void test_ping_byte_layout_is_little_endian(void)
{
    link_ping_t in = {.t_ms = 0x11223344u}, out;
    TEST_ASSERT_EQUAL_INT(4, link_pack_ping(&in, buf, sizeof buf));
    const uint8_t expect[] = {0x44, 0x33, 0x22, 0x11};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, buf, 4);
    TEST_ASSERT_TRUE(link_unpack_ping(buf, 4, &out));
    TEST_ASSERT_EQUAL_HEX32(0x11223344u, out.t_ms);
    TEST_ASSERT_FALSE(link_unpack_ping(buf, 3, &out));
}

static void make_broadcast(link_set_broadcast_t *m)
{
    memset(m, 0, sizeof(*m));
    m->slot = 1;
    m->enabled = 1;
    strcpy(m->preset, "24_2_1");
    m->rtn = 2;
    m->presentation_delay_us = 40000;
    m->broadcast_id = 0xABCDEFu;
    m->encrypted = 1;
    for (int i = 0; i < 16; i++) {
        m->broadcast_code[i] = (uint8_t)(0xA0 + i);
    }
    strcpy(m->name, "Cinema EL");
    strcpy(m->lang, "ell");
    strcpy(m->program_info, "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC"); /* Ελληνικά */
    m->tx_power_dbm = -12;
    m->i2s_channel = LINK_I2S_RIGHT;
}

static void test_set_broadcast_roundtrip_and_offsets(void)
{
    link_set_broadcast_t in, out;
    make_broadcast(&in);
    TEST_ASSERT_EQUAL_INT(139, LINK_SET_BROADCAST_SIZE);
    TEST_ASSERT_EQUAL_INT(LINK_SET_BROADCAST_SIZE, link_pack_set_broadcast(&in, buf, sizeof buf));
    /* Spot-check the documented offsets. */
    TEST_ASSERT_EQUAL_UINT8(1, buf[0]);             /* slot */
    TEST_ASSERT_EQUAL_STRING("24_2_1", (char *)&buf[2]);
    TEST_ASSERT_EQUAL_UINT8(0x40, buf[11]);         /* presentation_delay_us = 40000 = 0x9C40 */
    TEST_ASSERT_EQUAL_UINT8(0x9C, buf[12]);
    TEST_ASSERT_EQUAL_UINT8(0xEF, buf[15]);         /* broadcast_id LE */
    TEST_ASSERT_EQUAL_UINT8(0x00, buf[18]);         /* top byte of the 24-bit id */
    TEST_ASSERT_EQUAL_STRING("Cinema EL", (char *)&buf[36]);
    TEST_ASSERT_EQUAL_STRING("ell", (char *)&buf[69]);
    TEST_ASSERT_EQUAL_UINT8(0xF4, buf[137]);        /* -12 dBm */

    TEST_ASSERT_TRUE(link_unpack_set_broadcast(buf, LINK_SET_BROADCAST_SIZE, &out));
    TEST_ASSERT_EQUAL_UINT8(1, out.slot);
    TEST_ASSERT_EQUAL_UINT8(1, out.enabled);
    TEST_ASSERT_EQUAL_STRING("24_2_1", out.preset);
    TEST_ASSERT_EQUAL_UINT8(2, out.rtn);
    TEST_ASSERT_EQUAL_UINT32(40000, out.presentation_delay_us);
    TEST_ASSERT_EQUAL_HEX32(0xABCDEFu, out.broadcast_id);
    TEST_ASSERT_EQUAL_UINT8(1, out.encrypted);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in.broadcast_code, out.broadcast_code, 16);
    TEST_ASSERT_EQUAL_STRING("Cinema EL", out.name);
    TEST_ASSERT_EQUAL_STRING("ell", out.lang);
    TEST_ASSERT_EQUAL_STRING(in.program_info, out.program_info);
    TEST_ASSERT_EQUAL_INT8(-12, out.tx_power_dbm);
    TEST_ASSERT_EQUAL_UINT8(LINK_I2S_RIGHT, out.i2s_channel);
    TEST_ASSERT_FALSE(link_unpack_set_broadcast(buf, LINK_SET_BROADCAST_SIZE - 1, &out));

    /* Only 24 bits of the broadcast id travel. */
    in.broadcast_id = 0xFF123456u;
    link_pack_set_broadcast(&in, buf, sizeof buf);
    link_unpack_set_broadcast(buf, LINK_SET_BROADCAST_SIZE, &out);
    TEST_ASSERT_EQUAL_HEX32(0x123456u, out.broadcast_id);
}

static void test_single_byte_messages(void)
{
    link_slot_mask_t sm = {.slot_mask = 0x03}, sm2;
    TEST_ASSERT_EQUAL_INT(1, link_pack_slot_mask(&sm, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_slot_mask(buf, 1, &sm2));
    TEST_ASSERT_EQUAL_UINT8(0x03, sm2.slot_mask);
    TEST_ASSERT_FALSE(link_unpack_slot_mask(buf, 0, &sm2));

    link_set_mode_t md = {.mode = LINK_MODE_SHOW}, md2;
    TEST_ASSERT_EQUAL_INT(1, link_pack_set_mode(&md, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_set_mode(buf, 1, &md2));
    TEST_ASSERT_EQUAL_UINT8(LINK_MODE_SHOW, md2.mode);

    link_set_input_t si = {.source = LINK_INPUT_TONE}, si2;
    TEST_ASSERT_EQUAL_INT(1, link_pack_set_input(&si, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_set_input(buf, 1, &si2));
    TEST_ASSERT_EQUAL_UINT8(LINK_INPUT_TONE, si2.source);
    TEST_ASSERT_EQUAL_INT(-1, link_pack_set_input(&si, buf, 0));
}

static void make_status(link_status_t *m, uint8_t slots)
{
    memset(m, 0, sizeof(*m));
    m->uptime_ms = 7200000u;
    m->input_state = LINK_IN_LOCKED;
    m->slot_count = slots;
    for (uint8_t i = 0; i < slots; i++) {
        m->slot[i].state = LINK_SLOT_ON_AIR;
        m->slot[i].error_code = (uint8_t)(i + 10);
        m->slot[i].sdu_sent = 720000u + i;
        m->slot[i].sdu_late = i;
    }
    m->ring_level_us = 12000;
    m->drift_mppm = -48500;
    m->slips = 3;
    m->inserts = 4000;
    m->cpu_enc_pct = 41;
    m->cpu_other_pct = 22;
    m->heap_internal_free = 180000u;
    m->tx_power_dbm = -3;
    m->i2s_overruns = 5;
    m->resets = 65535;
}

static void test_status_roundtrip_for_all_slot_counts(void)
{
    for (uint8_t slots = 0; slots <= LINK_MAX_SLOTS; slots++) {
        link_status_t in, out;
        make_status(&in, slots);
        int n = link_pack_status(&in, buf, sizeof buf);
        TEST_ASSERT_EQUAL_INT((int)LINK_STATUS_FULL_SIZE((size_t)slots, 0u), n);
        TEST_ASSERT_TRUE(link_unpack_status(buf, (size_t)n, &out));
        TEST_ASSERT_EQUAL_UINT32(7200000u, out.uptime_ms);
        TEST_ASSERT_EQUAL_UINT8(LINK_IN_LOCKED, out.input_state);
        TEST_ASSERT_EQUAL_UINT8(slots, out.slot_count);
        for (uint8_t i = 0; i < slots; i++) {
            TEST_ASSERT_EQUAL_UINT8(LINK_SLOT_ON_AIR, out.slot[i].state);
            TEST_ASSERT_EQUAL_UINT8(i + 10, out.slot[i].error_code);
            TEST_ASSERT_EQUAL_UINT32(720000u + i, out.slot[i].sdu_sent);
            TEST_ASSERT_EQUAL_UINT32(i, out.slot[i].sdu_late);
        }
        TEST_ASSERT_EQUAL_UINT32(12000, out.ring_level_us);
        TEST_ASSERT_EQUAL_INT32(-48500, out.drift_mppm);
        TEST_ASSERT_EQUAL_UINT32(3, out.slips);
        TEST_ASSERT_EQUAL_UINT32(4000, out.inserts);
        TEST_ASSERT_EQUAL_UINT8(41, out.cpu_enc_pct);
        TEST_ASSERT_EQUAL_UINT8(22, out.cpu_other_pct);
        TEST_ASSERT_EQUAL_UINT32(180000u, out.heap_internal_free);
        TEST_ASSERT_EQUAL_INT8(-3, out.tx_power_dbm);
        TEST_ASSERT_EQUAL_UINT32(5, out.i2s_overruns);
        TEST_ASSERT_EQUAL_UINT16(65535, out.resets);
        TEST_ASSERT_FALSE(link_unpack_status(buf, LINK_STATUS_SIZE((size_t)slots) - 1u, &out));
    }
    link_status_t bad;
    make_status(&bad, 4);
    bad.slot_count = 5;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_status(&bad, buf, sizeof buf));
    /* A forged slot_count above the maximum is rejected on unpack. */
    make_status(&bad, 4);
    int n = link_pack_status(&bad, buf, sizeof buf);
    buf[5] = 5;
    TEST_ASSERT_FALSE(link_unpack_status(buf, (size_t)n + 10, &bad));
}

static void make_health(link_status_t *m)
{
    m->chan_map[0] = 0xFF;
    m->chan_map[1] = 0x07; /* channels 0..10 */
    m->chan_map[2] = 0x80; /* 23 */
    m->chan_map[3] = 0xFF;
    m->chan_map[4] = 0x1F; /* 24..36 */
    m->chan_map_flags = LINK_CHAN_MAP_PENDING;
    m->chan_map_hci = 0x12;
    m->level_window_ms = 1000;
    m->health_count = LINK_MAX_HEALTH;
    for (uint8_t k = 0; k < LINK_MAX_HEALTH; k++) {
        m->health[k].source = k < 4 ? k : LINK_HEALTH_SOURCE_NONE;
        m->health[k].input_state = LINK_IN_LOCKED;
        m->health[k].rms_dbfs_x10 = (int16_t)(-180 - k);
        m->health[k].peak_dbfs_x10 = (int16_t)(-30 - k);
        m->health[k].flags = k < 4 ? LINK_HEALTH_CLIPPED : (LINK_HEALTH_NOT_FED | LINK_HEALTH_SILENT);
        m->health[k].clips = 0x01020304u + k;
    }
    m->health[3].rms_dbfs_x10 = LINK_DBFS_X10_FLOOR;
}

static void test_status_appended_fields(void)
{
    link_status_t in, out;
    make_status(&in, LINK_MAX_SLOTS);
    make_health(&in);
    int n = link_pack_status(&in, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(151, n); /* the largest STATUS, as documented */
    TEST_ASSERT_EQUAL_INT((int)LINK_STATUS_FULL_SIZE(LINK_MAX_SLOTS, LINK_MAX_HEALTH), n);
    const size_t c = LINK_STATUS_SIZE(LINK_MAX_SLOTS);
    const uint8_t ext[] = {0xFF, 0x07, 0x80, 0xFF, 0x1F, 0x01, 0x12, 0xE8, 0x03, 6};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(ext, buf + c, sizeof ext);
    /* health[3]: source 3, locked, -1200 = 0xFB50, -33 = 0xFFDF, CLIPPED, 0x01020307 */
    const uint8_t h3[] = {3, 2, 0x50, 0xFB, 0xDF, 0xFF, 0x04, 0x07, 0x03, 0x02, 0x01};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(h3, buf + c + 10u + 3u * LINK_HEALTH_ENTRY_SIZE, sizeof h3);

    memset(&out, 0xAA, sizeof out);
    TEST_ASSERT_TRUE(link_unpack_status(buf, (size_t)n, &out));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in.chan_map, out.chan_map, LINK_CHAN_MAP_LEN);
    TEST_ASSERT_EQUAL_UINT8(LINK_CHAN_MAP_PENDING, out.chan_map_flags);
    TEST_ASSERT_EQUAL_UINT8(0x12, out.chan_map_hci);
    TEST_ASSERT_EQUAL_UINT16(1000, out.level_window_ms);
    TEST_ASSERT_EQUAL_UINT8(LINK_MAX_HEALTH, out.health_count);
    for (unsigned k = 0; k < LINK_MAX_HEALTH; k++) {
        TEST_ASSERT_EQUAL_UINT8(in.health[k].source, out.health[k].source);
        TEST_ASSERT_EQUAL_UINT8(LINK_IN_LOCKED, out.health[k].input_state);
        TEST_ASSERT_EQUAL_INT16(in.health[k].rms_dbfs_x10, out.health[k].rms_dbfs_x10);
        TEST_ASSERT_EQUAL_INT16(in.health[k].peak_dbfs_x10, out.health[k].peak_dbfs_x10);
        TEST_ASSERT_EQUAL_UINT8(in.health[k].flags, out.health[k].flags);
        TEST_ASSERT_EQUAL_UINT32(in.health[k].clips, out.health[k].clips);
    }
    TEST_ASSERT_EQUAL_UINT16(65535, out.resets);
    /* Longer payloads (fields appended later) are accepted. */
    TEST_ASSERT_TRUE(link_unpack_status(buf, (size_t)n + 9u, &out));

    /* An older sender (first layout only): accepted, appended fields read 0. */
    memset(&out, 0xAA, sizeof out);
    TEST_ASSERT_TRUE(link_unpack_status(buf, c, &out));
    TEST_ASSERT_EQUAL_UINT16(65535, out.resets);
    const uint8_t zero[LINK_CHAN_MAP_LEN] = {0};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(zero, out.chan_map, LINK_CHAN_MAP_LEN);
    TEST_ASSERT_EQUAL_UINT8(0, out.chan_map_flags);
    TEST_ASSERT_EQUAL_UINT16(0, out.level_window_ms);
    TEST_ASSERT_EQUAL_UINT8(0, out.health_count);

    /* Health entries cut short, or a forged count, are rejected. */
    TEST_ASSERT_FALSE(link_unpack_status(buf, (size_t)n - 1u, &out));
    buf[c + 9u] = LINK_MAX_HEALTH + 1u;
    TEST_ASSERT_FALSE(link_unpack_status(buf, sizeof buf, &out));
    in.health_count = LINK_MAX_HEALTH + 1u;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_status(&in, buf, sizeof buf));
    in.health_count = LINK_MAX_HEALTH;
    /* A buffer sized for the first layout (tx_app's LINK_STATUS_SIZE(LINK_MAX_SLOTS)) gets that layout. */
    memset(buf, 0, sizeof buf);
    TEST_ASSERT_EQUAL_INT((int)c, link_pack_status(&in, buf, 150));
    TEST_ASSERT_EQUAL_UINT8(0, buf[c]);
    TEST_ASSERT_EQUAL_INT((int)c, link_pack_status(&in, buf, c));
    TEST_ASSERT_EQUAL_INT(-1, link_pack_status(&in, buf, c - 1u));
    TEST_ASSERT_TRUE(link_unpack_status(buf, c, &out));
    TEST_ASSERT_EQUAL_UINT8(0, out.health_count);
}

static void test_set_chan_map(void)
{
    link_set_chan_map_t in = {.flags = LINK_CHAN_MAP_NEXT_START}, out;
    link_chan_map_all(in.chan_map);
    const uint8_t all[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x1F};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(all, in.chan_map, LINK_CHAN_MAP_LEN);
    TEST_ASSERT_EQUAL_UINT(37, link_chan_map_count(in.chan_map));
    TEST_ASSERT_TRUE(link_chan_map_valid(in.chan_map));

    TEST_ASSERT_EQUAL_INT(-1, link_pack_set_chan_map(&in, buf, LINK_SET_CHAN_MAP_SIZE - 1u));
    TEST_ASSERT_EQUAL_INT(6, link_pack_set_chan_map(&in, buf, sizeof buf));
    const uint8_t wire[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 0x01};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(wire, buf, sizeof wire);
    TEST_ASSERT_FALSE(link_unpack_set_chan_map(buf, 5, &out));
    TEST_ASSERT_TRUE(link_unpack_set_chan_map(buf, 6, &out));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(all, out.chan_map, LINK_CHAN_MAP_LEN);
    TEST_ASSERT_EQUAL_UINT8(LINK_CHAN_MAP_NEXT_START, out.flags);

    /* Wi-Fi channel 6 removed (data channels 11..21): 26 left. */
    uint8_t m[LINK_CHAN_MAP_LEN];
    link_chan_map_all(m);
    for (unsigned i = 11; i <= 21; i++) {
        m[i / 8u] &= (uint8_t)~(1u << (i % 8u));
    }
    TEST_ASSERT_EQUAL_UINT(26, link_chan_map_count(m));
    TEST_ASSERT_TRUE(link_chan_map_valid(m));
    /* Exactly 15 is the floor, 14 is refused. */
    const uint8_t m15[] = {0xFF, 0x7F, 0, 0, 0};
    const uint8_t m14[] = {0xFF, 0x3F, 0, 0, 0};
    TEST_ASSERT_TRUE(link_chan_map_valid(m15));
    TEST_ASSERT_FALSE(link_chan_map_valid(m14));
    /* Bits above channel 36 are refused and not counted. */
    const uint8_t hi[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x3F};
    TEST_ASSERT_EQUAL_UINT(37, link_chan_map_count(hi));
    TEST_ASSERT_FALSE(link_chan_map_valid(hi));
    TEST_ASSERT_EQUAL_STRING("SET_CHAN_MAP", link_msg_name(LINK_MSG_SET_CHAN_MAP));
}

static void test_event_and_ack(void)
{
    link_event_t ev = {.level = LINK_EVT_WARN, .code = 0x1234}, ev2;
    strcpy(ev.text, "drift buffer reset");
    TEST_ASSERT_EQUAL_INT(LINK_EVENT_FULL_SIZE, link_pack_event(&ev, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_event(buf, LINK_EVENT_SIZE, &ev2));
    TEST_ASSERT_EQUAL_UINT8(LINK_EVT_WARN, ev2.level);
    TEST_ASSERT_EQUAL_HEX16(0x1234, ev2.code);
    TEST_ASSERT_EQUAL_STRING("drift buffer reset", ev2.text);
    TEST_ASSERT_EQUAL_UINT8(0, ev2.slot_mask); /* an older sender's EVENT: board-wide */
    TEST_ASSERT_EQUAL_INT32(0, ev2.value);

    link_event_t big = {.level = LINK_EVT_ERROR, .code = LINK_EVC_BIG_START_FAILED, .slot_mask = 0x0C, .value = -259};
    strcpy(big.text, "BIG 1 start failed");
    TEST_ASSERT_EQUAL_INT(72, link_pack_event(&big, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT((int)LINK_EVENT_SIZE, link_pack_event(&big, buf, LINK_EVENT_FULL_SIZE - 1u));
    TEST_ASSERT_EQUAL_INT(-1, link_pack_event(&big, buf, LINK_EVENT_SIZE - 1u));
    const uint8_t tail[] = {0x0C, 0xFD, 0xFE, 0xFF, 0xFF};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(tail, buf + LINK_EVENT_SIZE, sizeof tail);
    TEST_ASSERT_EQUAL_HEX8(0x02, buf[1]); /* code 0x0302 little-endian */
    TEST_ASSERT_EQUAL_HEX8(0x03, buf[2]);
    TEST_ASSERT_TRUE(link_unpack_event(buf, LINK_EVENT_FULL_SIZE, &ev2));
    TEST_ASSERT_EQUAL_HEX16(LINK_EVC_BIG_START_FAILED, ev2.code);
    TEST_ASSERT_EQUAL_UINT8(0x0C, ev2.slot_mask);
    TEST_ASSERT_EQUAL_INT32(-259, ev2.value);
    TEST_ASSERT_FALSE(link_unpack_event(buf, LINK_EVENT_SIZE - 1u, &ev2));

    link_ack_t ack = {.acked_seq = 200, .acked_type = LINK_MSG_SET_BROADCAST, .result = LINK_ACK_LOCKED}, ack2;
    TEST_ASSERT_EQUAL_INT(3, link_pack_ack(&ack, buf, sizeof buf));
    const uint8_t expect[] = {200, 0x10, 4};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, buf, 3);
    TEST_ASSERT_TRUE(link_unpack_ack(buf, 3, &ack2));
    TEST_ASSERT_EQUAL_UINT8(LINK_ACK_LOCKED, ack2.result);
    TEST_ASSERT_FALSE(link_unpack_ack(buf, 2, &ack2));
}

typedef struct {
    int count;
    link_header_t hdr;
    link_set_broadcast_t msg;
    bool ok;
} sb_capture_t;

static void on_set_broadcast(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    sb_capture_t *c = ctx;
    c->count++;
    c->hdr = *hdr;
    c->ok = link_unpack_set_broadcast(payload, len, &c->msg);
}

static void test_full_frame_roundtrip_largest_message(void)
{
    link_set_broadcast_t in;
    make_broadcast(&in);
    uint8_t payload[LINK_MAX_PAYLOAD], wire[LINK_MAX_ENCODED];
    int len = link_pack_set_broadcast(&in, payload, sizeof payload);
    size_t n = link_encode(wire, sizeof wire, LINK_MSG_SET_BROADCAST, 77, LINK_FLAG_ACK_REQUESTED, payload,
                           (size_t)len);
    TEST_ASSERT_TRUE(n > 0);
    link_rx_t rx;
    link_rx_init(&rx);
    sb_capture_t cap = {0};
    link_rx_feed(&rx, wire, n, on_set_broadcast, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_TRUE(cap.ok);
    TEST_ASSERT_EQUAL_UINT8(77, cap.hdr.seq);
    TEST_ASSERT_EQUAL_STRING("Cinema EL", cap.msg.name);
}

static void test_monitor_report_roundtrip(void)
{
    link_monitor_report_t in = {
        .broadcast_id = 0xFFA1B2C3u, /* upper byte must be masked off */
        .rssi_dbm = -67,
        .window_ms = 30000,
        .recv = 11999,
        .lost = 3,
        .err = 1,
        .sync_losses = 2,
        .bis_count = 4,
    };
    strcpy(in.name, "Cinema KIDS");
    link_monitor_report_t out;
    memset(&out, 0xAA, sizeof out);

    TEST_ASSERT_EQUAL_INT(57, (int)LINK_MONITOR_REPORT_SIZE);
    TEST_ASSERT_EQUAL_INT(-1, link_pack_monitor_report(&in, buf, LINK_MONITOR_REPORT_SIZE - 1));
    TEST_ASSERT_EQUAL_INT(LINK_MONITOR_REPORT_SIZE, link_pack_monitor_report(&in, buf, sizeof buf));
    /* Broadcast_ID little-endian, 24 bits */
    const uint8_t id_bytes[] = {0xC3, 0xB2, 0xA1, 0x00};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(id_bytes, buf, 4);
    /* rssi right after the 33-byte name */
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(int8_t)-67, buf[4 + LINK_NAME_LEN]);

    TEST_ASSERT_TRUE(link_unpack_monitor_report(buf, LINK_MONITOR_REPORT_SIZE, &out));
    TEST_ASSERT_EQUAL_HEX32(0xA1B2C3u, out.broadcast_id);
    TEST_ASSERT_EQUAL_STRING("Cinema KIDS", out.name);
    TEST_ASSERT_EQUAL_INT8(-67, out.rssi_dbm);
    TEST_ASSERT_EQUAL_UINT32(30000, out.window_ms);
    TEST_ASSERT_EQUAL_UINT32(11999, out.recv);
    TEST_ASSERT_EQUAL_UINT32(3, out.lost);
    TEST_ASSERT_EQUAL_UINT32(1, out.err);
    TEST_ASSERT_EQUAL_UINT16(2, out.sync_losses);
    TEST_ASSERT_EQUAL_UINT8(4, out.bis_count);
}

static void test_monitor_report_rejects_short_payload(void)
{
    link_monitor_report_t in = {.broadcast_id = 1}, out;
    strcpy(in.name, "Cinema INT");
    TEST_ASSERT_EQUAL_INT(LINK_MONITOR_REPORT_SIZE, link_pack_monitor_report(&in, buf, sizeof buf));
    TEST_ASSERT_FALSE(link_unpack_monitor_report(buf, LINK_MONITOR_REPORT_SIZE - 1, &out));
    TEST_ASSERT_FALSE(link_unpack_monitor_report(buf, 0, &out));
    /* Longer payloads (fields appended by a newer version) are accepted. */
    TEST_ASSERT_TRUE(link_unpack_monitor_report(buf, LINK_MONITOR_REPORT_SIZE + 8, &out));
    TEST_ASSERT_EQUAL_STRING("Cinema INT", out.name);
}

static void test_monitor_role_value(void)
{
    link_hello_ack_t in = {.proto_ver = LINK_PROTO_VERSION, .board_role = LINK_ROLE_MONITOR, .slot_count = 0}, out;
    strcpy(in.fw_version, "mon");
    TEST_ASSERT_EQUAL_INT(2, (int)LINK_ROLE_MONITOR);
    TEST_ASSERT_EQUAL_INT(LINK_HELLO_ACK_SIZE, link_pack_hello_ack(&in, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_hello_ack(buf, LINK_HELLO_ACK_SIZE, &out));
    TEST_ASSERT_EQUAL_UINT8(LINK_ROLE_MONITOR, out.board_role);
}

static void test_panel_request(void)
{
    link_panel_request_t in = {.id = 0x1234u, .len = 18}, out;
    memcpy(in.line, "GET /api/v1/status", 18);
    TEST_ASSERT_EQUAL_INT(20, link_pack_panel_request(&in, buf, sizeof buf));
    TEST_ASSERT_EQUAL_HEX8(0x34, buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0x12, buf[1]);
    TEST_ASSERT_EQUAL_MEMORY("GET", buf + 2, 3);
    TEST_ASSERT_TRUE(link_unpack_panel_request(buf, 20, &out));
    TEST_ASSERT_EQUAL_HEX16(0x1234u, out.id);
    TEST_ASSERT_EQUAL_UINT8(18, out.len);
    TEST_ASSERT_EQUAL_STRING("GET /api/v1/status", out.line);
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_request(&in, buf, 19));

    /* The longest line fills a frame's payload and comes back NUL-terminated. */
    in.len = LINK_PANEL_REQUEST_MAX;
    memset(in.line, 'a', LINK_PANEL_REQUEST_MAX);
    TEST_ASSERT_EQUAL_INT(LINK_MAX_PAYLOAD, link_pack_panel_request(&in, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_panel_request(buf, LINK_MAX_PAYLOAD, &out));
    TEST_ASSERT_EQUAL_size_t(LINK_PANEL_REQUEST_MAX, strlen(out.line));

    /* Refused: an empty line, a line too long, a NUL inside, a payload above the frame's limit. */
    in.len = 0;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_request(&in, buf, sizeof buf));
    in.len = LINK_PANEL_REQUEST_MAX + 1u;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_request(&in, buf, sizeof buf));
    TEST_ASSERT_FALSE(link_unpack_panel_request(buf, 2, &out));
    TEST_ASSERT_FALSE(link_unpack_panel_request(buf, 0, &out));
    TEST_ASSERT_FALSE(link_unpack_panel_request(buf, LINK_MAX_PAYLOAD + 1u, &out));
    buf[5] = 0;
    TEST_ASSERT_FALSE(link_unpack_panel_request(buf, 20, &out));
}

static void test_panel_answer(void)
{
    static const uint8_t data[] = "{\"status\":200}";
    link_panel_answer_t in = {.id = 7, .piece = 0x0102u, .flags = LINK_PANEL_ANSWER_LAST, .len = 14, .data = data}, out;
    TEST_ASSERT_EQUAL_INT(19, link_pack_panel_answer(&in, buf, sizeof buf));
    const uint8_t head[] = {0x07, 0x00, 0x02, 0x01, 0x01};
    TEST_ASSERT_EQUAL_MEMORY(head, buf, 5);
    TEST_ASSERT_TRUE(link_unpack_panel_answer(buf, 19, &out));
    TEST_ASSERT_EQUAL_UINT16(7, out.id);
    TEST_ASSERT_EQUAL_HEX16(0x0102u, out.piece);
    TEST_ASSERT_EQUAL_HEX8(LINK_PANEL_ANSWER_LAST, out.flags);
    TEST_ASSERT_EQUAL_UINT8(14, out.len);
    TEST_ASSERT_TRUE(out.data == buf + 5);
    TEST_ASSERT_EQUAL_MEMORY(data, out.data, 14);

    /* An empty LAST piece has only the header; data may be NULL. */
    link_panel_answer_t last = {.id = 7, .piece = 3, .flags = LINK_PANEL_ANSWER_LAST};
    TEST_ASSERT_EQUAL_INT(LINK_PANEL_ANSWER_HDR, link_pack_panel_answer(&last, buf, sizeof buf));
    TEST_ASSERT_TRUE(link_unpack_panel_answer(buf, LINK_PANEL_ANSWER_HDR, &out));
    TEST_ASSERT_EQUAL_UINT8(0, out.len);
    TEST_ASSERT_FALSE(link_unpack_panel_answer(buf, LINK_PANEL_ANSWER_HDR - 1u, &out));
    TEST_ASSERT_FALSE(link_unpack_panel_answer(buf, LINK_MAX_PAYLOAD + 1u, &out));

    /* The largest piece is exactly a frame's payload; one byte more is refused. */
    static uint8_t big[LINK_PANEL_ANSWER_MAX + 1u];
    in.data = big;
    in.len = LINK_PANEL_ANSWER_MAX;
    TEST_ASSERT_EQUAL_INT(LINK_MAX_PAYLOAD, link_pack_panel_answer(&in, buf, sizeof buf));
    in.len = LINK_PANEL_ANSWER_MAX + 1u;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_answer(&in, buf, sizeof buf));
    in.len = 14;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_answer(&in, buf, 18));
}

static void test_panel_levels(void)
{
    static link_panel_levels_t in, out;
    memset(&in, 0, sizeof in);
    in.change = 0x01020304u;
    in.pending_id = 9;
    in.stream_count = LINK_PANEL_MAX_STREAMS;
    in.input_count = LINK_PANEL_MAX_INPUTS;
    in.stream_clip = 0x8001u;
    in.stream_silent = 0x4002u;
    in.input_clip = 0x2004u;
    in.input_silent = 0x1008u;
    for (unsigned i = 0; i < LINK_PANEL_MAX_STREAMS; i++) {
        in.stream[i] = (link_panel_level_t){(uint8_t)i, (uint8_t)(i + 100u)};
        in.input[i] = (link_panel_level_t){(uint8_t)(i + 50u), LINK_PANEL_LEVEL_NONE};
    }
    /* 82 bytes, 91 on the wire: the plan's "about 90 B". */
    TEST_ASSERT_EQUAL_INT(82, LINK_PANEL_LEVELS_SIZE(LINK_PANEL_MAX_STREAMS, LINK_PANEL_MAX_INPUTS));
    TEST_ASSERT_EQUAL_INT(82, link_pack_panel_levels(&in, buf, sizeof buf));
    uint8_t frame[LINK_MAX_ENCODED];
    TEST_ASSERT_EQUAL_size_t(91, link_encode(frame, sizeof frame, LINK_MSG_PANEL_LEVELS, 1, 0, buf, 82));
    TEST_ASSERT_TRUE(link_unpack_panel_levels(buf, 82, &out));
    TEST_ASSERT_EQUAL_HEX32(0x01020304u, out.change);
    TEST_ASSERT_EQUAL_UINT32(9, out.pending_id);
    TEST_ASSERT_EQUAL_HEX16(0x8001u, out.stream_clip);
    TEST_ASSERT_EQUAL_HEX16(0x4002u, out.stream_silent);
    TEST_ASSERT_EQUAL_HEX16(0x2004u, out.input_clip);
    TEST_ASSERT_EQUAL_HEX16(0x1008u, out.input_silent);
    TEST_ASSERT_EQUAL_MEMORY(in.stream, out.stream, sizeof in.stream);
    TEST_ASSERT_EQUAL_MEMORY(in.input, out.input, sizeof in.input);

    /* Only the counted entries are on the wire; the others read 0; the inputs follow the streams. */
    in.stream_count = 4;
    in.input_count = 2;
    TEST_ASSERT_EQUAL_INT(30, link_pack_panel_levels(&in, buf, sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(50, buf[18 + 8]);
    TEST_ASSERT_TRUE(link_unpack_panel_levels(buf, 30, &out));
    TEST_ASSERT_EQUAL_UINT8(0, out.stream[4].rms);
    TEST_ASSERT_EQUAL_UINT8(51, out.input[1].rms);
    /* Longer payloads (fields appended by a newer version) are accepted. */
    TEST_ASSERT_TRUE(link_unpack_panel_levels(buf, 40, &out));

    /* Refused: too short for the counts, counts above 16, a buffer too small. */
    TEST_ASSERT_FALSE(link_unpack_panel_levels(buf, 29, &out));
    TEST_ASSERT_FALSE(link_unpack_panel_levels(buf, 17, &out));
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_levels(&in, buf, 29));
    buf[8] = LINK_PANEL_MAX_STREAMS + 1u;
    TEST_ASSERT_FALSE(link_unpack_panel_levels(buf, sizeof buf, &out));
    buf[8] = 4;
    buf[9] = LINK_PANEL_MAX_INPUTS + 1u;
    TEST_ASSERT_FALSE(link_unpack_panel_levels(buf, sizeof buf, &out));
    in.stream_count = LINK_PANEL_MAX_STREAMS + 1u;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_levels(&in, buf, sizeof buf));
    in.stream_count = 0;
    in.input_count = LINK_PANEL_MAX_INPUTS + 1u;
    TEST_ASSERT_EQUAL_INT(-1, link_pack_panel_levels(&in, buf, sizeof buf));
}

static void test_panel_level_codes(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, link_panel_level_from_x10(-1200));
    TEST_ASSERT_EQUAL_UINT8(0, link_panel_level_from_x10(-600));
    TEST_ASSERT_EQUAL_UINT8(0, link_panel_level_from_x10(-598));
    TEST_ASSERT_EQUAL_UINT8(1, link_panel_level_from_x10(-597));
    TEST_ASSERT_EQUAL_UINT8(1, link_panel_level_from_x10(-595));
    TEST_ASSERT_EQUAL_UINT8(83, link_panel_level_from_x10(-183));
    TEST_ASSERT_EQUAL_UINT8(120, link_panel_level_from_x10(-2));
    TEST_ASSERT_EQUAL_UINT8(120, link_panel_level_from_x10(0));
    TEST_ASSERT_EQUAL_UINT8(120, link_panel_level_from_x10(35));
}

static void test_hub_role_value(void)
{
    TEST_ASSERT_EQUAL_INT(3, (int)LINK_ROLE_HUB);
}

static void test_message_names(void)
{
    TEST_ASSERT_EQUAL_STRING("MONITOR_REPORT", link_msg_name(LINK_MSG_MONITOR_REPORT));
    TEST_ASSERT_EQUAL_STRING("SET_BROADCAST", link_msg_name(LINK_MSG_SET_BROADCAST));
    TEST_ASSERT_EQUAL_STRING("ACK", link_msg_name(LINK_MSG_ACK));
    TEST_ASSERT_EQUAL_STRING("PANEL_REQUEST", link_msg_name(LINK_MSG_PANEL_REQUEST));
    TEST_ASSERT_EQUAL_STRING("PANEL_ANSWER", link_msg_name(LINK_MSG_PANEL_ANSWER));
    TEST_ASSERT_EQUAL_STRING("PANEL_LEVELS", link_msg_name(LINK_MSG_PANEL_LEVELS));
    TEST_ASSERT_EQUAL_STRING("OTA_RESERVED", link_msg_name(0x45));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", link_msg_name(0x99));
}

void run_link_msg_tests(void)
{
    RUN_TEST(test_hello_roundtrip_and_string_truncation);
    RUN_TEST(test_hello_ack_roundtrip);
    RUN_TEST(test_ping_byte_layout_is_little_endian);
    RUN_TEST(test_set_broadcast_roundtrip_and_offsets);
    RUN_TEST(test_single_byte_messages);
    RUN_TEST(test_status_roundtrip_for_all_slot_counts);
    RUN_TEST(test_status_appended_fields);
    RUN_TEST(test_set_chan_map);
    RUN_TEST(test_event_and_ack);
    RUN_TEST(test_full_frame_roundtrip_largest_message);
    RUN_TEST(test_monitor_report_roundtrip);
    RUN_TEST(test_monitor_report_rejects_short_payload);
    RUN_TEST(test_monitor_role_value);
    RUN_TEST(test_panel_request);
    RUN_TEST(test_panel_answer);
    RUN_TEST(test_panel_levels);
    RUN_TEST(test_panel_level_codes);
    RUN_TEST(test_hub_role_value);
    RUN_TEST(test_message_names);
}
