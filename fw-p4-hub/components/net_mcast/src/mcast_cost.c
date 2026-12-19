/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* What the hub's encodes cost and where they run (mcast_cost.h, docs/multicast.md "Sixteen channels: what an encode
 * costs, where it runs, when a stream comes back"). */
#include "mcast_cost.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

void mcast_cost_init(mcast_cost_t *c, bool split)
{
    memset(c, 0, sizeof *c);
    c->split = split;
}

void mcast_cost_rule(mcast_cost_t *c, unsigned margin_pct, uint8_t max1)
{
    c->margin_us = (margin_pct > 100u ? 100u : margin_pct) * (MCAST_COST_BUDGET_US / 100u);
    c->max1 = max1;
}

/* The cost at kbps in per mille of the cost at 128 kbit/s: 830 at 64, 915 at 96, 1000 at 128 (linear). */
static uint32_t permille(uint16_t kbps)
{
    const uint32_t k = kbps == 0 ? 1u : kbps > 192u ? 192u : kbps;
    return 660u + 340u * k / 128u;
}

uint32_t mcast_cost_to128(uint32_t us, uint16_t kbps)
{
    return (uint32_t)(((uint64_t)us * 1000u + permille(kbps) / 2u) / permille(kbps));
}

uint32_t mcast_cost_at(uint32_t us128, uint16_t kbps)
{
    return (uint32_t)(((uint64_t)us128 * permille(kbps) + 500u) / 1000u);
}

/* A new second's value: a higher one at once, a lower one 1/8 of the way; 0 = none yet. */
static uint32_t rise_fall(uint32_t old, uint32_t now)
{
    if (old == 0 || now >= old) {
        return now;
    }
    return old - (old - now) / MCAST_COST_FALL_DIV;
}

static uint32_t prior0(const mcast_cost_t *c)
{
    return c->c1_us * MCAST_COST_CORE0_PRIOR_PCT / 100u;
}

void mcast_cost_encode(mcast_cost_t *c, int stream, int core, uint32_t us, uint16_t kbps)
{
    const uint32_t us128 = mcast_cost_to128(us, kbps);
    uint32_t eq = us128; /* the stream's cost as core 1 would see it */
    c->kbps = kbps;
    if (core == 0) {
        c->cyc0 = true;
        c->sum0 += us128;
        c->n0++;
        if (us128 > c->max0) {
            c->max0 = us128;
        }
        eq = c->c0_us > 0 && c->c1_us > 0 ? (uint32_t)((uint64_t)us128 * c->c1_us / c->c0_us)
                                           : us128 * 100u / MCAST_COST_CORE0_PRIOR_PCT;
    } else {
        c->sum1 += us128;
        c->n1++;
        c->cyc_sum1 += us128;
        c->cyc_n1++;
    }
    if (stream >= 0 && stream < (int)MCAST_COST_STREAMS) {
        const uint32_t old = c->stream_us[stream];
        c->stream_us[stream] = old == 0 ? eq : (3u * old + eq) / 4u;
    }
}

void mcast_cost_send(mcast_cost_t *c, uint32_t us)
{
    c->sum_send += us;
    c->n_send++;
}

void mcast_cost_late0(mcast_cost_t *c, uint8_t k, uint16_t kbps)
{
    c->late0++;
    c->cyc0 = true;
    c->late_run = (uint8_t)(c->late_run < 6u ? c->late_run + 1u : 6u); /* 10 s << 5 = 320 s */
    const uint32_t rest = MCAST_COST_REST0_S << (c->late_run - 1u);
    c->rest0_s = (uint16_t)(rest > MCAST_COST_REST0_MAX_S ? MCAST_COST_REST0_MAX_S : rest);
    c->calm0_s = 0;
    if (k == 0) {
        return;
    }
    const uint32_t floor0 = mcast_cost_to128(MCAST_COST_BUDGET_US / k, kbps);
    if (c->c0_us < floor0) {
        c->c0_us = floor0;
    }
    if (c->c0max_us < floor0) {
        c->c0max_us = floor0;
    }
}

static uint8_t mean_up(uint32_t sum, uint32_t n)
{
    const uint32_t v = n == 0 ? 0u : (sum + n - 1u) / n;
    return (uint8_t)(v > 255u ? 255u : v);
}

