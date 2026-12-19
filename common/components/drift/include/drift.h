/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * drift — clock-drift correction between an I2S producer and the Bluetooth-clocked consumer.
 *
 * On each S31 the I2S input (clocked by the P4) fills an audio_ring; the LC3 encoder drains it
 * once per ISO interval (10 ms) on the Bluetooth clock. The two clocks differ by 10-50 ppm
 * (study p.20), i.e. one sample every 0.4-2 s at 48 kHz. Left alone, a 2-hour film would slip
 * by 140-360 ms.
 *
 * Two parts, both allocation-free:
 *
 *  drift_ctrl_t     Once per tick, before reading the ring, call drift_tick() with the ring
 *                   level and the time since the last DMA chunk arrived. It returns how many
 *                   frames to read: frames_per_tick - 1, frames_per_tick or frames_per_tick + 1.
 *                   A PI controller (with a 1-frame deadband) keeps the *effective* level
 *                   (ring level + the part of the current DMA chunk already captured) at
 *                   target_frames. It also detects underflow (input lost: output silence and
 *                   refill) and overflow (discard the excess and continue), and measures the
 *                   clock offset in ppm from the corrections it actually made.
 *
 *  drift_stretch_t  Turns the frames that were read into exactly frames_per_tick output frames
 *                   by resampling that block (4-point cubic interpolation). The stream stays
 *                   continuous across blocks and the stretcher adds a fixed 2-frame delay.
 *                   When no correction is due the output is a bit-exact delayed copy.
 *                   An instance must be used with one sample type only (s16 or f32).
 *
 * Host simulation (test_drift.c, 2 h per case, ±100 ppm, 50 µs timestamp jitter): effective
 * level within ±3.2 frames (67 µs) of target, ppm estimate within ±0.3 ppm, net corrections equal
 * to the drift, no spurious slip/insert pairs.
 *
 * See docs/drift-correction.md for tuning and telemetry.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRIFT_MAX_CHANNELS 2
#define DRIFT_STRETCH_DELAY 2 /* frames */

typedef struct {
    uint32_t sample_rate;       /* nominal rate of the ring, Hz (48000) */
    uint32_t frames_per_tick;   /* frames consumed per consumer tick (480 = 10 ms at 48 kHz) */
    uint32_t chunk_frames;      /* producer DMA chunk size; 0 if unknown (no interpolation) */
    uint32_t target_frames;     /* effective ring level to hold at the start of a tick */
    uint32_t high_limit_frames; /* effective level above this triggers an overflow reset */
    float kp;                   /* proportional gain: correction frames/tick per frame of error */
    float ki;                   /* integral gain */
    float level_alpha;          /* EMA coefficient applied to the level error (0..1] */
    float max_rate;             /* limit on |correction| in frames/tick */
    float deadband_frames;      /* |filtered error| below this is treated as zero */
    uint32_t ppm_window_s;      /* window of the measured ppm estimate, 2..DRIFT_PPM_MAX_WINDOW_S seconds */
} drift_cfg_t;

#define DRIFT_PPM_MAX_WINDOW_S 60

typedef enum {
    DRIFT_STATE_PREFILL = 0, /* waiting until the ring holds target_frames; output silence */
    DRIFT_STATE_RUN,
} drift_state_t;

typedef enum {
    DRIFT_EVT_NONE = 0,
    DRIFT_EVT_STARTED,   /* prefill complete; reading starts this tick */
    DRIFT_EVT_UNDERFLOW, /* not enough data for this tick: output silence, refill to target */
    DRIFT_EVT_OVERFLOW,  /* too much data: skip_frames oldest frames discarded before reading */
} drift_event_t;

typedef struct {
    uint32_t skip_frames;  /* discard this many oldest frames first (start trim / overflow), else 0 */
    uint32_t read_frames;  /* then read this many frames; 0 means output silence this tick */
    int32_t correction;    /* read_frames - frames_per_tick: +1 slip, -1 insert, 0 (0 when silent) */
    drift_event_t event;
} drift_decision_t;

typedef struct {
    drift_state_t state;
    int32_t ppm_milli;     /* measured producer clock offset in milli-ppm (+ = producer fast) */
    uint32_t slips;        /* ticks that consumed one extra frame */
    uint32_t inserts;      /* ticks that consumed one frame less */
    uint32_t underflows;
    uint32_t overflows;
    uint32_t starts;
    float level_frames;    /* last effective level */
    float error_frames;    /* filtered level error */
} drift_stats_t;

/* One point of the measured-drift history (taken once per second). */
typedef struct {
    uint32_t tick;
    float u;       /* smoothed (level error + corrections since the window reset) */
} drift_snap_t;

typedef struct {
    drift_cfg_t cfg;
    drift_state_t state;
    float err_filt;
    float integ;      /* integral term, frames/tick */
    float acc;        /* fractional correction accumulator */
    float chunk_us;   /* duration of one DMA chunk */
    /* measured ppm estimate: (net corrections + level change) / elapsed frames over a window */
    uint32_t tick;    /* running ticks since init */
    uint32_t ticks_per_s;
    int32_t cum_corr;
    float u_slow;
    drift_snap_t snaps[DRIFT_PPM_MAX_WINDOW_S + 1];
    uint32_t snap_head;  /* index of the newest snapshot */
    uint32_t snap_count;
    uint32_t snap_holdoff; /* ticks to wait after a reset before taking snapshots */
    drift_stats_t stats;
} drift_ctrl_t;

/**
 * Defaults for a 10 ms tick: target = tick + chunk + tick/4 (margin for chunk timing, jitter and
 * the ±1 corrections), high limit = target + 2 ticks, kp 0.0025, ki 3.1e-6 (damping 0.7, loop
 * settles in about 30 s), level EMA 0.1, deadband 1 frame, max rate 0.5 frames/tick (~1000 ppm),
 * 60 s ppm window.
 */
void drift_default_cfg(drift_cfg_t *cfg, uint32_t sample_rate, uint32_t frames_per_tick, uint32_t chunk_frames);

bool drift_init(drift_ctrl_t *d, const drift_cfg_t *cfg);

/**
 * Call once per consumer tick, before reading the ring.
 * ring_frames:    frames currently in the ring.
 * us_since_chunk: microseconds since the last DMA chunk was pushed into the ring (use the
 *                 same clock as the tick). Pass 0 if unknown.
 */
drift_decision_t drift_tick(drift_ctrl_t *d, uint32_t ring_frames, uint32_t us_since_chunk);

void drift_get_stats(const drift_ctrl_t *d, drift_stats_t *out);

/** Frames the ring must still receive before playback can start (0 when running). */
uint32_t drift_prefill_needed(const drift_ctrl_t *d, uint32_t ring_frames);

/* ---- block stretcher ---- */

typedef struct {
    uint32_t channels;
    float hist[3 * DRIFT_MAX_CHANNELS]; /* last 3 input frames, oldest first */
} drift_stretch_t;

bool drift_stretch_init(drift_stretch_t *s, unsigned channels);

/** Resample in_frames interleaved frames to exactly out_frames (1 <= in_frames <= 2*out_frames). */
void drift_stretch_f32(drift_stretch_t *s, const float *in, size_t in_frames, float *out, size_t out_frames);
void drift_stretch_s16(drift_stretch_t *s, const int16_t *in, size_t in_frames, int16_t *out, size_t out_frames);

/** Feed a silent tick through the stretcher so the history fades cleanly into silence. */
void drift_stretch_silence_s16(drift_stretch_t *s, int16_t *out, size_t out_frames);

#ifdef __cplusplus
}
#endif
