/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "dsp_util.h"
#include "unity.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FS     48000
#define TWO_PI 6.283185307179586

/* ---------------- half-band decimator ---------------- */

#define HB_N 19200
static float hb_in[HB_N];
static float hb_out[HB_N / 2];

/* Gain in dB of the decimator for a sine at freq_hz (steady state, transient skipped). */
static double hb_gain_db(double freq_hz, double amp)
{
    dsp_hb_decim_t d;
    dsp_hb_decim_init(&d);
    for (int i = 0; i < HB_N; i++) {
        hb_in[i] = (float)(amp * sin(TWO_PI * freq_hz * i / FS + 0.3));
    }
    size_t n = dsp_hb_decim_process_f32(&d, hb_in, HB_N, 1, hb_out);
    TEST_ASSERT_EQUAL_size_t(HB_N / 2, n);
    double ss = 0.0;
    int cnt = 0;
    for (size_t i = 200; i < n; i++) {
        ss += (double)hb_out[i] * hb_out[i];
        cnt++;
    }
    double rms = sqrt(ss / cnt);
    return 20.0 * log10(rms / (amp / sqrt(2.0)) + 1e-300);
}

static void test_halfband_passband_flat(void)
{
    const double freqs[] = {100.0, 1000.0, 5000.0, 8000.0, 10500.0};
    for (size_t i = 0; i < sizeof freqs / sizeof freqs[0]; i++) {
        double g = hb_gain_db(freqs[i], 0.5);
        TEST_ASSERT_DOUBLE_WITHIN(0.02, 0.0, g);
    }
}

static void test_halfband_stopband_80db(void)
{
    const double freqs[] = {13500.0, 14000.0, 18000.0, 23000.0};
    for (size_t i = 0; i < sizeof freqs / sizeof freqs[0]; i++) {
        double g = hb_gain_db(freqs[i], 1.0);
        TEST_ASSERT_TRUE_MESSAGE(g <= -80.0, "stopband attenuation below 80 dB");
    }
}

static void test_halfband_block_size_independent(void)
{
    static float a[4800], b[2400], c[2400];
    for (int i = 0; i < 4800; i++) {
        a[i] = (float)sin(i * 0.37) * 0.7f;
    }
    dsp_hb_decim_t d1, d2;
    dsp_hb_decim_init(&d1);
    dsp_hb_decim_init(&d2);
    size_t n1 = dsp_hb_decim_process_f32(&d1, a, 4800, 1, b);
    size_t n2 = 0, pos = 0;
    const size_t sizes[] = {1, 7, 480, 3, 1000, 13};
    int k = 0;
    while (pos < 4800) {
        size_t len = sizes[k++ % 6];
        if (len > 4800 - pos) {
            len = 4800 - pos;
        }
        n2 += dsp_hb_decim_process_f32(&d2, a + pos, len, 1, c + n2);
        pos += len;
    }
    TEST_ASSERT_EQUAL_size_t(n1, n2);
    TEST_ASSERT_EQUAL_MEMORY(b, c, n1 * sizeof(float));
}

static void test_halfband_s16_stride_picks_channel(void)
{
    static int16_t st[2 * 9600], outl[4800], outr[4800];
    for (int i = 0; i < 9600; i++) {
        st[2 * i] = (int16_t)lrint(16000.0 * sin(TWO_PI * 1000.0 * i / FS));
        st[2 * i + 1] = (int16_t)lrint(30000.0 * sin(TWO_PI * 18000.0 * i / FS));
    }
    dsp_hb_decim_t dl, dr;
    dsp_hb_decim_init(&dl);
    dsp_hb_decim_init(&dr);
    TEST_ASSERT_EQUAL_size_t(4800, dsp_hb_decim_process_s16(&dl, st, 9600, 2, outl));
    TEST_ASSERT_EQUAL_size_t(4800, dsp_hb_decim_process_s16(&dr, st + 1, 9600, 2, outr));
    int16_t maxl = 0, maxr = 0;
    for (int i = 100; i < 4800; i++) {
        if (abs(outl[i]) > maxl) {
            maxl = (int16_t)abs(outl[i]);
        }
        if (abs(outr[i]) > maxr) {
            maxr = (int16_t)abs(outr[i]);
        }
    }
    TEST_ASSERT_INT_WITHIN(20, 16000, maxl);
    TEST_ASSERT_LESS_OR_EQUAL_INT(3, maxr); /* 18 kHz removed: < -80 dB of 30000 plus rounding */
}

/* ---------------- formats ---------------- */