bool mcast_cost_cycle(mcast_cost_t *c, uint32_t other_us, uint8_t encodes, uint8_t sent)
{
    if (c->cyc_n1 > 0) { /* this cycle's core-1 encodes: their mean, for core 1's worst cycle */
        const uint32_t mean = c->cyc_sum1 / c->cyc_n1;
        if (mean > c->max1c) {
            c->max1c = mean;
        }
    }
    if (other_us > c->max_other) {
        c->max_other = other_us;
    }
    if (c->cyc0) {
        c->win_c0++;
    }
    c->cyc_sum1 = c->cyc_n1 = 0;
    c->cyc0 = false;
    c->sum_other += other_us;
    c->enc_sum += encodes;
    c->sent_sum += sent;
    if (++c->cycles < MCAST_COST_WINDOW) {
        return false;
    }
    if (c->n1 > 0) {
        c->c1_us = rise_fall(c->c1_us, (uint32_t)(c->sum1 / c->n1));
        c->c1peak_us = rise_fall(c->c1peak_us, c->max1c);
    }
    if (c->n0 > 0) {
        c->c0_us = rise_fall(c->c0_us, (uint32_t)(c->sum0 / c->n0));
        c->c0max_us = rise_fall(c->c0max_us, c->max0);
    } else if (c->c0_us > 0 && c->c1_us > 0 && c->c0_us > prior0(c)) {
        c->c0_us -= (c->c0_us - prior0(c)) / MCAST_COST_FALL_DIV; /* unused: back towards the prior, tried again */
        const uint32_t pmax = prior0(c) * MCAST_COST_MAX0_PCT / 100u;
        if (c->c0max_us > pmax) {
            c->c0max_us -= (c->c0max_us - pmax) / MCAST_COST_FALL_DIV;
        }
    }
    if (c->n1 > 0 || c->c1_us > 0) { /* the rest of the cycle counts once an encode was measured */
        const uint32_t other = (uint32_t)(c->sum_other / c->cycles);
        c->other_us = rise_fall(c->other_us, other > 0 ? other : 1u);
        c->other_peak_us = rise_fall(c->other_peak_us, c->max_other > 0 ? c->max_other : 1u);
    }
    if (c->n_send > 0) {
        const uint32_t send = (uint32_t)(c->sum_send / c->n_send);
        c->send_us = rise_fall(c->send_us, send > 0 ? send : 1u);
    }
    c->enc_now = mean_up(c->enc_sum, c->cycles);
    c->sent_now = mean_up(c->sent_sum, c->cycles);
    c->c0_cycles = c->win_c0;
    if (c->rest0_s > 0) {
        c->rest0_s--;
    }
    if (c->calm0_s < MCAST_COST_CALM0_S && ++c->calm0_s >= MCAST_COST_CALM0_S) {
        c->late_run = 0; /* 5 calm minutes: the next rest is 10 s again */
    }
    c->sum1 = c->sum0 = c->sum_other = c->sum_send = 0;
    c->n1 = c->n0 = c->n_send = c->cycles = c->enc_sum = c->sent_sum = 0;
    c->max0 = c->max1c = c->max_other = 0;
    c->win_c0 = 0;
    return true;
}

bool mcast_cost_known(const mcast_cost_t *c)
{
    return c->c1_us > 0 && c->other_us > 0;
}

uint32_t mcast_cost_core1(const mcast_cost_t *c, uint16_t kbps)
{
    return mcast_cost_at(c->c1_us > 0 ? c->c1_us : MCAST_COST_GUESS_US, kbps);
}

uint32_t mcast_cost_core0(const mcast_cost_t *c, uint16_t kbps)
{
    if (c->c0_us > 0) {
        return mcast_cost_at(c->c0_us, kbps);
    }
    return mcast_cost_core1(c, kbps) * MCAST_COST_CORE0_PRIOR_PCT / 100u;
}

uint32_t mcast_cost_core0_max(const mcast_cost_t *c, uint16_t kbps)
{
    if (c->c0max_us > 0) {
        return mcast_cost_at(c->c0max_us, kbps);
    }
    return mcast_cost_core0(c, kbps) * MCAST_COST_MAX0_PCT / 100u;
}

/* The per-encode costs and the rest of the cycle at one bitrate, for the split. */
typedef struct {
    uint32_t a1, a0, a0max; /* per encode: core 1, core 0, core 0's worst */
    uint32_t p1;            /* core 1's worst cycle per encode */
    uint32_t rest, rest_peak;
} costs_t;

static costs_t costs_at(const mcast_cost_t *c, uint16_t kbps)
{
    costs_t a = {.a1 = mcast_cost_core1(c, kbps), .a0 = mcast_cost_core0(c, kbps), .a0max = mcast_cost_core0_max(c, kbps)};
    a.p1 = c->c1peak_us > 0 ? mcast_cost_at(c->c1peak_us, kbps) : a.a1 * MCAST_COST_PEAK_PCT / 100u;
    if (a.p1 < a.a1) {
        a.p1 = a.a1;
    }
    a.rest = c->other_us;
    a.rest_peak = c->other_peak_us > c->other_us ? c->other_peak_us : c->other_us;
    return a;
}

