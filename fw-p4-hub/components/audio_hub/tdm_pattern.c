/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tdm_pattern.h"

#include <string.h>

#define SAMPLE_MASK 0xFFFFFFu

uint32_t tdm_pat_sample(uint32_t slot, uint32_t frame)
{
    const uint32_t v = ((slot & 0xFu) << 20) | (frame & TDM_PAT_COUNT_MASK);
    return (frame & 1u) ? (~v & SAMPLE_MASK) : v;
}

void tdm_pat_fill(uint32_t *words, uint32_t frames, uint32_t total_slots, uint32_t first)
{
    for (uint32_t f = 0; f < frames; f++) {
        for (uint32_t k = 0; k < total_slots; k++) {
            *words++ = tdm_pat_word(k, first + f);
        }
    }
}

bool tdm_pat_decode(uint32_t sample24, uint32_t *slot, uint32_t *frame)
{
    const uint32_t s = sample24 & SAMPLE_MASK;
    const bool odd = (s >> 23) & 1u;
    const uint32_t v = odd ? (~s & SAMPLE_MASK) : s;
    *slot = v >> 20;
    *frame = v & TDM_PAT_COUNT_MASK;
    return (*frame & 1u) == (odd ? 1u : 0u);
}

static uint32_t popcount24(uint32_t x)
{
    return (uint32_t)__builtin_popcount(x & SAMPLE_MASK);
}

/* Distance between two 20-bit frame numbers, either direction. */
static uint32_t frame_dist(uint32_t a, uint32_t b)
{
    const uint32_t d = (a - b) & TDM_PAT_COUNT_MASK;
    return d > TDM_PAT_COUNT_MASK / 2 ? TDM_PAT_COUNT_MASK + 1u - d : d;
}

bool tdm_check_init(tdm_check_t *c, uint8_t rx_mask, uint8_t total_slots)
{
    memset(c, 0, sizeof *c);
    if (rx_mask == 0 || total_slots == 0 || total_slots > TDM_PAT_MAX_SLOTS || (rx_mask >> total_slots) != 0) {
        return false;
    }
    c->total_slots = total_slots;
    for (uint8_t k = 0; k < total_slots; k++) {
        if (rx_mask & (1u << k)) {
            c->slot_id[c->nslots++] = k;
        }
    }
    return true;
}

/* True when every word of the frame is the pattern of its own slot, all with one frame number. */
static bool frame_reading(const tdm_check_t *c, const uint32_t *w, uint32_t *frame)
{
    uint32_t first = 0;
    for (uint8_t i = 0; i < c->nslots; i++) {
        uint32_t k;
        uint32_t f;
        if (!tdm_pat_decode(w[i] >> 8, &k, &f) || k != c->slot_id[i]) {
            return false;
        }
        if (i == 0) {
            first = f;
        } else if (f != first) {
            return false;
        }
    }
    *frame = first;
    return true;
}

static void check_frame(tdm_check_t *c, const uint32_t *w)
{
    tdm_check_counts_t *n = &c->n;
    if (!n->locked) {
        uint32_t f;
        if (!frame_reading(c, w, &f)) {
            n->unlocked++;
            return;
        }
        n->locked = true;
        c->next = f;
        c->bad_run = 0;
    }
    uint32_t differ = 0;
    for (uint8_t i = 0; i < c->nslots; i++) {
        if (w[i] & 0xFFu) {
            n->lowbyte_err++;
        }
        if ((w[i] >> 8) != tdm_pat_sample(c->slot_id[i], c->next)) {
            differ++;
        }
    }
    n->frames++;
    if (differ == 0) {
        c->next = (c->next + 1u) & TDM_PAT_COUNT_MASK;
        c->bad_run = 0;
        return;
    }
    uint32_t f;
    if (frame_reading(c, w, &f)) { /* a whole, consistent frame with another number: a slip */
        n->slips++;
        c->next = (f + 1u) & TDM_PAT_COUNT_MASK;
        c->bad_run = 0;
        return;
    }
    /* A word that is another slot's (or a neighbouring frame's) valid word, more than one bit away from
     * the expected one, means misalignment, not noise: the frame is a slot error and its valid words
     * count no bits. Otherwise every wrong bit counts (one flipped bit stays a bit error even when it
     * happens to read as a valid word). */
    bool near[TDM_PAT_MAX_SLOTS];
    bool slot_bad = false;
    for (uint8_t i = 0; i < c->nslots; i++) {
        const uint32_t s = w[i] >> 8;
        const uint32_t e = tdm_pat_sample(c->slot_id[i], c->next);
        uint32_t k;
        uint32_t f2;
        near[i] = s != e && tdm_pat_decode(s, &k, &f2) && k < c->total_slots && frame_dist(f2, c->next) <= 2;
        if (near[i] && popcount24(s ^ e) > 1) {
            slot_bad = true;
        }
    }
    for (uint8_t i = 0; i < c->nslots; i++) {
        const uint32_t s = w[i] >> 8;
        const uint32_t e = tdm_pat_sample(c->slot_id[i], c->next);
        if (s != e && !(slot_bad && near[i])) {
            n->bit_err += popcount24(s ^ e);
        }
    }
    if (slot_bad) {
        n->slot_err++;
    }
    c->next = (c->next + 1u) & TDM_PAT_COUNT_MASK;
    if (++c->bad_run >= TDM_PAT_LOCK_LOSS) {
        n->locked = false;
        n->lock_losses++;
        c->bad_run = 0;
    }
}

