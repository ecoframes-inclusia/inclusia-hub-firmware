/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "drift.h"

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------------ controller */

void drift_default_cfg(drift_cfg_t *cfg, uint32_t sample_rate, uint32_t frames_per_tick, uint32_t chunk_frames)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->sample_rate = sample_rate;
    cfg->frames_per_tick = frames_per_tick;
    cfg->chunk_frames = chunk_frames;
    cfg->target_frames = frames_per_tick + chunk_frames + frames_per_tick / 4;
    cfg->high_limit_frames = cfg->target_frames + 2 * frames_per_tick;
    cfg->kp = 0.0025f;
    cfg->ki = 3.1e-6f;
    cfg->level_alpha = 0.1f;
    cfg->max_rate = 0.5f;
    cfg->ppm_window_s = 60;
    cfg->deadband_frames = 1.0f;
}

/* Slow level filter used only for the ppm measurement (time constant 100 ticks = 1 s). */
#define U_SLOW_ALPHA 0.01f

bool drift_init(drift_ctrl_t *d, const drift_cfg_t *cfg)
{
    if (d == NULL || cfg == NULL || cfg->sample_rate == 0 || cfg->frames_per_tick < 2 ||
        cfg->sample_rate < cfg->frames_per_tick || cfg->target_frames <= cfg->frames_per_tick ||
        cfg->high_limit_frames <= cfg->target_frames || !(cfg->level_alpha > 0.0f && cfg->level_alpha <= 1.0f) ||
        !(cfg->max_rate > 0.0f && cfg->max_rate <= 1.0f) || !(cfg->deadband_frames >= 0.0f) || cfg->ppm_window_s < 2 ||
        cfg->ppm_window_s > DRIFT_PPM_MAX_WINDOW_S) {
        return false;
    }
    memset(d, 0, sizeof(*d));
    d->cfg = *cfg;
    d->state = DRIFT_STATE_PREFILL;
    d->chunk_us = (float)cfg->chunk_frames * 1e6f / (float)cfg->sample_rate;
    d->ticks_per_s = cfg->sample_rate / cfg->frames_per_tick;
    d->stats.state = DRIFT_STATE_PREFILL;
    return true;
}

/*
 * Measured drift. U = level error + corrections made since the window reset is the cumulative
 * number of frames the producer delivered beyond nominal, so its slope is the clock offset no
 * matter what the control loop is doing. U is smoothed with a slow EMA (1 s); since U's slope
 * is constant the EMA lag is the same at both ends of the window and cancels in the difference.
 *
 * Restart the window after a start, underflow or overflow (the ring was disturbed). Snapshots
 * resume after a hold-off of 3 filter time constants so the first one is settled.
 */
static void ppm_window_reset(drift_ctrl_t *d)
{
    d->snap_count = 0;
    d->cum_corr = 0;
    d->u_slow = d->err_filt;
    d->snap_holdoff = 3 * d->ticks_per_s;
}

/* Called every running tick before this tick's correction is counted. */
static void ppm_window_update(drift_ctrl_t *d, float err)
{
    d->u_slow += U_SLOW_ALPHA * (err + (float)d->cum_corr - d->u_slow);
    if (d->snap_holdoff > 0) {
        d->snap_holdoff--;
        if (d->tick % d->ticks_per_s == 0 && d->snap_count == 0) {
            d->stats.ppm_milli = (int32_t)lrintf(d->integ / (float)d->cfg.frames_per_tick * 1e9f);
        }
        return;
    }
    if (d->tick % d->ticks_per_s != 0) {
        return;
    }
    const uint32_t size = DRIFT_PPM_MAX_WINDOW_S + 1;
    d->snap_head = (d->snap_head + 1) % size;
    d->snaps[d->snap_head] = (drift_snap_t){.tick = d->tick, .u = d->u_slow};
    if (d->snap_count < size) {
        d->snap_count++;
    }

    float ppm;
    if (d->snap_count >= 2) {
        uint32_t back = d->snap_count - 1;
        if (back > d->cfg.ppm_window_s) {
            back = d->cfg.ppm_window_s;
        }
        const drift_snap_t *now = &d->snaps[d->snap_head];
        const drift_snap_t *old = &d->snaps[(d->snap_head + size - back) % size];
        float drift_frames = now->u - old->u;
        float elapsed = (float)(now->tick - old->tick) * (float)d->cfg.frames_per_tick;
        ppm = drift_frames / elapsed * 1e6f;
    } else {
        ppm = d->integ / (float)d->cfg.frames_per_tick * 1e6f; /* model estimate until measured */
    }
    d->stats.ppm_milli = (int32_t)lrintf(ppm * 1000.0f);
}

