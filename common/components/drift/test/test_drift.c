/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "drift.h"
#include "unity.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS     48000
#define N_TICK 480
#define CHUNK  240
#define TWO_PI 6.283185307179586

/* ------------------------------------------------------------------------------------------
 * Closed-loop simulation. Time runs on the consumer (Bluetooth) clock. The producer (I2S, P4
 * clock) runs at FS*(1+ppm) and pushes CHUNK-frame DMA blocks, each delivered with a random
 * 0..jitter_us delay; the consumer ticks every 10 ms and follows the controller's decision.
 * ------------------------------------------------------------------------------------------ */

typedef struct {
    double ppm;
    double seconds;
    double jitter_us;
    double settle_s;      /* start checking this long after the first START */
    double gap_start_s;   /* producer outage (chunks lost), 0 = none */
    double gap_len_s;
    double burst_s;       /* extra frames pushed at once, 0 = none */
    uint32_t burst_frames;
} sim_cfg_t;

typedef struct {
    double max_abs_err;   /* |true effective level - target| after settling, frames */
    double max_ppm_err;   /* |estimate - truth| after settling, ppm */
    double run_seconds;   /* time spent in RUN after settling */
    int64_t net;          /* slips - inserts after settling */
    uint32_t gross;       /* slips + inserts after settling */
    uint32_t bad_reads;   /* controller asked for more than the ring held */
    drift_stats_t st;
} sim_res_t;

static uint32_t lcg_state;
static double urand(void)
{
    lcg_state = lcg_state * 1664525u + 1013904223u;
    return (lcg_state >> 8) / 16777216.0;
}

static void simulate(const sim_cfg_t *sc, sim_res_t *res)
{
    drift_cfg_t cfg;
    drift_ctrl_t d;
    drift_default_cfg(&cfg, FS, N_TICK, CHUNK);
    TEST_ASSERT_TRUE(drift_init(&d, &cfg));
    memset(res, 0, sizeof *res);
    lcg_state = 0x1234567u + (uint32_t)(sc->ppm * 1000.0 + 500000.0);

    const double rate = FS * (1.0 + sc->ppm * 1e-6);
    const double chunk_period = CHUNK / rate;
    uint64_t chunk_idx = 0;                /* next chunk to complete */
    double next_deliv = chunk_period + urand() * sc->jitter_us * 1e-6;
    double last_deliv = -1.0;
    int64_t ring = 0, consumed_total = 0, extra_total = 0;
    uint64_t lost = 0;
    double first_start = -1.0;
    bool burst_done = false;
    uint32_t slips0 = 0, inserts0 = 0;
    bool counting = false;
    const uint64_t ticks = (uint64_t)(sc->seconds * 100.0);

    for (uint64_t k = 0; k <= ticks; k++) {
        double t = (double)k * 0.01;
        while (next_deliv <= t) {
            bool in_gap = sc->gap_len_s > 0.0 && next_deliv >= sc->gap_start_s &&
                          next_deliv < sc->gap_start_s + sc->gap_len_s;
            if (in_gap) {
                lost++;
            } else {
                ring += CHUNK;
                last_deliv = next_deliv;
            }
            chunk_idx++;
            next_deliv = (double)(chunk_idx + 1) * chunk_period + urand() * sc->jitter_us * 1e-6;
        }
        if (sc->burst_frames && !burst_done && t >= sc->burst_s) {
            ring += sc->burst_frames;
            extra_total += sc->burst_frames;
            burst_done = true;
        }
        uint32_t us = last_deliv >= 0.0 ? (uint32_t)((t - last_deliv) * 1e6) : 0;
        drift_decision_t dec = drift_tick(&d, (uint32_t)ring, us);

        /* True effective level before this tick's read: continuous production minus consumption. */
        double truth = rate * t - (double)(lost * CHUNK) + (double)extra_total - (double)consumed_total;

        if (dec.event == DRIFT_EVT_STARTED && first_start < 0.0) {
            first_start = t;
        }
        if (first_start >= 0.0 && t >= first_start + sc->settle_s && d.state == DRIFT_STATE_RUN) {
            bool in_disturbance = (sc->gap_len_s > 0.0 && t >= sc->gap_start_s && t < sc->gap_start_s + 40.0) ||
                                  (sc->burst_frames && t >= sc->burst_s && t < sc->burst_s + 40.0);
            if (!in_disturbance) {
                if (!counting) {
                    counting = true;
                    slips0 = d.stats.slips;
                    inserts0 = d.stats.inserts;
                }
                double err = fabs(truth - cfg.target_frames);
                if (err > res->max_abs_err) {
                    res->max_abs_err = err;
                }
                double perr = fabs(d.stats.ppm_milli / 1000.0 - sc->ppm);
                if (perr > res->max_ppm_err) {
                    res->max_ppm_err = perr;
                }
                res->run_seconds += 0.01;
            }
        }

        if ((int64_t)dec.skip_frames + dec.read_frames > ring) {
            res->bad_reads++;
        }
        ring -= (int64_t)dec.skip_frames + dec.read_frames;
        consumed_total += (int64_t)dec.skip_frames + dec.read_frames;
    }
    drift_get_stats(&d, &res->st);
    res->net = (int64_t)(res->st.slips - slips0) - (int64_t)(res->st.inserts - inserts0);
    res->gross = (res->st.slips - slips0) + (res->st.inserts - inserts0);
}

