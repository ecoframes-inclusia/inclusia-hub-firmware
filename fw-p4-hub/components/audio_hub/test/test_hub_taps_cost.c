/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * taps-cost (2026-10-26): the audio task's cheaper tap and delay-line steps give exactly the samples of the steps they
 * replace, and the cost line's arithmetic.
 *
 *   - hub_tdm_delay(): the TDM blocks through the 24-bit line in place == hub_tdm_join() into a block,
 *     hub_delay_line32_write(), hub_delay_line32_read(), hub_tdm_split(): the words of both buses, the line's memory and
 *     its write position, block after block across the ring's wrap, through crossfades, a clamped delay and back to 0;
 *     with full 32-bit samples (the line keeps whatever it gets) and with 24-bit TDM words.
 *   - hub_feed_line_streams(): the stream feed packed straight into the 16-bit line == hub_feed_pack_streams() +
 *     hub_delay_line_write(): the line's memory and both readers' blocks.
 *   - hub_delay_line32_read_split() at another width (ch 6) == hub_delay_line32_read() and a split by hand.
 *   - the spans and commits at the ring's end.
 *   - hub_cost: marks, groups, the window, the counter's wrap.
 *   - a host micro-benchmark of the old and new steps on the real line size (3 MB, out of the host's caches like the
 *     kit's PSRAM), printed only: the bytes each step moves are what changes on the kit.
 */
#ifdef _WIN32
#include <windows.h> /* QueryPerformanceCounter (the benchmark); before the short macros below */
#else
#define _POSIX_C_SOURCE 200809L /* clock_gettime (the benchmark) */
#endif
#include "hub_cost.h"
#include "hub_delay.h"
#include "hub_feed.h"
#include "hub_tdm.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define F    240
#define S    HUB_TDM_SLOTS
#define W    HUB_TDM_WIDE
#define CAP  (5 * F + 97) /* not a multiple of the block: writes and reads split at the ring's end */

static uint32_t s_rng = 12345u;

static int32_t rnd32(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (int32_t)s_rng;
}

/* ------------------------------------------------------------------------- */
/* hub_tdm_delay == join + write + read + split                               */
/* ------------------------------------------------------------------------- */

/* Both paths over blocks; at the given blocks the reader moves to the given delay. words24: the buses carry TDM words
 * (low byte 0) as in the build, else any 32-bit value. */
static void tdm_delay_case(bool words24, uint32_t xfade)
{
    static int32_t mem_ref[CAP * W], mem_new[CAP * W], io[W * F];
    static int32_t ref0[S * F], ref1[S * F], new0[S * F], new1[S * F];
    memset(mem_ref, 0, sizeof mem_ref);
    memset(mem_new, 0, sizeof mem_new);
    hub_delay_line32_t lr, ln;
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&lr, mem_ref, CAP, W));
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&ln, mem_new, CAP, W));
    hub_delay_reader_t rr, rn;
    hub_delay_reader_init(&rr, 0, xfade);
    hub_delay_reader_init(&rn, 0, xfade);
    /* block -> delay: a fade up, a fade across a wrap, a delay past cap - n (clamped), back to 0 */
    static const struct {
        int blk;
        uint32_t d;
    } moves[] = {{2, 3 * F + 17}, {7, 100}, {12, CAP}, {17, 0}, {22, 4 * F + 96}};
    int mv = 0;
    for (int blk = 0; blk < 30; blk++) {
        if (mv < (int)(sizeof moves / sizeof moves[0]) && moves[mv].blk == blk) {
            TEST_ASSERT_TRUE(hub_delay_reader_settled(&rr)); /* the moves are 5 blocks apart, the fades shorter */
            TEST_ASSERT_TRUE(hub_delay_reader_set(&rr, moves[mv].d));
            TEST_ASSERT_TRUE(hub_delay_reader_set(&rn, moves[mv].d));
            mv++;
        }
        for (int i = 0; i < S * F; i++) {
            int32_t a = rnd32(), b = rnd32();
            if (words24) {
                a = hub_tdm_word24(a);
                b = hub_tdm_word24(b);
            }
            ref0[i] = new0[i] = a;
            ref1[i] = new1[i] = b;
        }
        hub_tdm_join(ref0, ref1, io, F);
        hub_delay_line32_write(&lr, io, F);
        hub_delay_line32_read(&lr, &rr, io, F);
        hub_tdm_split(io, ref0, ref1, F);
        hub_tdm_delay(&ln, &rn, new0, new1, F);
        TEST_ASSERT_EQUAL_INT32_ARRAY(ref0, new0, S * F);
        TEST_ASSERT_EQUAL_INT32_ARRAY(ref1, new1, S * F);
        TEST_ASSERT_EQUAL_UINT32(lr.wpos, ln.wpos);
        TEST_ASSERT_EQUAL_MEMORY(&rr, &rn, sizeof rr);
    }
    TEST_ASSERT_EQUAL_INT(5, mv);
    TEST_ASSERT_EQUAL_MEMORY(mem_ref, mem_new, sizeof mem_ref);
}

