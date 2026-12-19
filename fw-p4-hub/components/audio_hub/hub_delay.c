/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_delay.h"

#include <math.h>
#include <string.h>

bool hub_delay_t_valid(uint32_t t_ms)
{
    return t_ms == 0 || (t_ms >= HUB_DELAY_MIN_MS && t_ms <= HUB_DELAY_MAX_MS);
}

bool hub_delay_latency_valid(uint32_t us)
{
    return us <= (uint32_t)HUB_DELAY_MAX_MS * 1000u;
}

void hub_delay_plan(hub_delay_plan_t *p, uint32_t t_ms, const uint32_t set_us[HUB_DELAY_PATHS],
                    const uint32_t est_us[HUB_DELAY_PATHS], uint32_t rate_hz)
{
    memset(p, 0, sizeof *p);
    p->t_ms = t_ms;
    for (int i = 0; i < HUB_DELAY_PATHS; i++) {
        p->latency_set[i] = set_us[i] != 0;
        p->latency_us[i] = p->latency_set[i] ? set_us[i] : est_us[i];
        if (t_ms == 0) {
            continue;
        }
        uint64_t t_us = (uint64_t)t_ms * 1000u;
        if (p->latency_us[i] >= t_us) {
            p->late_us[i] = (uint32_t)(p->latency_us[i] - t_us);
            continue;
        }
        uint64_t d_us = t_us - p->latency_us[i];
        p->delay_frames[i] = (uint32_t)((d_us * rate_hz + 500000u) / 1000000u);
        p->delay_us[i] = (uint32_t)(((uint64_t)p->delay_frames[i] * 1000000u + rate_hz / 2) / rate_hz);
    }
}

uint32_t hub_delay_capacity_frames(uint32_t rate_hz, uint32_t block_frames)
{
    return (uint32_t)((uint64_t)HUB_DELAY_MAX_MS * rate_hz / 1000u) + block_frames;
}

bool hub_delay_line_attach(hub_delay_line_t *l, int16_t *mem, uint32_t cap_frames, uint32_t ch)
{
    if (l == NULL || mem == NULL || cap_frames == 0 || ch == 0) {
        return false;
    }
    l->buf = mem;
    l->cap = cap_frames;
    l->ch = ch;
    l->wpos = 0;
    return true;
}

void hub_delay_line_write(hub_delay_line_t *l, const int16_t *in, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        uint32_t run = n - done;
        if (run > l->cap - l->wpos) {
            run = l->cap - l->wpos;
        }
        memcpy(&l->buf[(size_t)l->wpos * l->ch], &in[(size_t)done * l->ch], (size_t)run * l->ch * sizeof(int16_t));
        done += run;
        l->wpos += run;
        if (l->wpos == l->cap) {
            l->wpos = 0;
        }
    }
}

void hub_delay_reader_init(hub_delay_reader_t *rd, uint32_t delay_frames, uint32_t xfade_frames)
{
    memset(rd, 0, sizeof *rd);
    rd->delay = delay_frames;
    rd->target = delay_frames;
    rd->xfade_len = xfade_frames;
}

bool hub_delay_reader_set(hub_delay_reader_t *rd, uint32_t delay_frames)
{
    if (rd->fading) {
        return false;
    }
    if (delay_frames == rd->delay) {
        return true;
    }
    rd->target = delay_frames;
    if (rd->xfade_len == 0) {
        rd->delay = delay_frames;
        return true;
    }
    rd->xfade_pos = 0;
    rd->fading = true;
    return true;
}

bool hub_delay_reader_settled(const hub_delay_reader_t *rd)
{
    return !rd->fading;
}

uint32_t hub_delay_reader_delay(const hub_delay_reader_t *rd)
{
    return rd->target;
}

/* The frame `back` frames before frame `pos` of the ring (back <= cap). */
static inline uint32_t ring_back(const hub_delay_line_t *l, uint32_t pos, uint32_t back)
{
    return pos >= back ? pos - back : pos + l->cap - back;
}

static inline uint32_t clamp_delay(const hub_delay_line_t *l, uint32_t d, uint32_t n)
{
    uint32_t max = l->cap >= n ? l->cap - n : 0;
    return d > max ? max : d;
}

