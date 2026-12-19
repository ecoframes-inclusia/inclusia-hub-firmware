/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api_lsn - listeners: the phones' reports (hub_api.h, docs/control-api.md "Listeners", ADR-0034). Pure C:
 * a kept phone's state and loss, the per-stream figures (nearest-rank median and 95th percentile, the worst three),
 * the totals, the listing order, the query of GET /api/v1/listeners and the operator's line. The rules and texts
 * here are the ones tools/api_sim/sim_listeners.py follows: keep both in step.
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"

/* ------------------------------------------------------------------------- */
/* Names                                                                      */
/* ------------------------------------------------------------------------- */

const char *hub_api_lsn_path_name(int path)
{
    static const char *const k[] = {"none", "multicast", "direct"};
    return path >= 0 && path < (int)(sizeof k / sizeof k[0]) ? k[path] : "none";
}

const char *hub_api_lsn_reason_name(int reason)
{
    static const char *const low[] = {"none",    "full",       "not_local", "unknown_stream", "off",
                                      "version", "on_request", "expired",   "replaced"};
    static const char *const app[] = {"no_offer", "app_off", "asking", "not_arriving", "no_answer"};
    if (reason >= 0 && reason < (int)(sizeof low / sizeof low[0])) {
        return low[reason];
    }
    if (reason >= HUB_API_LSN_REASON_NO_OFFER && reason <= HUB_API_LSN_REASON_NO_ANSWER) {
        return app[reason - HUB_API_LSN_REASON_NO_OFFER];
    }
    return "unknown";
}

const char *hub_api_lsn_timing_name(int timing)
{
    static const char *const k[] = {"off", "on_time", "late_wifi", "late_output", "measuring", "early"};
    return timing >= 0 && timing < (int)(sizeof k / sizeof k[0]) ? k[timing] : "unknown";
}

const char *hub_api_lsn_clock_name(int clock)
{
    static const char *const k[] = {"unknown", "ok", "off"};
    return clock >= 0 && clock < (int)(sizeof k / sizeof k[0]) ? k[clock] : "unknown";
}

const char *hub_api_lsn_state_name(int state)
{
    static const char *const k[] = {"playing", "silent", "left"};
    return state >= 0 && state < (int)(sizeof k / sizeof k[0]) ? k[state] : "?";
}

/* ------------------------------------------------------------------------- */
/* One phone                                                                  */
/* ------------------------------------------------------------------------- */

hub_api_lsn_state_t hub_api_lsn_state(const hub_api_lsn_phone_t *p, uint32_t now_ms)
{
    if (p->left) {
        return HUB_API_LSN_LEFT;
    }
    return now_ms - p->last_ms >= HUB_API_LSN_SILENT_MS ? HUB_API_LSN_SILENT : HUB_API_LSN_PLAYING;
}

bool hub_api_lsn_expired(const hub_api_lsn_phone_t *p, uint32_t now_ms)
{
    return now_ms - p->last_ms > HUB_API_LSN_KEEP_MS;
}

uint16_t hub_api_lsn_loss_pml(const hub_api_lsn_phone_t *p)
{
    const uint32_t total = (uint32_t)p->received + p->lost;
    if (total == 0) {
        return 0;
    }
    const uint32_t pml = (1000u * ((uint32_t)p->lost + p->late) + total / 2u) / total;
    return (uint16_t)(pml > 1000u ? 1000u : pml);
}

/* ------------------------------------------------------------------------- */
/* Order                                                                      */
/* ------------------------------------------------------------------------- */

/* < 0: a is listed before b. A total order: the table index breaks every tie. */
static int listing_cmp(const hub_api_lsn_phone_t *ph, size_t a, size_t b, uint32_t now_ms)
{
    const hub_api_lsn_phone_t *x = &ph[a], *y = &ph[b];
    const int sx = (int)hub_api_lsn_state(x, now_ms), sy = (int)hub_api_lsn_state(y, now_ms);
    if (sx != sy) {
        return sx - sy; /* playing, silent, left */
    }
    if (sx == HUB_API_LSN_PLAYING) {
        const int lx = hub_api_lsn_loss_pml(x), ly = hub_api_lsn_loss_pml(y);
        if (lx != ly) {
            return ly - lx;
        }
        if (x->behind_ms != y->behind_ms) {
            return (int)y->behind_ms - (int)x->behind_ms; /* signed: later first, earlier last */
        }
    } else if (x->last_ms != y->last_ms) {
        return x->last_ms > y->last_ms ? -1 : 1; /* the most recent report first */
    }
    if (x->id != y->id) {
        return x->id < y->id ? -1 : 1;
    }
    return a < b ? -1 : (a > b ? 1 : 0);
}

