/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for tx_tdmin_util (the pure parts of the TDM show input) and for the vendored liblc3 as the TDM
 * input feeds it: the encoder plan from the slot map, the 4-slot stretcher against drift.c's own (the ADR-0004
 * reference), the per-slot meters, the rate figure, and an LC3 round trip at 48 and 24 kHz.
 */
#include "tx_tdmin_util.h"
#include "tx_bench_util.h"
#include "drift.h"
#include "dsp_halfband.h"
#include "lc3_names.h" /* before lc3.h, as tx_tdmin.c */
#include "lc3.h"
#include "unity.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.14159265358979f

/* ------------------------------------------------------------------------- */
/* Encoder plan                                                               */
/* ------------------------------------------------------------------------- */

static void test_plan_identity(void)
{
    txt_plan_t p;
    txt_plan_make(&p, 4, 4, NULL);
    TEST_ASSERT_EQUAL_UINT8(4, p.n_out);
    TEST_ASSERT_EQUAL_UINT8(4, p.n_enc);
    TEST_ASSERT_EQUAL_UINT8(4, p.n_fed);
    for (uint8_t k = 0; k < 4; k++) {
        TEST_ASSERT_EQUAL_UINT8(k, p.out_enc[k]);
        TEST_ASSERT_EQUAL_UINT8(k, p.enc_src[k]);
        TEST_ASSERT_EQUAL_UINT8(k, p.out_src[k]);
    }
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_enc[4]);
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.enc_src[4]);
}

/* Option A fallback: 4 on-air slots, 3 encoders: the last slot sends the silence frame. */
static void test_plan_budget(void)
{
    txt_plan_t p;
    txt_plan_make(&p, 4, 3, NULL);
    TEST_ASSERT_EQUAL_UINT8(3, p.n_enc);
    TEST_ASSERT_EQUAL_UINT8(3, p.n_fed);
    TEST_ASSERT_EQUAL_UINT8(2, p.out_enc[2]);
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_enc[3]);
    TEST_ASSERT_EQUAL_UINT8(3, p.out_src[3]); /* asked for, not fed */
}

/* Slots that take the same TDM slot share one encoder, also when that saves the budget. */
static void test_plan_sharing(void)
{
    const uint8_t pairs[4] = {0, 1, 0, 1};
    txt_plan_t p;
    txt_plan_make(&p, 4, 2, pairs);
    TEST_ASSERT_EQUAL_UINT8(2, p.n_enc);
    TEST_ASSERT_EQUAL_UINT8(4, p.n_fed);
    const uint8_t want[4] = {0, 1, 0, 1};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, p.out_enc, 4);

    const uint8_t mixed[4] = {2, 2, 3, 1};
    txt_plan_make(&p, 4, 2, mixed);
    TEST_ASSERT_EQUAL_UINT8(2, p.n_enc);
    TEST_ASSERT_EQUAL_UINT8(2, p.enc_src[0]);
    TEST_ASSERT_EQUAL_UINT8(3, p.enc_src[1]);
    TEST_ASSERT_EQUAL_UINT8(0, p.out_enc[0]);
    TEST_ASSERT_EQUAL_UINT8(0, p.out_enc[1]);
    TEST_ASSERT_EQUAL_UINT8(1, p.out_enc[2]);
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_enc[3]); /* TDM slot 1 would need a third encoder */
    TEST_ASSERT_EQUAL_UINT8(3, p.n_fed);
}

/* Option B shape: 6 on-air slots, 4 TDM slots; none and out-of-range sources; too many slots. */
static void test_plan_six_slots_and_limits(void)
{
    txt_plan_t p;
    txt_plan_make(&p, 6, 6, NULL);
    TEST_ASSERT_EQUAL_UINT8(6, p.n_out);
    TEST_ASSERT_EQUAL_UINT8(4, p.n_fed);
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_enc[4]);
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_enc[5]);

    const uint8_t map[6] = {0, 1, 2, 3, 0, 9};
    txt_plan_make(&p, 6, 6, map);
    TEST_ASSERT_EQUAL_UINT8(4, p.n_enc);
    TEST_ASSERT_EQUAL_UINT8(5, p.n_fed);
    TEST_ASSERT_EQUAL_UINT8(0, p.out_enc[4]); /* slot 4 mirrors TDM slot 0: encoder 0 */
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_enc[5]);
    TEST_ASSERT_EQUAL_UINT8(TXT_NONE, p.out_src[5]);

    txt_plan_make(&p, 9, 9, NULL);
    TEST_ASSERT_EQUAL_UINT8(TXT_MAX_OUT, p.n_out);
    txt_plan_make(&p, 0, 4, NULL);
    TEST_ASSERT_EQUAL_UINT8(0, p.n_fed);
}

/* ------------------------------------------------------------------------- */
/* Stretcher                                                                  */
/* ------------------------------------------------------------------------- */

#define CH   4
#define TICK 480

static uint32_t s_rng = 0x1234567u;

static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* A busy 24-bit signal, left-aligned: a sine per channel plus noise, about -10 dBFS. */
static void fill_signal(int32_t *buf, uint32_t frames, uint32_t *pos)
{
    for (uint32_t i = 0; i < frames; i++, (*pos)++) {
        for (uint32_t c = 0; c < CH; c++) {
            const float x = 0.25f * sinf(2.0f * PI_F * (440.0f * (float)(c + 1)) * (float)*pos / 48000.0f) +
                            0.05f * ((float)(rnd() & 0xFFFF) / 32768.0f - 1.0f);
            buf[i * CH + c] = (int32_t)((uint32_t)(int32_t)lrintf(x * 8388607.0f) << 8);
        }
    }
}

static void test_stretch_copy_is_bit_exact(void)
{
    static int32_t in[TICK * CH];
    static int32_t out[TICK * CH];
    static int32_t prev[TICK * CH];
    txt_stretch_t s;
    txt_stretch_init(&s, CH);
    uint32_t pos = 0;
    for (int b = 0; b < 3; b++) {
        memcpy(prev, in, sizeof prev);
        fill_signal(in, TICK, &pos);
        txt_stretch_s32(&s, in, TICK, out, TICK);
        if (b == 0) {
            TEST_ASSERT_EQUAL_INT32(0, out[0]); /* history starts at zero */
        } else {
            /* output j = input j - 2: the first two frames are the previous block's last two */
            TEST_ASSERT_EQUAL_INT32_ARRAY(&prev[(TICK - 2) * CH], out, 2 * CH);
        }
        TEST_ASSERT_EQUAL_INT32_ARRAY(in, &out[2 * CH], (TICK - 2) * CH);
    }
}

/* The same stream through txt_stretch_s32 (4 channels, left-aligned) and through drift.c's drift_stretch_f32 (one
 * instance per channel, on the 24-bit values) with a mix of 479, 480 and 481 frames per block: the outputs agree to
 * one 24-bit step (rounding), block after block. */
static void test_stretch_matches_drift_c(void)
{
    static int32_t in[(TICK + 1) * CH];
    static int32_t out[TICK * CH];
    static float fin[CH][TICK + 1];
    static float fout[CH][TICK];
    txt_stretch_t s;
    txt_stretch_init(&s, CH);
    drift_stretch_t ref[CH];
    for (int c = 0; c < CH; c++) {
        TEST_ASSERT_TRUE(drift_stretch_init(&ref[c], 1));
    }
    static const uint32_t k_in[] = {480, 481, 480, 479, 479, 481, 480, 481, 481, 479, 480, 480};
    uint32_t pos = 0;
    int32_t worst = 0;
    for (size_t b = 0; b < sizeof k_in / sizeof k_in[0]; b++) {
        const uint32_t m = k_in[b];
        fill_signal(in, m, &pos);
        for (uint32_t i = 0; i < m; i++) {
            for (int c = 0; c < CH; c++) {
                fin[c][i] = (float)(in[i * CH + c] >> 8);
            }
        }
        txt_stretch_s32(&s, in, m, out, TICK);
        for (int c = 0; c < CH; c++) {
            drift_stretch_f32(&ref[c], fin[c], m, fout[c], TICK);
        }
        for (uint32_t j = 0; j < TICK; j++) {
            for (int c = 0; c < CH; c++) {
                TEST_ASSERT_EQUAL_INT32(0, out[j * CH + c] & 0xFF);
                const int32_t want = (int32_t)lrintf(fout[c][j]);
                const int32_t d = abs((out[j * CH + c] >> 8) - want);
                worst = d > worst ? d : worst;
            }
        }
    }
    TEST_ASSERT_LESS_OR_EQUAL_INT32(1, worst);
}

