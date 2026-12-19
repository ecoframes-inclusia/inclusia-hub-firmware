/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for tx_bench_util: the bench console's commands, the synthetic 24-bit source and the sample
 * formats handed to the LC3 and Opus encoders.
 */
#include "tx_bench_util.h"
#include "unity.h"

#include <math.h>
#include <string.h>

static void expect(const char *line, txb_cmd_type_t t, int a, int b)
{
    tx_bench_cmd_t c = tx_bench_parse(line);
    TEST_ASSERT_EQUAL_INT_MESSAGE(t, c.type, line);
    TEST_ASSERT_EQUAL_INT_MESSAGE(a, c.a, line);
    TEST_ASSERT_EQUAL_INT_MESSAGE(b, c.b, line);
}

static void expect_err(const char *line)
{
    tx_bench_cmd_t c = tx_bench_parse(line);
    TEST_ASSERT_EQUAL_INT_MESSAGE(TXB_CMD_ERR, c.type, line);
    TEST_ASSERT_NOT_NULL(c.err);
}

static void test_parse_the_ladder_commands(void)
{
    expect("", TXB_CMD_NONE, 0, 0);
    expect("   \r", TXB_CMD_NONE, 0, 0);
    expect("help", TXB_CMD_HELP, 0, 0);
    expect("?", TXB_CMD_HELP, 0, 0);
    expect("bench", TXB_CMD_HELP, 0, 0);
    expect("stats", TXB_CMD_STATS, 0, 0);
    expect("reset", TXB_CMD_RESET, 0, 0);
    expect("src auto", TXB_CMD_SRC, TXB_SRC_AUTO, 0);
    expect("src synth", TXB_CMD_SRC, TXB_SRC_SYNTH, 0);
    expect("SRC TDM", TXB_CMD_SRC, TXB_SRC_TDM, 0);
    expect("src clip", TXB_CMD_SRC, TXB_SRC_CLIP, 0);
    expect("step 2 1", TXB_CMD_STEP, 2, 1);
    expect("  step   4   4  ", TXB_CMD_STEP, 4, 4);
    expect("bench step 0 3", TXB_CMD_STEP, 0, 3);
    expect("lc3 0", TXB_CMD_LC3, 0, 0);
    expect("lc3 4", TXB_CMD_LC3, 4, 0);
    expect("lc3 rate 48", TXB_CMD_LC3_RATE, 48, 0);
    expect("lc3 rate 24", TXB_CMD_LC3_RATE, 24, 0);
    expect("lc3 bits 24", TXB_CMD_LC3_BITS, 24, 0);
    expect("lc3 bits 16", TXB_CMD_LC3_BITS, 16, 0);
    expect("lc3 bytes 120", TXB_CMD_LC3_BYTES, 120, 0);
    expect("opus 2", TXB_CMD_OPUS, 2, 0);
    expect("opus 3 64", TXB_CMD_OPUS, 3, 64);
    expect("opus 1 128", TXB_CMD_OPUS, 1, 128);
    expect("opus kbps 64", TXB_CMD_OPUS_KBPS, 64, 0);
    expect("opus cx 1", TXB_CMD_OPUS_CX, 1, 0);
    expect("opus core 1", TXB_CMD_OPUS_CORE, 1, 0);
    expect("opus dither on", TXB_CMD_OPUS_DITHER, 1, 0);
    expect("opus dither OFF", TXB_CMD_OPUS_DITHER, 0, 0);
    expect("tdm 24", TXB_CMD_TDM_BITS, 24, 0);
    expect("tdm 32", TXB_CMD_TDM_BITS, 32, 0);
    expect("tdm r 8", TXB_CMD_TDM_RATIO, 8, 0);
    expect("tdm r 7 apll", TXB_CMD_TDM_RATIO, 7, 0);
    expect("tdm r 3 xtal", TXB_CMD_TDM_RATIO, 3, 1);
    expect("lc3 rs half", TXB_CMD_LC3_RS, TXB_RS_HALF, 0);
    expect("lc3 rs ASRC", TXB_CMD_LC3_RS, TXB_RS_ASRC, 0);
    expect("opus split 0", TXB_CMD_OPUS_SPLIT, 0, 0);
    expect("opus split 4", TXB_CMD_OPUS_SPLIT, 4, 0);
    expect("opus slack 0", TXB_CMD_OPUS_SLACK, 0, 0);
    expect("opus slack 2", TXB_CMD_OPUS_SLACK, 2, 0);
}