void hub_delay_line_read(const hub_delay_line_t *l, hub_delay_reader_t *rd, int16_t *out, uint32_t n)
{
    const uint32_t ch = l->ch;
    const uint32_t start = ring_back(l, l->wpos, n % l->cap); /* first frame of the last write */
    uint32_t pb = ring_back(l, start, clamp_delay(l, rd->target, n));
    if (!rd->fading) {
        uint32_t done = 0;
        while (done < n) {
            uint32_t run = n - done;
            if (run > l->cap - pb) {
                run = l->cap - pb;
            }
            memcpy(&out[(size_t)done * ch], &l->buf[(size_t)pb * ch], (size_t)run * ch * sizeof(int16_t));
            done += run;
            pb += run;
            if (pb == l->cap) {
                pb = 0;
            }
        }
        return;
    }
    uint32_t pa = ring_back(l, start, clamp_delay(l, rd->delay, n));
    for (uint32_t f = 0; f < n; f++) {
        const int16_t *b = &l->buf[(size_t)pb * ch];
        int16_t *o = &out[(size_t)f * ch];
        if (rd->fading) {
            const int16_t *a = &l->buf[(size_t)pa * ch];
            float g = (float)(rd->xfade_pos + 1) / (float)(rd->xfade_len + 1);
            for (uint32_t c = 0; c < ch; c++) {
                o[c] = (int16_t)lrintf((1.0f - g) * (float)a[c] + g * (float)b[c]);
            }
            if (++rd->xfade_pos >= rd->xfade_len) {
                rd->delay = rd->target;
                rd->fading = false;
            }
        } else {
            memcpy(o, b, ch * sizeof(int16_t));
        }
        if (++pa == l->cap) {
            pa = 0;
        }
        if (++pb == l->cap) {
            pb = 0;
        }
    }
}

bool hub_delay_line32_attach(hub_delay_line32_t *l, int32_t *mem, uint32_t cap_frames, uint32_t ch)
{
    if (l == NULL || mem == NULL || cap_frames == 0 || ch == 0) {
        return false;
    }
    l->buf = mem;
    l->cap = cap_frames;
    l->ch = ch;
    l->wpos = 0;
    return true;
}

void hub_delay_line32_write(hub_delay_line32_t *l, const int32_t *in, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        uint32_t run = n - done;
        if (run > l->cap - l->wpos) {
            run = l->cap - l->wpos;
        }
        memcpy(&l->buf[(size_t)l->wpos * l->ch], &in[(size_t)done * l->ch], (size_t)run * l->ch * sizeof(int32_t));
        done += run;
        l->wpos += run;
        if (l->wpos == l->cap) {
            l->wpos = 0;
        }
    }
}

/* The 32-bit lines' position helpers: as the 16-bit line's, for hub_delay_line32_t. */
static inline uint32_t ring_back32(const hub_delay_line32_t *l, uint32_t pos, uint32_t back)
{
    return pos >= back ? pos - back : pos + l->cap - back;
}

static inline uint32_t clamp_delay32(const hub_delay_line32_t *l, uint32_t d, uint32_t n)
{
    uint32_t max = l->cap >= n ? l->cap - n : 0;
    return d > max ? max : d;
}

/* a + (b - a) * g / 2^24, rounded, kept between a and b (g in 0..2^24). */
static inline int32_t fade32(int32_t a, int32_t b, int64_t g)
{
    const int64_t v = (int64_t)a + ((((int64_t)b - a) * g + (1 << 23)) >> 24);
    const int64_t lo = a < b ? a : b;
    const int64_t hi = a < b ? b : a;
    return (int32_t)(v < lo ? lo : v > hi ? hi : v);
}

