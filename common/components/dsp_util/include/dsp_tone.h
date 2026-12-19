/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Test-signal generators.
 *
 *  - dsp_sine_t   continuous sine (32-bit phase accumulator, exact long-term frequency)
 *  - dsp_beep_t   sync beep: a tone burst every period_ms, sample-accurate, for the flash+beep
 *                 latency measurement (study p.13). Each burst starts at cosine phase with a
 *                 raised-cosine ramp, so the first sample of every burst is non-zero and the
 *                 onset is well defined.
 *  - dsp_idtone_t per-stream identification: stream n (0-based) plays n+1 short beeps at a
 *                 stream-specific pitch, then a pause (e.g. 1 beep = INT, 2 = EL, 3 = AD, 4 = KIDS).
 *
 * The fill functions write (not mix) `frames` samples at out[0], out[stride], ...
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t phase;
    uint32_t inc;
    float amp;
} dsp_sine_t;

void dsp_sine_init(dsp_sine_t *s, float freq_hz, float amp_dbfs, uint32_t sample_rate);
void dsp_sine_fill_f32(dsp_sine_t *s, float *out, size_t frames, size_t stride);
void dsp_sine_fill_s16(dsp_sine_t *s, int16_t *out, size_t frames, size_t stride);

typedef struct {
    uint32_t period;     /* samples */
    uint32_t on_len;     /* samples of tone per period */
    uint32_t ramp_len;   /* samples of raised-cosine ramp at each edge */
    uint32_t pos;        /* position within the period */
    uint32_t inc;        /* phase increment */
    float amp;
} dsp_beep_t;

void dsp_beep_init(dsp_beep_t *b, float freq_hz, float amp_dbfs, uint32_t beep_ms, uint32_t period_ms,
                   uint32_t ramp_us, uint32_t sample_rate);
void dsp_beep_fill_f32(dsp_beep_t *b, float *out, size_t frames, size_t stride);
void dsp_beep_fill_s16(dsp_beep_t *b, int16_t *out, size_t frames, size_t stride);

typedef struct {
    uint32_t cycle;      /* samples per repetition */
    uint32_t slot;       /* samples per beep+gap slot */
    uint32_t on_len;     /* samples of tone per slot */
    uint32_t ramp_len;
    uint32_t count;      /* beeps per cycle (stream index + 1) */
    uint32_t pos;
    uint32_t inc;
    float amp;
} dsp_idtone_t;

/** Pitch used for stream n: 440 Hz * (1 + n/2) -> 440, 660, 880, 1100, ... */
float dsp_idtone_freq(unsigned stream);

/** stream: 0..7. Defaults: 120 ms beeps, 120 ms gaps, 3 s cycle. */
void dsp_idtone_init(dsp_idtone_t *t, unsigned stream, float amp_dbfs, uint32_t sample_rate);
void dsp_idtone_fill_f32(dsp_idtone_t *t, float *out, size_t frames, size_t stride);
void dsp_idtone_fill_s16(dsp_idtone_t *t, int16_t *out, size_t frames, size_t stride);

#ifdef __cplusplus
}
#endif
