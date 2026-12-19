/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the in-place concealment (usb_conceal.h, p4-usb/missed-slots 2026-10-27) and of the receive-frame
 * counts (usb_rx_stats.h usb_rx_fn_t); run as part of test_usb_audio. The FIFO is TinyUSB's for the 16-channel card:
 * a byte ring of 32 768 bytes, 64-byte frames (16 channels x 4-byte subslots, 24 bits on top), 12-frame packets. The
 * interrupt's order is replayed: each packet is written, usb_conceal_packet() is told the slots missing before it,
 * and a few packets later (usb_slots confirms a loss over its last packets) the slots are appended as copies of the
 * newest packet (gap_fill()) and usb_conceal_place() opens the hole where it was. The reader (usb_audio.c's audio
 * task) patches the queued holes (usb_conceal_job/synth/commit) before it takes frames, and leaves the newest
 * packets in the FIFO.
 *
 * The 16 channels (round 2, the bench's tone16 and what it missed): 0-4 tones of 400, 1000, 1900, 4000 and 8000 Hz,
 * 5 "music" (220 Hz and 7 harmonics, a 5 Hz vibrato), 6 white noise, 7 low-passed noise, 8-15 tones of 1100-1800 Hz.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"
#include "usb_conceal.h"
#include "usb_rx_stats.h"

#define CH_MAX  16u
#define DEPTH   32768u
#define RATE    48000.0
#define AMP     (0.5 * 8388607.0) /* half of 24-bit full scale; the 16-bit card's samples are these / 256 */
#define FRAMES_MAX 4096u

static const double k_pi = 3.14159265358979323846;

/* The format under test: the 16-channel card by default (set_fmt()). */
static uint32_t CH = 16, SB = 4, FB = 64, SLOT = 12, PKT = 768;

static void set_fmt(uint32_t ch, uint32_t sb, uint32_t slot)
{
    CH = ch;
    SB = sb;
    FB = ch * sb;
    SLOT = slot;
    PKT = slot * FB;
}

enum { CH_MUSIC = 5, CH_WHITE = 6, CH_LOWPASS = 7 };

static double tone_hz(uint32_t ch)
{
    static const double hz[5] = {400.0, 1000.0, 1900.0, 4000.0, 8000.0};
    return ch < 5 ? hz[ch] : ch >= 8 ? 1100.0 + 100.0 * (ch - 8) : 0.0;
}

static bool is_tone(uint32_t ch)
{
    return tone_hz(ch) > 0.0;
}

static double s_sig[FRAMES_MAX][CH_MAX]; /* the source, full 24-bit scale */

static uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

static void make_signals(void)
{
    static bool done;
    if (done) {
        return;
    }
    done = true;
    double vib = 0.0, lp = 0.0;
    for (uint32_t f = 0; f < FRAMES_MAX; f++) {
        for (uint32_t ch = 0; ch < CH_MAX; ch++) {
            if (is_tone(ch)) {
                s_sig[f][ch] = AMP * sin(2.0 * k_pi * tone_hz(ch) * f / RATE + 0.3 * ch);
            }
        }
        /* music: the phase of a 220 Hz voice with a +-1 % vibrato at 5 Hz, harmonics 1/k */
        vib += 2.0 * k_pi * 220.0 * (1.0 + 0.01 * sin(2.0 * k_pi * 5.0 * f / RATE)) / RATE;
        double m = 0.0;
        for (int k = 1; k <= 8; k++) {
            m += sin(k * vib + 0.7 * k) / k;
        }
        s_sig[f][CH_MUSIC] = AMP * m / 2.72;
        const double w = ((double)hash32(f * 2654435761u + 17u) / 4294967296.0 * 2.0 - 1.0);
        s_sig[f][CH_WHITE] = 0.7 * AMP * w;
        lp += 0.15 * (w - lp); /* about 1.2 kHz */
        s_sig[f][CH_LOWPASS] = 2.5 * AMP * lp;
    }
}

static int32_t sample_of(uint32_t frame, uint32_t ch)
{
    const double v = s_sig[frame][ch];
    return SB == 2 ? (int32_t)lround(v / 256.0) : (int32_t)lround(v);
}

static double amp_of(void)
{
    return SB == 2 ? AMP / 256.0 : AMP;
}

typedef struct {
    uint8_t buf[DEPTH];
    uint32_t wr, rd, count;
} fifo_t;

static fifo_t s_ff;
static uint8_t s_out[4u * DEPTH]; /* the stream read out */
static uint32_t s_out_n;

static void ff_init(fifo_t *f, uint32_t at)
{
    memset(f, 0, sizeof *f);
    f->wr = f->rd = at % DEPTH;
}

static void ff_write(fifo_t *f, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        f->buf[f->wr] = src[i];
        f->wr = (f->wr + 1u) % DEPTH;
    }
    f->count += n;
}