/*
 * 2 simulated hours per clock offset. jitter_us is the uniform delay between a DMA chunk
 * completing and its timestamp; spurious_allowance bounds slip/insert pairs caused by that
 * timestamp noise (net corrections must match the drift exactly either way).
 */
static void closed_loop_sweep(double jitter_us, double max_level_err, double spurious_allowance)
{
    const double ppms[] = {-100.0, -50.0, -10.0, 0.0, 10.0, 50.0, 100.0};
    for (size_t i = 0; i < sizeof ppms / sizeof ppms[0]; i++) {
        sim_cfg_t sc = {.ppm = ppms[i], .seconds = 7200.0, .jitter_us = jitter_us, .settle_s = 30.0};
        sim_res_t r;
        simulate(&sc, &r);
        double expected_net = ppms[i] * 1e-6 * FS * r.run_seconds;
        char msg[200];
        snprintf(msg, sizeof msg,
                 "jitter %3.0f us, ppm %+4.0f: max level err %.1f frames, max ppm err %.2f, net %lld (exp %.0f), "
                 "gross %u, under %u over %u starts %u",
                 jitter_us, ppms[i], r.max_abs_err, r.max_ppm_err, (long long)r.net, expected_net, r.gross,
                 r.st.underflows, r.st.overflows, r.st.starts);
        TEST_MESSAGE(msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, r.bad_reads, msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, r.st.underflows, msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, r.st.overflows, msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, r.st.starts, msg);
        TEST_ASSERT_TRUE_MESSAGE(r.max_abs_err <= max_level_err, msg);
        TEST_ASSERT_TRUE_MESSAGE(r.max_ppm_err <= 2.0, msg);
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)r.net - expected_net) <= 100.0, msg);
        TEST_ASSERT_TRUE_MESSAGE((double)r.gross - fabs((double)r.net) <= spurious_allowance, msg);
    }
}

static void test_closed_loop_two_hours_realistic_jitter(void)
{
    closed_loop_sweep(50.0, 8.0, 4.0); /* timestamps taken in the I2S receive callback */
}

static void test_closed_loop_two_hours_stress_jitter(void)
{
    /* Spec limit +-1.5 ms; spurious pairs only at the worst alignment (0 ppm, chunk edge on the
     * tick): < 1 pair per 36 s. */
    closed_loop_sweep(300.0, 72.0, 400.0);
}

static void test_dropout_underflow_and_recovery(void)
{
    sim_cfg_t sc = {.ppm = 40.0, .seconds = 400.0, .jitter_us = 100.0, .settle_s = 30.0,
                    .gap_start_s = 200.0, .gap_len_s = 0.3};
    sim_res_t r;
    simulate(&sc, &r);
    char msg[160];
    snprintf(msg, sizeof msg, "dropout: under %u starts %u max err %.1f ppm err %.2f", r.st.underflows, r.st.starts,
             r.max_abs_err, r.max_ppm_err);
    TEST_MESSAGE(msg);
    TEST_ASSERT_EQUAL_UINT32(0, r.bad_reads);
    TEST_ASSERT_EQUAL_UINT32(1, r.st.underflows);
    TEST_ASSERT_EQUAL_UINT32(2, r.st.starts);
    TEST_ASSERT_TRUE_MESSAGE(r.max_abs_err <= 72.0, msg);
    TEST_ASSERT_TRUE_MESSAGE(r.max_ppm_err <= 2.0, msg);
}

