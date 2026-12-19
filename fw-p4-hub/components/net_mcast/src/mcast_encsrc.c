/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Encoder-card streams (ADR-0035): the card's state, the sources, health and counters, the tap-time history. See
 * mcast_encsrc.h and docs/multicast.md "Encoder-card streams". */
#include "mcast_encsrc.h"

#include <stdio.h>
#include <string.h>

/* a after b (the ms clock wraps). */
static bool later(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

/* ms from t to now; 0 when t is later than now (a moment stamped t with a clock read after the caller's now_ms: the
 * unsigned difference would be about 49 days, bench-b2 2026-10-26). */
static uint32_t since(uint32_t now_ms, uint32_t t)
{
    return later(t, now_ms) ? 0u : now_ms - t;
}

/* An adoption (link, retry): the card's grace, its timeout and every card stream's count from now. */
static void adopt(mcast_enc_t *e, uint32_t now_ms)
{
    e->adopted = true;
    e->last_ok_ms = now_ms;
    e->adopted_ms = now_ms;
}

/* The later of a and b. */
static uint32_t latest(uint32_t a, uint32_t b)
{
    return later(a, b) ? a : b;
}

void mcast_enc_init(mcast_enc_t *e, uint16_t timeout_ms)
{
    memset(e, 0, sizeof *e);
    e->timeout_ms = timeout_ms;
}

void mcast_enc_apply(mcast_enc_t *e, const np_encsrc_t *r, uint32_t now_ms)
{
    const uint16_t had = e->card;
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        mcast_enc_stream_t *s = &e->s[i];
        const bool to_card = r->source[i] == NP_LAPTOP_SRC_ENCODER && s->source != NP_LAPTOP_SRC_ENCODER;
        s->source = r->source[i];
        if (to_card) {
            s->had = false;
            s->since_ms = now_ms;
            s->late_seen = false;
            s->unmapped = false;
        }
        s->health = s->source == NP_LAPTOP_SRC_ENCODER ? (s->had ? (uint8_t)NP_LAPTOP_HEALTH_OK
                                                                 : (uint8_t)NP_LAPTOP_HEALTH_WAITING)
                                                       : (uint8_t)NP_LAPTOP_HEALTH_OK;
    }
    e->card = r->encoder;
    e->ended = r->ended;
    e->fb_taken &= r->hub; /* the card took it (idle roles), it ended or went to the laptop: no hand-back */
    e->handing &= e->fb_taken;
    if (r->encoder & (uint16_t)~had) {
        e->adoptions++;
        e->last_change_ms = now_ms;
        e->last_ok_ms = now_ms; /* the timeout counts from here: the first frames take a few blocks */
    }
}

void mcast_enc_rule_in(const mcast_enc_t *e, uint16_t sent, uint16_t hub_feeds, uint16_t enc_feeds, uint8_t k,
                       bool laptop_on, bool laptop_present, uint16_t laptop_quiet, uint8_t moment, np_encsrc_in_t *in)
{
    memset(in, 0, sizeof *in);
    in->sent = sent;
    in->hub_feeds = hub_feeds;
    in->enc_feeds = enc_feeds;
    in->k = k;
    in->laptop_on = laptop_on;
    in->laptop_present = laptop_present;
    in->encoder = e->adopted;
    in->moment = moment;
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        uint8_t src = e->s[i].source;
        if (!(sent & bit) || (e->ended & bit)) {
            src = NP_LAPTOP_SRC_OFF;
        } else if (src == NP_LAPTOP_SRC_LAPTOP && (laptop_quiet & bit)) {
            src = NP_LAPTOP_SRC_NONE;
        } else if (src == NP_LAPTOP_SRC_OFF) {
            src = NP_LAPTOP_SRC_HUB; /* sent before any rule ran: the hub's (as before the card) */
        }
        in->now[i] = src;
    }
}

