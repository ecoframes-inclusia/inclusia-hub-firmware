/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host tests of hub_enc_feed: the encoder card's block slots between the audio task, the copier task and the link
 * task (claim, copier and audio-task copies, the 4 ms guard, torn blocks, slot reuse only after the copier, the report
 * window, the slot count and the backlog limit) and the ENC_LINK line's CLEAN (one report window, start-up counts
 * excluded). */
#include "hub_enc_feed.h"
#include "unity.h"

static hub_enc_feed_t s_f;
static unsigned s_slots = HUB_ENC_FEED_SLOTS; /* the ring tests run again with 8 and 16 */

static void init(void)
{
    hub_enc_feed_init(&s_f, s_slots, HUB_ENC_FEED_BACKLOG);
}

/* The audio task's tap call: next_block, claim, copy_due (copier) or the copy itself, publish; returns the slot or
 * -1. */
static int tap(hub_enc_feed_t *f, bool task, uint32_t now_us)
{
    hub_enc_feed_next_block(f);
    const int i = hub_enc_feed_claim(f);
    if (i < 0) {
        return -1;
    }
    if (task) {
        hub_enc_feed_copy_due(f, i, now_us);
    } else {
        hub_enc_feed_cpu_copied(f, i);
    }
    hub_enc_feed_publish(f);
    return i;
}

/* The copier: takes one slot at take_us and ends its copy at done_us; returns the slot or -1. */
static int copy(hub_enc_feed_t *f, uint32_t take_us, uint32_t done_us, bool *ready)
{
    const int i = hub_enc_feed_copy_take(f, take_us);
    if (i >= 0) {
        *ready = hub_enc_feed_copy_done(f, i, done_us);
    }
    return i;
}

static hub_enc_feed_state_t peek_state(hub_enc_feed_t *f, unsigned *backlog)
{
    hub_enc_feed_state_t st = HUB_ENC_FEED_FREE;
    TEST_ASSERT_TRUE(hub_enc_feed_peek(f, &st, backlog) >= 0);
    return st;
}

static void test_cpu_copies_in_order(void)
{
    init();
    unsigned backlog = 99;
    hub_enc_feed_state_t st;
    TEST_ASSERT_EQUAL_INT(-1, hub_enc_feed_peek(&s_f, &st, &backlog));
    TEST_ASSERT_EQUAL_UINT(0, backlog);
    for (unsigned k = 0; k < 40; k++) {
        TEST_ASSERT_EQUAL_INT((int)(k % s_f.n), tap(&s_f, false, 0));
        TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_READY, peek_state(&s_f, &backlog));
        TEST_ASSERT_EQUAL_UINT(1, backlog);
        hub_enc_feed_release(&s_f);
    }
    TEST_ASSERT_EQUAL_UINT32(40, atomic_load(&s_f.copies_cpu));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.full));
}

static void test_copier_in_time(void)
{
    init();
    unsigned backlog;
    bool ready = false;
    TEST_ASSERT_EQUAL_INT(-1, hub_enc_feed_copy_take(&s_f, 0)); /* nothing due */
    const int i = tap(&s_f, true, 1000);
    TEST_ASSERT_EQUAL_INT(0, i);
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_COPYING, peek_state(&s_f, &backlog)); /* the link task waits */
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_f.inflight[0]));
    TEST_ASSERT_EQUAL_INT(0, copy(&s_f, 1010, 1000 + 220, &ready));
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_EQUAL_INT(-1, hub_enc_feed_copy_take(&s_f, 1300)); /* caught up */
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_READY, peek_state(&s_f, &backlog));
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_f.inflight[0]));
    hub_enc_feed_release(&s_f);
    /* The next block's tap call finds nothing to tear. */
    TEST_ASSERT_EQUAL_INT(1, tap(&s_f, true, 6000));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.torn_next));
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.copies_task));
    TEST_ASSERT_EQUAL_UINT32(220, atomic_load(&s_f.copy_us_max));
}