static void ff_read(fifo_t *f, uint8_t *dst, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        dst[i] = f->buf[f->rd];
        f->rd = (f->rd + 1u) % DEPTH;
    }
    f->count -= n;
}

static void ff_drain_to(fifo_t *f, uint32_t keep) /* the reader: everything but the newest `keep` bytes */
{
    if (f->count > keep) {
        const uint32_t n = f->count - keep;
        ff_read(f, s_out + s_out_n, n);
        s_out_n += n;
    }
}

static usb_conceal_fifo_t view(fifo_t *f)
{
    return (usb_conceal_fifo_t){.buf = f->buf, .depth = DEPTH, .wr_off = f->wr, .count = f->count};
}

static void make_packet(uint32_t first_frame, uint8_t *out)
{
    for (uint32_t f = 0; f < SLOT; f++) {
        for (uint32_t ch = 0; ch < CH; ch++) {
            const int32_t v = sample_of(first_frame + f, ch);
            const uint32_t u = SB == 2 ? (uint32_t)(uint16_t)(int16_t)v : (uint32_t)v << 8;
            memcpy(out + f * FB + ch * SB, &u, SB);
        }
    }
}

static int32_t frame_sample(const uint8_t *frames, uint32_t f, uint32_t ch)
{
    if (SB == 2) {
        int16_t v;
        memcpy(&v, frames + f * FB + ch * SB, 2);
        return v;
    }
    int32_t v;
    memcpy(&v, frames + f * FB + ch * SB, SB);
    return v / 256;
}

static usb_conceal_t s_c;
static usb_conceal_work_t s_w;

/* The reader's step before it takes frames (usb_audio.c conceal_patch()). */
static void reader_patch(fifo_t *f)
{
    for (int i = 0; i < 4; i++) {
        usb_conceal_fifo_t v = view(f);
        usb_conceal_job_t job;
        if (!usb_conceal_job(&s_c, &v, &job)) {
            return;
        }
        usb_conceal_synth(f->buf, DEPTH, &job, &s_w);
        v = view(f);
        (void)usb_conceal_commit(&s_c, &v, &job, &s_w);
    }
}

typedef enum { OLD_ORDER, CUBIC, PATCH } conceal_mode_t;

/* Per channel over the hole: the worst error / amplitude, the largest step (|y[n] - y[n-1]| from the frame before
 * the hole to the one after it) / the source's largest step within 192 frames (4 ms) around it, and the rms / the
 * source's rms within 48 frames around it. wrong_outside: frames outside the hole that are not exactly the source
 * (must be 0). */
typedef struct {
    double err[CH_MAX];
    double step[CH_MAX];
    double rms[CH_MAX];
    uint32_t wrong_outside;
    uint32_t frames;
} result_t;

/* Packets 0 .. n_packets - 1 of SLOT frames; packets lost_first .. + n_lost - 1 never come. The loss is concealed
 * `confirm` packets after the first packet behind the hole (0: at that packet). The FIFO starts at byte `at`. */
