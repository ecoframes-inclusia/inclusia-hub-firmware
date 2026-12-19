/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Laptop-encoded streams (ADR-0023, docs/multicast.md "Laptop-encoded streams"): the messages, their tags and the
 * checks a hub makes before it looks at a message.
 */
#include "net_proto.h"
#include "unity.h"

#include <string.h>

static const uint8_t key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
static const uint8_t other_key[16] = {15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};

/* A CELT 20 ms mono frame (config 31, code 0) of 160 bytes, as 64 kbit/s CBR gives. */
static void opus_frame(uint8_t *p, size_t n)
{
    p[0] = 31u << 3;
    for (size_t i = 1; i < n; i++) {
        p[i] = (uint8_t)(i * 7u);
    }
}

static np_laptop_msg_t audio_msg(const uint8_t *payload, uint16_t len)
{
    np_laptop_msg_t m = {.type = NP_LAPTOP_AUDIO, .stream = 5, .codec = NP_LAPTOP_CODEC_OPUS, .epoch = 0x1A2B3C4D,
                         .position = 0x0000000123456780ull, .seq = 77, .lookahead = 312, .payload = payload,
                         .payload_len = len};
    return m;
}

static void test_laptop_audio_roundtrip(void)
{
    uint8_t frame[160], buf[256];
    opus_frame(frame, sizeof frame);
    np_laptop_msg_t m = audio_msg(frame, sizeof frame);
    int n = np_laptop_build(&m, key, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_AUDIO_HDR + 160 + NP_LAPTOP_TAG_LEN, n);
    static const uint8_t want[32] = {0x41, 0x43, 0x4C, 1, 1, 5, 1, 0, 0x1A, 0x2B, 0x3C, 0x4D, 0, 0, 0, 1,
                                     0x23, 0x45, 0x67, 0x80, 0, 0, 0, 77, 0x01, 0x38, 0, 160, 0, 0, 0, 0};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof want);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(frame, buf + 32, sizeof frame);
    uint64_t tag = np_siphash24(key, buf, 32 + 160);
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL_HEX8((uint8_t)(tag >> (56 - 8 * i)), buf[192 + i]);
    }

    np_laptop_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, (size_t)n, key, &r));
    TEST_ASSERT_TRUE(r.authentic);
    TEST_ASSERT_EQUAL_UINT8(1, r.version);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_AUDIO, r.type);
    TEST_ASSERT_EQUAL_UINT8(5, r.stream);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_CODEC_OPUS, r.codec);
    TEST_ASSERT_EQUAL_HEX32(0x1A2B3C4D, r.epoch);
    TEST_ASSERT_TRUE(r.position == 0x0000000123456780ull);
    TEST_ASSERT_EQUAL_UINT32(77, r.seq);
    TEST_ASSERT_EQUAL_UINT16(312, r.lookahead);
    TEST_ASSERT_EQUAL_UINT16(160, r.payload_len);
    TEST_ASSERT_EQUAL_PTR(buf + 32, r.payload);
}

static void test_laptop_tag_checked(void)
{
    uint8_t frame[160], buf[256];
    opus_frame(frame, sizeof frame);
    np_laptop_msg_t m = audio_msg(frame, sizeof frame);
    int n = np_laptop_build(&m, key, buf, sizeof buf);
    np_laptop_msg_t r;
    TEST_ASSERT_EQUAL_INT(NP_ERR_TAG, np_laptop_parse(buf, (size_t)n, other_key, &r));
    TEST_ASSERT_EQUAL_UINT8(0, r.type); /* zeroed */
    TEST_ASSERT_EQUAL_INT(NP_ERR_TAG, np_laptop_parse(buf, (size_t)n, NULL, &r));
    for (int i = 0; i < n; i++) { /* any byte changed, the tag's own included */
        if (i == 26 || i == 27 || i == 32 || (i >= 3 && i <= 5) || i < 3) {
            continue; /* these make it malformed first (checked below) */
        }
        buf[i] ^= 0x01;
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_TAG, np_laptop_parse(buf, (size_t)n, key, &r), "one bit changed");
        buf[i] ^= 0x01;
    }
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, (size_t)n, key, &r));
}