static uint32_t span_k(const costs_t *a, uint8_t n, uint8_t k)
{
    const uint32_t t1 = (uint32_t)(n - k) * a->a1;
    const uint32_t t0 = k > 0 ? (uint32_t)k * a->a0 + MCAST_COST_HANDOFF_US : 0u;
    return t1 > t0 ? t1 : t0;
}

/* Core 1 first: the cycle with k of n encodes on core 0 fits the margin, and core 1's worst cycle stays within
 * MCAST_COST_PEAK_LIMIT_US (core 0's worst is bounded by MCAST_COST_CORE0_LIMIT_US). */
static bool fits_k(const mcast_cost_t *c, const costs_t *a, uint8_t n, uint8_t k)
{
    return a->rest + span_k(a, n, k) <= c->margin_us &&
           a->rest_peak + (uint32_t)(n - k) * a->p1 <= MCAST_COST_PEAK_LIMIT_US;
}

static uint8_t best_k(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, const costs_t *a)
{
    if (n == 0) {
        return 0;
    }
    uint8_t kmax = max0 < n - 1u ? max0 : (uint8_t)(n - 1u);
    uint8_t kmin = n > max1 ? (uint8_t)(n - max1) : 0u;
    if (kmin > kmax) {
        kmin = kmax; /* core 1 above its cap: the helper takes what it can */
    }
    if (!c->split) {
        return kmin;
    }
    if (c->rest0_s > 0) {
        kmax = kmin; /* core 0 rests after a late job: only what core 1's cap forces */
    }
    if (c->margin_us > 0) { /* core 1 first: core 0 only as overflow, the fewest that make the cycle fit */
        for (uint8_t k = kmin; k <= kmax; k++) {
            if (k > kmin && (uint32_t)k * a->a0max + MCAST_COST_HANDOFF_US > MCAST_COST_CORE0_LIMIT_US) {
                break;
            }
            if (fits_k(c, a, n, k)) {
                return k;
            }
        }
    }
    uint8_t best = kmin; /* nothing fits (or no margin): the shortest cycle */
    for (uint8_t k = (uint8_t)(kmin + 1u); k <= kmax; k++) {
        if ((uint32_t)k * a->a0max + MCAST_COST_HANDOFF_US > MCAST_COST_CORE0_LIMIT_US) {
            break; /* its worst case near the 20 ms deadline: a late job loses its frames */
        }
        if (span_k(a, n, k) + MCAST_COST_GAIN_US <= span_k(a, n, best)) {
            best = k; /* only a clear gain: a core-0 job costs a hand-over and a risk */
        }
    }
    return best;
}

uint8_t mcast_cost_split(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, uint16_t kbps)
{
    const costs_t a = costs_at(c, kbps);
    return best_k(c, n, max1, max0, &a);
}

uint32_t mcast_cost_alone_us(const mcast_cost_t *c, uint8_t n, uint16_t kbps)
{
    const costs_t a = costs_at(c, kbps);
    return a.rest + (uint32_t)n * a.a1;
}

uint32_t mcast_cost_alone_peak_us(const mcast_cost_t *c, uint8_t n, uint16_t kbps)
{
    const costs_t a = costs_at(c, kbps);
    return a.rest_peak + (uint32_t)n * a.p1;
}

uint32_t mcast_cost_span(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, uint16_t kbps,
                         uint32_t extra_us128)
{
    costs_t a = costs_at(c, kbps);
    if (extra_us128 > 0) {
        const uint32_t x = mcast_cost_at(extra_us128, kbps);
        const uint32_t m1 = (uint32_t)(((uint64_t)n * a.a1 + x) / (n + 1u)); /* the frame's encodes cost their mean */
        if (a.a1 > 0) {
            a.a0 = (uint32_t)((uint64_t)a.a0 * m1 / a.a1);
            a.a0max = (uint32_t)((uint64_t)a.a0max * m1 / a.a1);
            a.p1 = (uint32_t)((uint64_t)a.p1 * m1 / a.a1);
        }
        a.a1 = m1;
        n = (uint8_t)(n + 1u);
    }
    const uint8_t k = best_k(c, n, max1, max0, &a);
    return span_k(&a, n, k);
}