static bool in_choice(const hub_api_lsn_phone_t *p, uint32_t now_ms, int stream)
{
    return !hub_api_lsn_expired(p, now_ms) && (stream == 0 || p->stream == stream);
}

size_t hub_api_lsn_list(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, int stream, uint16_t *idx,
                        size_t max, size_t *matching)
{
    size_t all = 0, out = 0;
    /* Binary insertion into the first max (a total order): O(n log max) comparisons, so 500 phones and n=200 stay
     * a few milliseconds on the P4. */
    for (size_t i = 0; i < n; i++) {
        if (!in_choice(&ph[i], now_ms, stream)) {
            continue;
        }
        all++;
        size_t lo = 0, hi = out;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2u;
            if (listing_cmp(ph, i, idx[mid], now_ms) < 0) {
                hi = mid;
            } else {
                lo = mid + 1u;
            }
        }
        if (lo >= max) {
            continue;
        }
        const size_t keep = out < max ? out : max - 1u;
        memmove(&idx[lo + 1u], &idx[lo], (keep - lo) * sizeof idx[0]);
        idx[lo] = (uint16_t)i;
        if (out < max) {
            out++;
        }
    }
    if (matching != NULL) {
        *matching = all;
    }
    return out;
}

/* ------------------------------------------------------------------------- */
/* Per stream                                                                 */
/* ------------------------------------------------------------------------- */

static bool playing_in(const hub_api_lsn_phone_t *p, uint32_t now_ms, int stream)
{
    return !hub_api_lsn_expired(p, now_ms) && p->stream == stream && hub_api_lsn_state(p, now_ms) == HUB_API_LSN_PLAYING;
}

static int32_t metric(const hub_api_lsn_phone_t *p, bool loss)
{
    return loss ? (int32_t)hub_api_lsn_loss_pml(p) : (int32_t)p->behind_ms;
}

/* The k-th smallest (1-based) of the metric over the stream's playing phones, by counting. */
static int32_t kth(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, int stream, bool loss, unsigned k)
{
    for (size_t i = 0; i < n; i++) {
        if (!playing_in(&ph[i], now_ms, stream)) {
            continue;
        }
        const int32_t v = metric(&ph[i], loss);
        unsigned less = 0, le = 0;
        for (size_t j = 0; j < n; j++) {
            if (playing_in(&ph[j], now_ms, stream)) {
                const int32_t w = metric(&ph[j], loss);
                less += w < v ? 1u : 0u;
                le += w <= v ? 1u : 0u;
            }
        }
        if (less < k && k <= le) {
            return v;
        }
    }
    return 0;
}

static bool worst_candidate(const hub_api_lsn_phone_t *p)
{
    return hub_api_lsn_loss_pml(p) > 0 || p->behind_ms >= (int)HUB_API_LSN_WORST_BEHIND_MS;
}

void hub_api_lsn_aggregate(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, bool on,
                           const bool sent[HUB_API_LSN_STREAMS], hub_api_lsn_view_t *out)
{
    memset(out, 0, sizeof *out);
    if (!on) {
        return;
    }
    for (unsigned s = 1; s < HUB_API_LSN_STREAMS; s++) {
        out->stream[s].shown = sent != NULL && sent[s];
    }
    for (size_t i = 0; i < n; i++) {
        const hub_api_lsn_phone_t *p = &ph[i];
        if (hub_api_lsn_expired(p, now_ms)) {
            continue;
        }
        const unsigned s = p->stream < HUB_API_LSN_STREAMS ? p->stream : 0u;
        hub_api_lsn_stream_t *st = &out->stream[s];
        st->shown = true;
        out->totals.known++;
        switch (hub_api_lsn_state(p, now_ms)) {
        case HUB_API_LSN_LEFT:
            st->left++;
            out->totals.left++;
            break;
        case HUB_API_LSN_SILENT:
            st->silent++;
            out->totals.silent++;
            break;
        default:
            st->phones++;
            out->totals.phones++;
            if (p->path == HUB_API_LSN_PATH_DIRECT) {
                st->direct++;
                out->totals.direct++;
            } else if (p->path == HUB_API_LSN_PATH_MULTICAST) {
                st->multicast++;
                out->totals.multicast++;
            }
            if (worst_candidate(p)) { /* keep the worst three, in the listing order */
                unsigned at = st->worst_n;
                while (at > 0 && listing_cmp(ph, i, st->worst[at - 1], now_ms) < 0) {
                    at--;
                }
                if (at < HUB_API_LSN_WORST) {
                    const unsigned keep = st->worst_n < HUB_API_LSN_WORST ? st->worst_n : HUB_API_LSN_WORST - 1u;
                    memmove(&st->worst[at + 1], &st->worst[at], (keep - at) * sizeof st->worst[0]);
                    st->worst[at] = (uint16_t)i;
                    if (st->worst_n < HUB_API_LSN_WORST) {
                        st->worst_n++;
                    }
                }
            }
            break;
        }
    }
    for (unsigned s = 0; s < HUB_API_LSN_STREAMS; s++) {
        hub_api_lsn_stream_t *st = &out->stream[s];
        const unsigned m = st->phones;
        if (m == 0) {
            continue;
        }
        const unsigned med = (m + 1u) / 2u, p95 = (95u * m + 99u) / 100u; /* ceil(m / 2), ceil(95 m / 100) */
        st->loss_median_pml = (uint16_t)kth(ph, n, now_ms, (int)s, true, med);
        st->loss_p95_pml = (uint16_t)kth(ph, n, now_ms, (int)s, true, p95);
        st->behind_median_ms = (int16_t)kth(ph, n, now_ms, (int)s, false, med);
        st->behind_p95_ms = (int16_t)kth(ph, n, now_ms, (int)s, false, p95);
    }
}