static void test_laptop_audio_malformed(void)
{
    uint8_t frame[160], buf[256], t[256];
    opus_frame(frame, sizeof frame);
    np_laptop_msg_t m = audio_msg(frame, sizeof frame);
    int n = np_laptop_build(&m, key, buf, sizeof buf);
    np_laptop_msg_t r;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(buf, (size_t)n - 1, key, &r)); /* length != header */
    memcpy(t, buf, (size_t)n);
    t[n] = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)n + 1, key, &r));
    memcpy(t, buf, (size_t)n);
    t[2] = 'D';
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)n, key, &r)); /* a direct-copy message */
    memcpy(t, buf, (size_t)n);
    t[4] = 4;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)n, key, &r)); /* unknown type */
    memcpy(t, buf, (size_t)n);
    t[5] = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)n, key, &r)); /* stream 0 */
    t[5] = 17;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)n, key, &r));
    memcpy(t, buf, (size_t)n);
    memset(&t[8], 0, 4);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)n, key, &r)); /* epoch 0 */

    /* Not one 20 ms mono frame: re-tagged so only the payload check can refuse it. */
    static const uint8_t tocs[] = {(31u << 3) | 0x04u, (31u << 3) | 0x01u, (31u << 3) | 0x03u, 30u << 3, 11u << 3,
                                   12u << 3,           (0u << 3)};
    for (size_t i = 0; i < sizeof tocs; i++) {
        frame[0] = tocs[i];
        np_laptop_msg_t bad = audio_msg(frame, sizeof frame);
        int bn = np_laptop_build(&bad, key, t, sizeof t);
        TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(t, (size_t)bn, key, &r));
    }
    static const uint8_t ok_tocs[] = {31u << 3, 15u << 3, 1u << 3, 13u << 3}; /* CELT, hybrid, SILK 20 ms */
    for (size_t i = 0; i < sizeof ok_tocs; i++) {
        frame[0] = ok_tocs[i];
        np_laptop_msg_t good = audio_msg(frame, sizeof frame);
        int gn = np_laptop_build(&good, key, t, sizeof t);
        TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(t, (size_t)gn, key, &r));
    }
}

static void test_laptop_build_refuses(void)
{
    uint8_t frame[1276], buf[1400];
    opus_frame(frame, sizeof frame);
    np_laptop_msg_t m = audio_msg(frame, 160);
    m.stream = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, key, buf, sizeof buf));
    m.stream = 17;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, key, buf, sizeof buf));
    m = audio_msg(frame, 160);
    m.epoch = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, key, buf, sizeof buf));
    m = audio_msg(frame, 1276);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, key, buf, sizeof buf));
    m = audio_msg(frame, 1275);
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_AUDIO_HDR + 1275 + NP_LAPTOP_TAG_LEN, np_laptop_build(&m, key, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_laptop_build(&m, key, buf, 1314));
    m = audio_msg(frame, 0);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, key, buf, sizeof buf));
    m = audio_msg(frame, 160);
    m.lookahead = 961;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, key, buf, sizeof buf));
    m = audio_msg(frame, 160);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&m, NULL, buf, sizeof buf)); /* no key */
    np_laptop_msg_t u = {.type = 4};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&u, key, buf, sizeof buf));
    np_laptop_msg_t h = {.type = NP_LAPTOP_HELLO, .epoch = 0};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_laptop_build(&h, key, buf, sizeof buf));
}

