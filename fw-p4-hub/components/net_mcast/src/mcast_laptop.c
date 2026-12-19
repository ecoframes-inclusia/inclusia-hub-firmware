/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Laptop-encoded streams of net_mcast: the pure part (mcast_laptop.h; docs/multicast.md "Laptop-encoded streams"). */
#include "mcast_laptop.h"

#include <stdio.h>
#include <string.h>

#define RATE_NOMINAL_MHZ 48000000u
#define RATE_TOL_MHZ     2400000u /* a measured rate further than 5 % from 48 kHz is not taken */

static bool elapsed(uint32_t now, uint32_t then, uint32_t ms)
{
    return now - then > ms;
}

void mcast_laptop_init(mcast_laptop_t *l, bool on, bool standby_ok, uint8_t k, uint16_t timeout_ms)
{
    memset(l, 0, sizeof *l);
    l->on = on;
    l->standby_ok = standby_ok;
    l->k = k == 0 || k > MCAST_LAPTOP_STREAMS ? MCAST_LAPTOP_STREAMS : k;
    l->timeout_ms = timeout_ms ? timeout_ms : NP_LAPTOP_TIMEOUT_MS;
    l->feeds = MCAST_LIVE_FEED_MASK;
}

uint16_t mcast_laptop_rule_feeds(uint16_t sent, uint16_t feeds, uint8_t k, bool on)
{
    if (!on) {
        return 0;
    }
    uint16_t laptop = 0;
    unsigned n = 0;
    for (int i = 0; i < MCAST_LAPTOP_STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (!(sent & bit)) {
            continue;
        }
        if (!(feeds & bit) || (k != 0 && ++n > k)) {
            laptop |= bit; /* no sound on the hub, or after the first k it has */
        }
    }
    return laptop;
}

uint16_t mcast_laptop_rule(uint16_t sent, uint8_t k, bool on)
{
    return mcast_laptop_rule_feeds(sent, MCAST_LIVE_FEED_MASK, k, on);
}

uint16_t mcast_laptop_plan(mcast_laptop_t *l, uint16_t sent, bool on, uint8_t k, uint32_t now_ms)
{
    l->on = on;
    l->k = k == 0 || k > MCAST_LAPTOP_STREAMS ? MCAST_LAPTOP_STREAMS : k;
    const uint16_t laptop = mcast_laptop_rule_feeds(sent, l->feeds, l->k, on);
    uint16_t changed = 0;
    for (int i = 0; i < MCAST_LAPTOP_STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        const uint8_t role = !(sent & bit) || (!(laptop & bit) && !(l->feeds & bit)) ? MCAST_LAPTOP_ROLE_OFF
                             : laptop & bit                                          ? MCAST_LAPTOP_ROLE_LAPTOP
                                                                                     : MCAST_LAPTOP_ROLE_HUB;
        mcast_laptop_stream_t *s = &l->s[i];
        if (role != s->role) {
            s->role = role;
            s->had = false;
            s->late_seen = false;
            s->unmapped = false;
            changed |= bit;
        }
    }
    l->alarm = false; /* a new plan: the load is measured afresh */
    l->cycles = l->over = 0;
    mcast_laptop_tick(l, now_ms);
    return changed;
}

void mcast_laptop_heard(mcast_laptop_t *l, const np_laptop_msg_t *m, uint32_t now_ms)
{
    l->present = true;
    l->last_msg_ms = now_ms;
    l->epoch = m->epoch;
    switch (m->type) {
        case NP_LAPTOP_HELLO:
            l->bye = false;
            l->standby = (m->flags & NP_LAPTOP_FLAG_STANDBY) != 0;
            l->streams = m->streams;
            l->lookahead = m->lookahead;
            memcpy(l->name, m->name, sizeof l->name);
            break;
        case NP_LAPTOP_BYE:
            l->bye = true;
            break;
        case NP_LAPTOP_AUDIO:
            l->bye = false;
            l->lookahead = m->lookahead;
            break;
        default:
            break;
    }
}

bool mcast_laptop_uses(const mcast_laptop_t *l, int i)
{
    return l->s[i].role == MCAST_LAPTOP_ROLE_LAPTOP || l->s[i].role == MCAST_LAPTOP_ROLE_HANDED;
}