static void test_format_s16_f32_roundtrip_and_saturation(void)
{
    int16_t in[5] = {0, 1, -1, INT16_MAX, INT16_MIN}, back[5];
    float f[5];
    dsp_s16_to_f32(in, f, 5);
    dsp_f32_to_s16(f, back, 5);
    TEST_ASSERT_EQUAL_INT16_ARRAY(in, back, 5);

    float hot[4] = {1.5f, -2.0f, 0.99999f, 0.5f / 32768.0f};
    int16_t o[4];
    dsp_f32_to_s16(hot, o, 4);
    TEST_ASSERT_EQUAL_INT16(INT16_MAX, o[0]);
    TEST_ASSERT_EQUAL_INT16(INT16_MIN, o[1]);
    TEST_ASSERT_EQUAL_INT16(INT16_MAX, o[2]);
    TEST_ASSERT_EQUAL_INT16(0, o[3]); /* round half to even */
}

static void test_format_slot32(void)
{
    for (int v = -32768; v <= 32767; v += 97) {
        TEST_ASSERT_EQUAL_INT16(v, dsp_slot32_to_s16(dsp_s16_to_slot32((int16_t)v)));
    }
    TEST_ASSERT_EQUAL_INT16(1, dsp_slot32_to_s16(0x8000));
    TEST_ASSERT_EQUAL_INT16(0, dsp_slot32_to_s16(0x7FFF));
    TEST_ASSERT_EQUAL_INT16(0, dsp_slot32_to_s16(-0x8000));
    TEST_ASSERT_EQUAL_INT16(-1, dsp_slot32_to_s16(-0x8001));
    TEST_ASSERT_EQUAL_INT16(INT16_MAX, dsp_slot32_to_s16(INT32_MAX));
    TEST_ASSERT_EQUAL_INT16(INT16_MIN, dsp_slot32_to_s16(INT32_MIN));

    float f[3] = {1.0f, -1.0f, 0.5f};
    int32_t s[3];
    float back[3];
    dsp_f32_to_slot32_block(f, s, 3);
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00, (uint32_t)s[0]);
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, s[1]);
    TEST_ASSERT_EQUAL_HEX32(0x40000000, (uint32_t)s[2]);
    s[2] |= 0x7F; /* low byte is ignored */
    dsp_slot32_to_f32_block(s, back, 3);
    TEST_ASSERT_EQUAL_FLOAT(8388607.0f / 8388608.0f, back[0]);
    TEST_ASSERT_EQUAL_FLOAT(-1.0f, back[1]);
    TEST_ASSERT_EQUAL_FLOAT(0.5f, back[2]);
}

static void test_format_interleave_roundtrip(void)
{
    int16_t il[12], back[12], c0[4], c1[4], c2[4];
    for (int i = 0; i < 12; i++) {
        il[i] = (int16_t)(i * 11 - 50);
    }
    int16_t *outs[3] = {c0, c1, c2};
    dsp_deinterleave_s16(il, 4, 3, outs);
    TEST_ASSERT_EQUAL_INT16(il[4], c1[1]);
    TEST_ASSERT_EQUAL_INT16(il[11], c2[3]);
    const int16_t *ins[3] = {c0, c1, c2};
    dsp_interleave_s16(ins, 4, 3, back);
    TEST_ASSERT_EQUAL_INT16_ARRAY(il, back, 12);
}

/* ---------------- meters ---------------- */

static void test_meter_full_scale_sine_rms(void)
{
    static int16_t x[4800];
    for (int i = 0; i < 4800; i++) {
        x[i] = (int16_t)lrint(32767.0 * sin(TWO_PI * 1000.0 * i / FS));
    }
    dsp_meter_t m;
    dsp_meter_init(&m, FS, 1000, 20.0f);
    dsp_meter_process_s16(&m, x, 4800, 1);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -3.0103f, m.rms_dbfs);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, m.peak_dbfs);
    TEST_ASSERT_EQUAL_UINT32(100, m.clips); /* the 32767 crest once per 1 kHz cycle */

    static float xf[4800];
    for (int i = 0; i < 4800; i++) {
        xf[i] = (float)(0.1 * sin(TWO_PI * 997.0 * i / FS));
    }
    dsp_meter_process_f32(&m, xf, 4800, 1);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, -23.0103f, m.rms_dbfs);

    static int32_t x32[4800];
    for (int i = 0; i < 4800; i++) {
        x32[i] = (int32_t)lrint(0.5 * 2147483647.0 * sin(TWO_PI * 1000.0 * i / FS));
    }
    dsp_meter_process_s32(&m, x32, 4800, 1);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -9.0309f, m.rms_dbfs);
}

