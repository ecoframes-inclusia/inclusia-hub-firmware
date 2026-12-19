/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Level meter and silence detector (per channel) for the P4 UI: level meters, clipping
 * indication and "a version went silent" warnings (study p.22).
 *
 * dBFS convention: RMS relative to full scale, so a full-scale sine reads -3.01 dBFS RMS and
 * 0 dBFS peak. Digital silence reads DSP_DBFS_FLOOR.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DSP_DBFS_FLOOR           (-120.0f)
#define DSP_SILENCE_DEFAULT_DBFS (-60.0f)

typedef struct {
    uint32_t sample_rate;
    uint32_t hold_samples;  /* how long a peak is held before it starts to decay */
    float decay_db_per_s;   /* peak-hold fall rate after the hold time */
    /* Results of the last processed block */
    float peak_dbfs;
    float rms_dbfs;
    float hold_dbfs;        /* held peak */
    uint32_t hold_age;      /* samples since the held peak was set */
    uint32_t clips;         /* samples at full scale since init / last reset */
} dsp_meter_t;

void dsp_meter_init(dsp_meter_t *m, uint32_t sample_rate, uint32_t hold_ms, float decay_db_per_s);
void dsp_meter_reset(dsp_meter_t *m);

/* Process one block of `frames` samples taken with the given stride (channel count). */
void dsp_meter_process_f32(dsp_meter_t *m, const float *x, size_t frames, size_t stride);
void dsp_meter_process_s16(dsp_meter_t *m, const int16_t *x, size_t frames, size_t stride);
/** 32-bit containers (24-bit left-justified or full 32-bit). */
void dsp_meter_process_s32(dsp_meter_t *m, const int32_t *x, size_t frames, size_t stride);

/** dBFS of a linear amplitude/RMS value (floored at DSP_DBFS_FLOOR). */
float dsp_lin_to_dbfs(float lin);
float dsp_dbfs_to_lin(float dbfs);

typedef struct {
    float threshold_dbfs;
    uint32_t hold_samples;   /* continuous time below threshold before the flag is raised */
    uint32_t below_samples;
    bool silent;
} dsp_silence_t;

void dsp_silence_init(dsp_silence_t *s, uint32_t sample_rate, float threshold_dbfs, uint32_t hold_ms);

/** Feed the RMS of one block of `frames` samples; returns the silent flag. */
bool dsp_silence_update(dsp_silence_t *s, float block_rms_dbfs, size_t frames);

#ifdef __cplusplus
}
#endif