void tdm_check_feed(tdm_check_t *c, const uint32_t *words, uint32_t frames)
{
    for (uint32_t f = 0; f < frames; f++) {
        check_frame(c, words + (size_t)f * c->nslots);
    }
}

void tdm_check_skip(tdm_check_t *c, uint32_t frames)
{
    if (c->n.locked) {
        c->next = (c->next + frames) & TDM_PAT_COUNT_MASK;
    }
}

bool tdm_block_stale(uint32_t done, uint32_t block, uint32_t desc)
{
    return desc < 2u || (uint32_t)(done - block) >= desc - 1u;
}

void tdm_check_reset_counts(tdm_check_t *c)
{
    const bool locked = c->n.locked;
    memset(&c->n, 0, sizeof c->n);
    c->n.locked = locked;
}

bool tdm_check_pass(const tdm_check_counts_t *n, uint32_t overflows, bool rate_measured, int32_t ppm)
{
    const uint32_t mag = ppm < 0 ? (uint32_t)(-(int64_t)ppm) : (uint32_t)ppm;
    return n->locked && n->frames > 0 && n->bit_err == 0 && n->slot_err == 0 && n->lowbyte_err == 0 &&
           n->slips == 0 && n->lock_losses == 0 && n->unlocked == 0 && overflows == 0 && rate_measured &&
           mag <= TDM_PAT_PASS_PPM;
}

const tdm_clk_candidate_t TDM_CLK_CANDIDATES[] = {
    {"APLL 98.304 MHz (the source)", 98304000u},
    {"I2S2 MCLK 49.152 MHz (1024 fs, the module clock)", 49152000u},
    {"XTAL 40 MHz", 40000000u},
    {"I2S2 BCLK 12.288 MHz (256 fs)", 12288000u},
};
const int TDM_CLK_CANDIDATE_COUNT = (int)(sizeof TDM_CLK_CANDIDATES / sizeof TDM_CLK_CANDIDATES[0]);

int tdm_clk_match(uint64_t measured_hz, uint32_t divider, int32_t *ppm)
{
    *ppm = 0;
    if (measured_hz == 0 || divider == 0) {
        return -1;
    }
    const int64_t src = (int64_t)(measured_hz * divider);
    int best = -1;
    int64_t best_ppm = 0;
    for (int i = 0; i < TDM_CLK_CANDIDATE_COUNT; i++) {
        const int64_t hz = TDM_CLK_CANDIDATES[i].hz;
        const int64_t num = (src - hz) * 1000000;
        const int64_t p = num >= 0 ? (num + hz / 2) / hz : -((-num + hz / 2) / hz);
        if (best < 0 || (p < 0 ? -p : p) < (best_ppm < 0 ? -best_ppm : best_ppm)) {
            best = i;
            best_ppm = p;
        }
    }
    if (best_ppm > 20000 || best_ppm < -20000) {
        return -1;
    }
    *ppm = (int32_t)best_ppm;
    return best;
}