static result_t run(uint32_t at, uint32_t n_packets, uint32_t lost_first, uint32_t n_lost, uint32_t confirm,
                    conceal_mode_t mode, bool *placed)
{
    make_signals();
    ff_init(&s_ff, at);
    s_out_n = 0;
    usb_conceal_reset(&s_c);
    const usb_conceal_fmt_t fmt = {.channels = CH, .sample_bytes = SB, .slot_frames = SLOT};
    uint8_t pkt[48u * 16u * 4u];
    uint32_t owed_next = 0;
    *placed = false;
    for (uint32_t p = 0; p < n_packets; p++) {
        if (p >= lost_first && p < lost_first + n_lost) {
            owed_next++;
            continue;
        }
        if (mode == PATCH) {
            reader_patch(&s_ff);
        }
        ff_drain_to(&s_ff, 8u * PKT); /* the audio task leaves the newest 2 ms (8 packets) in TinyUSB's FIFO */
        make_packet(p * SLOT, pkt);
        ff_write(&s_ff, pkt, PKT);
        usb_conceal_fifo_t v = view(&s_ff);
        usb_conceal_packet(&s_c, &v, PKT, owed_next);
        owed_next = 0;
        if (n_lost > 0 && p == lost_first + n_lost + confirm) {
            for (uint32_t i = 0; i < n_lost; i++) {
                ff_write(&s_ff, pkt, PKT); /* gap_fill(): copies of the newest packet after it */
            }
            v = view(&s_ff);
            if (mode != OLD_ORDER) {
                *placed = usb_conceal_place(&s_c, &v, &fmt, n_lost);
            }
        }
    }
    if (mode == PATCH) {
        reader_patch(&s_ff);
    }
    ff_drain_to(&s_ff, 0);
    result_t r = {0};
    r.frames = s_out_n / FB;
    const uint32_t h0 = lost_first * SLOT;
    const uint32_t h1 = (lost_first + n_lost) * SLOT;
    for (uint32_t f = 0; f < r.frames; f++) {
        for (uint32_t ch = 0; ch < CH; ch++) {
            if (f < h0 || f >= h1) {
                if (frame_sample(s_out, f, ch) != sample_of(f, ch) && n_lost > 0 && mode != OLD_ORDER) {
                    r.wrong_outside++;
                }
            }
        }
    }
    if (n_lost == 0) {
        return r;
    }
    for (uint32_t ch = 0; ch < CH; ch++) {
        double src_step = 1.0, src_sq = 0.0, got_sq = 0.0;
        for (uint32_t f = h0 - 192u; f < h1 + 192u; f++) {
            const double d = fabs((double)sample_of(f, ch) - sample_of(f - 1u, ch));
            src_step = d > src_step ? d : src_step;
            if (f + 48u >= h0 && f < h1 + 48u) {
                src_sq += (double)sample_of(f, ch) * sample_of(f, ch);
            }
        }
        for (uint32_t f = h0; f <= h1; f++) {
            const double d = fabs((double)frame_sample(s_out, f, ch) - frame_sample(s_out, f - 1u, ch));
            r.step[ch] = d > r.step[ch] ? d : r.step[ch];
            if (f < h1) {
                const double e = fabs((double)frame_sample(s_out, f, ch) - sample_of(f, ch)) / amp_of();
                r.err[ch] = e > r.err[ch] ? e : r.err[ch];
                got_sq += (double)frame_sample(s_out, f, ch) * frame_sample(s_out, f, ch);
            }
        }
        r.step[ch] /= src_step;
        r.rms[ch] = sqrt(got_sq / (h1 - h0)) / sqrt(src_sq / (h1 - h0 + 96u) + 1.0);
    }
    return r;
}

/* ---- round 2: the waveform patch ---- */

/* Every check of a patched hole: tones within tone_max of their amplitude, music within music_max, no step beyond the
 * source's own (white noise steps by up to its full range every sample, so it has no step to keep), the noises'
 * level kept (not a dropout, not a burst). */
static void check_patched(const result_t *r, double tone_max, double music_max)
{
    char msg[64];
    for (uint32_t ch = 0; ch < CH; ch++) {
        if (is_tone(ch)) {
            snprintf(msg, sizeof msg, "tone, channel %u: %.4f", (unsigned)ch, r->err[ch]);
            TEST_ASSERT_TRUE_MESSAGE(r->err[ch] < tone_max, msg);
        }
        if (ch != CH_WHITE) {
            snprintf(msg, sizeof msg, "step, channel %u: %.2f", (unsigned)ch, r->step[ch]);
            TEST_ASSERT_TRUE_MESSAGE(r->step[ch] < 1.2, msg);
        }
    }
    if (CH > CH_LOWPASS) {
        snprintf(msg, sizeof msg, "music: %.4f", r->err[CH_MUSIC]);
        TEST_ASSERT_TRUE_MESSAGE(r->err[CH_MUSIC] < music_max, msg);
        snprintf(msg, sizeof msg, "noise levels: white %.2f, low-passed %.2f", r->rms[CH_WHITE], r->rms[CH_LOWPASS]);
        /* one hole's 12 frames against 108 around it: loose here, the mean over many holes in the wrap test */
        TEST_ASSERT_TRUE_MESSAGE(r->rms[CH_WHITE] > 0.15 && r->rms[CH_WHITE] < 2.0, msg);
        TEST_ASSERT_TRUE_MESSAGE(r->rms[CH_LOWPASS] > 0.15 && r->rms[CH_LOWPASS] < 2.0, msg);
    }
}