/* The guard is 4 ms from the tap call: the bench's DMA copies (0.35 ms average, up to 2 ms) are all in time now. */
static void test_guard_is_4_ms(void)
{
    TEST_ASSERT_EQUAL_UINT32(4000, HUB_ENC_FEED_GUARD_US);
    init();
    unsigned backlog;
    bool ready = false;
    for (unsigned k = 0; k < 100; k++) { /* 2.032 ms, the bench's slowest copy: in time */
        const uint32_t t = 0xFFFFF000u + k * 5000u; /* the 32-bit time wraps on the way */
        tap(&s_f, true, t);
        TEST_ASSERT_TRUE(copy(&s_f, t + 1500, t + 2032, &ready) >= 0);
        TEST_ASSERT_TRUE(ready);
        TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_READY, peek_state(&s_f, &backlog));
        hub_enc_feed_release(&s_f);
    }
    TEST_ASSERT_EQUAL_UINT32(2032, atomic_load(&s_f.copy_us_max));
    /* Exactly the guard is still in time. */
    tap(&s_f, true, 50);
    TEST_ASSERT_TRUE(copy(&s_f, 60, 50 + HUB_ENC_FEED_GUARD_US, &ready) >= 0);
    TEST_ASSERT_TRUE(ready);
    hub_enc_feed_release(&s_f);
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.torn_guard) + atomic_load(&s_f.torn_next));
}

static void test_copy_over_guard_is_torn(void)
{
    init();
    unsigned backlog;
    bool ready = true;
    tap(&s_f, true, 0xFFFFFF00u); /* the 32-bit time wraps during the copy */
    TEST_ASSERT_TRUE(copy(&s_f, 0xFFFFFF10u, 0xFFFFFF00u + HUB_ENC_FEED_GUARD_US + 1u, &ready) >= 0);
    TEST_ASSERT_FALSE(ready);
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_TORN, peek_state(&s_f, &backlog));
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.torn_guard));
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_f.inflight[0]));
}

static void test_copier_too_late_to_start(void)
{
    init();
    unsigned backlog;
    const int i = tap(&s_f, true, 100);
    /* The copier wakes after the guard: the slot is torn, not copied, and free for reuse. */
    TEST_ASSERT_EQUAL_INT(-1, hub_enc_feed_copy_take(&s_f, 100 + HUB_ENC_FEED_GUARD_US + 1u));
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_TORN, peek_state(&s_f, &backlog));
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.torn_guard));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.copies_task));
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_f.inflight[i]));
}

static void test_next_block_tears_a_running_copy(void)
{
    init();
    unsigned backlog;
    bool ready = true;
    tap(&s_f, true, 0);
    const int i = hub_enc_feed_copy_take(&s_f, 10); /* the copier starts ... */
    TEST_ASSERT_EQUAL_INT(0, i);
    /* ... and the next tap call comes while it runs (inside the guard): its source is the next block's now. */
    const int j = tap(&s_f, true, 3000);
    TEST_ASSERT_EQUAL_INT(1, j);
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.torn_next));
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_TORN, peek_state(&s_f, &backlog));
    TEST_ASSERT_EQUAL_UINT(2, backlog);
    /* The copy ends: it finds the slot torn and changes nothing, but ends inflight. */
    ready = hub_enc_feed_copy_done(&s_f, i, 3100);
    TEST_ASSERT_FALSE(ready);
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_TORN, peek_state(&s_f, &backlog));
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_f.inflight[i]));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.torn_guard));
    hub_enc_feed_release(&s_f);
    TEST_ASSERT_EQUAL_INT(j, copy(&s_f, 3110, 3300, &ready));
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_READY, peek_state(&s_f, &backlog));
}

static void test_copier_passes_a_block_torn_before_it_ran(void)
{
    init();
    unsigned backlog;
    bool ready = false;
    tap(&s_f, true, 0);
    tap(&s_f, true, 5000); /* the copier never ran for the first: torn by the next tap call */
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.torn_next));
    /* It passes the torn one (inflight ends) and copies the second. */
    TEST_ASSERT_EQUAL_INT(1, copy(&s_f, 5010, 5200, &ready));
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_f.inflight[0]));
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_TORN, peek_state(&s_f, &backlog));
    hub_enc_feed_release(&s_f);
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_READY, peek_state(&s_f, &backlog));
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.copies_task));
}