static void test_laptop_hello_status_roundtrip(void)
{
    uint8_t buf[NP_LAPTOP_MSG_LEN + 8];
    np_laptop_msg_t h = {.type = NP_LAPTOP_HELLO, .flags = NP_LAPTOP_FLAG_STANDBY, .codec = NP_LAPTOP_CODEC_OPUS,
                         .epoch = 9, .position = 48000, .streams = 0xF0, .lookahead = 120};
    strcpy(h.name, "Inclusia Player 0.29.0");
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, np_laptop_build(&h, key, buf, sizeof buf));
    np_laptop_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, NP_LAPTOP_MSG_LEN, key, &r));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HELLO, r.type);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_FLAG_STANDBY, r.flags);
    TEST_ASSERT_EQUAL_UINT32(9, r.epoch);
    TEST_ASSERT_TRUE(r.position == 48000);
    TEST_ASSERT_EQUAL_HEX32(0xF0, r.streams);
    TEST_ASSERT_EQUAL_UINT16(120, r.lookahead);
    TEST_ASSERT_EQUAL_STRING("Inclusia Player 0.29.0", r.name);
    /* a name of exactly 32 bytes: no NUL on the wire, read back whole */
    memset(h.name, 'x', NP_LAPTOP_NAME_MAX);
    h.name[NP_LAPTOP_NAME_MAX] = '\0';
    h.type = NP_LAPTOP_BYE;
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, np_laptop_build(&h, key, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, NP_LAPTOP_MSG_LEN, key, &r));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_BYE, r.type);
    TEST_ASSERT_EQUAL_UINT32(NP_LAPTOP_NAME_MAX, (uint32_t)strlen(r.name));
    /* a later version's extra bytes after the 68 are ignored, but the tag covers the first 60 */
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, NP_LAPTOP_MSG_LEN + 8, key, &r));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(buf, NP_LAPTOP_MSG_LEN - 1, key, &r));

    np_laptop_msg_t s = {.type = NP_LAPTOP_STATUS, .code = NP_LAPTOP_CODE_OK, .flags = NP_LAPTOP_FLAG_STANDBY,
                         .hub_encode_max = 4, .epoch = 9, .offset_us = 32000, .want = 0xF0, .standby = 0x0F,
                         .timeout_ms = 200, .streams_max = 8, .capacity = 6};
    for (int i = 0; i < 4; i++) {
        s.source[i] = NP_LAPTOP_SRC_HUB;
        s.source[4 + i] = NP_LAPTOP_SRC_LAPTOP;
        s.health[4 + i] = NP_LAPTOP_HEALTH_OK;
    }
    s.source[7] = NP_LAPTOP_SRC_NONE;
    s.health[7] = NP_LAPTOP_HEALTH_MISSING;
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, np_laptop_build(&s, key, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, NP_LAPTOP_MSG_LEN, key, &r));
    TEST_ASSERT_EQUAL_UINT8(4, r.hub_encode_max);
    TEST_ASSERT_EQUAL_UINT32(32000, r.offset_us);
    TEST_ASSERT_EQUAL_HEX32(0xF0, r.want);
    TEST_ASSERT_EQUAL_HEX32(0x0F, r.standby);
    TEST_ASSERT_EQUAL_UINT16(200, r.timeout_ms);
    TEST_ASSERT_EQUAL_UINT8(8, r.streams_max);
    TEST_ASSERT_EQUAL_UINT8(6, r.capacity);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(s.source, r.source, NP_LAPTOP_MAX_STREAMS);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(s.health, r.health, NP_LAPTOP_MAX_STREAMS);
}

/* The hub's answer to a HELLO with a wrong key: no tag (the hub cannot sign for a key the laptop does not hold); any
 * key reads it, marked not authentic. Any other STATUS without its tag is refused. */
static void test_laptop_bad_key_status_untagged(void)
{
    uint8_t buf[NP_LAPTOP_MSG_LEN];
    np_laptop_msg_t s = {.type = NP_LAPTOP_STATUS, .code = NP_LAPTOP_CODE_BAD_KEY, .epoch = 3};
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, np_laptop_build(&s, NULL, buf, sizeof buf));
    for (int i = 60; i < 68; i++) {
        TEST_ASSERT_EQUAL_HEX8(0, buf[i]);
    }
    np_laptop_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, sizeof buf, other_key, &r));
    TEST_ASSERT_FALSE(r.authentic);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_CODE_BAD_KEY, r.code);
    buf[5] = NP_LAPTOP_CODE_OK;
    TEST_ASSERT_EQUAL_INT(NP_ERR_TAG, np_laptop_parse(buf, sizeof buf, key, &r));
}

/* HELLO and BYE are as long as the STATUS they get: the hub never answers with more bytes than it got. */
static void test_laptop_no_amplification(void)
{
    uint8_t buf[NP_LAPTOP_MSG_LEN];
    np_laptop_msg_t h = {.type = NP_LAPTOP_HELLO, .epoch = 1};
    np_laptop_msg_t s = {.type = NP_LAPTOP_STATUS};
    TEST_ASSERT_EQUAL_INT(np_laptop_build(&s, key, buf, sizeof buf), np_laptop_build(&h, key, buf, sizeof buf));
}

