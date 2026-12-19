/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "dsp_format.h"

#include <math.h>

static inline int16_t sat_s16(long v)
{
    if (v > INT16_MAX) {
        return INT16_MAX;
    }
    if (v < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)v;
}

void dsp_s16_to_f32(const int16_t *in, float *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[i] = (float)in[i] * (1.0f / 32768.0f);
    }
}

void dsp_f32_to_s16(const float *in, int16_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        float v = in[i] * 32768.0f;
        if (v >= 32767.0f) {
            out[i] = INT16_MAX;
        } else if (v <= -32768.0f) {
            out[i] = INT16_MIN;
        } else {
            out[i] = sat_s16(lrintf(v));
        }
    }
}

int32_t dsp_s16_to_slot32(int16_t s)
{
    return (int32_t)s * 65536;
}

int16_t dsp_slot32_to_s16(int32_t slot)
{
    /* Round half up: floor((slot + 2^15) / 2^16). C division truncates, so fix negatives. */
    int64_t x = (int64_t)slot + 0x8000;
    int64_t v = x / 65536;
    if (x < 0 && x % 65536 != 0) {
        v -= 1;
    }
    return sat_s16((long)v);
}

void dsp_s16_to_slot32_block(const int16_t *in, int32_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[i] = dsp_s16_to_slot32(in[i]);
    }
}

void dsp_slot32_to_s16_block(const int32_t *in, int16_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[i] = dsp_slot32_to_s16(in[i]);
    }
}

void dsp_f32_to_slot32_block(const float *in, int32_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        float v = in[i] * 8388608.0f;
        long s;
        if (v >= 8388607.0f) {
            s = 8388607;
        } else if (v <= -8388608.0f) {
            s = -8388608;
        } else {
            s = lrintf(v);
        }
        out[i] = (int32_t)s * 256;
    }
}

void dsp_slot32_to_f32_block(const int32_t *in, float *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        /* Keep the top 24 bits: divide by 256 with floor semantics via masking. */
        int32_t s24 = (in[i] - (int32_t)(in[i] & 0xFF)) / 256;
        out[i] = (float)s24 * (1.0f / 8388608.0f);
    }
}

void dsp_deinterleave_s16(const int16_t *in, size_t frames, unsigned channels, int16_t *const out[])
{
    for (size_t i = 0; i < frames; i++) {
        for (unsigned ch = 0; ch < channels; ch++) {
            out[ch][i] = in[i * channels + ch];
        }
    }
}

void dsp_interleave_s16(const int16_t *const in[], size_t frames, unsigned channels, int16_t *out)
{
    for (size_t i = 0; i < frames; i++) {
        for (unsigned ch = 0; ch < channels; ch++) {
            out[i * channels + ch] = in[ch][i];
        }
    }
}

void dsp_deinterleave_f32(const float *in, size_t frames, unsigned channels, float *const out[])
{
    for (size_t i = 0; i < frames; i++) {
        for (unsigned ch = 0; ch < channels; ch++) {
            out[ch][i] = in[i * channels + ch];
        }
    }
}

void dsp_interleave_f32(const float *const in[], size_t frames, unsigned channels, float *out)
{
    for (size_t i = 0; i < frames; i++) {
        for (unsigned ch = 0; ch < channels; ch++) {
            out[i * channels + ch] = in[ch][i];
        }
    }
}