static void test_ring_full_and_inflight_slot_not_reused(void)
{
    init();
    unsigned backlog;
    const unsigned n = s_f.n;
    for (unsigned k = 0; k < n; k++) {
        TEST_ASSERT_EQUAL_INT((int)k, tap(&s_f, true, k * 5000u));
    }
    /* Each tap call tore the copy before it (the copier never ran). */
    TEST_ASSERT_EQUAL_UINT32(n - 1u, atomic_load(&s_f.torn_next));
    TEST_ASSERT_EQUAL_INT(-1, tap(&s_f, true, n * 5000u)); /* all published; this call tore the last slot too */
    TEST_ASSERT_EQUAL_UINT32(1, atomic_load(&s_f.full));
    TEST_ASSERT_EQUAL_UINT32(n, atomic_load(&s_f.torn_next));
    /* The link task skips slot 0 (torn); the copier has not passed it yet: it is not claimed again. */
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_TORN, peek_state(&s_f, &backlog));
    hub_enc_feed_release(&s_f);
    TEST_ASSERT_EQUAL_INT(-1, tap(&s_f, true, n * 5000u + 5000u));
    TEST_ASSERT_EQUAL_UINT32(2, atomic_load(&s_f.full));
    /* The copier runs: passes every slot (all torn), copies nothing. */
    TEST_ASSERT_EQUAL_INT(-1, hub_enc_feed_copy_take(&s_f, n * 5000u + 5100u));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.torn_guard) + atomic_load(&s_f.copies_task));
    TEST_ASSERT_EQUAL_INT(0, tap(&s_f, false, n * 5000u + 10000u));
    TEST_ASSERT_EQUAL_UINT(n, (unsigned)(atomic_load(&s_f.w) - atomic_load(&s_f.r)));
}

static void test_backlog_skip_of_a_copying_slot(void)
{
    init();
    unsigned backlog;
    tap(&s_f, true, 0);
    const int i = hub_enc_feed_copy_take(&s_f, 10);
    TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_COPYING, peek_state(&s_f, &backlog));
    hub_enc_feed_release(&s_f); /* skipped while the copier runs */
    /* Its slot comes round again only after the copier: n - 1 more blocks use slots 1 .. n - 1, the next waits for
     * slot 0. */
    for (unsigned k = 1; k < s_f.n; k++) {
        TEST_ASSERT_EQUAL_INT((int)k, tap(&s_f, false, 100 + k));
    }
    TEST_ASSERT_EQUAL_INT(-1, tap(&s_f, false, 200));
    TEST_ASSERT_FALSE(hub_enc_feed_copy_done(&s_f, i, 300)); /* the CAS fails on FREE */
    TEST_ASSERT_EQUAL_UINT(HUB_ENC_FEED_FREE, atomic_load(&s_f.state[i]));
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_f.inflight[i]));
    TEST_ASSERT_EQUAL_UINT32(0, atomic_load(&s_f.torn_next) + atomic_load(&s_f.torn_guard));
}

static void test_report_window(void)
{
    init();
    hub_enc_feed_totals_t prev = {0};
    hub_enc_feed_window_t w;
    bool ready;
    hub_enc_feed_window(&s_f, &prev, &w);
    TEST_ASSERT_EQUAL_UINT32(0, w.blocks);
    TEST_ASSERT_EQUAL_UINT32(0, w.cb_avg_cycles);
    for (unsigned k = 0; k < 2000; k++) {
        hub_enc_feed_cb_time(&s_f, k == 7 ? 360000u : 3600u); /* 10 us, one block 1 ms at 360 MHz */
        tap(&s_f, true, k * 5000u);
        copy(&s_f, k * 5000u + 5u, k * 5000u + (k == 9 ? 300u : 100u), &ready);
        hub_enc_feed_release(&s_f);
    }
    hub_enc_feed_window(&s_f, &prev, &w);
    TEST_ASSERT_EQUAL_UINT32(2000, w.blocks);
    TEST_ASSERT_EQUAL_UINT32(3778, w.cb_avg_cycles); /* (1999 x 3600 + 360000) / 2000, sums / 16 */
    TEST_ASSERT_EQUAL_UINT32(360000, w.cb_max_cycles);
    TEST_ASSERT_EQUAL_UINT32(2000, w.copies_task);
    TEST_ASSERT_EQUAL_UINT32(100, w.copy_avg_us);
    TEST_ASSERT_EQUAL_UINT32(300, w.copy_max_us);
    TEST_ASSERT_EQUAL_UINT32(0, w.torn_next + w.torn_guard + w.full + w.copies_cpu);
    /* The next window holds only what came after, and the slowest values were reset. */
    hub_enc_feed_cb_time(&s_f, 1600u);
    hub_enc_feed_window(&s_f, &prev, &w);
    TEST_ASSERT_EQUAL_UINT32(1, w.blocks);
    TEST_ASSERT_EQUAL_UINT32(1600, w.cb_avg_cycles);
    TEST_ASSERT_EQUAL_UINT32(1600, w.cb_max_cycles);
    TEST_ASSERT_EQUAL_UINT32(0, w.copies_task);
    TEST_ASSERT_EQUAL_UINT32(0, w.copy_max_us);
}