/* Cubic overshoot at full scale is clipped to 24 bits, never wrapped. */
static void test_stretch_clips(void)
{
    static int32_t in[(TICK + 1) * CH];
    static int32_t out[TICK * CH];
    for (uint32_t i = 0; i < TICK + 1; i++) {
        for (int c = 0; c < CH; c++) {
            in[i * CH + c] = (i / 3) % 2 ? (int32_t)0x7FFFFF00 : INT32_MIN; /* full-scale square */
        }
    }
    txt_stretch_t s;
    txt_stretch_init(&s, CH);
    txt_stretch_s32(&s, in, TICK + 1, out, TICK);
    txt_stretch_s32(&s, in, TICK - 1, out, TICK);
    for (uint32_t i = 0; i < TICK * CH; i++) {
        TEST_ASSERT_TRUE(out[i] == (int32_t)0x7FFFFF00 || out[i] == INT32_MIN || (out[i] & 0xFF) == 0);
    }
}

/* A silent block fades the history out (its last two frames, then zeros) and leaves it at zero. */
static void test_stretch_silence(void)
{
    static int32_t in[TICK * CH];
    static int32_t out[TICK * CH];
    txt_stretch_t s;
    txt_stretch_init(&s, CH);
    uint32_t pos = 0;
    fill_signal(in, TICK, &pos);
    txt_stretch_s32(&s, in, TICK, out, TICK);
    txt_stretch_silence_s32(&s, out, TICK);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&in[(TICK - 2) * CH], out, 2 * CH);
    for (uint32_t i = 2 * CH; i < TICK * CH; i++) {
        TEST_ASSERT_EQUAL_INT32(0, out[i]);
    }
    fill_signal(in, TICK, &pos);
    txt_stretch_s32(&s, in, TICK, out, TICK);
    for (uint32_t i = 0; i < 2 * CH; i++) {
        TEST_ASSERT_EQUAL_INT32(0, out[i]);
    }
}

/* ------------------------------------------------------------------------- */
/* The live input step: a P4 clock, 5 ms DMA chunks, 10 ms Bluetooth ticks    */
/* ------------------------------------------------------------------------- */

#define SIM_RING_FRAMES 2048
#define SIM_CHUNK       240
#define SIM_TARGET      (2 * TICK + SIM_CHUNK + TICK / 4) /* as tx_tdmin.c */
#define SIM_AMP24       4194303.0f                         /* -6 dBFS */
#define SIM_SLOPE       (SIM_AMP24 * 2.0f * PI_F * 440.0f / 48000.0f) /* steepest step of channel 0's sine */

typedef struct {
    audio_ring_t ring;
    uint8_t mem[SIM_RING_FRAMES * CH * 4];
    txt_feed_t feed;
    double chunk_us;        /* one P4 chunk on the S31's clock */
    double next_us;         /* when the P4's next chunk is complete */
    double last_arrival_us;
    uint64_t produced;      /* frames the P4 sent (also lost ones) */
    int32_t chunk[SIM_CHUNK * CH];
    int32_t in[(TICK + 1) * CH];
    int32_t out[TICK * CH];
    uint64_t ticks;
    int32_t prev0;
    int32_t max_step;       /* largest step between two output samples of channel 0, after start-up */
    uint32_t zero_blocks;   /* output blocks of channel 0 all zero, after start-up */
} sim_t;

static sim_t s_sim;

static void sim_init(sim_t *s, double ppm)
{
    memset(s, 0, sizeof *s);
    TEST_ASSERT_TRUE(audio_ring_init(&s->ring, s->mem, sizeof s->mem));
    drift_cfg_t c;
    drift_default_cfg(&c, 48000, TICK, SIM_CHUNK);
    c.target_frames = SIM_TARGET;
    c.high_limit_frames = SIM_TARGET + TICK;
    TEST_ASSERT_TRUE(txt_feed_init(&s->feed, &c, CH));
    s->chunk_us = SIM_CHUNK * 1e6 / (48000.0 * (1.0 + ppm * 1e-6));
    s->next_us = s->chunk_us;
}

/* `seconds` of ticks. Chunks completing in [stall_at, stall_at + stall_us) reach the ring only at its end (the RX
 * task was late; the DMA kept them), or never (`lost`: the P4's clock stopped). */
static void sim_run(sim_t *s, double seconds, double stall_at, double stall_us, bool lost)
{
    const uint64_t end = s->ticks + (uint64_t)(seconds * 100.0);
    const double stall_end = stall_at + stall_us;
    for (; s->ticks < end; s->ticks++) {
        const double now = (double)s->ticks * 10000.0;
        while (s->next_us <= now) {
            const bool stalled = s->next_us >= stall_at && s->next_us < stall_end;
            if (stalled && !lost && now < stall_end) {
                break; /* delivered when the stall ends */
            }
            if (!(stalled && lost)) {
                for (int i = 0; i < SIM_CHUNK; i++) {
                    const float k = (float)(s->produced + (uint64_t)i);
                    for (int c = 0; c < CH; c++) {
                        const float x = (c == 0 ? 1.0f : 0.5f) * SIM_AMP24 *
                                        sinf(2.0f * PI_F * (440.0f * (float)(c + 1)) * fmodf(k, 48000.0f) / 48000.0f);
                        s->chunk[i * CH + c] = (int32_t)((uint32_t)(int32_t)lrintf(x) << 8);
                    }
                }
                TEST_ASSERT_TRUE(audio_ring_write_all(&s->ring, s->chunk, sizeof s->chunk));
                s->last_arrival_us = stalled ? stall_end : s->next_us;
            }
            s->produced += SIM_CHUNK;
            s->next_us += s->chunk_us;
        }
        /* tx_tdmin.c passes the time since the last chunk while the clock is there (20 ms timeout), else 0. */
        const double since = now - s->last_arrival_us;
        const uint32_t us = since >= 0.0 && since < 20000.0 ? (uint32_t)since : 0u;
        txt_feed_block(&s->feed, &s->ring, us, s->in, s->out);
        if (s->ticks >= 300) {
            bool zero = true;
            for (int j = 0; j < TICK; j++) {
                const int32_t v = s->out[j * CH] >> 8;
                const int32_t d = abs(v - s->prev0);
                s->max_step = d > s->max_step ? d : s->max_step;
                s->prev0 = v;
                zero &= v == 0;
            }
            s->zero_blocks += zero;
        } else {
            s->prev0 = s->out[(TICK - 1) * CH] >> 8;
        }
    }
}

static void sim_check_settled(sim_t *s)
{
    drift_stats_t ds;
    drift_get_stats(&s->feed.drift, &ds);
    TEST_ASSERT_EQUAL(DRIFT_STATE_RUN, ds.state);
    TEST_ASSERT_FALSE(txt_feed_refilling(&s->feed));
    TEST_ASSERT_FLOAT_WITHIN(24.0f, 0.0f, ds.error_frames);
}

/* -22 ppm (tonight's P4) and +80 ppm for 2 minutes: no short, no silence, no step, and the net corrections are the
 * drift (frames the P4 sent less / more than the ticks took). */
