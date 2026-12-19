/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_check.h"
#include "router_route.h"

#include <math.h>
#include <string.h>

#include "dsp_meter.h"

#define HIST ROUTER_CHECK_HISTORY

/* Index of channel pair (a, b), a < b, in router_check_t.same. */
static unsigned same_index(unsigned a, unsigned b)
{
    return a * (2u * ROUTER_MAX_IN_CH_ALL - a - 1u) / 2u + (b - a - 1u);
}

static unsigned popcount64(uint64_t x)
{
    return (unsigned)__builtin_popcountll(x);
}

void router_check_default_cfg(router_check_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->active_dbfs = DSP_SILENCE_DEFAULT_DBFS;
    cfg->pair_corr = 0.5f;
    cfg->pair_level_db = 6.0f;
    cfg->unrelated_corr = 0.2f;
    cfg->pair_percent = 80;
    cfg->min_windows = 30;
    cfg->silent_windows = 10;
    cfg->same_windows = 10;
}

bool router_check_init(router_check_t *ck, const router_check_cfg_t *cfg, uint8_t in_channels)
{
    router_check_cfg_t c;
    if (cfg != NULL) {
        c = *cfg;
    } else {
        router_check_default_cfg(&c);
    }
    if (ck == NULL || in_channels < 2 || in_channels > ROUTER_MAX_IN_CH_ALL || c.pair_percent > 100 ||
        c.min_windows == 0 || c.min_windows > HIST || c.silent_windows == 0 || c.silent_windows > HIST ||
        c.same_windows == 0 || c.same_windows > HIST) {
        return false;
    }
    memset(ck, 0, sizeof(*ck));
    ck->cfg = c;
    ck->in_channels = in_channels;
    for (int ch = 0; ch < ROUTER_MAX_IN_CH_ALL; ch++) {
        ck->rms_dbfs[ch] = DSP_DBFS_FLOOR;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Evidence                                                                   */
/* ------------------------------------------------------------------------- */

void router_check_feed(router_check_t *ck, const router_check_window_t *w)
{
    const unsigned n = ck->in_channels;
    const router_check_cfg_t *cfg = &ck->cfg;
    if (w->frames == 0 || w->in_channels != n) {
        return;
    }
    bool plays[ROUTER_MAX_IN_CH_ALL] = {false};
    ck->prog <<= 1;
    for (unsigned c = 0; c < n; c++) {
        float db = dsp_lin_to_dbfs(sqrtf(w->sumsq[c] / (float)w->frames));
        ck->rms_dbfs[c] = db;
        plays[c] = db >= cfg->active_dbfs;
        ck->plays[c] = (ck->plays[c] << 1) | (plays[c] ? 1u : 0u);
        ck->prog |= plays[c] ? 1u : 0u;
    }
    for (unsigned c = 0; c + 1 < n; c++) {
        ck->pair_like[c] <<= 1;
        ck->anti[c] <<= 1;
        ck->unrelated[c] <<= 1;
        ck->corr[c] = 0.0f;
        if (!plays[c] || !plays[c + 1]) {
            continue;
        }
        float ea = w->sumsq[c], eb = w->sumsq[c + 1]; /* > 0: both play */
        float corr = w->cross[c] / sqrtf(ea * eb);
        corr = corr > 1.0f ? 1.0f : corr < -1.0f ? -1.0f : corr;
        ck->corr[c] = corr;
        float level_db = 10.0f * log10f(ea / eb);
        bool identical = w->hash[c] == w->hash[c + 1]; /* the same audio twice is not a stereo pair */
        if (corr >= cfg->pair_corr && fabsf(level_db) <= cfg->pair_level_db && !identical) {
            ck->pair_like[c] |= 1u;
        }
        if (corr <= -cfg->pair_corr) {
            ck->anti[c] |= 1u;
        }
        if (fabsf(corr) < cfg->unrelated_corr) {
            ck->unrelated[c] |= 1u;
        }
    }
    for (unsigned a = 0; a < n; a++) {
        for (unsigned b = a + 1; b < n; b++) {
            uint64_t *s = &ck->same[same_index(a, b)];
            *s = (*s << 1) | (plays[a] && plays[b] && w->hash[a] == w->hash[b] ? 1u : 0u);
        }
    }
    ck->windows++;
}

/*
 * Of the latest `n` windows whose bit is set in `when` (newest first), count those also set in
 * `what` (*hits); returns how many `when` windows were found, at most n.
 */
static unsigned latest(uint64_t when, uint64_t what, unsigned n, unsigned *hits)
{
    unsigned seen = 0, h = 0;
    for (unsigned k = 0; k < HIST && seen < n; k++) {
        uint64_t bit = (uint64_t)1 << k;
        if (when & bit) {
            seen++;
            h += (what & bit) ? 1u : 0u;
        }
    }
    *hits = h;
    return seen;
}

/* Silent in each of the latest silent_windows windows in which some channel played. */
static bool is_silent(const router_check_t *ck, unsigned c)
{
    unsigned hits;
    return latest(ck->prog, ck->plays[c], ck->cfg.silent_windows, &hits) == ck->cfg.silent_windows && hits == 0;
}

/* Played in at least half of the latest silent_windows windows with programme: a source to offer. */
static bool plays_now(const router_check_t *ck, unsigned c)
{
    unsigned hits;
    return latest(ck->prog, ck->plays[c], ck->cfg.silent_windows, &hits) == ck->cfg.silent_windows &&
           2u * hits >= ck->cfg.silent_windows;
}

/* Verdict bits set in pair_percent of the windows where both channels of pair c played (min_windows). */
static bool pair_verdict(const router_check_t *ck, uint64_t bits, unsigned c)
{
    uint64_t both = ck->plays[c] & ck->plays[c + 1];
    unsigned nb = popcount64(both);
    return nb >= ck->cfg.min_windows && popcount64(bits & both) * 100u >= (unsigned)ck->cfg.pair_percent * nb;
}

static bool is_pair(const router_check_t *ck, unsigned c)
{
    return c + 1 < ck->in_channels && pair_verdict(ck, ck->pair_like[c], c);
}

/* Identical in each of the latest same_windows windows where both played. */
static bool is_same(const router_check_t *ck, unsigned a, unsigned b)
{
    if (a == b) {
        return true;
    }
    if (a > b) {
        unsigned t = a;
        a = b;
        b = t;
    }
    unsigned hits;
    unsigned seen = latest(ck->plays[a] & ck->plays[b], ck->same[same_index(a, b)], ck->cfg.same_windows, &hits);
    return seen == ck->cfg.same_windows && hits == seen;
}

void router_check_view(const router_check_t *ck, router_check_view_t *out)
{
    const unsigned n = ck->in_channels;
    memset(out, 0, sizeof(*out));
    for (unsigned c = 0; c < ROUTER_MAX_IN_CH_ALL; c++) {
        out->rms_dbfs[c] = c < n ? ck->rms_dbfs[c] : DSP_DBFS_FLOOR;
        out->silent[c] = c < n && is_silent(ck, c);
        out->same_as[c] = -1;
    }
    for (unsigned c = 0; c + 1 < n; c++) {
        out->corr[c] = ck->corr[c];
        out->pair[c] = is_pair(ck, c);
        out->anti[c] = pair_verdict(ck, ck->anti[c], c);
    }
    for (unsigned a = 0; a < n; a++) { /* ascending: the first match of each channel is its lowest */
        for (unsigned b = a + 1; b < n; b++) {
            if (is_same(ck, a, b)) {
                if (out->same_as[a] < 0) {
                    out->same_as[a] = (int8_t)b;
                }
                if (out->same_as[b] < 0) {
                    out->same_as[b] = (int8_t)a;
                }
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Comparison with the routing                                                */
/* ------------------------------------------------------------------------- */

/* Feeds k: the four outputs, then the phone feeds (router_route.h). */
typedef struct {
    const router_check_t *ck;
    bool live[ROUTER_FEEDS_ALL]; /* plays input channels (no override, not silenced by the map) */
    int8_t a[ROUTER_FEEDS_ALL];  /* its channel */
    int8_t b[ROUTER_FEEDS_ALL];  /* second channel of its mix, or -1 */
    bool used[ROUTER_MAX_IN_CH_ALL];
    bool claimed[ROUTER_MAX_IN_CH_ALL]; /* offered to an earlier output in this run */
    int feeds;                      /* feeds reported: ROUTER_OUTPUTS (router_check_run), ROUTER_FEEDS or
                                       ROUTER_FEEDS_ALL (router_check_run_feeds(_all)) */
    bool kept[ROUTER_PAIRS_ALL];    /* stereo (2026-10-29): pair c = (c, c + 1) is a stereo feed of the map */
} run_t;

/*
 * Suggest the one source that no output plays and that plays now: a stereo pair (mixed) or a single
 * channel, not a copy of a channel on air. Two or more candidates: no suggestion (the audio cannot
 * tell which version is which; the operator chooses).
 */
static void suggest_unused(run_t *rt, router_check_finding_t *f)
{
    const router_check_t *ck = rt->ck;
    const unsigned n = ck->in_channels;
    bool cand[ROUTER_MAX_IN_CH_ALL] = {false};
    for (unsigned c = 0; c < n; c++) {
        if (rt->used[c] || rt->claimed[c] || !plays_now(ck, c)) {
            continue;
        }
        if ((c > 0 && rt->used[c - 1] && is_pair(ck, c - 1)) || (c + 1 < n && rt->used[c + 1] && is_pair(ck, c))) {
            continue; /* the other half of a stereo pair on air: not a version of its own */
        }
        bool copy = false;
        for (unsigned d = 0; d < n && !copy; d++) {
            copy = d != c && (rt->used[d] || (d < c && cand[d])) && is_same(ck, c, d);
        }
        cand[c] = !copy;
    }
    int sources = 0, s1 = -1, s2 = -1;
    for (unsigned c = 0; c < n; c++) {
        if (!cand[c]) {
            continue;
        }
        sources++;
        s1 = (int)c;
        s2 = -1;
        if (c + 1 < n && cand[c + 1] && is_pair(ck, c)) {
            s2 = (int)c + 1;
            c++;
        }
    }
    if (sources == 1) {
        f->sug_ch = (int8_t)s1;
        f->sug_ch2 = (int8_t)s2;
        rt->claimed[s1] = true;
        if (s2 >= 0) {
            rt->claimed[s2] = true;
        }
    }
}

/* The other feed of a finding (router_check_other_feed_of()); router_check_run() names outputs only. */
static void set_other(run_t *rt, router_check_finding_t *f, int m)
{
    if (m < rt->feeds) {
        f->other_bus = (int8_t)(m / ROUTER_SIDES);
        f->other_side = (int8_t)(m % ROUTER_SIDES);
    }
}

static void judge_single(run_t *rt, int k, router_check_finding_t *f)
{
    const router_check_t *ck = rt->ck;
    const unsigned c = (unsigned)rt->a[k];
    if (is_silent(ck, c)) {
        f->kind = ROUTER_CHECK_SILENT;
        suggest_unused(rt, f);
        return;
    }
    for (int m = 0; m < k; m++) {
        if (rt->live[m] && rt->b[m] < 0 && is_same(ck, c, (unsigned)rt->a[m])) {
            f->kind = ROUTER_CHECK_DUPLICATE;
            set_other(rt, f, m);
            suggest_unused(rt, f);
            return;
        }
    }
    /* A neighbour that forms a stereo pair with c: an unused one first, then the right-hand one. */
    int nb = -1;
    bool right = is_pair(ck, c), left = c > 0 && is_pair(ck, c - 1);
    if (right && (!left || !rt->used[c + 1] || rt->used[c - 1])) {
        nb = (int)c + 1;
    } else if (left) {
        nb = (int)c - 1;
    }
    if (nb < 0) {
        return;
    }
    const int8_t lo = (int8_t)((int)c < nb ? (int)c : nb), hi = (int8_t)((int)c < nb ? nb : (int)c);
    if (rt->kept[lo]) {
        return; /* stereo: the map keeps this pair as a stereo version; its halves alone are its left and right */
    }
    if (!rt->used[nb]) {
        f->kind = ROUTER_CHECK_PAIR_UNMIXED;
        f->sug_ch = lo;
        f->sug_ch2 = hi; /* nb is not offered to another output: suggest_unused() skips pair halves */
        return;
    }
    for (int m = 0; m < ROUTER_FEEDS_ALL; m++) {
        if (m != k && rt->live[m] && rt->b[m] < 0 && rt->a[m] == nb) {
            f->kind = ROUTER_CHECK_PAIR_SPLIT;
            set_other(rt, f, m);
            if ((int)c < nb) { /* the output with the left half keeps the pair; the other one chooses */
                f->sug_ch = lo;
                f->sug_ch2 = hi;
            }
            return;
        }
    }
    /* The neighbour is part of a mix elsewhere: nothing the audio can settle. */
}

static void judge_mix(run_t *rt, int k, router_check_finding_t *f)
{
    const router_check_t *ck = rt->ck;
    const unsigned c = (unsigned)rt->a[k], d = (unsigned)rt->b[k];
    bool sc = is_silent(ck, c), sd = is_silent(ck, d);
    if (sc && sd) {
        f->kind = ROUTER_CHECK_SILENT;
        suggest_unused(rt, f);
        return;
    }
    if (sc || sd) {
        f->kind = ROUTER_CHECK_MIX_HALF_SILENT;
        f->sug_ch = (int8_t)(sc ? d : c);
        return;
    }
    if (c + 1 != d && d + 1 != c) {
        return; /* not neighbours: no correlation measured */
    }
    unsigned p = c < d ? c : d;
    if (pair_verdict(ck, ck->anti[p], p)) {
        f->kind = ROUTER_CHECK_MIX_ANTIPHASE;
        f->sug_ch = (int8_t)p;
    } else if (pair_verdict(ck, ck->unrelated[p], p)) {
        f->kind = ROUTER_CHECK_MIX_NOT_PAIR;
    }
}

/* Judge the first `feeds` feeds (ROUTER_OUTPUTS, ROUTER_FEEDS or ROUTER_FEEDS_ALL); every feed of the map counts as
 * on air (hub16: all ROUTER_FEEDS_ALL of them). */
static size_t run_feeds(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out, size_t max,
                        int feeds)
{
    const int n = ck->in_channels;
    if (ck->windows == 0) {
        return 0;
    }
    run_t rt;
    memset(&rt, 0, sizeof rt);
    rt.ck = ck;
    rt.feeds = feeds;
    for (int k = 0; k < ROUTER_FEEDS_ALL; k++) {
        const router_route_t r = router_route_of(map, k);
        int s = r.src, s2 = r.src2;
        bool mix = r.mix && s2 >= 0 && s2 < n && s2 != s;
        rt.live[k] = !router_override_set(r.ovr) && s >= 0 && s < n;
        rt.a[k] = (int8_t)s;
        rt.b[k] = (int8_t)(mix ? s2 : -1);
        if (rt.live[k]) {
            rt.used[s] = true;
            if (mix) {
                rt.used[s2] = true;
            }
        }
    }
    for (int k = 0; k < ROUTER_FEEDS_MAX; k++) { /* stereo: every feed of the map, bus slots 2-3 included */
        const router_route_t r = router_route_of(map, k);
        if (r.stereo && r.mix && r.src >= 0 && r.src % 2 == 0 && r.src2 == r.src + 1 && r.src2 < n) {
            rt.kept[r.src] = true;
        }
    }
    size_t cnt = 0;
    for (int k = 0; k < feeds && cnt < max; k++) {
        if (!rt.live[k]) {
            continue;
        }
        router_check_finding_t f = {
            .kind = (router_check_kind_t)0,
            .bus = (uint8_t)(k / ROUTER_SIDES), /* a phone feed: bus 2..7 (router_check_feed_of) */
            .side = (uint8_t)(k % ROUTER_SIDES),
            .ch = rt.a[k],
            .ch2 = rt.b[k],
            .other_bus = -1,
            .other_side = -1,
            .sug_ch = -1,
            .sug_ch2 = -1,
        };
        if (rt.b[k] < 0) {
            judge_single(&rt, k, &f);
        } else {
            judge_mix(&rt, k, &f);
        }
        if (f.kind != 0) {
            out[cnt++] = f;
        }
    }
    return cnt;
}

size_t router_check_run(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out,
                        size_t max)
{
    return run_feeds(ck, map, out, max, ROUTER_OUTPUTS);
}

size_t router_check_run_feeds(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out,
                              size_t max)
{
    return run_feeds(ck, map, out, max, ROUTER_FEEDS);
}

size_t router_check_run_feeds_all(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out,
                                  size_t max)
{
    return run_feeds(ck, map, out, max, ROUTER_FEEDS_ALL);
}