static void test_report_window_counters_wrap(void)
{
    init();
    atomic_store(&s_f.cb_n, 0xFFFFFFF0u);
    atomic_store(&s_f.cb_sum16, 0xFFFFFF00u);
    hub_enc_feed_totals_t prev = {0};
    hub_enc_feed_window_t w;
    hub_enc_feed_window(&s_f, &prev, &w);
    for (unsigned k = 0; k < 32; k++) {
        hub_enc_feed_cb_time(&s_f, 32000u);
    }
    hub_enc_feed_window(&s_f, &prev, &w);
    TEST_ASSERT_EQUAL_UINT32(32, w.blocks);
    TEST_ASSERT_EQUAL_UINT32(32000, w.cb_avg_cycles);
}

/* ---- CLEAN ---------------------------------------------------------------------------------------------------- */

static bool report(hub_enc_clean_t *c, bool up, uint16_t boot, uint32_t hub, uint32_t rx_bad, uint32_t dropped,
                   uint32_t *window)
{
    const hub_enc_health_t h = {.up = up, .boot_id = boot, .hub_errors = hub, .b_rx_bad = rx_bad, .b_dropped = dropped};
    bool clean = true;
    *window = hub_enc_clean_window(c, &h, &clean);
    return clean;
}

/* The bench's hub reset (2026-10-26): start-up counts on the hub (backlog, overflow) and the encoder's rx_bad 6 of
 * earlier sessions stay in errors= but CLEAN shows from the second window with the link up. */
static void test_clean_after_a_hub_reset(void)
{
    hub_enc_clean_t c = {0};
    uint32_t n;
    TEST_ASSERT_FALSE(report(&c, false, 0, 3, 0, 0, &n)); /* first report: link not up yet, overflow 3 at boot */
    TEST_ASSERT_EQUAL_UINT32(0, n);
    TEST_ASSERT_FALSE(report(&c, true, 0x1a2b, 3, 6, 0, &n)); /* it came up in this window: not a whole window */
    TEST_ASSERT_EQUAL_UINT32(0, n); /* the encoder's 6 are from before: its first reply is the baseline */
    for (int k = 0; k < 5; k++) {
        TEST_ASSERT_TRUE(report(&c, true, 0x1a2b, 3, 6, 0, &n));
        TEST_ASSERT_EQUAL_UINT32(0, n);
    }
}

static void test_clean_window_errors(void)
{
    hub_enc_clean_t c = {0};
    uint32_t n;
    report(&c, true, 7, 0, 0, 0, &n);
    TEST_ASSERT_TRUE(report(&c, true, 7, 0, 0, 0, &n));
    TEST_ASSERT_FALSE(report(&c, true, 7, 1, 0, 0, &n)); /* a torn block (torn_skip) */
    TEST_ASSERT_EQUAL_UINT32(1, n);
    TEST_ASSERT_TRUE(report(&c, true, 7, 1, 0, 0, &n)); /* the count stays, the next window is clean */
    TEST_ASSERT_FALSE(report(&c, true, 7, 1, 2, 0, &n)); /* the encoder's rx_bad */
    TEST_ASSERT_EQUAL_UINT32(2, n);
    TEST_ASSERT_FALSE(report(&c, true, 7, 1, 2, 1, &n)); /* the encoder dropped a frame */
    TEST_ASSERT_EQUAL_UINT32(1, n);
    TEST_ASSERT_FALSE(report(&c, false, 7, 1, 2, 1, &n)); /* down */
    TEST_ASSERT_FALSE(report(&c, true, 7, 1, 2, 1, &n)); /* up again: not a whole window */
    TEST_ASSERT_TRUE(report(&c, true, 7, 1, 2, 1, &n));
}