static float clampf(float v, float lim)
{
    if (v > lim) {
        return lim;
    }
    if (v < -lim) {
        return -lim;
    }
    return v;
}

drift_decision_t drift_tick(drift_ctrl_t *d, uint32_t ring_frames, uint32_t us_since_chunk)
{
    const drift_cfg_t *c = &d->cfg;
    const uint32_t n = c->frames_per_tick;
    drift_decision_t dec = {0};

    /* Effective level: frames in the ring plus the part of the next DMA chunk already captured. */
    float us = 0.0f;
    if (c->chunk_frames != 0) {
        us = (float)us_since_chunk;
        if (us > d->chunk_us) {
            us = d->chunk_us;
        }
    }
    float eff = (float)ring_frames + us * (float)c->sample_rate * 1e-6f;
    d->stats.level_frames = eff;

    if (d->state == DRIFT_STATE_PREFILL) {
        if (eff < (float)c->target_frames || ring_frames < n + 1) {
            return dec; /* keep outputting silence */
        }
        /* The level rises by a whole tick per tick while prefilling, so it may overshoot the
         * target by up to frames_per_tick: discard the excess so the loop starts on target. */
        uint32_t skip = (uint32_t)(eff - (float)c->target_frames);
        uint32_t max_skip = ring_frames - (n + 1);
        if (skip > max_skip) {
            skip = max_skip;
        }
        ring_frames -= skip;
        eff -= (float)skip;
        dec.skip_frames = skip;

        d->state = DRIFT_STATE_RUN;
        d->stats.state = DRIFT_STATE_RUN;
        d->stats.starts++;
        d->err_filt = eff - (float)c->target_frames;
        d->acc = 0.0f;
        ppm_window_reset(d);
        dec.event = DRIFT_EVT_STARTED;
    }

    if (eff > (float)c->high_limit_frames) {
        uint32_t skip = (uint32_t)lrintf(eff - (float)c->target_frames);
        uint32_t max_skip = ring_frames > n + 1 ? ring_frames - (n + 1) : 0;
        if (skip > max_skip) {
            skip = max_skip;
        }
        ring_frames -= skip;
        eff -= (float)skip;
        dec.skip_frames += skip;
        dec.event = DRIFT_EVT_OVERFLOW;
        d->stats.overflows++;
        d->err_filt = eff - (float)c->target_frames;
        d->acc = 0.0f;
        ppm_window_reset(d);
    }

    float err = eff - (float)c->target_frames;
    d->err_filt += c->level_alpha * (err - d->err_filt);
    /* The level moves in whole frames, so the target can only be met to within a frame. Inside
     * the deadband the controller holds its rate; otherwise it would chase a sub-frame error
     * forever and emit slip/insert pairs even with no drift at all. */
    float e = d->err_filt;
    if (e > c->deadband_frames) {
        e -= c->deadband_frames;
    } else if (e < -c->deadband_frames) {
        e += c->deadband_frames;
    } else {
        e = 0.0f;
    }
    d->integ = clampf(d->integ + c->ki * e, c->max_rate);
    float rate = clampf(c->kp * e + d->integ, c->max_rate);
    d->acc += rate;

    int32_t corr = 0;
    if (d->acc >= 1.0f) {
        corr = 1;
        d->acc -= 1.0f;
    } else if (d->acc <= -1.0f) {
        corr = -1;
        d->acc += 1.0f;
    }
    if (corr == 1 && ring_frames < n + 1) {
        corr = 0; /* not enough data to slip now; retry next tick */
        d->acc += 1.0f;
    }

    uint32_t need = (uint32_t)((int32_t)n + corr);
    if (ring_frames < need) {
        d->state = DRIFT_STATE_PREFILL;
        d->stats.state = DRIFT_STATE_PREFILL;
        d->stats.underflows++;
        d->acc = 0.0f;
        dec.read_frames = 0;
        dec.correction = 0;
        dec.event = DRIFT_EVT_UNDERFLOW;
        return dec;
    }

    dec.read_frames = need;
    dec.correction = corr;
    if (corr > 0) {
        d->stats.slips++;
    } else if (corr < 0) {
        d->stats.inserts++;
    }

    ppm_window_update(d, err);
    d->cum_corr += corr;
    d->tick++;
    d->stats.error_frames = d->err_filt;
    return dec;
}