static void test_patch_one_and_two_slots_at_the_wrap(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    /* the hole, its context and the packets moved behind it straddle the FIFO's end, at every packet phase of the
     * wrap and a frame off it */
    double worst[CH_MAX] = {0};
    double level[CH_MAX] = {0};
    uint32_t runs = 0;
    for (uint32_t n = 1; n <= 2; n++) {
        for (uint32_t back = 0; back <= 12; back++) {
            bool placed;
            const result_t r = run(DEPTH - back * PKT - (back % 3u) * FB - 15u * PKT, 60, 20, n, 2, PATCH, &placed);
            TEST_ASSERT_TRUE(placed);
            TEST_ASSERT_EQUAL_UINT32(60 * SLOT, r.frames); /* sample-true: the count of the stream without the loss */
            TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);  /* every received frame at its own place */
            TEST_ASSERT_EQUAL_UINT32(1, s_c.patched);
            TEST_ASSERT_EQUAL_UINT32(0, s_c.cubic);
            check_patched(&r, 0.05, 0.10);
            for (uint32_t ch = 0; ch < CH; ch++) {
                worst[ch] = r.err[ch] > worst[ch] ? r.err[ch] : worst[ch];
                level[ch] += r.rms[ch];
            }
            runs++;
        }
    }
    printf("  waveform patch, 1-2 lost slots, 26 wrap positions, worst peak error / amplitude: 400 %.4f, 1000 %.4f, "
           "1900 %.4f, 4000 %.4f, 8000 %.4f Hz, music %.4f\n",
           worst[0], worst[1], worst[2], worst[3], worst[4], worst[CH_MUSIC]);
    printf("  mean rms in the hole / the source's around it: white noise %.2f, low-passed noise %.2f, music %.2f\n",
           level[CH_WHITE] / runs, level[CH_LOWPASS] / runs, level[CH_MUSIC] / runs);
    for (uint32_t ch = CH_WHITE; ch <= CH_LOWPASS; ch++) {
        TEST_ASSERT_TRUE(level[ch] / runs > 0.5 && level[ch] / runs < 1.5); /* the noises keep their level */
    }
}

static void test_patch_beats_the_cubic(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    bool placed;
    for (uint32_t n = 1; n <= 2; n++) {
        const result_t patch = run(5000, 60, 20, n, 2, PATCH, &placed);
        TEST_ASSERT_TRUE(placed);
        const result_t cubic = run(5000, 60, 20, n, 2, CUBIC, &placed);
        TEST_ASSERT_TRUE(placed);
        const result_t old = run(5000, 60, 20, n, 2, OLD_ORDER, &placed);
        TEST_ASSERT_EQUAL_UINT32(old.frames, patch.frames); /* the same count every way */
        TEST_ASSERT_EQUAL_UINT32(old.frames, cubic.frames);
        printf("  %u lost slot(s), peak error / amplitude, 400/1000/1900/4000/8000 Hz, music:\n", (unsigned)n);
        const result_t *rs[3] = {&patch, &cubic, &old};
        const char *names[3] = {"waveform", "cubic", "old order"};
        for (int i = 0; i < 3; i++) {
            printf("    %-9s %.4f/%.4f/%.4f/%.4f/%.4f, %.4f; largest step / source's: 1900 Hz %.2f, 8000 Hz %.2f, "
                   "low-passed noise %.2f\n",
                   names[i], rs[i]->err[0], rs[i]->err[1], rs[i]->err[2], rs[i]->err[3], rs[i]->err[4],
                   rs[i]->err[CH_MUSIC], rs[i]->step[2], rs[i]->step[4], rs[i]->step[CH_LOWPASS]);
        }
        for (uint32_t ch = 2; ch <= 4; ch++) { /* 1900, 4000, 8000 Hz: where the cubic fails */
            TEST_ASSERT_TRUE(patch.err[ch] < cubic.err[ch] / 10.0);
        }
        TEST_ASSERT_TRUE(cubic.err[2] > 0.1); /* round 1's bridge clicks at 1900 Hz (bench 10-27) */
    }
}

static void test_patch_right_after_the_hole(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    /* confirmed at the packet after the hole and patched before the next packet: one packet of context after it
     * (or the receive frame unknown: owed 0, the hole goes before the newest packet) */
    bool placed;
    const result_t r = run(DEPTH - PKT / 2u, 50, 20, 1, 0, PATCH, &placed);
    TEST_ASSERT_TRUE(placed);
    TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.patched);
    check_patched(&r, 0.05, 0.10);
}

static void test_patch_long_hole(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    /* 32 slots (8 ms), the most usb_slots asks at once: tones carry on in phase from both sides; nothing beyond the
     * signal's own range */
    bool placed;
    const result_t r = run(DEPTH - 7u * PKT, 120, 40, 32, 2, PATCH, &placed);
    TEST_ASSERT_TRUE(placed);
    TEST_ASSERT_EQUAL_UINT32(120 * SLOT, r.frames);
    TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.patched);
    check_patched(&r, 0.05, 2.5); /* 8 ms of a vibrato voice cannot be predicted, only continued: */
    TEST_ASSERT_TRUE(r.rms[CH_MUSIC] > 0.3 && r.rms[CH_MUSIC] < 1.5); /* its level kept, no burst */
    printf("  waveform patch, 32 lost slots: peak error / amplitude 400 %.4f, 1900 %.4f, 8000 %.4f Hz, music %.3f; "
           "rms / source's: white noise %.2f, low-passed %.2f\n",
           r.err[0], r.err[2], r.err[4], r.err[CH_MUSIC], r.rms[CH_WHITE], r.rms[CH_LOWPASS]);
}

