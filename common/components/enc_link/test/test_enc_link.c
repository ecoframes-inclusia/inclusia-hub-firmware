/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host tests of enc_link: CRC, frames, records, PCM, pattern, and the session trackers of both ends. */
#include "enc_link.h"
#include "unity.h"

#include <string.h>

static uint8_t s_frame[ENC_LINK_MAX_XFER];
static uint8_t s_frame2[ENC_LINK_MAX_XFER];

static void put16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32le(uint8_t *p, uint32_t v)
{
    put16le(p, (uint16_t)v);
    put16le(p + 2, (uint16_t)(v >> 16));
}

/* Recompute the CRC of a frame whose header was edited by a test (hdr_len and payload_len as in it). */
static void reseal(uint8_t *f)
{
    size_t body = (size_t)f[3] + (size_t)(f[16] | (f[17] << 8));
    put32le(f + body, enc_link_crc32(f, body));
}

static enc_link_a2b_hdr_t pcm_hdr(uint8_t channels)
{
    enc_link_a2b_hdr_t h = {
        .type = ENC_A2B_PCM,
        .channels = channels,
        .frames = ENC_LINK_BLOCK_FRAMES,
        .seq = 0x01020304u,
        .session = 0xBEEF,
        .flags = ENC_A2B_F_ACK_VALID | ENC_A2B_F_DISCONT,
        .payload_len = (uint16_t)(channels * ENC_LINK_CHANNEL_BYTES),
        .active_mask = 0x00F5,
        .bitrate_kbps = 128,
        .complexity = 1,
        .frame_blocks = 4,
        .pos = 0x1122334455667788ull,
        .pts_us = 0x0102030405060708ull,
        .ack_b_seq = 0xCAFEF00Du,
    };
    return h;
}

static size_t make_pattern_block(uint8_t *f, uint8_t channels, uint32_t seq)
{
    memset(f, 0, ENC_LINK_MAX_XFER);
    enc_link_a2b_hdr_t h = pcm_hdr(channels);
    h.type = ENC_A2B_PATTERN;
    h.seq = seq;
    enc_link_pattern_fill(enc_link_payload(f), h.payload_len, ENC_LINK_PATTERN_SEED_A, seq);
    return enc_link_a2b_seal(f, ENC_LINK_MAX_XFER, &h);
}

/* ---- CRC and sizes ------------------------------------------------------------------------ */

static void test_crc32_check_value(void)
{
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, enc_link_crc32("123456789", 9));
    TEST_ASSERT_EQUAL_HEX32(0x00000000u, enc_link_crc32("", 0));
    uint32_t c = enc_link_crc32("1234", 4);
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, enc_link_crc32_update(c, "56789", 5));
    TEST_ASSERT_TRUE(enc_link_crc32_selftest());
}

static void test_xfer_len(void)
{
    TEST_ASSERT_EQUAL_UINT32(1024, enc_link_xfer_len(0));
    TEST_ASSERT_EQUAL_UINT32(1024, enc_link_xfer_len(1));
    TEST_ASSERT_EQUAL_UINT32(5812, enc_link_xfer_len(8));
    TEST_ASSERT_EQUAL_UINT32(11572, enc_link_xfer_len(16));
    TEST_ASSERT_EQUAL_UINT32(0, enc_link_xfer_len(17));
    for (unsigned c = 1; c <= ENC_LINK_MAX_CHANNELS; c++) {
        size_t l = enc_link_xfer_len(c);
        TEST_ASSERT_EQUAL_UINT32(0, l % 4);
        TEST_ASSERT_TRUE(l <= ENC_LINK_MAX_XFER);
        TEST_ASSERT_TRUE(l >= ENC_LINK_HDR_LEN + c * ENC_LINK_CHANNEL_BYTES + ENC_LINK_CRC_LEN);
    }
    TEST_ASSERT_EQUAL_STRING("crc", enc_link_err_name(ENC_LINK_E_CRC));
    TEST_ASSERT_EQUAL_STRING("?", enc_link_err_name(ENC_LINK_E_COUNT));
}

/* The hub clocks W = L rounded up to 128 (2026-10-25); the encoder's length is what it receives. */
static void test_wire_len(void)
{
    TEST_ASSERT_EQUAL_UINT32(1024, enc_link_wire_len(1));
    TEST_ASSERT_EQUAL_UINT32(5888, enc_link_wire_len(8));
    TEST_ASSERT_EQUAL_UINT32(11648, enc_link_wire_len(16));
    TEST_ASSERT_EQUAL_UINT32(0, enc_link_wire_len(17));
    TEST_ASSERT_EQUAL_UINT32(0, ENC_LINK_MAX_XFER % ENC_LINK_WIRE_ALIGN); /* the encoder queues MAX_XFER */
    for (unsigned c = 1; c <= ENC_LINK_MAX_CHANNELS; c++) {
        const size_t w = enc_link_wire_len(c);
        TEST_ASSERT_EQUAL_UINT32(0, w % ENC_LINK_WIRE_ALIGN);
        TEST_ASSERT_TRUE(w >= enc_link_xfer_len(c));
        TEST_ASSERT_TRUE(w - enc_link_xfer_len(c) < ENC_LINK_WIRE_ALIGN);
        TEST_ASSERT_TRUE(w <= ENC_LINK_MAX_XFER);
    }
    /* A 16-channel block sealed as before arrives with W bytes (zero tail) and parses. */
    const size_t L = enc_link_xfer_len(16), W = enc_link_wire_len(16);
    memset(s_frame, 0, sizeof s_frame);
    enc_link_a2b_hdr_t h = {.type = ENC_A2B_PCM, .channels = 16, .frames = ENC_LINK_BLOCK_FRAMES, .seq = 3,
                            .session = 9, .payload_len = (uint16_t)(16 * ENC_LINK_CHANNEL_BYTES)};
    TEST_ASSERT_EQUAL_UINT32(L, enc_link_a2b_seal(s_frame, L, &h));
    enc_link_a2b_hdr_t g;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, W, &g, NULL));
    TEST_ASSERT_EQUAL_UINT32(3, g.seq);
    /* The encoder may fill a reply up to W: the hub must parse replies with W, not L. */
    memset(s_frame, 0, sizeof s_frame);
    enc_link_b2a_hdr_t rh = {.type = ENC_B2A_PATTERN, .state = ENC_B_STATE_RUNNING, .boot_id = 0x4242, .seq = 1,
                             .session = 9, .payload_len = (uint16_t)enc_link_payload_room(W)};
    enc_link_pattern_fill(enc_link_payload(s_frame), rh.payload_len, ENC_LINK_PATTERN_SEED_B, rh.seq);
    TEST_ASSERT_EQUAL_UINT32(W, enc_link_b2a_seal(s_frame, W, &rh));
    enc_link_b2a_hdr_t gr;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, W, &gr, NULL));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_LENGTH, enc_link_b2a_parse(s_frame, L, &gr, NULL));
}

/* ---- hub -> encoder blocks ---------------------------------------------------------------- */

static void test_a2b_round_trip(void)
{
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_a2b_hdr_t h = pcm_hdr(8);
    uint8_t *pl = enc_link_payload(s_frame);
    for (unsigned i = 0; i < h.payload_len; i++) {
        pl[i] = (uint8_t)(i * 7u + 3u);
    }
    size_t n = enc_link_a2b_seal(s_frame, sizeof(s_frame), &h);
    TEST_ASSERT_EQUAL_UINT32(48 + 5760 + 4, n);
    TEST_ASSERT_EQUAL_UINT8('E', s_frame[0]);
    TEST_ASSERT_EQUAL_UINT8('A', s_frame[1]);

    enc_link_a2b_hdr_t g;
    const uint8_t *gp = NULL;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, enc_link_xfer_len(8), &g, &gp));
    TEST_ASSERT_EQUAL_PTR(pl, gp);
    TEST_ASSERT_EQUAL_UINT8(1, g.version);
    TEST_ASSERT_EQUAL_UINT8(48, g.hdr_len);
    TEST_ASSERT_EQUAL_UINT8(h.type, g.type);
    TEST_ASSERT_EQUAL_UINT8(h.channels, g.channels);
    TEST_ASSERT_EQUAL_UINT16(h.frames, g.frames);
    TEST_ASSERT_EQUAL_HEX32(h.seq, g.seq);
    TEST_ASSERT_EQUAL_HEX16(h.session, g.session);
    TEST_ASSERT_EQUAL_HEX16(h.flags, g.flags);
    TEST_ASSERT_EQUAL_UINT16(h.payload_len, g.payload_len);
    TEST_ASSERT_EQUAL_HEX16(h.active_mask, g.active_mask);
    TEST_ASSERT_EQUAL_UINT16(h.bitrate_kbps, g.bitrate_kbps);
    TEST_ASSERT_EQUAL_UINT8(h.complexity, g.complexity);
    TEST_ASSERT_EQUAL_UINT8(h.frame_blocks, g.frame_blocks);
    TEST_ASSERT_EQUAL_HEX64(h.pos, g.pos);
    TEST_ASSERT_EQUAL_HEX64(h.pts_us, g.pts_us);
    TEST_ASSERT_EQUAL_HEX32(h.ack_b_seq, g.ack_b_seq);
    /* Little-endian on the wire. */
    TEST_ASSERT_EQUAL_HEX8(0x04, s_frame[8]);
    TEST_ASSERT_EQUAL_HEX8(0x01, s_frame[11]);
    TEST_ASSERT_EQUAL_HEX8(0x88, s_frame[24]);

    /* Does not fit: 0, nothing promised about the buffer. */
    TEST_ASSERT_EQUAL_UINT32(0, enc_link_a2b_seal(s_frame2, 48 + 5760 + 3, &h));
}