void mcast_laptop_frame(mcast_laptop_t *l, int i, bool usable, bool late, bool unmapped, uint32_t now_ms)
{
    mcast_laptop_stream_t *s = &l->s[i];
    s->unmapped = unmapped;
    if (!usable) {
        s->dropped++;
        return;
    }
    s->had = true;
    s->last_ok_ms = now_ms;
    if (!mcast_laptop_uses(l, i)) {
        return; /* standby: only its health counts, for a hand-off */
    }
    s->packets++;
    if (late) {
        s->late++;
        s->last_late_ms = now_ms;
        s->late_seen = true;
    }
}

/* Does stream i get usable laptop packets now? */
static bool fresh(const mcast_laptop_t *l, int i, uint32_t now_ms)
{
    const mcast_laptop_stream_t *s = &l->s[i];
    return l->present && !l->bye && s->had && !elapsed(now_ms, s->last_ok_ms, l->timeout_ms);
}

int mcast_laptop_cycle(mcast_laptop_t *l, bool over, uint32_t now_ms)
{
    l->over += over ? 1u : 0u;
    if (++l->cycles < MCAST_LAPTOP_OVER_WINDOW) {
        return -1;
    }
    const bool overloaded = l->over >= MCAST_LAPTOP_OVER_TRIP;
    l->cycles = l->over = 0;
    if (!overloaded) {
        l->alarm = false;
        return -1;
    }
    const int i = mcast_laptop_handoff(l, now_ms);
    if (i >= 0) {
        return i;
    }
    l->alarm = true;
    mcast_laptop_tick(l, now_ms);
    return -1;
}

int mcast_laptop_handoff(mcast_laptop_t *l, uint32_t now_ms)
{
    if (l->on && l->standby_ok && l->standby) {
        for (int i = MCAST_LAPTOP_STREAMS - 1; i >= 0; i--) {
            mcast_laptop_stream_t *s = &l->s[i];
            if (s->role == MCAST_LAPTOP_ROLE_HUB && (l->streams & (1u << i)) && fresh(l, i, now_ms)) {
                s->role = MCAST_LAPTOP_ROLE_HANDED;
                s->late_seen = false;
                l->handoffs++;
                l->last_handoff_ms = now_ms;
                l->alarm = false;
                mcast_laptop_tick(l, now_ms);
                return i;
            }
        }
    }
    return -1;
}

uint16_t mcast_laptop_tick(mcast_laptop_t *l, uint32_t now_ms)
{
    if (l->present && elapsed(now_ms, l->last_msg_ms, NP_LAPTOP_GONE_MS)) {
        l->present = false;
    }
    uint16_t changed = 0;
    for (int i = 0; i < MCAST_LAPTOP_STREAMS; i++) {
        mcast_laptop_stream_t *s = &l->s[i];
        uint8_t src, health = NP_LAPTOP_HEALTH_OK;
        if (s->role == MCAST_LAPTOP_ROLE_HANDED && !fresh(l, i, now_ms)) {
            s->role = MCAST_LAPTOP_ROLE_HUB; /* the laptop failed: the hub takes its stream back */
            s->late_seen = false;
        }
        switch (s->role) {
            case MCAST_LAPTOP_ROLE_HUB:
                src = NP_LAPTOP_SRC_HUB;
                health = l->alarm ? NP_LAPTOP_HEALTH_OVERLOAD : NP_LAPTOP_HEALTH_OK;
                break;
            case MCAST_LAPTOP_ROLE_LAPTOP:
            case MCAST_LAPTOP_ROLE_HANDED:
                if (fresh(l, i, now_ms)) {
                    src = NP_LAPTOP_SRC_LAPTOP;
                    if (s->late_seen && !elapsed(now_ms, s->last_late_ms, 1000)) {
                        health = NP_LAPTOP_HEALTH_LATE;
                    } else if (s->role == MCAST_LAPTOP_ROLE_HANDED) {
                        health = NP_LAPTOP_HEALTH_OVERLOAD; /* sent from the laptop because the hub was overloaded */
                    }
                } else {
                    src = NP_LAPTOP_SRC_NONE;
                    health = s->unmapped                 ? NP_LAPTOP_HEALTH_UNMAPPED
                             : s->had && !l->bye ? NP_LAPTOP_HEALTH_MISSING
                                                         : NP_LAPTOP_HEALTH_WAITING;
                }
                break;
            default:
                src = NP_LAPTOP_SRC_OFF;
                break;
        }
        if (src != s->source) {
            changed |= (uint16_t)(1u << i);
        }
        s->source = src;
        s->health = health;
    }
    return changed;
}