static void sim_steady(double ppm)
{
    sim_t *s = &s_sim;
    sim_init(s, ppm);
    sim_run(s, 120.0, -1.0, 0.0, false);
    txt_feed_totals_t o;
    txt_feed_totals(&s->feed, &o);
    TEST_ASSERT_EQUAL_UINT32(0, o.shorts);
    TEST_ASSERT_EQUAL_UINT32(0, o.silent);
    TEST_ASSERT_EQUAL_UINT32(0, s->zero_blocks);
    TEST_ASSERT_LESS_THAN_INT32((int32_t)(1.2f * SIM_SLOPE), s->max_step);
    const double drift_frames = -ppm * 1e-6 * 48000.0 * 120.0; /* + = the consumer must take less: inserts */
    TEST_ASSERT_INT32_WITHIN(15, (int32_t)drift_frames, (int32_t)o.inserts - (int32_t)o.slips);
    sim_check_settled(s);
}

static void test_feed_steady_minus22ppm(void)
{
    sim_steady(-22.0);
}

static void test_feed_steady_plus80ppm(void)
{
    sim_steady(80.0);
}

/* The bench's tdm-short case: input chunks late. Every delay the S31's DMA can hold (up to 20 ms, its 4 buffers) is
 * absorbed by the 27.5 ms level: no short at all. A longer stall loses input at the DMA; 30 ms lost empties the ring
 * once: concealed (a short block or one faded block), refilled 1 % slow, no step in the waveform, settled again. */
static void test_feed_late_chunk(void)
{
    sim_t *s = &s_sim;
    sim_init(s, -22.0);
    sim_run(s, 30.0, 20e6, 15000.0, false);
    sim_run(s, 30.0, 40e6, 20000.0, false);
    txt_feed_totals_t o;
    txt_feed_totals(&s->feed, &o);
    TEST_ASSERT_EQUAL_UINT32(0, o.shorts);
    TEST_ASSERT_EQUAL_UINT32(0, s->zero_blocks);

    sim_run(s, 30.0, 70e6, 30000.0, true);
    txt_feed_totals(&s->feed, &o);
    printf("30 ms lost: shorts %u, short blocks %u, silent %u, slow %u, zero blocks %u, max step %d (slope %.0f)\n",
           (unsigned)o.shorts, (unsigned)o.part, (unsigned)o.silent, (unsigned)o.slow, (unsigned)s->zero_blocks,
           (int)s->max_step, (double)SIM_SLOPE);
    TEST_ASSERT_EQUAL_UINT32(1, o.shorts);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(1, s->zero_blocks);
    TEST_ASSERT_LESS_THAN_INT32((int32_t)(1.2f * SIM_SLOPE), s->max_step);
    sim_check_settled(s);
}
/* The P4's clock stops for 300 ms (a P4 reboot is longer, the same path): the first silent block fades the last
 * audio out, then silence, then a fade-in and the 1 % slow refill; no step anywhere; settled within 5 s. */
static void test_feed_clock_stop(void)
{
    sim_t *s = &s_sim;
    sim_init(s, -22.0);
    sim_run(s, 30.0, 20e6, 300000.0, true);
    sim_run(s, 10.0, -1.0, 0.0, false);
    txt_feed_totals_t o;
    txt_feed_totals(&s->feed, &o);
    printf("clock stop 300 ms: shorts %u, short blocks %u, silent %u, slow %u, zero blocks %u, max step %d\n",
           (unsigned)o.shorts, (unsigned)o.part, (unsigned)o.silent, (unsigned)o.slow, (unsigned)s->zero_blocks,
           (int)s->max_step);
    TEST_ASSERT_EQUAL_UINT32(1, o.shorts);
    TEST_ASSERT_UINT32_WITHIN(5, 30, o.silent);
    TEST_ASSERT_TRUE(o.slow > 50); /* about 1 s of 1 % slow blocks (98 on the host) */
    TEST_ASSERT_LESS_THAN_INT32((int32_t)(1.2f * SIM_SLOPE), s->max_step);
    sim_check_settled(s);
}

/* ------------------------------------------------------------------------- */
/* Meters and rate                                                            */
/* ------------------------------------------------------------------------- */

#define BLK 240

static void test_meter_figures(void)
{
    static int32_t blk[BLK * CH];
    txt_meter_t m;
    txt_meter_init(&m, CH, true);
    /* 1 s: slot 0 a -6 dBFS sine, slot 1 zeros, slot 2 a -70 dBFS sine (quiet), slot 3 full-scale square with a
     * stray low byte in every block. */
    for (int b = 0; b < 200; b++) {
        for (int i = 0; i < BLK; i++) {
            const float ph = 2.0f * PI_F * 1000.0f * (float)(b * BLK + i) / 48000.0f;
            blk[i * CH + 0] = (int32_t)((uint32_t)(int32_t)lrintf(0.5f * sinf(ph) * 8388607.0f) << 8);
            blk[i * CH + 1] = 0;
            blk[i * CH + 2] = (int32_t)((uint32_t)(int32_t)lrintf(3.1623e-4f * sinf(ph) * 8388607.0f) << 8);
            blk[i * CH + 3] = i % 2 ? (int32_t)0x7FFFFF00 : INT32_MIN;
        }
        blk[3 * CH + 3] |= 0x5A;
        txt_meter_block(&m, blk, BLK);
    }
    txt_slot_figures_t f[TXT_TDM_SLOTS];
    txt_meter_finish(&m, 48000, f);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -9.03f, f[0].rms_dbfs);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -6.02f, f[0].peak_dbfs);
    TEST_ASSERT_EQUAL_UINT32(0, f[0].quiet_ms);
    TEST_ASSERT_EQUAL_UINT32(0, f[0].zero_ms);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, f[1].rms_dbfs);
    TEST_ASSERT_EQUAL_UINT32(1000, f[1].zero_ms);
    TEST_ASSERT_EQUAL_UINT32(1000, f[1].quiet_ms);
    TEST_ASSERT_FLOAT_WITHIN(0.3f, -73.0f, f[2].rms_dbfs);
    TEST_ASSERT_EQUAL_UINT32(1000, f[2].quiet_ms);
    TEST_ASSERT_EQUAL_UINT32(0, f[2].zero_ms);
    TEST_ASSERT_EQUAL_UINT32(200 * BLK, f[3].clips);
    TEST_ASSERT_EQUAL_UINT32(200, f[3].low_byte);
    TEST_ASSERT_EQUAL_UINT32(0, f[0].low_byte);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, f[3].peak_dbfs);

    /* A new window; the since-start counters keep counting; 24-bit slots do not count low bytes. */
    txt_meter_block(&m, blk, BLK);
    txt_meter_finish(&m, 48000, f);
    TEST_ASSERT_EQUAL_UINT32(5, f[1].zero_ms);
    TEST_ASSERT_EQUAL_UINT32(201, f[3].low_byte);
    txt_meter_init(&m, CH, false);
    txt_meter_block(&m, blk, BLK);
    txt_meter_finish(&m, 48000, f);
    TEST_ASSERT_EQUAL_UINT32(0, f[3].low_byte);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, txt_peak_dbfs(0));
}

static void test_rate_mppm(void)
{
    TEST_ASSERT_EQUAL_INT32(0, txt_rate_mppm(48000, 1000000, 48000));
    TEST_ASSERT_EQUAL_INT32(20833, txt_rate_mppm(48001, 1000000, 48000)); /* one frame in 48000 */
    /* Tonight's bench: -22 ppm over 946 s. */
    const uint64_t us = 946000000ull;
    const uint64_t frames = (uint64_t)(48000.0 * 946.0 * (1.0 - 22e-6) + 0.5);
    TEST_ASSERT_INT32_WITHIN(30, -22000, txt_rate_mppm(frames, us, 48000));
    TEST_ASSERT_EQUAL_INT32(0, txt_rate_mppm(47000, 999999, 48000)); /* under a second */
    TEST_ASSERT_INT32_WITHIN(1000, -60000000, txt_rate_mppm(45120, 1000000, 48000)); /* a wrong clock, -6 % */
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, txt_rate_mppm(UINT32_MAX, 1000000, 48000));
}

