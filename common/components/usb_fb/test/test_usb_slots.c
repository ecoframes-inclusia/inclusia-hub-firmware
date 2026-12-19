/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for usb_slots.c: the packet slots of the laptop counted without the handler's jitter, and the
 * concealment they need. The packets come at (micro)frames phase + k x interval; each one's handler runs some
 * (micro)frames late; a lost packet has no handler. The whole input chain with these counts is in
 * fw-p4-hub/components/audio_hub/test/test_hub_sample_true.c.
 */
#include "usb_slots.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

#define MOD 16384u

typedef struct {
    usb_slots_t s;
    uint32_t sof;       /* the next packet's (micro)frame, the stream's first at sof0 */
    uint32_t interval;
    uint32_t last_h;    /* the last handler's (micro)frame (unwrapped), handlers never go back */
    bool any;
    uint32_t fills;     /* slots usb_slots_packet() asked for */
    uint32_t tick;      /* the tick's fills to pass in */
} sim_t;

static void sim_start(sim_t *m, uint32_t interval, uint32_t sof0)
{
    memset(m, 0, sizeof *m);
    m->interval = interval;
    m->sof = sof0;
    usb_slots_start(&m->s, interval, MOD, 8u * 8u / interval);
}

/* The next slot's packet: lost (no handler), or handled late (micro)frames after it came. */
static void sim_slot(sim_t *m, bool lost, uint32_t late)
{
    if (!lost) {
        uint32_t h = m->sof + late;
        if (m->any && h < m->last_h) {
            h = m->last_h; /* handled with the one before (caught up) */
        }
        m->last_h = h;
        m->any = true;
        m->fills += usb_slots_packet(&m->s, h % MOD, m->tick);
    }
    m->sof += m->interval;
}

static void sim_run(sim_t *m, uint32_t n, uint32_t late)
{
    for (uint32_t i = 0; i < n; i++) {
        sim_slot(m, false, late);
    }
}

static void test_on_time_never_fills(void)
{
    sim_t m;
    sim_start(&m, 2, 100);
    sim_run(&m, 40000, 0);
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    TEST_ASSERT_EQUAL_UINT32(0, m.s.missing);
    TEST_ASSERT_EQUAL_UINT32(0, m.s.rebases);
}

/* Handlers up to interval - 1 late (the kit's "host phase changes": a handler in the empty microframe after its
 * packet) keep their slot while most handlers are on time (the host's phase is the most frequent one). */
static void test_jitter_below_one_slot_is_no_loss(void)
{
    sim_t m;
    sim_start(&m, 2, 7);
    uint32_t lcg = 1;
    for (int i = 0; i < 40000; i++) {
        lcg = lcg * 1664525u + 1013904223u;
        sim_slot(&m, false, (lcg >> 20) % 4u == 0 ? 1u : 0u); /* a quarter late by one: far more than the kit */
    }
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    TEST_ASSERT_EQUAL_UINT32(0, m.s.missing);
    sim_start(&m, 8, 3);
    for (int i = 0; i < 20000; i++) {
        lcg = lcg * 1664525u + 1013904223u;
        const uint32_t r = (lcg >> 20) % 16u;
        sim_slot(&m, false, r < 11u ? 0u : 1u + r % 7u); /* 0..7 microframes, mostly on time */
    }
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
}