static void test_clean_encoder_restart(void)
{
    hub_enc_clean_t c = {0};
    uint32_t n;
    report(&c, true, 7, 0, 9, 0, &n);
    TEST_ASSERT_TRUE(report(&c, true, 7, 0, 9, 0, &n));
    /* A new encoder boot (counters from 0): not clean in that window, its own counts are new. */
    TEST_ASSERT_FALSE(report(&c, true, 8, 0, 1, 0, &n));
    TEST_ASSERT_EQUAL_UINT32(1, n);
    TEST_ASSERT_TRUE(report(&c, true, 8, 0, 1, 0, &n));
    /* The hub's counters wrap: still a difference. */
    hub_enc_clean_t d = {0};
    report(&d, true, 8, 0xFFFFFFFFu, 0, 0, &n);
    TEST_ASSERT_FALSE(report(&d, true, 8, 1, 0, 0, &n));
    TEST_ASSERT_EQUAL_UINT32(2, n);
}

/* ---- the slot count and the backlog limit (2026-10-28) ------------------------------------------------------- */

/* Without Kconfig (and in every build that does not set them): 4 slots, more than 2 behind = skip, as before. */
static void test_defaults_unchanged(void)
{
    TEST_ASSERT_EQUAL_UINT(4, HUB_ENC_FEED_SLOTS);
    TEST_ASSERT_EQUAL_UINT(2, HUB_ENC_FEED_BACKLOG);
    TEST_ASSERT_EQUAL_UINT(2, HUB_ENC_FEED_BACKLOG_DEFAULT);
    hub_enc_feed_init(&s_f, HUB_ENC_FEED_SLOTS, HUB_ENC_FEED_BACKLOG);
    TEST_ASSERT_EQUAL_UINT(4, s_f.n);
    TEST_ASSERT_EQUAL_UINT(2, s_f.backlog);
    TEST_ASSERT_FALSE(hub_enc_feed_backlog_skip(&s_f, 0));
    TEST_ASSERT_FALSE(hub_enc_feed_backlog_skip(&s_f, 2));
    TEST_ASSERT_TRUE(hub_enc_feed_backlog_skip(&s_f, 3));
    TEST_ASSERT_TRUE(hub_enc_feed_backlog_skip(&s_f, 4));
}

static void test_slots_and_limit_checked(void)
{
    hub_enc_feed_init(&s_f, 8, 5);
    TEST_ASSERT_EQUAL_UINT(8, s_f.n);
    TEST_ASSERT_EQUAL_UINT(5, s_f.backlog);
    TEST_ASSERT_FALSE(hub_enc_feed_backlog_skip(&s_f, 5));
    TEST_ASSERT_TRUE(hub_enc_feed_backlog_skip(&s_f, 6));
    hub_enc_feed_init(&s_f, 16, 14);
    TEST_ASSERT_EQUAL_UINT(16, s_f.n);
    TEST_ASSERT_EQUAL_UINT(14, s_f.backlog);
    /* Not a power of two, too few or too many: the default count; the limit at most slots - 2 and at least 2. */
    hub_enc_feed_init(&s_f, 6, 5);
    TEST_ASSERT_EQUAL_UINT(HUB_ENC_FEED_SLOTS, s_f.n);
    TEST_ASSERT_EQUAL_UINT(2, s_f.backlog);
    hub_enc_feed_init(&s_f, 2, 2);
    TEST_ASSERT_EQUAL_UINT(HUB_ENC_FEED_SLOTS, s_f.n);
    hub_enc_feed_init(&s_f, 32, 2);
    TEST_ASSERT_EQUAL_UINT(HUB_ENC_FEED_SLOTS, s_f.n);
    hub_enc_feed_init(&s_f, 8, 7);
    TEST_ASSERT_EQUAL_UINT(6, s_f.backlog);
    hub_enc_feed_init(&s_f, 8, 0);
    TEST_ASSERT_EQUAL_UINT(2, s_f.backlog);
}

