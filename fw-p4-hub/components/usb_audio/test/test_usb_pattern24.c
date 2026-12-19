/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the 24-bit pattern check and the hub's 16-bit view of the 16-channel card (usb_pattern.h,
 * ADR-0020 bench experiment 2; run as part of test_usb_audio). The stream is fed as the firmware reads
 * it: 1 ms (48 frames) at a time of 16 channels x 4-byte subslots, the sample in the top 24 bits.
 */
#include <string.h>

#include "unity.h"
#include "usb_pattern.h"

#define CH    16u
#define CHUNK 48u

static int32_t s_buf[CHUNK * CH];

/* The pattern from frame first, n frames, through mangle() per sample (NULL = as sent), fed to p in
 * 1 ms chunks. */
typedef int32_t (*mangle_fn)(unsigned ch, uint32_t n, int32_t w);

static void feed(usb_pattern24_t *p, uint32_t first, uint32_t n, mangle_fn mangle)
{
    for (uint32_t done = 0; done < n;) {
        const uint32_t k = n - done < CHUNK ? n - done : CHUNK;
        for (uint32_t i = 0; i < k; i++) {
            for (unsigned c = 0; c < CH; c++) {
                const int32_t w = usb_pattern24_word(c, first + done + i);
                s_buf[i * CH + c] = mangle ? mangle(c, first + done + i, w) : w;
            }
        }
        usb_pattern24_feed(p, s_buf, k);
        done += k;
    }
}

static void test_pattern24_words(void)
{
    /* channel 0 frame 0 = 0; channel 15 = 0xF00000 in 24 bits = negative; the low byte is padding */
    TEST_ASSERT_EQUAL_INT32(0, usb_pattern24_word(0, 0));
    TEST_ASSERT_EQUAL_HEX32(0x00000100u, (uint32_t)usb_pattern24_word(0, 1));
    TEST_ASSERT_EQUAL_HEX32(0xF0000000u, (uint32_t)usb_pattern24_word(15, 0));
    TEST_ASSERT_TRUE(usb_pattern24_word(8, 5) < 0);
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00u, (uint32_t)usb_pattern24_word(7, 0xFFFFF));
    TEST_ASSERT_EQUAL_HEX32(0x00000100u, (uint32_t)usb_pattern24_word(0, 0x100001)); /* period 2^20 */
}

/* Clean, across the 20-bit count's wrap, with silence before (the player not started yet). */
static void test_pattern24_clean_across_the_wrap(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    memset(s_buf, 0, sizeof s_buf);
    usb_pattern24_feed(&p, s_buf, CHUNK);
    feed(&p, 0xFFFFFu - 1000u, 3000u, NULL);
    TEST_ASSERT_EQUAL_UINT32(3000, p.ok_frames);
    TEST_ASSERT_EQUAL_UINT32(CHUNK, p.silent_frames);
    TEST_ASSERT_EQUAL_UINT32(0, p.bad_frames + p.jumps + p.padded_frames + p.trunc16_frames);
    TEST_ASSERT_EQUAL_HEX16(0, p.bad_mask);
}

/* A lost 250 us packet (12 frames): one jump, nothing bad. A restart (new stream) is not a jump. */
static void test_pattern24_lost_packet_is_a_jump(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    feed(&p, 100, 480, NULL);
    feed(&p, 592, 480, NULL); /* frames 580..591 never came */
    TEST_ASSERT_EQUAL_UINT32(1, p.jumps);
    TEST_ASSERT_EQUAL_UINT32(959, p.ok_frames);
    TEST_ASSERT_EQUAL_UINT32(0, p.bad_frames);
    usb_pattern24_restart(&p);
    feed(&p, 50000, 48, NULL);
    TEST_ASSERT_EQUAL_UINT32(1, p.jumps);
    TEST_ASSERT_EQUAL_UINT32(1007, p.ok_frames);
}

static int32_t cut16(unsigned ch, uint32_t n, int32_t w)
{
    (void)ch;
    (void)n;
    return (int32_t)((uint32_t)w & 0xFFFF0000u);
}

/* The stream went through 16 bits (a 16-bit source, a 16-bit mixer): every frame but the first of each
 * 256 is bad and counted as 16-bit; no jumps. */
static void test_pattern24_cut_to_16_bits(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    feed(&p, 0, 4096, cut16);
    TEST_ASSERT_EQUAL_UINT32(0, p.jumps);
    TEST_ASSERT_TRUE(p.bad_frames >= 4096 - 2);
    TEST_ASSERT_EQUAL_UINT32(p.bad_frames, p.trunc16_frames);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, p.bad_mask);
    TEST_ASSERT_EQUAL_UINT32(p.bad_frames, p.bad_ch[0]);
    TEST_ASSERT_EQUAL_UINT32(p.bad_frames, p.bad_ch[15]);
}