/* ------------------------------------------------------------------------- */
/* Slot order (bench 2026-10-27: hub slot n arrived in S31 slot n+1)           */
/* ------------------------------------------------------------------------- */

/* The words of a TDM bus as the hub sends them: wire slot k of frame f carries the 24-bit sample (k << 20) | f,
 * left-aligned, and (tagged) TXT_TAG_BASE | k in the low byte. */
#define SO_SLOTS 4u

static int32_t so_word(uint32_t k, uint32_t f, bool tagged)
{
    const uint32_t s24 = (k << 20) | (f & 0xFFFFFu);
    return (int32_t)((s24 << 8) | (tagged ? TXT_TAG_BASE | k : 0u));
}

static uint32_t so_slot(int32_t w)
{
    return ((uint32_t)w >> 28) & 7u; /* bits 20..22 of the sample */
}

static uint32_t so_frame(int32_t w)
{
    return ((uint32_t)w >> 8) & 0xFFFFFu;
}

/* A model of the S31's slave receiver: its DMA is a plain stream of words, a chunk being SO_CH frames of SO_SLOTS
 * words; the driver calls word i of a chunk slot i % SO_SLOTS. The hub's master starts every clock at a frame start
 * (slot 0); a clock stop may come after any word; a channel restart drops what the DMA holds. */
#define SO_CH 8u
typedef struct {
    uint32_t hub_word; /* the hub's next word since its clock started */
    int32_t dma[SO_CH * SO_SLOTS * 4];
    uint32_t dma_n;    /* words in the DMA not read yet */
    txt_rx_t ck;
    uint32_t restarts;
} so_model_t;

/* The hub sends `words` words (its clock runs that long). */
static void so_hub_send(so_model_t *m, uint32_t words)
{
    for (uint32_t i = 0; i < words; i++) {
        const uint32_t w = m->hub_word++;
        if (m->dma_n < sizeof m->dma / sizeof m->dma[0]) {
            m->dma[m->dma_n++] = so_word(w % SO_SLOTS, w / SO_SLOTS, false);
        }
    }
}

/* tdm_rx's loop as tx_tdmin.c runs it: one read (a full chunk, or a timeout when the clock does not deliver one), the
 * real txt_rx_on_read(), and a restart that empties the DMA. True with a chunk in out[]. */
static bool so_read(so_model_t *m, int32_t *out, bool restart_on_gap)
{
    const uint32_t chunk = SO_CH * SO_SLOTS;
    const bool full = m->dma_n >= chunk;
    if (full) {
        memcpy(out, m->dma, chunk * sizeof *out);
        memmove(m->dma, m->dma + chunk, (m->dma_n - chunk) * sizeof *out);
        m->dma_n -= chunk;
    }
    const txt_rx_action_t act = txt_rx_on_read(&m->ck, full, !full);
    if (act == TXT_RX_RESTART && restart_on_gap) {
        m->dma_n = 0; /* i2s_channel_disable/enable: DMA and FIFO start again */
        m->restarts++;
        txt_rx_restarted(&m->ck, true);
    }
    return full;
}

/* One chunk while the hub runs: how far the S31's slot 0 is from the hub's (0 = identity), checking that every S31
 * slot holds the one hub slot that rotation says. */
static uint32_t so_rotation(so_model_t *m, bool restart_on_gap)
{
    int32_t out[SO_CH * SO_SLOTS];
    so_hub_send(m, SO_CH * SO_SLOTS);
    TEST_ASSERT_TRUE(so_read(m, out, restart_on_gap));
    const uint32_t rot = so_slot(out[0]);
    for (uint32_t i = 0; i < SO_CH * SO_SLOTS; i++) {
        TEST_ASSERT_EQUAL_UINT32((i + rot) % SO_SLOTS, so_slot(out[i]));
    }
    return rot;
}

static void test_rx_clock_state(void)
{
    txt_rx_t r = {0};
    /* Power-up into a running clock: data at once, no gap seen, so the order is not sure. */
    TEST_ASSERT_EQUAL_INT(TXT_RX_CLOCK_BACK, txt_rx_on_read(&r, true, false));
    TEST_ASSERT_FALSE(r.sure);
    TEST_ASSERT_EQUAL_INT(TXT_RX_NOTHING, txt_rx_on_read(&r, true, false));
    /* The clock stops: one restart for the gap, then waiting. */
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&r, false, true));
    TEST_ASSERT_FALSE(r.clock);
    txt_rx_restarted(&r, true);
    TEST_ASSERT_EQUAL_INT(TXT_RX_NOTHING, txt_rx_on_read(&r, false, true));
    TEST_ASSERT_EQUAL_INT(TXT_RX_NOTHING, txt_rx_on_read(&r, false, true));
    /* The clock comes back: the channel waited in the gap, so the order is sure. */
    TEST_ASSERT_EQUAL_INT(TXT_RX_CLOCK_BACK, txt_rx_on_read(&r, true, false));
    TEST_ASSERT_TRUE(r.sure);
    TEST_ASSERT_FALSE(r.fresh);

    /* Power-up with no clock: the first gap restarts the channel too (it was opened blind). */
    txt_rx_t b = {0};
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&b, false, true));
    txt_rx_restarted(&b, true);
    TEST_ASSERT_EQUAL_INT(TXT_RX_NOTHING, txt_rx_on_read(&b, false, true));
    TEST_ASSERT_EQUAL_INT(TXT_RX_CLOCK_BACK, txt_rx_on_read(&b, true, false));
    TEST_ASSERT_TRUE(b.sure);

    /* A failed restart: the next timeout tries again; a failed read always restarts. */
    txt_rx_t c = {0};
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&c, false, true));
    txt_rx_restarted(&c, false);
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&c, false, true));
    txt_rx_restarted(&c, true);
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&c, false, false));
    TEST_ASSERT_FALSE(c.sure);
}

/* The bench's fault, reproduced by the model: the S31 joins a running bus part way into a frame, or keeps a part frame
 * over a clock stop, and every slot is off for good. With the restart in the gap the hub's next start gives slot
 * identity, wherever the clock stopped. */
static void test_slot_order_model(void)
{
    int32_t out[SO_CH * SO_SLOTS];
    /* Power-up into a running clock: every rotation is possible (the bench had one), and it is not "sure". */
    for (uint32_t phase = 0; phase < SO_SLOTS; phase++) {
        so_model_t m = {0};
        m.hub_word = 1000u * SO_SLOTS + phase;
        TEST_ASSERT_EQUAL_UINT32(phase, so_rotation(&m, true));
        TEST_ASSERT_FALSE(m.ck.sure);
    }
    for (uint32_t stop = 0; stop < SO_SLOTS; stop++) {
        /* Old behaviour (no restart): the hub's clock stops `stop` words into a frame (a reboot), the words stay in
         * the DMA, and the hub's new start at slot 0 lands rotated. */
        so_model_t old = {0};
        TEST_ASSERT_EQUAL_UINT32(0, so_rotation(&old, false));
        so_hub_send(&old, 3u * SO_SLOTS + stop);
        TEST_ASSERT_FALSE(so_read(&old, out, false));
        old.hub_word = 0;
        so_hub_send(&old, SO_CH * SO_SLOTS);
        TEST_ASSERT_TRUE(so_read(&old, out, false)); /* the chunk the old words began */
        /* stop 1 gives rotation 3: S31 slot n + 1 holds hub slot n, the bench's table */
        TEST_ASSERT_EQUAL_UINT32((SO_SLOTS - stop) % SO_SLOTS, so_rotation(&old, false));

        /* The fix: the timeout restarts the channel in the gap; the order is identity and sure again. */
        so_model_t m = {0};
        m.hub_word = 7; /* power-up into a running clock, rotated */
        TEST_ASSERT_EQUAL_UINT32(3, so_rotation(&m, true));
        so_hub_send(&m, 3u * SO_SLOTS + stop);
        TEST_ASSERT_FALSE(so_read(&m, out, true)); /* the gap: restart */
        TEST_ASSERT_FALSE(so_read(&m, out, true)); /* still the gap: no second restart */
        TEST_ASSERT_EQUAL_UINT32(1, m.restarts);
        m.hub_word = 0;
        TEST_ASSERT_EQUAL_UINT32(0, so_rotation(&m, true));
        TEST_ASSERT_TRUE(m.ck.sure);
    }
}