mcast_enc_link_event_t mcast_enc_link(mcast_enc_t *e, bool up, uint16_t boot_id, uint8_t state, uint32_t now_ms)
{
    if (!e->registered) {
        return MCAST_ENC_LINK_NONE;
    }
    const bool new_boot = boot_id != 0 && e->boot_id != 0 && boot_id != e->boot_id;
    if (up && e->up && new_boot) {
        e->restarts_seen++; /* the card restarted and came back at once: its frames decide (the timeout) */
    }
    if (boot_id != 0) {
        e->boot_id = boot_id;
    }
    e->state = state;
    if (!up || new_boot) {
        e->stalled = false;
    }
    e->up = up;
    if (up && !e->adopted && !e->stalled) {
        adopt(e, now_ms);
        return MCAST_ENC_LINK_ADOPT;
    }
    if (!up && e->adopted) {
        e->adopted = false;
        e->losses++;
        e->last_change_ms = now_ms;
        return MCAST_ENC_LINK_LOSE;
    }
    return MCAST_ENC_LINK_NONE;
}

mcast_enc_link_event_t mcast_enc_unregister(mcast_enc_t *e, uint32_t now_ms)
{
    const bool was = e->adopted;
    e->registered = false;
    e->up = false;
    e->adopted = false;
    e->stalled = false;
    if (was) {
        e->losses++;
        e->last_change_ms = now_ms;
        return MCAST_ENC_LINK_LOSE;
    }
    return MCAST_ENC_LINK_NONE;
}

void mcast_enc_frame(mcast_enc_t *e, int i, mcast_enc_frame_result_t r, bool restart, uint32_t now_ms)
{
    if (i < 0 || i >= MCAST_ENC_STREAMS) {
        return;
    }
    mcast_enc_stream_t *s = &e->s[i];
    s->restarts += restart ? 1u : 0u;
    switch (r) {
    case MCAST_ENC_FRAME_QUEUED:
        s->packets++;
        s->had = true;
        s->unmapped = false;
        s->last_ok_ms = now_ms;
        e->last_ok_ms = now_ms;
        break;
    case MCAST_ENC_FRAME_LATE:
        s->late++;
        s->late_seen = true;
        s->last_late_ms = now_ms;
        break;
    case MCAST_ENC_FRAME_UNMAPPED:
        s->dropped++;
        s->unmapped = true;
        break;
    default:
        s->dropped++;
        break;
    }
}

void mcast_enc_sound(mcast_enc_t *e, uint16_t sound, uint32_t now_ms)
{
    const uint16_t woke = (uint16_t)(sound & ~e->sound);
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        if (woke & (1u << i)) {
            e->s[i].sound_ms = now_ms;
        }
    }
    if (!(e->sound & e->card) && (sound & e->card)) {
        e->awake_ms = now_ms;
    }
    e->sound = sound;
}

bool mcast_enc_tick(mcast_enc_t *e, uint32_t now_ms)
{
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        mcast_enc_stream_t *s = &e->s[i];
        if (s->source != NP_LAPTOP_SRC_ENCODER) {
            s->health = NP_LAPTOP_HEALTH_OK;
            continue;
        }
        if (s->late_seen && since(now_ms, s->last_late_ms) > MCAST_ENC_LATE_WINDOW_MS) {
            s->late_seen = false;
        }
        uint32_t ref = latest(s->had ? s->last_ok_ms : s->since_ms, s->sound_ms);
        ref = latest(ref, e->adopted_ms); /* an adoption's grace */
        if (e->excused) {
            ref = latest(ref, e->excused_ms); /* the hub's own stall is not the card's */
        }
        if ((e->sound & (1u << i)) && since(now_ms, ref) > e->timeout_ms) {
            s->health = s->unmapped ? (uint8_t)NP_LAPTOP_HEALTH_UNMAPPED : (uint8_t)NP_LAPTOP_HEALTH_MISSING;
        } else if (!s->had) {
            s->health = NP_LAPTOP_HEALTH_WAITING;
        } else if (e->state == 2) {
            s->health = NP_LAPTOP_HEALTH_OVERLOAD;
        } else if (s->late_seen) {
            s->health = NP_LAPTOP_HEALTH_LATE;
        } else {
            s->health = NP_LAPTOP_HEALTH_OK;
        }
    }
    uint32_t ref = latest(latest(e->awake_ms, e->last_ok_ms), e->adopted_ms);
    if (e->excused) {
        ref = latest(ref, e->excused_ms);
    }
    if (e->adopted && (e->card & e->sound) != 0 && since(now_ms, ref) > e->timeout_ms) {
        e->adopted = false; /* up, but nothing usable comes: gone until a report down, or a new boot_id */
        e->stalled = true;
        e->losses++;
        e->last_change_ms = now_ms;
        return true;
    }
    return false;
}