static void test_meter_clip_count_and_stride(void)
{
    int16_t x[10] = {INT16_MAX, 0, INT16_MAX, 5, INT16_MIN, 0, 100, 0, INT16_MIN, 0};
    dsp_meter_t m;
    dsp_meter_init(&m, FS, 100, 20.0f);
    dsp_meter_process_s16(&m, x, 5, 2); /* channel 0 only: MAX, MAX, MIN, 100, MIN */
    TEST_ASSERT_EQUAL_UINT32(4, m.clips);
    dsp_meter_process_s16(&m, x + 1, 5, 2); /* channel 1: 0,5,0,0,0 */
    TEST_ASSERT_EQUAL_UINT32(4, m.clips);
}

static void test_meter_peak_hold_and_decay(void)
{
    static float loud[480], quiet[480];
    for (int i = 0; i < 480; i++) {
        loud[i] = (i == 10) ? 0.5f : 0.0f;         /* -6.02 dBFS peak */
        quiet[i] = (i == 10) ? 0.01f : 0.0f;       /* -40 dBFS peak */
    }
    dsp_meter_t m;
    dsp_meter_init(&m, FS, 1000, 20.0f); /* hold 1 s, then 20 dB/s */
    dsp_meter_process_f32(&m, loud, 480, 1);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -6.0206f, m.hold_dbfs);
    for (int b = 0; b < 100; b++) { /* 1.0 s */
        dsp_meter_process_f32(&m, quiet, 480, 1);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -6.0206f, m.hold_dbfs);
    for (int b = 0; b < 50; b++) { /* +0.5 s decaying */
        dsp_meter_process_f32(&m, quiet, 480, 1);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -16.0206f, m.hold_dbfs);
    for (int b = 0; b < 200; b++) { /* long enough to meet the current peak */
        dsp_meter_process_f32(&m, quiet, 480, 1);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -40.0f, m.hold_dbfs);
}

static void test_silence_detector_timing(void)
{
    static int16_t low[480], loud[480];
    for (int i = 0; i < 480; i++) {
        low[i] = (int16_t)lrint(32767.0 * 0.000316 * sin(TWO_PI * 1000.0 * i / FS)); /* ~ -73 dBFS RMS */
        loud[i] = (int16_t)lrint(3000.0 * sin(TWO_PI * 1000.0 * i / FS));
    }
    dsp_meter_t m;
    dsp_silence_t s;
    dsp_meter_init(&m, FS, 100, 20.0f);
    dsp_silence_init(&s, FS, DSP_SILENCE_DEFAULT_DBFS, 2000);
    for (int b = 1; b <= 200; b++) {
        dsp_meter_process_s16(&m, low, 480, 1);
        bool silent = dsp_silence_update(&s, m.rms_dbfs, 480);
        if (b < 200) {
            TEST_ASSERT_FALSE(silent);
        } else {
            TEST_ASSERT_TRUE(silent); /* exactly 2.000 s below -60 dBFS */
        }
    }
    dsp_meter_process_s16(&m, loud, 480, 1);
    TEST_ASSERT_FALSE(dsp_silence_update(&s, m.rms_dbfs, 480));
    TEST_ASSERT_EQUAL_FLOAT(DSP_DBFS_FLOOR, dsp_lin_to_dbfs(0.0f));
}

/* ---------------- tones ---------------- */

static void test_beep_period_exact_over_one_hour(void)
{
    static float blk[441];
    dsp_beep_t b;
    dsp_beep_init(&b, 1000.0f, -6.0f, 50, 1000, 1000, FS);
    uint64_t n = 0, total = 3600ull * FS;
    uint32_t onsets = 0, bad = 0;
    float prev = 0.0f;
    uint64_t run_start = 0;
    while (n < total) {
        size_t len = sizeof blk / sizeof blk[0];
        if (len > total - n) {
            len = (size_t)(total - n);
        }
        dsp_beep_fill_f32(&b, blk, len, 1);
        for (size_t i = 0; i < len; i++, n++) {
            if (blk[i] != 0.0f && prev == 0.0f) {
                if (n != (uint64_t)onsets * FS) {
                    bad++;
                }
                onsets++;
                run_start = n;
            } else if (blk[i] == 0.0f && prev != 0.0f) {
                if (n - run_start != 2400) {
                    bad++;
                }
            }
            prev = blk[i];
        }
    }
    TEST_ASSERT_EQUAL_UINT32(3600, onsets);
    TEST_ASSERT_EQUAL_UINT32(0, bad);
}

