/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The stream tap's work with the encoder card (ADR-0035, docs/multicast.md "Encoder-card streams: the tap's work"):
 * the rounding is audio_hub's, only the channels the hub's encoders read are rounded, the card carrying every stream
 * rounds nothing, a fallback rounds again from the next block, the hub's streams keep their sound (silence and
 * bit-identical detection), and the cost windows.
 */
#include "mcast_sound.h"
#include "mcast_tap.h"
#include "unity.h"

#include <string.h>

#define N    240u /* a 5 ms block */
#define WIDE 16u

/* audio_hub's rounding (hub_feed.c), as net_mcast's tap did it before. */
static int16_t ref_s16(int32_t x)
{
    const int64_t v = ((int64_t)x + 0x8000) >> 16;
    return (int16_t)(v > INT16_MAX ? INT16_MAX : v);
}

static uint32_t s_rng = 12345u;
static int32_t rnd32(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (int32_t)s_rng;
}

static int32_t s_in[N * WIDE];
static int16_t s_out[N * MCAST_TAP_CH];

static void fill_wide(void)
{
    for (unsigned k = 0; k < N * WIDE; k++) {
        s_in[k] = rnd32();
    }
}

static void test_rounding_matches_audio_hub(void)
{
    static const int32_t edge[] = {0,          1,          -1,         0x7FFF,      0x8000,     0x8001,
                                   -0x8000,    -0x8001,    0x17FFF,    0x18000,     -0x18000,   INT32_MAX,
                                   INT32_MIN,  0x7FFF7FFF, 0x7FFF8000, (int32_t)0x80008000u, (int32_t)0x80007FFFu};
    for (size_t k = 0; k < sizeof edge / sizeof edge[0]; k++) {
        TEST_ASSERT_EQUAL_INT16(ref_s16(edge[k]), mcast_tap_s16(edge[k]));
    }
    for (int k = 0; k < 200000; k++) {
        const int32_t x = rnd32();
        TEST_ASSERT_EQUAL_INT16(ref_s16(x), mcast_tap_s16(x));
    }
}

static void test_need_follows_the_hub_streams(void)
{
    /* broadcasts 1..4 on channels 0..3, phone streams 5..8 on 4..7, 9..16 no hub feed */
    uint8_t ch[16];
    for (int i = 0; i < 16; i++) {
        ch[i] = (uint8_t)(i < 8 ? i : 0);
    }
    TEST_ASSERT_EQUAL_HEX8(0xFF, mcast_tap_need(0x00FFu, ch, 16)); /* no card: the hub encodes 1..8 */
    TEST_ASSERT_EQUAL_HEX8(0x00, mcast_tap_need(0x0000u, ch, 16)); /* the card carries every stream */
    TEST_ASSERT_EQUAL_HEX8(0x30, mcast_tap_need(0x0030u, ch, 16)); /* the hub keeps 5 and 6 */
    ch[4] = 0;                                                     /* stream 5 on broadcast 1's channel */
    TEST_ASSERT_EQUAL_HEX8(0x21, mcast_tap_need(0x0030u, ch, 16)); /* 1 is the card's, 5 still reads channel 0 */
    ch[9] = 200;                                                   /* a channel the ring does not have */
    TEST_ASSERT_EQUAL_HEX8(0x00, mcast_tap_need(0x0200u, ch, 16));
}

static void test_card_mode_rounds_nothing(void)
{
    fill_wide();
    memset(s_out, 0x5A, sizeof s_out); /* PSRAM as malloc left it */
    uint8_t zeroed = 0;
    TEST_ASSERT_EQUAL_UINT(0, mcast_tap_round(s_in, WIDE, s_out, N, 0x00, &zeroed));
    TEST_ASSERT_EQUAL_HEX8(0xFF, zeroed);
    for (unsigned k = 0; k < N * MCAST_TAP_CH; k++) {
        TEST_ASSERT_EQUAL_INT16(0, s_out[k]); /* zeroed once: the ring gets digital silence */
    }
    /* the next blocks touch nothing */
    memset(s_out, 0x5A, sizeof s_out);
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(0, mcast_tap_round(s_in, WIDE, s_out, N, 0x00, &zeroed));
    TEST_ASSERT_EQUAL_HEX8(0x5A, ((uint8_t *)s_out)[0]);
    TEST_ASSERT_EQUAL_HEX8(0x5A, ((uint8_t *)s_out)[sizeof s_out - 1]);
}

