/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The phone streams' quality: the plan's step, the airtime guard and the overload guard (mcast_quality.h). */
#include "mcast_quality.h"

#include <stdio.h>
#include <string.h>

void mcast_quality_init(mcast_quality_t *q, bool steps, uint16_t build_kbps, uint16_t limit_permille)
{
    memset(q, 0, sizeof *q);
    q->steps = steps;
    q->build_kbps = build_kbps;
    q->limit_permille = limit_permille ? limit_permille : (uint16_t)NP_AIRTIME_LIMIT_DEFAULT;
    q->rate_mbps = (uint8_t)NP_AIR_RATE_DEFAULT_MBPS;
    q->kbps = steps ? np_quality_auto_kbps(0) : build_kbps;
    q->reason = steps ? NP_QUALITY_REASON_CPU : NP_QUALITY_REASON_BUILD;
}

bool mcast_quality_plan(mcast_quality_t *q, uint8_t hub, uint8_t laptop, bool double_send, uint16_t quality_kbps)
{
    return mcast_quality_plan_card(q, hub, laptop, 0, double_send, quality_kbps);
}

static uint8_t at_most(unsigned n, unsigned room)
{
    return (uint8_t)(n < room ? n : room);
}

bool mcast_quality_plan_card(mcast_quality_t *q, uint8_t hub, uint8_t laptop, uint8_t card, bool double_send,
                             uint16_t quality_kbps)
{
    if (!np_quality_kbps_ok(quality_kbps)) {
        quality_kbps = NP_QUALITY_AUTO;
    }
    hub = at_most(hub, NP_MAX_STREAMS); /* more than sixteen: the hub's first, then the laptop's, then the card's */
    laptop = at_most(laptop, NP_MAX_STREAMS - hub);
    card = at_most(card, NP_MAX_STREAMS - hub - laptop);
    const np_quality_in_t in = {.hub_streams = hub, .laptop_streams = (uint8_t)(laptop + card),
                                .double_send = double_send, .quality_kbps = quality_kbps,
                                .limit_permille = q->limit_permille, .air_rate_mbps = q->rate_mbps};
    if (q->have && in.hub_streams == q->in.hub_streams && in.laptop_streams == q->in.laptop_streams &&
        in.double_send == q->in.double_send && in.quality_kbps == q->in.quality_kbps &&
        in.air_rate_mbps == q->in.air_rate_mbps && laptop == q->laptop && card == q->card) {
        return false; /* the same plan: the overload guard's step stays */
    }
    q->have = true;
    q->in = in;
    q->laptop = laptop;
    q->card = card;
    q->overload_steps = 0;
    q->cycles = q->over = 0;
    q->overloaded = false;
    q->shedding = false;
    if (q->steps) {
        (void)np_quality_plan(&in, &q->q); /* the inputs are valid by construction */
        q->kbps = q->q.hub_kbps;
        q->reason = q->q.reason;
    } else {
        /* No steps: the build's rate for the hub, ADR-0025's 128 for the laptop, no guard; the estimate informs. */
        memset(&q->q, 0, sizeof q->q);
        q->q.hub_kbps = q->q.hub_step_kbps = q->build_kbps;
        q->q.laptop_kbps = q->q.laptop_step_kbps = in.laptop_streams ? NP_QUALITY_LAPTOP_KBPS : 0;
        q->q.reason = NP_QUALITY_REASON_BUILD;
        q->q.limit_permille = q->limit_permille;
        q->q.airtime_step_permille = q->q.airtime_permille =
            np_airtime_permille_at(hub, q->build_kbps, in.laptop_streams, q->q.laptop_kbps, double_send ? 2u : 1u,
                                   q->rate_mbps);
        q->kbps = q->build_kbps;
        q->reason = NP_QUALITY_REASON_BUILD;
    }
    return true;
}