/* A tagged hub stream received from hub word `start` on (start % words = how far the DMA is rotated), in blocks of
 * `frames` frames through the aligner; checks every output frame after the first: word k is wire slot first + k, all
 * words of one hub frame, the tags cleared. */
static void align_run(uint8_t words, uint8_t first, uint32_t start, uint32_t frames, uint32_t blocks)
{
    txt_align_t a;
    TEST_ASSERT_TRUE(txt_align_init(&a, words, first));
    static int32_t buf[240 * TXT_TAG_SLOTS];
    TEST_ASSERT_TRUE(frames * words <= sizeof buf / sizeof buf[0]);
    uint32_t w = start;
    uint32_t checked = 0;
    for (uint32_t b = 0; b < blocks; b++) {
        for (uint32_t i = 0; i < frames * words; i++, w++) {
            buf[i] = so_word(first + w % words, w / words, true);
        }
        TEST_ASSERT_EQUAL_INT(TXT_TAGS_OK, txt_align_block(&a, buf, frames));
        TEST_ASSERT_EQUAL_UINT8((words - start % words) % words, a.last_raw);
        for (uint32_t f = 0; f < frames; f++) {
            const int32_t *fr = buf + f * words;
            if (b == 0 && f == 0) {
                continue; /* the first frame may be part zeros (no carry yet) */
            }
            for (uint32_t k = 0; k < words; k++) {
                TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)fr[k] & 0xFFu);
                TEST_ASSERT_EQUAL_UINT32(first + k, so_slot(fr[k]));
                TEST_ASSERT_EQUAL_UINT32(so_frame(fr[0]), so_frame(fr[k]));
            }
            checked++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(frames * blocks - 1u, checked);
    TEST_ASSERT_EQUAL_UINT32(blocks, a.tagged);
    TEST_ASSERT_EQUAL_UINT32(0, a.moves);
}

static void test_align_every_rotation(void)
{
    for (uint32_t r = 0; r < 4; r++) {
        align_run(4, 0, 4000u + r, 240, 3); /* the firmware's chunk (DMA_FRAMES 240, 5 ms) */
        align_run(4, 0, 4000u + r, 1, 9);   /* a frame a block: every frame crosses a block */
        align_run(4, 0, 4000u + r, 7, 4);
    }
    for (uint32_t r = 0; r < 8; r++) {
        align_run(8, 0, 800u + r, 5, 3); /* an 8-slot frame */
    }
    for (uint32_t r = 0; r < 4; r++) {
        align_run(4, 4, 400u + r, 6, 3); /* the upper half of an 8-slot frame (tags 0xA4..0xA7) */
    }
}

static void test_align_untagged_passes(void)
{
    txt_align_t a;
    TEST_ASSERT_TRUE(txt_align_init(&a, 4, 0));
    int32_t buf[16 * 4];
    int32_t ref[16 * 4];
    for (uint32_t i = 0; i < 16 * 4; i++) {
        buf[i] = ref[i] = so_word((i + 1) % 4, i / 4, false); /* today's hub: low byte 0, rotated by one */
    }
    buf[5] |= 0x01; /* a stray low byte stays for the meter's low-byte count */
    ref[5] |= 0x01;
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_NONE, txt_align_block(&a, buf, 16));
    TEST_ASSERT_EQUAL_MEMORY(ref, buf, sizeof buf);
    TEST_ASSERT_FALSE(a.known);
    TEST_ASSERT_EQUAL_UINT32(1, a.untagged);

    /* Bad sizes: init false, every block unchanged. */
    TEST_ASSERT_FALSE(txt_align_init(&a, 0, 0));
    TEST_ASSERT_FALSE(txt_align_init(&a, 9, 0));
    TEST_ASSERT_FALSE(txt_align_init(&a, 4, 5));
    for (uint32_t i = 0; i < 16 * 4; i++) {
        buf[i] = ref[i] = so_word(i % 4, i / 4, true);
    }
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_NONE, txt_align_block(&a, buf, 16));
    TEST_ASSERT_EQUAL_MEMORY(ref, buf, sizeof buf);
}

/* The aligner's input: frames of 4 tagged words from hub word *w on. */
static void align_fill(int32_t *buf, uint32_t frames, uint32_t *w)
{
    for (uint32_t i = 0; i < frames * 4; i++, (*w)++) {
        buf[i] = so_word(*w % 4, *w / 4, true);
    }
}

/* The rotation changes in the middle of a stream (a clock glitch drops a word): a disagreeing block moves nothing,
 * TXT_ALIGN_CONFIRM in a row do; a bad block is counted and changes nothing; a reset takes the next block at once. */
static void test_align_moves_and_bad_blocks(void)
{
    txt_align_t a;
    TEST_ASSERT_TRUE(txt_align_init(&a, 4, 0));
    const uint32_t frames = 8;
    int32_t buf[8 * 4];
    uint32_t w = 0;
    align_fill(buf, frames, &w);
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_OK, txt_align_block(&a, buf, frames));
    TEST_ASSERT_EQUAL_UINT8(0, a.pos);
    /* One tag damaged: bad, the position stays. */
    align_fill(buf, frames, &w);
    buf[9] = (int32_t)(((uint32_t)buf[9] & ~0xFFu) | (TXT_TAG_BASE | 3u));
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_BAD, txt_align_block(&a, buf, frames));
    TEST_ASSERT_EQUAL_UINT32(1, a.bad);
    TEST_ASSERT_EQUAL_UINT8(0, a.pos);
    /* A word lost: the stream is one word on, slot 0 now at word 3. */
    w++;
    for (uint32_t n = 1; n < TXT_ALIGN_CONFIRM; n++) {
        align_fill(buf, frames, &w);
        TEST_ASSERT_EQUAL_INT(TXT_TAGS_OK, txt_align_block(&a, buf, frames));
        TEST_ASSERT_EQUAL_UINT8(0, a.pos); /* not yet */
        TEST_ASSERT_EQUAL_UINT8(3, a.last_raw);
    }
    align_fill(buf, frames, &w);
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_OK, txt_align_block(&a, buf, frames));
    TEST_ASSERT_EQUAL_UINT8(3, a.pos);
    TEST_ASSERT_EQUAL_UINT32(1, a.moves);
    align_fill(buf, frames, &w);
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_OK, txt_align_block(&a, buf, frames));
    for (uint32_t i = 0; i < frames * 4; i++) {
        TEST_ASSERT_EQUAL_UINT32(i % 4, so_slot(buf[i]));
        TEST_ASSERT_EQUAL_UINT32(so_frame(buf[i - i % 4]), so_frame(buf[i]));
    }
    /* The receiver restarted: the next tagged block sets the position at once. */
    txt_align_reset(&a);
    w += 2;
    align_fill(buf, frames, &w);
    TEST_ASSERT_EQUAL_INT(TXT_TAGS_OK, txt_align_block(&a, buf, frames));
    TEST_ASSERT_EQUAL_UINT8(1, a.pos);
    TEST_ASSERT_EQUAL_UINT32(1, a.moves);
}

/* ------------------------------------------------------------------------- */
/* Slot order during a run (bench 2026-10-27, round 2)                        */
/* ------------------------------------------------------------------------- */

/* Suspects (a) and (b): the S31's own path. Every read is whole frames or it loses the position; a read that is not
 * whole frames makes the order NOT SURE until the next restart in a gap. */