static void test_opus_frame_samples(void)
{
    uint8_t p[2] = {0, 0};
    static const struct {
        uint8_t config;
        uint32_t samples;
    } c[] = {{0, 480}, {1, 960}, {2, 1920}, {3, 2880}, {12, 480}, {13, 960}, {14, 480}, {15, 960},
             {16, 120}, {17, 240}, {18, 480}, {19, 960}, {31, 960}};
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        p[0] = (uint8_t)(c[i].config << 3);
        TEST_ASSERT_EQUAL_UINT32(c[i].samples, np_opus_frame_samples(p, 1));
    }
    p[0] = (31u << 3) | 0x04u; /* stereo */
    TEST_ASSERT_EQUAL_UINT32(0, np_opus_frame_samples(p, 2));
    p[0] = (31u << 3) | 0x01u; /* two frames */
    TEST_ASSERT_EQUAL_UINT32(0, np_opus_frame_samples(p, 2));
    TEST_ASSERT_EQUAL_UINT32(0, np_opus_frame_samples(p, 0));
    TEST_ASSERT_EQUAL_UINT32(0, np_opus_frame_samples(NULL, 1));
}

/* Stereo (ADR-0036): codec 2 carries one 20 ms stereo frame; codec 1 stays mono only. */
static void test_laptop_stereo_audio(void)
{
    uint8_t frame[320], buf[400];
    opus_frame(frame, sizeof frame);
    np_laptop_msg_t m = audio_msg(frame, sizeof frame), r;

    frame[0] = NP_OPUS_TOC_SILENCE_STEREO; /* config 31, s bit */
    m.codec = NP_LAPTOP_CODEC_OPUS_STEREO;
    int n = np_laptop_build(&m, key, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_AUDIO_HDR + 320 + NP_LAPTOP_TAG_LEN, n);
    TEST_ASSERT_EQUAL_HEX8(2, buf[6]);
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, (size_t)n, key, &r));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_CODEC_OPUS_STEREO, r.codec);
    TEST_ASSERT_EQUAL_UINT8(2, np_opus_channels(r.payload, r.payload_len));

    m.codec = NP_LAPTOP_CODEC_OPUS; /* a stereo frame said to be mono: malformed, as before */
    n = np_laptop_build(&m, key, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(buf, (size_t)n, key, &r));

    frame[0] = NP_OPUS_TOC_SILENCE_MONO; /* a mono frame said to be stereo: malformed */
    m.codec = NP_LAPTOP_CODEC_OPUS_STEREO;
    n = np_laptop_build(&m, key, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_laptop_parse(buf, (size_t)n, key, &r));

    frame[0] = (uint8_t)((19u << 3) | NP_OPUS_TOC_STEREO); /* CELT narrow band 20 ms stereo: fine */
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, (size_t)np_laptop_build(&m, key, buf, sizeof buf), key, &r));
    frame[0] = (uint8_t)((18u << 3) | NP_OPUS_TOC_STEREO); /* CELT 10 ms stereo: not one 20 ms frame */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED,
                          np_laptop_parse(buf, (size_t)np_laptop_build(&m, key, buf, sizeof buf), key, &r));
    frame[0] = (uint8_t)((31u << 3) | NP_OPUS_TOC_STEREO | 1u); /* two stereo frames */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED,
                          np_laptop_parse(buf, (size_t)np_laptop_build(&m, key, buf, sizeof buf), key, &r));

    /* A HELLO with codec 2 reads as such (the hub decides whether it takes it: bad_codec until the stereo round). */
    np_laptop_msg_t h = {.type = NP_LAPTOP_HELLO, .codec = NP_LAPTOP_CODEC_OPUS_STEREO, .epoch = 9, .streams = 0x30,
                         .lookahead = 312};
    n = np_laptop_build(&h, key, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, n);
    TEST_ASSERT_EQUAL_INT(0, np_laptop_parse(buf, (size_t)n, key, &r));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_CODEC_OPUS_STEREO, r.codec);
}

