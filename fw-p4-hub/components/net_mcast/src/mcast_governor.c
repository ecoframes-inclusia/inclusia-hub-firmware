/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The load governor (mcast_governor.h, docs/multicast.md "The load governor", "Transients and recovery"). */
#include "mcast_governor.h"

#include <string.h>

void mcast_gov_init(mcast_gov_t *g, uint8_t margin_pct)
{
    memset(g, 0, sizeof *g);
    g->margin_pct = margin_pct == 0 ? 70u : margin_pct > 100 ? 100u : margin_pct;
    g->back_s = MCAST_GOV_BACK_S;
    g->since_back = UINT32_MAX;
}

static uint16_t inc16(uint16_t v)
{
    return v < UINT16_MAX ? (uint16_t)(v + 1u) : v;
}

bool mcast_gov_cycle(mcast_gov_t *g, uint32_t work_us)
{
    g->sum_us += work_us;
    g->over += work_us > MCAST_GOV_BUDGET_US ? 1u : 0u;
    if (++g->cycles < MCAST_GOV_WINDOW) {
        return false;
    }
    const uint64_t avg = g->sum_us / g->cycles;
    const uint64_t pct = (avg * 100u + MCAST_GOV_BUDGET_US / 2u) / MCAST_GOV_BUDGET_US;
    g->load_pct = (uint8_t)(pct > 255u ? 255u : pct);
    g->over_ = avg * 100u > (uint64_t)g->margin_pct * MCAST_GOV_BUDGET_US;
    g->short_ = g->over_ || g->over >= MCAST_GOV_TRIP;
    g->shorts += g->short_ ? 1u : 0u;
    g->cycles = g->over = 0;
    g->sum_us = 0;

    g->over_all = g->over_ ? inc16(g->over_all) : 0;
    g->held = g->hold > 0 && g->over_all < MCAST_GOV_HOLD_CAP_S; /* a lasting overload ends a hold */
    if (g->hold > 0) {
        g->hold--;
    }
    g->run = g->short_ && !g->held ? inc16(g->run) : 0;
    g->over_run = g->over_ && !g->held ? inc16(g->over_run) : 0;
    const bool calm = !g->short_ && (unsigned)g->load_pct + MCAST_GOV_BACK_BELOW <= g->margin_pct;
    g->calm = calm ? inc16(g->calm) : 0;
    g->since_back += g->since_back < UINT32_MAX ? 1u : 0u;
    g->predicted_prev = g->predicted;
    g->predicted = false; /* until mcast_gov_back_predict() for this window */
    return true;
}

void mcast_gov_hold(mcast_gov_t *g, uint8_t seconds)
{
    if (g->hold < seconds) {
        g->hold = seconds;
    }
}

void mcast_gov_plan(mcast_gov_t *g)
{
    mcast_gov_hold(g, MCAST_GOV_HOLD_PLAN_S);
    g->run = g->over_run = g->over_all = g->calm = g->fit = 0;
    g->back_s = MCAST_GOV_BACK_S;
    g->since_back = UINT32_MAX;
}

bool mcast_gov_may_act(const mcast_gov_t *g)
{
    return g->short_ && g->run >= MCAST_GOV_ACT_RUN;
}

mcast_gov_lever_t mcast_gov_decide(const mcast_gov_t *g, bool can_step, bool can_laptop, bool can_shed)
{
    if (!g->short_) {
        return MCAST_GOV_NONE;
    }
    if (!mcast_gov_may_act(g)) {
        return MCAST_GOV_WAIT; /* a transient, or a hold after a wake or a new plan */
    }
    if (can_step) {
        return MCAST_GOV_STEP;
    }
    if (can_laptop) {
        return MCAST_GOV_LAPTOP;
    }
    if (g->over_run >= MCAST_GOV_SHED_RUN) {
        return can_shed ? MCAST_GOV_SHED : MCAST_GOV_FRAMES;
    }
    /* Above the margin, not yet for long enough to shed: wait. Short only by the trip (deadlines missed with the
     * average under the margin): no stream is shed, the frame shedding as before. */
    return g->over_ ? MCAST_GOV_WAIT : MCAST_GOV_FRAMES;
}

int mcast_gov_pick(const mcast_gov_stream_t *s, int n, bool over_margin)
{
    if (!over_margin) {
        return -1;
    }
    int with_sound = 0;
    for (int i = 0; i < n; i++) {
        with_sound += s[i].sound ? 1 : 0;
    }
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (!s[i].candidate || (s[i].broadcast && s[i].listeners > 0) || (s[i].sound && with_sound <= 1)) {
            continue;
        }
        if (best < 0 || s[i].listeners <= s[best].listeners) {
            best = i; /* fewer listeners, or as few and a higher number */
        }
    }
    return best;
}

void mcast_gov_shed_done(mcast_gov_t *g)
{
    g->sheds++;
    if (g->since_back < MCAST_GOV_RESHED_S) { /* it came back too soon: wait twice as long next time */
        const uint32_t twice = (uint32_t)g->back_s * 2u;
        g->back_s = (uint16_t)(twice > MCAST_GOV_BACK_MAX_S ? MCAST_GOV_BACK_MAX_S : twice);
    }
    g->calm = g->fit = 0;
}

void mcast_gov_back_predict(mcast_gov_t *g, unsigned pct)
{
    const bool fits = !g->short_ && pct + MCAST_GOV_BACK_GAP <= g->margin_pct;
    g->fit = !fits ? 0u : g->predicted_prev ? inc16(g->fit) : 1u;
    g->back_pct = (uint8_t)(pct > 255u ? 255u : pct);
    g->predicted = true;
}

bool mcast_gov_may_return(const mcast_gov_t *g)
{
    return (g->predicted ? g->fit : g->calm) >= g->back_s && g->hold == 0;
}

int mcast_gov_pick_return(const mcast_gov_back_t *s, int n)
{
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (s[i].shed && (best < 0 || s[i].listeners > s[best].listeners)) {
            best = i; /* more listeners; as many: the lower number stays */
        }
    }
    return best;
}

void mcast_gov_returned(mcast_gov_t *g)
{
    g->returns++;
    g->calm = g->fit = 0;
    g->since_back = 0;
    mcast_gov_hold(g, MCAST_GOV_HOLD_WAKE_S);
}

const char *mcast_gov_lever_name(mcast_gov_lever_t lever)
{
    switch (lever) {
    case MCAST_GOV_STEP:
        return "quality step";
    case MCAST_GOV_LAPTOP:
        return "laptop";
    case MCAST_GOV_SHED:
        return "shed one stream";
    case MCAST_GOV_FRAMES:
        return "shed frames";
    case MCAST_GOV_WAIT:
        return "wait";
    default:
        return "none";
    }
}