int mcast_cost_back_pct(const mcast_cost_t *c, uint32_t load_us, int stream, uint8_t max1, uint8_t max0,
                        uint16_t kbps)
{
    if (!mcast_cost_known(c) || stream < 0 || stream >= (int)MCAST_COST_STREAMS || c->stream_us[stream] == 0) {
        return -1;
    }
    const uint8_t n = c->enc_now;
    const uint32_t before = mcast_cost_span(c, n, max1, max0, kbps, 0);
    const uint32_t after = mcast_cost_span(c, n, max1, max0, kbps, c->stream_us[stream]);
    const uint32_t send1 = c->send_us > 0 ? c->send_us : c->other_us / (c->sent_now > 0 ? c->sent_now : 1u);
    const uint64_t us = (uint64_t)load_us + (after > before ? after - before : 0u) + send1;
    const uint64_t pct = (us * 100u + MCAST_COST_BUDGET_US - 1u) / MCAST_COST_BUDGET_US;
    return pct > 255u ? 255 : (int)pct;
}

int mcast_cost_alone_add_pct(const mcast_cost_t *c, uint32_t load_us, int stream, uint16_t kbps)
{
    if (!mcast_cost_known(c) || stream < 0 || stream >= (int)MCAST_COST_STREAMS) {
        return -1;
    }
    const uint32_t own = mcast_cost_at(c->stream_us[stream], kbps);
    const uint32_t any = mcast_cost_core1(c, kbps);
    const uint32_t enc = own > any ? own : any; /* the dearer of its own and core 1's per-encode cost */
    const uint32_t send1 = c->send_us > 0 ? c->send_us : c->other_us / (c->sent_now > 0 ? c->sent_now : 1u);
    const uint64_t us = (uint64_t)load_us + enc + send1;
    const uint64_t pct = (us * 100u + MCAST_COST_BUDGET_US - 1u) / MCAST_COST_BUDGET_US;
    return pct > 255u ? 255 : (int)pct;
}

uint32_t mcast_cost_plan_us(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, uint16_t kbps)
{
    if (!mcast_cost_known(c)) {
        return 0;
    }
    uint32_t rest = c->other_us;
    if (c->sent_now > 0 && n > c->sent_now) {
        rest = (uint32_t)((uint64_t)rest * n / c->sent_now); /* more streams send than when it was measured */
    }
    return rest + mcast_cost_span(c, n, max1, max0, kbps, 0);
}

/* us as "12.4" (ms, one decimal). */
static void ms1(char *out, size_t cap, uint32_t us)
{
    const uint32_t t = (us + 50u) / 100u;
    snprintf(out, cap, "%" PRIu32 ".%" PRIu32, t / 10u, t % 10u);
}

int mcast_cost_line(const mcast_cost_t *c, char *out, size_t cap)
{
    if (!mcast_cost_known(c)) {
        return snprintf(out, cap, "not measured yet");
    }
    int len = snprintf(out, cap,
                    "c1 %" PRIu32 " c0 %" PRIu32 "%s (max %" PRIu32 ") us/enc 128k, rest %" PRIu32 " send %" PRIu32
                    " us, enc %u sent %u/cycle, late0 %" PRIu32,
                    c->c1_us, c->c0_us > 0 ? c->c0_us : prior0(c), c->c0_us > 0 ? "" : "?",
                    mcast_cost_core0_max(c, 128), c->other_us, c->send_us,
                    (unsigned)c->enc_now, (unsigned)c->sent_now, c->late0);
    if (!c->split || c->margin_us == 0 || len < 0 || (size_t)len >= cap) {
        return len;
    }
    /* the choice for the last second's encodes at the last bitrate (core 0's cap: any) */
    const uint16_t kbps = c->kbps > 0 ? c->kbps : 128u;
    const uint8_t n = c->enc_now;
    const costs_t a = costs_at(c, kbps);
    char t_alone[12], t_peak[12], t_margin[12], t_limit[12];
    ms1(t_alone, sizeof t_alone, a.rest + (uint32_t)n * a.a1);
    ms1(t_peak, sizeof t_peak, a.rest_peak + (uint32_t)n * a.p1);
    ms1(t_margin, sizeof t_margin, c->margin_us);
    ms1(t_limit, sizeof t_limit, MCAST_COST_PEAK_LIMIT_US);
    len += snprintf(out + len, cap - (size_t)len,
                    ", core 1 first: %u at %uk alone %s ms (worst %s) %s %s/%s: %u to core 0, core 0 in %u/%u cycles",
                    (unsigned)n, (unsigned)kbps, t_alone, t_peak, fits_k(c, &a, n, 0) ? "fits" : "over", t_margin,
                    t_limit, (unsigned)best_k(c, n, c->max1 > 0 ? c->max1 : 255u, 255u, &a), (unsigned)c->c0_cycles,
                    (unsigned)MCAST_COST_WINDOW);
    if (c->rest0_s > 0 && len > 0 && (size_t)len < cap) {
        len += snprintf(out + len, cap - (size_t)len, ", core 0 resting %u s", (unsigned)c->rest0_s);
    }
    return len;
}
