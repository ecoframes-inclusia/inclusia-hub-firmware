/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for pair-cost2 (2026-10-31, bench M1 on d4db7595; docs/runbooks/p4-audio-stereo.md section 4.2): the audio
 * task's lag behind its I2S pace (hub_pace.c), the USB input's lag-corrected trim and feedback level (hub_input_lag(),
 * hub_input_less_lag()), and a model of the whole loop that reproduces the bench's chain: a run of slow blocks puts the
 * task 23 ms behind, the catch-up trim (20 ms "at once" above the target with the 5-block DMA cushion) takes that lag
 * for an excess and skips it, and the FIFO runs dry when the task catches up (bench m1r2b: 6 trims 29.6 ms, FIFO
 * 4.4 ms, 20 ms of silence, 7 times in 10 minutes). With the lag taken out of the level nothing is trimmed and nothing
 * runs dry. Without stereo pairs (hub_input_lag() off or never called) every decision is the one before, byte for byte.
 *
 * The model (audio_hub.c's order): a block reads at its start, works for its cost, then writes; the write waits while
 * the DMA holds DMA_Q written blocks (4: the task may lag 4 blocks before a block nobody wrote plays) and returns at
 * bus 0's end of block. The laptop sends at the rate the feedback asks (as Windows does), frame by frame.
 */
#include "hub_fb.h"
#include "hub_input.h"
#include "hub_pace.h"
#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define FB      64u     /* 16 channels x 32 bit (the wide path) */
#define BLOCK   240u
#define RATE    48000u
#define BLK_US  5000
#define TARGET  (16u * 48u) /* CONFIG_HUB_USB_TARGET_MS 16 */
#define DMA_Q   4           /* AUDIO_HUB_DMA_BLOCKS 5: 4 blocks of lag before silence */

/* ---- hub_pace ---- */

static void test_pace_unknown_until_a_write_waits(void)
{
    hub_pace_t p;
    hub_pace_init(&p, BLK_US);
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, 1000, 1050, 0));     /* no end of block yet */
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, 6000, 6050, 5000));  /* one before the write: did not wait */
    TEST_ASSERT_FALSE(p.anchored);
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, 9000, 10030, 10000)); /* waited: the pace */
    TEST_ASSERT_TRUE(p.anchored);
    TEST_ASSERT_EQUAL_INT64(15000, p.due_us);
}

static void test_pace_on_time_is_no_lag(void)
{
    hub_pace_t p;
    hub_pace_init(&p, BLK_US);
    for (int64_t k = 1; k < 1000; k++) {
        const int64_t eof = k * BLK_US + (k % 7); /* the end of block a few us off (the ISR) */
        TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, eof - 1300 - (k % 900), eof + 30, eof));
    }
}

static void test_pace_behind_counts_the_lag_and_catches_up(void)
{
    hub_pace_t p;
    hub_pace_init(&p, BLK_US);
    hub_pace_write(&p, 4000, 5030, 5000); /* due 10000 */
    /* six blocks of 6 ms: each write returns at once (a free DMA block), 1 ms later than the one before */
    int64_t done = 5030;
    int64_t eof = 5000;
    for (int k = 1; k <= 6; k++) {
        done += 6000;
        while (eof + BLK_US < done - 40) {
            eof += BLK_US; /* ends of block before the write */
        }
        TEST_ASSERT_EQUAL_UINT32((uint32_t)(1000 * k + 30), hub_pace_write(&p, done - 40, done, eof));
    }
    /* blocks of 3.6 ms: the lag shrinks by 1.4 ms a block until a write waits again */
    uint32_t last = 6030;
    for (int k = 0; k < 10 && last > 0; k++) {
        done += 3600;
        while (eof + BLK_US < done - 40) {
            eof += BLK_US;
        }
        const int64_t due = p.due_us;
        if (done - 40 < due) { /* on pace again: the write sits until the due end of block */
            last = hub_pace_write(&p, done - 40, due + 30, due);
            TEST_ASSERT_EQUAL_UINT32(0, last);
            done = due + 30;
        } else {
            const uint32_t lag = hub_pace_write(&p, done - 40, done, eof);
            TEST_ASSERT_TRUE(lag < last);
            TEST_ASSERT_EQUAL_UINT32((uint32_t)(done - due), lag);
            last = lag;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(0, last);
}

/* While the task is 10 ms behind, an end of block that falls inside a short write is a coincidence: the lag stays. Two
 * writes in a row with one inside them is the new pace (after the buses played silence the ends of block come one
 * block later than due for good). */
static void test_pace_coincidence_and_the_pace_after_silence(void)
{
    hub_pace_t p;
    hub_pace_init(&p, BLK_US);
    hub_pace_write(&p, 4000, 5030, 5000); /* due 10000 */
    TEST_ASSERT_EQUAL_UINT32(10000, hub_pace_write(&p, 19950, 20000, 19990)); /* end of block 19990 inside: not due */
    TEST_ASSERT_TRUE(p.anchored);
    TEST_ASSERT_EQUAL_INT64(15000, p.due_us);
    /* the next write has one inside too: the new pace */
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, 24900, 25010, 24990));
    TEST_ASSERT_EQUAL_INT64(29990, p.due_us);
    /* a write that sat in the driver a quarter block or more waited, whatever the due time said */
    hub_pace_init(&p, BLK_US);
    hub_pace_write(&p, 4000, 5030, 5000);
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, 13000, 15030, 15000)); /* 2 ms in the write, end 15000 */
    TEST_ASSERT_EQUAL_INT64(20000, p.due_us);
}