/* ------------------------------------------------------------------------- */
/* The query, texts                                                           */
/* ------------------------------------------------------------------------- */

/* A whole number 0..hi with digits only (no sign, no spaces); false when empty, not a number or above hi. */
static bool whole(const char *s, unsigned hi, unsigned *out)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    unsigned long v = 0;
    for (const char *c = s; *c != '\0'; c++) {
        if (*c < '0' || *c > '9') {
            return false;
        }
        v = v * 10u + (unsigned long)(*c - '0');
        if (v > hi) {
            return false;
        }
    }
    *out = (unsigned)v;
    return true;
}

hub_api_err_t hub_api_lsn_query(const char *stream, const char *n, int *stream_out, unsigned *n_out, const char **field,
                                const char **message)
{
    unsigned s = 0, k = HUB_API_LSN_LIST_DEFAULT;
    if (stream != NULL && (!whole(stream, HUB_API_LSN_STREAMS - 1u, &s) || s == 0)) {
        *field = "stream";
        *message = HUB_API_LSN_STREAM_ARG_TEXT;
        return HUB_API_ERR_BAD_ARG;
    }
    if (n != NULL && !whole(n, HUB_API_LSN_LIST_MAX, &k)) {
        *field = "n";
        *message = HUB_API_LSN_N_ARG_TEXT;
        return HUB_API_ERR_BAD_ARG;
    }
    *stream_out = (int)s;
    *n_out = k;
    return HUB_API_OK;
}

const char *hub_api_lsn_id_hex(uint32_t id, char out[9])
{
    snprintf(out, 9, "%08x", (unsigned)id);
    return out;
}

const char *hub_api_lsn_pct(uint16_t pml, char out[8])
{
    snprintf(out, 8, "%u.%u", (unsigned)(pml / 10u), (unsigned)(pml % 10u));
    return out;
}

bool hub_api_lsn_ppm(int16_t ppm10, char out[8])
{
    if (ppm10 == HUB_API_LSN_PPM_UNKNOWN) {
        out[0] = '\0';
        return false;
    }
    const int v = ppm10 < 0 ? -(int)ppm10 : ppm10;
    snprintf(out, 8, "%s%d.%d", ppm10 < 0 ? "-" : "", v / 10, v % 10);
    return true;
}

uint16_t hub_api_lsn_tag_gap(uint16_t prev, uint16_t tag)
{
    if (prev == 0 || tag == 0 || tag == prev) {
        return 0;
    }
    /* tags run 1..65535: the distance on that ring, less the one that arrived */
    const uint32_t d = ((uint32_t)tag + 65535u - prev) % 65535u;
    return d > 32767u ? 0u : (uint16_t)(d - 1u); /* far behind: an older one arriving late, nothing missed */
}

const char *hub_api_lsn_text(const hub_api_lsn_totals_t *t, bool on, char *buf, size_t len)
{
    if (!on) {
        snprintf(buf, len, "Listener reports: off (the phone streams do not run).");
    } else if (t->known == 0) {
        snprintf(buf, len, "Listeners: no phone has reported yet.");
    } else {
        char tail[40] = "";
        if (t->silent > 0) {
            snprintf(tail, sizeof tail, "; %u stopped reporting", (unsigned)t->silent);
        }
        snprintf(buf, len, "Listeners: %u phone%s (%u direct copy, %u shared stream)%s.", (unsigned)t->phones,
                 t->phones == 1 ? "" : "s", (unsigned)t->direct, (unsigned)t->multicast, tail);
    }
    return buf;
}

