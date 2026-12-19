/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tdm_pattern - the test pattern and its checker for the TDM bus test (Test 3.1a, ADR-0021; pure C,
 * host-tested in test/test_tdm_pattern.c; the firmware side is tdm_test.c, variant tdmtest).
 *
 * Pattern (docs/research/integ-tdm-s31.md section 4.0), 24 bits per sample, slot k, frame n:
 *   even frames  s = (k << 20) | (n & 0xFFFFF)
 *   odd frames   s = ~((k << 20) | (n & 0xFFFFF)) & 0xFFFFFF
 * sent left-aligned in a 32-bit slot as s << 8, so the low byte of every slot must arrive as 0.
 * It catches bit errors in both polarities, slot swaps and misalignment (the slot id), slips (the frame
 * counter jumps) and the 24-in-32 placement (the low byte).
 *
 * Decoding: with at most 8 slots, bit 23 is 0 in an even frame (k < 8) and 1 in an odd one, so every
 * 24-bit value has exactly one reading; the frame counter's parity must then match the reading. Note
 * that bit 0 of s is 0 in both polarities (n is even in an even frame, ~n is even in an odd one), so a
 * fault stuck at 0 on that one bit position alone is not seen. On a serial data line a fault does not
 * pick one bit position; a one-BCLK shift moves every bit and is caught.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TDM_PAT_MAX_SLOTS   8u
#define TDM_PAT_COUNT_MASK  0xFFFFFu  /* the frame counter's 20 bits */
#define TDM_PAT_RATE_HZ     48000u
#define TDM_PAT_LOCK_LOSS   16u       /* this many bad frames in a row (not a slip) drop the lock */
#define TDM_PAT_PASS_PPM    100u      /* pass: the frame rate within +-this of 48 kHz */
#define TDM_PAT_PASS_S      600u      /* pass: 10 minutes */

/** The 24-bit sample of slot `slot` in frame `frame` (only the counter's low 20 bits are used). */
uint32_t tdm_pat_sample(uint32_t slot, uint32_t frame);

/** The 32-bit slot word: tdm_pat_sample() << 8 (24 valid bits, left-aligned). */
static inline uint32_t tdm_pat_word(uint32_t slot, uint32_t frame)
{
    return tdm_pat_sample(slot, frame) << 8;
}

/** Fills `frames` frames of `total_slots` words each (every slot sent), frame numbers from `first`. */
void tdm_pat_fill(uint32_t *words, uint32_t frames, uint32_t total_slots, uint32_t first);

/** The one reading of a 24-bit value (see above): true when the counter's parity fits the reading. */
bool tdm_pat_decode(uint32_t sample24, uint32_t *slot, uint32_t *frame);

typedef struct {
    uint64_t frames;      /* frames checked while locked */
    uint64_t unlocked;    /* frames seen while not locked (before the first lock, or after a loss) */
    uint64_t bit_err;     /* wrong bits (XOR popcount) in words that are not a valid pattern word nearby */
    uint64_t slot_err;    /* frames with a valid pattern word of another slot or frame in a slot */
    uint64_t lowbyte_err; /* words whose low byte is not 0 (24-in-32 placement) */
    uint64_t slips;       /* frames whose counter jumped (every slot consistent, another frame number) */
    uint32_t lock_losses; /* locks dropped after TDM_PAT_LOCK_LOSS bad frames in a row */
    bool locked;
} tdm_check_counts_t;

typedef struct {
    uint8_t nslots;                     /* words per received frame = slots in the receive mask */
    uint8_t total_slots;                /* slots per frame on the wire */
    uint8_t slot_id[TDM_PAT_MAX_SLOTS]; /* the slot each received word carries, ascending */
    uint32_t next;                      /* the frame number expected next (20 bits) */
    uint32_t bad_run;                   /* bad frames in a row */
    tdm_check_counts_t n;
} tdm_check_t;

/** A checker for the slots in rx_mask (bit k = slot k; at least 1 bit) of a total_slots-slot frame.
 *  False on a mask beyond total_slots or TDM_PAT_MAX_SLOTS. */
bool tdm_check_init(tdm_check_t *c, uint8_t rx_mask, uint8_t total_slots);

/** Checks `frames` received frames (c->nslots words each, as the I2S driver stores them). */
void tdm_check_feed(tdm_check_t *c, const uint32_t *words, uint32_t frames);

/** Sampled checking (the firmware checks 1 DMA block in N, in place): `frames` received frames were not
 *  fed. The frame number expected next moves on by that many, so the next frame fed must continue from
 *  there, and a frame lost or doubled in the gap counts as a slip at that frame. No effect unlocked. */
void tdm_check_skip(tdm_check_t *c, uint32_t frames);

/** In-place checking in a DMA ring of `desc` blocks: true when block number `block` (the count of blocks
 *  completed before it) may already be rewritten, `done` blocks having completed by now. The DMA starts
 *  rewriting it right after block + desc - 1 completes, perhaps before that block's interrupt has counted
 *  it, hence the margin of one. 32-bit counts, wrapping. */
bool tdm_block_stale(uint32_t done, uint32_t block, uint32_t desc);

/** Zeroes the counters, keeps the lock (the start of a measurement after the settle time). */
void tdm_check_reset_counts(tdm_check_t *c);

/** Pass rule of section 4.0: locked, frames counted, no bit/slot/low-byte errors, no slips, no lock
 *  losses, no frames unlocked after the first lock, no queue overflows, |ppm| <= TDM_PAT_PASS_PPM. The
 *  10 minutes are the caller's. rate_measured false = fail (no rate, no pass). */
bool tdm_check_pass(const tdm_check_counts_t *n, uint32_t overflows, bool rate_measured, int32_t ppm);

/*
 * T6: what the clock-output channel carries. CLKOUT_SIG_I2S2 is "I2S2 clock, depends on the driver"
 * (ESP-IDF clk_tree_defs.h): the module clock (MCLK, 49.152 MHz at 1024 fs) or its source (the APLL,
 * 98.304 MHz) are the likely answers. The measured rate times the divider is matched to the nearest of
 * these candidates.
 */
typedef struct {
    const char *name;
    uint32_t hz;
} tdm_clk_candidate_t;

extern const tdm_clk_candidate_t TDM_CLK_CANDIDATES[];
extern const int TDM_CLK_CANDIDATE_COUNT;

/** Index of the candidate nearest to measured_hz * divider, and its deviation in ppm (*ppm); -1 when
 *  nothing was counted or the nearest is more than 2 % away. */
int tdm_clk_match(uint64_t measured_hz, uint32_t divider, int32_t *ppm);

#ifdef __cplusplus
}
#endif
