/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the TDM bus test's pattern and checker (tdm_pattern.c; Test 3.1a, ADR-0021). The
 * firmware feeds the checker exactly as here: the words the I2S driver stores for the receive mask's
 * slots, frame after frame.
 */
#include "tdm_pattern.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

#define MAXF 400

static uint32_t s_tx[MAXF * TDM_PAT_MAX_SLOTS];
static uint32_t s_rx[MAXF * TDM_PAT_MAX_SLOTS];

/* What a receiver with rx_mask stores of `frames` sent frames of `total` slots. */
static uint32_t pick(const uint32_t *tx, uint32_t frames, uint8_t total, uint8_t rx_mask, uint32_t *rx)
{
    uint32_t n = 0;
    for (uint32_t f = 0; f < frames; f++) {
        for (uint8_t k = 0; k < total; k++) {
            if (rx_mask & (1u << k)) {
                rx[n++] = tx[f * total + k];
            }
        }
    }
    return n;
}

static void assert_clean(const tdm_check_t *c, uint64_t frames)
{
    TEST_ASSERT_TRUE(c->n.locked);
    TEST_ASSERT_EQUAL_UINT64(frames, c->n.frames);
    TEST_ASSERT_EQUAL_UINT64(0, c->n.bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, c->n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(0, c->n.lowbyte_err);
    TEST_ASSERT_EQUAL_UINT64(0, c->n.slips);
    TEST_ASSERT_EQUAL_UINT32(0, c->n.lock_losses);
}

static void test_pattern_values(void)
{
    TEST_ASSERT_EQUAL_HEX32(0x000000, tdm_pat_sample(0, 0));
    TEST_ASSERT_EQUAL_HEX32(0x300002, tdm_pat_sample(3, 2));
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFE, tdm_pat_sample(1, 1)); /* ~0x100001 */
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFE, tdm_pat_sample(7, 0xFFFFE));
    TEST_ASSERT_EQUAL_HEX32(0x800000, tdm_pat_sample(7, 0xFFFFF)); /* ~0x7FFFFF */
    TEST_ASSERT_EQUAL_HEX32(tdm_pat_sample(2, 5), tdm_pat_sample(2, 5 + (1u << 20))); /* 20-bit counter */
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFE00, tdm_pat_word(1, 1)); /* left-aligned: low byte 0 */
    uint32_t w[8];
    tdm_pat_fill(w, 2, 4, 10);
    TEST_ASSERT_EQUAL_HEX32(tdm_pat_word(3, 10), w[3]);
    TEST_ASSERT_EQUAL_HEX32(tdm_pat_word(0, 11), w[4]);
}

static void test_decode_round_trip(void)
{
    const uint32_t frames[] = {0, 1, 2, 3, 0x7FFFF, 0x80000, 0xFFFFE, 0xFFFFF, 123456};
    for (uint32_t k = 0; k < TDM_PAT_MAX_SLOTS; k++) {
        for (size_t i = 0; i < sizeof frames / sizeof frames[0]; i++) {
            uint32_t slot;
            uint32_t f;
            TEST_ASSERT_TRUE(tdm_pat_decode(tdm_pat_sample(k, frames[i]), &slot, &f));
            TEST_ASSERT_EQUAL_UINT32(k, slot);
            TEST_ASSERT_EQUAL_UINT32(frames[i], f);
        }
    }
    uint32_t slot;
    uint32_t f;
    TEST_ASSERT_FALSE(tdm_pat_decode(0x000001, &slot, &f)); /* even reading, odd counter */
    TEST_ASSERT_FALSE(tdm_pat_decode(0xFFFFFF, &slot, &f)); /* odd reading, even counter */
}

static void test_init_rejects_bad_masks(void)
{
    tdm_check_t c;
    TEST_ASSERT_FALSE(tdm_check_init(&c, 0, 4));
    TEST_ASSERT_FALSE(tdm_check_init(&c, 0x10, 4)); /* slot 4 of a 4-slot frame */
    TEST_ASSERT_FALSE(tdm_check_init(&c, 0x1, 9));
    TEST_ASSERT_TRUE(tdm_check_init(&c, 0x0A, 4));
    TEST_ASSERT_EQUAL_UINT8(2, c.nslots);
    TEST_ASSERT_EQUAL_UINT8(1, c.slot_id[0]);
    TEST_ASSERT_EQUAL_UINT8(3, c.slot_id[1]);
}