static void test_a2b_idle_and_16(void)
{
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_a2b_hdr_t h = {.type = ENC_A2B_IDLE, .channels = 16, .seq = 9, .session = 1};
    TEST_ASSERT_EQUAL_UINT32(52, enc_link_a2b_seal(s_frame, sizeof(s_frame), &h));
    enc_link_a2b_hdr_t g;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, enc_link_xfer_len(16), &g, NULL));
    TEST_ASSERT_EQUAL_UINT8(16, g.channels);

    TEST_ASSERT_EQUAL_UINT32(48 + 11520 + 4, make_pattern_block(s_frame, 16, 77));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, enc_link_xfer_len(16), &g, NULL));
}

static void test_a2b_errors(void)
{
    enc_link_a2b_hdr_t g;
    const size_t L = enc_link_xfer_len(8);

    memset(s_frame, 0, L);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_MAGIC, enc_link_a2b_parse(s_frame, L, &g, NULL));
    memset(s_frame, 0xFF, L);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_MAGIC, enc_link_a2b_parse(s_frame, L, &g, NULL));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_SHORT, enc_link_a2b_parse(s_frame, 51, &g, NULL));

    make_pattern_block(s_frame, 8, 5);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, L, &g, NULL));
    /* A reply is not a block. */
    s_frame[1] = 'B';
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_MAGIC, enc_link_a2b_parse(s_frame, L, &g, NULL));
    s_frame[1] = 'A';
    /* One bit anywhere in header or payload: CRC. */
    s_frame[100] ^= 0x10;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_CRC, enc_link_a2b_parse(s_frame, L, &g, NULL));
    s_frame[100] ^= 0x10;
    s_frame[30] ^= 0x01;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_CRC, enc_link_a2b_parse(s_frame, L, &g, NULL));
    s_frame[30] ^= 0x01;
    /* The CRC itself. */
    s_frame[48 + 5760] ^= 0x80;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_CRC, enc_link_a2b_parse(s_frame, L, &g, NULL));
    s_frame[48 + 5760] ^= 0x80;
    /* Padding after the CRC is not checked (8 channels fill L exactly: look past it). */
    TEST_ASSERT_EQUAL_UINT32(48 + 5760 + 4, L);
    s_frame[L + 2] = 0x5A;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, L + 8, &g, NULL));
    s_frame[L + 2] = 0;
    /* The transaction was shorter than header + payload + CRC. */
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_LENGTH, enc_link_a2b_parse(s_frame, 48 + 5760 + 3, &g, NULL));

    s_frame[2] = 2;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_VERSION, enc_link_a2b_parse(s_frame, L, &g, NULL));
    s_frame[2] = 1;
    s_frame[3] = 47;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_HDR, enc_link_a2b_parse(s_frame, L, &g, NULL));
    s_frame[3] = 48;

    /* Format rules, each with a good CRC. */
    struct {
        size_t off;
        uint8_t val;
    } bad[] = {
        {5, 0},  /* channels 0 */
        {5, 17}, /* channels 17 */
        {6, 239}, /* frames 239 */
        {4, 3},  /* unknown type */
        {12, 0}, /* session 0 (with byte 13 below) */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        make_pattern_block(s_frame, 8, 5);
        s_frame[bad[i].off] = bad[i].val;
        if (bad[i].off == 12) {
            s_frame[13] = 0;
        }
        reseal(s_frame);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ENC_LINK_E_FORMAT, enc_link_a2b_parse(s_frame, L, &g, NULL), "format rule");
    }
    /* channels 7 with 8 channels of payload. */
    make_pattern_block(s_frame, 8, 5);
    s_frame[5] = 7;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_a2b_parse(s_frame, L, &g, NULL));
    /* IDLE with a payload. */
    make_pattern_block(s_frame, 8, 5);
    s_frame[4] = ENC_A2B_IDLE;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_a2b_parse(s_frame, L, &g, NULL));
}

/* A later version's longer header (fields added at the end) is read by a version-1 receiver. */
static void test_a2b_longer_header(void)
{
    const uint8_t extra = 8;
    make_pattern_block(s_frame2, 8, 42);
    memset(s_frame, 0, sizeof(s_frame));
    memcpy(s_frame, s_frame2, 48);
    memset(s_frame + 48, 0xEE, extra);
    memcpy(s_frame + 48 + extra, s_frame2 + 48, 5760);
    s_frame[3] = (uint8_t)(48 + extra);
    reseal(s_frame);
    enc_link_a2b_hdr_t g;
    const uint8_t *pl;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, enc_link_xfer_len(8) + extra, &g, &pl));
    TEST_ASSERT_EQUAL_UINT8(56, g.hdr_len);
    TEST_ASSERT_EQUAL_PTR(s_frame + 56, pl);
    TEST_ASSERT_EQUAL_UINT32(0, enc_link_pattern_check(pl, 5760, ENC_LINK_PATTERN_SEED_A, 42, NULL));
}

/* ---- encoder -> hub replies --------------------------------------------------------------- */

static enc_link_b2a_hdr_t reply_hdr(void)
{
    enc_link_b2a_hdr_t h = {
        .type = ENC_B2A_OPUS,
        .state = ENC_B_STATE_RUNNING,
        .boot_id = 0x1234,
        .seq = 0xA0B0C0D0u,
        .session = 7,
        .flags = ENC_B2A_F_CARRY | ENC_B2A_F_ACK_VALID,
        .ack_a_seq = 99,
        .rx_bad = 3,
        .rx_gaps = 4,
        .enc_dropped = 5,
        .load_permille = 812,
    };
    return h;
}

static void test_b2a_records(void)
{
    const size_t L = enc_link_xfer_len(8);
    memset(s_frame, 0, sizeof(s_frame));
    uint8_t opus[ENC_LINK_OPUS_MAX];
    for (unsigned i = 0; i < sizeof(opus); i++) {
        opus[i] = (uint8_t)(i ^ 0x5Au);
    }
    uint8_t *pl = enc_link_payload(s_frame);
    const size_t room = enc_link_payload_room(L);
    TEST_ASSERT_EQUAL_UINT32(L - 52, room);
    size_t used = 0;
    unsigned n = 0;
    for (;;) {
        enc_link_rec_t r = {.channel = (uint8_t)(n % 16), .flags = (uint8_t)(n == 0 ? ENC_REC_F_RESTART : 0),
                            .len = (uint16_t)(300 + n), .first_seq = 4u * n, .pos = 960ull * n + 1, .data = opus};
        if (!enc_link_rec_put(pl, room, &used, &r)) {
            break;
        }
        n++;
    }
    /* 316 + n bytes each: 5760 / ~330 */
    TEST_ASSERT_EQUAL_UINT32(17, n);
    TEST_ASSERT_TRUE(used <= room);

    enc_link_b2a_hdr_t h = reply_hdr();
    h.payload_len = (uint16_t)used;
    h.n_records = (uint16_t)n;
    TEST_ASSERT_EQUAL_UINT32(48 + used + 4, enc_link_b2a_seal(s_frame, L, &h));
    TEST_ASSERT_EQUAL_UINT8('B', s_frame[1]);

    enc_link_b2a_hdr_t g;
    const uint8_t *gp;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &g, &gp));
    TEST_ASSERT_EQUAL_UINT8(ENC_B2A_OPUS, g.type);
    TEST_ASSERT_EQUAL_UINT8(ENC_B_STATE_RUNNING, g.state);
    TEST_ASSERT_EQUAL_HEX16(0x1234, g.boot_id);
    TEST_ASSERT_EQUAL_HEX32(0xA0B0C0D0u, g.seq);
    TEST_ASSERT_EQUAL_UINT16(7, g.session);
    TEST_ASSERT_EQUAL_HEX16(ENC_B2A_F_CARRY | ENC_B2A_F_ACK_VALID, g.flags);
    TEST_ASSERT_EQUAL_UINT16(n, g.n_records);
    TEST_ASSERT_EQUAL_UINT32(99, g.ack_a_seq);
    TEST_ASSERT_EQUAL_UINT32(3, g.rx_bad);
    TEST_ASSERT_EQUAL_UINT32(4, g.rx_gaps);
    TEST_ASSERT_EQUAL_UINT32(5, g.enc_dropped);
    TEST_ASSERT_EQUAL_UINT16(812, g.load_permille);

    enc_link_rec_iter_t it;
    enc_link_rec_iter_init(&it, gp, &g);
    enc_link_rec_t r;
    unsigned k = 0;
    while (enc_link_rec_next(&it, &r)) {
        TEST_ASSERT_EQUAL_UINT8(k % 16, r.channel);
        TEST_ASSERT_EQUAL_UINT8(k == 0 ? ENC_REC_F_RESTART : 0, r.flags);
        TEST_ASSERT_EQUAL_UINT16(300 + k, r.len);
        TEST_ASSERT_EQUAL_UINT32(4u * k, r.first_seq);
        TEST_ASSERT_EQUAL_UINT64(960ull * k + 1, r.pos);
        TEST_ASSERT_EQUAL_MEMORY(opus, r.data, r.len);
        k++;
    }
    TEST_ASSERT_EQUAL_UINT32(n, k);

    /* Invalid records are refused by the packer. */
    used = 0;
    enc_link_rec_t bad = {.channel = 16, .len = 10, .data = opus};
    TEST_ASSERT_FALSE(enc_link_rec_put(pl, room, &used, &bad));
    bad.channel = 0;
    bad.len = 0;
    TEST_ASSERT_FALSE(enc_link_rec_put(pl, room, &used, &bad));
    bad.len = ENC_LINK_OPUS_MAX + 1;
    TEST_ASSERT_FALSE(enc_link_rec_put(pl, room, &used, &bad));
    bad.len = ENC_LINK_OPUS_MAX;
    TEST_ASSERT_TRUE(enc_link_rec_put(pl, room, &used, &bad));
    TEST_ASSERT_FALSE(enc_link_rec_put(pl, 16 + 1274, &(size_t){0}, &bad));
    TEST_ASSERT_EQUAL_UINT32(16 + 1275, used);
}

