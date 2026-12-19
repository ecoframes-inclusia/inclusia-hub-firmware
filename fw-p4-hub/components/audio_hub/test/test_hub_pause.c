/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_pause: the S31 TDM buses' clock pause (tdm-pause 2026-10-27).
 *
 * The state machine alone, then hub_pause_write_block() driving a model of the two TDM buses as the I2S driver runs
 * them (3 DMA descriptors of one block each, a free-descriptor queue filled at every end of block; disable empties
 * it and stops the clock; preload fills all three with zeros; enable starts at descriptor 0 at a frame start), one
 * step per 5 ms block. Block n is written at step n; the wire carries at each step the block the DMA plays.
 * dma-cushion (2026-10-28, AUDIO_HUB_DMA_BLOCKS 3..6): the bus tests run the model at every depth (s_desc
 * descriptors, as many zero blocks preloaded at a restart): block n plays s_desc - 1 blocks after it was written.
 */
#include <stdbool.h>
#include <string.h>

#include "hub_pause.h"
#include "unity.h"

#define DESC      HUB_PAUSE_PRELOAD_MAX /* the arrays; the model uses s_desc of them */
#define LAG       (s_desc - 1)          /* blocks between a write and its block on the wire */
#define STEPS     160

static int s_desc = HUB_PAUSE_PRELOAD_BLOCKS;
#define ZERO_BLK  (-1) /* a preloaded block of zeros */
#define NO_CLOCK  (-2) /* the bus is stopped: no BCLK, no WS */
#define FRAMES    240  /* frames a block (5 ms at 48 kHz) */
#define SLOTS     4

typedef struct {
    int content[DESC];
    int play;
    int freeq[DESC];
    int nfree;
    bool running;
} fbus_t;

typedef struct {
    fbus_t bus[HUB_PAUSE_BUSES];
    int step;
    int wire[HUB_PAUSE_BUSES][STEPS];
    int writes[HUB_PAUSE_BUSES], stops[HUB_PAUSE_BUSES], restarts[HUB_PAUSE_BUSES];
    int waits;
    int fails; /* a write with no free descriptor, or to a stopped bus */
} sim_t;

static void fbus_start(fbus_t *f)
{
    for (int d = 0; d < s_desc; d++) {
        f->content[d] = ZERO_BLK;
    }
    f->nfree = 0;
    f->play = 0;
    f->running = true;
}

static void op_write(void *ctx, int b)
{
    sim_t *s = ctx;
    fbus_t *f = &s->bus[b];
    if (!f->running || f->nfree == 0) {
        s->fails++;
        return;
    }
    const int d = f->freeq[0];
    memmove(&f->freeq[0], &f->freeq[1], (size_t)(f->nfree - 1) * sizeof f->freeq[0]);
    f->nfree--;
    f->content[d] = s->step;
    s->writes[b]++;
}

static void op_stop(void *ctx, int b)
{
    sim_t *s = ctx;
    s->bus[b].running = false;
    s->bus[b].nfree = 0;
    s->stops[b]++;
}

static void op_restart(void *ctx, int b)
{
    sim_t *s = ctx;
    fbus_start(&s->bus[b]);
    s->restarts[b]++;
}

static void op_wait(void *ctx)
{
    ((sim_t *)ctx)->waits++;
}

static const hub_pause_ops_t s_ops = {.write = op_write, .stop = op_stop, .restart = op_restart, .wait = op_wait};

static void sim_record(sim_t *s)
{
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        const fbus_t *f = &s->bus[b];
        s->wire[b][s->step] = f->running ? f->content[f->play] : NO_CLOCK;
    }
}

/* Step 0: both buses start (the hub's boot); the audio task's first block is step 1. */
static void sim_init(sim_t *s, hub_pause_t *p)
{
    memset(s, 0, sizeof *s);
    hub_pause_init(p);
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        fbus_start(&s->bus[b]);
    }
    sim_record(s);
    s->step = 1;
}

/* One block: the end of the block that played (its descriptor freed, the next one plays), then the audio task's
 * writes. */
static void sim_step(sim_t *s, hub_pause_t *p)
{
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        fbus_t *f = &s->bus[b];
        if (f->running) {
            f->freeq[f->nfree++] = f->play;
            f->play = (f->play + 1) % s_desc;
        }
    }
    hub_pause_write_block(p, HUB_PAUSE_BUSES, &s_ops, s);
    sim_record(s);
    s->step++;
}

static void sim_run_to(sim_t *s, hub_pause_t *p, int step)
{
    while (s->step < step) {
        sim_step(s, p);
    }
}