/* Bus A/B (4 x 32, every slot), bus A's ADC input (slots 0-1) and bus C (8 x 32), across the 20-bit wrap. */
static void test_clean_streams_pass(void)
{
    const struct {
        uint8_t total, mask;
    } cases[] = {{4, 0x0F}, {4, 0x03}, {8, 0xFF}};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        tdm_pat_fill(s_tx, MAXF, cases[i].total, 0xFFFFF - 100);
        pick(s_tx, MAXF, cases[i].total, cases[i].mask, s_rx);
        tdm_check_t c;
        TEST_ASSERT_TRUE(tdm_check_init(&c, cases[i].mask, cases[i].total));
        tdm_check_feed(&c, s_rx, MAXF);
        assert_clean(&c, MAXF);
        TEST_ASSERT_EQUAL_UINT64(0, c.n.unlocked);
        TEST_ASSERT_TRUE(tdm_check_pass(&c.n, 0, true, 0));
    }
}

/* Fed in pieces of any size, the result is the same (the firmware reads DMA blocks). */
static void test_pieces(void)
{
    tdm_pat_fill(s_tx, MAXF, 4, 7);
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 1);
    tdm_check_feed(&c, s_tx + 4, 120);
    tdm_check_feed(&c, s_tx + 4 * 121, MAXF - 121);
    assert_clean(&c, MAXF);
}

static void test_one_flipped_bit(void)
{
    tdm_pat_fill(s_tx, 100, 4, 0);
    s_tx[50 * 4 + 2] ^= 1u << 20; /* bit 12 of the 24 */
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 100);
    TEST_ASSERT_EQUAL_UINT64(1, c.n.bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.slips);
    TEST_ASSERT_EQUAL_UINT64(100, c.n.frames);
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 0));
    /* A flip in the slot id bits reads as another slot's word but stays one bit error. */
    tdm_pat_fill(s_tx, 100, 4, 0);
    s_tx[60 * 4 + 1] ^= 1u << 29; /* slot 1 -> slot 3 */
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 100);
    TEST_ASSERT_EQUAL_UINT64(1, c.n.bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.slot_err);
}

static void test_low_byte(void)
{
    tdm_pat_fill(s_tx, 100, 8, 0);
    s_tx[10 * 8 + 5] |= 0x01;
    tdm_check_t c;
    tdm_check_init(&c, 0xFF, 8);
    tdm_check_feed(&c, s_tx, 100);
    TEST_ASSERT_EQUAL_UINT64(1, c.n.lowbyte_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.bit_err);
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 0));
}

static void test_slip_lost_and_doubled_frames(void)
{
    /* 5 frames lost after frame 40. */
    tdm_pat_fill(s_tx, 100, 4, 0);
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 40);
    tdm_check_feed(&c, s_tx + 45 * 4, 55);
    TEST_ASSERT_EQUAL_UINT64(1, c.n.slips);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(95, c.n.frames);
    TEST_ASSERT_TRUE(c.n.locked);
    /* One frame twice. */
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 41);
    tdm_check_feed(&c, s_tx + 40 * 4, 60);
    TEST_ASSERT_EQUAL_UINT64(1, c.n.slips);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.bit_err);
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 0));
}

static void test_swapped_slots(void)
{
    tdm_pat_fill(s_tx, 100, 4, 0);
    const uint32_t t = s_tx[30 * 4 + 1];
    s_tx[30 * 4 + 1] = s_tx[30 * 4 + 2];
    s_tx[30 * 4 + 2] = t;
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 100);
    TEST_ASSERT_EQUAL_UINT64(1, c.n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.bit_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.slips);
}

/* WS one slot late from frame 20 on: every frame is misaligned, the lock goes after 16 of them and
 * does not come back (no frame reads right). */
static void test_slot_misalignment_drops_the_lock(void)
{
    tdm_pat_fill(s_tx, MAXF + 1, 4, 0);
    memcpy(s_rx, s_tx, 20 * 4 * sizeof(uint32_t));
    memcpy(s_rx + 20 * 4, s_tx + 20 * 4 + 1, (MAXF - 20) * 4 * sizeof(uint32_t));
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_rx, MAXF);
    TEST_ASSERT_EQUAL_UINT64(TDM_PAT_LOCK_LOSS, c.n.slot_err);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.bit_err); /* misalignment is not counted as noise */
    TEST_ASSERT_EQUAL_UINT32(1, c.n.lock_losses);
    TEST_ASSERT_FALSE(c.n.locked);
    TEST_ASSERT_EQUAL_UINT64(MAXF - 20 - TDM_PAT_LOCK_LOSS, c.n.unlocked);
}

