/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for tx_tdm_check: the S31's per-slot checker reads exactly what the P4's tdmtest image sends.
 * The streams are made with the P4's own generator (fw-p4-hub/components/audio_hub/tdm_pattern.c,
 * linked into this test only), so a change on either side that breaks the agreement fails here.
 */
#include "tx_tdm_check.h"
#include "tdm_pattern.h"
#include "unity.h"

#include <string.h>

#define SLOTS  4u
#define FRAMES 2000u
#define FIRST  (TDM_PAT_COUNT_MASK - 700u) /* the 20-bit counter wraps inside the stream */

static uint32_t s_words[FRAMES * SLOTS];
static uint8_t s_packed[FRAMES * SLOTS * 3];
static tx_tdm_check_t s_c;

static void make_stream(void)
{
    tdm_pat_fill(s_words, FRAMES, SLOTS, FIRST);
}

/* The 4 x 24 fallback: the driver stores each 24-bit slot as 3 bytes, low byte first. */
static void make_packed(void)
{
    uint8_t *p = s_packed;
    for (uint32_t f = 0; f < FRAMES; f++) {
        for (uint32_t k = 0; k < SLOTS; k++) {
            uint32_t s = tdm_pat_sample(k, FIRST + f);
            *p++ = (uint8_t)s;
            *p++ = (uint8_t)(s >> 8);
            *p++ = (uint8_t)(s >> 16);
        }
    }
}

static void assert_clean(uint32_t k, uint64_t words)
{
    const tx_tdm_counts_t *n = &s_c.slot[k].n;
    TEST_ASSERT_TRUE(n->locked);
    TEST_ASSERT_EQUAL_UINT64(words, n->words);
    TEST_ASSERT_EQUAL_UINT64(0, n->unlocked); /* the first word locks (and is not counted) */
    TEST_ASSERT_EQUAL_UINT64(0, n->bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, n->slot_err);
    TEST_ASSERT_EQUAL_UINT64(0, n->lowbyte_err);
    TEST_ASSERT_EQUAL_UINT64(0, n->slips);
    TEST_ASSERT_EQUAL_UINT32(0, n->lock_losses);
}

static void test_pattern_matches_the_p4(void)
{
    for (uint32_t k = 0; k < 8; k++) {
        for (uint32_t f = 0; f < 3000; f += 7) {
            const uint32_t n = (FIRST + f * 131u) & TDM_PAT_COUNT_MASK;
            TEST_ASSERT_EQUAL_HEX32(tdm_pat_sample(k, n), tx_tdm_pat_sample(k, n));
            uint32_t dk;
            uint32_t df;
            TEST_ASSERT_TRUE(tx_tdm_pat_decode(tdm_pat_sample(k, n), &dk, &df));
            TEST_ASSERT_EQUAL_UINT32(k, dk);
            TEST_ASSERT_EQUAL_UINT32(n, df);
        }
    }
}

static void test_init_rejects_bad_geometry(void)
{
    TEST_ASSERT_FALSE(tx_tdm_check_init(&s_c, 0, 4));
    TEST_ASSERT_FALSE(tx_tdm_check_init(&s_c, 9, 4));
    TEST_ASSERT_FALSE(tx_tdm_check_init(&s_c, 4, 2));
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, 4, 3));
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, 8, 4));
}

static void test_clean_32bit_stream_in_pieces(void)
{
    make_stream();
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    /* Fed in uneven DMA-sized pieces: the state carries across blocks. */
    uint32_t done = 0;
    const uint32_t piece[] = {240, 1, 239, 480, 37};
    for (int i = 0; done < FRAMES; i = (i + 1) % 5) {
        uint32_t n = piece[i] < FRAMES - done ? piece[i] : FRAMES - done;
        tx_tdm_check_feed(&s_c, &s_words[done * SLOTS], n);
        done += n;
    }
    for (uint32_t k = 0; k < SLOTS; k++) {
        assert_clean(k, FRAMES - 1);
    }
}