void drift_get_stats(const drift_ctrl_t *d, drift_stats_t *out)
{
    *out = d->stats;
}

uint32_t drift_prefill_needed(const drift_ctrl_t *d, uint32_t ring_frames)
{
    if (d->state == DRIFT_STATE_RUN || ring_frames >= d->cfg.target_frames) {
        return 0;
    }
    return d->cfg.target_frames - ring_frames;
}

/* ------------------------------------------------------------------ stretcher */

bool drift_stretch_init(drift_stretch_t *s, unsigned channels)
{
    if (s == NULL || channels == 0 || channels > DRIFT_MAX_CHANNELS) {
        return false;
    }
    memset(s, 0, sizeof(*s));
    s->channels = channels;
    return true;
}

/* Catmull-Rom (4-point cubic Hermite) between p1 and p2. */
static inline float cubic(float p0, float p1, float p2, float p3, float t)
{
    return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

/*
 * The input is viewed as X = [hist0, hist1, hist2, in0, in1, ...]. Output frame j is taken at
 * X position 1 + j*M/N: output j=0 of every block continues exactly one step (M/N) after the
 * last output of the previous block, and M == N reproduces X[j+1] (a 2-frame delay).
 */
#define STRETCH_BODY(STORE)                                                                   \
    const uint32_t ch = s->channels;                                                                      \
    const uint64_t m = in_frames, nn = out_frames;                                                        \
    for (size_t j = 0; j < out_frames; j++) {                                                             \
        uint64_t num = (uint64_t)j * m;                                                                   \
        size_t base = (size_t)(num / nn) + 1;                                                             \
        uint64_t rem = num % nn;                                                                          \
        for (uint32_t c = 0; c < ch; c++) {                                                               \
            float y;                                                                                      \
            if (rem == 0) {                                                                               \
                y = X(base, c);                                                                           \
            } else {                                                                                      \
                float t = (float)rem / (float)nn;                                                         \
                y = cubic(X(base - 1, c), X(base, c), X(base + 1, c), X(base + 2, c), t);                 \
            }                                                                                             \
            STORE(out[j * ch + c], y);                                                                    \
        }                                                                                                 \
    }                                                                                                     \
    float nh[3 * DRIFT_MAX_CHANNELS];                                                                     \
    for (uint32_t k = 0; k < 3; k++) {                                                                    \
        for (uint32_t c = 0; c < ch; c++) {                                                               \
            nh[k * ch + c] = X((size_t)m + k, c);                                                         \
        }                                                                                                 \
    }                                                                                                     \
    memcpy(s->hist, nh, sizeof(float) * 3 * ch);

#define STORE_F32(dst, v) ((dst) = (v))
#define STORE_S16(dst, v) ((dst) = sat16(v))

static inline int16_t sat16(float v)
{
    if (v >= 32767.0f) {
        return INT16_MAX;
    }
    if (v <= -32768.0f) {
        return INT16_MIN;
    }
    return (int16_t)lrintf(v);
}

void drift_stretch_f32(drift_stretch_t *s, const float *in, size_t in_frames, float *out, size_t out_frames)
{
#define X(idx, c) ((idx) < 3 ? s->hist[(idx) * ch + (c)] : in[((idx) - 3) * ch + (c)])
    STRETCH_BODY(STORE_F32)
#undef X
}

void drift_stretch_s16(drift_stretch_t *s, const int16_t *in, size_t in_frames, int16_t *out, size_t out_frames)
{
#define X(idx, c) ((idx) < 3 ? s->hist[(idx) * ch + (c)] : (float)in[((idx) - 3) * ch + (c)])
    STRETCH_BODY(STORE_S16)
#undef X
}

void drift_stretch_silence_s16(drift_stretch_t *s, int16_t *out, size_t out_frames)
{
    const uint32_t ch = s->channels;
    for (size_t j = 0; j < out_frames; j++) {
        for (uint32_t c = 0; c < ch; c++) {
            size_t idx = j + 1;
            out[j * ch + c] = idx < 3 ? sat16(s->hist[idx * ch + c]) : 0;
        }
    }
    memset(s->hist, 0, sizeof(s->hist));
}