/* Silence before the transmitter starts is "unlocked", not an error; the measurement starts after it. */
static void test_silence_then_lock_then_reset(void)
{
    memset(s_rx, 0, sizeof s_rx);
    tdm_pat_fill(s_rx + 50 * 2, 100, 2, 0); /* 2 of 2 slots kept: a 2-slot frame */
    tdm_check_t c;
    tdm_check_init(&c, 0x03, 2);
    tdm_check_feed(&c, s_rx, 150);
    TEST_ASSERT_EQUAL_UINT64(50, c.n.unlocked);
    TEST_ASSERT_TRUE(c.n.locked);
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 0)); /* the unlocked frames count until a reset */
    tdm_check_reset_counts(&c);
    tdm_pat_fill(s_tx, 10, 2, 100);
    tdm_check_feed(&c, s_tx, 10);
    assert_clean(&c, 10);
    TEST_ASSERT_TRUE(tdm_check_pass(&c.n, 0, true, 0));
}

/* The transmitter stops (zeros, as auto_clear sends on an underflow) for 20 frames, then goes on. */
static void test_dropout_counts_bits_loses_lock_and_relocks(void)
{
    tdm_pat_fill(s_rx, 200, 4, 1000);
    memset(s_rx + 50 * 4, 0, 20 * 4 * sizeof(uint32_t));
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_rx, 200);
    TEST_ASSERT_TRUE(c.n.bit_err > 0);
    TEST_ASSERT_EQUAL_UINT32(1, c.n.lock_losses);
    TEST_ASSERT_EQUAL_UINT64(20 - TDM_PAT_LOCK_LOSS, c.n.unlocked);
    TEST_ASSERT_TRUE(c.n.locked);
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 0));
}

/* One BCLK too many: the serial stream shifted by one bit. */
static void test_one_bit_shift_fails(void)
{
    tdm_pat_fill(s_tx, 101, 4, 0);
    for (uint32_t i = 0; i < 100 * 4; i++) {
        s_rx[i] = (s_tx[i] << 1) | (s_tx[i + 1] >> 31);
    }
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_rx, 100);
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 0));
    TEST_ASSERT_TRUE(c.n.frames == 0 || c.n.bit_err + c.n.slot_err + c.n.lowbyte_err > 0);
}

static void test_pass_rule(void)
{
    tdm_pat_fill(s_tx, 100, 4, 0);
    tdm_check_t c;
    tdm_check_init(&c, 0x0F, 4);
    tdm_check_feed(&c, s_tx, 100);
    TEST_ASSERT_TRUE(tdm_check_pass(&c.n, 0, true, 100));
    TEST_ASSERT_TRUE(tdm_check_pass(&c.n, 0, true, -100));
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, 101));
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, true, -101));
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 1, true, 0));  /* a queue overflow */
    TEST_ASSERT_FALSE(tdm_check_pass(&c.n, 0, false, 0)); /* no rate */
    tdm_check_t never;
    tdm_check_init(&never, 0x0F, 4);
    TEST_ASSERT_FALSE(tdm_check_pass(&never.n, 0, true, 0)); /* nothing received */
}

static void test_clock_output_match(void)
{
    int32_t ppm;
    int i = tdm_clk_match(12288000, 4, &ppm); /* the module clock at /4 */
    TEST_ASSERT_TRUE(i >= 0);
    TEST_ASSERT_EQUAL_UINT32(49152000, TDM_CLK_CANDIDATES[i].hz);
    TEST_ASSERT_EQUAL_INT32(0, ppm);
    i = tdm_clk_match(24576000, 4, &ppm); /* the APLL at /4 */
    TEST_ASSERT_EQUAL_UINT32(98304000, TDM_CLK_CANDIDATES[i].hz);
    i = tdm_clk_match(24576000, 2, &ppm);
    TEST_ASSERT_EQUAL_UINT32(49152000, TDM_CLK_CANDIDATES[i].hz);
    i = tdm_clk_match(12288100, 4, &ppm);
    TEST_ASSERT_EQUAL_INT32(8, ppm);
    TEST_ASSERT_EQUAL_INT(-1, tdm_clk_match(0, 4, &ppm));
    TEST_ASSERT_EQUAL_INT(-1, tdm_clk_match(3000000, 4, &ppm)); /* 12 MHz: 2.3 % from anything */
}