static void test_clean_packed_24bit_stream(void)
{
    make_packed();
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 3));
    tx_tdm_check_feed(&s_c, s_packed, FRAMES);
    for (uint32_t k = 0; k < SLOTS; k++) {
        assert_clean(k, FRAMES - 1);
    }
}

static void test_to_s32_gives_the_left_aligned_words(void)
{
    static int32_t out[FRAMES * SLOTS];
    make_stream();
    make_packed();
    tx_tdm_to_s32(s_packed, 3, FRAMES, SLOTS, out);
    TEST_ASSERT_EQUAL_HEX32_ARRAY(s_words, (uint32_t *)out, FRAMES * SLOTS);
    memset(out, 0, sizeof out);
    tx_tdm_to_s32(s_words, 4, FRAMES, SLOTS, out);
    TEST_ASSERT_EQUAL_HEX32_ARRAY(s_words, (uint32_t *)out, FRAMES * SLOTS);
}

static void test_one_wrong_bit_is_a_bit_error_of_that_slot_only(void)
{
    make_stream();
    s_words[500 * SLOTS + 2] ^= 1u << (8 + 5);  /* a counter bit: still reads as a valid word */
    s_words[900 * SLOTS + 3] ^= 1u << (8 + 21); /* a slot-id bit */
    s_words[1300 * SLOTS + 1] ^= 1u << 31;      /* the polarity bit */
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    tx_tdm_check_feed(&s_c, s_words, FRAMES);
    assert_clean(0, FRAMES - 1);
    for (uint32_t k = 1; k < SLOTS; k++) {
        TEST_ASSERT_EQUAL_UINT64(1, s_c.slot[k].n.bit_err);
        TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[k].n.slips);
        TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[k].n.slot_err);
    }
}

static void test_low_byte_counts_only_the_placement(void)
{
    make_stream();
    s_words[700 * SLOTS + 1] |= 0x01;
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    tx_tdm_check_feed(&s_c, s_words, FRAMES);
    TEST_ASSERT_EQUAL_UINT64(1, s_c.slot[1].n.lowbyte_err);
    TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[1].n.bit_err);
    assert_clean(0, FRAMES - 1);
}

static void test_lost_frames_are_one_slip_per_slot(void)
{
    make_stream();
    /* Frames 1000-1002 lost: the stream jumps by three. */
    memmove(&s_words[1000 * SLOTS], &s_words[1003 * SLOTS], (FRAMES - 1003) * SLOTS * 4);
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    tx_tdm_check_feed(&s_c, s_words, FRAMES - 3);
    for (uint32_t k = 0; k < SLOTS; k++) {
        TEST_ASSERT_EQUAL_UINT64(1, s_c.slot[k].n.slips);
        TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[k].n.bit_err);
        TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[k].n.slot_err);
        TEST_ASSERT_TRUE(s_c.slot[k].n.locked);
    }
}

