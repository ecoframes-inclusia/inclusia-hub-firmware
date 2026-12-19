/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "dsp_tone.h"

#include <math.h>

#include "dsp_meter.h"

#define PHASE_TO_RAD   (6.28318530717958647692f / 4294967296.0f)
#define PI_F           3.14159265358979323846f

static uint32_t phase_inc(float freq_hz, uint32_t sample_rate)
{
    if (sample_rate == 0 || freq_hz <= 0.0f) {
        return 0;
    }
    return (uint32_t)llrintf(freq_hz / (float)sample_rate * 4294967296.0f);
}

static uint32_t ms_to_samples(uint32_t ms, uint32_t sample_rate)
{
    return (uint32_t)(((uint64_t)sample_rate * ms) / 1000u);
}

static inline int16_t to_s16(float v)
{
    float s = v * 32768.0f;
    if (s >= 32767.0f) {
        return INT16_MAX;
    }
    if (s <= -32768.0f) {
        return INT16_MIN;
    }
    return (int16_t)lrintf(s);
}

/* Raised-cosine edge gain for sample i of a burst of on_len samples with ramp_len-sample edges.
 * Never zero inside the burst, so the first burst sample marks the onset. */
static float burst_gain(uint32_t i, uint32_t on_len, uint32_t ramp_len)
{
    uint32_t from_end = on_len - 1 - i;
    uint32_t e = i < from_end ? i : from_end;
    if (e >= ramp_len) {
        return 1.0f;
    }
    return 0.5f - 0.5f * cosf(PI_F * (float)(e + 1) / (float)(ramp_len + 1));
}

/* ---- sine ---- */

void dsp_sine_init(dsp_sine_t *s, float freq_hz, float amp_dbfs, uint32_t sample_rate)
{
    s->phase = 0;
    s->inc = phase_inc(freq_hz, sample_rate);
    s->amp = dsp_dbfs_to_lin(amp_dbfs);
}

static inline float sine_next(dsp_sine_t *s)
{
    float v = s->amp * sinf((float)s->phase * PHASE_TO_RAD);
    s->phase += s->inc;
    return v;
}

void dsp_sine_fill_f32(dsp_sine_t *s, float *out, size_t frames, size_t stride)
{
    for (size_t i = 0; i < frames; i++) {
        out[i * stride] = sine_next(s);
    }
}

void dsp_sine_fill_s16(dsp_sine_t *s, int16_t *out, size_t frames, size_t stride)
{
    for (size_t i = 0; i < frames; i++) {
        out[i * stride] = to_s16(sine_next(s));
    }
}

/* ---- sync beep ---- */

void dsp_beep_init(dsp_beep_t *b, float freq_hz, float amp_dbfs, uint32_t beep_ms, uint32_t period_ms,
                   uint32_t ramp_us, uint32_t sample_rate)
{
    b->period = ms_to_samples(period_ms, sample_rate);
    b->on_len = ms_to_samples(beep_ms, sample_rate);
    if (b->on_len > b->period) {
        b->on_len = b->period;
    }
    b->ramp_len = (uint32_t)(((uint64_t)sample_rate * ramp_us) / 1000000u);
    if (b->ramp_len > b->on_len / 2) {
        b->ramp_len = b->on_len / 2;
    }
    b->pos = 0;
    b->inc = phase_inc(freq_hz, sample_rate);
    b->amp = dsp_dbfs_to_lin(amp_dbfs);
}

static inline float beep_next(dsp_beep_t *b)
{
    float v = 0.0f;
    if (b->pos < b->on_len) {
        uint32_t phase = b->pos * b->inc; /* restarts at cosine phase every burst */
        v = b->amp * burst_gain(b->pos, b->on_len, b->ramp_len) * cosf((float)phase * PHASE_TO_RAD);
    }
    if (++b->pos >= b->period) {
        b->pos = 0;
    }
    return v;
}

void dsp_beep_fill_f32(dsp_beep_t *b, float *out, size_t frames, size_t stride)
{
    for (size_t i = 0; i < frames; i++) {
        out[i * stride] = beep_next(b);
    }
}

void dsp_beep_fill_s16(dsp_beep_t *b, int16_t *out, size_t frames, size_t stride)
{
    for (size_t i = 0; i < frames; i++) {
        out[i * stride] = to_s16(beep_next(b));
    }
}

/* ---- per-stream ID tones ---- */

float dsp_idtone_freq(unsigned stream)
{
    return 440.0f * (1.0f + 0.5f * (float)stream);
}

void dsp_idtone_init(dsp_idtone_t *t, unsigned stream, float amp_dbfs, uint32_t sample_rate)
{
    if (stream > 7) {
        stream = 7;
    }
    t->on_len = ms_to_samples(120, sample_rate);
    t->slot = 2 * t->on_len;
    t->cycle = ms_to_samples(3000, sample_rate);
    t->ramp_len = ms_to_samples(5, sample_rate);
    t->count = stream + 1;
    t->pos = 0;
    t->inc = phase_inc(dsp_idtone_freq(stream), sample_rate);
    t->amp = dsp_dbfs_to_lin(amp_dbfs);
}

static inline float idtone_next(dsp_idtone_t *t)
{
    float v = 0.0f;
    uint32_t slot_idx = t->slot ? t->pos / t->slot : 0;
    uint32_t within = t->slot ? t->pos % t->slot : 0;
    if (slot_idx < t->count && within < t->on_len) {
        uint32_t phase = within * t->inc;
        v = t->amp * burst_gain(within, t->on_len, t->ramp_len) * cosf((float)phase * PHASE_TO_RAD);
    }
    if (++t->pos >= t->cycle) {
        t->pos = 0;
    }
    return v;
}

void dsp_idtone_fill_f32(dsp_idtone_t *t, float *out, size_t frames, size_t stride)
{
    for (size_t i = 0; i < frames; i++) {
        out[i * stride] = idtone_next(t);
    }
}

void dsp_idtone_fill_s16(dsp_idtone_t *t, int16_t *out, size_t frames, size_t stride)
{
    for (size_t i = 0; i < frames; i++) {
        out[i * stride] = to_s16(idtone_next(t));
    }
}