static size_t one_record_reply(uint8_t *f, uint16_t len)
{
    static const uint8_t opus[64] = {1, 2, 3};
    memset(f, 0, ENC_LINK_MAX_XFER);
    size_t used = 0;
    enc_link_rec_t r = {.channel = 3, .len = len, .first_seq = 8, .pos = 1920, .data = opus};
    TEST_ASSERT_TRUE(enc_link_rec_put(enc_link_payload(f), 1000, &used, &r));
    enc_link_b2a_hdr_t h = reply_hdr();
    h.payload_len = (uint16_t)used;
    h.n_records = 1;
    return enc_link_b2a_seal(f, ENC_LINK_MAX_XFER, &h);
}

static void test_b2a_errors(void)
{
    enc_link_b2a_hdr_t g;
    const size_t L = 1024;
    one_record_reply(s_frame, 40);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* A block is not a reply. */
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_MAGIC, enc_link_a2b_parse(s_frame, L, &(enc_link_a2b_hdr_t){0}, NULL));

    /* n_records says 2, the payload holds 1. */
    s_frame[18] = 2;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* n_records 0 with a payload left over. */
    s_frame[18] = 0;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* A record's channel 16. */
    one_record_reply(s_frame, 40);
    s_frame[48] = 16;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* A record's len longer than the payload. */
    one_record_reply(s_frame, 40);
    s_frame[48 + 2] = 41;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* A record's len 0. */
    one_record_reply(s_frame, 40);
    s_frame[48 + 2] = 0;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* boot_id 0. */
    one_record_reply(s_frame, 40);
    s_frame[6] = 0;
    s_frame[7] = 0;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));
    /* IDLE with records. */
    one_record_reply(s_frame, 40);
    s_frame[4] = ENC_B2A_IDLE;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_b2a_parse(s_frame, L, &g, NULL));

    /* A PATTERN reply filling the whole room, and an IDLE reply. */
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_b2a_hdr_t h = {.type = ENC_B2A_PATTERN, .boot_id = 1, .seq = 3};
    h.payload_len = (uint16_t)enc_link_payload_room(L);
    enc_link_pattern_fill(enc_link_payload(s_frame), h.payload_len, ENC_LINK_PATTERN_SEED_B, h.seq);
    TEST_ASSERT_EQUAL_UINT32(L, enc_link_b2a_seal(s_frame, L, &h));
    const uint8_t *pl;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &g, &pl));
    TEST_ASSERT_EQUAL_UINT32(0, enc_link_pattern_check(pl, g.payload_len, ENC_LINK_PATTERN_SEED_B, 3, NULL));
    enc_link_rec_iter_t it;
    enc_link_rec_t r;
    enc_link_rec_iter_init(&it, pl, &g);
    TEST_ASSERT_FALSE(enc_link_rec_next(&it, &r));

    h = (enc_link_b2a_hdr_t){.type = ENC_B2A_IDLE, .state = ENC_B_STATE_BOOT, .boot_id = 0xFFFF};
    TEST_ASSERT_EQUAL_UINT32(52, enc_link_b2a_seal(s_frame, L, &h));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &g, NULL));
    TEST_ASSERT_EQUAL_UINT8(ENC_B_STATE_BOOT, g.state);
}

/* ---- PCM ---------------------------------------------------------------------------------- */

static void test_pcm_round_trip(void)
{
    enum { CH = 16 };
    static int32_t tap[ENC_LINK_BLOCK_FRAMES * CH];
    static int32_t back[ENC_LINK_BLOCK_FRAMES];
    static float fl[ENC_LINK_BLOCK_FRAMES];
    for (unsigned i = 0; i < ENC_LINK_BLOCK_FRAMES; i++) {
        for (unsigned c = 0; c < CH; c++) {
            int32_t s24 = (int32_t)((i * 4099u + c * 7919u) & 0xFFFFFFu) - 0x800000;
            tap[i * CH + c] = (int32_t)((uint32_t)s24 << 8) | (int32_t)(c + 1); /* low byte must be dropped */
        }
    }
    tap[0] = INT32_MIN;              /* channel 0, frame 0: the most negative 24-bit value */
    tap[CH] = (int32_t)0x7FFFFF00;   /* channel 0, frame 1: the most positive */
    uint8_t *pl = enc_link_payload(s_frame);
    for (unsigned c = 0; c < CH; c++) {
        enc_link_pcm_put(pl, c, ENC_LINK_BLOCK_FRAMES, tap + c, CH);
    }
    /* Planar, little-endian: channel 1's sample 0 at 720. */
    const int32_t s = tap[1] >> 8;
    TEST_ASSERT_EQUAL_HEX8((uint8_t)s, pl[720]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(s >> 16), pl[722]);

    for (unsigned c = 0; c < CH; c++) {
        enc_link_pcm_get(pl, c, ENC_LINK_BLOCK_FRAMES, back);
        for (unsigned i = 0; i < ENC_LINK_BLOCK_FRAMES; i++) {
            TEST_ASSERT_EQUAL_HEX32((uint32_t)tap[i * CH + c] & 0xFFFFFF00u, (uint32_t)back[i]);
        }
    }
    enc_link_pcm_get_float(pl, 0, ENC_LINK_BLOCK_FRAMES, fl);
    TEST_ASSERT_EQUAL_FLOAT(-1.0f, fl[0]);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1.0f - 1.0f / 8388608.0f, fl[1]);
    enc_link_pcm_get(pl, 0, 2, back);
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, back[0]);
}

/* ---- stereo (added 2026-10-30, ADR-0036, docs/p4-enc.md section 12) ------------------------- */

