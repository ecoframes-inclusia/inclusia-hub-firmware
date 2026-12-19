/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host tests of enc_frame (ADR-0036 S2, docs/p4-enc.md section 12 "The encoder"): mono blocks as before, stereo blocks
 * interleaved from the block's right channel, rule 3's mix of a stereo channel over stereo_max (the router's exact
 * function), silence, the restart rule and the stereo_max / K arithmetic. */
#include <string.h>

#include "dsp_format.h"
#include "enc_frame.h"
#include "enc_link.h"
#include "router.h"
#include "unity.h"

#define BLK ENC_LINK_BLOCK_FRAMES

static uint8_t s_pl[16 * ENC_LINK_CHANNEL_BYTES];
static int32_t s_src[16][BLK]; /* 24 bits left-aligned */

static uint32_t s_rng = 777u;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

static void fill(void)
{
    for (unsigned c = 0; c < 16; c++) {
        for (unsigned i = 0; i < BLK; i++) {
            int32_t v = (int32_t)((rnd() & 0xFFFFFFu) << 8);
            if (i == 0) {
                v = c % 2 ? INT32_MIN : (int32_t)0x7FFFFF00; /* the extremes */
            } else if (i == 1) {
                v = c % 2 ? (int32_t)0x00008000 : (int32_t)0xFFFF8000; /* half-way roundings */
            } else if (i == 2) {
                v = (int32_t)0x7FFF8000; /* rounds above 32767: saturates */
            }
            s_src[c][i] = v;
        }
        enc_link_pcm_put(s_pl, c, BLK, s_src[c], 1);
    }
}

/* The encoder's 16-bit sample before S2 (encoder.c's unpack_s16 of 2026-10-25): round, clamp. */
static int16_t old_s16(int32_t v32)
{
    const int32_t v = v32 >> 8;
    const int32_t s = (v + 128) >> 8;
    return (int16_t)(s > 32767 ? 32767 : s);
}

static enc_link_a2b_hdr_t hdr(uint16_t active, uint16_t stereo_mask, uint8_t right_base)
{
    enc_link_a2b_hdr_t h = {.type = ENC_A2B_PCM, .channels = 16, .frames = BLK, .session = 1, .active_mask = active,
                            .stereo_mask = stereo_mask, .right_base = right_base};
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
    return h;
}

static void test_mono_as_before(void)
{
    fill();
    const enc_link_a2b_hdr_t h = hdr(0x0FFF, 0, 0);
    int16_t d[BLK];
    for (unsigned c = 0; c < 16; c++) {
        enc_frame_block(&h, s_pl, c, false, d);
        for (unsigned i = 0; i < BLK; i++) {
            TEST_ASSERT_EQUAL_INT16(old_s16(s_src[c][i]), d[i]);
        }
    }
    TEST_ASSERT_EQUAL_INT16(32767, old_s16(0x7FFF8000));
    /* and the router's conversion (dsp_slot32_to_s16), for every 24-bit value's rounding class */
    for (int32_t v = -0x800000; v < 0x800000; v += 97) {
        TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(v * 256), old_s16(v * 256));
    }
    TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(INT32_MIN), old_s16(INT32_MIN));
    TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(0x7FFFFF00), old_s16(0x7FFFFF00));
}

/* Streams 1 and 3 stereo (link 0 and 2), rights at 13 and 14 (section 12's example layout). */
static void test_stereo_interleaved(void)
{
    fill();
    const enc_link_a2b_hdr_t h = hdr(0x1FFF, 0x0005, 13);
    int16_t d[2 * BLK];
    enc_frame_block(&h, s_pl, 2, true, d);
    for (unsigned i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT16(old_s16(s_src[2][i]), d[2 * i]);
        TEST_ASSERT_EQUAL_INT16(old_s16(s_src[14][i]), d[2 * i + 1]);
    }
    /* A block of the frame that marks channel 2 mono: channel 2 on both sides. */
    const enc_link_a2b_hdr_t h1 = hdr(0x1FFF, 0x0001, 13);
    enc_frame_block(&h1, s_pl, 2, true, d);
    for (unsigned i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT16(old_s16(s_src[2][i]), d[2 * i]);
        TEST_ASSERT_EQUAL_INT16(old_s16(s_src[2][i]), d[2 * i + 1]);
    }
    /* Silence (a missing block) on both sides. */
    memset(d, 0x55, sizeof d);
    enc_frame_block(&h, NULL, 0, true, d);
    for (unsigned i = 0; i < 2 * BLK; i++) {
        TEST_ASSERT_EQUAL_INT16(0, d[i]);
    }
}

static void test_mix_over_stereo_max(void)
{
    fill();
    const enc_link_a2b_hdr_t h = hdr(0x1FFF, 0x0005, 13);
    int16_t d[BLK];
    enc_frame_block(&h, s_pl, 0, false, d); /* stereo asked, the frame is mono: rule 3 of 0 and 13 */
    for (unsigned i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT16(router_mono_s32_to_s16(s_src[0][i], s_src[13][i]), d[i]);
    }
    /* never the left alone, somewhere in the block */
    bool differs = false;
    for (unsigned i = 3; i < BLK; i++) {
        differs |= d[i] != old_s16(s_src[0][i]);
    }
    TEST_ASSERT_TRUE(differs);
}