static void test_parse_rejects_what_it_cannot_do(void)
{
    expect_err("lc3 5");
    expect_err("lc3 -1");
    expect_err("lc3 2x");
    expect_err("lc3 rate 32");
    expect_err("lc3 bits 20");
    expect_err("lc3 bytes 19");
    expect_err("opus 5");
    expect_err("opus 2 96");
    expect_err("opus cx 11");
    expect_err("opus core 2");
    expect_err("opus dither 1");
    expect_err("step 2");
    expect_err("step 5 0");
    expect_err("tdm 16");
    expect_err("tdm r 9");
    expect_err("tdm r 2");
    expect_err("tdm r 8 rcfast");
    expect_err("src i2s");
    expect_err("t1");
    expect_err("lc3 1 2 3 4 5");
    expect_err("averyveryverylongword");
    expect_err("lc3 rs sinc");
    expect_err("lc3 rs");
    expect_err("opus split 5");
    expect_err("opus slack 3");
    expect_err("opus slack -1");
}

static void test_src_names(void)
{
    TEST_ASSERT_EQUAL_STRING("auto", tx_bench_src_name(TXB_SRC_AUTO));
    TEST_ASSERT_EQUAL_STRING("synth", tx_bench_src_name(TXB_SRC_SYNTH));
    TEST_ASSERT_EQUAL_STRING("tdm", tx_bench_src_name(TXB_SRC_TDM));
    TEST_ASSERT_EQUAL_STRING("clip", tx_bench_src_name(TXB_SRC_CLIP));
}

#define SYN_FRAMES 48000u /* one second */

static int32_t s_syn[SYN_FRAMES * TXB_MAX_CH];

static void test_synth_is_busy_24bit_audio_on_every_channel(void)
{
    tx_synth_t s;
    tx_synth_init(&s, TXB_MAX_CH, 48000);
    tx_synth_fill(&s, s_syn, SYN_FRAMES);
    for (uint32_t k = 0; k < TXB_MAX_CH; k++) {
        double sum2 = 0;
        int32_t peak = 0;
        uint32_t odd_lsb = 0; /* 24-bit content: bit 8 (the 24-bit LSB) toggles */
        for (uint32_t f = 0; f < SYN_FRAMES; f++) {
            const int32_t w = s_syn[f * TXB_MAX_CH + k];
            TEST_ASSERT_EQUAL_HEX32(0, (uint32_t)w & 0xFFu); /* left-aligned like the TDM words */
            const int32_t v = w / 256;
            const int32_t m = v < 0 ? -v : v;
            peak = m > peak ? m : peak;
            sum2 += (double)v * v;
            odd_lsb += (uint32_t)v & 1u;
        }
        const double rms_db = 10.0 * log10(sum2 / SYN_FRAMES) - 20.0 * log10(8388607.0);
        const double peak_db = 20.0 * log10(peak / 8388607.0);
        TEST_ASSERT_TRUE(peak_db < -6.0 && peak_db > -16.0);
        TEST_ASSERT_TRUE(rms_db < -12.0 && rms_db > -30.0);
        TEST_ASSERT_TRUE(odd_lsb > SYN_FRAMES / 4 && odd_lsb < SYN_FRAMES * 3 / 4);
    }
    /* The channels carry different signals. */
    TEST_ASSERT_NOT_EQUAL(s_syn[1000 * TXB_MAX_CH + 0], s_syn[1000 * TXB_MAX_CH + 1]);
    TEST_ASSERT_NOT_EQUAL(s_syn[1000 * TXB_MAX_CH + 2], s_syn[1000 * TXB_MAX_CH + 3]);
}

static void test_synth_continues_across_calls(void)
{
    static int32_t a[960 * TXB_MAX_CH];
    static int32_t b[960 * TXB_MAX_CH];
    tx_synth_t s1;
    tx_synth_t s2;
    tx_synth_init(&s1, TXB_MAX_CH, 48000);
    tx_synth_init(&s2, TXB_MAX_CH, 48000);
    tx_synth_fill(&s1, a, 960);
    tx_synth_fill(&s2, b, 480);
    tx_synth_fill(&s2, &b[480 * TXB_MAX_CH], 480);
    TEST_ASSERT_EQUAL_INT32_ARRAY(a, b, 960 * TXB_MAX_CH);
}