static void test_burst_overflow_and_recovery(void)
{
    sim_cfg_t sc = {.ppm = -30.0, .seconds = 300.0, .jitter_us = 100.0, .settle_s = 30.0,
                    .burst_s = 150.0, .burst_frames = 3000};
    sim_res_t r;
    simulate(&sc, &r);
    char msg[160];
    snprintf(msg, sizeof msg, "burst: over %u under %u max err %.1f", r.st.overflows, r.st.underflows, r.max_abs_err);
    TEST_MESSAGE(msg);
    TEST_ASSERT_EQUAL_UINT32(0, r.bad_reads);
    TEST_ASSERT_EQUAL_UINT32(1, r.st.overflows);
    TEST_ASSERT_EQUAL_UINT32(0, r.st.underflows);
    TEST_ASSERT_TRUE_MESSAGE(r.max_abs_err <= 72.0, msg);
}

static void test_prefill_and_decision_shape(void)
{
    drift_cfg_t cfg;
    drift_ctrl_t d;
    drift_default_cfg(&cfg, FS, N_TICK, CHUNK);
    TEST_ASSERT_EQUAL_UINT32(480 + 240 + 120, cfg.target_frames);
    TEST_ASSERT_TRUE(drift_init(&d, &cfg));
    TEST_ASSERT_EQUAL_UINT32(cfg.target_frames - 300, drift_prefill_needed(&d, 300));
    drift_decision_t dec = drift_tick(&d, 300, 0);
    TEST_ASSERT_EQUAL_UINT32(0, dec.read_frames);
    TEST_ASSERT_EQUAL_INT(DRIFT_EVT_NONE, dec.event);
    dec = drift_tick(&d, cfg.target_frames, 0);
    TEST_ASSERT_EQUAL_INT(DRIFT_EVT_STARTED, dec.event);
    TEST_ASSERT_EQUAL_UINT32(N_TICK, dec.read_frames);
    TEST_ASSERT_EQUAL_UINT32(0, drift_prefill_needed(&d, 0));

    drift_cfg_t bad = cfg;
    bad.target_frames = N_TICK;
    TEST_ASSERT_FALSE(drift_init(&d, &bad));
}

/* ------------------------------------------------------------------ stretcher */

static double sine_at(double pos, double amp)
{
    return amp * sin(TWO_PI * 1000.0 / FS * pos + 0.4);
}

static void run_stretch_quality(bool use_s16, double amp, double *thdn_db, double *max_step)
{
    static float fin[N_TICK + 1], fout[N_TICK];
    static int16_t sin_[N_TICK + 1], sout[N_TICK];
    drift_stretch_t s;
    TEST_ASSERT_TRUE(drift_stretch_init(&s, 1));
    double start = 0.0, e_res = 0.0, e_sig = 0.0, prev = 0.0;
    *max_step = 0.0;
    bool have_prev = false;
    for (int blk = 0; blk < 4000; blk++) {
        /* +1 on every 2nd tick, then -1 on every 2nd tick: ~1000 ppm, far more than needed. */
        int corr = (blk % 2 == 0) ? (blk < 2000 ? 1 : -1) : 0;
        size_t m = (size_t)(N_TICK + corr);
        for (size_t i = 0; i < m; i++) {
            double v = sine_at(start + (double)i, amp);
            fin[i] = (float)v;
            sin_[i] = (int16_t)lrint(v);
        }
        if (use_s16) {
            drift_stretch_s16(&s, sin_, m, sout, N_TICK);
        } else {
            drift_stretch_f32(&s, fin, m, fout, N_TICK);
        }
        for (size_t j = 0; j < N_TICK; j++) {
            double y = use_s16 ? (double)sout[j] : (double)fout[j];
            double pos = start + (double)j * (double)m / N_TICK - DRIFT_STRETCH_DELAY;
            if (blk > 0) {
                double ref = sine_at(pos, amp);
                e_res += (y - ref) * (y - ref);
                e_sig += ref * ref;
                if (have_prev && fabs(y - prev) > *max_step) {
                    *max_step = fabs(y - prev);
                }
            }
            prev = y;
            have_prev = blk > 0;
        }
        start += (double)m;
    }
    *thdn_db = 10.0 * log10(e_res / e_sig);
}

