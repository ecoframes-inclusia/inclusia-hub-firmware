/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for tx_clip: the pre-encoded LC3 clip format of the S31 bench (clip/make_clip.py writes it,
 * tx_bench.c reads it from the clip partition). With TX_CLIP_FILE set to a clip file, that file is
 * checked too (what make_clip.py produced against what the S31 will accept).
 */
#include "tx_clip.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* A clip as make_clip.py writes it: frame f of channel c is filled with the byte f * 16 + c. */
static size_t make_clip(uint8_t *buf, size_t cap, uint8_t ch, uint16_t octets, uint32_t frames)
{
    const size_t payload = (size_t)ch * octets * frames;
    TEST_ASSERT_TRUE(TX_CLIP_HEADER_SIZE + payload <= cap);
    memset(buf, 0, TX_CLIP_HEADER_SIZE);
    memcpy(buf, "AURCLIP1", 8);
    wr32(buf + 8, TX_CLIP_HEADER_SIZE);
    wr32(buf + 12, 24000);
    wr16(buf + 16, 10000);
    wr16(buf + 18, octets);
    buf[20] = ch;
    wr32(buf + 24, frames);
    static const char langs[4][4] = {"eng", "ell", "deu", "fra"};
    for (int k = 0; k < 4; k++) {
        memcpy(buf + 32 + 4 * k, langs[k], 4);
    }
    wr32(buf + 48, 123456);
    uint8_t *p = buf + TX_CLIP_HEADER_SIZE;
    for (uint32_t f = 0; f < frames; f++) {
        for (uint8_t c = 0; c < ch; c++) {
            memset(p, (uint8_t)(f * 16 + c), octets);
            p += octets;
        }
    }
    wr32(buf + 28, tx_crc32(0, buf + TX_CLIP_HEADER_SIZE, payload));
    wr32(buf + 60, tx_crc32(0, buf, 60));
    return TX_CLIP_HEADER_SIZE + payload;
}

static void reseal_header(uint8_t *buf)
{
    wr32(buf + 60, tx_crc32(0, buf, 60));
}

static uint8_t s_buf[TX_CLIP_HEADER_SIZE + 4 * 60 * 10 + 64];

static void test_crc32_is_zlibs(void)
{
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, tx_crc32(0, "123456789", 9)); /* the CRC-32 check value */
    TEST_ASSERT_EQUAL_HEX32(0, tx_crc32(0, "", 0));
    /* In pieces = in one go. */
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, tx_crc32(tx_crc32(0, "1234", 4), "56789", 5));
}

static void test_parse_a_good_clip(void)
{
    const size_t n = make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    tx_clip_hdr_t h;
    TEST_ASSERT_EQUAL_INT(TX_CLIP_OK, tx_clip_parse(s_buf, n, &h));
    TEST_ASSERT_EQUAL_UINT32(24000, h.sample_rate);
    TEST_ASSERT_EQUAL_UINT16(10000, h.frame_us);
    TEST_ASSERT_EQUAL_UINT16(60, h.octets);
    TEST_ASSERT_EQUAL_UINT8(4, h.channels);
    TEST_ASSERT_EQUAL_UINT32(10, h.frames);
    TEST_ASSERT_EQUAL_UINT32(123456, h.start_ms);
    TEST_ASSERT_EQUAL_STRING("eng", h.lang[0]);
    TEST_ASSERT_EQUAL_STRING("fra", h.lang[3]);
    TEST_ASSERT_EQUAL_size_t(2400, tx_clip_payload_bytes(&h));
    TEST_ASSERT_TRUE(tx_clip_payload_ok(s_buf, &h));
    /* A bigger partition (the rest 0xFF) is fine. */
    TEST_ASSERT_EQUAL_INT(TX_CLIP_OK, tx_clip_parse(s_buf, sizeof s_buf, &h));
}

static void test_frame_offsets_and_loop(void)
{
    make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    tx_clip_hdr_t h;
    TEST_ASSERT_EQUAL_INT(TX_CLIP_OK, tx_clip_parse(s_buf, sizeof s_buf, &h));
    TEST_ASSERT_EQUAL_size_t(64, tx_clip_frame_offset(&h, 0, 0));
    TEST_ASSERT_EQUAL_size_t(64 + 60 * 3, tx_clip_frame_offset(&h, 0, 3));
    TEST_ASSERT_EQUAL_size_t(64 + 240 * 9 + 60 * 2, tx_clip_frame_offset(&h, 9, 2));
    TEST_ASSERT_EQUAL_size_t(tx_clip_frame_offset(&h, 3, 1), tx_clip_frame_offset(&h, 13, 1)); /* loops */
    for (uint32_t f = 0; f < 10; f++) {
        for (uint8_t c = 0; c < 4; c++) {
            const uint8_t *fr = s_buf + tx_clip_frame_offset(&h, f, c);
            TEST_ASSERT_EQUAL_HEX8((uint8_t)(f * 16 + c), fr[0]);
            TEST_ASSERT_EQUAL_HEX8((uint8_t)(f * 16 + c), fr[59]);
        }
    }
}