static void test_channel_outside_session(void)
{
    fill();
    enc_link_a2b_hdr_t h = hdr(0x00FF, 0, 0);
    h.channels = 8;
    int16_t d[BLK];
    memset(d, 0x55, sizeof d);
    enc_frame_block(&h, s_pl, 9, false, d);
    for (unsigned i = 0; i < BLK; i++) {
        TEST_ASSERT_EQUAL_INT16(0, d[i]);
    }
}

static void test_stereo_set_and_restart(void)
{
    const enc_link_a2b_hdr_t h = hdr(0x1FFF, 0x0015, 13);
    TEST_ASSERT_EQUAL_HEX16(0x0015, enc_frame_stereo_set(&h, 0x1FFF, 8));
    TEST_ASSERT_EQUAL_HEX16(0x0005, enc_frame_stereo_set(&h, 0x1FFF, 2));
    TEST_ASSERT_EQUAL_HEX16(0x0000, enc_frame_stereo_set(&h, 0x1FFF, 0)); /* an encoder without stereo */
    TEST_ASSERT_EQUAL_HEX16(0x0014, enc_frame_stereo_set(&h, 0x1FFE, 8));

    /* nothing changes: no restart */
    TEST_ASSERT_EQUAL_HEX16(0, enc_frame_restart(0x1FFF, 0x1FFF, 0x0005, 0x0005, 0));
    /* stream 3 goes mono, stream 5 stereo: both restart; stream 1 not */
    TEST_ASSERT_EQUAL_HEX16(0x0014, enc_frame_restart(0x1FFF, 0x1FFF, 0x0011, 0x0005, 0));
    /* newly active and asked before; nothing where not active */
    TEST_ASSERT_EQUAL_HEX16(0x2003, enc_frame_restart(0x3FFF, 0x1FFF, 0, 0, 0xC003));
}

/* The room rule (2026-10-31): 8 stereo of 8 streams, 2 of 14, none of 16 (no link channel), at K 1.8 and 9.0 a core. */
static void test_stereo_room_set(void)
{
    enc_link_a2b_hdr_t h = {.channels = 16, .stereo_mask = 0x00FF};
    TEST_ASSERT_EQUAL_HEX16(0x00FF, enc_frame_stereo_room_set(&h, 0x00FF, 2, 18, 90));
    TEST_ASSERT_EQUAL_HEX16(0x0003, enc_frame_stereo_room_set(&h, 0x00FF, 2, 18, 0)); /* no room: stereo_max */
    h.stereo_mask = 0x0050; /* the bench's m1st2: streams 5 and 7, 14 streams */
    TEST_ASSERT_EQUAL_HEX16(0x0050, enc_frame_stereo_room_set(&h, 0xFF5F, 1, 18, 90));
    h.stereo_mask = 0x0055;
    TEST_ASSERT_EQUAL_HEX16(0x0005, enc_frame_stereo_room_set(&h, 0x3FFF, 8, 18, 90)); /* 14 streams: 2 */
    TEST_ASSERT_EQUAL_HEX16(0x0050, enc_frame_stereo_room_set(&h, 0xFFFA, 8, 18, 90)); /* 14 streams, of active only */
    TEST_ASSERT_EQUAL_HEX16(0x0000, enc_frame_stereo_room_set(&h, 0xFFFF, 8, 18, 90));
}

static void test_cost_and_stereo_max(void)
{
    TEST_ASSERT_EQUAL_UINT(0, enc_frame_cost_x10(0, 100));
    TEST_ASSERT_EQUAL_UINT(17, enc_frame_cost_x10(1000, 1610)); /* rounded up */
    TEST_ASSERT_EQUAL_UINT(16, enc_frame_cost_x10(1000, 1600));
    TEST_ASSERT_EQUAL_UINT(10, enc_frame_cost_x10(1000, 800));
    TEST_ASSERT_EQUAL_UINT(40, enc_frame_cost_x10(1000, 9000));

    /* 9.0 mono encodes a core: K 2.0 -> 1 a core (2), K 1.5 -> 2 (4), K 1.3 -> 3 (6), K 1.2 -> 8, K 1.0 -> 8 */
    TEST_ASSERT_EQUAL_UINT(2, enc_frame_stereo_max(20, 90));
    TEST_ASSERT_EQUAL_UINT(2, enc_frame_stereo_max(0, 90)); /* unknown: the default 2.0 */
    TEST_ASSERT_EQUAL_UINT(4, enc_frame_stereo_max(15, 90));
    TEST_ASSERT_EQUAL_UINT(6, enc_frame_stereo_max(13, 90));
    TEST_ASSERT_EQUAL_UINT(8, enc_frame_stereo_max(12, 90));
    TEST_ASSERT_EQUAL_UINT(8, enc_frame_stereo_max(10, 80));
    TEST_ASSERT_EQUAL_UINT(0, enc_frame_stereo_max(11, 80)); /* no room above 16 mono */
    TEST_ASSERT_EQUAL_UINT(0, enc_frame_stereo_max(40, 100));
}

void run_enc_frame_tests(void)
{
    RUN_TEST(test_mono_as_before);
    RUN_TEST(test_stereo_interleaved);
    RUN_TEST(test_mix_over_stereo_max);
    RUN_TEST(test_channel_outside_session);
    RUN_TEST(test_stereo_set_and_restart);
    RUN_TEST(test_cost_and_stereo_max);
    RUN_TEST(test_stereo_room_set);
}