static void test_synth_some_channels_only(void)
{
    /* Channels 0-1 of 4 filled: the same signal as a full fill, channels 2-3 untouched. */
    static int32_t full[960 * TXB_MAX_CH];
    static int32_t part[960 * TXB_MAX_CH];
    tx_synth_t s1;
    tx_synth_t s2;
    tx_synth_init(&s1, TXB_MAX_CH, 48000);
    tx_synth_init(&s2, TXB_MAX_CH, 48000);
    tx_synth_fill(&s1, full, 960);
    for (uint32_t i = 0; i < 960 * TXB_MAX_CH; i++) {
        part[i] = 0x5A5A5A00;
    }
    tx_synth_fill_ch(&s2, part, 480, 2);
    tx_synth_fill_ch(&s2, &part[480 * TXB_MAX_CH], 480, 9); /* more than nch: all 4 */
    for (uint32_t f = 0; f < 960; f++) {
        for (uint32_t k = 0; k < TXB_MAX_CH; k++) {
            const int32_t got = part[f * TXB_MAX_CH + k];
            if (k < 2) {
                TEST_ASSERT_EQUAL_INT32(full[f * TXB_MAX_CH + k], got);
            } else if (f < 480) {
                TEST_ASSERT_EQUAL_INT32(0x5A5A5A00, got);
            }
        }
    }
    /* Channels 2-3 restart where they stopped (their generators did not run in the first half). */
    TEST_ASSERT_EQUAL_INT32(full[2], part[480 * TXB_MAX_CH + 2]);
}

/* Amplitude (24-bit units) of channel ch of n interleaved left-aligned frames, skipping `skip` frames. */
static double tone_amp(const int32_t *x, uint32_t stride, uint32_t ch, uint32_t n, uint32_t skip)
{
    double sum2 = 0;
    for (uint32_t i = skip; i < n; i++) {
        const double v = (double)(x[i * stride + ch] / 256);
        sum2 += v * v;
    }
    return sqrt(2.0 * sum2 / (n - skip));
}

static void test_decim_channel_keeps_the_band_and_the_layout(void)
{
    /* 0.2 s at 48 kHz in 10 ms blocks, 4 channels: ch 1 a 1 kHz tone at -6 dBFS, ch 2 a 15 kHz tone at
     * -6 dBFS (folds to 9 kHz at 24 kHz: must be gone), ch 0 and 3 not processed. */
    enum { BLK = 480, NBLK = 20, NIN = BLK * NBLK };
    static int32_t in[NIN * 4];
    static int32_t out[NIN / 2 * 4];
    static float work[BLK + BLK / 2];
    const double a = 0.5 * 8388607.0;
    for (uint32_t i = 0; i < NIN; i++) {
        const double t = (double)i / 48000.0;
        in[i * 4 + 1] = (int32_t)((uint32_t)(int32_t)lround(a * sin(6.283185307179586 * 1000.0 * t)) << 8);
        in[i * 4 + 2] = (int32_t)((uint32_t)(int32_t)lround(a * sin(6.283185307179586 * 15000.0 * t)) << 8);
    }
    for (uint32_t i = 0; i < NIN / 2 * 4; i++) {
        out[i] = 0x11111100;
    }
    dsp_hb_decim_t d[2];
    dsp_hb_decim_init(&d[0]);
    dsp_hb_decim_init(&d[1]);
    for (uint32_t b = 0; b < NBLK; b++) {
        for (uint8_t ch = 1; ch <= 2; ch++) {
            const size_t n = tx_decim_channel(&d[ch - 1], &in[b * BLK * 4], 4, ch, BLK, work, &out[b * BLK / 2 * 4]);
            TEST_ASSERT_EQUAL_size_t(BLK / 2, n);
        }
    }
    const uint32_t nout = NIN / 2;
    for (uint32_t i = 0; i < nout; i++) {
        TEST_ASSERT_EQUAL_HEX32(0, (uint32_t)out[i * 4 + 1] & 0xFFu); /* left-aligned 24 bits */
        TEST_ASSERT_EQUAL_HEX32(0x11111100u, (uint32_t)out[i * 4 + 0]); /* other channels untouched */
        TEST_ASSERT_EQUAL_HEX32(0x11111100u, (uint32_t)out[i * 4 + 3]);
    }
    const double pass_db = 20.0 * log10(tone_amp(out, 4, 1, nout, 200) / a);
    const double stop_db = 20.0 * log10(tone_amp(out, 4, 2, nout, 200) / a + 1e-12);
    TEST_ASSERT_TRUE(fabs(pass_db) < 0.01);
    TEST_ASSERT_TRUE(stop_db < -80.0);
}

