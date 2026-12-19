/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The phones' reports on the hub (ADR-0034): net_mcast's phone table, its per-stream sums and log lines. See
 * mcast_reports.h; docs/multicast.md "Reports from the phones: the hub's side".
 */
#include "mcast_reports.h"

#include <stdio.h>
#include <string.h>

static void lock(const mcast_reports_t *t)
{
    if (t->lock != NULL) {
        t->lock(t->lock_ctx);
    }
}

static void unlock(const mcast_reports_t *t)
{
    if (t->unlock != NULL) {
        t->unlock(t->lock_ctx);
    }
}

void mcast_reports_sums_reset(mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS])
{
    for (unsigned s = 0; s < MCAST_REPORTS_STREAMS; s++) {
        sums[s] = (mcast_reports_sum_t){.behind_max_ms = INT16_MIN};
    }
}

bool mcast_reports_sums_any(const mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS])
{
    for (unsigned s = 0; s < MCAST_REPORTS_STREAMS; s++) {
        if (sums[s].reports > 0) {
            return true;
        }
    }
    return false;
}

void mcast_reports_init(mcast_reports_t *t, hub_api_lsn_phone_t *ph, uint32_t *ids, uint16_t *tags, uint16_t cap,
                        mcast_reports_lock_fn lock_fn, mcast_reports_lock_fn unlock_fn, void *lock_ctx)
{
    memset(t, 0, sizeof *t);
    t->ph = ph;
    t->ids = ids;
    t->tags = tags;
    t->cap = cap;
    t->lock = lock_fn;
    t->unlock = unlock_fn;
    t->lock_ctx = lock_ctx;
    memset(ph, 0, (size_t)cap * sizeof *ph);
    memset(ids, 0, (size_t)cap * sizeof *ids);
    memset(tags, 0, (size_t)cap * sizeof *tags);
    mcast_reports_sums_reset(t->win);
    mcast_reports_sums_reset(t->film);
}

static void sum_add(mcast_reports_sum_t *s, const np_direct_report_t *r)
{
    s->reports++;
    s->received += r->received;
    s->lost += r->lost;
    s->late += r->late;
    s->concealed += r->concealed;
    if (r->behind_ms > s->behind_max_ms) {
        s->behind_max_ms = r->behind_ms;
    }
}