static void test_blocks(void)
{
    TEST_ASSERT_EQUAL_UINT32(20, hub_pause_blocks(HUB_PAUSE_MS_DEFAULT, 5000));
    TEST_ASSERT_EQUAL_UINT32(21, hub_pause_blocks(101, 5000));
    TEST_ASSERT_EQUAL_UINT32(6, hub_pause_blocks(HUB_PAUSE_MS_MIN, 5000)); /* > 20 ms timeout + one 5 ms chunk */
    TEST_ASSERT_EQUAL_UINT32(200, hub_pause_blocks(HUB_PAUSE_MS_MAX, 5000));
    TEST_ASSERT_EQUAL_UINT32(1, hub_pause_blocks(0, 5000));
    TEST_ASSERT_EQUAL_UINT32(1, hub_pause_blocks(5, 0));
    TEST_ASSERT_TRUE(HUB_PAUSE_MS_MIN > 20u + 5u);
    TEST_ASSERT_EQUAL_INT(3, HUB_PAUSE_PRELOAD_BLOCKS); /* the host build: no sdkconfig, the default */
}

/* Nobody asks: every block writes both buses, nothing else (a film plays untouched). */
static void test_no_request_is_untouched(void)
{
    hub_pause_t p;
    sim_t s;
    sim_init(&s, &p);
    sim_run_to(&s, &p, STEPS);
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        TEST_ASSERT_EQUAL_INT(STEPS - 1, s.writes[b]);
        TEST_ASSERT_EQUAL_INT(0, s.stops[b]);
        TEST_ASSERT_EQUAL_INT(0, s.restarts[b]);
        for (int t = s_desc; t < STEPS; t++) {
            TEST_ASSERT_EQUAL_INT(t - LAG, s.wire[b][t]); /* block n plays two blocks after it was written (3) */
        }
    }
    TEST_ASSERT_EQUAL_INT(0, s.waits);
    TEST_ASSERT_EQUAL_INT(0, s.fails);
}

/* audio_hub_tdm_pause(0, 100): bus A stops for 20 blocks, comes back with 3 zero blocks, then plays exactly the block
 * bus B plays (the delay line's position unchanged: nothing lost, nothing shifted). Bus B never stops and paces the
 * task (no timer wait). */
static void test_pause_bus_a(void)
{
    hub_pause_t p;
    sim_t s;
    sim_init(&s, &p);
    sim_run_to(&s, &p, 50);
    hub_pause_request(&p, 0, hub_pause_blocks(100, 5000));
    sim_run_to(&s, &p, STEPS);

    for (int t = 50; t < 70; t++) {
        TEST_ASSERT_EQUAL_INT(NO_CLOCK, s.wire[0][t]); /* 20 blocks = 100 ms without a clock */
    }
    for (int t = 70; t < 70 + s_desc; t++) {
        TEST_ASSERT_EQUAL_INT(ZERO_BLK, s.wire[0][t]); /* the preloaded zeros, whole blocks */
    }
    for (int t = 70 + s_desc; t < STEPS; t++) {
        TEST_ASSERT_EQUAL_INT(s.wire[1][t], s.wire[0][t]);
        TEST_ASSERT_EQUAL_INT(t - LAG, s.wire[0][t]);
    }
    for (int t = s_desc; t < STEPS; t++) {
        TEST_ASSERT_EQUAL_INT(t - LAG, s.wire[1][t]);
    }
    TEST_ASSERT_EQUAL_INT(1, s.stops[0]);
    TEST_ASSERT_EQUAL_INT(1, s.restarts[0]);
    TEST_ASSERT_EQUAL_INT(0, s.stops[1]);
    TEST_ASSERT_EQUAL_INT(0, s.waits);
    TEST_ASSERT_EQUAL_INT(0, s.fails);
    TEST_ASSERT_EQUAL_UINT32(1, p.bus[0].pauses);
    TEST_ASSERT_FALSE(p.bus[0].held);
}

/* Both buses at once: no write paces the task, the timer does (one wait a block, the restart block included), and
 * both come back in step. */