void hub_delay_line32_read(const hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *out, uint32_t n)
{
    const uint32_t ch = l->ch;
    const uint32_t start = ring_back32(l, l->wpos, n % l->cap); /* first frame of the last write */
    uint32_t pb = ring_back32(l, start, clamp_delay32(l, rd->target, n));
    if (!rd->fading) {
        uint32_t done = 0;
        while (done < n) {
            uint32_t run = n - done;
            if (run > l->cap - pb) {
                run = l->cap - pb;
            }
            memcpy(&out[(size_t)done * ch], &l->buf[(size_t)pb * ch], (size_t)run * ch * sizeof(int32_t));
            done += run;
            pb += run;
            if (pb == l->cap) {
                pb = 0;
            }
        }
        return;
    }
    uint32_t pa = ring_back32(l, start, clamp_delay32(l, rd->delay, n));
    for (uint32_t f = 0; f < n; f++) {
        const int32_t *b = &l->buf[(size_t)pb * ch];
        int32_t *o = &out[(size_t)f * ch];
        if (rd->fading) {
            const int32_t *a = &l->buf[(size_t)pa * ch];
            /* the 16-bit line's weight (pos + 1) / (len + 1), in Q24: one division a frame */
            const int64_t g = (int64_t)((((uint64_t)rd->xfade_pos + 1u) << 24) / ((uint64_t)rd->xfade_len + 1u));
            for (uint32_t c = 0; c < ch; c++) {
                o[c] = fade32(a[c], b[c], g);
            }
            if (++rd->xfade_pos >= rd->xfade_len) {
                rd->delay = rd->target;
                rd->fading = false;
            }
        } else {
            memcpy(o, b, ch * sizeof(int32_t));
        }
        if (++pa == l->cap) {
            pa = 0;
        }
        if (++pb == l->cap) {
            pb = 0;
        }
    }
}

uint32_t hub_delay_line_spans(const hub_delay_line_t *l, uint32_t n, int16_t **first, int16_t **second)
{
    const uint32_t room = l->cap - l->wpos;
    *first = &l->buf[(size_t)l->wpos * l->ch];
    if (n <= room) {
        *second = NULL;
        return n;
    }
    *second = l->buf;
    return room;
}

void hub_delay_line_commit(hub_delay_line_t *l, uint32_t n)
{
    l->wpos += n;
    if (l->wpos >= l->cap) {
        l->wpos -= l->cap;
    }
}

uint32_t hub_delay_line32_spans(const hub_delay_line32_t *l, uint32_t n, int32_t **first, int32_t **second)
{
    const uint32_t room = l->cap - l->wpos;
    *first = &l->buf[(size_t)l->wpos * l->ch];
    if (n <= room) {
        *second = NULL;
        return n;
    }
    *second = l->buf;
    return room;
}

void hub_delay_line32_commit(hub_delay_line32_t *l, uint32_t n)
{
    l->wpos += n;
    if (l->wpos >= l->cap) {
        l->wpos -= l->cap;
    }
}

/* Half a frame: a TDM bus's 4 slots as 4 word moves (no memcpy call a frame), another width by memcpy. */
static inline void copy_half(int32_t *o, const int32_t *s, uint32_t half, size_t bytes)
{
    if (half == 4) {
        o[0] = s[0];
        o[1] = s[1];
        o[2] = s[2];
        o[3] = s[3];
    } else {
        memcpy(o, s, bytes);
    }
}

void hub_delay_line32_read_split(const hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *out0, int32_t *out1,
                                 uint32_t n)
{
    const uint32_t ch = l->ch;
    const uint32_t half = ch / 2;
    const size_t half_bytes = (size_t)half * sizeof(int32_t);
    const uint32_t start = ring_back32(l, l->wpos, n % l->cap);
    uint32_t pb = ring_back32(l, start, clamp_delay32(l, rd->target, n));
    if (!rd->fading) {
        for (uint32_t f = 0; f < n; f++) {
            const int32_t *b = &l->buf[(size_t)pb * ch];
            copy_half(&out0[(size_t)f * half], b, half, half_bytes);
            copy_half(&out1[(size_t)f * half], b + half, half, half_bytes);
            if (++pb == l->cap) {
                pb = 0;
            }
        }
        return;
    }
    uint32_t pa = ring_back32(l, start, clamp_delay32(l, rd->delay, n));
    for (uint32_t f = 0; f < n; f++) {
        const int32_t *b = &l->buf[(size_t)pb * ch];
        int32_t *o0 = &out0[(size_t)f * half];
        int32_t *o1 = &out1[(size_t)f * half];
        if (rd->fading) {
            const int32_t *a = &l->buf[(size_t)pa * ch];
            const int64_t g = (int64_t)((((uint64_t)rd->xfade_pos + 1u) << 24) / ((uint64_t)rd->xfade_len + 1u));
            for (uint32_t c = 0; c < half; c++) {
                o0[c] = fade32(a[c], b[c], g);
                o1[c] = fade32(a[half + c], b[half + c], g);
            }
            if (++rd->xfade_pos >= rd->xfade_len) {
                rd->delay = rd->target;
                rd->fading = false;
            }
        } else {
            copy_half(o0, b, half, half_bytes);
            copy_half(o1, b + half, half, half_bytes);
        }
        if (++pa == l->cap) {
            pa = 0;
        }
        if (++pb == l->cap) {
            pb = 0;
        }
    }
}