bool mcast_quality_cycle(mcast_quality_t *q, bool over)
{
    q->over += over ? 1u : 0u;
    if (++q->cycles < MCAST_QUALITY_WINDOW) {
        return false;
    }
    q->overloaded = q->over >= MCAST_QUALITY_TRIP;
    q->cycles = q->over = 0;
    if (!q->overloaded || !q->steps || q->kbps <= NP_QUALITY_KBPS_LOW) {
        q->shedding = q->overloaded; /* nothing left to lower */
        return false;
    }
    q->shedding = false;
    return mcast_quality_lower(q);
}

bool mcast_quality_lower(mcast_quality_t *q)
{
    if (!q->steps || q->kbps <= NP_QUALITY_KBPS_LOW) {
        return false;
    }
    q->kbps = np_quality_step_down(q->kbps);
    q->reason = NP_QUALITY_REASON_CPU;
    q->overload_steps++;
    return true;
}

void mcast_quality_set_shed(mcast_quality_t *q, bool shed)
{
    q->shedding = shed;
}

bool mcast_quality_shed(const mcast_quality_t *q)
{
    return q->shedding;
}

bool mcast_quality_double_send(const mcast_quality_t *q, bool profile_double_send)
{
    return profile_double_send && !(q->have && q->q.single_send);
}

bool mcast_quality_set_rate(mcast_quality_t *q, unsigned rate_mbps)
{
    if (rate_mbps == 0) {
        rate_mbps = NP_AIR_RATE_DEFAULT_MBPS;
    }
    if (!np_air_rate_ok(rate_mbps)) {
        return false;
    }
    q->rate_mbps = (uint8_t)rate_mbps;
    return true;
}

uint16_t mcast_quality_laptop_kbps(const mcast_quality_t *q)
{
    return q->have && q->laptop > 0 ? q->q.laptop_kbps : 0;
}

uint16_t mcast_quality_card_kbps(const mcast_quality_t *q)
{
    return q->have && q->card > 0 ? q->q.laptop_kbps : 0;
}

void mcast_quality_line(const mcast_quality_t *q, char *out, size_t cap)
{
    if (cap == 0) {
        return;
    }
    const char *why = np_quality_reason_name(q->reason);
    char card[32] = "";
    if (q->card > 0) {
        snprintf(card, sizeof card, ", %u by the encoder card", (unsigned)q->card);
    }
    char rate[24] = "";
    if (q->in.air_rate_mbps != 0 && q->in.air_rate_mbps != NP_AIR_RATE_DEFAULT_MBPS) {
        snprintf(rate, sizeof rate, ", multicast %u Mbit/s", (unsigned)q->in.air_rate_mbps);
    }
    int n = snprintf(out, cap, "%u by the hub, %u by the laptop%s: %u kbit/s (%s), %s, airtime %u.%u %% (limit %u %%%s)",
                     (unsigned)q->in.hub_streams, (unsigned)q->laptop, card, (unsigned)q->kbps, why ? why : "?",
                     mcast_quality_double_send(q, q->in.double_send) ? "double send"
                     : q->in.double_send                           ? "single send (airtime guard)"
                                                                   : "single send",
                     (unsigned)(q->q.airtime_permille / 10u), (unsigned)(q->q.airtime_permille % 10u),
                     (unsigned)(q->limit_permille / 10u), rate);
    size_t o = n > 0 ? (size_t)n : 0;
    if (o < cap && q->laptop > 0) {
        n = snprintf(out + o, cap - o, ", laptop %u kbit/s", (unsigned)q->q.laptop_kbps);
        o += n > 0 ? (size_t)n : 0;
    }
    if (o < cap && q->card > 0) {
        n = snprintf(out + o, cap - o, ", encoder card %u kbit/s", (unsigned)q->q.laptop_kbps);
        o += n > 0 ? (size_t)n : 0;
    }
    if (o < cap && q->q.over) {
        n = snprintf(out + o, cap - o, ", OVER the airtime limit");
        o += n > 0 ? (size_t)n : 0;
    }
    if (o < cap && q->overload_steps > 0) {
        snprintf(out + o, cap - o, ", lowered %u step%s (overload)", (unsigned)q->overload_steps,
                 q->overload_steps == 1 ? "" : "s");
    }
}
