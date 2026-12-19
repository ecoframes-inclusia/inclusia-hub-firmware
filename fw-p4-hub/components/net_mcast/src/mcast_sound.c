/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Encode only what sounds: sharing and sleeping per 20 ms frame (mcast_sound.h). */
#include "mcast_sound.h"

#include <string.h>

static uint16_t sat_inc(uint16_t v)
{
    return v == UINT16_MAX ? v : (uint16_t)(v + 1u);
}

void mcast_sound_init(mcast_sound_t *t, bool on)
{
    memset(t, 0, sizeof *t);
    t->on = on;
    for (int i = 0; i < MCAST_SOUND_STREAMS; i++) {
        mcast_sound_reset(t, i);
    }
}

void mcast_sound_reset(mcast_sound_t *t, int i)
{
    if (i < 0 || i >= MCAST_SOUND_STREAMS) {
        return;
    }
    t->s[i] = (mcast_sound_stream_t){.cand = -1, .leader = -1};
}

bool mcast_sound_silent(const int16_t *x, size_t n, size_t stride)
{
    for (size_t k = 0; k < n; k++) {
        const int16_t v = x[k * stride];
        if (v > MCAST_SOUND_SILENT_MAX || v < -MCAST_SOUND_SILENT_MAX) {
            return false;
        }
    }
    return true;
}

bool mcast_sound_same(const int16_t *a, const int16_t *b, size_t n, size_t stride)
{
    if (a == b) {
        return true;
    }
    for (size_t k = 0; k < n; k++) {
        if (a[k * stride] != b[k * stride]) {
            return false;
        }
    }
    return true;
}

/* Stream i's action in this frame (its counters already updated); out[j] for j < i is decided. */
static mcast_sound_out_t decide(mcast_sound_t *t, int i, const mcast_sound_in_t *in, const mcast_sound_out_t *out)
{
    mcast_sound_stream_t *s = &t->s[i];
    mcast_sound_out_t o = {.action = MCAST_SOUND_ENCODE, .leader = -1};
    if (s->leader >= 0) {
        const int l = s->leader;
        if (in->same_as == l && out[l].action != MCAST_SOUND_FOLLOW) {
            o.action = MCAST_SOUND_FOLLOW; /* still the same frames */
            o.leader = (int8_t)l;
            return o;
        }
        s->leader = -1; /* the frames differ (or the leader stopped): its own encoder, caught up first */
        s->same = 0;
        s->cand = in->same_as;
        t->leaves++;
        o.action = MCAST_SOUND_PRIME;
        return o;
    }
    if (s->asleep) {
        if (in->silent) {
            o.action = MCAST_SOUND_SLEEP;
            return o;
        }
        s->asleep = false; /* the first frame with sound: encoded in this cycle */
        t->wakes++;
        o.woke = true;
        return o;
    }
    if (s->silent >= MCAST_SOUND_SLEEP_FRAMES) {
        s->asleep = true;
        t->sleeps++;
        o.action = MCAST_SOUND_SLEEP;
        return o;
    }
    if (s->cand >= 0 && s->same >= MCAST_SOUND_SHARE_FRAMES && out[s->cand].action != MCAST_SOUND_FOLLOW) {
        s->leader = s->cand;
        t->joins++;
        o.action = MCAST_SOUND_FOLLOW;
        o.leader = s->cand;
    }
    return o;
}

void mcast_sound_frame(mcast_sound_t *t, const mcast_sound_in_t *in, mcast_sound_out_t *out, int n)
{
    if (n > MCAST_SOUND_STREAMS) {
        n = MCAST_SOUND_STREAMS;
    }
    t->with_sound = t->shared = t->asleep = 0;
    for (int i = 0; i < n; i++) {
        out[i] = (mcast_sound_out_t){.action = MCAST_SOUND_ENCODE, .leader = -1};
        mcast_sound_stream_t *s = &t->s[i];
        if (!in[i].on) {
            mcast_sound_reset(t, i);
            continue;
        }
        if (!t->on) {
            t->with_sound++;
            continue;
        }
        s->silent = in[i].silent ? sat_inc(s->silent) : 0;
        const int8_t same = in[i].same_as >= 0 && in[i].same_as < i && in[in[i].same_as].on ? in[i].same_as : -1;
        if (same >= 0 && same == s->cand) {
            s->same = sat_inc(s->same);
        } else {
            s->cand = same;
            s->same = same >= 0 ? 1u : 0u;
        }
        mcast_sound_in_t x = in[i];
        x.same_as = same;
        out[i] = decide(t, i, &x, out);
        switch (out[i].action) {
        case MCAST_SOUND_FOLLOW:
            t->shared++;
            break;
        case MCAST_SOUND_SLEEP:
            t->asleep++;
            break;
        default:
            t->with_sound++;
            break;
        }
    }
    for (int i = 0; i < n; i++) {
        t->s[i].last = in[i].on ? out[i].action : MCAST_SOUND_ENCODE;
    }
}

uint8_t mcast_sound_state(const mcast_sound_t *t, int i)
{
    if (i < 0 || i >= MCAST_SOUND_STREAMS) {
        return MCAST_SOUND_STATE_OFF;
    }
    switch (t->s[i].last) {
    case MCAST_SOUND_FOLLOW:
        return MCAST_SOUND_STATE_SHARED;
    case MCAST_SOUND_SLEEP:
        return MCAST_SOUND_STATE_ASLEEP;
    default:
        return MCAST_SOUND_STATE_ACTIVE;
    }
}
