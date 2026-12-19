/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "dsp_meter.h"

#include <math.h>

float dsp_lin_to_dbfs(float lin)
{
    if (!(lin > 1e-6f)) { /* also catches NaN */
        return DSP_DBFS_FLOOR;
    }
    float db = 20.0f * log10f(lin);
    return db < DSP_DBFS_FLOOR ? DSP_DBFS_FLOOR : db;
}

float dsp_dbfs_to_lin(float dbfs)
{
    return powf(10.0f, dbfs / 20.0f);
}

void dsp_meter_init(dsp_meter_t *m, uint32_t sample_rate, uint32_t hold_ms, float decay_db_per_s)
{
    m->sample_rate = sample_rate;
    m->hold_samples = (uint32_t)(((uint64_t)sample_rate * hold_ms) / 1000u);
    m->decay_db_per_s = decay_db_per_s;
    dsp_meter_reset(m);
}

void dsp_meter_reset(dsp_meter_t *m)
{
    m->peak_dbfs = DSP_DBFS_FLOOR;
    m->rms_dbfs = DSP_DBFS_FLOOR;
    m->hold_dbfs = DSP_DBFS_FLOOR;
    m->hold_age = 0;
    m->clips = 0;
}

static void finish_block(dsp_meter_t *m, float peak, float sumsq, size_t frames)
{
    m->peak_dbfs = dsp_lin_to_dbfs(peak);
    m->rms_dbfs = frames ? dsp_lin_to_dbfs(sqrtf(sumsq / (float)frames)) : DSP_DBFS_FLOOR;

    if (m->peak_dbfs >= m->hold_dbfs) {
        m->hold_dbfs = m->peak_dbfs;
        m->hold_age = 0;
        return;
    }
    uint32_t prev_age = m->hold_age;
    m->hold_age += (uint32_t)frames;
    if (m->hold_age > m->hold_samples && m->sample_rate) {
        /* Decay only for the part of this block that lies after the hold time. */
        uint32_t decaying = m->hold_age - (prev_age > m->hold_samples ? prev_age : m->hold_samples);
        m->hold_dbfs -= m->decay_db_per_s * (float)decaying / (float)m->sample_rate;
        if (m->hold_dbfs < m->peak_dbfs) {
            m->hold_dbfs = m->peak_dbfs;
        }
    }
}

void dsp_meter_process_f32(dsp_meter_t *m, const float *x, size_t frames, size_t stride)
{
    float peak = 0.0f, sumsq = 0.0f;
    for (size_t i = 0; i < frames; i++) {
        float v = x[i * stride];
        float a = fabsf(v);
        if (a > peak) {
            peak = a;
        }
        if (a >= 1.0f) {
            m->clips++;
        }
        sumsq += v * v;
    }
    finish_block(m, peak, sumsq, frames);
}

void dsp_meter_process_s16(dsp_meter_t *m, const int16_t *x, size_t frames, size_t stride)
{
    int32_t peak = 0;
    float sumsq = 0.0f;
    for (size_t i = 0; i < frames; i++) {
        int32_t v = x[i * stride];
        int32_t a = v < 0 ? -v : v;
        if (a > peak) {
            peak = a;
        }
        if (v == INT16_MAX || v == INT16_MIN) {
            m->clips++;
        }
        float f = (float)v * (1.0f / 32768.0f);
        sumsq += f * f;
    }
    finish_block(m, (float)peak * (1.0f / 32768.0f), sumsq, frames);
}

void dsp_meter_process_s32(dsp_meter_t *m, const int32_t *x, size_t frames, size_t stride)
{
    float peak = 0.0f, sumsq = 0.0f;
    for (size_t i = 0; i < frames; i++) {
        int32_t v = x[i * stride];
        if (v >= 0x7FFFFF00 || v == INT32_MIN) {
            m->clips++;
        }
        float f = (float)v * (1.0f / 2147483648.0f);
        float a = fabsf(f);
        if (a > peak) {
            peak = a;
        }
        sumsq += f * f;
    }
    finish_block(m, peak, sumsq, frames);
}

void dsp_silence_init(dsp_silence_t *s, uint32_t sample_rate, float threshold_dbfs, uint32_t hold_ms)
{
    s->threshold_dbfs = threshold_dbfs;
    s->hold_samples = (uint32_t)(((uint64_t)sample_rate * hold_ms) / 1000u);
    s->below_samples = 0;
    s->silent = false;
}

bool dsp_silence_update(dsp_silence_t *s, float block_rms_dbfs, size_t frames)
{
    if (block_rms_dbfs < s->threshold_dbfs) {
        if (s->below_samples < UINT32_MAX - frames) {
            s->below_samples += (uint32_t)frames;
        }
        if (s->below_samples >= s->hold_samples) {
            s->silent = true;
        }
    } else {
        s->below_samples = 0;
        s->silent = false;
    }
    return s->silent;
}