static void test_pace_reset_and_bytes(void)
{
    hub_pace_t p;
    hub_pace_init(&p, BLK_US);
    hub_pace_write(&p, 4000, 5030, 5000);
    TEST_ASSERT_EQUAL_UINT32(3000, hub_pace_write(&p, 12990, 13000, 5000));
    hub_pace_reset(&p);
    TEST_ASSERT_FALSE(p.anchored);
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_lag_us(&p));
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_write(&p, 20000, 20030, 5000));
    TEST_ASSERT_EQUAL_UINT32(48u * FB, hub_pace_lag_bytes(1000, RATE, FB));
    TEST_ASSERT_EQUAL_UINT32(1104u * FB, hub_pace_lag_bytes(23000, RATE, FB));
    TEST_ASSERT_EQUAL_UINT32(4800u * FB, hub_pace_lag_bytes(HUB_PACE_LAG_MAX_US, RATE, FB));
    /* a lag past the clamp */
    hub_pace_init(&p, BLK_US);
    hub_pace_write(&p, 4000, 5030, 5000);
    TEST_ASSERT_EQUAL_UINT32(HUB_PACE_LAG_MAX_US, hub_pace_write(&p, 500000, 500010, 5000));
}

/* ---- hub_input: the lag ---- */

static uint32_t rnd_state = 12345u;
static uint32_t rnd(void)
{
    rnd_state = rnd_state * 1664525u + 1013904223u;
    return rnd_state >> 8;
}

static void trimmed_input(hub_input_t *in)
{
    hub_input_init(in, FB, BLOCK, TARGET * FB, RATE);
    hub_input_set_trim(in, BLOCK * FB, HUB_INPUT_TRIM_HOLD_BLOCKS, hub_input_trim_ceil_blocks(5) * BLOCK * FB);
}

/* Without stereo pairs: hub_input_lag() off (whatever lag it is given), or on with no lag, decides every block exactly
 * as the input that never heard of it: steps, levels, the rate windows and the counters, byte for byte. */
