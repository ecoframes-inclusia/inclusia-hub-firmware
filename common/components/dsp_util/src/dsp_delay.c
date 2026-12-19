/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "dsp_delay.h"

#include <math.h>
#include <string.h>

bool dsp_delay_init(dsp_delay_t *d, int16_t *storage, uint32_t capacity_frames, unsigned channels,
                    uint32_t initial_delay_frames, uint32_t xfade_frames)
{
    if (d == NULL || storage == NULL || capacity_frames < 2 || channels == 0 ||
        initial_delay_frames >= capacity_frames) {
        return false;
    }
    memset(storage, 0, (size_t)capacity_frames * channels * sizeof(int16_t));
    d->buf = storage;
    d->capacity = capacity_frames;
    d->channels = channels;
    d->wpos = 0;
    d->delay = initial_delay_frames;
    d->target = initial_delay_frames;
    d->pending = initial_delay_frames;
    d->xfade_len = xfade_frames;
    d->xfade_pos = 0;
    d->fading = false;
    d->has_pending = false;
    return true;
}

static void start_fade(dsp_delay_t *d, uint32_t to)
{
    if (to == d->delay) {
        return;
    }
    if (d->xfade_len == 0) {
        d->delay = to;
        d->target = to;
        return;
    }
    d->target = to;
    d->xfade_pos = 0;
    d->fading = true;
}

bool dsp_delay_set(dsp_delay_t *d, uint32_t delay_frames)
{
    if (delay_frames >= d->capacity) {
        return false;
    }
    if (d->fading) {
        d->pending = delay_frames;
        d->has_pending = delay_frames != d->target;
    } else {
        start_fade(d, delay_frames);
    }
    return true;
}

uint32_t dsp_delay_get(const dsp_delay_t *d)
{
    if (d->has_pending) {
        return d->pending;
    }
    return d->fading ? d->target : d->delay;
}

static inline const int16_t *tap(const dsp_delay_t *d, uint32_t delay)
{
    uint32_t r = d->wpos >= delay ? d->wpos - delay : d->wpos + d->capacity - delay;
    return &d->buf[(size_t)r * d->channels];
}

void dsp_delay_process_s16(dsp_delay_t *d, const int16_t *in, int16_t *out, size_t frames)
{
    const uint32_t ch = d->channels;
    for (size_t f = 0; f < frames; f++) {
        memcpy(&d->buf[(size_t)d->wpos * ch], &in[f * ch], ch * sizeof(int16_t));

        if (!d->fading) {
            memcpy(&out[f * ch], tap(d, d->delay), ch * sizeof(int16_t));
        } else {
            const int16_t *a = tap(d, d->delay);
            const int16_t *b = tap(d, d->target);
            float g = (float)(d->xfade_pos + 1) / (float)(d->xfade_len + 1);
            for (uint32_t c = 0; c < ch; c++) {
                float v = (1.0f - g) * (float)a[c] + g * (float)b[c];
                out[f * ch + c] = (int16_t)lrintf(v);
            }
            if (++d->xfade_pos >= d->xfade_len) {
                d->delay = d->target;
                d->fading = false;
                if (d->has_pending) {
                    d->has_pending = false;
                    start_fade(d, d->pending);
                }
            }
        }

        if (++d->wpos == d->capacity) {
            d->wpos = 0;
        }
    }
}