void hub_delay_line32_read_4_2(const hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *out0, int32_t *out1,
                               uint32_t n)
{
    const uint32_t ch = l->ch;
    const uint32_t start = ring_back32(l, l->wpos, n % l->cap);
    uint32_t pb = ring_back32(l, start, clamp_delay32(l, rd->target, n));
    uint32_t pa = rd->fading ? ring_back32(l, start, clamp_delay32(l, rd->delay, n)) : 0;
    for (uint32_t f = 0; f < n; f++) {
        const int32_t *b = &l->buf[(size_t)pb * ch];
        int32_t *o0 = &out0[(size_t)f * 4u];
        int32_t *o1 = &out1[(size_t)f * 4u];
        if (rd->fading) {
            const int32_t *a = &l->buf[(size_t)pa * ch];
            const int64_t g = (int64_t)((((uint64_t)rd->xfade_pos + 1u) << 24) / ((uint64_t)rd->xfade_len + 1u));
            for (uint32_t c = 0; c < 4u; c++) {
                o0[c] = fade32(a[c], b[c], g);
            }
            o1[0] = fade32(a[4], b[4], g);
            o1[1] = fade32(a[5], b[5], g);
            if (++rd->xfade_pos >= rd->xfade_len) {
                rd->delay = rd->target;
                rd->fading = false;
            }
        } else {
            o0[0] = b[0];
            o0[1] = b[1];
            o0[2] = b[2];
            o0[3] = b[3];
            o1[0] = b[4];
            o1[1] = b[5];
        }
        if (++pa == l->cap) {
            pa = 0;
        }
        if (++pb == l->cap) {
            pb = 0;
        }
    }
}

void hub_delay_line32_read_pair(const hub_delay_line32_t *l, hub_delay_reader_t *rd, uint32_t c0, uint32_t c1,
                                int32_t *out, uint32_t stride, uint32_t o0, uint32_t o1, uint32_t n)
{
    const uint32_t ch = l->ch;
    const uint32_t start = ring_back32(l, l->wpos, n % l->cap);
    uint32_t pb = ring_back32(l, start, clamp_delay32(l, rd->target, n));
    uint32_t pa = rd->fading ? ring_back32(l, start, clamp_delay32(l, rd->delay, n)) : 0;
    for (uint32_t f = 0; f < n; f++) {
        const int32_t *b = &l->buf[(size_t)pb * ch];
        int32_t *o = &out[(size_t)f * stride];
        if (rd->fading) {
            const int32_t *a = &l->buf[(size_t)pa * ch];
            const int64_t g = (int64_t)((((uint64_t)rd->xfade_pos + 1u) << 24) / ((uint64_t)rd->xfade_len + 1u));
            o[o0] = fade32(a[c0], b[c0], g);
            o[o1] = fade32(a[c1], b[c1], g);
            if (++rd->xfade_pos >= rd->xfade_len) {
                rd->delay = rd->target;
                rd->fading = false;
            }
        } else {
            o[o0] = b[c0];
            o[o1] = b[c1];
        }
        if (++pa == l->cap) {
            pa = 0;
        }
        if (++pb == l->cap) {
            pb = 0;
        }
    }
}

uint32_t hub_delay_input_us(uint32_t target_ms, uint32_t block_frames, uint32_t rate_hz)
{
    if (rate_hz == 0) {
        return target_ms * 1000u;
    }
    return target_ms * 1000u + (uint32_t)((uint64_t)block_frames * 1000000u / rate_hz);
}

uint32_t hub_delay_est_with_input(uint32_t est_us, uint32_t input_us)
{
    uint32_t rest = est_us > HUB_DELAY_INPUT_EST_US ? est_us - HUB_DELAY_INPUT_EST_US : 0;
    return rest + input_us;
}

uint32_t hub_delay_with_dma(uint32_t us, uint32_t dma_blocks, uint32_t block_us)
{
    if (us == 0 || dma_blocks <= HUB_DELAY_DMA_EST_BLOCKS) {
        return us;
    }
    return us + (dma_blocks - HUB_DELAY_DMA_EST_BLOCKS) * block_us;
}