static void test_stretch_audio_quality(void)
{
    double thdn, step;
    const double w = TWO_PI * 1000.0 / FS;
    run_stretch_quality(false, 0.5, &thdn, &step);
    char msg[120];
    snprintf(msg, sizeof msg, "f32: THD+N %.1f dB, max step %.5f (sine %.5f)", thdn, step, 0.5 * w);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(thdn < -60.0, msg);
    TEST_ASSERT_TRUE_MESSAGE(step <= 0.5 * w * (481.0 / 480.0) * 1.01, msg);

    run_stretch_quality(true, 16000.0, &thdn, &step);
    snprintf(msg, sizeof msg, "s16: THD+N %.1f dB, max step %.1f (sine %.1f)", thdn, step, 16000.0 * w);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(thdn < -60.0, msg);
    TEST_ASSERT_TRUE_MESSAGE(step <= 16000.0 * w * (481.0 / 480.0) * 1.01 + 1.0, msg);
}

static void test_stretch_no_correction_is_bit_exact_delay(void)
{
    static int16_t in[3][2 * N_TICK], out[3][2 * N_TICK];
    drift_stretch_t s;
    TEST_ASSERT_TRUE(drift_stretch_init(&s, 2));
    uint32_t seed = 7;
    for (int b = 0; b < 3; b++) {
        for (int i = 0; i < 2 * N_TICK; i++) {
            seed = seed * 1103515245u + 12345u;
            in[b][i] = (int16_t)(seed >> 16);
        }
        drift_stretch_s16(&s, in[b], N_TICK, out[b], N_TICK);
    }
    /* Output frame j of block b equals input frame j-2 of the stream (both channels). */
    for (int b = 1; b < 3; b++) {
        for (int j = 0; j < N_TICK; j++) {
            for (int c = 0; c < 2; c++) {
                int src_b = j >= 2 ? b : b - 1;
                int src_j = j >= 2 ? j - 2 : N_TICK + j - 2;
                TEST_ASSERT_EQUAL_INT16(in[src_b][2 * src_j + c], out[b][2 * j + c]);
            }
        }
    }
    TEST_ASSERT_FALSE(drift_stretch_init(&s, 3));
}

static void test_stretch_silence_flushes_history(void)
{
    static int16_t in[N_TICK], out[N_TICK];
    drift_stretch_t s;
    drift_stretch_init(&s, 1);
    for (int i = 0; i < N_TICK; i++) {
        in[i] = (int16_t)(i + 1);
    }
    drift_stretch_s16(&s, in, N_TICK, out, N_TICK);
    drift_stretch_silence_s16(&s, out, N_TICK);
    TEST_ASSERT_EQUAL_INT16(N_TICK - 1, out[0]); /* the two delayed frames still come out */
    TEST_ASSERT_EQUAL_INT16(N_TICK, out[1]);
    for (int i = 2; i < N_TICK; i++) {
        TEST_ASSERT_EQUAL_INT16(0, out[i]);
    }
    drift_stretch_s16(&s, in, N_TICK, out, N_TICK);
    TEST_ASSERT_EQUAL_INT16(0, out[0]);
    TEST_ASSERT_EQUAL_INT16(0, out[1]);
    TEST_ASSERT_EQUAL_INT16(1, out[2]);
}

void run_drift_tests(void)
{
    RUN_TEST(test_prefill_and_decision_shape);
    RUN_TEST(test_closed_loop_two_hours_realistic_jitter);
    RUN_TEST(test_closed_loop_two_hours_stress_jitter);
    RUN_TEST(test_dropout_underflow_and_recovery);
    RUN_TEST(test_burst_overflow_and_recovery);
    RUN_TEST(test_stretch_audio_quality);
    RUN_TEST(test_stretch_no_correction_is_bit_exact_delay);
    RUN_TEST(test_stretch_silence_flushes_history);
}