/* ------------------------------------------------------------------------- */
/* The hub's answer                                                           */
/* ------------------------------------------------------------------------- */

void hub_api_lsn_count(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, bool on, hub_api_lsn_totals_t *out)
{
    memset(out, 0, sizeof *out);
    if (!on) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        const hub_api_lsn_phone_t *p = &ph[i];
        if (hub_api_lsn_expired(p, now_ms)) {
            continue;
        }
        out->known++;
        switch (hub_api_lsn_state(p, now_ms)) {
        case HUB_API_LSN_LEFT:
            out->left++;
            break;
        case HUB_API_LSN_SILENT:
            out->silent++;
            break;
        default:
            out->phones++;
            out->direct += p->path == HUB_API_LSN_PATH_DIRECT ? 1u : 0u;
            out->multicast += p->path == HUB_API_LSN_PATH_MULTICAST ? 1u : 0u;
            break;
        }
    }
}

static void counters(hub_api_lsn_totals_t *t, const hub_api_lsn_source_t *src)
{
    if (src != NULL) {
        t->reports = src->reports;
        t->rejected = src->rejected;
        t->dropped = src->dropped;
    }
}

void hub_api_lsn_summary(const hub_api_lsn_phone_t *ph, size_t n, const hub_api_lsn_source_t *src,
                         hub_api_lsn_summary_t *out)
{
    memset(out, 0, sizeof *out);
    out->on = src != NULL && src->on;
    hub_api_lsn_count(ph, n, src != NULL ? src->now_ms : 0u, out->on, &out->totals);
    counters(&out->totals, src);
    hub_api_lsn_text(&out->totals, out->on, out->text, sizeof out->text);
}

/* The live profile's name of hub stream s (1..4 the broadcasts, 5..16 [phone.1..12]) while it is enabled. */
const char *hub_api_lsn_stream_name(const show_profile_t *p, unsigned s)
{
    if (p == NULL || s == 0) {
        return "";
    }
    if (s <= SHOW_MAX_BROADCASTS) {
        return p->bcast[s - 1u].enabled ? p->bcast[s - 1u].name : "";
    }
    const unsigned i = s - 1u - SHOW_MAX_BROADCASTS;
    return i < SHOW_MAX_PHONE_STREAMS_ALL && p->phone[i].enabled ? p->phone[i].name : "";
}

void hub_api_lsn_answer(const hub_api_lsn_phone_t *ph, size_t n, const hub_api_lsn_source_t *src,
                        const show_profile_t *profile, int stream, unsigned max, hub_api_lsn_answer_t *out)
{
    memset(out, 0, sizeof *out);
    out->on = src != NULL && src->on;
    out->uptime_ms = src != NULL ? src->now_ms : 0u;
    out->stream = stream >= 0 && stream < (int)HUB_API_LSN_STREAMS ? stream : 0;
    const uint32_t now = out->uptime_ms;
    hub_api_lsn_aggregate(ph, n, now, out->on, src != NULL ? src->sent : NULL, &out->view);
    counters(&out->view.totals, src);
    hub_api_lsn_text(&out->view.totals, out->on, out->text, sizeof out->text);
    for (unsigned s = 0; s < HUB_API_LSN_STREAMS; s++) {
        hub_api_lsn_stream_t *st = &out->view.stream[s];
        if (out->stream != 0 && (int)s != out->stream) {
            st->shown = false; /* only the asked stream; the totals stay over every stream */
        }
        if (!st->shown) {
            continue;
        }
        snprintf(out->name[s], sizeof out->name[s], "%s", hub_api_lsn_stream_name(profile, s));
        for (unsigned k = 0; k < st->worst_n; k++) {
            const hub_api_lsn_phone_t *p = &ph[st->worst[k]];
            out->worst[s][k] = (hub_api_lsn_worst_t){p->id, hub_api_lsn_loss_pml(p), p->behind_ms};
        }
    }
    if (!out->on) {
        return; /* no phones listed, more 0 */
    }
    if (max > HUB_API_LSN_LIST_MAX) {
        max = HUB_API_LSN_LIST_MAX;
    }
    uint16_t idx[HUB_API_LSN_LIST_MAX];
    size_t matching = 0;
    const size_t listed = hub_api_lsn_list(ph, n, now, out->stream, idx, max, &matching);
    for (size_t k = 0; k < listed; k++) {
        out->phone[k] = ph[idx[k]];
    }
    out->listed = (uint16_t)listed;
    out->more = (uint16_t)(matching - listed);
}
