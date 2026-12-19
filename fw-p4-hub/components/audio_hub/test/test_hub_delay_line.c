/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for hub_delay's delay line (ADR-0015): one ring of the four outputs, written once per 5 ms
 * block by the audio task and read by two readers (Auracast, local output) at their own delays, with a
 * crossfade when a delay changes (T changed on air, or turned on or off).
 *
 * The signal: a ramp per channel, x(c, i) = (i * 7 + c * 1000) mod 30000 + 1 for the i-th frame written
 * since the start (never 0, so silence is recognisable).
 */
#include "hub_delay.h"
#include "unity.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CH      4u
#define BLOCK   240u
#define RATE    48000u
#define XFADE   960u    /* 20 ms */

static int16_t x(uint32_t c, int64_t i)
{
    if (i < 0) {
        return 0; /* before the first write: the zeroed memory */
    }
    return (int16_t)((i * 7 + (int64_t)c * 1000) % 30000 + 1);
}

typedef struct {
    hub_delay_line_t line;
    int16_t *mem;
    int64_t written;    /* frames written so far */
    int16_t in[BLOCK * CH];
} rig_t;

static void rig_open(rig_t *r, uint32_t cap)
{
    memset(r, 0, sizeof *r);
    r->mem = calloc((size_t)cap * CH, sizeof(int16_t));
    TEST_ASSERT_NOT_NULL(r->mem);
    TEST_ASSERT_TRUE(hub_delay_line_attach(&r->line, r->mem, cap, CH));
}

static void rig_close(rig_t *r)
{
    free(r->mem);
    r->mem = NULL;
}

/* Write the next block of the ramp. */
static void rig_write(rig_t *r)
{
    for (uint32_t f = 0; f < BLOCK; f++) {
        for (uint32_t c = 0; c < CH; c++) {
            r->in[f * CH + c] = x(c, r->written + f);
        }
    }
    hub_delay_line_write(&r->line, r->in, BLOCK);
    r->written += BLOCK;
}

/* The block just read is the ramp delayed by d frames, exactly. */
static void assert_delayed(const rig_t *r, const int16_t *out, uint32_t d)
{
    int64_t first = r->written - BLOCK;
    for (uint32_t f = 0; f < BLOCK; f++) {
        for (uint32_t c = 0; c < CH; c++) {
            if (x(c, first + f - (int64_t)d) != out[f * CH + c]) {
                char msg[96];
                snprintf(msg, sizeof msg, "frame %lld ch %u delay %u", (long long)(first + f), (unsigned)c, (unsigned)d);
                TEST_FAIL_MESSAGE(msg);
            }
        }
    }
}

static void test_attach_checks_its_arguments(void)
{
    hub_delay_line_t l;
    int16_t m[8];
    TEST_ASSERT_FALSE(hub_delay_line_attach(&l, NULL, 2, 4));
    TEST_ASSERT_FALSE(hub_delay_line_attach(&l, m, 0, 4));
    TEST_ASSERT_FALSE(hub_delay_line_attach(&l, m, 2, 0));
    TEST_ASSERT_TRUE(hub_delay_line_attach(&l, m, 2, 4));
}

/* Delay 0 through the line is the input itself: turning T off ends exactly on the undelayed path. */
static void test_delay_zero_is_the_input(void)
{
    rig_t r;
    rig_open(&r, 1000);
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, 0, XFADE);
    int16_t out[BLOCK * CH];
    for (int b = 0; b < 20; b++) { /* across several wraps of a 1000-frame ring */
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
        TEST_ASSERT_EQUAL_INT16_ARRAY(r.in, out, BLOCK * CH);
    }
    rig_close(&r);
}

/* A fixed delay, not a multiple of the block, across the ring's wrap; channels stay apart. */
static void test_fixed_delay_across_the_wrap(void)
{
    rig_t r;
    rig_open(&r, 1000);
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, 537, XFADE);
    int16_t out[BLOCK * CH];
    for (int b = 0; b < 40; b++) {
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
        assert_delayed(&r, out, 537);
    }
    rig_close(&r);
}

/* The largest delay the capacity allows (cap - block) is still intact; T 2000 ms at 48 kHz. */
static void test_largest_delay_fits(void)
{
    uint32_t cap = hub_delay_capacity_frames(RATE, BLOCK);
    rig_t r;
    rig_open(&r, cap);
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, cap - BLOCK, XFADE);
    TEST_ASSERT_EQUAL_UINT32(96000u, cap - BLOCK);
    int16_t out[BLOCK * CH];
    for (int b = 0; b < 900; b++) { /* 4.5 s: more than two turns of the ring */
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
        assert_delayed(&r, out, cap - BLOCK);
    }
    rig_close(&r);
}

/* Two readers of one line, each at its own delay (Auracast and the local output at T = 500 ms). */
static void test_two_readers_one_line(void)
{
    uint32_t cap = hub_delay_capacity_frames(RATE, BLOCK);
    rig_t r;
    rig_open(&r, cap);
    hub_delay_reader_t au, lo;
    hub_delay_reader_init(&au, 17976, XFADE); /* 374.5 ms */
    hub_delay_reader_init(&lo, 21408, XFADE); /* 446 ms */
    int16_t oa[BLOCK * CH], ol[BLOCK * CH];
    for (int b = 0; b < 300; b++) {
        rig_write(&r);
        hub_delay_line_read(&r.line, &au, oa, BLOCK);
        hub_delay_line_read(&r.line, &lo, ol, BLOCK);
        assert_delayed(&r, oa, 17976);
        assert_delayed(&r, ol, 21408);
    }
    rig_close(&r);
}

