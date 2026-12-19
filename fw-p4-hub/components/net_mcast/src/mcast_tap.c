/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The stream tap's work with the encoder card: see mcast_tap.h. */
#include "mcast_tap.h"

#include <stdio.h>

uint8_t mcast_tap_need(uint16_t own, const uint8_t *feed_ch, size_t n)
{
    uint8_t need = 0;
    for (size_t i = 0; i < n && i < 16u; i++) {
        if (((own >> i) & 1u) && feed_ch[i] < MCAST_TAP_CH) {
            need |= (uint8_t)(1u << feed_ch[i]);
        }
    }
    return need;
}

unsigned mcast_tap_round(const int32_t *in, unsigned in_ch, int16_t *out, size_t n, uint8_t need, uint8_t *zeroed)
{
    uint8_t ch[MCAST_TAP_CH];
    unsigned k = 0;
    for (unsigned c = 0; c < MCAST_TAP_CH && c < in_ch; c++) {
        if ((need >> c) & 1u) {
            ch[k++] = (uint8_t)c;
        }
    }
    const uint8_t zero = (uint8_t)(~need & ~*zeroed);
    if (zero) { /* channels that left the mask: once */
        for (unsigned c = 0; c < MCAST_TAP_CH; c++) {
            if ((zero >> c) & 1u) {
                for (size_t f = 0; f < n; f++) {
                    out[f * MCAST_TAP_CH + c] = 0;
                }
            }
        }
    }
    *zeroed = (uint8_t)((*zeroed | zero) & ~need);
    if (k == MCAST_TAP_CH) {
        for (size_t f = 0; f < n; f++) {
            const int32_t *x = in + f * in_ch;
            int16_t *y = out + f * MCAST_TAP_CH;
            for (unsigned c = 0; c < MCAST_TAP_CH; c++) {
                y[c] = mcast_tap_s16(x[c]);
            }
        }
    } else if (k > 0) {
        for (size_t f = 0; f < n; f++) {
            const int32_t *x = in + f * in_ch;
            int16_t *y = out + f * MCAST_TAP_CH;
            for (unsigned j = 0; j < k; j++) {
                y[ch[j]] = mcast_tap_s16(x[ch[j]]);
            }
        }
    }
    return k;
}

bool mcast_tap_cost_block(mcast_tap_cost_t *c, const uint32_t cyc[MCAST_TAP_PARTS], unsigned rounded,
                          mcast_tap_snap_t *out)
{
    uint32_t total = 0;
    for (int p = 0; p <= MCAST_TAP_PARTS; p++) {
        const uint32_t v = p < MCAST_TAP_PARTS ? cyc[p] : total; /* the last one: the whole tap */
        total += v;
        c->sum[p] += v;
        if (v > c->max[p]) {
            c->max[p] = v;
        }
    }
    c->rounded += rounded;
    if (++c->blocks < MCAST_TAP_COST_BLOCKS) {
        return false;
    }
    out->blocks = c->blocks;
    for (int p = 0; p <= MCAST_TAP_PARTS; p++) {
        out->avg[p] = (uint32_t)((c->sum[p] + c->blocks / 2u) / c->blocks);
        out->max[p] = c->max[p];
    }
    out->rounded = (uint32_t)(((uint64_t)c->rounded * 10u + c->blocks / 2u) / c->blocks);
    *c = (mcast_tap_cost_t){0};
    return true;
}

/* cycles as us with one decimal: "123.4" */
static unsigned us10(uint32_t cyc, uint32_t cyc_per_us)
{
    return (unsigned)(((uint64_t)cyc * 10u + cyc_per_us / 2u) / cyc_per_us);
}

int mcast_tap_line(const mcast_tap_snap_t *s, uint32_t cyc_per_us, uint8_t need, char *out, size_t cap)
{
    static const char *const name[MCAST_TAP_PARTS + 1] = {"round", "ring", "card", "rest", "total"};
    if (cyc_per_us == 0) {
        cyc_per_us = 1;
    }
    int n = snprintf(out, cap, "tap %u blocks, us avg/max:", (unsigned)s->blocks);
    for (int p = 0; p <= MCAST_TAP_PARTS && n >= 0 && (size_t)n < cap; p++) {
        const unsigned a = us10(s->avg[p], cyc_per_us), m = us10(s->max[p], cyc_per_us);
        n += snprintf(out + n, cap - (size_t)n, " %s %u.%u/%u.%u", name[p], a / 10u, a % 10u, m / 10u, m % 10u);
    }
    if (n >= 0 && (size_t)n < cap) {
        n += snprintf(out + n, cap - (size_t)n, " | ring channels rounded %u.%u of %u (need 0x%02X)",
                      (unsigned)(s->rounded / 10u), (unsigned)(s->rounded % 10u), MCAST_TAP_CH, (unsigned)need);
    }
    return n;
}