mcast_reports_take_t mcast_reports_take(mcast_reports_t *t, const np_direct_report_t *r, unsigned stream,
                                        uint32_t now_ms)
{
    if (stream >= MCAST_REPORTS_STREAMS) {
        stream = 0;
    }
    t->reports++;
    /* The writer is the only one that changes ids and tags: it reads them without the lock. A known phone (nearly every
     * REPORT) costs a search of the packed ids only (2 KB for 500 phones); the entries (PSRAM, a cache line each) are
     * read only for a new phone, to find the first free or forgotten slot. */
    size_t at = t->cap, free_at = t->cap;
    for (size_t i = 0; i < t->hi; i++) {
        if (t->ids[i] == r->show_id) {
            at = i;
            break;
        }
    }
    for (size_t i = 0; at == t->cap && i < t->hi; i++) {
        if (t->ids[i] == 0 || hub_api_lsn_expired(&t->ph[i], now_ms)) {
            free_at = i; /* the first free or forgotten slot: the phone is new */
            break;
        }
    }
    mcast_reports_take_t res = MCAST_REPORTS_KEPT;
    uint16_t lost_before = 0;
    bool repeat = false;
    if (at < t->cap && !hub_api_lsn_expired(&t->ph[at], now_ms)) {
        repeat = r->tag == t->tags[at];
        const uint32_t gap = (uint32_t)t->ph[at].reports_lost + hub_api_lsn_tag_gap(t->tags[at], r->tag);
        lost_before = (uint16_t)(gap > UINT16_MAX ? UINT16_MAX : gap);
    } else {
        if (at < t->cap) {
            free_at = at; /* its own slot, forgotten: a new phone there */
        } else if (free_at == t->cap && t->hi < t->cap) {
            free_at = t->hi;
        }
        if (free_at == t->cap) {
            t->dropped++;
            return MCAST_REPORTS_DROPPED;
        }
        at = free_at;
        res = MCAST_REPORTS_NEW;
    }
    if (repeat) {
        t->repeats++;
    } else {
        sum_add(&t->win[stream], r);
        sum_add(&t->film[stream], r);
    }

    hub_api_lsn_phone_t p = {
        .id = r->show_id,
        .last_ms = now_ms,
        .stream = (uint8_t)stream,
        .path = r->path,
        .reason = r->reason,
        .timing = r->timing,
        .clock = r->clock,
        .frames = r->frames,
        .left = (r->flags & NP_DIRECT_REPORT_F_LAST) != 0,
        .captions = (r->flags & NP_DIRECT_REPORT_F_CAPTIONS) != 0,
        .voice = (r->flags & NP_DIRECT_REPORT_F_READ_ALOUD) != 0,
        .screen_off = (r->flags & NP_DIRECT_REPORT_F_SCREEN_OFF) != 0,
        .window_ms = r->window_ms,
        .received = r->received,
        .lost = r->lost,
        .concealed = r->concealed,
        .late = r->late,
        .behind_ms = r->behind_ms,
        .output_ms = r->output_ms,
        .delay_ms = r->delay_ms,
        .clock_ppm10 = r->clock_ppm10 == NP_DIRECT_REPORT_PPM_UNKNOWN ? (int16_t)HUB_API_LSN_PPM_UNKNOWN
                                                                       : r->clock_ppm10,
        .reports_lost = lost_before,
    };
    _Static_assert(sizeof p.app >= sizeof r->app, "the app version fits");
    memcpy(p.app, r->app, sizeof r->app);
    p.app[sizeof p.app - 1] = '\0';

    lock(t);
    t->ph[at] = p;
    t->ids[at] = p.id;
    t->tags[at] = r->tag;
    if (at >= t->hi) {
        t->hi = (uint16_t)(at + 1);
    }
    unlock(t);
    return res;
}

static void forget(mcast_reports_t *t, size_t i)
{
    lock(t);
    memset(&t->ph[i], 0, sizeof t->ph[i]);
    t->ids[i] = 0;
    t->tags[i] = 0;
    unlock(t);
}

unsigned mcast_reports_sweep(mcast_reports_t *t, uint32_t now_ms)
{
    unsigned n = 0;
    for (size_t i = 0; i < t->hi; i++) {
        if (t->ids[i] != 0 && hub_api_lsn_expired(&t->ph[i], now_ms)) {
            forget(t, i);
            n++;
        }
    }
    while (t->hi > 0 && t->ids[t->hi - 1] == 0) {
        lock(t);
        t->hi--;
        unlock(t);
    }
    return n;
}

void mcast_reports_clear(mcast_reports_t *t)
{
    for (size_t i = 0; i < t->hi; i++) {
        if (t->ids[i] != 0) {
            forget(t, i);
        }
    }
    lock(t);
    t->hi = 0;
    unlock(t);
}

size_t mcast_reports_copy(const mcast_reports_t *t, hub_api_lsn_phone_t *out, size_t max, uint32_t now_ms)
{
    size_t n = 0;
    for (size_t i = 0; n < max;) {
        lock(t);
        const size_t hi = t->hi;
        for (unsigned k = 0; k < MCAST_REPORTS_CHUNK && i < hi && n < max; k++, i++) {
            if (t->ph[i].id != 0 && !hub_api_lsn_expired(&t->ph[i], now_ms)) {
                out[n++] = t->ph[i];
            }
        }
        const bool more = i < hi;
        unlock(t);
        if (!more) {
            break;
        }
    }
    return n;
}

