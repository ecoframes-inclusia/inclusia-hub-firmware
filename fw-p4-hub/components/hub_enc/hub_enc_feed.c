/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* hub_enc_feed: the encoder card's block slots (hub_enc_feed.h). Pure C. */
#include "hub_enc_feed.h"

#include <string.h>

/* Slot of block number k (n is a power of two). */
#define SLOT(f, k) ((k) & ((f)->n - 1u))

void hub_enc_feed_init(hub_enc_feed_t *f, unsigned slots, unsigned backlog)
{
    memset(f, 0, sizeof *f);
    if (slots < 4u || slots > HUB_ENC_FEED_CAP || (slots & (slots - 1u)) != 0) {
        slots = HUB_ENC_FEED_SLOTS;
    }
    f->n = slots;
    f->backlog = backlog < 2u ? 2u : backlog > slots - 2u ? slots - 2u : backlog;
    atomic_init(&f->w, 0u);
    atomic_init(&f->r, 0u);
    atomic_init(&f->c, 0u);
    for (unsigned i = 0; i < HUB_ENC_FEED_CAP; i++) {
        atomic_init(&f->state[i], HUB_ENC_FEED_FREE);
        atomic_init(&f->inflight[i], 0u);
        atomic_init(&f->tap_us[i], 0u);
    }
}

void hub_enc_feed_next_block(hub_enc_feed_t *f)
{
    const unsigned w = atomic_load_explicit(&f->w, memory_order_relaxed);
    if (w == atomic_load_explicit(&f->r, memory_order_acquire)) {
        return; /* the block before is released already (or there is none) */
    }
    /* Only the block before can still be COPYING: every tap call tears the one before it. */
    unsigned expected = HUB_ENC_FEED_COPYING;
    if (atomic_compare_exchange_strong(&f->state[SLOT(f, w - 1u)], &expected, HUB_ENC_FEED_TORN)) {
        atomic_fetch_add_explicit(&f->torn_next, 1u, memory_order_relaxed);
    }
}

int hub_enc_feed_claim(hub_enc_feed_t *f)
{
    const unsigned w = atomic_load_explicit(&f->w, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&f->r, memory_order_acquire);
    const unsigned i = SLOT(f, w);
    if (w - r >= f->n || atomic_load_explicit(&f->inflight[i], memory_order_acquire)) {
        atomic_fetch_add_explicit(&f->full, 1u, memory_order_relaxed);
        return -1;
    }
    return (int)i;
}

void hub_enc_feed_copy_due(hub_enc_feed_t *f, int i, uint32_t now_us)
{
    atomic_store_explicit(&f->tap_us[i], now_us, memory_order_relaxed);
    atomic_store_explicit(&f->state[i], HUB_ENC_FEED_COPYING, memory_order_relaxed);
    atomic_store_explicit(&f->inflight[i], 1u, memory_order_release);
}

void hub_enc_feed_cpu_copied(hub_enc_feed_t *f, int i)
{
    atomic_store_explicit(&f->state[i], HUB_ENC_FEED_READY, memory_order_relaxed);
    atomic_store_explicit(&f->inflight[i], 0u, memory_order_release);
    atomic_fetch_add_explicit(&f->copies_cpu, 1u, memory_order_relaxed);
}

void hub_enc_feed_publish(hub_enc_feed_t *f)
{
    atomic_fetch_add_explicit(&f->w, 1u, memory_order_release);
}

void hub_enc_feed_cb_time(hub_enc_feed_t *f, uint32_t cycles)
{
    atomic_fetch_add_explicit(&f->cb_n, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&f->cb_sum16, cycles >> 4, memory_order_relaxed);
    if (cycles > atomic_load_explicit(&f->cb_max, memory_order_relaxed)) {
        atomic_store_explicit(&f->cb_max, cycles, memory_order_relaxed);
    }
}

int hub_enc_feed_copy_take(hub_enc_feed_t *f, uint32_t now_us)
{
    unsigned c = atomic_load_explicit(&f->c, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&f->w, memory_order_acquire);
    while (c != w) {
        const unsigned i = SLOT(f, c);
        c++;
        atomic_store_explicit(&f->c, c, memory_order_relaxed);
        unsigned expected = HUB_ENC_FEED_COPYING;
        if (atomic_load_explicit(&f->state[i], memory_order_acquire) == expected) {
            if (now_us - atomic_load_explicit(&f->tap_us[i], memory_order_relaxed) <= HUB_ENC_FEED_GUARD_US) {
                return (int)i;
            }
            /* Too late to start: its samples may be the next block's already. */
            if (atomic_compare_exchange_strong(&f->state[i], &expected, HUB_ENC_FEED_TORN)) {
                atomic_fetch_add_explicit(&f->torn_guard, 1u, memory_order_relaxed);
            }
        }
        atomic_store_explicit(&f->inflight[i], 0u, memory_order_release); /* passed: torn or released meanwhile */
    }
    return -1;
}

