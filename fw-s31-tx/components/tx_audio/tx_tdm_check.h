/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_tdm_check - the S31 side of the TDM bus test (Test 3.1b, ADR-0021; pure C, host-tested in
 * test/test_tx_tdm_check.c against the P4's own generator, fw-p4-hub/components/audio_hub/tdm_pattern.c).
 *
 * The P4 (fw-p4-hub tdmtest, case T1, bus A) sends in slot k of frame n the 24-bit sample
 *   even frames  s = (k << 20) | (n & 0xFFFFF)
 *   odd frames   s = ~((k << 20) | (n & 0xFFFFF)) & 0xFFFFFF
 * either left-aligned in a 32-bit slot (s << 8, so the low byte must arrive as 0) or, in the 4 x 24-bit
 * fallback (4.608 MHz), as a 24-bit slot that the I2S driver stores packed as 3 bytes, low byte first.
 *
 * Unlike the P4's frame checker, every slot is checked on its own, so the bench log names the slot
 * that fails. Per slot: bit errors (wrong bits), slot errors (another slot's word: misalignment),
 * low-byte errors (24-in-32 placement), slips (the frame counter jumped) and lock losses.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TX_TDM_MAX_SLOTS   8u
#define TX_TDM_COUNT_MASK  0xFFFFFu  /* the frame counter's 20 bits */
#define TX_TDM_LOCK_LOSS   16u       /* bad words in a row (not a slip) that drop a slot's lock */
#define TX_TDM_PASS_PPM    100       /* pass: frame rate within +-this of 48 kHz */

/** The 24-bit pattern sample of slot `slot` in frame `frame` (the same formula as the P4's). */
uint32_t tx_tdm_pat_sample(uint32_t slot, uint32_t frame);

/** The one reading of a 24-bit value: true when the counter's parity fits the polarity. */
bool tx_tdm_pat_decode(uint32_t sample24, uint32_t *slot, uint32_t *frame);

typedef struct {
    uint64_t words;       /* words checked while locked */
    uint64_t unlocked;    /* words seen while not locked */
    uint64_t bit_err;     /* wrong bits (XOR popcount) */
    uint64_t slot_err;    /* words that are another slot's valid word (misalignment) */
    uint64_t lowbyte_err; /* 32-bit slots: words whose low byte is not 0 */
    uint64_t slips;       /* the counter jumped (a valid word of this slot, another frame number) */
    uint32_t lock_losses;
    bool locked;
} tx_tdm_counts_t;

typedef struct {
    uint32_t next;    /* frame number expected next */
    uint32_t bad_run; /* bad words in a row */
    tx_tdm_counts_t n;
} tx_tdm_slot_t;

typedef struct {
    uint8_t total_slots;    /* words per frame on the wire */
    uint8_t bytes_per_word; /* 4: 32-bit slots (s << 8); 3: 24-bit slots packed, low byte first */
    tx_tdm_slot_t slot[TX_TDM_MAX_SLOTS];
} tx_tdm_check_t;

/** False on 0 or more than TX_TDM_MAX_SLOTS slots or a word size other than 3 or 4. */
bool tx_tdm_check_init(tx_tdm_check_t *c, uint8_t total_slots, uint8_t bytes_per_word);

/** Checks `frames` received frames (total_slots words each, as the I2S driver stores them). */
void tx_tdm_check_feed(tx_tdm_check_t *c, const void *buf, uint32_t frames);

/** Zeroes the counters, keeps each slot's lock and position (start of a measurement window). */
void tx_tdm_check_reset_counts(tx_tdm_check_t *c);

/** Frame rate against the local clock, in ppm of `nominal_hz` (rounded); 0 when us == 0. */
int32_t tx_tdm_rate_ppm(uint64_t frames, uint64_t us, uint32_t nominal_hz);

/** Pass rule for one slot over a window: locked, words checked, every error counter 0, no lock loss,
 *  no word unlocked, no driver overflow, |ppm| <= TX_TDM_PASS_PPM. */
bool tx_tdm_slot_pass(const tx_tdm_counts_t *n, uint32_t overflows, int32_t ppm);

/** Converts `frames` x `slots` received words to 32-bit left-aligned samples (s << 8): 4-byte words are
 *  copied, 3-byte words are unpacked. `out` holds frames x slots int32 values. */
void tx_tdm_to_s32(const void *in, uint8_t bytes_per_word, uint32_t frames, uint8_t slots, int32_t *out);

#ifdef __cplusplus
}
#endif