static void test_decim_channel_clips_instead_of_wrapping(void)
{
    /* A full-scale square wave overshoots after the filter (Gibbs): the output clips at the 24-bit limits. */
    enum { N = 960 };
    static int32_t in[N];
    static int32_t out[N / 2];
    static float work[N + N / 2];
    for (uint32_t i = 0; i < N; i++) {
        in[i] = (i / 48) & 1u ? (int32_t)0x80000000u : (int32_t)0x7FFFFF00;
    }
    dsp_hb_decim_t d;
    dsp_hb_decim_init(&d);
    TEST_ASSERT_EQUAL_size_t(N / 2, tx_decim_channel(&d, in, 1, 0, N, work, out));
    int32_t mx = 0;
    int32_t mn = 0;
    for (uint32_t i = 0; i < N / 2; i++) {
        mx = out[i] > mx ? out[i] : mx;
        mn = out[i] < mn ? out[i] : mn;
    }
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00u, (uint32_t)mx);
    TEST_ASSERT_EQUAL_HEX32(0x80000000u, (uint32_t)mn);
}

static void test_opus_core_split(void)
{
    TEST_ASSERT_EQUAL_HEX8(0x0, tx_opus_core1_mask(3, 0, false));  /* all on core 0 */
    TEST_ASSERT_EQUAL_HEX8(0x1, tx_opus_core1_mask(3, 1, false));  /* stream 0 on core 1 */
    TEST_ASSERT_EQUAL_HEX8(0x3, tx_opus_core1_mask(2, 4, false));  /* more than m: all m */
    TEST_ASSERT_EQUAL_HEX8(0x7, tx_opus_core1_mask(3, 0, true));   /* PIE library: all on core 1 */
    TEST_ASSERT_EQUAL_HEX8(0xF, tx_opus_core1_mask(9, 4, false));  /* m clamped to 4 */
    TEST_ASSERT_EQUAL_HEX8(0x0, tx_opus_core1_mask(0, 2, true));
}

static void test_opus_backlog_drop(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, tx_opus_frames_to_drop(0, 0));
    TEST_ASSERT_EQUAL_UINT32(0, tx_opus_frames_to_drop(1, 0)); /* the frame due */
    TEST_ASSERT_EQUAL_UINT32(1, tx_opus_frames_to_drop(2, 0));
    TEST_ASSERT_EQUAL_UINT32(0, tx_opus_frames_to_drop(3, 2));
    TEST_ASSERT_EQUAL_UINT32(2, tx_opus_frames_to_drop(5, 2));
}

static void test_pcm_formats(void)
{
    TEST_ASSERT_EQUAL_INT(TXB_PCM_S16, tx_pcm_format(16, 2));
    TEST_ASSERT_EQUAL_INT(TXB_PCM_S24_3LE, tx_pcm_format(24, 3));
    TEST_ASSERT_EQUAL_INT(TXB_PCM_S24_IN32, tx_pcm_format(24, 4));
    TEST_ASSERT_EQUAL_INT(TXB_PCM_S32, tx_pcm_format(32, 4));
    TEST_ASSERT_EQUAL_INT(TXB_PCM_INVALID, tx_pcm_format(24, 2));
    TEST_ASSERT_EQUAL_INT(TXB_PCM_INVALID, tx_pcm_format(32, 3));
    TEST_ASSERT_EQUAL_INT(3, tx_pcm_bytes(TXB_PCM_S24_3LE));
    TEST_ASSERT_EQUAL_INT(0, tx_pcm_bytes(TXB_PCM_INVALID));
}

static void test_pcm_pick_takes_one_channel(void)
{
    /* Two frames, 4 channels; channel 2 holds 0x123456 and -0x123457 (24-bit), left-aligned. */
    const int32_t in[8] = {1 << 8, 0, (int32_t)(0x123456u << 8), 0, 0, 0, (int32_t)(0xEDCBA9u << 8), 0};
    int16_t s16[2];
    uint8_t s24[6];
    int32_t s32[2];
    TEST_ASSERT_EQUAL_size_t(4, tx_pcm_pick(in, 4, 2, 2, TXB_PCM_S16, s16));
    TEST_ASSERT_EQUAL_HEX16(0x1234, (uint16_t)s16[0]);
    TEST_ASSERT_EQUAL_HEX16(0xEDCB, (uint16_t)s16[1]);
    TEST_ASSERT_EQUAL_size_t(6, tx_pcm_pick(in, 4, 2, 2, TXB_PCM_S24_3LE, s24));
    const uint8_t want24[6] = {0x56, 0x34, 0x12, 0xA9, 0xCB, 0xED};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want24, s24, 6);
    TEST_ASSERT_EQUAL_size_t(8, tx_pcm_pick(in, 4, 2, 2, TXB_PCM_S24_IN32, s32));
    TEST_ASSERT_EQUAL_INT32(0x123456, s32[0]);
    TEST_ASSERT_EQUAL_INT32(-0x123457, s32[1]);
    TEST_ASSERT_EQUAL_size_t(8, tx_pcm_pick(in, 4, 2, 2, TXB_PCM_S32, s32));
    TEST_ASSERT_EQUAL_HEX32(0x12345600u, (uint32_t)s32[0]);
    TEST_ASSERT_EQUAL_size_t(0, tx_pcm_pick(in, 4, 2, 2, TXB_PCM_INVALID, s32));
    TEST_ASSERT_EQUAL_size_t(2, tx_pcm_pick(in, 4, 0, 1, TXB_PCM_S16, s16));
    TEST_ASSERT_EQUAL_INT16(0, s16[0]); /* 1 << 8 is below 16-bit resolution */
}

