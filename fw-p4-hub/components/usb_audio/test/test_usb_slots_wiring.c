/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of usb_audio.c's wiring of the gap fill (usb_rx_stats.c) and usb_slots (common/components/usb_fb,
 * p4-audio 2026-10-09), in the order its USB interrupt calls them: at a packet's handler usb_gap_packet(), then
 * usb_slots_packet() with the tick's fills so far, and the copies it asks for; at every feedback packet
 * usb_gap_tick() while no packet is pending. A microframe model of the OUT endpoint: TinyUSB arms it for one
 * packet, the controller turns it off when the packet came, and only the handler arms it again, so a packet that
 * comes while the handler is held (the interrupt 250 us or more late) is dropped (docs/research/
 * p4-audio-sample-true-2026-10-09.md). The FIFO must get exactly one slot of frames per slot of the laptop's
 * timeline: the laptop's own empty slots filled by the tick (as before), the dropped ones after the next packets,
 * nothing twice. The whole input chain with these counts: audio_hub/test/test_hub_sample_true.c.
 */
#include <stdio.h>
#include <string.h>

#include "unity.h"
#include "usb_rx_stats.h"
#include "usb_slots.h"

#define MOD 16384u

typedef struct {
    uint32_t interval;   /* microframes per packet: 2 (16-channel card), 8 (1 ms) */
    uint32_t slots;      /* the laptop's slots to run */
    uint32_t empty_ppm;  /* the laptop leaves a slot empty (a run of 1-4), per million slots */
    uint32_t stall_ppm;  /* the interrupt is held for stall_uf microframes, per million microframes */
    uint32_t stall_uf;
    uint32_t pause_at;   /* the laptop sends nothing for pause_len slots from this slot (0 = never) */
    uint32_t pause_len;
    bool slots_on;       /* usb_slots wired (else today's tick only) */
    uint32_t seed;
} wsim_t;

typedef struct {
    uint64_t frames;     /* into the FIFO: packets + copies */
    uint64_t timeline;   /* the laptop's slots from the first packet received to the last, in frames */
    uint32_t empty;      /* slots the laptop left empty */
    uint32_t dropped;    /* packets the endpoint dropped (not armed) */
    uint32_t tick_fills, slot_fills;
    usb_gap_fill_t g;
    usb_slots_t s;
} wres_t;

static uint32_t s_seed;

static uint32_t rnd(void)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return s_seed >> 8;
}

static bool chance_ppm(uint32_t ppm)
{
    return ppm && rnd() % 1000000u < ppm;
}

#define SLOT_FRAMES 12u /* the counts are in slots; any frame count per slot does */

static wres_t run_wiring(const wsim_t *m)
{
    wres_t r;
    memset(&r, 0, sizeof r);
    s_seed = m->seed;
    usb_gap_start(&r.g, 0, m->interval, MOD);
    if (m->slots_on) {
        usb_slots_start(&r.s, m->interval, MOD, 64u / m->interval);
    }
    bool armed = true, pending = false, any = false;
    uint32_t held_until = 0, empty_left = 0;
    uint32_t first_slot = 0, last_slot = 0, pending_slot = 0;
    const uint32_t ufs = m->slots * m->interval;
    for (uint32_t uf = 0; uf < ufs; uf++) {
        /* the laptop's packet of this slot (phase 1: odd microframes, as the kit's host often is) */
        if (uf % m->interval == 1u % m->interval) {
            const uint32_t slot = uf / m->interval;
            bool sent = true;
            if (m->pause_len && slot >= m->pause_at && slot < m->pause_at + m->pause_len) {
                sent = false;
            } else if (empty_left > 0) {
                empty_left--;
                sent = false;
            } else if (chance_ppm(m->empty_ppm)) {
                empty_left = rnd() % 4u; /* this one and up to 3 more */
                sent = false;
            }
            if (!sent) {
                r.empty++;
            } else if (armed) {
                armed = false; /* the controller turns the endpoint off after its one packet */
                pending = true;
                pending_slot = slot;
            } else {
                r.dropped++;
            }
        }
        /* the interrupt: held now and then (another interrupt, a critical section, a cache miss) */
        if (uf < held_until) {
            continue;
        }
        if (m->stall_uf && chance_ppm(m->stall_ppm)) {
            held_until = uf + m->stall_uf;
            continue;
        }
        const uint32_t sof = uf % MOD;
        if (pending) { /* tud_audio_rx_done_isr(): the packet is in the FIFO, the endpoint armed again */
            pending = false;
            armed = true;
            r.frames += SLOT_FRAMES;
            if (!any) {
                first_slot = pending_slot;
                any = true;
            }
            last_slot = pending_slot;
            usb_gap_packet(&r.g, sof);
            const uint32_t n = usb_slots_packet(&r.s, sof, r.g.fills);
            r.slot_fills += n;
            r.frames += (uint64_t)n * SLOT_FRAMES;
        }
        /* the feedback packet's completion: the tick, with nothing pending now */
        const uint32_t fill = usb_gap_tick(&r.g, sof, pending);
        r.tick_fills += fill;
        r.frames += (uint64_t)fill * SLOT_FRAMES;
    }
    r.timeline = any ? (uint64_t)(last_slot - first_slot + 1u) * SLOT_FRAMES : 0;
    return r;
}