/* The bytes of the addition: block 44-47, reply 39-47, the record flag; zeros = today's mono frames. */
static void test_stereo_bytes(void)
{
    const size_t L = enc_link_xfer_len(16);
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_a2b_hdr_t h = pcm_hdr(16);
    h.active_mask = 0x1FFF; /* 13 streams; link channels 13..15 carry the right channels */
    h.stereo_mask = 0x0005; /* streams 1 and 3 */
    h.right_base = 13;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
    TEST_ASSERT_EQUAL_UINT32(48 + 11520 + 4, enc_link_a2b_seal(s_frame, sizeof(s_frame), &h));
    TEST_ASSERT_EQUAL_HEX8(0x05, s_frame[44]);
    TEST_ASSERT_EQUAL_HEX8(0x00, s_frame[45]);
    TEST_ASSERT_EQUAL_HEX8(13, s_frame[46]);
    TEST_ASSERT_EQUAL_HEX8(0x00, s_frame[47]);
    enc_link_a2b_hdr_t g;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, L, &g, NULL));
    TEST_ASSERT_EQUAL_HEX16(0x0005, g.stereo_mask);
    TEST_ASSERT_EQUAL_UINT8(13, g.right_base);
    TEST_ASSERT_EQUAL_INT(13, enc_link_stereo_right(&g, 0));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&g, 1));
    TEST_ASSERT_EQUAL_INT(14, enc_link_stereo_right(&g, 2));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&g, 13));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&g, 16));

    /* A mono block (every block before S2, every older hub): bytes 44-47 zero, every channel mono. */
    h = pcm_hdr(8);
    TEST_ASSERT_EQUAL_UINT32(48 + 5760 + 4, enc_link_a2b_seal(s_frame, sizeof(s_frame), &h));
    TEST_ASSERT_EQUAL_HEX32(0, (uint32_t)s_frame[44] | s_frame[45] | s_frame[46] | s_frame[47]);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, enc_link_xfer_len(8), &g, NULL));
    TEST_ASSERT_EQUAL_HEX16(0, g.stereo_mask);
    for (unsigned c = 0; c < ENC_LINK_MAX_CHANNELS; c++) {
        TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&g, c));
    }
    /* right_base without a stereo bit is ignored, whatever it says. */
    s_frame[46] = 200;
    reseal(s_frame);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, enc_link_xfer_len(8), &g, NULL));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&g, 0));

    /* The reply: stereo_max at 39, stereo_cost_x10 at 40, 41-47 zero; zeros from an older encoder. */
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_b2a_hdr_t rh = reply_hdr();
    rh.queue_depth = 2;
    rh.stereo_max = 4;
    rh.stereo_cost_x10 = 17;
    static const uint8_t opus[8] = {0xfc, 1, 2, 3, 4, 5, 6, 7}; /* TOC 0xfc: CELT FB 20 ms, stereo */
    size_t used = 0;
    enc_link_rec_t r = {.channel = 2, .flags = ENC_REC_F_RESTART | ENC_REC_F_STEREO, .len = 8, .first_seq = 4,
                        .pos = 960, .data = opus};
    TEST_ASSERT_TRUE(enc_link_rec_put(enc_link_payload(s_frame), 1000, &used, &r));
    rh.payload_len = (uint16_t)used;
    rh.n_records = 1;
    TEST_ASSERT_EQUAL_UINT32(48 + 24 + 4, enc_link_b2a_seal(s_frame, L, &rh));
    TEST_ASSERT_EQUAL_UINT8(2, s_frame[38]);
    TEST_ASSERT_EQUAL_UINT8(4, s_frame[39]);
    TEST_ASSERT_EQUAL_UINT8(17, s_frame[40]);
    for (unsigned i = 41; i < 48; i++) {
        TEST_ASSERT_EQUAL_HEX8(0, s_frame[i]);
    }
    TEST_ASSERT_EQUAL_HEX8(0x03, s_frame[48 + 1]);
    enc_link_b2a_hdr_t gr;
    const uint8_t *pl;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &gr, &pl));
    TEST_ASSERT_EQUAL_UINT8(4, gr.stereo_max);
    TEST_ASSERT_EQUAL_UINT8(17, gr.stereo_cost_x10);
    enc_link_rec_iter_t it;
    enc_link_rec_iter_init(&it, pl, &gr);
    enc_link_rec_t back;
    TEST_ASSERT_TRUE(enc_link_rec_next(&it, &back));
    TEST_ASSERT_EQUAL_HEX8(ENC_REC_F_RESTART | ENC_REC_F_STEREO, back.flags);
    TEST_ASSERT_EQUAL_UINT8(2, back.channel);

    rh = reply_hdr();
    rh.type = ENC_B2A_IDLE;
    TEST_ASSERT_EQUAL_UINT32(52, enc_link_b2a_seal(s_frame, L, &rh));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &gr, NULL));
    TEST_ASSERT_EQUAL_UINT8(0, gr.stereo_max);
    TEST_ASSERT_EQUAL_UINT8(0, gr.stereo_cost_x10);
}

static void test_stereo_layout_rules(void)
{
    enc_link_a2b_hdr_t h = pcm_hdr(8);
    h.active_mask = 0x003F;
    h.stereo_mask = 0x0003;
    h.right_base = 6;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
    TEST_ASSERT_EQUAL_INT(6, enc_link_stereo_right(&h, 0));
    TEST_ASSERT_EQUAL_INT(7, enc_link_stereo_right(&h, 1));
    TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&h, 2));
    /* A sleeping stereo stream keeps its layout (stereo without active is fine). */
    h.active_mask = 0x003C;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));

    struct {
        uint8_t channels;
        uint16_t active, stereo;
        uint8_t base;
    } bad[] = {
        {8, 0x0001, 0x0001, 8},  /* the right channel at channels */
        {8, 0x0003, 0x0003, 7},  /* the second right channel past the end */
        {8, 0x0000, 0x0100, 7},  /* a stereo channel at channels */
        {8, 0x0001, 0x0003, 1},  /* a stereo channel is a right channel */
        {8, 0x0081, 0x0001, 7},  /* a right channel is active */
        {16, 0x00FF, 0x01FF, 7}, /* 9 pairs do not fit 16 channels */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        h = pcm_hdr(bad[i].channels);
        h.active_mask = bad[i].active;
        h.stereo_mask = bad[i].stereo;
        h.right_base = bad[i].base;
        TEST_ASSERT_FALSE_MESSAGE(enc_link_stereo_ok(&h), "stereo layout rule");
        /* The seal does not check; the encoder's parse refuses the block. */
        memset(s_frame, 0, sizeof(s_frame));
        TEST_ASSERT_TRUE(enc_link_a2b_seal(s_frame, sizeof(s_frame), &h) > 0);
        enc_link_a2b_hdr_t g;
        TEST_ASSERT_EQUAL_INT_MESSAGE(ENC_LINK_E_FORMAT,
                                      enc_link_a2b_parse(s_frame, enc_link_xfer_len(bad[i].channels), &g, NULL),
                                      "stereo layout parse");
    }
    /* Eight pairs fill 16 channels exactly. */
    h = pcm_hdr(16);
    h.active_mask = 0x00FF;
    h.stereo_mask = 0x00FF;
    h.right_base = 8;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
    TEST_ASSERT_EQUAL_INT(15, enc_link_stereo_right(&h, 7));
}

static void test_stereo_place(void)
{
    uint8_t base = 0xAA;
    TEST_ASSERT_TRUE(enc_link_stereo_place(16, 0x1FFF, 0x0007, &base));
    TEST_ASSERT_EQUAL_UINT8(13, base);
    TEST_ASSERT_TRUE(enc_link_stereo_place(16, 0x00FF, 0x0003, &base));
    TEST_ASSERT_EQUAL_UINT8(14, base);
    TEST_ASSERT_TRUE(enc_link_stereo_place(16, 0xC0FF, 0x0001, &base)); /* streams 15 and 16 in use */
    TEST_ASSERT_EQUAL_UINT8(13, base);
    TEST_ASSERT_TRUE(enc_link_stereo_place(16, 0xA0FF, 0x0003, &base)); /* the highest free run of two: 11-12 */
    TEST_ASSERT_EQUAL_UINT8(11, base);
    TEST_ASSERT_TRUE(enc_link_stereo_place(16, 0x0000, 0x0002, &base)); /* a stereo stream counts as a stream */
    TEST_ASSERT_EQUAL_UINT8(15, base);
    TEST_ASSERT_TRUE(enc_link_stereo_place(8, 0x00FF, 0x0000, &base));
    TEST_ASSERT_EQUAL_UINT8(0, base);
    base = 0xAA;
    TEST_ASSERT_FALSE(enc_link_stereo_place(16, 0x7FFF, 0x0003, &base)); /* one free channel for two */
    TEST_ASSERT_FALSE(enc_link_stereo_place(8, 0x0100, 0x0001, &base));  /* a stream at channels */
    TEST_ASSERT_FALSE(enc_link_stereo_place(17, 0x0001, 0x0001, &base));
    TEST_ASSERT_FALSE(enc_link_stereo_place(16, 0x01FF, 0x01FF, &base)); /* 9 pairs */
    TEST_ASSERT_EQUAL_UINT8(0xAA, base);

    /* Every placement it finds is a valid layout with every stream active. */
    uint32_t s = 0xC0FFEEu;
    for (unsigned n = 0; n < 20000; n++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        const uint8_t channels = (uint8_t)(1u + s % 16u);
        const uint16_t streams = (uint16_t)(s >> 8);
        const uint16_t stereo = (uint16_t)(streams & (s >> 3) & (s >> 17));
        enc_link_a2b_hdr_t h = pcm_hdr(channels);
        if (enc_link_stereo_place(channels, streams, stereo, &h.right_base)) {
            h.active_mask = streams;
            h.stereo_mask = stereo;
            TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
        }
    }
}

/* Added 2026-10-31 (section 12 "Free right channels and the encoder's room"): the bench's layout of 2026-10-31 (m1st2:
 * a stereo version takes the next version's USB channel, that version off) as the vector of the section. */