/* The ring tests with 8 and 16 slots. */
static void test_ring_with_more_slots(void)
{
    static const unsigned counts[] = {8, 16};
    for (unsigned k = 0; k < 2; k++) {
        s_slots = counts[k];
        test_cpu_copies_in_order();
        test_ring_full_and_inflight_slot_not_reused();
        test_backlog_skip_of_a_copying_slot();
        test_report_window();
        TEST_ASSERT_EQUAL_UINT(counts[k], s_f.n);
    }
    s_slots = HUB_ENC_FEED_SLOTS;
}

/* The link task as in hub_enc_card.c link_task (audio-task copies: every block READY at its tap call), in 100 us
 * steps: each block clocked takes xfer_us, a skipped one none. late_max_us: the longest from a tap call to the end of
 * that block's transaction. */
typedef struct {
    unsigned sent, skipped, full, backlog_max, late; /* late: sent with more than 2 published */
    uint32_t late_max_us;
} sim_t;

static sim_t simulate(unsigned slots, unsigned limit, const uint32_t *taps, unsigned n_taps, uint32_t xfer_us)
{
    hub_enc_feed_init(&s_f, slots, limit);
    uint32_t tap_t[64] = {0};
    sim_t r = {0};
    unsigned next = 0;
    bool busy = false;
    uint32_t busy_end = 0, busy_tap = 0;
    for (uint32_t t = 0; next < n_taps || busy || atomic_load(&s_f.w) != atomic_load(&s_f.r); t += 100u) {
        TEST_ASSERT_TRUE(t < 10000000u);
        if (busy && t >= busy_end) {
            hub_enc_feed_release(&s_f);
            busy = false;
            r.sent++;
            r.late_max_us = busy_end - busy_tap > r.late_max_us ? busy_end - busy_tap : r.late_max_us;
        }
        while (next < n_taps && taps[next] <= t) {
            const unsigned w = atomic_load(&s_f.w);
            if (tap(&s_f, false, t) >= 0) {
                tap_t[w % 64u] = t;
            } else {
                r.full++;
            }
            next++;
        }
        while (!busy) {
            hub_enc_feed_state_t st;
            unsigned backlog;
            if (hub_enc_feed_peek(&s_f, &st, &backlog) < 0) {
                break;
            }
            TEST_ASSERT_EQUAL_INT(HUB_ENC_FEED_READY, st);
            r.backlog_max = backlog > r.backlog_max ? backlog : r.backlog_max;
            if (hub_enc_feed_backlog_skip(&s_f, backlog)) {
                hub_enc_feed_release(&s_f);
                r.skipped++;
                continue;
            }
            if (backlog > HUB_ENC_FEED_BACKLOG_DEFAULT) {
                r.late++;
            }
            busy = true;
            busy_end = t + xfer_us;
            busy_tap = tap_t[atomic_load(&s_f.r) % 64u];
        }
    }
    return r;
}

/* The bench of 2026-10-28 (DMA cushion 5 blocks): the audio task lags 20 ms and then hands over six blocks 1.4 ms
 * apart; a transaction takes 3.9 ms (xfer_us avg 3726 + the settle and the copy into the DMA buffer), so the link
 * gains only 1.1 ms a block while it catches up. With 4 slots and the limit 2 blocks are lost (one click on every
 * phone); with 8 slots and the limit 5 every block is sent, the latest SIM_LATE_MAX_US after its tap call (3.9 ms
 * while the link keeps up). */
