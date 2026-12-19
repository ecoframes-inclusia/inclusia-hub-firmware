/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Half-band 2:1 decimator, 48 kHz -> 24 kHz.
 *
 * Software reference / fallback for the S31 hardware ASRC (esp_asrc) path. 87-tap linear-phase
 * FIR designed by tools/dsp/design_halfband.py: passband 0-10.5 kHz ripple < 0.001 dB,
 * stopband >= 13.5 kHz attenuation > 84 dB. Only 22 multiplies per output sample (symmetric
 * taps, every other tap zero). Group delay: DSP_HB_DELAY input samples (43 = 0.9 ms at 48 kHz).
 *
 * One dsp_hb_decim_t per channel. State is streaming: blocks of any length may be fed; one
 * output sample is produced for every second input sample.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DSP_HB_TAPS  87
#define DSP_HB_DELAY ((DSP_HB_TAPS - 1) / 2)

typedef struct {
    float buf[2 * DSP_HB_TAPS]; /* each sample is stored twice so the window is always contiguous */
    uint32_t pos;               /* index of the newest sample, 0..DSP_HB_TAPS-1 */
    uint32_t phase;             /* 0/1: an output is produced when the phase returns to 0 */
} dsp_hb_decim_t;

void dsp_hb_decim_init(dsp_hb_decim_t *d);

/**
 * Decimate n_in samples read from in[0], in[in_stride], in[2*in_stride], ...
 * (in_stride = channel count to pick one channel out of interleaved data).
 * Writes the produced samples contiguously to out and returns how many were produced
 * (n_in / 2 when the phase is aligned, which is always the case for even block lengths).
 */
size_t dsp_hb_decim_process_f32(dsp_hb_decim_t *d, const float *in, size_t n_in, size_t in_stride, float *out);
size_t dsp_hb_decim_process_s16(dsp_hb_decim_t *d, const int16_t *in, size_t n_in, size_t in_stride,
                                int16_t *out);

#ifdef __cplusplus
}
#endif