void mcast_enc_excuse(mcast_enc_t *e, uint32_t now_ms)
{
    e->excused = true;
    e->excused_ms = now_ms;
    e->excuses++;
}

void mcast_enc_look(mcast_enc_t *e, uint32_t now_ms)
{
    if (e->looked && since(now_ms, e->looked_ms) > MCAST_ENC_LOOK_GAP_MS) {
        mcast_enc_excuse(e, now_ms);
    }
    e->looked = true;
    e->looked_ms = now_ms;
}

mcast_enc_link_event_t mcast_enc_retry(mcast_enc_t *e, bool idle, uint32_t now_ms)
{
    if (!e->registered || !e->up || e->adopted || !e->stalled || !idle ||
        since(now_ms, e->last_change_ms) < MCAST_ENC_RETRY_MS) {
        return MCAST_ENC_LINK_NONE;
    }
    e->stalled = false;
    adopt(e, now_ms);
    e->retries++;
    e->last_change_ms = now_ms;
    return MCAST_ENC_LINK_ADOPT;
}

bool mcast_enc_frame_ok(uint8_t stream, const uint8_t *data, uint16_t len, uint64_t pos)
{
    return stream >= 1 && stream <= MCAST_ENC_STREAMS && data != NULL && len >= 1 && len <= MCAST_ENC_PAYLOAD_MAX &&
           np_opus_frame_samples(data, len) == MCAST_ENC_FRAME && pos % MCAST_ENC_FRAME == 0;
}

bool mcast_enc_frame_ok_ch(uint8_t stream, const uint8_t *data, uint16_t len, uint64_t pos, bool stereo_ok)
{
    if (mcast_enc_frame_ok(stream, data, len, pos)) {
        return true;
    }
    return stereo_ok && stream >= 1 && stream <= MCAST_ENC_STREAMS && data != NULL && len >= 1 &&
           len <= MCAST_ENC_PAYLOAD_MAX && np_opus_frame_samples_ch(data, len, 2) == MCAST_ENC_FRAME &&
           pos % MCAST_ENC_FRAME == 0;
}

void mcast_enc_line(const mcast_enc_t *e, uint16_t sent, char *out, size_t cap)
{
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < MCAST_ENC_STREAMS && o + 1 < cap; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (!(sent & bit) && !(e->ended & bit)) {
            continue;
        }
        const mcast_enc_stream_t *s = &e->s[i];
        const char *name = (e->ended & bit) ? "ended" : np_laptop_source_name(s->source);
        int n;
        if (s->source == NP_LAPTOP_SRC_ENCODER && s->health != NP_LAPTOP_HEALTH_OK) {
            n = snprintf(out + o, cap - o, "%ss%d %s(%s)", o ? " " : "", i + 1, name, np_laptop_health_name(s->health));
        } else {
            n = snprintf(out + o, cap - o, "%ss%d %s", o ? " " : "", i + 1, name ? name : "?");
        }
        if (n < 0) {
            break;
        }
        o += (size_t)n < cap - o ? (size_t)n : cap - o - 1;
    }
}

void mcast_enc_rule_off_air(np_encsrc_in_t *in, uint16_t off_air)
{
    if (in->moment != NP_ENCSRC_BACK) {
        return;
    }
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        if ((off_air & in->sent) & (1u << i)) {
            in->now[i] = NP_LAPTOP_SRC_OFF;
        }
    }
}

uint16_t mcast_enc_asked(uint16_t card, uint16_t on_air, uint16_t has_channel)
{
    return (uint16_t)(card & on_air & has_channel);
}

void mcast_enc_fallback(uint16_t hub, uint16_t taken, uint8_t k, uint8_t first, mcast_enc_fallback_t *out)
{
    memset(out, 0, sizeof *out);
    taken &= hub;
    unsigned kept = 0, started = 0;
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (!(hub & bit)) {
            continue;
        }
        if (!(taken & bit)) {
            kept++; /* the hub sent it before the loss: it goes on */
            continue;
        }
        if (k != 0 && kept >= k) {
            out->end |= bit;
            continue;
        }
        kept++;
        if (first == 255u || started < first) {
            out->start |= bit;
            started++;
        } else {
            out->wait |= bit;
        }
    }
}

