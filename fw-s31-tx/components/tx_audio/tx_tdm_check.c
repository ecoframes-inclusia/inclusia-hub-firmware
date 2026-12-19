/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tx_tdm_check.h"

#include <string.h>

#define SAMPLE_MASK 0xFFFFFFu

uint32_t tx_tdm_pat_sample(uint32_t slot, uint32_t frame)
{
    const uint32_t v = ((slot & 0xFu) << 20) | (frame & TX_TDM_COUNT_MASK);
    return (frame & 1u) ? (~v & SAMPLE_MASK) : v;
}

bool tx_tdm_pat_decode(uint32_t sample24, uint32_t *slot, uint32_t *frame)
{
    const uint32_t s = sample24 & SAMPLE_MASK;
    const bool odd = (s >> 23) & 1u;
    const uint32_t v = odd ? (~s & SAMPLE_MASK) : s;
    *slot = v >> 20;
    *frame = v & TX_TDM_COUNT_MASK;
    return (*frame & 1u) == (odd ? 1u : 0u);
}

static uint32_t popcount24(uint32_t x)
{
    return (uint32_t)__builtin_popcount(x & SAMPLE_MASK);
}

/* Distance between two 20-bit frame numbers, either direction. */
static uint32_t frame_dist(uint32_t a, uint32_t b)
{
    const uint32_t d = (a - b) & TX_TDM_COUNT_MASK;
    return d > TX_TDM_COUNT_MASK / 2 ? TX_TDM_COUNT_MASK + 1u - d : d;
}

bool tx_tdm_check_init(tx_tdm_check_t *c, uint8_t total_slots, uint8_t bytes_per_word)
{
    memset(c, 0, sizeof *c);
    if (total_slots == 0 || total_slots > TX_TDM_MAX_SLOTS || (bytes_per_word != 3 && bytes_per_word != 4)) {
        return false;
    }
    c->total_slots = total_slots;
    c->bytes_per_word = bytes_per_word;
    return true;
}

static void check_word(tx_tdm_slot_t *sl, uint32_t k, uint32_t total, uint32_t s, uint32_t low)
{
    tx_tdm_counts_t *n = &sl->n;
    uint32_t dk;
    uint32_t df;
    if (!n->locked) {
        if (tx_tdm_pat_decode(s, &dk, &df) && dk == k) {
            n->locked = true;
            sl->next = (df + 1u) & TX_TDM_COUNT_MASK;
            sl->bad_run = 0;
        } else {
            n->unlocked++;
        }
        return;
    }
    n->words++;
    if (low) {
        n->lowbyte_err++;
    }
    const uint32_t e = tx_tdm_pat_sample(k, sl->next);
    if (s == e) {
        sl->next = (sl->next + 1u) & TX_TDM_COUNT_MASK;
        sl->bad_run = 0;
        return;
    }
    const uint32_t wrong = popcount24(s ^ e);
    const bool valid = tx_tdm_pat_decode(s, &dk, &df);
    /* A whole valid word of this slot with another frame number is a slip. One wrong bit in the counter
     * also reads as a valid word (the parity holds), so a single-bit difference stays a bit error; a real
     * slip of two frames that differs in one bit then shows as a slip on the next word. */
    if (valid && dk == k && wrong > 1) {
        n->slips++;
        sl->next = (df + 1u) & TX_TDM_COUNT_MASK;
        sl->bad_run = 0;
        return;
    }
    /* Another slot's valid word near this frame, more than one bit away: misalignment, not noise. */
    if (valid && dk != k && dk < total && frame_dist(df, sl->next) <= 2 && wrong > 1) {
        n->slot_err++;
    } else {
        n->bit_err += wrong;
    }
    sl->next = (sl->next + 1u) & TX_TDM_COUNT_MASK;
    if (++sl->bad_run >= TX_TDM_LOCK_LOSS) {
        n->locked = false;
        n->lock_losses++;
        sl->bad_run = 0;
    }
}

void tx_tdm_check_feed(tx_tdm_check_t *c, const void *buf, uint32_t frames)
{
    const uint8_t *p = buf;
    const uint32_t total = c->total_slots;
    for (uint32_t f = 0; f < frames; f++) {
        for (uint32_t k = 0; k < total; k++) {
            uint32_t s;
            uint32_t low;
            if (c->bytes_per_word == 4) {
                uint32_t w;
                memcpy(&w, p, 4);
                s = w >> 8;
                low = w & 0xFFu;
            } else {
                s = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
                low = 0;
            }
            p += c->bytes_per_word;
            check_word(&c->slot[k], k, total, s, low);
        }
    }
}

void tx_tdm_check_reset_counts(tx_tdm_check_t *c)
{
    for (uint32_t k = 0; k < TX_TDM_MAX_SLOTS; k++) {
        const bool locked = c->slot[k].n.locked;
        memset(&c->slot[k].n, 0, sizeof c->slot[k].n);
        c->slot[k].n.locked = locked;
    }
}

int32_t tx_tdm_rate_ppm(uint64_t frames, uint64_t us, uint32_t nominal_hz)
{
    if (us == 0 || nominal_hz == 0) {
        return 0;
    }
    /* ppm = (frames / us * 1e6 - nominal) / nominal * 1e6 = (frames * 1e12 / (us * nominal)) - 1e6 */
    const double r = (double)frames * 1e12 / ((double)us * (double)nominal_hz) - 1e6;
    return (int32_t)(r < 0 ? r - 0.5 : r + 0.5);
}

bool tx_tdm_slot_pass(const tx_tdm_counts_t *n, uint32_t overflows, int32_t ppm)
{
    const int32_t mag = ppm < 0 ? -ppm : ppm;
    return n->locked && n->words > 0 && n->bit_err == 0 && n->slot_err == 0 && n->lowbyte_err == 0 &&
           n->slips == 0 && n->lock_losses == 0 && n->unlocked == 0 && overflows == 0 && mag <= TX_TDM_PASS_PPM;
}

void tx_tdm_to_s32(const void *in, uint8_t bytes_per_word, uint32_t frames, uint8_t slots, int32_t *out)
{
    const size_t n = (size_t)frames * slots;
    if (bytes_per_word == 4) {
        memcpy(out, in, n * 4);
        return;
    }
    const uint8_t *p = in;
    for (size_t i = 0; i < n; i++, p += 3) {
        const uint32_t s = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
        out[i] = (int32_t)(s << 8);
    }
}