/* A real frame of the pattern whose count has a zero low byte is fine (one in 256), also after a jump. */
static void test_pattern24_low_byte_zero_is_not_cut(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    feed(&p, 0x200 - 10, 20, NULL);
    feed(&p, 0x300, 20, NULL); /* a jump that lands on a count with a zero low byte */
    TEST_ASSERT_EQUAL_UINT32(0, p.trunc16_frames + p.bad_frames);
    TEST_ASSERT_EQUAL_UINT32(1, p.jumps);
}

static int32_t swap_4_5(unsigned ch, uint32_t n, int32_t w)
{
    return ch == 4 ? usb_pattern24_word(5, n) : ch == 5 ? usb_pattern24_word(4, n) : w;
}

/* USB 5 and 6 swapped (a remap): every frame bad, the mask and the per-channel counts name them. */
static void test_pattern24_swapped_channels(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    feed(&p, 7, 960, swap_4_5);
    TEST_ASSERT_EQUAL_UINT32(960, p.bad_frames);
    TEST_ASSERT_EQUAL_HEX16(0x0030, p.bad_mask);
    TEST_ASSERT_EQUAL_UINT32(960, p.bad_ch[4]);
    TEST_ASSERT_EQUAL_UINT32(960, p.bad_ch[5]);
    TEST_ASSERT_EQUAL_UINT32(0, p.bad_ch[3] + p.bad_ch[6] + p.trunc16_frames + p.near_frames);
}

static int32_t plus_one_lsb_on_9(unsigned ch, uint32_t n, int32_t w)
{
    return ch == 9 && n % 10 == 0 ? (int32_t)((uint32_t)w + 0x100u) : w;
}

/* One 24-bit LSB off on USB 10 now and then (dither, a float path): bad but near. */
static void test_pattern24_one_lsb_is_near(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    feed(&p, 1, 1000, plus_one_lsb_on_9);
    TEST_ASSERT_TRUE(p.bad_frames > 0);
    TEST_ASSERT_EQUAL_UINT32(p.bad_frames, p.near_frames);
    TEST_ASSERT_EQUAL_HEX16(0x0200, p.bad_mask);
    TEST_ASSERT_EQUAL_UINT32(0, p.jumps + p.trunc16_frames);
}

static int32_t low_byte_set(unsigned ch, uint32_t n, int32_t w)
{
    (void)n;
    return ch == 2 ? (int32_t)((uint32_t)w | 0x5Au) : w;
}

static int32_t packed_low(unsigned ch, uint32_t n, int32_t w)
{
    (void)ch;
    (void)n;
    return (int32_t)((uint32_t)w >> 8); /* the 24 bits in the low 3 bytes: a wrong subslot layout */
}

/* Padding bits set: counted, the 24 bits still pass. The sample in the wrong bytes: every frame bad. */
static void test_pattern24_padding_and_layout(void)
{
    usb_pattern24_t p;
    usb_pattern24_init(&p, CH);
    feed(&p, 3, 500, low_byte_set);
    TEST_ASSERT_EQUAL_UINT32(500, p.ok_frames);
    TEST_ASSERT_EQUAL_UINT32(500, p.padded_frames);
    usb_pattern24_init(&p, CH);
    feed(&p, 3, 500, packed_low);
    TEST_ASSERT_EQUAL_UINT32(0, p.ok_frames);
    TEST_ASSERT_TRUE(p.bad_frames >= 499);
}

/* What the hub gets: USB 1-8, the top 16 bits. */
static void test_pcm_top16(void)
{
    int32_t in[2 * CH];
    for (unsigned c = 0; c < CH; c++) {
        in[c] = usb_pattern24_word(c, 0x12345);
        in[CH + c] = (int32_t)0x80000000u + (int32_t)c;
    }
    int16_t out[2 * 8];
    usb_pcm_top16(in, 2, CH, out, 8);
    TEST_ASSERT_EQUAL_HEX16(0x0123, (uint16_t)out[0]); /* (0 << 20 | 0x12345) << 8 = 0x01234500 */
    TEST_ASSERT_EQUAL_HEX16(0x7123, (uint16_t)out[7]);
    TEST_ASSERT_EQUAL_INT16(-32768, out[8]);
    TEST_ASSERT_EQUAL_INT16(-32768, out[15]);
}

void run_usb_pattern24_tests(void);
void run_usb_pattern24_tests(void)
{
    RUN_TEST(test_pattern24_words);
    RUN_TEST(test_pattern24_clean_across_the_wrap);
    RUN_TEST(test_pattern24_lost_packet_is_a_jump);
    RUN_TEST(test_pattern24_cut_to_16_bits);
    RUN_TEST(test_pattern24_low_byte_zero_is_not_cut);
    RUN_TEST(test_pattern24_swapped_channels);
    RUN_TEST(test_pattern24_one_lsb_is_near);
    RUN_TEST(test_pattern24_padding_and_layout);
    RUN_TEST(test_pcm_top16);
}