static void test_swapped_slots_are_slot_errors(void)
{
    make_stream();
    /* Slots 1 and 2 swapped in one frame (ids 01/10: two bits apart). Ids one bit apart (0/1) read as
     * one bit error, the same rule as the P4's checker: one wrong bit is never called misalignment. */
    uint32_t *f = &s_words[800 * SLOTS];
    uint32_t t = f[1];
    f[1] = f[2];
    f[2] = t;
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    tx_tdm_check_feed(&s_c, s_words, FRAMES);
    TEST_ASSERT_EQUAL_UINT64(1, s_c.slot[1].n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(1, s_c.slot[2].n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[1].n.bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[2].n.slips);
    assert_clean(0, FRAMES - 1);
    assert_clean(3, FRAMES - 1);
}

static void test_a_word_shift_drops_the_lock_and_relocks(void)
{
    make_stream();
    /* From frame 600 on, every word arrives one slot late (a lost word: frame alignment gone). */
    memmove(&s_words[600 * SLOTS + 1], &s_words[600 * SLOTS], ((FRAMES - 600) * SLOTS - 1) * 4);
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    tx_tdm_check_feed(&s_c, s_words, FRAMES);
    TEST_ASSERT_TRUE(s_c.slot[0].n.slot_err >= TX_TDM_LOCK_LOSS); /* slot 3's words of the frame before */
    TEST_ASSERT_TRUE(s_c.slot[2].n.slot_err >= TX_TDM_LOCK_LOSS); /* slot 1's: two id bits apart */
    for (uint32_t k = 0; k < SLOTS; k++) {
        TEST_ASSERT_TRUE(s_c.slot[k].n.slot_err + s_c.slot[k].n.bit_err >= TX_TDM_LOCK_LOSS);
        TEST_ASSERT_EQUAL_UINT32(1, s_c.slot[k].n.lock_losses);
        TEST_ASSERT_FALSE(s_c.slot[k].n.locked); /* another slot's words never relock this slot */
    }
}

static void test_reset_keeps_the_lock(void)
{
    make_stream();
    TEST_ASSERT_TRUE(tx_tdm_check_init(&s_c, SLOTS, 4));
    tx_tdm_check_feed(&s_c, s_words, 1000);
    tx_tdm_check_reset_counts(&s_c);
    tx_tdm_check_feed(&s_c, &s_words[1000 * SLOTS], FRAMES - 1000);
    TEST_ASSERT_TRUE(s_c.slot[3].n.locked);
    TEST_ASSERT_EQUAL_UINT64(FRAMES - 1000, s_c.slot[3].n.words);
    TEST_ASSERT_EQUAL_UINT64(0, s_c.slot[3].n.unlocked);
    TEST_ASSERT_TRUE(tx_tdm_slot_pass(&s_c.slot[3].n, 0, 3));
    TEST_ASSERT_FALSE(tx_tdm_slot_pass(&s_c.slot[3].n, 1, 3));   /* a driver overflow */
    TEST_ASSERT_FALSE(tx_tdm_slot_pass(&s_c.slot[3].n, 0, 101)); /* the rate */
    TEST_ASSERT_TRUE(tx_tdm_slot_pass(&s_c.slot[3].n, 0, -100));
}

static void test_rate_ppm(void)
{
    TEST_ASSERT_EQUAL_INT32(0, tx_tdm_rate_ppm(48000, 1000000, 48000));
    TEST_ASSERT_EQUAL_INT32(104, tx_tdm_rate_ppm(48005, 1000000, 48000));
    TEST_ASSERT_EQUAL_INT32(-104, tx_tdm_rate_ppm(47995, 1000000, 48000));
    TEST_ASSERT_EQUAL_INT32(2, tx_tdm_rate_ppm(28800058ull, 600000000ull, 48000)); /* 10 min, +2 ppm */
    TEST_ASSERT_EQUAL_INT32(0, tx_tdm_rate_ppm(5, 0, 48000));
}

void run_tdm_check_tests(void);
void run_tdm_check_tests(void)
{
    RUN_TEST(test_pattern_matches_the_p4);
    RUN_TEST(test_init_rejects_bad_geometry);
    RUN_TEST(test_clean_32bit_stream_in_pieces);
    RUN_TEST(test_clean_packed_24bit_stream);
    RUN_TEST(test_to_s32_gives_the_left_aligned_words);
    RUN_TEST(test_one_wrong_bit_is_a_bit_error_of_that_slot_only);
    RUN_TEST(test_low_byte_counts_only_the_placement);
    RUN_TEST(test_lost_frames_are_one_slip_per_slot);
    RUN_TEST(test_swapped_slots_are_slot_errors);
    RUN_TEST(test_a_word_shift_drops_the_lock_and_relocks);
    RUN_TEST(test_reset_keeps_the_lock);
    RUN_TEST(test_rate_ppm);
}