static void test_patch_16_bit_card(void)
{
    /* the 4- and 8-channel cards: 16-bit samples, 1 ms packets of 48 frames */
    set_fmt(8, 2, 48);
    bool placed;
    for (uint32_t n = 1; n <= 2; n++) {
        const result_t r = run(DEPTH - 3u * PKT - 5u * FB, 40, 20, n, 1, PATCH, &placed);
        TEST_ASSERT_TRUE(placed);
        TEST_ASSERT_EQUAL_UINT32(40 * SLOT, r.frames);
        TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);
        TEST_ASSERT_EQUAL_UINT32(1, s_c.patched);
        check_patched(&r, 0.05, 0.35); /* 1-2 ms holes: 4 times the 16-channel card's */
        printf("  16-bit card, %u lost 1 ms slot(s): peak error / amplitude 400 %.4f, 1900 %.4f, 8000 %.4f Hz, music "
               "%.4f\n",
               (unsigned)n, r.err[0], r.err[2], r.err[4], r.err[CH_MUSIC]);
    }
    set_fmt(16, 4, 12);
}

/* The queue: a hole waits for frames after it, the reader passing a hole leaves the bridge, a hole moved while its
 * patch was computed is computed again, a flush drops the queue. */
static void test_patch_queue(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    make_signals();
    const usb_conceal_fmt_t fmt = {.channels = CH, .sample_bytes = SB, .slot_frames = SLOT};
    uint8_t pkt[48u * 16u * 4u];
    usb_conceal_fifo_t v;
    usb_conceal_job_t job;

    /* 10 packets, a slot lost before a packet of only 3 frames: waits; the next packet comes: patched */
    ff_init(&s_ff, DEPTH - 4u * PKT);
    usb_conceal_reset(&s_c);
    for (uint32_t p = 0; p < 10; p++) {
        make_packet(p * SLOT, pkt);
        ff_write(&s_ff, pkt, PKT);
        v = view(&s_ff);
        usb_conceal_packet(&s_c, &v, PKT, 0);
    }
    make_packet(11u * SLOT, pkt);
    ff_write(&s_ff, pkt, 3u * FB);
    v = view(&s_ff);
    usb_conceal_packet(&s_c, &v, 3u * FB, 1);
    ff_write(&s_ff, pkt, PKT); /* the copies */
    v = view(&s_ff);
    TEST_ASSERT_TRUE(usb_conceal_place(&s_c, &v, &fmt, 1));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.n_pend);
    v = view(&s_ff);
    TEST_ASSERT_FALSE(usb_conceal_job(&s_c, &v, &job)); /* 3 frames after it */
    make_packet(11u * SLOT + 3u, pkt);
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    usb_conceal_packet(&s_c, &v, PKT, 0);
    TEST_ASSERT_TRUE(usb_conceal_job(&s_c, &v, &job));
    TEST_ASSERT_EQUAL_UINT32(SLOT, job.frames);
    TEST_ASSERT_EQUAL_UINT32(15, job.right);
    TEST_ASSERT_EQUAL_UINT32(USB_CONCEAL_LEFT, job.left);
    usb_conceal_synth(s_ff.buf, DEPTH, &job, &s_w);
    /* a second hole placed in between (the generation moves): the patch is computed again */
    make_packet(13u * SLOT, pkt);
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    usb_conceal_packet(&s_c, &v, PKT, 1);
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    TEST_ASSERT_TRUE(usb_conceal_place(&s_c, &v, &fmt, 1));
    TEST_ASSERT_EQUAL_UINT32(2, s_c.n_pend);
    v = view(&s_ff);
    TEST_ASSERT_FALSE(usb_conceal_commit(&s_c, &v, &job, &s_w));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.retried);
    TEST_ASSERT_TRUE(usb_conceal_job(&s_c, &v, &job));
    TEST_ASSERT_EQUAL_UINT32(15, job.right); /* up to the second hole */
    usb_conceal_synth(s_ff.buf, DEPTH, &job, &s_w);
    TEST_ASSERT_TRUE(usb_conceal_commit(&s_c, &v, &job, &s_w));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.patched);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.n_pend);
    /* the reader reads past the second hole before its patch: it keeps the bridge */
    ff_read(&s_ff, s_out, s_ff.count - PKT / 2u);
    v = view(&s_ff);
    TEST_ASSERT_FALSE(usb_conceal_job(&s_c, &v, &job));
    TEST_ASSERT_EQUAL_UINT32(0, s_c.n_pend);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.cubic);

    /* a flush: the queue goes (counted as bridges), the history too */
    ff_init(&s_ff, 0);
    usb_conceal_reset(&s_c);
    for (uint32_t p = 0; p < 10; p++) {
        make_packet(p * SLOT, pkt);
        ff_write(&s_ff, pkt, PKT);
        v = view(&s_ff);
        usb_conceal_packet(&s_c, &v, PKT, p == 9 ? 1u : 0u);
    }
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    TEST_ASSERT_TRUE(usb_conceal_place(&s_c, &v, &fmt, 1));
    usb_conceal_flush(&s_c);
    TEST_ASSERT_EQUAL_UINT32(0, s_c.n_pend);
    TEST_ASSERT_EQUAL_UINT32(0, s_c.n);
    TEST_ASSERT_EQUAL_UINT32(1, s_c.cubic);

    /* two holes back to back join: one patch with real audio on both sides */
    ff_init(&s_ff, 1000);
    usb_conceal_reset(&s_c);
    for (uint32_t p = 0; p < 10; p++) {
        make_packet(p * SLOT, pkt);
        ff_write(&s_ff, pkt, PKT);
        v = view(&s_ff);
        usb_conceal_packet(&s_c, &v, PKT, p == 9 ? 2u : 0u);
    }
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    TEST_ASSERT_TRUE(usb_conceal_place(&s_c, &v, &fmt, 1)); /* usb_slots asked for one of the two first */
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    TEST_ASSERT_TRUE(usb_conceal_place(&s_c, &v, &fmt, 1));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.n_pend);
    TEST_ASSERT_EQUAL_UINT32(2u * SLOT, s_c.pend[0].frames);

    char line[300];
    usb_conceal_t zero = {0};
    TEST_ASSERT_TRUE(usb_conceal_format(&s_c, &zero, line, sizeof line) > 0);
    TEST_ASSERT_NOT_NULL(strstr(line, "in place 2 holes 2 slots"));
    TEST_ASSERT_NOT_NULL(strstr(line, "; waveform 0, cubic 0 (retried 0)"));
}