static void test_stereo_free_bytes(void)
{
    const size_t L = enc_link_xfer_len(16);
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_a2b_hdr_t h = pcm_hdr(16);
    h.active_mask = 0xFF5F; /* 14 streams: streams 6 and 8 are off (link channels 5 and 7 free) */
    h.stereo_mask = 0x0050; /* streams 5 and 7 */
    uint8_t base = 0xAA, flags = 0xAA;
    TEST_ASSERT_FALSE(enc_link_stereo_place(16, h.active_mask, h.stereo_mask, &base)); /* no run of two: mono before */
    TEST_ASSERT_FALSE(enc_link_stereo_place_free(16, h.active_mask, h.stereo_mask, false, &base, &flags));
    TEST_ASSERT_EQUAL_UINT8(0xAA, base);
    TEST_ASSERT_EQUAL_UINT8(0xAA, flags);
    TEST_ASSERT_TRUE(enc_link_stereo_place_free(16, h.active_mask, h.stereo_mask, true, &base, &flags));
    TEST_ASSERT_EQUAL_UINT8(5, base);
    TEST_ASSERT_EQUAL_HEX8(ENC_A2B_ST_RIGHT_FREE, flags);
    h.right_base = base;
    h.stereo_flags = flags;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
    TEST_ASSERT_EQUAL_UINT32(48 + 11520 + 4, enc_link_a2b_seal(s_frame, sizeof(s_frame), &h));
    TEST_ASSERT_EQUAL_HEX8(0x50, s_frame[44]);
    TEST_ASSERT_EQUAL_HEX8(0x00, s_frame[45]);
    TEST_ASSERT_EQUAL_HEX8(5, s_frame[46]);
    TEST_ASSERT_EQUAL_HEX8(0x01, s_frame[47]);
    enc_link_a2b_hdr_t g;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_a2b_parse(s_frame, L, &g, NULL));
    TEST_ASSERT_EQUAL_HEX8(ENC_A2B_ST_RIGHT_FREE, g.stereo_flags);
    TEST_ASSERT_EQUAL_INT(5, enc_link_stereo_right(&g, 4)); /* stream 5: left 4, right 5 */
    TEST_ASSERT_EQUAL_INT(7, enc_link_stereo_right(&g, 6)); /* stream 7: left 6, right 7 */
    TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, enc_link_stereo_right(&g, 5));

    /* A block whose stereo_mask lost stream 5 for a block (net_mcast took it out): stream 7's right is the first free
     * channel from right_base, link channel 5 (both ends count the same way). */
    g.stereo_mask = 0x0040;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&g));
    TEST_ASSERT_EQUAL_INT(5, enc_link_stereo_right(&g, 6));

    /* A run is still sent as a run (flags 0, the bytes of 2026-10-30) when there is one. */
    TEST_ASSERT_TRUE(enc_link_stereo_place_free(16, 0x1FFF, 0x0005, true, &base, &flags));
    TEST_ASSERT_EQUAL_UINT8(14, base);
    TEST_ASSERT_EQUAL_HEX8(0, flags);

    /* Unknown stereo_flags bits, or too few free channels from right_base: bad blocks. */
    h.stereo_flags = 0x03;
    enc_link_a2b_seal(s_frame, sizeof(s_frame), &h);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_E_FORMAT, enc_link_a2b_parse(s_frame, L, &g, NULL));
    h.stereo_flags = ENC_A2B_ST_RIGHT_FREE;
    h.right_base = 6; /* only link channel 7 is free from 6 up: one channel for two */
    TEST_ASSERT_FALSE(enc_link_stereo_ok(&h));
    h.stereo_mask = 0;
    h.stereo_flags = 0x80;
    TEST_ASSERT_FALSE(enc_link_stereo_ok(&h)); /* even without a stereo stream */
    h.stereo_flags = ENC_A2B_ST_RIGHT_FREE;
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));

    /* The reply: stereo_room_x10 at 41, stereo_caps at 42, 43-47 zero; zeros from an older encoder. */
    memset(s_frame, 0, sizeof(s_frame));
    enc_link_b2a_hdr_t rh = reply_hdr();
    rh.type = ENC_B2A_IDLE;
    rh.stereo_max = 2;
    rh.stereo_cost_x10 = 18;
    rh.stereo_room_x10 = 90;
    rh.stereo_caps = ENC_B2A_CAP_RIGHT_FREE;
    TEST_ASSERT_EQUAL_UINT32(52, enc_link_b2a_seal(s_frame, L, &rh));
    TEST_ASSERT_EQUAL_UINT8(2, s_frame[39]);
    TEST_ASSERT_EQUAL_UINT8(18, s_frame[40]);
    TEST_ASSERT_EQUAL_UINT8(90, s_frame[41]);
    TEST_ASSERT_EQUAL_HEX8(0x01, s_frame[42]);
    for (unsigned i = 43; i < 48; i++) {
        TEST_ASSERT_EQUAL_HEX8(0, s_frame[i]);
    }
    enc_link_b2a_hdr_t gr;
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &gr, NULL));
    TEST_ASSERT_EQUAL_UINT8(90, gr.stereo_room_x10);
    TEST_ASSERT_EQUAL_HEX8(ENC_B2A_CAP_RIGHT_FREE, gr.stereo_caps);
    rh = reply_hdr();
    rh.type = ENC_B2A_IDLE;
    enc_link_b2a_seal(s_frame, L, &rh);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(s_frame, L, &gr, NULL));
    TEST_ASSERT_EQUAL_UINT8(0, gr.stereo_room_x10);
    TEST_ASSERT_EQUAL_UINT8(0, gr.stereo_caps);
}

/* Free placement: whenever enough channels are free it places, and every placement is a valid layout whose right
 * channels are distinct, free and below channels. */
static void test_stereo_place_free_random(void)
{
    uint32_t s = 0xBADC0DEu;
    unsigned placed = 0, free_ones = 0;
    for (unsigned n = 0; n < 50000; n++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        const uint8_t channels = (uint8_t)(1u + s % 16u);
        const uint16_t streams = (uint16_t)((s >> 8) & ((1u << channels) - 1u));
        const uint16_t stereo = (uint16_t)(streams & (s >> 3) & (s >> 17));
        const unsigned k = (unsigned)__builtin_popcount(stereo);
        const unsigned nfree = channels - (unsigned)__builtin_popcount(streams);
        enc_link_a2b_hdr_t h = pcm_hdr(channels);
        uint8_t flags = 0;
        const bool ok = enc_link_stereo_place_free(channels, streams, stereo, true, &h.right_base, &flags);
        TEST_ASSERT_EQUAL(k <= nfree, ok);
        if (!ok) {
            continue;
        }
        placed++;
        free_ones += flags ? 1u : 0u;
        h.active_mask = streams;
        h.stereo_mask = stereo;
        h.stereo_flags = flags;
        TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
        uint16_t seen = 0;
        for (unsigned c = 0; c < ENC_LINK_MAX_CHANNELS; c++) {
            const int r = enc_link_stereo_right(&h, c);
            if (stereo & (1u << c)) {
                TEST_ASSERT_TRUE(r >= 0 && r < (int)channels);
                TEST_ASSERT_FALSE((streams | seen) & (1u << r));
                seen |= (uint16_t)(1u << r);
            } else {
                TEST_ASSERT_EQUAL_INT(ENC_LINK_STEREO_NONE, r);
            }
        }
    }
    TEST_ASSERT_TRUE(placed > 10000);
    TEST_ASSERT_TRUE(free_ones > 1000);
}

/* The encoder's room (K 1.8 as measured on the bench 2026-10-31, 9.0 mono encodes a core). */
static void test_stereo_room(void)
{
    unsigned u[2];
    enc_link_stereo_split(16, 0, 18, u);
    TEST_ASSERT_EQUAL_UINT(80, u[0]);
    TEST_ASSERT_EQUAL_UINT(80, u[1]);
    enc_link_stereo_split(12, 2, 18, u); /* one stereo stream a core */
    TEST_ASSERT_EQUAL_UINT(78, u[0]);
    TEST_ASSERT_EQUAL_UINT(78, u[1]);
    enc_link_stereo_split(0, 8, 18, u);
    TEST_ASSERT_EQUAL_UINT(72, u[0]);
    TEST_ASSERT_EQUAL_UINT(72, u[1]);
    enc_link_stereo_split(10, 1, 0, u); /* K not known: 2.0 */
    TEST_ASSERT_EQUAL_UINT(60, u[0]);
    TEST_ASSERT_EQUAL_UINT(60, u[1]);
    enc_link_stereo_split(0, 3, 41, u); /* outside 10..40: 2.0 */
    TEST_ASSERT_EQUAL_UINT(40, u[0]);
    TEST_ASSERT_EQUAL_UINT(20, u[1]);

    /* the bench's runs of 2026-10-31: m1r8 8 stereo of 8; m1st2 / m1r2 2 stereo of 14 */
    TEST_ASSERT_EQUAL_UINT(8, enc_link_stereo_fit(8, 18, 90, 16));
    TEST_ASSERT_EQUAL_UINT(2, enc_link_stereo_fit(14, 18, 90, 16)); /* link channels: 14 + 2 = 16 */
    TEST_ASSERT_EQUAL_UINT(4, enc_link_stereo_fit(12, 18, 90, 16)); /* 4: 76 a core; link channels 12 + 4 = 16 */
    TEST_ASSERT_EQUAL_UINT(5, enc_link_stereo_fit(11, 18, 90, 16)); /* 5: 76 a core; link channels 11 + 5 = 16 */
    TEST_ASSERT_EQUAL_UINT(0, enc_link_stereo_fit(16, 18, 90, 16)); /* no link channel for a right side */
    TEST_ASSERT_EQUAL_UINT(1, enc_link_stereo_fit(15, 18, 90, 16));
    TEST_ASSERT_EQUAL_UINT(3, enc_link_stereo_fit(8, 40, 90, 16));  /* K 4.0: 3 = 90 on the worse core, 4 = 100 */
    TEST_ASSERT_EQUAL_UINT(0, enc_link_stereo_fit(8, 18, 0, 16));   /* no room rule */
    TEST_ASSERT_EQUAL_UINT(0, enc_link_stereo_fit(0, 18, 90, 16));
    TEST_ASSERT_EQUAL_UINT(0, enc_link_stereo_fit(9, 18, 90, 8));   /* more streams than channels */

    /* fit is the most k: k fits, k + 1 does not or hits a limit; and a stream that leaves never takes stereo away */
    for (unsigned n = 0; n <= 16; n++) {
        for (unsigned k10 = 10; k10 <= 40; k10++) {
            for (unsigned room = 80; room <= 160; room += 5) {
                const unsigned k = enc_link_stereo_fit(n, k10, room, 16);
                TEST_ASSERT_TRUE(k <= n && k <= ENC_LINK_STEREO_MAX && n + k <= 16);
                if (k > 0) {
                    enc_link_stereo_split(n - k, k, k10, u);
                    TEST_ASSERT_TRUE(u[0] <= room);
                }
                if (k < n && k < ENC_LINK_STEREO_MAX && n + k + 1 <= 16) {
                    enc_link_stereo_split(n - k - 1, k + 1, k10, u);
                    TEST_ASSERT_TRUE(u[0] > room);
                }
                if (n > 0) {
                    const unsigned fewer = enc_link_stereo_fit(n - 1, k10, room, 16);
                    TEST_ASSERT_TRUE(fewer >= (k < n - 1 ? k : n - 1));
                }
            }
        }
    }
}