static void test_rx_words_guard(void)
{
    txt_rx_t r = {0};
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&r, false, true));
    txt_rx_restarted(&r, true);
    TEST_ASSERT_EQUAL_INT(TXT_RX_CLOCK_BACK, txt_rx_on_read(&r, true, false));
    TEST_ASSERT_TRUE(r.sure);
    TEST_ASSERT_TRUE(txt_rx_words(&r, 3840, 16)); /* the firmware's read: 240 frames of 4 x 32 bits */
    TEST_ASSERT_TRUE(txt_rx_words(&r, 0, 16));
    TEST_ASSERT_TRUE(txt_rx_words(&r, 2880, 12)); /* 24-bit slots */
    TEST_ASSERT_TRUE(r.sure);
    TEST_ASSERT_FALSE(txt_rx_words(&r, 3836, 16)); /* one word short */
    TEST_ASSERT_FALSE(r.sure);
    TEST_ASSERT_EQUAL_UINT32(1, r.odd_reads);
    TEST_ASSERT_EQUAL_INT(TXT_ORDER_NOT_SURE, txt_order(&r, NULL, NULL));
    /* Only a restart in a gap makes it sure again. */
    TEST_ASSERT_EQUAL_INT(TXT_RX_RESTART, txt_rx_on_read(&r, false, true));
    txt_rx_restarted(&r, true);
    TEST_ASSERT_EQUAL_INT(TXT_ORDER_NO_CLOCK, txt_order(&r, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(TXT_RX_CLOCK_BACK, txt_rx_on_read(&r, true, false));
    TEST_ASSERT_EQUAL_INT(TXT_ORDER_UNVERIFIED, txt_order(&r, NULL, NULL));
}

/* The S31 side of the stream end to end, as tx_tdmin.c runs it: whole DMA chunks into the ring, the ADR-0004
 * controller with its skips and inserts (+-300 ppm), late chunks, a lost stretch (concealment, 1 % slow refill) and a
 * clock stop. Slot c carries a constant (c + 1) * 2^18: interpolation and fades scale all slots of a frame alike, so
 * any word moved between slots shows as a wrong ratio. Not one frame may break it. */
static void feed_identity_run(double ppm)
{
    sim_t *s = &s_sim;
    sim_init(s, ppm);
    const double t_end = 60e6;
    uint64_t checked = 0;
    for (; (double)s->ticks * 10000.0 < t_end; s->ticks++) {
        const double now = (double)s->ticks * 10000.0;
        while (s->next_us <= now) {
            const bool lost = (s->next_us >= 20e6 && s->next_us < 20e6 + 30000.0) ||
                              (s->next_us >= 40e6 && s->next_us < 40e6 + 300000.0);
            const bool late = s->next_us >= 30e6 && s->next_us < 30e6 + 18000.0;
            if (late && now < 30e6 + 18000.0) {
                break;
            }
            if (!lost) {
                for (int i = 0; i < SIM_CHUNK; i++) {
                    for (int c = 0; c < CH; c++) {
                        s->chunk[i * CH + c] = (int32_t)((uint32_t)((c + 1) << 18) << 8);
                    }
                }
                TEST_ASSERT_TRUE(audio_ring_write_all(&s->ring, s->chunk, sizeof s->chunk));
                s->last_arrival_us = s->next_us;
            }
            s->next_us += s->chunk_us;
        }
        const double since = now - s->last_arrival_us;
        txt_feed_block(&s->feed, &s->ring, since >= 0.0 && since < 20000.0 ? (uint32_t)since : 0u, s->in, s->out);
        TEST_ASSERT_EQUAL_UINT32(0, audio_ring_level(&s->ring) % (CH * sizeof(int32_t)));
        for (int j = 0; j < TICK; j++) {
            const int64_t a0 = s->out[j * CH] >> 8;
            for (int c = 1; c < CH; c++) {
                const int64_t ac = s->out[j * CH + c] >> 8;
                /* ac / (c + 1) == a0 / 1, within the rounding of each */
                TEST_ASSERT_TRUE(llabs(ac - a0 * (c + 1)) <= c + 1);
            }
            checked += a0 != 0;
        }
    }
    txt_feed_totals_t o;
    txt_feed_totals(&s->feed, &o);
    printf("identity at %+.0f ppm: %llu frames with signal checked, slips %u inserts %u shorts %u silent %u slow %u\n",
           ppm, (unsigned long long)checked, (unsigned)o.slips, (unsigned)o.inserts, (unsigned)o.shorts,
           (unsigned)o.silent, (unsigned)o.slow);
    TEST_ASSERT_TRUE(checked > 50u * 48000u);
    TEST_ASSERT_TRUE(o.slips + o.inserts > 0);
    TEST_ASSERT_TRUE(o.shorts >= 2);
}

static void test_feed_keeps_slot_identity(void)
{
    feed_identity_run(-300.0);
    feed_identity_run(300.0);
}

/* The bench's quick check: 1 kHz on hub slots 0-3 at -15/-21/-27/-33 dBFS rms (the S31's reading). */
static const float k_quick_rms[4] = {-15.0f, -21.0f, -27.0f, -33.0f};

/* The hub's words, word after word: wire slot w % 4 of frame w / 4, a 1 kHz sine at the slot's level times env[k]
 * (linear gain), tagged or not. */
static int32_t hub_tone(uint32_t w, const float *env, bool tagged)
{
    const uint32_t k = w % 4u;
    const uint32_t f = w / 4u;
    const float amp = powf(10.0f, k_quick_rms[k] / 20.0f) * 1.41421356f * env[k];
    const float x = amp * sinf(2.0f * PI_F * 1000.0f * (float)(f % 48000u) / 48000.0f) * 8388607.0f;
    const uint32_t s24 = (uint32_t)(int32_t)lrintf(x);
    return (int32_t)((s24 << 8) | (tagged ? TXT_TAG_BASE | k : 0u));
}

/* The DMA chunks of a run in which the wire gains one word (a hub TX FIFO underrun: a zero word goes out and
 * every later word lands one slot on) after `slip_after` words; the S31 calls word i of a chunk slot i % 4. */
typedef struct {
    uint32_t hub;     /* the hub's next word */
    uint32_t wire;    /* words on the wire so far */
    uint32_t slip_at; /* wire word at which one extra word goes out (UINT32_MAX: never) */
    bool slipped;
    bool tagged;
    float env[4];
} wire_t;

static void wire_chunk(wire_t *m, int32_t *buf, uint32_t frames)
{
    for (uint32_t i = 0; i < frames * 4u; i++, m->wire++) {
        if (!m->slipped && m->wire == m->slip_at) {
            m->slipped = true;
            buf[i] = 0; /* the underrun's word */
            continue;
        }
        buf[i] = hub_tone(m->hub++, m->env, m->tagged);
    }
}

/* Which hub slot each S31 slot carries in a chunk: by level, against the quick check's table (-1: no match). */
static void chunk_slots(const int32_t *buf, uint32_t frames, int *hub_of)
{
    for (uint32_t c = 0; c < 4; c++) {
        double acc = 0.0;
        for (uint32_t i = 0; i < frames; i++) {
            const double x = (double)buf[i * 4 + c] / 2147483648.0;
            acc += x * x;
        }
        const float db = (float)(10.0 * log10(acc / frames + 1e-20));
        hub_of[c] = -1;
        for (int k = 0; k < 4; k++) {
            if (fabsf(db - k_quick_rms[k]) < 1.0f) {
                hub_of[c] = k;
            }
        }
    }
}

/* Round 2's fault reproduced: right order, then one word more on the wire 3 s into the run. Without tags the
 * S31's slots stay rotated for good (the bench's 'hub slot n -> S31 slot n+1', 'sure' all along); the level
 * detector now turns the order NOT SURE within TXT_ROT_CONFIRM + 1 chunks. With tags the aligner re-frames it: the
 * order is identity again TXT_ALIGN_CONFIRM chunks later and stays so; the verdict is NOT SURE only in between. */
static void test_midrun_slip_untagged_detected(void)
{
    wire_t m = {.slip_at = 3u * 48000u * 4u + 1u, .env = {1, 1, 1, 1}};
    txt_rx_t ck = {.clock = true, .sure = true};
    txt_rot_t rot;
    txt_rot_init(&rot, 4);
    static int32_t buf[240 * 4];
    int hub_of[4];
    uint32_t slip_chunk = UINT32_MAX;
    uint32_t seen_chunk = UINT32_MAX;
    for (uint32_t b = 0; b < 2000; b++) { /* 10 s */
        const bool before = m.slipped;
        wire_chunk(&m, buf, 240);
        if (m.slipped && !before) {
            slip_chunk = b;
        }
        const uint8_t r = txt_rot_block(&rot, buf, 240);
        if (r) {
            TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, seen_chunk); /* reported once */
            TEST_ASSERT_EQUAL_UINT8(1, r);
            seen_chunk = b;
        }
        chunk_slots(buf, 240, hub_of);
        if (slip_chunk == UINT32_MAX) {
            for (int c = 0; c < 4; c++) {
                TEST_ASSERT_EQUAL_INT(c, hub_of[c]);
            }
            TEST_ASSERT_EQUAL_INT(TXT_ORDER_UNVERIFIED, txt_order(&ck, NULL, &rot));
        } else if (b > slip_chunk) {
            for (int c = 0; c < 4; c++) {
                TEST_ASSERT_EQUAL_INT((c + 3) % 4, hub_of[c]); /* the bench's table, for good */
            }
        }
    }
    printf("untagged slip in chunk %u, suspected in chunk %u\n", (unsigned)slip_chunk, (unsigned)seen_chunk);
    TEST_ASSERT_TRUE(seen_chunk > slip_chunk && seen_chunk <= slip_chunk + TXT_ROT_CONFIRM + 1u);
    TEST_ASSERT_EQUAL_INT(TXT_ORDER_NOT_SURE, txt_order(&ck, NULL, &rot));
    TEST_ASSERT_EQUAL_UINT32(1, rot.suspects);
    /* A clock gap (hub restart) restarts the receiver: the detector starts afresh. */
    txt_rot_reset(&rot);
    TEST_ASSERT_EQUAL_INT(TXT_ORDER_UNVERIFIED, txt_order(&ck, NULL, &rot));
}