static void check_block(uint8_t need)
{
    for (unsigned f = 0; f < N; f++) {
        for (unsigned c = 0; c < MCAST_TAP_CH; c++) {
            const int16_t want = ((need >> c) & 1u) ? ref_s16(s_in[f * WIDE + c]) : 0;
            TEST_ASSERT_EQUAL_INT16(want, s_out[f * MCAST_TAP_CH + c]);
        }
    }
}

static void test_fallback_rounds_from_the_next_block(void)
{
    uint8_t zeroed = 0;
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(8, mcast_tap_round(s_in, WIDE, s_out, N, MCAST_TAP_ALL, &zeroed)); /* before the card */
    check_block(0xFF);
    TEST_ASSERT_EQUAL_HEX8(0x00, zeroed);
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(0, mcast_tap_round(s_in, WIDE, s_out, N, 0x00, &zeroed)); /* the card adopted */
    check_block(0x00);
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(0, mcast_tap_round(s_in, WIDE, s_out, N, 0x00, &zeroed));
    /* the card lost: the hub takes streams 1..8 back, the very next block is whole again */
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(8, mcast_tap_round(s_in, WIDE, s_out, N, 0xFF, &zeroed));
    check_block(0xFF);
    TEST_ASSERT_EQUAL_HEX8(0x00, zeroed);
    /* the card back for some: partial blocks round only the hub's channels, the others stay zero */
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(3, mcast_tap_round(s_in, WIDE, s_out, N, 0x31, &zeroed));
    check_block(0x31);
    TEST_ASSERT_EQUAL_HEX8(0xCE, zeroed);
    fill_wide();
    TEST_ASSERT_EQUAL_UINT(2, mcast_tap_round(s_in, WIDE, s_out, N, 0x11, &zeroed));
    check_block(0x11);
    TEST_ASSERT_EQUAL_HEX8(0xEE, zeroed);
    /* the 8-wide case (in_ch 8) rounds the same */
    static int32_t in8[N * MCAST_TAP_CH];
    for (unsigned k = 0; k < N * MCAST_TAP_CH; k++) {
        in8[k] = rnd32();
    }
    zeroed = 0;
    TEST_ASSERT_EQUAL_UINT(8, mcast_tap_round(in8, MCAST_TAP_CH, s_out, N, 0xFF, &zeroed));
    for (unsigned k = 0; k < N * MCAST_TAP_CH; k++) {
        TEST_ASSERT_EQUAL_INT16(ref_s16(in8[k]), s_out[k]);
    }
}

/* The hub's streams' sound as the sender sees it (mcast_sound_silent / mcast_sound_same on the ring's channels) is the
 * same as with every channel rounded. */
static void test_hub_streams_keep_their_sound(void)
{
    static int16_t all[N * MCAST_TAP_CH];
    for (int round = 0; round < 4; round++) {
        for (unsigned f = 0; f < N; f++) {
            const int32_t music = rnd32();
            for (unsigned c = 0; c < WIDE; c++) {
                int32_t v = music;
                if (c == 1 || c == 6) {
                    v = (int32_t)((rnd32() & 0x1FFFF) - 0x10000); /* within +-1 in 16 bits: digital silence */
                } else if (c == 2) {
                    v = rnd32(); /* its own sound */
                }
                s_in[f * WIDE + c] = v; /* 0, 3, 4, 5, 7: the same */
            }
        }
        uint8_t z_all = 0, z = 0;
        (void)mcast_tap_round(s_in, WIDE, all, N, 0xFF, &z_all);
        const uint8_t need = round & 1 ? 0xF6 : 0x47; /* the hub's channels; the card carries the others */
        (void)mcast_tap_round(s_in, WIDE, s_out, N, need, &z);
        for (unsigned c = 0; c < MCAST_TAP_CH; c++) {
            if (!((need >> c) & 1u)) {
                continue;
            }
            TEST_ASSERT_EQUAL(mcast_sound_silent(all + c, N, MCAST_TAP_CH),
                              mcast_sound_silent(s_out + c, N, MCAST_TAP_CH));
            for (unsigned d = 0; d < c; d++) {
                if ((need >> d) & 1u) {
                    TEST_ASSERT_EQUAL(mcast_sound_same(all + d, all + c, N, MCAST_TAP_CH),
                                      mcast_sound_same(s_out + d, s_out + c, N, MCAST_TAP_CH));
                }
            }
        }
        TEST_ASSERT_TRUE(mcast_sound_silent(s_out + 6, N, MCAST_TAP_CH) || !((need >> 6) & 1u));
        if ((need & 0x09) == 0x09) {
            TEST_ASSERT_TRUE(mcast_sound_same(s_out + 0, s_out + 3, N, MCAST_TAP_CH));
        }
    }
}