static void report(const char *name, const wres_t *r)
{
    printf("  %s: %u empty + %u dropped slots; tick filled %u, usb_slots %u (missing %u, paused %u); FIFO %+lld frames "
           "against the timeline\n",
           name, (unsigned)r->empty, (unsigned)r->dropped, (unsigned)r->tick_fills, (unsigned)r->slot_fills,
           (unsigned)r->s.missing, (unsigned)r->s.paused, (long long)r->frames - (long long)r->timeline);
}

/* The 2026-10-09 kit: the interrupt held 250-375 us about 1500 times a second, the laptop's slots all sent. Today
 * every dropped packet is gone from the film (the tick never sees it); wired, each is concealed once. */
static void test_wiring_dropped_behind_a_late_handler(void)
{
    wsim_t m = {.interval = 2, .slots = 4000 * 60, .stall_ppm = 1500, .stall_uf = 2, .seed = 7};
    const wres_t today = run_wiring(&m);
    report("16ch kit, today", &today);
    TEST_ASSERT_TRUE(today.dropped > 100);
    TEST_ASSERT_EQUAL_UINT32(0, today.tick_fills);
    TEST_ASSERT_EQUAL_INT64((int64_t)today.timeline - (int64_t)today.dropped * SLOT_FRAMES, (int64_t)today.frames);

    m.slots_on = true;
    const wres_t r = run_wiring(&m);
    report("16ch kit, usb_slots wired", &r);
    TEST_ASSERT_EQUAL_UINT32(today.dropped, r.dropped);
    TEST_ASSERT_EQUAL_UINT32(0, r.tick_fills);
    TEST_ASSERT_EQUAL_UINT32(r.dropped, r.slot_fills);
    TEST_ASSERT_EQUAL_UINT32(r.dropped, r.s.missing);
    TEST_ASSERT_EQUAL_UINT64(r.timeline, r.frames);

    /* 375 us held: still one packet each */
    m.stall_uf = 3;
    const wres_t r3 = run_wiring(&m);
    TEST_ASSERT_TRUE(r3.dropped > 100);
    TEST_ASSERT_EQUAL_UINT32(r3.dropped, r3.slot_fills);
    TEST_ASSERT_EQUAL_UINT64(r3.timeline, r3.frames);
}

/* The laptop's own empty slots with the interrupt on time (bench round 3's "bad mode"): the tick fills them as
 * before and usb_slots adds nothing (no double fill). */
static void test_wiring_laptop_empty_slots_stay_the_ticks(void)
{
    wsim_t m = {.interval = 2, .slots = 4000 * 30, .empty_ppm = 20000, .slots_on = true, .seed = 11};
    const wres_t r = run_wiring(&m);
    report("16ch, laptop's empty slots", &r);
    TEST_ASSERT_TRUE(r.empty > 1000);
    TEST_ASSERT_EQUAL_UINT32(0, r.dropped);
    TEST_ASSERT_EQUAL_UINT32(r.empty, r.tick_fills);
    TEST_ASSERT_EQUAL_UINT32(0, r.slot_fills);
    TEST_ASSERT_EQUAL_UINT32(r.empty, r.s.missing);
    TEST_ASSERT_EQUAL_UINT32(0, r.g.extra);
    TEST_ASSERT_EQUAL_UINT64(r.timeline, r.frames);

    /* the same on the 8-channel card's 1 ms slots */
    m.interval = 8;
    m.slots = 1000 * 30;
    const wres_t r8 = run_wiring(&m);
    TEST_ASSERT_TRUE(r8.empty > 200);
    TEST_ASSERT_EQUAL_UINT32(r8.empty, r8.tick_fills);
    TEST_ASSERT_EQUAL_UINT32(0, r8.slot_fills);
    TEST_ASSERT_EQUAL_UINT64(r8.timeline, r8.frames);
}