static void test_parse_refuses_bad_clips(void)
{
    tx_clip_hdr_t h;
    const size_t n = make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_SHORT, tx_clip_parse(s_buf, 63, &h));
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_SIZE, tx_clip_parse(s_buf, n - 1, &h));

    memset(s_buf, 0xFF, 64); /* an erased partition */
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_MAGIC, tx_clip_parse(s_buf, sizeof s_buf, &h));
    TEST_ASSERT_NOT_NULL(strstr(tx_clip_err_name(TX_CLIP_ERR_MAGIC), "flashed"));

    make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    s_buf[18] = 61; /* octets changed without a new header CRC */
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_HDR_CRC, tx_clip_parse(s_buf, sizeof s_buf, &h));

    make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    s_buf[20] = 5; /* channels */
    reseal_header(s_buf);
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_FORMAT, tx_clip_parse(s_buf, sizeof s_buf, &h));

    make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    wr16(s_buf + 16, 5000); /* frame length */
    reseal_header(s_buf);
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_FORMAT, tx_clip_parse(s_buf, sizeof s_buf, &h));

    make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    wr32(s_buf + 12, 44100); /* not an LC3 rate */
    reseal_header(s_buf);
    TEST_ASSERT_EQUAL_INT(TX_CLIP_ERR_FORMAT, tx_clip_parse(s_buf, sizeof s_buf, &h));

    make_clip(s_buf, sizeof s_buf, 4, 60, 10);
    s_buf[200] ^= 1; /* one payload bit */
    TEST_ASSERT_EQUAL_INT(TX_CLIP_OK, tx_clip_parse(s_buf, sizeof s_buf, &h));
    TEST_ASSERT_FALSE(tx_clip_payload_ok(s_buf, &h));
}

static void test_the_clip_file_if_given(void)
{
    const char *path = getenv("TX_CLIP_FILE");
    if (path == NULL || path[0] == '\0') {
        TEST_IGNORE_MESSAGE("TX_CLIP_FILE not set");
    }
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    const size_t part = 0x200000; /* clip/partitions_clip.csv */
    uint8_t *buf = malloc(part);
    TEST_ASSERT_NOT_NULL(buf);
    memset(buf, 0xFF, part);
    const size_t n = fread(buf, 1, part, f);
    const int more = fgetc(f);
    fclose(f);
    TEST_ASSERT_TRUE_MESSAGE(more == EOF, "clip larger than the 2 MB clip partition");
    tx_clip_hdr_t h;
    TEST_ASSERT_EQUAL_INT(TX_CLIP_OK, tx_clip_parse(buf, part, &h));
    TEST_ASSERT_EQUAL_size_t(TX_CLIP_HEADER_SIZE + tx_clip_payload_bytes(&h), n);
    TEST_ASSERT_TRUE(tx_clip_payload_ok(buf, &h));
    /* A preset the bench sends: 24_2_x (24 kHz, 60 B) or 48_2_x (48 kHz, 100 B), 10 ms. */
    TEST_ASSERT_TRUE((h.sample_rate == 24000 && h.octets == 60) || (h.sample_rate == 48000 && h.octets == 100));
    TEST_ASSERT_EQUAL_UINT16(10000, h.frame_us);
    TEST_ASSERT_EQUAL_UINT8(4, h.channels);
    printf("clip %s: %u ch x %u frames (%.1f s) at %u Hz / %u B, %s %s %s %s, from %.1f s\n", path, h.channels,
           (unsigned)h.frames, h.frames / 100.0, (unsigned)h.sample_rate, h.octets, h.lang[0], h.lang[1], h.lang[2], h.lang[3], h.start_ms / 1000.0);
    free(buf);
}

void run_clip_tests(void);
void run_clip_tests(void)
{
    RUN_TEST(test_crc32_is_zlibs);
    RUN_TEST(test_parse_a_good_clip);
    RUN_TEST(test_frame_offsets_and_loop);
    RUN_TEST(test_parse_refuses_bad_clips);
    RUN_TEST(test_the_clip_file_if_given);
}