static void test_pause_both_buses(void)
{
    hub_pause_t p;
    sim_t s;
    sim_init(&s, &p);
    sim_run_to(&s, &p, 40);
    hub_pause_request(&p, 0, 20);
    hub_pause_request(&p, 1, 20);
    sim_run_to(&s, &p, STEPS);
    TEST_ASSERT_EQUAL_INT(21, s.waits);
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        TEST_ASSERT_EQUAL_INT(NO_CLOCK, s.wire[b][40]);
        TEST_ASSERT_EQUAL_INT(NO_CLOCK, s.wire[b][59]);
        TEST_ASSERT_EQUAL_INT(ZERO_BLK, s.wire[b][60]);
        TEST_ASSERT_EQUAL_INT(ZERO_BLK, s.wire[b][60 + s_desc - 1]);
        for (int t = 60 + s_desc; t < STEPS; t++) {
            TEST_ASSERT_EQUAL_INT(t - LAG, s.wire[b][t]);
        }
    }
    TEST_ASSERT_EQUAL_INT(0, s.fails);
}

/* The S31's receiver (s31-audio/slot-rotation): it takes the first word after its start as slot 0 and starts again
 * in any clock gap longer than its 20 ms read timeout plus one 5 ms chunk (5 blocks). It joined the running bus one
 * word late (bench 2026-10-27: hub slot n -> S31 slot n + 1); after the pause every word lands in its own slot. */
static void test_receiver_aligned_after_the_pause(void)
{
    hub_pause_t p;
    sim_t s;
    sim_init(&s, &p);
    sim_run_to(&s, &p, 30);
    hub_pause_request(&p, 0, hub_pause_blocks(HUB_PAUSE_MS_DEFAULT, 5000));
    sim_run_to(&s, &p, STEPS);

    unsigned idx = 1; /* the rotation it came back with */
    int gap = 0, wrong_before = 0, wrong_after = 0, restarted_at = -1;
    for (int t = s_desc; t < STEPS; t++) {
        const int blk = s.wire[0][t];
        if (blk == NO_CLOCK) {
            if (++gap == 5) {
                idx = 0; /* the receiver restarts in the gap: its next word is slot 0 */
                restarted_at = t;
            }
            continue;
        }
        gap = 0;
        for (int w = 0; w < FRAMES * SLOTS; w++, idx++) {
            const int slot = w % SLOTS; /* every block is whole frames: word 0 is slot 0 */
            if (blk == ZERO_BLK || (int)(idx % SLOTS) == slot) {
                continue;
            }
            if (restarted_at < 0) {
                wrong_before++;
            } else {
                wrong_after++;
            }
        }
    }
    TEST_ASSERT_TRUE(wrong_before > 0);
    TEST_ASSERT_TRUE(restarted_at >= 0);
    TEST_ASSERT_EQUAL_INT(0, wrong_after);
}

static hub_pause_act_t next_n(hub_pause_t *p, int bus, int n, int *holds)
{
    hub_pause_act_t a = HUB_PAUSE_SEND;
    for (int i = 0; i < n; i++) {
        a = hub_pause_next(p, bus);
        if (a == HUB_PAUSE_HOLD) {
            (*holds)++;
        }
    }
    return a;
}

/* A second call while the bus is stopped (the S31 restarted again): the gap lasts at least that long from then on;
 * a shorter one changes nothing. */
static void test_second_call_while_paused(void)
{
    hub_pause_t p;
    int holds = 0;
    hub_pause_init(&p);
    hub_pause_request(&p, 0, 20);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_STOP, hub_pause_next(&p, 0));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_HOLD, next_n(&p, 0, 9, &holds));
    hub_pause_request(&p, 0, 20); /* at block 10 of 20 */
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_HOLD, next_n(&p, 0, 20, &holds));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_RESTART, hub_pause_next(&p, 0));
    TEST_ASSERT_EQUAL_INT(29, holds); /* 30 blocks from the stop: 20 after the second call */
    TEST_ASSERT_EQUAL_UINT32(1, p.bus[0].extended);
    TEST_ASSERT_EQUAL_UINT32(1, p.bus[0].pauses);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_SEND, hub_pause_next(&p, 0));

    /* shorter than what is left: the gap stays 20 */
    holds = 0;
    hub_pause_request(&p, 0, 20);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_STOP, hub_pause_next(&p, 0));
    next_n(&p, 0, 9, &holds);
    hub_pause_request(&p, 0, 5);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_HOLD, next_n(&p, 0, 10, &holds));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_RESTART, hub_pause_next(&p, 0));
    TEST_ASSERT_EQUAL_INT(19, holds);
    TEST_ASSERT_EQUAL_UINT32(2, p.bus[0].extended);

    /* a call that comes at the restart block itself still extends it */
    holds = 0;
    hub_pause_request(&p, 0, 20);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_STOP, hub_pause_next(&p, 0));
    next_n(&p, 0, 19, &holds);
    hub_pause_request(&p, 0, 20);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_HOLD, next_n(&p, 0, 20, &holds));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_RESTART, hub_pause_next(&p, 0));
    TEST_ASSERT_EQUAL_INT(39, holds);

    /* a call just after a restart: a new pause at the next block */
    hub_pause_request(&p, 0, 6);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_STOP, hub_pause_next(&p, 0));
    TEST_ASSERT_TRUE(p.bus[0].held);

    /* the other bus never moved */
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_SEND, hub_pause_next(&p, 1));
    TEST_ASSERT_EQUAL_UINT32(0, p.bus[1].pauses);
}