uint8_t mcast_laptop_capacity(uint32_t enc_us_avg, uint8_t n)
{
    if (n == 0 || enc_us_avg == 0) {
        return 0;
    }
    uint32_t per = enc_us_avg / n;
    if (per == 0) {
        return MCAST_LIVE_FEEDS;
    }
    uint32_t c = 20000u * MCAST_LAPTOP_MARGIN_PCT / 100u / per;
    return (uint8_t)(c > MCAST_LIVE_FEEDS ? MCAST_LIVE_FEEDS : c);
}

void mcast_laptop_status(const mcast_laptop_t *l, uint8_t code, uint32_t epoch, uint32_t offset_us,
                         np_laptop_msg_t *out)
{
    memset(out, 0, sizeof *out);
    out->version = NP_LAPTOP_VERSION;
    out->type = NP_LAPTOP_STATUS;
    out->code = l->on ? code : NP_LAPTOP_CODE_OFF;
    out->flags = l->on && l->standby_ok ? NP_LAPTOP_FLAG_STANDBY : 0;
    out->hub_encode_max = l->k;
    out->epoch = epoch;
    out->offset_us = offset_us;
    out->timeout_ms = l->timeout_ms;
    out->streams_max = MCAST_LAPTOP_STREAMS;
    out->capacity = l->capacity;
    for (int i = 0; i < MCAST_LAPTOP_STREAMS; i++) {
        const mcast_laptop_stream_t *s = &l->s[i];
        if (l->on && mcast_laptop_uses(l, i)) {
            out->want |= 1u << i;
        } else if (l->on && l->standby_ok && s->role == MCAST_LAPTOP_ROLE_HUB) {
            out->standby |= 1u << i;
        }
        out->source[i] = s->source;
        out->health[i] = s->health;
    }
}

void mcast_laptop_line(const mcast_laptop_t *l, uint16_t active, char *out, size_t cap)
{
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < MCAST_LAPTOP_STREAMS && o < cap; i++) {
        if (!(active & (1u << i))) {
            continue;
        }
        const mcast_laptop_stream_t *s = &l->s[i];
        const char *src = np_laptop_source_name(s->source);
        int n = s->health == NP_LAPTOP_HEALTH_OK
                    ? snprintf(out + o, cap - o, "%ss%d %s", o ? " " : "", i + 1, src ? src : "?")
                    : snprintf(out + o, cap - o, "%ss%d %s (%s)", o ? " " : "", i + 1, src ? src : "?",
                               np_laptop_health_name(s->health));
        if (n < 0) {
            break;
        }
        o += (size_t)n;
    }
}

/* ---- placing laptop frames on the hub's clock ---- */

void mcast_laptop_map_init(mcast_laptop_map_t *m)
{
    memset(m, 0, sizeof *m);
    m->rate_mhz = RATE_NOMINAL_MHZ;
}

void mcast_laptop_map_block(mcast_laptop_map_t *m, uint32_t end_idx, uint32_t n, uint32_t t_us,
                            const mcast_laptop_block_t *b)
{
    if (b == NULL || !b->running || b->pad != 0 || b->read == 0 || b->read != n) {
        m->valid = false; /* no USB stream, or a dry block: the positions after it are not known until a full block */
        m->r_have = false;
        return;
    }
    if (m->stream != b->stream) {
        m->r_have = false; /* a new card stream: measure its rate afresh */
    }
    m->stream = b->stream;
    m->pos_end = b->pos + b->read + b->skipped;
    m->idx_end = end_idx;
    m->t_end_us = t_us;
    m->valid = true;
    if (m->bound && m->stream != m->epoch_stream) {
        m->bound = false; /* the laptop's card stream ended: its epoch is not placed any more */
    }
    if (!m->r_have) {
        m->r_have = true;
        m->r_idx = end_idx;
        m->r_us = t_us;
        return;
    }
    uint32_t dt = t_us - m->r_us;
    if (dt >= 1000000u) {
        uint64_t mhz = (uint64_t)(end_idx - m->r_idx) * 1000000000ull / dt;
        if (mhz + RATE_TOL_MHZ >= RATE_NOMINAL_MHZ && mhz <= RATE_NOMINAL_MHZ + RATE_TOL_MHZ) {
            m->rate_mhz = (uint32_t)mhz;
        }
        m->r_idx = end_idx;
        m->r_us = t_us;
    }
}