static void slip_tagged(bool drop)
{
    wire_t m = {.slip_at = 3u * 48000u * 4u + 2u, .env = {1, 1, 1, 1}, .tagged = true};
    txt_rx_t ck = {.clock = true, .sure = true};
    txt_align_t a;
    TEST_ASSERT_TRUE(txt_align_init(&a, 4, 0));
    txt_rot_t rot;
    txt_rot_init(&rot, 4);
    static int32_t buf[240 * 4];
    int hub_of[4];
    uint32_t slip_chunk = UINT32_MAX;
    uint32_t wrong = 0;
    for (uint32_t b = 0; b < 2000; b++) {
        const bool before = m.slipped;
        if (drop && m.wire + 960u > m.slip_at && !m.slipped) {
            /* a word lost instead (an RX FIFO overflow): the hub's word at slip_at never arrives */
            for (uint32_t i = 0; i < 960u; i++, m.wire++) {
                if (m.wire == m.slip_at) {
                    m.hub++;
                    m.slipped = true;
                }
                buf[i] = hub_tone(m.hub++, m.env, true);
            }
        } else {
            wire_chunk(&m, buf, 240);
        }
        if (m.slipped && !before) {
            slip_chunk = b;
        }
        txt_align_block(&a, buf, 240);
        txt_rot_block(&rot, buf, 240);
        for (uint32_t i = 0; i < 960u; i++) {
            if (slip_chunk == UINT32_MAX || b > slip_chunk) {
                TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)buf[i] & 0xFFu); /* tags cleared */
            }
        }
        chunk_slots(buf, 240, hub_of);
        const txt_order_t o = txt_order(&ck, &a, &rot);
        if (b == 0) {
            continue;
        }
        bool identity = true;
        for (int c = 0; c < 4; c++) {
            identity &= hub_of[c] == c;
        }
        if (slip_chunk == UINT32_MAX || b > slip_chunk + TXT_ALIGN_CONFIRM) {
            TEST_ASSERT_TRUE(identity);
            TEST_ASSERT_EQUAL_INT(TXT_ORDER_VERIFIED, o);
        } else if (b > slip_chunk) {
            wrong += !identity;
            if (b < slip_chunk + TXT_ALIGN_CONFIRM) {
                TEST_ASSERT_EQUAL_INT(TXT_ORDER_NOT_SURE, o); /* seen, not yet re-framed */
            }
        }
    }
    printf("tagged %s in chunk %u: %u chunks rotated before the re-frame, moves %u, bad %u\n",
           drop ? "word lost" : "word gained", (unsigned)slip_chunk, (unsigned)wrong, (unsigned)a.moves,
           (unsigned)a.bad);
    TEST_ASSERT_TRUE(slip_chunk != UINT32_MAX);
    TEST_ASSERT_EQUAL_UINT32(1, a.moves);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(TXT_ALIGN_CONFIRM, wrong);
}

static void test_midrun_slip_tagged_reframed(void)
{
    slip_tagged(false);
    slip_tagged(true);
}

/* No false alarm where nothing slipped: the stream opening (silence -> tones) and closing, all slots fading
 * together, equal levels, one slot muted, and 10 minutes of film-like content (every slot its own bursts of
 * dialogue, 100-800 ms, -15..-40 dB, pauses). */
static void test_rot_no_false_alarm(void)
{
    txt_rot_t rot;
    txt_rot_init(&rot, 4);
    static int32_t buf[240 * 4];
    wire_t m = {.slip_at = UINT32_MAX};
    /* silence, open, 2 s, all fade -30 dB over 1 s, back, slot 2 muted, equal levels, close, silence */
    for (uint32_t b = 0; b < 3000; b++) {
        const float t = (float)b * 0.005f;
        for (int k = 0; k < 4; k++) {
            float e = t < 1.0f ? 0.0f : 1.0f;
            if (t >= 3.0f && t < 4.0f) {
                e = powf(10.0f, -1.5f * (t - 3.0f));
            }
            if (t >= 5.0f && t < 7.0f && k == 2) {
                e = 0.0f;
            }
            if (t >= 7.0f && t < 10.0f) {
                e = powf(10.0f, (-21.0f - k_quick_rms[k]) / 20.0f); /* all at -21 */
            }
            if (t >= 12.0f) {
                e = 0.0f;
            }
            m.env[k] = e;
        }
        wire_chunk(&m, buf, 240);
        TEST_ASSERT_EQUAL_UINT8(0, txt_rot_block(&rot, buf, 240));
    }
    /* Film-like: 10 minutes. */
    txt_rot_init(&rot, 4);
    float lvl[4] = {0};
    uint32_t left[4] = {0};
    s_rng = 0xC0FFEEu;
    uint32_t alarms = 0;
    for (uint32_t b = 0; b < 120000; b++) {
        for (int k = 0; k < 4; k++) {
            if (left[k] == 0) {
                left[k] = 20u + rnd() % 141u; /* 100-800 ms */
                const bool talk = rnd() % 3u != 0u;
                const float db = -15.0f - (float)(rnd() % 26u);
                lvl[k] = talk ? powf(10.0f, (db - k_quick_rms[k]) / 20.0f) : 0.0f;
            }
            left[k]--;
            m.env[k] = lvl[k];
        }
        wire_chunk(&m, buf, 240);
        alarms += txt_rot_block(&rot, buf, 240) != 0;
    }
    printf("film-like 10 min: %u false rotation alarm(s)\n", (unsigned)alarms);
    TEST_ASSERT_EQUAL_UINT32(0, alarms);
}

/* ------------------------------------------------------------------------- */
/* liblc3 as the TDM input feeds it                                           */
/* ------------------------------------------------------------------------- */