static void test_input_lag_off_or_zero_is_the_input_before(void)
{
    static hub_input_t ref, off, zero;
    trimmed_input(&ref);
    trimmed_input(&off);
    trimmed_input(&zero);
    rnd_state = 777u;
    for (int i = 0; i < 60000; i++) {
        /* levels around the target, now and then far above the ceiling, now and then dry, a stop now and then */
        const uint32_t r = rnd() % 1000u;
        uint32_t avail = TARGET + BLOCK - 300u + rnd() % 600u;
        if (r < 20) {
            avail = TARGET + BLOCK + 900u + rnd() % 1200u;
        } else if (r < 30) {
            avail = rnd() % BLOCK;
        } else if (r < 300 && (i / 4000) % 2 == 1) {
            avail += 300u; /* minutes above the margin: the hold trim */
        }
        const bool streaming = (i % 20000) < 19990;
        hub_input_lag(&off, false, (size_t)(rnd() % 2000u) * FB);
        hub_input_lag(&zero, true, 0);
        const hub_input_step_t a = hub_input_block(&ref, streaming, (size_t)avail * FB);
        const hub_input_step_t b = hub_input_block(&off, streaming, (size_t)avail * FB);
        const hub_input_step_t c = hub_input_block(&zero, streaming, (size_t)avail * FB);
        TEST_ASSERT_EQUAL_MEMORY(&a, &b, sizeof a);
        TEST_ASSERT_EQUAL_MEMORY(&a, &c, sizeof a);
        const size_t after = (size_t)avail * FB - (a.read_bytes + a.skip_bytes);
        TEST_ASSERT_EQUAL_UINT32(after, hub_input_less_lag(&off, after));
        TEST_ASSERT_EQUAL_UINT32(after, hub_input_less_lag(&zero, after));
        const uint32_t la = hub_input_level(&ref, after);
        TEST_ASSERT_EQUAL_UINT32(la, hub_input_level(&off, after));
        TEST_ASSERT_EQUAL_UINT32(la, hub_input_level(&zero, after));
        hub_input_rate_t ra, rb, rc;
        const bool ta = hub_input_take_rate(&ref, &ra);
        TEST_ASSERT_EQUAL(ta, hub_input_take_rate(&off, &rb));
        TEST_ASSERT_EQUAL(ta, hub_input_take_rate(&zero, &rc));
        if (ta) {
            TEST_ASSERT_EQUAL_MEMORY(&ra, &rb, sizeof ra);
            TEST_ASSERT_EQUAL_UINT32(0, ra.lag_blocks);
            TEST_ASSERT_EQUAL_UINT32(ra.trims, rc.trims);
            TEST_ASSERT_EQUAL_UINT32(ra.trim_frames, rc.trim_frames);
            TEST_ASSERT_EQUAL(ra.report, rc.report);
            TEST_ASSERT_EQUAL_UINT32(0, rc.lag_held);
        }
    }
    TEST_ASSERT_TRUE(ref.trims > 10); /* the sequence did trim, at once and after the hold */
    TEST_ASSERT_TRUE(ref.underruns > 10);
    TEST_ASSERT_EQUAL_UINT32(ref.trims, off.trims);
    TEST_ASSERT_EQUAL_UINT32(ref.trim_frames, zero.trim_frames);
}

/* 23 ms of lag on top of the target: without the lag the trim skips it (the bench's chain); with it nothing, and the
 * window counts the block it held back. A real excess on top of the lag is still trimmed, the excess only. */
static void test_input_trim_holds_the_lag_back(void)
{
    static hub_input_t in;
    const uint32_t lag = 1104u; /* 23 ms */
    trimmed_input(&in);
    hub_input_block(&in, true, (size_t)(TARGET + BLOCK) * FB);
    hub_input_level(&in, TARGET * FB);
    hub_input_step_t s = hub_input_block(&in, true, (size_t)(TARGET + BLOCK + lag) * FB);
    TEST_ASSERT_EQUAL_UINT32(BLOCK * FB, s.skip_bytes); /* before: a block now, and on down to the target */

    trimmed_input(&in);
    hub_input_block(&in, true, (size_t)(TARGET + BLOCK) * FB);
    hub_input_level(&in, TARGET * FB);
    hub_input_lag(&in, true, (size_t)lag * FB);
    s = hub_input_block(&in, true, (size_t)(TARGET + BLOCK + lag) * FB);
    TEST_ASSERT_EQUAL_UINT32(0, s.skip_bytes);
    TEST_ASSERT_EQUAL_UINT32((size_t)TARGET * FB, hub_input_less_lag(&in, (size_t)(TARGET + lag) * FB));
    TEST_ASSERT_EQUAL_UINT32(0, hub_input_less_lag(&in, (size_t)(lag - 1u) * FB));
    TEST_ASSERT_EQUAL_UINT32(1, in.rate_lag_held);
    TEST_ASSERT_EQUAL_UINT32(1, in.rate_lag_blocks);
    TEST_ASSERT_EQUAL_UINT32(lag, in.rate_lag_max);
    /* 23 ms of lag and 22 ms the laptop really sent ahead: the 22 ms only, a block a block */
    s = hub_input_block(&in, true, (size_t)(TARGET + BLOCK + lag + 1056u) * FB);
    TEST_ASSERT_EQUAL_UINT32(BLOCK * FB, s.skip_bytes);
    uint32_t skipped = BLOCK;
    uint32_t level = 1056u - BLOCK;
    while (in.trim_more) {
        s = hub_input_block(&in, true, (size_t)(TARGET + BLOCK + lag + level) * FB);
        skipped += (uint32_t)(s.skip_bytes / FB);
        level -= (uint32_t)(s.skip_bytes / FB);
    }
    TEST_ASSERT_EQUAL_UINT32(1056u, skipped);
    TEST_ASSERT_EQUAL_UINT32(0, level);
}