void mcast_enc_fallback_end(mcast_enc_t *e, uint16_t end)
{
    e->ended |= end;
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        if (end & (1u << i)) {
            e->s[i].source = NP_LAPTOP_SRC_OFF;
            e->s[i].health = NP_LAPTOP_HEALTH_OK;
        }
    }
    e->fb_taken &= (uint16_t)~end;
    e->handing &= (uint16_t)~end;
}

void mcast_enc_fallback_taken(mcast_enc_t *e, uint16_t taken)
{
    e->fb_taken |= taken;
    e->handing &= (uint16_t)~taken; /* taken again by a loss: asked anew at the next BACK */
}

void mcast_enc_handback_moment(mcast_enc_t *e, uint8_t moment)
{
    if (moment == NP_ENCSRC_PLAN) {
        e->fb_taken = 0;
        e->handing = 0;
    } else if (moment == NP_ENCSRC_LOST) {
        e->handing = 0;
    }
}

uint16_t mcast_enc_handback_begin(mcast_enc_t *e, uint16_t hub_sent, uint16_t card_feeds, uint32_t now_ms)
{
    if (!e->adopted) {
        return 0;
    }
    uint16_t ask = (uint16_t)(e->fb_taken & hub_sent & card_feeds & ~e->card & ~e->ended & ~e->handing);
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        if ((ask & (1u << i)) && e->s[i].source != NP_LAPTOP_SRC_HUB) {
            ask &= (uint16_t)~(1u << i);
        }
    }
    if (ask) {
        e->handing |= ask;
        e->handing_ms = now_ms;
    }
    return ask;
}

bool mcast_enc_handback_frame(mcast_enc_t *e, int i, uint32_t now_ms)
{
    if (i < 0 || i >= MCAST_ENC_STREAMS || !(e->handing & (1u << i))) {
        return false;
    }
    const uint16_t bit = (uint16_t)(1u << i);
    mcast_enc_stream_t *s = &e->s[i];
    s->source = NP_LAPTOP_SRC_ENCODER;
    s->had = false;
    s->since_ms = now_ms;
    s->late_seen = false;
    s->unmapped = false;
    s->health = NP_LAPTOP_HEALTH_WAITING;
    e->card |= bit;
    e->handing &= (uint16_t)~bit;
    e->fb_taken &= (uint16_t)~bit;
    e->handbacks++;
    e->last_change_ms = now_ms;
    return true;
}

uint16_t mcast_enc_handback_expire(mcast_enc_t *e, uint32_t now_ms)
{
    if (!e->handing || since(now_ms, e->handing_ms) <= MCAST_ENC_HANDBACK_MS) {
        return 0;
    }
    const uint16_t failed = e->handing;
    e->handing = 0;
    e->handback_fails += (uint32_t)__builtin_popcount(failed);
    return failed;
}

uint32_t mcast_enc_send_offset_us(uint32_t nominal_us, uint32_t card_budget_us)
{
    return nominal_us + card_budget_us;
}

uint16_t mcast_enc_presentation_ms(uint16_t t_ms, uint32_t send_offset_us)
{
    const uint32_t o_ms = (send_offset_us + 500u) / 1000u;
    return t_ms > o_ms ? (uint16_t)(t_ms - o_ms) : 0;
}

void mcast_enc_hist_init(mcast_enc_hist_t *h)
{
    for (unsigned k = 0; k < MCAST_ENC_HIST; k++) {
        h->end[k] = UINT32_MAX; /* no block ends there (the first slot would take end 0) */
        h->t_us[k] = 0;
    }
}

void mcast_enc_hist_put(mcast_enc_hist_t *h, uint32_t end, uint32_t t_us)
{
    const unsigned k = (end / MCAST_ENC_BLOCK) % MCAST_ENC_HIST;
    h->t_us[k] = t_us;
    h->end[k] = end;
}

bool mcast_enc_hist_get(const mcast_enc_hist_t *h, uint32_t end, uint32_t *t_us)
{
    const unsigned k = (end / MCAST_ENC_BLOCK) % MCAST_ENC_HIST;
    if (h->end[k] != end) {
        return false;
    }
    *t_us = h->t_us[k];
    return true;
}