/* The firmware checks 1 DMA block in N in place and skips the others: the frames in between are counted
 * past, so a clean stream stays clean and a frame lost in a skipped block is a slip at the next one. */
static void test_sampled_blocks(void)
{
    enum { BLK = 40, NBLK = 9 };
    tdm_pat_fill(s_tx, BLK * NBLK, 8, 0xFFFF0); /* across the 20-bit wrap */
    tdm_check_t c;
    tdm_check_init(&c, 0xFF, 8);
    tdm_check_skip(&c, BLK); /* unlocked: no effect, the first block fed locks */
    uint64_t fed = 0;
    for (uint32_t b = 0; b < NBLK; b++) {
        if (b % 3 == 0) {
            tdm_check_feed(&c, s_tx + (size_t)b * BLK * 8, BLK);
            fed += BLK;
        } else {
            tdm_check_skip(&c, BLK);
        }
    }
    assert_clean(&c, fed);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.unlocked);

    /* one frame lost inside a skipped block: the next block fed starts one frame later */
    tdm_check_init(&c, 0x0F, 4);
    tdm_pat_fill(s_tx, BLK * 3 + 1, 4, 100);
    tdm_check_feed(&c, s_tx, BLK);
    tdm_check_skip(&c, BLK);                                /* block 1 skipped, and it was one frame short */
    tdm_check_feed(&c, s_tx + (size_t)(2 * BLK + 1) * 4, BLK); /* block 2 as it arrived */
    TEST_ASSERT_EQUAL_UINT64(1, c.n.slips);
    TEST_ASSERT_EQUAL_UINT64(0, c.n.bit_err);
    TEST_ASSERT_EQUAL_UINT32(0, c.n.lock_losses);
    TEST_ASSERT_TRUE(c.n.locked);
}

static void test_block_stale(void)
{
    /* 3 blocks a ring: block 10 completed (done 11) is safe; once block 11 completed, block 12 may have
     * completed uncounted and the DMA be rewriting block 10's buffer */
    TEST_ASSERT_FALSE(tdm_block_stale(11, 10, 3));
    TEST_ASSERT_TRUE(tdm_block_stale(12, 10, 3));
    TEST_ASSERT_TRUE(tdm_block_stale(20, 10, 3));
    TEST_ASSERT_FALSE(tdm_block_stale(14, 10, 6));
    TEST_ASSERT_TRUE(tdm_block_stale(15, 10, 6));
    TEST_ASSERT_FALSE(tdm_block_stale(0, 0xFFFFFFFFu, 3)); /* wraps */
    TEST_ASSERT_TRUE(tdm_block_stale(1, 0xFFFFFFFFu, 3));
    TEST_ASSERT_TRUE(tdm_block_stale(0, 0xFFFFFFFFu, 2)); /* 2 blocks: never safe in place */
    TEST_ASSERT_TRUE(tdm_block_stale(5, 5, 1));
}

void run_tdm_pattern_tests(void)
{
    RUN_TEST(test_sampled_blocks);
    RUN_TEST(test_block_stale);
    RUN_TEST(test_pattern_values);
    RUN_TEST(test_decode_round_trip);
    RUN_TEST(test_init_rejects_bad_masks);
    RUN_TEST(test_clean_streams_pass);
    RUN_TEST(test_pieces);
    RUN_TEST(test_one_flipped_bit);
    RUN_TEST(test_low_byte);
    RUN_TEST(test_slip_lost_and_doubled_frames);
    RUN_TEST(test_swapped_slots);
    RUN_TEST(test_slot_misalignment_drops_the_lock);
    RUN_TEST(test_silence_then_lock_then_reset);
    RUN_TEST(test_dropout_counts_bits_loses_lock_and_relocks);
    RUN_TEST(test_one_bit_shift_fails);
    RUN_TEST(test_pass_rule);
    RUN_TEST(test_clock_output_match);
}