void mcast_reports_count(const mcast_reports_t *t, uint32_t now_ms, mcast_reports_count_t out[MCAST_REPORTS_STREAMS])
{
    memset(out, 0, MCAST_REPORTS_STREAMS * sizeof out[0]);
    for (size_t i = 0; i < t->hi; i++) {
        const hub_api_lsn_phone_t *p = &t->ph[i];
        if (t->ids[i] == 0 || hub_api_lsn_expired(p, now_ms)) {
            continue;
        }
        mcast_reports_count_t *c = &out[p->stream < MCAST_REPORTS_STREAMS ? p->stream : 0];
        switch (hub_api_lsn_state(p, now_ms)) {
        case HUB_API_LSN_LEFT:
            c->left++;
            break;
        case HUB_API_LSN_SILENT:
            c->silent++;
            break;
        default:
            c->phones++;
            c->direct += p->path == HUB_API_LSN_PATH_DIRECT ? 1u : 0u;
            c->multicast += p->path == HUB_API_LSN_PATH_MULTICAST ? 1u : 0u;
            c->late40 += p->behind_ms >= (int)HUB_API_LSN_WORST_BEHIND_MS ? 1u : 0u;
            break;
        }
    }
}

uint16_t mcast_reports_sum_loss_pml(const mcast_reports_sum_t *s)
{
    const uint64_t total = (uint64_t)s->received + s->lost;
    if (total == 0) {
        return 0;
    }
    const uint64_t pml = (1000u * ((uint64_t)s->lost + s->late) + total / 2u) / total;
    return (uint16_t)(pml > 1000u ? 1000u : pml);
}

static bool stream_has(const mcast_reports_count_t *c, const mcast_reports_sum_t *s)
{
    return c->phones + c->silent + c->left > 0 || s->reports > 0;
}

/* The k-th stream with something to say (1..16 in order, then 0), or -1. */
static int nth_stream(const mcast_reports_count_t counts[MCAST_REPORTS_STREAMS],
                      const mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS], unsigned k)
{
    for (unsigned j = 1; j <= MCAST_REPORTS_STREAMS; j++) {
        const unsigned s = j % MCAST_REPORTS_STREAMS; /* 1..16, then 0 */
        if (stream_has(&counts[s], &sums[s]) && k-- == 0) {
            return (int)s;
        }
    }
    return -1;
}

bool mcast_reports_log_line(const mcast_reports_count_t counts[MCAST_REPORTS_STREAMS],
                            const mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS], const char *what, unsigned k,
                            char *buf, size_t cap)
{
    if (k == 0) {
        mcast_reports_count_t all = {0};
        uint32_t reports = 0;
        for (unsigned s = 0; s < MCAST_REPORTS_STREAMS; s++) {
            all.phones += counts[s].phones;
            all.direct += counts[s].direct;
            all.multicast += counts[s].multicast;
            all.silent += counts[s].silent;
            all.left += counts[s].left;
            reports += sums[s].reports;
        }
        snprintf(buf, cap, "listeners: %u phone%s (%u direct, %u multicast), %u silent, %u left; %s %u REPORT%s",
                 (unsigned)all.phones, all.phones == 1 ? "" : "s", (unsigned)all.direct, (unsigned)all.multicast,
                 (unsigned)all.silent, (unsigned)all.left, what, (unsigned)reports, reports == 1 ? "" : "s");
        return true;
    }
    const int s = nth_stream(counts, sums, k - 1);
    if (s < 0) {
        return false;
    }
    const mcast_reports_count_t *c = &counts[s];
    const mcast_reports_sum_t *u = &sums[s];
    char name[12], tail[48] = "";
    if (s == 0) {
        snprintf(name, sizeof name, "-");
    } else {
        snprintf(name, sizeof name, "%d", s);
    }
    if (u->reports > 0) {
        snprintf(tail, sizeof tail, ", behind max %d ms", (int)u->behind_max_ms);
    }
    const uint16_t pml = mcast_reports_sum_loss_pml(u);
    snprintf(buf, cap,
             "listeners: stream %s: %u phone%s (%u direct, %u multicast), %u silent, %u left, %u late by 40 ms or more"
             "; %u REPORT%s, loss %u.%u %% (lost %u, late %u of %u)%s",
             name, (unsigned)c->phones, c->phones == 1 ? "" : "s", (unsigned)c->direct, (unsigned)c->multicast,
             (unsigned)c->silent, (unsigned)c->left, (unsigned)c->late40, (unsigned)u->reports,
             u->reports == 1 ? "" : "s", (unsigned)(pml / 10u), (unsigned)(pml % 10u), (unsigned)u->lost,
             (unsigned)u->late, (unsigned)(u->received + u->lost), tail);
    return true;
}