/* ---- round 1: the bridge the interrupt puts in at once ---- */

static void test_bridge_one_slot_at_the_wrap(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    /* the hole and the packets moved behind it straddle the FIFO's end, at every packet phase of the wrap */
    for (uint32_t back = 1; back <= 6; back++) {
        bool placed;
        const result_t r = run(DEPTH - back * PKT - 3u * FB, 60, 20, 1, 2, CUBIC, &placed);
        TEST_ASSERT_TRUE(placed);
        TEST_ASSERT_EQUAL_UINT32(60 * SLOT, r.frames); /* sample-true: the count of the stream without the loss */
        TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);  /* every received frame at its own place */
        TEST_ASSERT_EQUAL_UINT32(1, s_c.n_pend);       /* queued for a patch nobody made here */
        TEST_ASSERT_TRUE(r.err[0] < 0.01);  /* 400 Hz */
        TEST_ASSERT_TRUE(r.err[1] < 0.02);  /* 1000 Hz */
        TEST_ASSERT_TRUE(r.err[2] < 0.25);  /* 1900 Hz */
        for (uint32_t ch = 8; ch < CH; ch++) {
            TEST_ASSERT_TRUE(r.err[ch] < 0.25); /* 1100-1800 Hz */
        }
    }
}

static void test_bridge_two_slots(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    bool placed;
    const result_t r = run(DEPTH - 2u * PKT, 60, 20, 2, 2, CUBIC, &placed);
    TEST_ASSERT_TRUE(placed);
    TEST_ASSERT_EQUAL_UINT32(60 * SLOT, r.frames);
    TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);
    TEST_ASSERT_TRUE(r.err[0] < 0.01);
    TEST_ASSERT_TRUE(r.err[1] < 0.3);
    TEST_ASSERT_TRUE(r.err[2] < 2.0); /* no overshoot past the tone's own range */
}

static void test_bridge_beats_the_old_order(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    bool placed;
    for (uint32_t n = 1; n <= 2; n++) {
        const result_t newer = run(5000, 60, 20, n, 2, CUBIC, &placed);
        TEST_ASSERT_TRUE(placed);
        const result_t old = run(5000, 60, 20, n, 2, OLD_ORDER, &placed);
        TEST_ASSERT_FALSE(placed);
        TEST_ASSERT_EQUAL_UINT32(old.frames, newer.frames); /* the same count either way */
        /* (two slots at 1900 Hz: the old order's 24-sample shift is almost one period, 25.3 samples, so it hides) */
        for (uint32_t ch = 0; ch < (n == 1 ? 3u : 2u); ch++) {
            TEST_ASSERT_TRUE(newer.err[ch] < old.err[ch] / 2.0);
        }
        TEST_ASSERT_TRUE(old.err[1] > 1.0); /* the old order's jump at 1000 Hz: the click */
    }
}