#define SIM_LATE_MAX_US 17300u
static void test_catch_up_burst_sent_late(void)
{
    uint32_t taps[60];
    unsigned n = 0;
    for (unsigned k = 0; k < 10; k++) {
        taps[n++] = k * 5000u;
    }
    for (unsigned k = 0; k < 6; k++) { /* blocks 10-15, due at 50-75 ms: from 70 ms, 1.4 ms apart */
        taps[n++] = 70000u + k * 1400u;
    }
    for (unsigned k = 16; k < 50; k++) {
        taps[n++] = k * 5000u;
    }
    const sim_t old = simulate(4, 2, taps, n, 3900u);
    TEST_ASSERT_TRUE(old.skipped > 0);
    TEST_ASSERT_EQUAL_UINT(n, old.sent + old.skipped + old.full);
    const sim_t neu = simulate(8, 5, taps, n, 3900u);
    TEST_ASSERT_EQUAL_UINT(0, neu.skipped);
    TEST_ASSERT_EQUAL_UINT(0, neu.full);
    TEST_ASSERT_EQUAL_UINT(n, neu.sent);
    TEST_ASSERT_TRUE(neu.late > 0);
    TEST_ASSERT_EQUAL_UINT(4, neu.backlog_max);
    TEST_ASSERT_EQUAL_UINT32(SIM_LATE_MAX_US, neu.late_max_us);
    /* The steady case: one block every 5 ms is sent 3.9 ms after its tap call whatever the limit. */
    for (unsigned k = 0; k < 50; k++) {
        taps[k] = k * 5000u;
    }
    const sim_t steady = simulate(8, 5, taps, 50, 3900u);
    TEST_ASSERT_EQUAL_UINT(50, steady.sent);
    TEST_ASSERT_EQUAL_UINT(0, steady.late + steady.skipped + steady.full);
    TEST_ASSERT_EQUAL_UINT32(3900, steady.late_max_us);
}

/* The DMA cushion's whole lag at once (5 blocks in one go): the limit 5 sends all of them, 4 skips one; the last of
 * them is sent 5 transactions after its tap call. More than the slots at once is full (the newest is lost). */
static void test_burst_of_five_at_once(void)
{
    uint32_t taps[40];
    unsigned n = 0;
    for (unsigned k = 0; k < 5; k++) {
        taps[n++] = 20000u;
    }
    for (unsigned k = 5; k < 40; k++) {
        taps[n++] = k * 5000u;
    }
    const sim_t five = simulate(8, 5, taps, n, 3900u);
    TEST_ASSERT_EQUAL_UINT(0, five.skipped + five.full);
    TEST_ASSERT_EQUAL_UINT(5, five.backlog_max);
    TEST_ASSERT_EQUAL_UINT32(5u * 3900u, five.late_max_us);
    const sim_t four = simulate(8, 4, taps, n, 3900u);
    TEST_ASSERT_EQUAL_UINT(1, four.skipped);
    TEST_ASSERT_EQUAL_UINT(0, four.full);
    const sim_t old = simulate(4, 2, taps, n, 3900u);
    TEST_ASSERT_EQUAL_UINT(n, old.sent + old.skipped + old.full);
    TEST_ASSERT_EQUAL_UINT(1, old.full);
    TEST_ASSERT_EQUAL_UINT(2, old.skipped);
    for (unsigned k = 0; k < 9; k++) {
        taps[k] = 20000u;
    }
    const sim_t nine = simulate(8, 5, taps, n, 3900u);
    TEST_ASSERT_EQUAL_UINT(1, nine.full); /* 8 published, the 9th has no slot */
    TEST_ASSERT_EQUAL_UINT(3, nine.skipped);
}

/* ---- the link task's events (2026-10-30: the link task never logs, the reporter prints them) ---- */

static hub_enc_event_t ev(bool up, uint16_t boot, uint8_t state, int64_t t_us)
{
    return (hub_enc_event_t){.up = up, .boot_id = boot, .state = state, .t_us = t_us};
}

static void test_events_in_order(void)
{
    hub_enc_events_t q;
    hub_enc_events_init(&q);
    hub_enc_event_t out;
    TEST_ASSERT_FALSE(hub_enc_events_take(&q, &out));
    const hub_enc_event_t a = ev(false, 0, 0, 1000), b = ev(true, 0x7c8d, 1, 4648000), c = ev(false, 0x7c8d, 1, 9000000000LL);
    TEST_ASSERT_TRUE(hub_enc_events_put(&q, &a));
    TEST_ASSERT_TRUE(hub_enc_events_put(&q, &b));
    TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_FALSE(out.up);
    TEST_ASSERT_EQUAL_INT64(1000, out.t_us);
    TEST_ASSERT_TRUE(hub_enc_events_put(&q, &c));
    TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_TRUE(out.up);
    TEST_ASSERT_EQUAL_HEX16(0x7c8d, out.boot_id);
    TEST_ASSERT_EQUAL_UINT8(1, out.state);
    TEST_ASSERT_EQUAL_INT64(4648000, out.t_us);
    TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_FALSE(out.up);
    TEST_ASSERT_EQUAL_INT64(9000000000LL, out.t_us);
    TEST_ASSERT_FALSE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_EQUAL_UINT32(0, hub_enc_events_lost(&q));
}