static void test_tdm_delay_is_join_write_read_split(void)
{
    tdm_delay_case(true, 0);    /* jumps */
    tdm_delay_case(true, 300);  /* crossfades longer than a block */
    tdm_delay_case(false, 300); /* any 32-bit value, the fade's rounding and clamps */
    tdm_delay_case(false, 50);
}

/* ------------------------------------------------------------------------- */
/* hub_feed_line_streams == pack_streams + line write                         */
/* ------------------------------------------------------------------------- */

static void test_line_streams_is_pack_and_write(void)
{
    static int16_t mem_ref[CAP * HUB_FEED_STREAMS], mem_new[CAP * HUB_FEED_STREAMS];
    static int16_t bus0[2 * F], bus1[2 * F], phone[HUB_FEED_PHONE * F], stream[HUB_FEED_STREAMS * F];
    static int16_t or_[HUB_FEED_STREAMS * F], on[HUB_FEED_STREAMS * F];
    memset(mem_ref, 0, sizeof mem_ref);
    memset(mem_new, 0, sizeof mem_new);
    hub_delay_line_t lr, ln;
    TEST_ASSERT_TRUE(hub_delay_line_attach(&lr, mem_ref, CAP, HUB_FEED_STREAMS));
    TEST_ASSERT_TRUE(hub_delay_line_attach(&ln, mem_new, CAP, HUB_FEED_STREAMS));
    hub_delay_reader_t ar, an, lor, lon; /* the Auracast and the local reader of each line */
    hub_delay_reader_init(&ar, 0, 200);
    hub_delay_reader_init(&an, 0, 200);
    hub_delay_reader_init(&lor, 0, 200);
    hub_delay_reader_init(&lon, 0, 200);
    for (int blk = 0; blk < 25; blk++) {
        if (blk == 3) {
            hub_delay_reader_set(&ar, 2 * F + 5);
            hub_delay_reader_set(&an, 2 * F + 5);
            hub_delay_reader_set(&lor, 4 * F);
            hub_delay_reader_set(&lon, 4 * F);
        }
        for (int i = 0; i < 2 * F; i++) {
            bus0[i] = (int16_t)rnd32();
            bus1[i] = (int16_t)rnd32();
        }
        for (int i = 0; i < HUB_FEED_PHONE * F; i++) {
            phone[i] = (int16_t)rnd32();
        }
        hub_feed_pack_streams(bus0, bus1, phone, stream, F);
        hub_delay_line_write(&lr, stream, F);
        hub_feed_line_streams(&ln, bus0, bus1, phone, F);
        TEST_ASSERT_EQUAL_UINT32(lr.wpos, ln.wpos);
        hub_delay_line_read(&lr, &ar, or_, F);
        hub_delay_line_read(&ln, &an, on, F);
        TEST_ASSERT_EQUAL_INT16_ARRAY(or_, on, HUB_FEED_STREAMS * F);
        hub_delay_line_read(&lr, &lor, or_, F);
        hub_delay_line_read(&ln, &lon, on, F);
        TEST_ASSERT_EQUAL_INT16_ARRAY(or_, on, HUB_FEED_STREAMS * F);
    }
    TEST_ASSERT_EQUAL_MEMORY(mem_ref, mem_new, sizeof mem_ref);
}

/* ------------------------------------------------------------------------- */
/* read_split at another width; the spans                                     */
/* ------------------------------------------------------------------------- */