/* The encoder's cores: mono frames as before (c % 2); with stereo, the units of enc_link_stereo_split(). */
static void test_stereo_cores(void)
{
    TEST_ASSERT_EQUAL_HEX16(0xAAAA, enc_link_stereo_cores(0xFFFF, 0, 18));
    TEST_ASSERT_EQUAL_HEX16(0x0000, enc_link_stereo_cores(0x5555, 0, 18)); /* as before: all on core 0 */
    /* the bench's m1st2: streams 5 and 7 stereo, 6 and 8 off: one stereo stream on each core (both on core 0 by c % 2) */
    const uint16_t c = enc_link_stereo_cores(0xFF5F, 0x0050, 18);
    TEST_ASSERT_TRUE(((c >> 4) & 1u) != ((c >> 6) & 1u));
    uint32_t s = 0x5EED5EEDu;
    for (unsigned n = 0; n < 20000; n++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        const uint16_t active = (uint16_t)s;
        const uint16_t stereo = (uint16_t)(active & (s >> 16) & (s >> 9));
        const unsigned k10 = 10u + (s >> 26) % 31u;
        const uint16_t core1 = enc_link_stereo_cores(active, stereo, k10);
        TEST_ASSERT_EQUAL_HEX16(0, core1 & (uint16_t)~active);
        if (stereo == 0) {
            TEST_ASSERT_EQUAL_HEX16(active & 0xAAAAu, core1);
            continue;
        }
        unsigned load[2] = {0, 0};
        for (unsigned ch = 0; ch < 16; ch++) {
            if (active & (1u << ch)) {
                load[(core1 >> ch) & 1u] += (stereo & (1u << ch)) ? k10 : 10u;
            }
        }
        unsigned u[2];
        const unsigned ns = (unsigned)__builtin_popcount(stereo);
        enc_link_stereo_split((unsigned)__builtin_popcount(active) - ns, ns, k10, u);
        TEST_ASSERT_EQUAL_UINT(u[0], load[0] > load[1] ? load[0] : load[1]);
        TEST_ASSERT_EQUAL_UINT(u[1], load[0] > load[1] ? load[1] : load[0]);
    }
}

static void test_stereo_capped_and_session(void)
{
    TEST_ASSERT_EQUAL_HEX16(0x0005, enc_link_stereo_capped(0x0B05, 2));
    TEST_ASSERT_EQUAL_HEX16(0x0000, enc_link_stereo_capped(0x0B05, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0B05, enc_link_stereo_capped(0x0B05, 5));
    TEST_ASSERT_EQUAL_HEX16(0x0B05, enc_link_stereo_capped(0x0B05, ENC_LINK_STEREO_MAX));

    /* The layout may change between blocks like active_mask: no new session, no restart (section 12). */
    enc_link_b_t b;
    enc_link_b_init(&b);
    enc_link_a2b_hdr_t h = {.type = ENC_A2B_IDLE, .channels = 16, .session = 3, .flags = ENC_A2B_F_SESSION_START};
    TEST_ASSERT_EQUAL_INT(ENC_B_NEW_SESSION, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h.flags = 0;
    h.seq = 1;
    h.stereo_mask = 0x0001;
    h.right_base = 15;
    TEST_ASSERT_EQUAL_INT(ENC_B_NEXT, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h.seq = 2;
    h.stereo_mask = 0;
    TEST_ASSERT_EQUAL_INT(ENC_B_NEXT, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    TEST_ASSERT_EQUAL_UINT32(1, b.st.sessions);
}

/* ---- pattern ------------------------------------------------------------------------------ */

static void test_pattern(void)
{
    enc_link_pattern_fill(s_frame, 5761, ENC_LINK_PATTERN_SEED_A, 12345);
    enc_link_pattern_check_t r;
    TEST_ASSERT_EQUAL_UINT32(0, enc_link_pattern_check(s_frame, 5761, ENC_LINK_PATTERN_SEED_A, 12345, &r));
    TEST_ASSERT_EQUAL_INT32(-1, r.first_bad);
    TEST_ASSERT_EQUAL_UINT32(0, r.bad_bits);

    s_frame[777] ^= 0x41;
    TEST_ASSERT_EQUAL_UINT32(1, enc_link_pattern_check(s_frame, 5761, ENC_LINK_PATTERN_SEED_A, 12345, &r));
    TEST_ASSERT_EQUAL_INT32(777, r.first_bad);
    TEST_ASSERT_EQUAL_UINT32(2, r.bad_bits);

    /* Another seq or seed: almost every byte differs. */
    TEST_ASSERT_TRUE(enc_link_pattern_check(s_frame, 5761, ENC_LINK_PATTERN_SEED_A, 12346, NULL) > 5000);
    TEST_ASSERT_TRUE(enc_link_pattern_check(s_frame, 5761, ENC_LINK_PATTERN_SEED_B, 12345, NULL) > 5000);

    /* Every bit toggles somewhere (no stuck line hides in the pattern). */
    enc_link_pattern_fill(s_frame, 720, ENC_LINK_PATTERN_SEED_B, 0);
    uint8_t ones = 0, zeros = 0;
    for (unsigned i = 0; i < 720; i++) {
        ones |= s_frame[i];
        zeros |= (uint8_t)~s_frame[i];
    }
    TEST_ASSERT_EQUAL_HEX8(0xFF, ones);
    TEST_ASSERT_EQUAL_HEX8(0xFF, zeros);
}

/* ---- hub tracker -------------------------------------------------------------------------- */

static enc_link_b2a_hdr_t good_reply(uint16_t boot, uint32_t seq, bool ack, uint32_t ack_seq)
{
    enc_link_b2a_hdr_t h = {.type = ENC_B2A_IDLE, .boot_id = boot, .seq = seq, .ack_a_seq = ack_seq};
    if (ack) {
        h.flags = ENC_B2A_F_ACK_VALID;
    }
    return h;
}

static void test_hub_tracker_start_and_ack(void)
{
    enc_link_a_t a;
    enc_link_a2b_hdr_t h;
    enc_link_a_init(&a, 8, 500);
    TEST_ASSERT_EQUAL_INT(ENC_A_ABSENT, a.state);

    /* Encoder not ready: the session's seq 0 block is numbered again until it is clocked. */
    for (int i = 0; i < 3; i++) {
        enc_link_a_next(&a, &h);
        TEST_ASSERT_EQUAL_UINT32(0, h.seq);
        TEST_ASSERT_EQUAL_UINT16(500, h.session);
        TEST_ASSERT_EQUAL_HEX16(ENC_A2B_F_SESSION_START, h.flags);
        enc_link_a_not_ready(&a);
    }
    TEST_ASSERT_EQUAL_UINT32(3, a.st.not_ready);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.sessions);

    /* Clocked: the reply was built before block 0 arrived (BOOT, no ack). */
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(0, h.seq);
    enc_link_b2a_hdr_t r = good_reply(77, 0, false, 0);
    TEST_ASSERT_TRUE(enc_link_a_sent(&a, ENC_LINK_OK, &r));
    TEST_ASSERT_EQUAL_INT(ENC_A_PRESENT, a.state);
    TEST_ASSERT_EQUAL_UINT32(0, a.st.ack_miss);

    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(1, h.seq);
    TEST_ASSERT_EQUAL_UINT16(500, h.session);
    TEST_ASSERT_EQUAL_HEX16(ENC_A2B_F_ACK_VALID, h.flags);
    TEST_ASSERT_EQUAL_UINT32(0, h.ack_b_seq);
    r = good_reply(77, 1, true, 0);
    TEST_ASSERT_FALSE(enc_link_a_sent(&a, ENC_LINK_OK, &r));
    TEST_ASSERT_EQUAL_UINT32(0, a.st.ack_miss);

    /* Block 2 not clocked; block 3's reply acks block 1 (the one before the last clocked block). */
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(2, h.seq);
    enc_link_a_not_ready(&a);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(3, h.seq);
    r = good_reply(77, 2, true, 1);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(0, a.st.ack_miss);

    /* Block 3 got lost on the way: the next reply still acks 1. */
    enc_link_a_next(&a, &h);
    r = good_reply(77, 3, true, 1);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.ack_miss);

    /* A bad reply, then a reply whose seq jumps by one. */
    enc_link_a_next(&a, &h);
    enc_link_a_sent(&a, ENC_LINK_E_CRC, NULL);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.replies_bad[ENC_LINK_E_CRC]);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(3, h.ack_b_seq); /* the last good reply */
    r = good_reply(77, 5, true, h.seq - 1u);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.reply_gaps);
    TEST_ASSERT_EQUAL_UINT32(5, a.st.replies_ok);
    TEST_ASSERT_EQUAL_UINT32(6, a.st.blocks);
}