/* A full queue keeps the oldest events and counts the new ones as lost (the reporter says how many); it takes events
 * again as soon as the reporter has taken one. */
static void test_events_full_counts_lost(void)
{
    hub_enc_events_t q;
    hub_enc_events_init(&q);
    for (unsigned k = 0; k < HUB_ENC_EVENTS + 2u; k++) {
        const hub_enc_event_t e = ev((k & 1u) != 0, (uint16_t)k, 1, (int64_t)k);
        TEST_ASSERT_EQUAL(k < HUB_ENC_EVENTS, hub_enc_events_put(&q, &e));
    }
    TEST_ASSERT_EQUAL_UINT32(2, hub_enc_events_lost(&q));
    TEST_ASSERT_EQUAL_UINT32(0, hub_enc_events_lost(&q));
    hub_enc_event_t out;
    TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_EQUAL_UINT16(0, out.boot_id);
    const hub_enc_event_t late = ev(true, 0xbeef, 2, 77);
    TEST_ASSERT_TRUE(hub_enc_events_put(&q, &late));
    for (unsigned k = 1; k < HUB_ENC_EVENTS; k++) {
        TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
        TEST_ASSERT_EQUAL_UINT16(k, out.boot_id);
    }
    TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_EQUAL_HEX16(0xbeef, out.boot_id);
    TEST_ASSERT_FALSE(hub_enc_events_take(&q, &out));
}

/* The counters wrap at 2^32 (a power-of-two queue): order and the full test hold across the wrap. */
static void test_events_counters_wrap(void)
{
    hub_enc_events_t q;
    hub_enc_events_init(&q);
    atomic_store(&q.w, UINT32_MAX - 2u);
    atomic_store(&q.r, UINT32_MAX - 2u);
    for (unsigned k = 0; k < HUB_ENC_EVENTS; k++) {
        const hub_enc_event_t e = ev(true, (uint16_t)(100u + k), 1, 0);
        TEST_ASSERT_TRUE(hub_enc_events_put(&q, &e));
    }
    const hub_enc_event_t one_more = ev(false, 1, 1, 0);
    TEST_ASSERT_FALSE(hub_enc_events_put(&q, &one_more));
    hub_enc_event_t out;
    for (unsigned k = 0; k < HUB_ENC_EVENTS; k++) {
        TEST_ASSERT_TRUE(hub_enc_events_take(&q, &out));
        TEST_ASSERT_EQUAL_UINT16(100u + k, out.boot_id);
    }
    TEST_ASSERT_FALSE(hub_enc_events_take(&q, &out));
    TEST_ASSERT_EQUAL_UINT32(1, hub_enc_events_lost(&q));
}

void run_hub_enc_stereo_tests(void); /* test_hub_enc_stereo.c */

void run_hub_enc_tests(void)
{
    RUN_TEST(test_cpu_copies_in_order);
    RUN_TEST(test_copier_in_time);
    RUN_TEST(test_guard_is_4_ms);
    RUN_TEST(test_copy_over_guard_is_torn);
    RUN_TEST(test_copier_too_late_to_start);
    RUN_TEST(test_next_block_tears_a_running_copy);
    RUN_TEST(test_copier_passes_a_block_torn_before_it_ran);
    RUN_TEST(test_ring_full_and_inflight_slot_not_reused);
    RUN_TEST(test_backlog_skip_of_a_copying_slot);
    RUN_TEST(test_report_window);
    RUN_TEST(test_report_window_counters_wrap);
    RUN_TEST(test_clean_after_a_hub_reset);
    RUN_TEST(test_clean_window_errors);
    RUN_TEST(test_clean_encoder_restart);
    RUN_TEST(test_defaults_unchanged);
    RUN_TEST(test_slots_and_limit_checked);
    RUN_TEST(test_ring_with_more_slots);
    RUN_TEST(test_catch_up_burst_sent_late);
    RUN_TEST(test_burst_of_five_at_once);
    RUN_TEST(test_events_in_order);
    RUN_TEST(test_events_full_counts_lost);
    RUN_TEST(test_events_counters_wrap);
    run_hub_enc_stereo_tests();
}