/* ---- the model ---- */

typedef struct {
    hub_input_t in;
    hub_fb_t fb;
    hub_pace_t pace;
    bool lag_on;          /* stereo pairs (pair-cost2) */
    int64_t t;            /* the task's time, us */
    int64_t next_eof;
    int64_t last_eof;
    int q;                /* written blocks the DMA has not finished */
    uint32_t silent;      /* blocks the DMA played that nobody wrote */
    double fifo;          /* frames */
    double host_hz;
    int64_t host_t;
    float adj_min, adj_max;
    uint32_t dry_blocks;
    double after_read;    /* frames left by the last read */
} loop_t;

static loop_t L;

/* The laptop's frames and the DMA's ends of block up to time t. */
static void advance(int64_t t)
{
    while (L.next_eof <= t) {
        L.fifo += L.host_hz * (double)(L.next_eof - L.host_t) / 1e6;
        L.host_t = L.next_eof;
        if (L.q > 0) {
            L.q--;
        } else {
            L.silent++;
        }
        L.last_eof = L.next_eof;
        L.next_eof += BLK_US;
    }
    L.fifo += L.host_hz * (double)(t - L.host_t) / 1e6;
    L.host_t = t;
}

static void loop_open(bool lag_on)
{
    memset(&L, 0, sizeof L);
    trimmed_input(&L.in);
    hub_fb_init(&L.fb, 0.0f);
    hub_pace_init(&L.pace, BLK_US);
    L.lag_on = lag_on;
    L.host_hz = RATE;
    L.fifo = TARGET + BLOCK;
    L.q = DMA_Q;
    L.t = 100;
    L.next_eof = BLK_US;
    L.host_t = L.t;
}

/* One block of the given cost (us). */
static void loop_block(int64_t cost)
{
    advance(L.t);
    hub_input_lag(&L.in, L.lag_on, L.lag_on ? hub_pace_lag_bytes(hub_pace_lag_us(&L.pace), RATE, FB) : 0u);
    const size_t avail = (size_t)L.fifo * FB;
    const hub_input_step_t s = hub_input_block(&L.in, true, avail);
    const double took = (double)((s.read_bytes + s.skip_bytes) / FB);
    L.fifo -= took;
    L.after_read = L.fifo;
    if (s.read_bytes < BLOCK * FB) {
        L.dry_blocks++;
    }
    if (s.update_feedback) {
        const size_t after = hub_input_less_lag(&L.in, (size_t)L.fifo * FB);
        const float adj = hub_fb_update(&L.fb, (uint32_t)(after / FB), TARGET);
        L.host_hz = RATE + adj;
        if (adj < L.adj_min) {
            L.adj_min = adj;
        }
        if (adj > L.adj_max) {
            L.adj_max = adj;
        }
    }
    L.t += cost;
    advance(L.t);
    const int64_t start = L.t;
    if (L.q >= DMA_Q) { /* the write sits until the DMA finishes a block */
        L.t = L.next_eof;
        advance(L.t);
    }
    L.q++;
    L.t += 30;
    advance(L.t);
    if (L.lag_on) {
        hub_pace_write(&L.pace, start, L.t, L.last_eof);
    }
    hub_input_level(&L.in, (size_t)L.fifo * FB);
}

/* blocks of 3.6 ms (the bench's average 3.65 ms), with a run of `slow` blocks of 6 ms in the middle (1 ms behind a
 * block), as the bench's runs of slow blocks; then 20 s to settle */
static void loop_run(int slow)
{
    for (int i = 0; i < 2000; i++) {
        loop_block(3600 + (i * 37) % 300);
    }
    for (int i = 0; i < slow; i++) {
        loop_block(6000);
    }
    for (int i = 0; i < 4000; i++) {
        loop_block(3600 + (i * 37) % 300);
    }
}

/* The bench's chain: 23 ms behind. Before: the trim skips about the whole lag and the FIFO runs dry when the task
 * catches up. Stereo pairs with the lag taken out: nothing trimmed, nothing dry; the block of silence the buses played
 * (the lag went 3 ms past the cushion) is a real excess the feedback brings back. */