static void test_hub_tracker_restart_absent_channels(void)
{
    enc_link_a_t a;
    enc_link_a2b_hdr_t h;
    enc_link_a_init(&a, 8, 0xFFFF);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT16(0xFFFF, h.session);
    enc_link_b2a_hdr_t r = good_reply(10, 0, false, 0);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    enc_link_a_next(&a, &h);
    r = good_reply(10, 1, true, 0);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);

    /* The encoder restarted (new boot_id): a new session, and the number skips 0. */
    enc_link_a_next(&a, &h);
    r = good_reply(11, 0, false, 0);
    TEST_ASSERT_TRUE(enc_link_a_sent(&a, ENC_LINK_OK, &r));
    TEST_ASSERT_EQUAL_UINT32(1, a.st.b_restarts);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT16(1, h.session);
    TEST_ASSERT_EQUAL_UINT32(0, h.seq);
    TEST_ASSERT_TRUE(h.flags & ENC_A2B_F_SESSION_START);
    r = good_reply(11, 1, false, 0);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(1, h.seq);
    TEST_ASSERT_FALSE(h.flags & ENC_A2B_F_SESSION_START);
    r = good_reply(11, 2, true, 0);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(0, a.st.ack_miss); /* the restart reply's missing ack is not counted */

    /* Absent: 19 misses keep it present, the 20th makes it absent (bad replies and B_READY high mix). */
    for (unsigned i = 0; i < ENC_LINK_ABSENT_BLOCKS - 1; i++) {
        enc_link_a_next(&a, &h);
        if (i & 1) {
            enc_link_a_not_ready(&a);
        } else {
            TEST_ASSERT_FALSE(enc_link_a_sent(&a, ENC_LINK_E_MAGIC, NULL));
        }
    }
    TEST_ASSERT_EQUAL_INT(ENC_A_PRESENT, a.state);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_TRUE(enc_link_a_sent(&a, ENC_LINK_E_MAGIC, NULL));
    TEST_ASSERT_EQUAL_INT(ENC_A_ABSENT, a.state);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.absent_events);

    /* Back (same boot_id): present again and a new session at the next block. */
    enc_link_a_next(&a, &h);
    const uint32_t before = h.seq;
    r = good_reply(11, 3, true, 0);
    TEST_ASSERT_TRUE(enc_link_a_sent(&a, ENC_LINK_OK, &r));
    TEST_ASSERT_EQUAL_INT(ENC_A_PRESENT, a.state);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_TRUE(before > 0);
    TEST_ASSERT_EQUAL_UINT32(0, h.seq);
    TEST_ASSERT_EQUAL_UINT16(2, h.session);
    r = good_reply(11, 4, true, before);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);

    /* Channel change: a new session with the new count. Same count: nothing. */
    enc_link_a_set_channels(&a, 8);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(1, h.seq);
    r = good_reply(11, 5, true, 0);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    enc_link_a_set_channels(&a, 16);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT8(16, h.channels);
    TEST_ASSERT_EQUAL_UINT16(3, h.session);
    TEST_ASSERT_EQUAL_UINT32(0, h.seq);
    TEST_ASSERT_EQUAL_UINT32(4, a.st.sessions);
}

/* An encoder that keeps two transactions queued (queue_depth 2, added 2026-10-25): each reply acks the block two
 * clocked blocks before it; the first two replies of a session are not checked. */
static void test_hub_tracker_queue_depth2(void)
{
    enc_link_a_t a;
    enc_link_a2b_hdr_t h;
    enc_link_a_init(&a, 16, 9);
    uint32_t rseq = 0;
    for (uint32_t s = 0; s < 6; s++) {
        enc_link_a_next(&a, &h);
        TEST_ASSERT_EQUAL_UINT32(s, h.seq);
        enc_link_b2a_hdr_t r = good_reply(3, rseq++, s >= 2, s >= 2 ? s - 2 : 0);
        r.queue_depth = 2;
        enc_link_a_sent(&a, ENC_LINK_OK, &r);
    }
    TEST_ASSERT_EQUAL_UINT32(0, a.st.ack_miss);

    /* Block 6 not clocked: block 7's reply acks 4 (two clocked blocks back: 5, 4). */
    enc_link_a_next(&a, &h);
    enc_link_a_not_ready(&a);
    enc_link_a_next(&a, &h);
    TEST_ASSERT_EQUAL_UINT32(7, h.seq);
    enc_link_b2a_hdr_t r = good_reply(3, rseq++, true, 4);
    r.queue_depth = 2;
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(0, a.st.ack_miss);

    /* Block 5 was lost: block 8's reply (two back: 5) still acks 4. */
    enc_link_a_next(&a, &h);
    r = good_reply(3, rseq++, true, 4);
    r.queue_depth = 2;
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.ack_miss);

    /* The same reply from a depth-1 encoder would be one block late; an unknown depth (3) is not checked. */
    enc_link_a_next(&a, &h);
    r = good_reply(3, rseq++, true, 7);
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(2, a.st.ack_miss);
    enc_link_a_next(&a, &h);
    r = good_reply(3, rseq++, true, 0);
    r.queue_depth = 3;
    enc_link_a_sent(&a, ENC_LINK_OK, &r);
    TEST_ASSERT_EQUAL_UINT32(2, a.st.ack_miss);

    /* queue_depth crosses the wire at offset 38. */
    static uint8_t f[ENC_LINK_MIN_XFER];
    enc_link_b2a_hdr_t w = {.type = ENC_B2A_IDLE, .boot_id = 5, .queue_depth = 2}, g;
    TEST_ASSERT_EQUAL_UINT32(52, enc_link_b2a_seal(f, sizeof f, &w));
    TEST_ASSERT_EQUAL_UINT8(2, f[38]);
    TEST_ASSERT_EQUAL_INT(ENC_LINK_OK, enc_link_b2a_parse(f, sizeof f, &g, NULL));
    TEST_ASSERT_EQUAL_UINT8(2, g.queue_depth);
}

/* ---- encoder tracker ---------------------------------------------------------------------- */

static enc_link_a2b_hdr_t blk(uint16_t session, uint32_t seq, uint16_t flags)
{
    enc_link_a2b_hdr_t h = {.type = ENC_A2B_IDLE, .channels = 8, .session = session, .seq = seq, .flags = flags};
    return h;
}