/* Both at once, and the interrupt held for longer (up to 1 ms) on both cards: every slot of the timeline once. */
static void test_wiring_both_kinds_together(void)
{
    static const struct {
        uint32_t interval, stall_uf, stall_ppm;
    } cases[] = {{2, 2, 1500}, {2, 3, 800}, {2, 5, 300}, {2, 8, 100}, {8, 8, 300}, {8, 11, 200}, {8, 1, 20000}};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const wsim_t m = {.interval = cases[i].interval,
                          .slots = cases[i].interval == 2 ? 4000 * 60 : 1000 * 60,
                          .empty_ppm = 5000,
                          .stall_ppm = cases[i].stall_ppm,
                          .stall_uf = cases[i].stall_uf,
                          .slots_on = true,
                          .seed = 100 + i};
        const wres_t r = run_wiring(&m);
        char name[48];
        snprintf(name, sizeof name, "interval %u, held %u uf", (unsigned)m.interval, (unsigned)m.stall_uf);
        report(name, &r);
        TEST_ASSERT_TRUE(r.empty > 0);
        TEST_ASSERT_EQUAL_UINT32(0, r.s.paused);
        TEST_ASSERT_EQUAL_UINT32(r.empty + r.dropped, r.s.missing);
        TEST_ASSERT_EQUAL_UINT32(r.s.missing, r.tick_fills + r.slot_fills);
        TEST_ASSERT_EQUAL_UINT64(r.timeline, r.frames);
        if (m.stall_uf < m.interval) {
            TEST_ASSERT_EQUAL_UINT32(0, r.dropped); /* held less than a slot: the re-arm is in time */
        }
    }
}

/* A pause of 20 ms (the laptop stopped): the tick fills its 8 ms, usb_slots leaves the rest to the FIFO (paused)
 * and fills nothing later; usb_audio_rx_totals()' "lost" = missing - concealed = the paused slots. */
static void test_wiring_pause(void)
{
    const wsim_t m = {.interval = 2, .slots = 4000 * 2, .pause_at = 4000, .pause_len = 80, .slots_on = true, .seed = 3};
    const wres_t r = run_wiring(&m);
    report("16ch, a 20 ms pause", &r);
    TEST_ASSERT_EQUAL_UINT32(80, r.s.missing);
    TEST_ASSERT_EQUAL_UINT32(32, r.tick_fills);
    TEST_ASSERT_EQUAL_UINT32(0, r.slot_fills);
    TEST_ASSERT_EQUAL_UINT32(48, r.s.paused);
    TEST_ASSERT_EQUAL_UINT64(r.timeline - 48u * SLOT_FRAMES, r.frames);
}

/* The "USB in" line's tail. */
static void test_slots_format(void)
{
    usb_slots_t now, prev;
    memset(&now, 0, sizeof now);
    memset(&prev, 0, sizeof prev);
    now.missing = 40;
    now.filled = 25;
    now.paused = 9;
    prev.missing = 10;
    prev.filled = 5;
    prev.paused = 9;
    char buf[160];
    usb_slots_format(&now, &prev, true, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("; slots missing 30 (concealed after the next packets 20, left in pauses 0)", buf);
    usb_slots_format(&now, &prev, false, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("; slots missing 30 (counted only: gap fill off)", buf);
    char small[12];
    const int len = usb_slots_format(&now, &prev, true, small, sizeof small);
    TEST_ASSERT_TRUE(len > (int)sizeof small);
    TEST_ASSERT_EQUAL_UINT32(sizeof small - 1u, strlen(small));
}

void run_usb_slots_wiring_tests(void);
void run_usb_slots_wiring_tests(void)
{
    RUN_TEST(test_wiring_dropped_behind_a_late_handler);
    RUN_TEST(test_wiring_laptop_empty_slots_stay_the_ticks);
    RUN_TEST(test_wiring_both_kinds_together);
    RUN_TEST(test_wiring_pause);
    RUN_TEST(test_slots_format);
}