static void test_read_split_other_width(void)
{
    enum { CH = 6, H = 3 };
    static int32_t mem[CAP * CH], in[CH * F], out[CH * F], o0[H * F], o1[H * F];
    memset(mem, 0, sizeof mem);
    hub_delay_line32_t l;
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&l, mem, CAP, CH));
    hub_delay_reader_t ra, rb;
    hub_delay_reader_init(&ra, 0, 150);
    hub_delay_reader_init(&rb, 0, 150);
    for (int blk = 0; blk < 12; blk++) {
        if (blk == 2) {
            hub_delay_reader_set(&ra, F + 33);
            hub_delay_reader_set(&rb, F + 33);
        }
        for (int i = 0; i < CH * F; i++) {
            in[i] = rnd32();
        }
        hub_delay_line32_write(&l, in, F);
        hub_delay_line32_read(&l, &ra, out, F);
        hub_delay_line32_read_split(&l, &rb, o0, o1, F);
        for (int f = 0; f < F; f++) {
            for (int c = 0; c < H; c++) {
                TEST_ASSERT_EQUAL_INT32(out[f * CH + c], o0[f * H + c]);
                TEST_ASSERT_EQUAL_INT32(out[f * CH + H + c], o1[f * H + c]);
            }
        }
    }
}

static void test_spans_at_the_ring_end(void)
{
    static int16_t m16[10 * 2];
    static int32_t m32[10 * 3];
    hub_delay_line_t l;
    hub_delay_line32_t l32;
    TEST_ASSERT_TRUE(hub_delay_line_attach(&l, m16, 10, 2));
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&l32, m32, 10, 3));
    int16_t *a = NULL, *b = NULL;
    int32_t *a32 = NULL, *b32 = NULL;
    l.wpos = 4;
    TEST_ASSERT_EQUAL_UINT32(6, hub_delay_line_spans(&l, 6, &a, &b)); /* exactly to the end: one run */
    TEST_ASSERT_EQUAL_PTR(&m16[8], a);
    TEST_ASSERT_NULL(b);
    hub_delay_line_commit(&l, 6);
    TEST_ASSERT_EQUAL_UINT32(0, l.wpos);
    l.wpos = 7;
    TEST_ASSERT_EQUAL_UINT32(3, hub_delay_line_spans(&l, 5, &a, &b)); /* 3 at the end, 2 from the start */
    TEST_ASSERT_EQUAL_PTR(&m16[14], a);
    TEST_ASSERT_EQUAL_PTR(m16, b);
    hub_delay_line_commit(&l, 5);
    TEST_ASSERT_EQUAL_UINT32(2, l.wpos);
    l32.wpos = 9;
    TEST_ASSERT_EQUAL_UINT32(1, hub_delay_line32_spans(&l32, 10, &a32, &b32)); /* n == cap */
    TEST_ASSERT_EQUAL_PTR(&m32[27], a32);
    TEST_ASSERT_EQUAL_PTR(m32, b32);
    hub_delay_line32_commit(&l32, 10);
    TEST_ASSERT_EQUAL_UINT32(9, l32.wpos);
    l32.wpos = 0;
    TEST_ASSERT_EQUAL_UINT32(4, hub_delay_line32_spans(&l32, 4, &a32, &b32));
    TEST_ASSERT_EQUAL_PTR(m32, a32);
    TEST_ASSERT_NULL(b32);
}

/* ------------------------------------------------------------------------- */
/* hub_cost                                                                   */
/* ------------------------------------------------------------------------- */