/* Off -> on: from delay 0 to D on a fresh (zeroed) line. The path fades out over 20 ms, is silent, and
 * from D after the change it plays exactly what came in from the change on: nothing is skipped. */
static void test_turning_on_pauses_then_continues(void)
{
    const uint32_t D = 4800; /* 100 ms */
    rig_t r;
    rig_open(&r, 6000);
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, 0, XFADE);
    TEST_ASSERT_TRUE(hub_delay_reader_set(&rd, D));
    TEST_ASSERT_FALSE(hub_delay_reader_settled(&rd));
    int16_t out[BLOCK * CH];
    for (int b = 0; b < 4; b++) { /* the 20 ms fade out: the input, its gain falling to 0 */
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
        for (uint32_t f = 0; f < BLOCK; f++) {
            int64_t i = r.written - BLOCK + f;
            float g = (float)(i + 1) / (float)(XFADE + 1);
            TEST_ASSERT_INT_WITHIN(1, (int)lrintf((1.0f - g) * (float)x(0, i)), out[f * CH]);
        }
    }
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&rd));
    for (int b = 4; b < 60; b++) {
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
        assert_delayed(&r, out, D); /* silence (x of i < 0) until frame D, then the ramp from frame 0 */
    }
    rig_close(&r);
}

/* A live change while on (T 500 -> 700 -> 300): a crossfade from the old delay to the new one, then
 * exactly the new delay. A change during a crossfade is refused and made after it. */
static void test_live_changes_crossfade(void)
{
    uint32_t cap = hub_delay_capacity_frames(RATE, BLOCK);
    rig_t r;
    rig_open(&r, cap);
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, 17976, XFADE);
    int16_t out[BLOCK * CH];
    for (int b = 0; b < 200; b++) {
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
    }
    assert_delayed(&r, out, 17976);

    const uint32_t steps[] = {27576, 8376, 0, 17976}; /* T 700, 300, off, 500 again */
    for (unsigned s = 0; s < sizeof steps / sizeof steps[0]; s++) {
        uint32_t from = hub_delay_reader_delay(&rd);
        TEST_ASSERT_TRUE(hub_delay_reader_set(&rd, steps[s]));
        TEST_ASSERT_EQUAL_UINT32(steps[s], hub_delay_reader_delay(&rd));
        for (int b = 0; b < 4; b++) {
            TEST_ASSERT_FALSE(hub_delay_reader_settled(&rd));
            TEST_ASSERT_FALSE(hub_delay_reader_set(&rd, 1234)); /* refused while fading */
            rig_write(&r);
            hub_delay_line_read(&r.line, &rd, out, BLOCK);
            for (uint32_t f = 0; f < BLOCK; f++) {
                int64_t i = r.written - BLOCK + f;
                uint32_t k = (uint32_t)b * BLOCK + f;
                float g = (float)(k + 1) / (float)(XFADE + 1);
                for (uint32_t c = 0; c < CH; c++) {
                    float want = (1.0f - g) * (float)x(c, i - from) + g * (float)x(c, i - steps[s]);
                    TEST_ASSERT_INT_WITHIN(1, (int)lrintf(want), out[f * CH + c]);
                }
            }
        }
        TEST_ASSERT_TRUE(hub_delay_reader_settled(&rd));
        for (int b = 0; b < 10; b++) {
            rig_write(&r);
            hub_delay_line_read(&r.line, &rd, out, BLOCK);
            assert_delayed(&r, out, steps[s]);
        }
    }
    rig_close(&r);
}

/* Setting the delay it already has changes nothing; no crossfade (xfade 0) jumps at once. */
static void test_same_delay_and_no_crossfade(void)
{
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, 100, XFADE);
    TEST_ASSERT_TRUE(hub_delay_reader_set(&rd, 100));
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&rd));
    hub_delay_reader_init(&rd, 100, 0);
    TEST_ASSERT_TRUE(hub_delay_reader_set(&rd, 300));
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&rd));
    TEST_ASSERT_EQUAL_UINT32(300, rd.delay);
}

/* A delay above the room (cap - block) is clamped to it rather than reading the block being written. */
static void test_too_large_delay_is_clamped(void)
{
    rig_t r;
    rig_open(&r, 1000);
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, 5000, XFADE);
    int16_t out[BLOCK * CH];
    for (int b = 0; b < 10; b++) {
        rig_write(&r);
        hub_delay_line_read(&r.line, &rd, out, BLOCK);
    }
    assert_delayed(&r, out, 1000 - BLOCK);
    rig_close(&r);
}

void run_hub_delay_line_tests(void)
{
    RUN_TEST(test_attach_checks_its_arguments);
    RUN_TEST(test_delay_zero_is_the_input);
    RUN_TEST(test_fixed_delay_across_the_wrap);
    RUN_TEST(test_largest_delay_fits);
    RUN_TEST(test_two_readers_one_line);
    RUN_TEST(test_turning_on_pauses_then_continues);
    RUN_TEST(test_live_changes_crossfade);
    RUN_TEST(test_same_delay_and_no_crossfade);
    RUN_TEST(test_too_large_delay_is_clamped);
}