static void test_model_lag_past_the_cushion(void)
{
    loop_open(false);
    loop_run(23);
    const uint32_t old_silent = L.silent;
    TEST_ASSERT_TRUE(old_silent >= 1);
    TEST_ASSERT_TRUE(L.in.trim_frames >= 900u); /* 19 ms or more */
    TEST_ASSERT_TRUE(L.in.underruns >= 1);
    TEST_ASSERT_TRUE(L.dry_blocks >= 1);

    loop_open(true);
    loop_run(23);
    TEST_ASSERT_EQUAL_UINT32(old_silent, L.silent);
    TEST_ASSERT_EQUAL_UINT32(0, L.in.trims);
    TEST_ASSERT_EQUAL_UINT32(0, L.in.underruns);
    TEST_ASSERT_EQUAL_UINT32(0, L.dry_blocks);
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_lag_us(&L.pace));
    /* settled: the level after the read within 1 ms of the target again */
    TEST_ASSERT_TRUE(L.after_read > (double)TARGET - 48.0 && L.after_read < (double)TARGET + 48.0);
}

/* 15 ms behind (inside the cushion, the stereo-off control's peaks): no trim either way; the feedback swings less with
 * the lag taken out (bench m1r2b: 11/13-frame packets 2-3 times the control's). */
static void test_model_lag_inside_the_cushion(void)
{
    loop_open(false);
    loop_run(15);
    TEST_ASSERT_EQUAL_UINT32(0, L.silent);
    TEST_ASSERT_EQUAL_UINT32(0, L.in.trims);
    TEST_ASSERT_EQUAL_UINT32(0, L.in.underruns);
    const float old_low = L.adj_min;

    loop_open(true);
    loop_run(15);
    TEST_ASSERT_EQUAL_UINT32(0, L.silent);
    TEST_ASSERT_EQUAL_UINT32(0, L.in.trims);
    TEST_ASSERT_EQUAL_UINT32(0, L.in.underruns);
    TEST_ASSERT_TRUE(old_low < -5.0f);           /* the lag pulled the feedback down before */
    TEST_ASSERT_TRUE(L.adj_min > old_low / 4.0f); /* a quarter of that at most now */
}

/* On pace (no slow run) the two are the same loop: the lag is 0 and every decision as before. */
static void test_model_on_pace_identical(void)
{
    loop_open(false);
    loop_run(0);
    const loop_t a = L;
    loop_open(true);
    loop_run(0);
    TEST_ASSERT_EQUAL_UINT32(a.silent, L.silent);
    TEST_ASSERT_EQUAL_UINT32(a.in.trims, L.in.trims);
    TEST_ASSERT_EQUAL_UINT32(a.in.underruns, L.in.underruns);
    TEST_ASSERT_EQUAL_FLOAT(a.adj_min, L.adj_min);
    TEST_ASSERT_EQUAL_FLOAT(a.adj_max, L.adj_max);
    TEST_ASSERT_TRUE(a.fifo == L.fifo);
}

/* fifo-paced: bench 2026-11-02 S+D, the 5 s line of 09:21:38: FIFO 20.27..44.04 ms, task lag max 23.31 ms */
static void test_level_less_lag(void)
{
    TEST_ASSERT_EQUAL_UINT32(20730, hub_pace_level_us(44040, 23310));
    TEST_ASSERT_EQUAL_UINT32(20270, hub_pace_level_us(20270, 0)); /* on pace, or the pace unknown: the level itself */
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_level_us(5000, 5000));
    TEST_ASSERT_EQUAL_UINT32(0, hub_pace_level_us(5000, HUB_PACE_LAG_MAX_US));
}

void run_hub_pace_tests(void)
{
    RUN_TEST(test_level_less_lag);
    RUN_TEST(test_pace_unknown_until_a_write_waits);
    RUN_TEST(test_pace_on_time_is_no_lag);
    RUN_TEST(test_pace_behind_counts_the_lag_and_catches_up);
    RUN_TEST(test_pace_coincidence_and_the_pace_after_silence);
    RUN_TEST(test_pace_reset_and_bytes);
    RUN_TEST(test_input_lag_off_or_zero_is_the_input_before);
    RUN_TEST(test_input_trim_holds_the_lag_back);
    RUN_TEST(test_model_lag_past_the_cushion);
    RUN_TEST(test_model_lag_inside_the_cushion);
    RUN_TEST(test_model_on_pace_identical);
}
