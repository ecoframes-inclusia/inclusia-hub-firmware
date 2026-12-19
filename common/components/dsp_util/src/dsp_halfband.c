/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "dsp_halfband.h"

#include <math.h>
#include <string.h>

#include "dsp_halfband_coeffs.h"

_Static_assert(DSP_HB_TAPS == DSP_HB_TAPS_GEN, "regenerate dsp_halfband_coeffs.h or update DSP_HB_TAPS");
_Static_assert(DSP_HB_NCOEFFS_GEN == (DSP_HB_DELAY + 1) / 2, "unexpected half-band coefficient count");

void dsp_hb_decim_init(dsp_hb_decim_t *d)
{
    memset(d, 0, sizeof(*d));
}

/* Push one sample; returns 1 and writes *y when an output sample is due. */
static inline int push(dsp_hb_decim_t *d, float x, float *y)
{
    uint32_t pos = d->pos + 1;
    if (pos == DSP_HB_TAPS) {
        pos = 0;
    }
    d->pos = pos;
    d->buf[pos] = x;
    d->buf[pos + DSP_HB_TAPS] = x;
    d->phase ^= 1u;
    if (d->phase != 0) {
        return 0;
    }
    /* w[k] = sample k positions back from the newest one. */
    const float *w = &d->buf[pos + DSP_HB_TAPS];
    float acc = 0.5f * w[-(int)DSP_HB_DELAY];
    for (int m = 0; m < DSP_HB_NCOEFFS_GEN; m++) {
        int o = 2 * m + 1;
        acc += DSP_HB_COEFFS_GEN[m] * (w[-(DSP_HB_DELAY - o)] + w[-(DSP_HB_DELAY + o)]);
    }
    *y = acc;
    return 1;
}

size_t dsp_hb_decim_process_f32(dsp_hb_decim_t *d, const float *in, size_t n_in, size_t in_stride, float *out)
{
    size_t n_out = 0;
    for (size_t i = 0; i < n_in; i++) {
        float y;
        if (push(d, in[i * in_stride], &y)) {
            out[n_out++] = y;
        }
    }
    return n_out;
}

size_t dsp_hb_decim_process_s16(dsp_hb_decim_t *d, const int16_t *in, size_t n_in, size_t in_stride,
                                int16_t *out)
{
    size_t n_out = 0;
    for (size_t i = 0; i < n_in; i++) {
        float y;
        if (push(d, (float)in[i * in_stride] * (1.0f / 32768.0f), &y)) {
            float v = y * 32768.0f;
            if (v >= 32767.0f) {
                out[n_out++] = INT16_MAX;
            } else if (v <= -32768.0f) {
                out[n_out++] = INT16_MIN;
            } else {
                out[n_out++] = (int16_t)lrintf(v);
            }
        }
    }
    return n_out;
}