bool mcast_laptop_map_bind(mcast_laptop_map_t *m, uint32_t epoch)
{
    if (epoch == 0) {
        return false;
    }
    if (epoch != m->epoch) {
        if (m->epoch != 0) {
            m->rebinds++;
        }
        m->epoch = epoch;
        m->bound = false;
        m->epoch_stream = 0;
        if (m->valid) {
            m->bound = true; /* on the card stream running now */
            m->epoch_stream = m->stream;
        }
    } else if (!m->bound && m->epoch_stream == 0 && m->valid) {
        m->bound = true; /* it came while no stream ran: the first one that runs */
        m->epoch_stream = m->stream;
    }
    return m->bound && m->valid && m->stream == m->epoch_stream;
}

bool mcast_laptop_map_place(const mcast_laptop_map_t *m, uint64_t pos, uint32_t *idx, uint32_t *t_us)
{
    if (!m->bound || !m->valid || m->stream != m->epoch_stream || m->rate_mhz == 0) {
        return false;
    }
    int64_t d = (int64_t)(pos - m->pos_end);
    if (d > 480000 || d < -480000) {
        return false; /* more than 10 s away: not this stream's frame */
    }
    *idx = m->idx_end + (uint32_t)d;
    *t_us = m->t_end_us + (uint32_t)(d * 1000000000ll / (int64_t)m->rate_mhz);
    return true;
}

uint32_t mcast_laptop_due(uint32_t t_end_us, uint32_t hub_lookahead_us, uint16_t lookahead_samples,
                          uint32_t send_wait_us, uint32_t usb_target_us, uint32_t fifo_us)
{
    int64_t adj = (int64_t)hub_lookahead_us - (int64_t)lookahead_samples * 1000000 / 48000 + send_wait_us +
                  (int64_t)usb_target_us - (int64_t)fifo_us;
    return t_end_us + (uint32_t)adj;
}

mcast_laptop_verdict_t mcast_laptop_verdict(uint32_t due_us, uint32_t now_us, int32_t *lead_us)
{
    int32_t lead = (int32_t)(due_us - now_us);
    if (lead_us != NULL) {
        *lead_us = lead;
    }
    if (lead > MCAST_LAPTOP_EARLY_US) {
        return MCAST_LAPTOP_DROP_EARLY;
    }
    if (lead >= 0) {
        return MCAST_LAPTOP_QUEUE_IT;
    }
    return lead >= -MCAST_LAPTOP_LATE_US ? MCAST_LAPTOP_SEND_NOW : MCAST_LAPTOP_DROP_LATE;
}

/* ---- the frames held per stream ---- */

void mcast_laptop_queue_init(mcast_laptop_queue_t *q)
{
    q->head = 0;
    q->n = 0;
    q->have_last = false;
    q->last_idx = 0;
}

bool mcast_laptop_queue_push(mcast_laptop_queue_t *q, uint32_t idx, uint32_t due_us, const uint8_t *data, uint16_t len)
{
    if (len == 0 || len > MCAST_LAPTOP_PAYLOAD_MAX || q->n >= MCAST_LAPTOP_QUEUE ||
        (q->have_last && (int32_t)(idx - q->last_idx) <= 0)) {
        return false;
    }
    mcast_laptop_frame_t *f = &q->f[(q->head + q->n) % MCAST_LAPTOP_QUEUE];
    f->idx = idx;
    f->due_us = due_us;
    f->len = len;
    memcpy(f->data, data, len);
    q->n++;
    q->have_last = true;
    q->last_idx = idx;
    return true;
}

const mcast_laptop_frame_t *mcast_laptop_queue_due(const mcast_laptop_queue_t *q, uint32_t now_us)
{
    if (q->n == 0 || (int32_t)(q->f[q->head].due_us - now_us) > 0) {
        return NULL;
    }
    return &q->f[q->head];
}

void mcast_laptop_queue_pop(mcast_laptop_queue_t *q)
{
    if (q->n > 0) {
        q->head = (uint8_t)((q->head + 1) % MCAST_LAPTOP_QUEUE);
        q->n--;
    }
}

bool mcast_laptop_queue_next(const mcast_laptop_queue_t *q, uint32_t *due_us)
{
    if (q->n == 0) {
        return false;
    }
    *due_us = q->f[q->head].due_us;
    return true;
}