static void test_cost_marks_groups_and_window(void)
{
    hub_cost_t c;
    hub_cost_init(&c);
    hub_cost_window_t w;
    memset(&w, 0, sizeof w);
    uint32_t t = 0xFFFFF000u; /* the counter wraps inside the first block */
    for (int b = 0; b < HUB_COST_WINDOW_BLOCKS; b++) {
        hub_cost_begin(&c, t);
        t += 1000;
        hub_cost_mark(&c, HUB_JOB_IN_READ, t);
        t += 360;
        hub_cost_mark(&c, HUB_JOB_PACK_WIDE, t);
        t += (b == 7) ? 9000 : 3000; /* one slow wide tap */
        hub_cost_mark(&c, HUB_JOB_TAP_WIDE, t);
        t += 500;
        hub_cost_mark(&c, HUB_JOB_DELAY, t);
        if (b % 2 == 0) { /* the local taps, then the line again (accumulates) */
            t += 100;
            hub_cost_mark(&c, HUB_JOB_TAP_LOCAL, t);
            t += 50;
            hub_cost_mark(&c, HUB_JOB_DELAY, t);
        }
        t += 200;
        hub_cost_mark(&c, HUB_JOB_TDM, t);
        t += 1000000; /* the wait for the DMA: not the block's processing */
        hub_cost_mark(&c, HUB_JOB_I2S_WRITE, t);
        t += 40;
        hub_cost_mark(&c, HUB_JOB_AFTER, t);
        TEST_ASSERT_EQUAL(b == HUB_COST_WINDOW_BLOCKS - 1, hub_cost_closes(&c));
        const bool closed = hub_cost_end(&c, &w);
        TEST_ASSERT_EQUAL(b == HUB_COST_WINDOW_BLOCKS - 1, closed);
    }
    TEST_ASSERT_EQUAL_UINT32(1, w.seq);
    TEST_ASSERT_EQUAL_UINT32(HUB_COST_WINDOW_BLOCKS, w.blocks);
    TEST_ASSERT_EQUAL_UINT32(1000, w.job[HUB_JOB_IN_READ].max);
    TEST_ASSERT_EQUAL_UINT64(1000ull * HUB_COST_WINDOW_BLOCKS, w.job[HUB_JOB_IN_READ].sum);
    TEST_ASSERT_EQUAL_UINT32(9000, w.job[HUB_JOB_TAP_WIDE].max);
    TEST_ASSERT_EQUAL_UINT32(550, w.job[HUB_JOB_DELAY].max);
    TEST_ASSERT_EQUAL_UINT32(HUB_COST_WINDOW_BLOCKS / 2, w.job[HUB_JOB_TAP_LOCAL].n);
    TEST_ASSERT_EQUAL_UINT32(0, w.job[HUB_JOB_ROUTER].n); /* never marked */
    /* the groups are per block: taps = pack_wide + tap_wide + tap_local, delay = delay + tdm */
    TEST_ASSERT_EQUAL_UINT32(360 + 9000, w.group[HUB_COST_TAPS].max);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)HUB_COST_WINDOW_BLOCKS * 3360 + 6000 + 100 * (HUB_COST_WINDOW_BLOCKS / 2),
                             w.group[HUB_COST_TAPS].sum);
    TEST_ASSERT_EQUAL_UINT32(750, w.group[HUB_COST_DELAY].max);
    /* the block: everything but the I2S writes; block 7 (odd: no local taps) is the slowest */
    TEST_ASSERT_EQUAL_UINT32(1000 + 360 + 9000 + 500 + 200 + 40, w.group[HUB_COST_BLOCK].max);
    TEST_ASSERT_EQUAL_UINT32(1000000, w.job[HUB_JOB_I2S_WRITE].max);
    /* the next window starts empty and counts on */
    TEST_ASSERT_EQUAL_UINT32(1, c.win.seq);
    TEST_ASSERT_EQUAL_UINT32(0, c.win.blocks);
    TEST_ASSERT_EQUAL_UINT32(0, c.win.job[HUB_JOB_IN_READ].n);
    /* us at 360 MHz */
    TEST_ASSERT_EQUAL_UINT32(25, hub_cost_us(9000, 360));
    TEST_ASSERT_EQUAL_UINT32(2, hub_cost_avg_us(&w.job[HUB_JOB_IN_READ], 360));
    TEST_ASSERT_EQUAL_UINT32(0, hub_cost_us(9000, 0));
    TEST_ASSERT_EQUAL(HUB_COST_TAPS, hub_cost_group_of(HUB_JOB_TAP_RAW));
    TEST_ASSERT_EQUAL(HUB_COST_TAPS, hub_cost_group_of(HUB_JOB_PRES_TAKE));
    TEST_ASSERT_EQUAL(HUB_COST_DELAY, hub_cost_group_of(HUB_JOB_TDM));
    TEST_ASSERT_EQUAL(HUB_COST_BLOCK, hub_cost_group_of(HUB_JOB_RAW16));
    TEST_ASSERT_EQUAL(HUB_COST_BLOCK, hub_cost_group_of(HUB_JOB_WATCHDOG));
    TEST_ASSERT_EQUAL(HUB_COST_GROUPS, hub_cost_group_of(HUB_JOB_I2S_WRITE));
    TEST_ASSERT_EQUAL_STRING("raw16", hub_job_name(HUB_JOB_RAW16));
    TEST_ASSERT_EQUAL_STRING("tdm", hub_job_name(HUB_JOB_TDM));
}

/* ------------------------------------------------------------------------- */
/* Host micro-benchmark (printed only)                                        */
/* ------------------------------------------------------------------------- */

#define BENCH_CAP   (96000 + F) /* hub_delay_capacity_frames(48000, 240): the real line, 3 MB at 8 x 32 bit */
#define BENCH_ITERS 2000        /* 10 s of blocks: the write position walks 480000 frames, the ring wraps */
#define BENCH_REPS  5           /* the best of 5 runs */

