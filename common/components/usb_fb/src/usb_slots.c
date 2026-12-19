/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_slots - the laptop's packet slots, counted without the handler's jitter (usb_slots.h).
 */
#include "usb_slots.h"

#include <string.h>

#define VOTE_HALVE 256u /* the phase votes are halved when one reaches this: about the last 64 ms at 250 us */

void usb_slots_start(usb_slots_t *s, uint32_t interval, uint32_t sof_mod, uint32_t max_fill)
{
    memset(s, 0, sizeof *s);
    s->on = true;
    s->interval = interval == 0 ? 1u : interval > USB_SLOTS_MAX_PHASE ? USB_SLOTS_MAX_PHASE : interval;
    s->sof_mod = sof_mod ? sof_mod : 16384u;
    s->max_fill = max_fill ? max_fill : 1u;
}

/* The slot of (micro)frame uf at phase p (p < interval): floor((uf - p) / interval), -1 before the phase. */
static int64_t slot_of(const usb_slots_t *s, uint64_t uf, uint32_t p)
{
    return uf >= p ? (int64_t)((uf - p) / s->interval) : -1;
}

/* One handler at phase ph: the host's phase is the most frequent one (ties keep the current one). */
static void vote(usb_slots_t *s, uint32_t ph)
{
    if (++s->votes[ph] >= VOTE_HALVE) {
        for (uint32_t i = 0; i < s->interval; i++) {
            s->votes[i] = (uint16_t)(s->votes[i] / 2u);
        }
    }
    for (uint32_t i = 0; i < s->interval; i++) {
        if (s->votes[i] > s->votes[s->phase]) {
            s->phase = i;
        }
    }
}

uint32_t usb_slots_packet(usb_slots_t *s, uint32_t sof_now, uint32_t tick_fills)
{
    if (!s->on) {
        return 0;
    }
    sof_now %= s->sof_mod;
    s->concealed += (uint32_t)(tick_fills - s->tick_fills);
    s->tick_fills = tick_fills;
    if (s->packets == 0) {
        s->last_sof = sof_now;
        s->packets = 1;
        s->votes[0] = 1; /* the phases count from this handler's (micro)frame */
        return 0;
    }
    const uint64_t uf_prev = s->uf;
    s->uf += (sof_now + s->sof_mod - s->last_sof) % s->sof_mod;
    s->last_sof = sof_now;
    vote(s, (uint32_t)(s->uf % s->interval));
    /* Both ends at the same phase, so a change of the phase never adds or loses a slot by itself. */
    s->slots += (uint64_t)(slot_of(s, s->uf, s->phase) - slot_of(s, uf_prev, s->phase));
    s->packets++;
    int64_t missing = (int64_t)s->slots + 1 - (int64_t)s->packets;
    if (missing < 0) {
        /* More packets than slots: the first handler was late enough to count its packet a slot later. */
        s->slots += (uint64_t)(-missing);
        s->rebases++;
        missing = 0;
    }
    int64_t confirmed = missing;
    for (uint32_t i = USB_SLOTS_CONFIRM - 1; i > 0; i--) {
        s->recent[i] = s->recent[i - 1];
        if (s->recent[i] < confirmed) {
            confirmed = s->recent[i];
        }
    }
    s->recent[0] = missing;
    if ((uint64_t)confirmed > s->missing) {
        s->missing = (uint32_t)confirmed;
    }
    if ((uint64_t)confirmed <= s->concealed) {
        s->ahead = (uint32_t)(s->concealed - (uint64_t)confirmed);
        return 0;
    }
    s->ahead = 0;
    const uint64_t n = (uint64_t)confirmed - s->concealed;
    s->concealed += n;
    if (n > s->max_fill) {
        s->paused += (uint32_t)n;
        s->pauses++;
        return 0;
    }
    s->filled += (uint32_t)n;
    return (uint32_t)n;
}