static void test_long_hole_stays_in_range(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    bool placed;
    const result_t r = run(DEPTH - 7u * PKT, 120, 40, 32, 2, CUBIC, &placed); /* 8 ms, the most usb_slots asks */
    TEST_ASSERT_TRUE(placed);
    TEST_ASSERT_EQUAL_UINT32(120 * SLOT, r.frames);
    TEST_ASSERT_EQUAL_UINT32(0, r.wrong_outside);
    for (uint32_t ch = 0; ch < CH; ch++) {
        if (is_tone(ch) && tone_hz(ch) <= 1000.0) { /* (above, a cubic over 8 ms cannot follow a tone) */
            char msg[48];
            snprintf(msg, sizeof msg, "channel %u: %.3f", (unsigned)ch, r.err[ch]);
            TEST_ASSERT_TRUE_MESSAGE(r.err[ch] < 2.5, msg); /* a bridge, never a burst beyond the tones' range */
        }
    }
}

static void test_old_order_when_unsafe(void)
{
    set_fmt(16, 4, 12); /* the 16-channel card (a failed 16-bit test leaves its format) */
    make_signals();
    const usb_conceal_fmt_t fmt = {.channels = CH, .sample_bytes = SB, .slot_frames = SLOT};
    uint8_t pkt[48u * 16u * 4u];
    usb_conceal_fifo_t v;

    /* the reader took the newest packet already: the copies stay */
    ff_init(&s_ff, 100);
    usb_conceal_reset(&s_c);
    for (uint32_t p = 0; p < 4; p++) {
        make_packet(p * SLOT, pkt);
        ff_write(&s_ff, pkt, PKT);
        v = view(&s_ff);
        usb_conceal_packet(&s_c, &v, PKT, p == 3 ? 1u : 0u);
    }
    ff_read(&s_ff, s_out, 3u * PKT + FB); /* into the packet the hole lies before */
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    const uint32_t before = s_ff.count;
    TEST_ASSERT_FALSE(usb_conceal_place(&s_c, &v, &fmt, 1));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.old_reader);
    TEST_ASSERT_EQUAL_UINT32(before, s_ff.count);
    TEST_ASSERT_EQUAL_UINT32(0, s_c.holes);
    TEST_ASSERT_EQUAL_UINT32(0, s_c.n_pend);

    /* something else written in between (a tick fill): a new history, and no place to put the hole */
    ff_init(&s_ff, 100);
    usb_conceal_reset(&s_c);
    make_packet(0, pkt);
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    usb_conceal_packet(&s_c, &v, PKT, 0);
    ff_write(&s_ff, pkt, PKT); /* the tick's copy */
    ff_write(&s_ff, pkt, 2u * FB); /* a stray 2 frames */
    v = view(&s_ff);
    TEST_ASSERT_FALSE(usb_conceal_place(&s_c, &v, &fmt, 1));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.old_history);

    /* 24-bit packed samples (3 bytes) are not bridged */
    const usb_conceal_fmt_t f3 = {.channels = CH, .sample_bytes = 3, .slot_frames = SLOT};
    ff_init(&s_ff, 0);
    usb_conceal_reset(&s_c);
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    usb_conceal_packet(&s_c, &v, PKT, 0);
    ff_write(&s_ff, pkt, PKT);
    v = view(&s_ff);
    TEST_ASSERT_FALSE(usb_conceal_place(&s_c, &v, &f3, 1));
    TEST_ASSERT_EQUAL_UINT32(1, s_c.old_format);

    char line[300];
    usb_conceal_t zero = {0};
    TEST_ASSERT_TRUE(usb_conceal_format(&s_c, &zero, line, sizeof line) > 0);
    TEST_ASSERT_NOT_NULL(strstr(line, "+ 1 format"));
}