/* A slot without a packet, handlers on time: concealed once it is confirmed (two packets later). */
static void test_a_lost_packet_is_concealed_once(void)
{
    sim_t m;
    sim_start(&m, 2, 0);
    sim_run(&m, 100, 0);
    sim_slot(&m, true, 0);
    sim_run(&m, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(0, m.fills); /* not yet: one packet could be a late handler */
    sim_run(&m, 2, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.fills);
    sim_run(&m, 1000, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.fills);
    TEST_ASSERT_EQUAL_UINT32(1, m.s.missing);
    TEST_ASSERT_EQUAL_UINT32(0, m.s.ahead);
    /* a run of 5 */
    for (int i = 0; i < 5; i++) {
        sim_slot(&m, true, 0);
    }
    sim_run(&m, 10, 0);
    TEST_ASSERT_EQUAL_UINT32(6, m.fills);
}

/* The kit's loss (2026-10-09): a handler 2-3 microframes late re-arms the endpoint after the next packet came, so
 * that one is lost; the late handler stamps the lost packet's slot and the next is on time. Exactly one fill. A
 * late handler without a loss (the re-arm made it in time): none. */
static void test_late_handler_and_the_packet_it_cost(void)
{
    sim_t m;
    sim_start(&m, 2, 0);
    sim_run(&m, 50, 0);
    for (int k = 0; k < 200; k++) {
        sim_slot(&m, false, 2 + (uint32_t)k % 2u); /* late by 250 or 375 us */
        sim_slot(&m, true, 0);                       /* ... so this one is lost */
        sim_run(&m, 20, 0);
    }
    TEST_ASSERT_EQUAL_UINT32(200, m.fills);
    TEST_ASSERT_EQUAL_UINT32(200, m.s.missing);
    sim_start(&m, 2, 0);
    sim_run(&m, 50, 0);
    for (int k = 0; k < 200; k++) {
        sim_slot(&m, false, 2); /* late, but the next packet still came */
        sim_run(&m, 20, 0);
    }
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    /* a long stall of the interrupt: 1 ms late, the packets in between lost */
    sim_start(&m, 2, 0);
    sim_run(&m, 50, 0);
    sim_slot(&m, false, 8);
    for (int i = 0; i < 4; i++) {
        sim_slot(&m, true, 0);
    }
    sim_run(&m, 20, 0);
    TEST_ASSERT_EQUAL_UINT32(4, m.fills);
}

/* The tick filled the gap while it lasted (the interrupt was on time): nothing more; a tick fill whose packet
 * came after all is a credit the next loss uses up. */
static void test_tick_fills_count(void)
{
    sim_t m;
    sim_start(&m, 2, 0);
    sim_run(&m, 50, 0);
    sim_slot(&m, true, 0);
    sim_slot(&m, true, 0);
    m.tick += 2;
    sim_run(&m, 20, 0);
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    TEST_ASSERT_EQUAL_UINT32(2, m.s.missing);
    m.tick += 1; /* an extra fill */
    sim_run(&m, 20, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.s.ahead);
    sim_slot(&m, true, 0); /* covered by the credit */
    sim_run(&m, 20, 0);
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    TEST_ASSERT_EQUAL_UINT32(0, m.s.ahead);
    sim_slot(&m, true, 0);
    sim_run(&m, 20, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.fills);
}

/* More than max_fill at once: a pause, left to the FIFO and never filled later. */
static void test_a_pause_is_not_filled(void)
{
    sim_t m;
    sim_start(&m, 2, 0);
    sim_run(&m, 50, 0);
    for (int i = 0; i < 100; i++) {
        sim_slot(&m, true, 0);
    }
    sim_run(&m, 50, 0);
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    TEST_ASSERT_EQUAL_UINT32(100, m.s.paused);
    TEST_ASSERT_EQUAL_UINT32(1, m.s.pauses);
    sim_slot(&m, true, 0);
    sim_run(&m, 5, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.fills); /* after the pause, as before */
}

/* The first handler late by a slot: its packet counted a slot later; the next packets show it and the count is
 * rebased, never a fill. */
static void test_late_first_handler(void)
{
    sim_t m;
    sim_start(&m, 2, 0);
    sim_slot(&m, false, 3);
    sim_run(&m, 1000, 0);
    TEST_ASSERT_EQUAL_UINT32(0, m.fills);
    TEST_ASSERT_TRUE(m.s.rebases >= 1);
    sim_slot(&m, true, 0);
    sim_run(&m, 5, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.fills);
}

/* The host's phase follows its packets: odd microframes from the start, and a shift of the schedule later. */
static void test_host_phase(void)
{
    sim_t m;
    sim_start(&m, 2, 1);
    uint32_t lcg = 5;
    for (int i = 0; i < 4000; i++) {
        lcg = lcg * 1664525u + 1013904223u;
        sim_slot(&m, false, (lcg >> 20) % 10u == 0 ? 1u : 0u);
    }
    m.sof += 1; /* the laptop moves its packets by a microframe */
    for (int i = 0; i < 4000; i++) {
        lcg = lcg * 1664525u + 1013904223u;
        sim_slot(&m, false, (lcg >> 20) % 10u == 0 ? 1u : 0u);
    }
    TEST_ASSERT_TRUE(m.fills <= 1); /* the shift itself may look like one slot */
    const uint32_t before = m.fills;
    sim_slot(&m, true, 0);
    sim_run(&m, 5, 0);
    TEST_ASSERT_EQUAL_UINT32(before + 1, m.fills);
}

/* The SOF counter wraps every 2.048 s at High Speed: nothing changes. */
static void test_sof_wrap(void)
{
    sim_t m;
    sim_start(&m, 2, MOD - 40);
    for (int k = 0; k < 30; k++) {
        sim_run(&m, 3000, 0); /* 1.5 s */
        sim_slot(&m, true, 0);
    }
    sim_run(&m, 5, 0);
    TEST_ASSERT_EQUAL_UINT32(30, m.fills);
}

static void test_off_and_restart(void)
{
    usb_slots_t s;
    memset(&s, 0, sizeof s);
    TEST_ASSERT_EQUAL_UINT32(0, usb_slots_packet(&s, 5, 0));
    sim_t m;
    sim_start(&m, 2, 0);
    sim_run(&m, 10, 0);
    sim_slot(&m, true, 0);
    sim_run(&m, 5, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.fills);
    usb_slots_start(&m.s, 2, MOD, 32);
    TEST_ASSERT_EQUAL_UINT32(0, m.s.missing);
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)m.s.packets);
}

void run_usb_fb_tests(void);
void run_usb_fb_tests(void)
{
    RUN_TEST(test_on_time_never_fills);
    RUN_TEST(test_jitter_below_one_slot_is_no_loss);
    RUN_TEST(test_a_lost_packet_is_concealed_once);
    RUN_TEST(test_late_handler_and_the_packet_it_cost);
    RUN_TEST(test_tick_fills_count);
    RUN_TEST(test_a_pause_is_not_filled);
    RUN_TEST(test_late_first_handler);
    RUN_TEST(test_host_phase);
    RUN_TEST(test_sof_wrap);
    RUN_TEST(test_off_and_restart);
}