static void test_opus_stereo_helpers(void)
{
    uint8_t p[320] = {0};
    TEST_ASSERT_EQUAL_UINT8(0, np_opus_channels(NULL, 1));
    TEST_ASSERT_EQUAL_UINT8(0, np_opus_channels(p, 0));
    p[0] = NP_OPUS_TOC_SILENCE_MONO;
    TEST_ASSERT_EQUAL_UINT8(1, np_opus_channels(p, 1));
    p[0] = NP_OPUS_TOC_SILENCE_STEREO;
    TEST_ASSERT_EQUAL_UINT8(2, np_opus_channels(p, 1));
    TEST_ASSERT_EQUAL_HEX8(NP_OPUS_TOC_SILENCE_MONO | NP_OPUS_TOC_STEREO, NP_OPUS_TOC_SILENCE_STEREO);

    for (unsigned toc = 0; toc < 256; toc++) { /* the mono rule is np_opus_frame_samples, the stereo one its twin */
        p[0] = (uint8_t)toc;
        TEST_ASSERT_EQUAL_UINT32(np_opus_frame_samples(p, 1), np_opus_frame_samples_ch(p, 1, 1));
        uint8_t m = (uint8_t)(toc & ~NP_OPUS_TOC_STEREO);
        TEST_ASSERT_EQUAL_UINT32((toc & NP_OPUS_TOC_STEREO) ? np_opus_frame_samples(&m, 1) : 0,
                                 np_opus_frame_samples_ch(p, 1, 2));
        TEST_ASSERT_EQUAL_UINT32(0, np_opus_frame_samples_ch(p, 1, 3));
    }

    TEST_ASSERT_EQUAL_UINT16(160, np_opus_cbr_bytes(64));
    TEST_ASSERT_EQUAL_UINT16(240, np_opus_cbr_bytes(96));
    TEST_ASSERT_EQUAL_UINT16(320, np_opus_cbr_bytes(128));
    TEST_ASSERT_EQUAL_UINT16(1275, np_opus_cbr_bytes(NP_AIRTIME_KBPS_MAX));
    TEST_ASSERT_EQUAL_UINT16(0, np_opus_cbr_bytes(0));
    TEST_ASSERT_EQUAL_UINT16(0, np_opus_cbr_bytes(NP_AIRTIME_KBPS_MAX + 1));

    p[0] = NP_OPUS_TOC_SILENCE_STEREO;
    TEST_ASSERT_TRUE(np_opus_silence_ok(p, 320, 128, 2));
    TEST_ASSERT_FALSE(np_opus_silence_ok(p, 320, 128, 1));
    TEST_ASSERT_FALSE(np_opus_silence_ok(p, 240, 128, 2));
    TEST_ASSERT_TRUE(np_opus_silence_ok(p, 160, 64, 2));
    p[0] = NP_OPUS_TOC_SILENCE_MONO;
    TEST_ASSERT_TRUE(np_opus_silence_ok(p, 240, 96, 1));
    TEST_ASSERT_FALSE(np_opus_silence_ok(p, 240, 96, 2));
    TEST_ASSERT_FALSE(np_opus_silence_ok(p, 240, 96, 0));
    TEST_ASSERT_FALSE(np_opus_silence_ok(NULL, 240, 96, 1));
    TEST_ASSERT_FALSE(np_opus_silence_ok(p, 0, 0, 1));
}

static void test_laptop_names(void)
{
    TEST_ASSERT_EQUAL_STRING("audio", np_laptop_type_name(NP_LAPTOP_AUDIO));
    TEST_ASSERT_EQUAL_STRING("status", np_laptop_type_name(NP_LAPTOP_STATUS));
    TEST_ASSERT_NULL(np_laptop_type_name(4));
    TEST_ASSERT_EQUAL_STRING("bad_key", np_laptop_code_name(NP_LAPTOP_CODE_BAD_KEY));
    TEST_ASSERT_NULL(np_laptop_code_name(5));
    TEST_ASSERT_EQUAL_STRING("none", np_laptop_source_name(NP_LAPTOP_SRC_NONE));
    TEST_ASSERT_EQUAL_STRING("encoder", np_laptop_source_name(NP_LAPTOP_SRC_ENCODER)); /* 2026-10-25 */
    TEST_ASSERT_NULL(np_laptop_source_name(5));
    TEST_ASSERT_EQUAL_STRING("unmapped", np_laptop_health_name(NP_LAPTOP_HEALTH_UNMAPPED));
    TEST_ASSERT_EQUAL_STRING("overload", np_laptop_health_name(NP_LAPTOP_HEALTH_OVERLOAD));
    TEST_ASSERT_NULL(np_laptop_health_name(6));
}

void run_net_proto_laptop_tests(void)
{
    RUN_TEST(test_laptop_audio_roundtrip);
    RUN_TEST(test_laptop_tag_checked);
    RUN_TEST(test_laptop_audio_malformed);
    RUN_TEST(test_laptop_build_refuses);
    RUN_TEST(test_laptop_hello_status_roundtrip);
    RUN_TEST(test_laptop_bad_key_status_untagged);
    RUN_TEST(test_laptop_no_amplification);
    RUN_TEST(test_opus_frame_samples);
    RUN_TEST(test_laptop_stereo_audio);
    RUN_TEST(test_opus_stereo_helpers);
    RUN_TEST(test_laptop_names);
}