/* A 1 kHz sine at -12 dBFS from the TDM layout (left-aligned, 4 channels, slot 2), at 48 kHz through
 * tx_pcm_pick (S24 in 32) or at 24 kHz through the half-band first, encoded and decoded with liblc3: the decoded
 * tone comes back with an SNR above 15 dB once the delay is skipped (host GCC: 24.8 dB at 48 kHz, 21.4 at 24 kHz;
 * a wrong format or channel gives about 0 dB). */
static void lc3_round_trip(uint32_t sr, uint16_t nbytes)
{
    const int ns = (int)(sr / 100);
    void *emem = malloc(lc3_encoder_size(10000, (int)sr));
    void *dmem = malloc(lc3_decoder_size(10000, (int)sr));
    TEST_ASSERT_NOT_NULL(emem);
    TEST_ASSERT_NOT_NULL(dmem);
    lc3_encoder_t enc = lc3_setup_encoder(10000, (int)sr, (int)sr, emem);
    lc3_decoder_t dec = lc3_setup_decoder(10000, (int)sr, (int)sr, dmem);
    TEST_ASSERT_NOT_NULL(enc);
    TEST_ASSERT_NOT_NULL(dec);
    const int delay = lc3_delay_samples(10000, (int)sr);
    enum { BLOCKS = 40 };
    static int32_t tdm[TICK * CH];
    static int32_t out24[(TICK / 2) * CH];
    static float work[TICK + TICK / 2];
    static int32_t pcm[TICK];
    static int32_t decoded[BLOCKS * TICK];
    static float ideal[BLOCKS * TICK];
    uint8_t frame[400];
    dsp_hb_decim_t hb;
    dsp_hb_decim_init(&hb);
    const float amp = 0.25f;
    for (int b = 0; b < BLOCKS; b++) {
        for (int i = 0; i < TICK; i++) {
            const float x = amp * sinf(2.0f * PI_F * 1000.0f * (float)(b * TICK + i) / 48000.0f);
            for (int c = 0; c < CH; c++) {
                tdm[i * CH + c] = c == 2 ? (int32_t)((uint32_t)(int32_t)lrintf(x * 8388607.0f) << 8) : 0;
            }
        }
        const int32_t *src = tdm;
        uint32_t n = TICK;
        if (sr == 24000) {
            TEST_ASSERT_EQUAL(TICK / 2, tx_decim_channel(&hb, tdm, CH, 2, TICK, work, out24));
            src = out24;
            n = TICK / 2;
        }
        TEST_ASSERT_EQUAL((size_t)ns * 4, tx_pcm_pick(src, CH, 2, n, TXB_PCM_S24_IN32, pcm));
        TEST_ASSERT_EQUAL_INT(0, lc3_encode(enc, LC3_PCM_FORMAT_S24, pcm, 1, nbytes, frame));
        TEST_ASSERT_EQUAL_INT(0, lc3_decode(dec, frame, nbytes, LC3_PCM_FORMAT_S24, &decoded[b * ns], 1));
        for (int i = 0; i < ns; i++) {
            ideal[b * ns + i] = amp * sinf(2.0f * PI_F * 1000.0f * (float)(b * ns + i) / (float)sr);
        }
    }
    /* The half-band adds DSP_HB_DELAY input samples (half as many output samples) of delay at 24 kHz. */
    const int total_delay = delay + (sr == 24000 ? DSP_HB_DELAY / 2 : 0);
    double sig = 0.0;
    double err = 0.0;
    double best = 1e30;
    int best_shift = 0;
    for (int shift = total_delay - 2; shift <= total_delay + 2; shift++) {
        double e = 0.0;
        for (int i = 10 * ns; i < BLOCKS * ns; i++) {
            const double y = (double)decoded[i] / 8388607.0;
            const double d = y - (double)ideal[i - shift];
            e += d * d;
        }
        if (e < best) {
            best = e;
            best_shift = shift;
        }
    }
    for (int i = 10 * ns; i < BLOCKS * ns; i++) {
        const double y = (double)decoded[i] / 8388607.0;
        const double d = y - (double)ideal[i - best_shift];
        sig += (double)ideal[i - best_shift] * (double)ideal[i - best_shift];
        err += d * d;
    }
    const double snr = 10.0 * log10(sig / (err > 1e-20 ? err : 1e-20));
    printf("liblc3 %u Hz %u B: delay %d samples (codec %d), SNR %.1f dB\n", (unsigned)sr, nbytes, best_shift, delay, snr);
    TEST_ASSERT_TRUE(snr > 15.0);
    free(emem);
    free(dmem);
}

static void test_liblc3_round_trip_48k(void)
{
    lc3_round_trip(48000, 100); /* 48_2 */
}

static void test_liblc3_round_trip_24k(void)
{
    lc3_round_trip(24000, 60); /* 24_2 */
}

/* liblc3 is deterministic: two encoders fed the same block give the same frame (what sharing an encoder between
 * on-air slots relies on), and its encoder fits the RAM the firmware reserves per encoder. */
static void test_liblc3_deterministic_and_small(void)
{
    void *m1 = malloc(lc3_encoder_size(10000, 48000));
    void *m2 = malloc(lc3_encoder_size(10000, 48000));
    lc3_encoder_t e1 = lc3_setup_encoder(10000, 48000, 48000, m1);
    lc3_encoder_t e2 = lc3_setup_encoder(10000, 48000, 48000, m2);
    static int32_t pcm[TICK];
    uint8_t f1[100];
    uint8_t f2[100];
    for (int b = 0; b < 5; b++) {
        for (int i = 0; i < TICK; i++) {
            pcm[i] = (int32_t)(rnd() & 0xFFFFFF) - 0x800000;
        }
        TEST_ASSERT_EQUAL_INT(0, lc3_encode(e1, LC3_PCM_FORMAT_S24, pcm, 1, 100, f1));
        TEST_ASSERT_EQUAL_INT(0, lc3_encode(e2, LC3_PCM_FORMAT_S24, pcm, 1, 100, f2));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(f1, f2, 100);
    }
    printf("liblc3 encoder state: %u B at 48 kHz, %u B at 24 kHz\n", lc3_encoder_size(10000, 48000),
           lc3_encoder_size(10000, 24000));
    TEST_ASSERT_LESS_THAN_UINT32(8192, lc3_encoder_size(10000, 48000));
    free(m1);
    free(m2);
}

void run_tdmin_tests(void);
void run_tdmin_tests(void)
{
    RUN_TEST(test_plan_identity);
    RUN_TEST(test_plan_budget);
    RUN_TEST(test_plan_sharing);
    RUN_TEST(test_plan_six_slots_and_limits);
    RUN_TEST(test_stretch_copy_is_bit_exact);
    RUN_TEST(test_stretch_matches_drift_c);
    RUN_TEST(test_stretch_clips);
    RUN_TEST(test_stretch_silence);
    RUN_TEST(test_feed_steady_minus22ppm);
    RUN_TEST(test_feed_steady_plus80ppm);
    RUN_TEST(test_feed_late_chunk);
    RUN_TEST(test_feed_clock_stop);
    RUN_TEST(test_meter_figures);
    RUN_TEST(test_rate_mppm);
    RUN_TEST(test_rx_clock_state);
    RUN_TEST(test_slot_order_model);
    RUN_TEST(test_align_every_rotation);
    RUN_TEST(test_align_untagged_passes);
    RUN_TEST(test_align_moves_and_bad_blocks);
    RUN_TEST(test_rx_words_guard);
    RUN_TEST(test_feed_keeps_slot_identity);
    RUN_TEST(test_midrun_slip_untagged_detected);
    RUN_TEST(test_midrun_slip_tagged_reframed);
    RUN_TEST(test_rot_no_false_alarm);
    RUN_TEST(test_liblc3_round_trip_48k);
    RUN_TEST(test_liblc3_round_trip_24k);
    RUN_TEST(test_liblc3_deterministic_and_small);
}