bool hub_enc_feed_copy_done(hub_enc_feed_t *f, int i, uint32_t now_us)
{
    const uint32_t us = now_us - atomic_load_explicit(&f->tap_us[i], memory_order_relaxed);
    const unsigned to = us > HUB_ENC_FEED_GUARD_US ? HUB_ENC_FEED_TORN : HUB_ENC_FEED_READY;
    unsigned expected = HUB_ENC_FEED_COPYING;
    const bool mine = atomic_compare_exchange_strong(&f->state[i], &expected, to);
    if (mine && to == HUB_ENC_FEED_TORN) {
        atomic_fetch_add_explicit(&f->torn_guard, 1u, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&f->copies_task, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&f->copy_us_sum, us, memory_order_relaxed);
    if (us > atomic_load_explicit(&f->copy_us_max, memory_order_relaxed)) {
        atomic_store_explicit(&f->copy_us_max, us, memory_order_relaxed);
    }
    atomic_store_explicit(&f->inflight[i], 0u, memory_order_release);
    return mine && to == HUB_ENC_FEED_READY;
}

int hub_enc_feed_peek(hub_enc_feed_t *f, hub_enc_feed_state_t *state, unsigned *backlog)
{
    const unsigned r = atomic_load_explicit(&f->r, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&f->w, memory_order_acquire);
    *backlog = w - r;
    if (w == r) {
        return -1;
    }
    *state = (hub_enc_feed_state_t)atomic_load_explicit(&f->state[SLOT(f, r)], memory_order_acquire);
    return (int)SLOT(f, r);
}

bool hub_enc_feed_backlog_skip(const hub_enc_feed_t *f, unsigned backlog)
{
    return backlog > f->backlog;
}

void hub_enc_feed_release(hub_enc_feed_t *f)
{
    const unsigned r = atomic_load_explicit(&f->r, memory_order_relaxed);
    /* A slot released while COPYING (a backlog skip) stays inflight until the copier is done with it; its CAS then
     * fails. */
    atomic_store_explicit(&f->state[SLOT(f, r)], HUB_ENC_FEED_FREE, memory_order_relaxed);
    atomic_store_explicit(&f->r, r + 1u, memory_order_release);
}

void hub_enc_feed_window(hub_enc_feed_t *f, hub_enc_feed_totals_t *prev, hub_enc_feed_window_t *out)
{
    const hub_enc_feed_totals_t now = {
        .cb_n = atomic_load(&f->cb_n),
        .cb_sum16 = atomic_load(&f->cb_sum16),
        .copies_task = atomic_load(&f->copies_task),
        .copy_us_sum = atomic_load(&f->copy_us_sum),
        .copies_cpu = atomic_load(&f->copies_cpu),
        .torn_next = atomic_load(&f->torn_next),
        .torn_guard = atomic_load(&f->torn_guard),
        .full = atomic_load(&f->full),
    };
    const uint32_t n = now.cb_n - prev->cb_n;
    const uint32_t task = now.copies_task - prev->copies_task;
    *out = (hub_enc_feed_window_t){
        .blocks = n,
        .cb_avg_cycles = n ? (uint32_t)(((uint64_t)(now.cb_sum16 - prev->cb_sum16) * 16u) / n) : 0,
        .cb_max_cycles = atomic_exchange(&f->cb_max, 0u),
        .copies_task = task,
        .copy_avg_us = task ? (now.copy_us_sum - prev->copy_us_sum) / task : 0,
        .copy_max_us = atomic_exchange(&f->copy_us_max, 0u),
        .copies_cpu = now.copies_cpu - prev->copies_cpu,
        .torn_next = now.torn_next - prev->torn_next,
        .torn_guard = now.torn_guard - prev->torn_guard,
        .full = now.full - prev->full,
    };
    *prev = now;
}

uint32_t hub_enc_clean_window(hub_enc_clean_t *c, const hub_enc_health_t *now, bool *clean)
{
    const bool same_boot = c->have && c->last.boot_id == now->boot_id;
    uint32_t n = now->hub_errors - (c->have ? c->last.hub_errors : now->hub_errors);
    if (same_boot) {
        n += (now->b_rx_bad - c->last.b_rx_bad) + (now->b_dropped - c->last.b_dropped);
    } else if (c->have && c->last.boot_id != 0) {
        n += now->b_rx_bad + now->b_dropped; /* the encoder restarted: its counts are all new */
    }
    /* (The encoder's first reply after the hub's start is the baseline: its counts are of its earlier sessions.) */
    *clean = same_boot && c->last.up && now->up && now->boot_id != 0 && n == 0;
    c->last = *now;
    c->have = true;
    return n;
}

void hub_enc_events_init(hub_enc_events_t *q)
{
    memset(q, 0, sizeof *q);
    atomic_init(&q->w, 0u);
    atomic_init(&q->r, 0u);
    atomic_init(&q->lost, 0u);
}

bool hub_enc_events_put(hub_enc_events_t *q, const hub_enc_event_t *e)
{
    const unsigned w = atomic_load_explicit(&q->w, memory_order_relaxed);
    if (w - atomic_load_explicit(&q->r, memory_order_acquire) >= HUB_ENC_EVENTS) {
        atomic_fetch_add_explicit(&q->lost, 1u, memory_order_relaxed);
        return false;
    }
    q->ev[w % HUB_ENC_EVENTS] = *e;
    atomic_store_explicit(&q->w, w + 1u, memory_order_release);
    return true;
}

bool hub_enc_events_take(hub_enc_events_t *q, hub_enc_event_t *out)
{
    const unsigned r = atomic_load_explicit(&q->r, memory_order_relaxed);
    if (r == atomic_load_explicit(&q->w, memory_order_acquire)) {
        return false;
    }
    *out = q->ev[r % HUB_ENC_EVENTS];
    atomic_store_explicit(&q->r, r + 1u, memory_order_release);
    return true;
}

uint32_t hub_enc_events_lost(hub_enc_events_t *q)
{
    return atomic_exchange(&q->lost, 0u);
}