/* Two calls before the audio task looks: the longer gap wins, whatever the order. */
static void test_calls_before_the_stop_take_the_longest(void)
{
    hub_pause_t p;
    int holds = 0;
    hub_pause_init(&p);
    hub_pause_request(&p, 1, 5);
    hub_pause_request(&p, 1, 20);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_STOP, hub_pause_next(&p, 1));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_HOLD, next_n(&p, 1, 19, &holds));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_RESTART, hub_pause_next(&p, 1));
    holds = 0;
    hub_pause_request(&p, 1, 20);
    hub_pause_request(&p, 1, 5);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_STOP, hub_pause_next(&p, 1));
    next_n(&p, 1, 19, &holds);
    TEST_ASSERT_EQUAL_INT(19, holds);
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_RESTART, hub_pause_next(&p, 1));
    TEST_ASSERT_EQUAL_UINT32(0, p.bus[1].extended);
}

static void test_bad_calls_are_ignored(void)
{
    hub_pause_t p;
    hub_pause_init(&p);
    hub_pause_request(&p, -1, 20);
    hub_pause_request(&p, HUB_PAUSE_BUSES, 20);
    hub_pause_request(&p, 0, 0);
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        TEST_ASSERT_EQUAL_INT(HUB_PAUSE_SEND, hub_pause_next(&p, b));
    }
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_SEND, hub_pause_next(&p, -1));
    TEST_ASSERT_EQUAL_INT(HUB_PAUSE_SEND, hub_pause_next(&p, HUB_PAUSE_BUSES));
}

/* ---- night-1101: dac5122's linked buses (bench 11-01: 'TDM bus B: clock start after the pause: ESP_ERR_INVALID_STATE
 * (pause 2)', then bus B stuck) ---- */

/* audio_hub.c's restart with the line out (tdm_pause_restart_line()): bus A's restart starts the slave bus B first and
 * marks it; bus B's own restart in that block is then done. A restart of a bus that runs is the driver's INVALID_STATE. */
static bool s_restarted_b;
static int s_double;
static void line_start(sim_t *s, int b)
{
    if (s->bus[b].running) {
        s_double++;
        return; /* i2s_channel_preload_data / i2s_channel_enable refuse: the bus keeps running as it was */
    }
    fbus_start(&s->bus[b]);
    s->restarts[b]++;
}

static void op_restart_line(void *ctx, int b)
{
    sim_t *s = ctx;
    if (b == 0) {
        line_start(s, 1);
        s_restarted_b = true;
        line_start(s, 0);
    } else if (s_restarted_b) {
        s_restarted_b = false;
    } else {
        line_start(s, 1);
    }
}

static const hub_pause_ops_t s_line_ops = {.write = op_write, .stop = op_stop, .restart = op_restart_line,
                                           .wait = op_wait};

static void line_step(sim_t *s, hub_pause_t *p)
{
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        fbus_t *f = &s->bus[b];
        if (f->running) {
            f->freeq[f->nfree++] = f->play;
            f->play = (f->play + 1) % s_desc;
        }
    }
    hub_pause_write_block(p, HUB_PAUSE_BUSES, &s_line_ops, s);
    sim_record(s);
    s->step++;
}

/* The two requests (bus B, then bus A) fall on both sides of the audio task's look at bus 0: bus B's arrives before the
 * block of step 40, bus A's only for step 41. */
static void line_pause_a_block_apart(sim_t *s, hub_pause_t *p, bool linked)
{
    sim_init(s, p);
    hub_pause_link(p, linked);
    s_restarted_b = false;
    s_double = 0;
    while (s->step < 40) {
        line_step(s, p);
    }
    hub_pause_request(p, 1, 20);
    line_step(s, p);
    hub_pause_request(p, 0, 20);
    while (s->step < STEPS) {
        line_step(s, p);
    }
}