static void test_encoder_tracker(void)
{
    enc_link_b_t b;
    enc_link_b_init(&b);
    enc_link_b2a_hdr_t r = {0};
    enc_link_b_fill_reply(&b, &r);
    TEST_ASSERT_EQUAL_UINT16(0, r.session);
    TEST_ASSERT_EQUAL_HEX16(0, r.flags);

    enc_link_a2b_hdr_t h = blk(5, 0, ENC_A2B_F_SESSION_START);
    TEST_ASSERT_EQUAL_INT(ENC_B_NEW_SESSION, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h = blk(5, 1, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_NEXT, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h = blk(5, 4, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_GAP, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    TEST_ASSERT_EQUAL_UINT32(2, b.gap);
    h = blk(5, 4 + ENC_LINK_MAX_GAP_BLOCKS + 1, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_GAP, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    TEST_ASSERT_EQUAL_UINT32(ENC_LINK_MAX_GAP_BLOCKS, b.gap);
    h = blk(5, h.seq + ENC_LINK_MAX_GAP_BLOCKS + 2, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_RESTART, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    TEST_ASSERT_EQUAL_UINT32(ENC_LINK_MAX_GAP_BLOCKS + 1, b.gap);
    const uint32_t last = h.seq;
    h = blk(5, last, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_REPEAT, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h = blk(5, last - 3, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_REPEAT, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h = blk(5, last + 1, ENC_A2B_F_DISCONT);
    TEST_ASSERT_EQUAL_INT(ENC_B_RESTART, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    TEST_ASSERT_EQUAL_INT(ENC_B_BAD, enc_link_b_rx(&b, ENC_LINK_E_CRC, NULL));
    TEST_ASSERT_EQUAL_INT(ENC_B_BAD, enc_link_b_rx(&b, ENC_LINK_E_MAGIC, NULL));

    TEST_ASSERT_EQUAL_UINT32(2, b.st.rx_bad_total);
    TEST_ASSERT_EQUAL_UINT32(1, b.st.rx_bad[ENC_LINK_E_CRC]);
    TEST_ASSERT_EQUAL_UINT32(2 + ENC_LINK_MAX_GAP_BLOCKS + ENC_LINK_MAX_GAP_BLOCKS + 1, b.st.rx_gaps);
    TEST_ASSERT_EQUAL_UINT32(2, b.st.repeats);
    TEST_ASSERT_EQUAL_UINT32(2, b.st.restarts);
    TEST_ASSERT_EQUAL_UINT32(1, b.st.sessions);

    enc_link_b_fill_reply(&b, &r);
    TEST_ASSERT_EQUAL_UINT16(5, r.session);
    TEST_ASSERT_EQUAL_UINT32(last + 1, r.ack_a_seq); /* the last good block, not the bad ones after it */
    TEST_ASSERT_EQUAL_HEX16(ENC_B2A_F_ACK_VALID, r.flags);
    TEST_ASSERT_EQUAL_UINT32(2, r.rx_bad);

    /* Another session number, or another channel count, without SESSION_START: a new session too. */
    h = blk(6, 100, 0);
    TEST_ASSERT_EQUAL_INT(ENC_B_NEW_SESSION, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    h = blk(6, 101, 0);
    h.channels = 16;
    TEST_ASSERT_EQUAL_INT(ENC_B_NEW_SESSION, enc_link_b_rx(&b, ENC_LINK_OK, &h));
    /* seq wraps. */
    h = blk(6, 0xFFFFFFFFu, ENC_A2B_F_SESSION_START);
    h.channels = 16;
    enc_link_b_rx(&b, ENC_LINK_OK, &h);
    h.seq = 0;
    h.flags = 0;
    TEST_ASSERT_EQUAL_INT(ENC_B_NEXT, enc_link_b_rx(&b, ENC_LINK_OK, &h));

    /* The hub goes quiet: the session is dropped after ENC_LINK_ABSENT_BLOCKS ticks, once. */
    for (unsigned i = 0; i < ENC_LINK_ABSENT_BLOCKS - 1; i++) {
        TEST_ASSERT_FALSE(enc_link_b_tick_idle(&b));
    }
    TEST_ASSERT_TRUE(enc_link_b_tick_idle(&b));
    TEST_ASSERT_FALSE(enc_link_b_tick_idle(&b));
    enc_link_b_fill_reply(&b, &r);
    TEST_ASSERT_EQUAL_UINT16(0, r.session);
    h.seq = 1;
    TEST_ASSERT_EQUAL_INT(ENC_B_NEW_SESSION, enc_link_b_rx(&b, ENC_LINK_OK, &h));
}

/* ---- both ends over a simulated wire ------------------------------------------------------ */

static uint32_t s_rng = 0x12345678u;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/*
 * The hub sends PATTERN blocks, the encoder answers PATTERN replies, the wire flips bits in some
 * transactions and B_READY is high for some blocks. The counters of both ends must account for every one.
 */
static void test_wire_simulation(void)
{
    static uint8_t mosi[ENC_LINK_MAX_XFER], miso[ENC_LINK_MAX_XFER], next_reply[ENC_LINK_MAX_XFER];
    const uint8_t channels = 8;
    const size_t L = enc_link_xfer_len(channels);
    enc_link_a_t a;
    enc_link_b_t b;
    enc_link_a_init(&a, channels, 1);
    enc_link_b_init(&b);
    uint32_t b_seq = 0, b_len = 0;
    uint32_t flipped_mosi = 0, flipped_miso = 0, not_ready = 0, pattern_bad_a = 0, pattern_bad_b = 0;

    /* The encoder's first reply: IDLE, BOOT. */
    memset(next_reply, 0, L);
    enc_link_b2a_hdr_t rh = {.type = ENC_B2A_IDLE, .state = ENC_B_STATE_BOOT, .boot_id = 0x4242, .seq = b_seq};
    enc_link_b_fill_reply(&b, &rh);
    enc_link_b2a_seal(next_reply, L, &rh);

    for (int blkno = 0; blkno < 2000; blkno++) {
        enc_link_a2b_hdr_t h = {.type = ENC_A2B_PATTERN, .frames = ENC_LINK_BLOCK_FRAMES,
                                .payload_len = (uint16_t)(channels * ENC_LINK_CHANNEL_BYTES)};
        enc_link_a_next(&a, &h);
        if (rnd() % 50 == 0) {
            enc_link_a_not_ready(&a);
            not_ready++;
            continue;
        }
        memset(mosi, 0, L);
        enc_link_pattern_fill(enc_link_payload(mosi), h.payload_len, ENC_LINK_PATTERN_SEED_A, h.seq);
        TEST_ASSERT_EQUAL_UINT32(48 + h.payload_len + 4, enc_link_a2b_seal(mosi, L, &h));
        memcpy(miso, next_reply, L);
        /* The wire. */
        if (rnd() % 40 == 0) {
            mosi[rnd() % (48 + h.payload_len + 4)] ^= (uint8_t)(1u << (rnd() % 8));
            flipped_mosi++;
        }
        if (rnd() % 40 == 0) {
            miso[rnd() % 52] ^= (uint8_t)(1u << (rnd() % 8)); /* header or (IDLE) CRC: always caught */
            flipped_miso++;
        }

        /* Encoder side. */
        enc_link_a2b_hdr_t g;
        const uint8_t *pl;
        enc_link_err_t e = enc_link_a2b_parse(mosi, L, &g, &pl);
        enc_link_b_rx(&b, e, &g);
        if (e == ENC_LINK_OK && enc_link_pattern_check(pl, g.payload_len, ENC_LINK_PATTERN_SEED_A, g.seq, NULL)) {
            pattern_bad_b++;
        }
        b_len = (uint32_t)L;
        b_seq++;
        memset(next_reply, 0, L);
        rh = (enc_link_b2a_hdr_t){.type = ENC_B2A_PATTERN, .state = ENC_B_STATE_RUNNING, .boot_id = 0x4242, .seq = b_seq};
        rh.payload_len = (uint16_t)enc_link_payload_room(b_len);
        enc_link_pattern_fill(enc_link_payload(next_reply), rh.payload_len, ENC_LINK_PATTERN_SEED_B, rh.seq);
        enc_link_b_fill_reply(&b, &rh);
        TEST_ASSERT_EQUAL_UINT32(L, enc_link_b2a_seal(next_reply, L, &rh));

        /* Hub side: the reply that came back in this transaction. */
        enc_link_b2a_hdr_t gr;
        const uint8_t *rp;
        enc_link_err_t er = enc_link_b2a_parse(miso, L, &gr, &rp);
        if (er == ENC_LINK_OK && gr.type == ENC_B2A_PATTERN &&
            enc_link_pattern_check(rp, gr.payload_len, ENC_LINK_PATTERN_SEED_B, gr.seq, NULL)) {
            pattern_bad_a++;
        }
        enc_link_a_sent(&a, er, er == ENC_LINK_OK ? &gr : NULL);
    }
    TEST_ASSERT_TRUE(flipped_mosi > 10);
    TEST_ASSERT_TRUE(flipped_miso > 10);
    /* Every flipped bit is caught by the CRC (or the magic/format checks), never by the pattern. */
    TEST_ASSERT_EQUAL_UINT32(flipped_mosi, b.st.rx_bad_total);
    uint32_t bad_a = 0;
    for (int i = 1; i < ENC_LINK_E_COUNT; i++) {
        bad_a += a.st.replies_bad[i];
    }
    TEST_ASSERT_EQUAL_UINT32(flipped_miso, bad_a);
    TEST_ASSERT_EQUAL_UINT32(0, pattern_bad_a);
    TEST_ASSERT_EQUAL_UINT32(0, pattern_bad_b);
    TEST_ASSERT_EQUAL_UINT32(not_ready, a.st.not_ready);
    TEST_ASSERT_EQUAL_UINT32(2000 - not_ready, a.st.blocks);
    /* The encoder sees every block not clocked and every bad one as a gap (none at the very end here). */
    TEST_ASSERT_TRUE(b.st.rx_gaps <= not_ready + flipped_mosi);
    TEST_ASSERT_TRUE(b.st.rx_gaps + 5 >= not_ready + flipped_mosi);
    TEST_ASSERT_EQUAL_UINT32(1, a.st.sessions);
    TEST_ASSERT_EQUAL_UINT32(0, a.st.b_restarts);
    TEST_ASSERT_EQUAL_INT(ENC_A_PRESENT, a.state);
    /* A lost block shows as an ack miss on the next reply. */
    TEST_ASSERT_TRUE(a.st.ack_miss >= flipped_mosi / 2);
}

void run_enc_link_tests(void)
{
    RUN_TEST(test_crc32_check_value);
    RUN_TEST(test_xfer_len);
    RUN_TEST(test_wire_len);
    RUN_TEST(test_a2b_round_trip);
    RUN_TEST(test_a2b_idle_and_16);
    RUN_TEST(test_a2b_errors);
    RUN_TEST(test_a2b_longer_header);
    RUN_TEST(test_b2a_records);
    RUN_TEST(test_b2a_errors);
    RUN_TEST(test_pcm_round_trip);
    RUN_TEST(test_stereo_bytes);
    RUN_TEST(test_stereo_layout_rules);
    RUN_TEST(test_stereo_place);
    RUN_TEST(test_stereo_capped_and_session);
    RUN_TEST(test_stereo_free_bytes);
    RUN_TEST(test_stereo_place_free_random);
    RUN_TEST(test_stereo_room);
    RUN_TEST(test_stereo_cores);
    RUN_TEST(test_pattern);
    RUN_TEST(test_hub_tracker_start_and_ack);
    RUN_TEST(test_hub_tracker_restart_absent_channels);
    RUN_TEST(test_hub_tracker_queue_depth2);
    RUN_TEST(test_encoder_tracker);
    RUN_TEST(test_wire_simulation);
}