static void test_s16_plain_shift_and_tpdf_dither(void)
{
    /* Channel 1 of 4: a 24-bit value of 0x123480 (0x1234 + half an LSB of 16 bits) and the extremes. */
    enum { N = 4096 };
    static int32_t in[N * 4];
    static int16_t out[N];
    for (uint32_t i = 0; i < N; i++) {
        in[i * 4 + 1] = (int32_t)(0x123480u << 8);
    }
    in[1] = (int32_t)(0x7FFFFFu << 8);
    in[5] = (int32_t)(0x800000u << 8);
    tx_pcm_to_s16(in, 4, 1, N, false, NULL, out);
    TEST_ASSERT_EQUAL_INT16(32767, out[0]);
    TEST_ASSERT_EQUAL_INT16(-32768, out[1]);
    TEST_ASSERT_EQUAL_INT16(0x1234, out[2]); /* plain shift: no rounding */
    TEST_ASSERT_EQUAL_INT16(0x1234, out[N - 1]);

    uint32_t rng = 12345;
    tx_pcm_to_s16(in, 4, 1, N, true, &rng, out);
    TEST_ASSERT_NOT_EQUAL(12345, rng);
    TEST_ASSERT_EQUAL_INT16(32767, out[0]);  /* clipped, never wraps */
    TEST_ASSERT_EQUAL_INT16(-32768, out[1]);
    for (uint32_t i = 2; i < N; i++) {
        TEST_ASSERT_TRUE(out[i] >= 0x1233 && out[i] <= 0x1235); /* TPDF spans +-1 LSB */
    }
    /* What the dither buys: the average follows the bits below the 16th (a plain shift drops them).
     * 0x1234 + 1/4 and + 3/4 of an LSB average half an LSB apart. Both keep the plain shift's -1/2 LSB
     * offset (no rounding added). */
    double mean[2];
    for (int j = 0; j < 2; j++) {
        for (uint32_t i = 2; i < N; i++) {
            in[i * 4 + 1] = (int32_t)((0x123400u + (j ? 0xC0u : 0x40u)) << 8);
        }
        tx_pcm_to_s16(in, 4, 1, N, true, &rng, out);
        int32_t sum = 0;
        for (uint32_t i = 2; i < N; i++) {
            sum += out[i] - 0x1234;
        }
        mean[j] = (double)sum / (N - 2);
    }
    TEST_ASSERT_TRUE(mean[0] > -0.4 && mean[0] < -0.1);
    TEST_ASSERT_TRUE(mean[1] - mean[0] > 0.4 && mean[1] - mean[0] < 0.6);
}

static void test_timing(void)
{
    tx_timing_t t = {0};
    TEST_ASSERT_EQUAL_UINT32(0, tx_timing_avg(&t));
    tx_timing_add(&t, 100);
    tx_timing_add(&t, 300);
    TEST_ASSERT_EQUAL_UINT32(200, tx_timing_avg(&t));
    TEST_ASSERT_EQUAL_UINT32(300, t.max_us);
}

void run_bench_util_tests(void);
void run_bench_util_tests(void)
{
    RUN_TEST(test_parse_the_ladder_commands);
    RUN_TEST(test_parse_rejects_what_it_cannot_do);
    RUN_TEST(test_src_names);
    RUN_TEST(test_synth_is_busy_24bit_audio_on_every_channel);
    RUN_TEST(test_synth_continues_across_calls);
    RUN_TEST(test_synth_some_channels_only);
    RUN_TEST(test_decim_channel_keeps_the_band_and_the_layout);
    RUN_TEST(test_decim_channel_clips_instead_of_wrapping);
    RUN_TEST(test_opus_core_split);
    RUN_TEST(test_opus_backlog_drop);
    RUN_TEST(test_pcm_formats);
    RUN_TEST(test_pcm_pick_takes_one_channel);
    RUN_TEST(test_s16_plain_shift_and_tpdf_dither);
    RUN_TEST(test_timing);
}