static void test_cost_window(void)
{
    mcast_tap_cost_t c = {0};
    mcast_tap_snap_t s;
    memset(&s, 0, sizeof s);
    uint32_t cyc[MCAST_TAP_PARTS];
    for (uint32_t b = 0; b < MCAST_TAP_COST_BLOCKS - 1u; b++) {
        cyc[MCAST_TAP_ROUND] = 0;
        cyc[MCAST_TAP_RING] = 1000;
        cyc[MCAST_TAP_CARD] = b == 7 ? 90000u : 40000u;
        cyc[MCAST_TAP_REST] = 2000;
        TEST_ASSERT_FALSE(mcast_tap_cost_block(&c, cyc, 0, &s));
    }
    cyc[MCAST_TAP_CARD] = 40000;
    TEST_ASSERT_TRUE(mcast_tap_cost_block(&c, cyc, 0, &s));
    TEST_ASSERT_EQUAL_UINT32(MCAST_TAP_COST_BLOCKS, s.blocks);
    TEST_ASSERT_EQUAL_UINT32(0, s.avg[MCAST_TAP_ROUND]);
    TEST_ASSERT_EQUAL_UINT32(1000, s.avg[MCAST_TAP_RING]);
    TEST_ASSERT_EQUAL_UINT32(40025, s.avg[MCAST_TAP_CARD]); /* (1999 x 40000 + 90000) / 2000 */
    TEST_ASSERT_EQUAL_UINT32(90000, s.max[MCAST_TAP_CARD]);
    TEST_ASSERT_EQUAL_UINT32(43025, s.avg[MCAST_TAP_PARTS]); /* the whole tap */
    TEST_ASSERT_EQUAL_UINT32(93000, s.max[MCAST_TAP_PARTS]);
    TEST_ASSERT_EQUAL_UINT32(0, c.blocks); /* the next window */
    TEST_ASSERT_EQUAL_UINT32(0, c.max[MCAST_TAP_CARD]);

    char line[MCAST_TAP_LINE_CAP];
    const int n = mcast_tap_line(&s, 400, 0x00, line, sizeof line);
    TEST_ASSERT_TRUE(n > 0 && n < (int)sizeof line);
    TEST_ASSERT_EQUAL_STRING("tap 2000 blocks, us avg/max: round 0.0/0.0 ring 2.5/2.5 card 100.1/225.0 rest 5.0/5.0 "
                             "total 107.6/232.5 | ring channels rounded 0.0 of 8 (need 0x00)",
                             line);

    /* rounded channels averaged: half the blocks 8, half 3 */
    for (uint32_t b = 0; b < MCAST_TAP_COST_BLOCKS; b++) {
        (void)mcast_tap_cost_block(&c, cyc, b & 1u ? 8u : 3u, &s);
    }
    TEST_ASSERT_EQUAL_UINT32(55, s.rounded);
    const int n1 = mcast_tap_line(&s, 1, 0xFF, line, sizeof line); /* large values (1 cycle per us) still fit */
    TEST_ASSERT_TRUE(n1 > 0 && n1 < (int)sizeof line);
}

void run_mcast_tap_tests(void)
{
    RUN_TEST(test_rounding_matches_audio_hub);
    RUN_TEST(test_need_follows_the_hub_streams);
    RUN_TEST(test_card_mode_rounds_nothing);
    RUN_TEST(test_fallback_rounds_from_the_next_block);
    RUN_TEST(test_hub_streams_keep_their_sound);
    RUN_TEST(test_cost_window);
}