static void test_unlinked_line_buses_restart_b_twice(void)
{
    hub_pause_t p;
    sim_t s;
    line_pause_a_block_apart(&s, &p, false);
    TEST_ASSERT_EQUAL_INT(1, s_double); /* the bench's 'pause 2' INVALID_STATE */
    TEST_ASSERT_EQUAL_INT(NO_CLOCK, s.wire[0][60]);
    TEST_ASSERT_TRUE(s.wire[1][60] != NO_CLOCK); /* bus B came back alone a block before its master */
}

static void test_linked_line_buses_pause_as_one(void)
{
    hub_pause_t p;
    sim_t s;
    line_pause_a_block_apart(&s, &p, true);
    TEST_ASSERT_EQUAL_INT(0, s_double);
    TEST_ASSERT_EQUAL_INT(0, s.fails);
    for (int b = 0; b < HUB_PAUSE_BUSES; b++) {
        TEST_ASSERT_EQUAL_INT(1, s.stops[b]);
        TEST_ASSERT_EQUAL_INT(1, s.restarts[b]);
        TEST_ASSERT_EQUAL_INT(NO_CLOCK, s.wire[b][40]);
        TEST_ASSERT_EQUAL_INT(NO_CLOCK, s.wire[b][60]); /* bus A's request one block later: 20 blocks from then */
        TEST_ASSERT_EQUAL_INT(ZERO_BLK, s.wire[b][61]);
        for (int t = 61 + s_desc; t < STEPS; t++) {
            TEST_ASSERT_EQUAL_INT(t - LAG, s.wire[b][t]);
        }
    }
    /* the second request (bus A's, while stopped) only extended the one gap */
    TEST_ASSERT_EQUAL_UINT32(1, p.bus[0].extended);
    TEST_ASSERT_EQUAL_UINT32(1, p.bus[0].pauses);
    TEST_ASSERT_EQUAL_UINT32(0, p.bus[1].pauses);
    TEST_ASSERT_FALSE(p.bus[0].held);
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&p.bus[1].req));
}

/* A linked bus 1's request is bus 0's (a short recovery pause asked for bus B stops and starts both). */
static void test_linked_request_goes_to_bus_0(void)
{
    hub_pause_t p;
    hub_pause_init(&p);
    hub_pause_link(&p, true);
    hub_pause_request(&p, 1, 2);
    TEST_ASSERT_EQUAL_UINT32(2, atomic_load(&p.bus[0].req));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&p.bus[1].req));
    hub_pause_link(&p, false);
    hub_pause_request(&p, 1, 3);
    TEST_ASSERT_EQUAL_UINT32(3, atomic_load(&p.bus[1].req));
}

static void test_linked_line_buses_3_to_6(void);

void run_hub_pause_tests(void);

/* dma-cushion: the bus model's tests at one depth after the other (3 = the default build, then 4..6). */
static void bus_tests_at_every_depth(void (*test)(void))
{
    for (s_desc = 3; s_desc <= HUB_PAUSE_PRELOAD_MAX; s_desc++) {
        test();
    }
    s_desc = HUB_PAUSE_PRELOAD_BLOCKS;
}

static void test_no_request_is_untouched_3_to_6(void)
{
    bus_tests_at_every_depth(test_no_request_is_untouched);
}

static void test_pause_bus_a_3_to_6(void)
{
    bus_tests_at_every_depth(test_pause_bus_a);
}

static void test_pause_both_buses_3_to_6(void)
{
    bus_tests_at_every_depth(test_pause_both_buses);
}

static void test_receiver_aligned_after_the_pause_3_to_6(void)
{
    bus_tests_at_every_depth(test_receiver_aligned_after_the_pause);
}

void run_hub_pause_tests(void)
{
    RUN_TEST(test_blocks);
    RUN_TEST(test_no_request_is_untouched_3_to_6);
    RUN_TEST(test_pause_bus_a_3_to_6);
    RUN_TEST(test_pause_both_buses_3_to_6);
    RUN_TEST(test_receiver_aligned_after_the_pause_3_to_6);
    RUN_TEST(test_second_call_while_paused);
    RUN_TEST(test_calls_before_the_stop_take_the_longest);
    RUN_TEST(test_bad_calls_are_ignored);
    RUN_TEST(test_unlinked_line_buses_restart_b_twice);
    RUN_TEST(test_linked_line_buses_3_to_6);
    RUN_TEST(test_linked_request_goes_to_bus_0);
}

static void test_linked_line_buses_3_to_6(void)
{
    bus_tests_at_every_depth(test_linked_line_buses_pause_as_one);
}
