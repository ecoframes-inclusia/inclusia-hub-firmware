/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Sample format helpers.
 *
 * Float full scale is [-1, 1). s16 full scale is 32768. An "I2S 32-bit slot" holds a 24-bit
 * sample left-justified (bits 31..8), which is how 24/32-bit I2S and UAC data arrive.
 * All float -> integer conversions round to nearest and saturate.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dsp_s16_to_f32(const int16_t *in, float *out, size_t n);
void dsp_f32_to_s16(const float *in, int16_t *out, size_t n);

int32_t dsp_s16_to_slot32(int16_t s);
/** Rounds the 32-bit slot to 16 bits (saturating). */
int16_t dsp_slot32_to_s16(int32_t slot);

void dsp_s16_to_slot32_block(const int16_t *in, int32_t *out, size_t n);
void dsp_slot32_to_s16_block(const int32_t *in, int16_t *out, size_t n);
/** Float to 24-bit left-justified slot. */
void dsp_f32_to_slot32_block(const float *in, int32_t *out, size_t n);
/** 24-bit left-justified slot to float (the low 8 bits are ignored). */
void dsp_slot32_to_f32_block(const int32_t *in, float *out, size_t n);

/** Split interleaved frames into per-channel buffers: out[ch][i] = in[i * channels + ch]. */
void dsp_deinterleave_s16(const int16_t *in, size_t frames, unsigned channels, int16_t *const out[]);
void dsp_interleave_s16(const int16_t *const in[], size_t frames, unsigned channels, int16_t *out);
void dsp_deinterleave_f32(const float *in, size_t frames, unsigned channels, float *const out[]);
void dsp_interleave_f32(const float *const in[], size_t frames, unsigned channels, float *out);

#ifdef __cplusplus
}
#endif