static void test_sine_level_and_frequency(void)
{
    static float x[48000];
    dsp_sine_t s;
    dsp_sine_init(&s, 1000.0f, -6.0206f, FS);
    dsp_sine_fill_f32(&s, x, 48000, 1);
    double ss = 0.0;
    int zc = 0;
    for (int i = 0; i < 48000; i++) {
        ss += (double)x[i] * x[i];
        if (i > 0 && x[i - 1] < 0.0f && x[i] >= 0.0f) {
            zc++;
        }
    }
    TEST_ASSERT_DOUBLE_WITHIN(0.01, -9.031, 10.0 * log10(ss / 48000.0));
    TEST_ASSERT_INT_WITHIN(1, 1000, zc);
}

static void test_idtone_beep_count(void)
{
    static float x[3 * FS];
    for (unsigned stream = 0; stream < 4; stream++) {
        dsp_idtone_t t;
        dsp_idtone_init(&t, stream, -12.0f, FS);
        dsp_idtone_fill_f32(&t, x, 3 * FS, 1);
        unsigned bursts = 0;
        for (int i = 0; i < 3 * FS; i++) {
            if (x[i] != 0.0f && (i == 0 || x[i - 1] == 0.0f)) {
                bursts++;
            }
        }
        TEST_ASSERT_EQUAL_UINT(stream + 1, bursts);
    }
    TEST_ASSERT_EQUAL_FLOAT(440.0f, dsp_idtone_freq(0));
    TEST_ASSERT_EQUAL_FLOAT(880.0f, dsp_idtone_freq(2));
}

/* ---------------- delay line ---------------- */

static void test_delay_exact_multichannel(void)
{
    static int16_t store[1024 * 2], io[2 * 2000];
    dsp_delay_t d;
    TEST_ASSERT_TRUE(dsp_delay_init(&d, store, 1024, 2, 300, 480));
    memset(io, 0, sizeof io);
    io[2 * 5] = 1000;
    io[2 * 7 + 1] = -1000;
    dsp_delay_process_s16(&d, io, io, 2000); /* in place */
    for (int f = 0; f < 2000; f++) {
        int16_t e0 = (f == 305) ? 1000 : 0;
        int16_t e1 = (f == 307) ? -1000 : 0;
        TEST_ASSERT_EQUAL_INT16(e0, io[2 * f]);
        TEST_ASSERT_EQUAL_INT16(e1, io[2 * f + 1]);
    }
    TEST_ASSERT_FALSE(dsp_delay_set(&d, 1024));
}

static void test_delay_change_is_click_free(void)
{
    enum { N = 12000 };
    static int16_t store[1024], in[N], out[N];
    for (int i = 0; i < N; i++) {
        in[i] = (int16_t)lrint(10000.0 * sin(TWO_PI * 1000.0 * i / FS));
    }
    dsp_delay_t d;
    TEST_ASSERT_TRUE(dsp_delay_init(&d, store, 1024, 1, 100, 480));
    dsp_delay_process_s16(&d, in, out, 5000);
    TEST_ASSERT_TRUE(dsp_delay_set(&d, 700));
    dsp_delay_process_s16(&d, in + 5000, out + 5000, 200);
    TEST_ASSERT_TRUE(dsp_delay_set(&d, 250)); /* queued behind the running fade */
    TEST_ASSERT_EQUAL_UINT32(250, dsp_delay_get(&d));
    dsp_delay_process_s16(&d, in + 5200, out + 5200, N - 5200);

    int maxstep = 0;
    for (int i = 1; i < N; i++) {
        int step = abs(out[i] - out[i - 1]);
        if (step > maxstep) {
            maxstep = step;
        }
    }
    TEST_ASSERT_LESS_OR_EQUAL_INT(2000, maxstep); /* pure sine step is ~1305; a jump would be up to 20000 */
    for (int i = 7000; i < N; i++) {
        TEST_ASSERT_EQUAL_INT16(in[i - 250], out[i]);
    }
}

void run_dsp_util_tests(void)
{
    RUN_TEST(test_halfband_passband_flat);
    RUN_TEST(test_halfband_stopband_80db);
    RUN_TEST(test_halfband_block_size_independent);
    RUN_TEST(test_halfband_s16_stride_picks_channel);
    RUN_TEST(test_format_s16_f32_roundtrip_and_saturation);
    RUN_TEST(test_format_slot32);
    RUN_TEST(test_format_interleave_roundtrip);
    RUN_TEST(test_meter_full_scale_sine_rms);
    RUN_TEST(test_meter_clip_count_and_stride);
    RUN_TEST(test_meter_peak_hold_and_decay);
    RUN_TEST(test_silence_detector_timing);
    RUN_TEST(test_beep_period_exact_over_one_hour);
    RUN_TEST(test_sine_level_and_frequency);
    RUN_TEST(test_idtone_beep_count);
    RUN_TEST(test_delay_exact_multichannel);
    RUN_TEST(test_delay_change_is_click_free);
}