#ifdef _WIN32
static double now_s(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

static double best_us(double best, double t0, double t1)
{
    const double us = (t1 - t0) * 1e6 / BENCH_ITERS;
    return best < 0 || us < best ? us : best;
}

static void test_host_benchmark_old_and_new_steps(void)
{
    int32_t *ring_old = calloc((size_t)BENCH_CAP * W, sizeof(int32_t));
    int32_t *ring_new = calloc((size_t)BENCH_CAP * W, sizeof(int32_t));
    int32_t *io = calloc((size_t)W * F, sizeof(int32_t)); /* the old staging block (PSRAM on the kit) */
    int16_t *r16_old = calloc((size_t)BENCH_CAP * HUB_FEED_STREAMS, sizeof(int16_t));
    int16_t *r16_new = calloc((size_t)BENCH_CAP * HUB_FEED_STREAMS, sizeof(int16_t));
    TEST_ASSERT_NOT_NULL(ring_old);
    TEST_ASSERT_NOT_NULL(ring_new);
    TEST_ASSERT_NOT_NULL(io);
    TEST_ASSERT_NOT_NULL(r16_old);
    TEST_ASSERT_NOT_NULL(r16_new);
    static int32_t b0[S * F], b1[S * F];
    static int16_t s0[2 * F], s1[2 * F], ph[HUB_FEED_PHONE * F], st[HUB_FEED_STREAMS * F];
    for (int i = 0; i < S * F; i++) {
        b0[i] = hub_tdm_word24(rnd32());
        b1[i] = hub_tdm_word24(rnd32());
    }
    hub_delay_line32_t lo, ln;
    hub_delay_line_t l16o, l16n;
    hub_delay_line32_attach(&lo, ring_old, BENCH_CAP, W);
    hub_delay_line32_attach(&ln, ring_new, BENCH_CAP, W);
    hub_delay_line_attach(&l16o, r16_old, BENCH_CAP, HUB_FEED_STREAMS);
    hub_delay_line_attach(&l16n, r16_new, BENCH_CAP, HUB_FEED_STREAMS);
    hub_delay_reader_t ro, rn;
    hub_delay_reader_init(&ro, 17760, 0); /* the bench's Auracast delay 370 ms */
    hub_delay_reader_init(&rn, 17760, 0);
    double old32 = -1, new32 = -1, old16 = -1, new16 = -1;
    for (int rep = 0; rep < BENCH_REPS; rep++) {
        double t0 = now_s();
        for (int k = 0; k < BENCH_ITERS; k++) {
            hub_tdm_join(b0, b1, io, F);
            hub_delay_line32_write(&lo, io, F);
            hub_delay_line32_read(&lo, &ro, io, F);
            hub_tdm_split(io, b0, b1, F);
        }
        double t1 = now_s();
        for (int k = 0; k < BENCH_ITERS; k++) {
            hub_tdm_delay(&ln, &rn, b0, b1, F);
        }
        double t2 = now_s();
        for (int k = 0; k < BENCH_ITERS; k++) {
            hub_feed_pack_streams(s0, s1, ph, st, F);
            hub_delay_line_write(&l16o, st, F);
        }
        double t3 = now_s();
        for (int k = 0; k < BENCH_ITERS; k++) {
            hub_feed_line_streams(&l16n, s0, s1, ph, F);
        }
        double t4 = now_s();
        old32 = best_us(old32, t0, t1);
        new32 = best_us(new32, t1, t2);
        old16 = best_us(old16, t2, t3);
        new16 = best_us(new16, t3, t4);
    }
    char msg[320];
    snprintf(msg, sizeof msg,
             "host, us a block (best of %d x %d): 24-bit line old %.2f new %.2f; 16-bit stream feed old %.2f new %.2f "
             "(copies a block: 24-bit line old 4 x 7680 B, 6 of the 8 sides in PSRAM, new 2 x 7680 B, 2 sides in "
             "PSRAM; stream feed old 2 x 3840 B, new 1 x 3840 B)",
             BENCH_REPS, BENCH_ITERS, old32, new32, old16, new16);
    TEST_MESSAGE(msg);
    free(ring_old);
    free(ring_new);
    free(io);
    free(r16_old);
    free(r16_new);
}

void run_hub_taps_cost_tests(void);

void run_hub_taps_cost_tests(void)
{
    RUN_TEST(test_tdm_delay_is_join_write_read_split);
    RUN_TEST(test_line_streams_is_pack_and_write);
    RUN_TEST(test_read_split_other_width);
    RUN_TEST(test_spans_at_the_ring_end);
    RUN_TEST(test_cost_marks_groups_and_window);
    RUN_TEST(test_host_benchmark_old_and_new_steps);
}