static void test_bridge_16_bit(void)
{
    /* the 4- and 8-channel cards: 16-bit samples; a ramp is bridged exactly (a hole up to USB_CONCEAL_SLOPE_MAX
     * frames keeps its end slopes whole) */
    enum { C = 4, S = 2, F = C * S, N = 20, D = 12288 };
    static uint8_t buf[D];
    const usb_conceal_fmt_t fmt = {.channels = C, .sample_bytes = S, .slot_frames = N};
    const uint32_t off = D - 10u * F; /* the hole crosses the end */
    for (uint32_t f = 0; f < N + 4; f++) {
        for (uint32_t ch = 0; ch < C; ch++) {
            const int16_t v = (int16_t)((int)(f) * 100 - 2000 * (int)ch);
            const uint32_t o = (off - 2u * F + f * F + ch * S) % D;
            if (f < 2 || f >= N + 2) {
                buf[o] = (uint8_t)v;
                buf[(o + 1) % D] = (uint8_t)((uint16_t)v >> 8);
            }
        }
    }
    TEST_ASSERT_TRUE(usb_conceal_bridge(buf, D, off, N, &fmt));
    for (uint32_t f = 0; f < N; f++) {
        for (uint32_t ch = 0; ch < C; ch++) {
            const uint32_t o = (off + f * F + ch * S) % D;
            const int16_t got = (int16_t)(uint16_t)(buf[o] | buf[(o + 1) % D] << 8);
            TEST_ASSERT_INT_WITHIN(2, (int)(f + 2) * 100 - 2000 * (int)ch, got);
        }
    }
}

/* ---- receive frames (usb_rx_fn_t) ---- */

static void test_rx_fn_blames_the_late_handler_or_the_laptop(void)
{
    usb_rx_fn_t f;
    usb_rx_fn_start(&f);
    uint32_t uf = 16384u - 40u; /* across the counter's wrap */
    uint32_t total = 0;
    /* 20 packets every 2 uframes, handlers 0-1 uframes late: nothing missing */
    for (int i = 0; i < 20; i++, uf += 2) {
        const uint32_t d = (uint32_t)i % 2u;
        total += usb_rx_fn_packet(&f, (uf + d) % 16384u, (int32_t)(uf % 16u), 2, 16384, 32);
    }
    TEST_ASSERT_EQUAL_UINT32(0, total);
    /* the next handler 3 uframes late, and the packet after it lost: behind our handler */
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_fn_packet(&f, (uf + 3) % 16384u, (int32_t)(uf % 16u), 2, 16384, 32));
    uf += 4;
    TEST_ASSERT_EQUAL_UINT32(1, usb_rx_fn_packet(&f, uf % 16384u, (int32_t)(uf % 16u), 2, 16384, 32));
    TEST_ASSERT_EQUAL_UINT32(1, f.slots_late);
    /* on time, then two slots without a packet: the laptop's */
    uf += 6;
    TEST_ASSERT_EQUAL_UINT32(2, usb_rx_fn_packet(&f, (uf + 1) % 16384u, (int32_t)(uf % 16u), 2, 16384, 32));
    TEST_ASSERT_EQUAL_UINT32(2, f.slots_empty);
    /* a handler 5 uframes late still finds its own receive frame: no slot counted twice */
    uf += 2;
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_fn_packet(&f, (uf + 5) % 16384u, (int32_t)(uf % 16u), 2, 16384, 32));
    TEST_ASSERT_EQUAL_UINT32(1, f.delay_hist[3]);
    TEST_ASSERT_EQUAL_UINT32(5, f.delay_max);
    /* FN unknown: the handler's frame stands in, a slot found is "unknown" */
    uf += 4;
    TEST_ASSERT_EQUAL_UINT32(1, usb_rx_fn_packet(&f, uf % 16384u, -1, 2, 16384, 32));
    TEST_ASSERT_EQUAL_UINT32(1, f.slots_unknown);
    TEST_ASSERT_EQUAL_UINT32(1, f.no_fn);
    /* a pause over the limit is not a missing slot */
    uf += 2 * 40;
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_fn_packet(&f, uf % 16384u, (int32_t)(uf % 16u), 2, 16384, 32));
    TEST_ASSERT_EQUAL_UINT32(1, f.pauses);
    char line[300];
    usb_rx_fn_t zero = {0};
    TEST_ASSERT_TRUE(usb_rx_fn_format(&f, &zero, line, sizeof line) > 0);
    TEST_ASSERT_NOT_NULL(strstr(line, "empty slots 2 left by the laptop + 1 behind our late handler"));
}

void run_usb_conceal_tests(void);
void run_usb_conceal_tests(void)
{
    RUN_TEST(test_patch_one_and_two_slots_at_the_wrap);
    RUN_TEST(test_patch_beats_the_cubic);
    RUN_TEST(test_patch_right_after_the_hole);
    RUN_TEST(test_patch_long_hole);
    RUN_TEST(test_patch_16_bit_card);
    RUN_TEST(test_patch_queue);
    RUN_TEST(test_bridge_one_slot_at_the_wrap);
    RUN_TEST(test_bridge_two_slots);
    RUN_TEST(test_bridge_beats_the_old_order);
    RUN_TEST(test_long_hole_stays_in_range);
    RUN_TEST(test_old_order_when_unsafe);
    RUN_TEST(test_bridge_16_bit);
    RUN_TEST(test_rx_fn_blames_the_late_handler_or_the_laptop);
}
