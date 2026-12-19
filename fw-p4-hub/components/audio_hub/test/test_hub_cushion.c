/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for the USB input cushion (2026-10-02 night, bench round 3, docs/runbooks/p4-audio-usb-input.md
 * section 8): the feedback controller and its boost (hub_fb.c), the catch-up trim and its splice
 * (hub_input.c), the input part of the presentation latencies (hub_delay.c), and a model of the laptop's
 * "bad mode" that follows every frame's place in the film, so the tests measure the sound's offset to the
 * picture itself, not a FIFO level.
 *
 * The model: the 8-channel card with one packet per 1 ms (48 frames), 5 ms blocks (audio_hub.c's order:
 * read at the block's start, then 5 slots arrive while the I2S write blocks, then the level is taken).
 * The laptop's bad mode (p4-usb's histogram of r3A, 2026-10-02): 5-14 % of the slots empty, runs of 1-6
 * slots, NEVER sent later. p4-usb's concealment (variant usbconceal) writes a copy of the last 1 ms into
 * the FIFO about 1.4 ms after an empty slot: in the model 2 slots later, carrying the empty slot's place
 * in the film (the laptop skipped that 1 ms of the film too). A late USB interrupt (handler gap up to
 * 7.1 ms in r3A) delays every arrival by that much and then delivers them at once.
 *
 * The offset: the film's frames the laptop has produced minus the place after the last frame the buses
 * played. A dry FIFO holds the place while the film goes on (the sound falls behind), a trim jumps it.
 */
#include "hub_delay.h"
#include "hub_fb.h"
#include "hub_input.h"
#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define FB      16u     /* 8 channels x 16 bit */
#define BLOCK   240u
#define RATE    48000u
#define SLOT    48u     /* frames per 1 ms packet */
#define TUSB_CAP (32u * SLOT) /* TinyUSB's FIFO: 32 ms */

/* ---- hub_fb ---- */

/* The controller written out (hub_fb.h, 2026-10-09): a 250 ms average of the error, P 0.2 Hz per frame within a
 * block of the target and 0.5 beyond it, I (damping 0.7) only within 2.5 ms of the target, both within +-240 Hz. (The one before, P 0.5 on a
 * 100 ms average and I 0.4 Hz per frame per second, is test_hub_sample_true.c's old_fb_update().) */
typedef struct {
    float err_filt, integ;
} ref_fb_t;

static float ref_fb_update(ref_fb_t *o, uint32_t level, uint32_t target)
{
    float err = (float)target - (float)level;
    o->err_filt += 0.02f * (err - o->err_filt);
    const float e = o->err_filt;
    const float p = e > 240.0f ? 48.0f + 0.5f * (e - 240.0f) : e < -240.0f ? -48.0f + 0.5f * (e + 240.0f) : 0.2f * e;
    const float step = 0.0001f * e;
    if (e <= 120.0f && e >= -120.0f && !(step > 0 && p + o->integ >= 240.0f) && !(step < 0 && p + o->integ <= -240.0f)) {
        o->integ += step;
    }
    if (o->integ > 240.0f) {
        o->integ = 240.0f;
    } else if (o->integ < -240.0f) {
        o->integ = -240.0f;
    }
    float adj = p + o->integ;
    if (adj > 240.0f) {
        adj = 240.0f;
    } else if (adj < -240.0f) {
        adj = -240.0f;
    }
    return adj;
}

static void test_fb_without_boost_follows_its_formula(void)
{
    hub_fb_t fb;
    hub_fb_init(&fb, 0);
    ref_fb_t o = {0};
    uint32_t lcg = 7;
    for (int i = 0; i < 20000; i++) {
        lcg = lcg * 1664525u + 1013904223u;
        uint32_t level = (lcg >> 8) % 1600u; /* 0..33 ms */
        float a = hub_fb_update(&fb, level, 384);
        float b = ref_fb_update(&o, level, 384);
        TEST_ASSERT_FLOAT_WITHIN(0.001f, b, a);
    }
}

static void test_fb_boost_only_below_the_target(void)
{
    hub_fb_t fb;
    hub_fb_init(&fb, 900);
    /* 40 ms below a 16 ms target: the P part asks 0.5 Hz per frame, up to the boost */
    float adj = 0;
    for (int i = 0; i < 20000; i++) {
        adj = hub_fb_update(&fb, 0, 768);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 312.0f, adj); /* 0.2 x 240 + 0.5 x 528; no integrator so far off */
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 0.0f, fb.integ);
    hub_fb_init(&fb, 900);
    for (int i = 0; i < 400; i++) {
        adj = hub_fb_update(&fb, 0, 2000); /* far below: the boost is the ceiling */
    }
    TEST_ASSERT_EQUAL_FLOAT(900.0f, adj);
    /* above the target: still -240 at most */
    hub_fb_init(&fb, 900);
    for (int i = 0; i < 400; i++) {
        adj = hub_fb_update(&fb, 3000, 768);
    }
    TEST_ASSERT_EQUAL_FLOAT(-240.0f, adj);
    /* back at the target after a boost: the boost ends with the error */
    hub_fb_init(&fb, 900);
    for (int i = 0; i < 400; i++) {
        hub_fb_update(&fb, 0, 2000);
    }
    for (int i = 0; i < 400; i++) {
        adj = hub_fb_update(&fb, 2000, 2000);
    }
    TEST_ASSERT_TRUE(adj <= 240.0f);
}

static void test_fb_boost_at_or_below_the_limit_changes_nothing(void)
{
    hub_fb_t fb;
    hub_fb_init(&fb, 240);
    float adj = 0;
    for (int i = 0; i < 400; i++) {
        adj = hub_fb_update(&fb, 0, 2000);
    }
    TEST_ASSERT_EQUAL_FLOAT(240.0f, adj);
}

/* ---- hub_delay: the cushion comes out of T's budget ---- */

static void test_input_part_follows_the_target(void)
{
    TEST_ASSERT_EQUAL_UINT32(HUB_DELAY_INPUT_EST_US, hub_delay_input_us(8, BLOCK, RATE));
    TEST_ASSERT_EQUAL_UINT32(21000u, hub_delay_input_us(16, BLOCK, RATE));
    TEST_ASSERT_EQUAL_UINT32(125500u, hub_delay_est_with_input(125500u, 13000u));
    TEST_ASSERT_EQUAL_UINT32(133500u, hub_delay_est_with_input(125500u, 21000u));
    TEST_ASSERT_EQUAL_UINT32(62000u, hub_delay_est_with_input(54000u, 21000u));
    TEST_ASSERT_EQUAL_UINT32(5000u, hub_delay_est_with_input(1000u, 5000u)); /* never below the input */
}

/* T 500 with the default target and with the 16 ms cushion: each path's delay is 8 ms shorter, and delay
 * + latency (the moment the sound plays) is T in both. */
static void test_cushion_shortens_the_delay_by_its_depth(void)
{
    const uint32_t base[HUB_DELAY_PATHS] = {125500u, 54000u};
    const uint32_t none[HUB_DELAY_PATHS] = {0, 0};
    uint32_t est8[HUB_DELAY_PATHS], est16[HUB_DELAY_PATHS];
    for (int i = 0; i < HUB_DELAY_PATHS; i++) {
        est8[i] = hub_delay_est_with_input(base[i], hub_delay_input_us(8, BLOCK, RATE));
        est16[i] = hub_delay_est_with_input(base[i], hub_delay_input_us(16, BLOCK, RATE));
    }
    hub_delay_plan_t p8, p16;
    hub_delay_plan(&p8, 500, none, est8, RATE);
    hub_delay_plan(&p16, 500, none, est16, RATE);
    for (int i = 0; i < HUB_DELAY_PATHS; i++) {
        TEST_ASSERT_EQUAL_UINT32(8u * 48u, p8.delay_frames[i] - p16.delay_frames[i]);
        TEST_ASSERT_EQUAL_UINT32(500000u, p8.delay_us[i] + p8.latency_us[i]);
        TEST_ASSERT_EQUAL_UINT32(500000u, p16.delay_us[i] + p16.latency_us[i]);
        TEST_ASSERT_EQUAL_UINT32(0, p16.late_us[i]);
    }
    /* a measured latency (monitor_out reports it with the same target) is used as given */
    const uint32_t set[HUB_DELAY_PATHS] = {0, 49500u};
    hub_delay_plan(&p16, 500, set, est16, RATE);
    TEST_ASSERT_EQUAL_UINT32(500000u - 49500u, p16.delay_us[1]);
}

/* dma-cushion (2026-10-28): the show soak's status line "presentation T=500ms auracast delay=374.5ms (latency 125.5ms)
 * local delay=450.5ms (latency 49.5ms)" (Auracast latency set from kit.ini, the local one reported by monitor_out) with
 * 3..6 DMA blocks: the Auracast path's latency grows 5 ms a block, set or estimated, its delay shrinks as much, so it
 * still plays at T; the local output does not move. */
static void test_dma_blocks_move_only_the_auracast_path(void)
{
    static const uint32_t aura_delay[] = {374500u, 369500u, 364500u, 359500u};
    static const uint32_t aura_lat[] = {125500u, 130500u, 135500u, 140500u};
    const uint32_t est16[HUB_DELAY_PATHS] = {hub_delay_est_with_input(125500u, hub_delay_input_us(16, BLOCK, RATE)),
                                             hub_delay_est_with_input(41500u, hub_delay_input_us(16, BLOCK, RATE))};
    for (uint32_t n = 3; n <= 6; n++) {
        const uint32_t set[HUB_DELAY_PATHS] = {hub_delay_with_dma(125500u, n, 5000u), 49500u};
        hub_delay_plan_t p;
        hub_delay_plan(&p, 500, set, est16, RATE);
        TEST_ASSERT_EQUAL_UINT32(aura_lat[n - 3], p.latency_us[0]);
        TEST_ASSERT_EQUAL_UINT32(aura_delay[n - 3], p.delay_us[0]);
        TEST_ASSERT_EQUAL_UINT32(49500u, p.latency_us[1]);
        TEST_ASSERT_EQUAL_UINT32(450500u, p.delay_us[1]);
        for (int i = 0; i < HUB_DELAY_PATHS; i++) {
            TEST_ASSERT_EQUAL_UINT32(500000u, p.delay_us[i] + p.latency_us[i]);
            TEST_ASSERT_EQUAL_UINT32(0, p.late_us[i]);
        }
        /* the estimate (no latency set) moves the same way: 133.5 ms with the 16 ms target, + 5 ms a block */
        const uint32_t est[HUB_DELAY_PATHS] = {hub_delay_with_dma(est16[0], n, 5000u), est16[1]};
        const uint32_t none[HUB_DELAY_PATHS] = {0, 0};
        hub_delay_plan(&p, 500, none, est, RATE);
        TEST_ASSERT_EQUAL_UINT32(133500u + (n - 3) * 5000u, p.latency_us[0]);
        TEST_ASSERT_EQUAL_UINT32(500000u, p.delay_us[0] + p.latency_us[0]);
    }
    TEST_ASSERT_EQUAL_UINT32(0, hub_delay_with_dma(0, 5, 5000u)); /* no latency set stays none */
    TEST_ASSERT_EQUAL_UINT32(125500u, hub_delay_with_dma(125500u, 2, 5000u)); /* never shorter */
}

/* ---- splice ---- */

static void test_splice_crossfades_into_the_frames_ahead(void)
{
    int16_t blk[BLOCK * 2], ahead[BLOCK * 2];
    /* channel 0: the frame's place (0..479 over block + ahead), channel 1 constant */
    for (uint32_t i = 0; i < BLOCK; i++) {
        blk[i * 2] = (int16_t)i;
        blk[i * 2 + 1] = 1000;
        ahead[i * 2] = (int16_t)(BLOCK + i);
        ahead[i * 2 + 1] = 1000;
    }
    hub_input_splice(blk, BLOCK, ahead, 100, 2);
    /* a constant stays constant (no dip) */
    for (uint32_t i = 0; i < BLOCK; i++) {
        TEST_ASSERT_INT_WITHIN(1, 1000, blk[i * 2 + 1]);
    }
    /* starts at the block, ends 100 frames ahead: frame i reads about i + 100 x (i+1)/(n+1) */
    TEST_ASSERT_INT_WITHIN(1, 0, blk[0]);
    TEST_ASSERT_INT_WITHIN(1, (BLOCK - 1) + 100 * BLOCK / (BLOCK + 1), blk[(BLOCK - 1) * 2]);
    for (uint32_t i = 1; i < BLOCK; i++) {
        TEST_ASSERT_TRUE(blk[i * 2] >= blk[(i - 1) * 2]); /* no step back */
    }
    /* a whole block ahead: ends on the ahead block */
    for (uint32_t i = 0; i < BLOCK; i++) {
        blk[i * 2] = 0;
        blk[i * 2 + 1] = 0;
        ahead[i * 2] = 2000;
        ahead[i * 2 + 1] = 2000;
    }
    hub_input_splice(blk, BLOCK, ahead, BLOCK, 2);
    TEST_ASSERT_INT_WITHIN(10, 0, blk[0]);
    TEST_ASSERT_INT_WITHIN(10, 2000, blk[(BLOCK - 1) * 2]);
}

/* ---- the trim's decision ---- */

static hub_input_t in;

static void open16(bool trim)
{
    hub_input_init(&in, FB, BLOCK, 16u * SLOT * FB, RATE);
    if (trim) {
        hub_input_set_trim(&in, BLOCK * FB, HUB_INPUT_TRIM_HOLD_BLOCKS, 2u * BLOCK * FB);
    }
    hub_input_block(&in, true, 0);
    hub_input_level(&in, 0);
}

/* One block with avail frames in the FIFO: the frames skipped. */
static uint32_t step(uint32_t avail)
{
    hub_input_step_t s = hub_input_block(&in, true, (size_t)avail * FB);
    hub_input_level(&in, (size_t)avail * FB);
    return (uint32_t)(s.skip_bytes / FB);
}

/* dma-cushion: the "at once" ceiling follows the DMA (dma_blocks - 1 blocks). The task lags its pace by 18 ms (a run
 * of slow blocks) and catches up: the input holds the lag on top of the target for a while. With 5 DMA blocks (a 20 ms
 * cushion, the buses play everything on time) nothing may be trimmed; the old ceiling of 2 blocks would skip it. */
static void lag_and_catch_up(uint32_t ceil_blocks, uint32_t *trimmed)
{
    const uint32_t target = 16u * SLOT;
    hub_input_init(&in, FB, BLOCK, target * FB, RATE);
    hub_input_set_trim(&in, BLOCK * FB, HUB_INPUT_TRIM_HOLD_BLOCKS, ceil_blocks * BLOCK * FB);
    hub_input_block(&in, true, 0);
    hub_input_level(&in, 0);
    *trimmed = 0;
    for (int i = 0; i < 100; i++) {
        *trimmed += step(target + BLOCK);
    }
    /* 0.5 ms more lag a block for 36 blocks (18 ms), then 1.8 ms less a block until it is back (catch-up blocks) */
    uint32_t lag = 0;
    for (int i = 0; i < 36; i++) {
        lag += 24;
        *trimmed += step(target + BLOCK + lag);
    }
    while (lag > 0) {
        lag = lag > 86 ? lag - 86 : 0;
        *trimmed += step(target + BLOCK + lag);
    }
    for (int i = 0; i < 100; i++) {
        *trimmed += step(target + BLOCK);
    }
}

static void test_trim_ceiling_follows_the_dma_cushion(void)
{
    TEST_ASSERT_EQUAL_UINT32(2, hub_input_trim_ceil_blocks(3));
    TEST_ASSERT_EQUAL_UINT32(3, hub_input_trim_ceil_blocks(4));
    TEST_ASSERT_EQUAL_UINT32(4, hub_input_trim_ceil_blocks(5));
    TEST_ASSERT_EQUAL_UINT32(5, hub_input_trim_ceil_blocks(6));
    TEST_ASSERT_EQUAL_UINT32(2, hub_input_trim_ceil_blocks(2));
    uint32_t trimmed = 0;
    lag_and_catch_up(hub_input_trim_ceil_blocks(5), &trimmed);
    TEST_ASSERT_EQUAL_UINT32(0, trimmed);
    TEST_ASSERT_EQUAL_UINT32(0, in.trims);
    lag_and_catch_up(hub_input_trim_ceil_blocks(3), &trimmed); /* 3 blocks: a lag this long is silence anyway */
    TEST_ASSERT_TRUE(trimmed > 0);
}

static void test_trim_off_by_default(void)
{
    open16(false);
    for (int i = 0; i < 2000; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, step(1500));
    }
    TEST_ASSERT_EQUAL_UINT32(0, in.trims);
}

static void test_trim_after_the_hold_above_the_margin(void)
{
    const uint32_t target = 16u * SLOT;
    open16(true);
    /* 4 ms above the target after the read: within the margin, never */
    for (int i = 0; i < 1000; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, step(target + BLOCK + 192));
    }
    /* 7 ms above: after 2 s (400 blocks) */
    uint32_t skipped = 0;
    int at = -1;
    for (int i = 0; i < 500 && at < 0; i++) {
        skipped = step(target + BLOCK + 336);
        if (skipped) {
            at = i;
        }
    }
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_TRIM_HOLD_BLOCKS - 1, at);
    TEST_ASSERT_EQUAL_UINT32(BLOCK, skipped); /* at most a block a block ... */
    TEST_ASSERT_EQUAL_UINT32(96, step(target + BLOCK + 96)); /* ... the rest at once: the target exactly */
    TEST_ASSERT_EQUAL_UINT32(2, in.trims);
    /* a dip below the margin restarts the hold */
    for (int i = 0; i < 300; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, step(target + BLOCK + 336));
    }
    step(target + BLOCK);
    for (int i = 0; i < 300; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, step(target + BLOCK + 336));
    }
}

static void test_trim_at_once_above_the_ceiling_one_block_a_block(void)
{
    const uint32_t target = 16u * SLOT;
    open16(true);
    step(target + BLOCK);
    /* 15 ms above at once: one block now, the remaining 5 ms in the next block */
    TEST_ASSERT_EQUAL_UINT32(BLOCK, step(target + BLOCK + 720));
    TEST_ASSERT_EQUAL_UINT32(240, step(target + BLOCK + 480 - 0));
    TEST_ASSERT_EQUAL_UINT32(0, step(target + BLOCK));
    TEST_ASSERT_EQUAL_UINT32(2, in.trims);
    TEST_ASSERT_EQUAL_UINT32(480, in.trim_frames);
    /* never below the target, never in a dry block */
    TEST_ASSERT_EQUAL_UINT32(0, step(100));
}

/* ---- the model: every frame's place in the film ---- */

#define SEGS 8192u
#define HELD 64u

typedef struct {
    /* FIFO of the film's places: segments of consecutive frames */
    uint32_t seg_start[SEGS], seg_n[SEGS];
    uint32_t seg_head, seg_count;
    uint32_t level;             /* frames */
    uint32_t place;             /* after the last frame the buses played */
    uint32_t produced;          /* the laptop's film frames so far (the picture's clock) */
    /* the laptop: one packet a slot at the rate the feedback asks (47..49 frames, Windows' range) */
    bool ignores_fb;            /* a host that sends 48 frames a slot whatever the feedback says */
    float fb_hz;                /* 48000 + the controller's adjustment */
    double acc;
    hub_fb_t fb;
    uint32_t slot;
    uint32_t lcg;
    uint32_t loss_per_1000;     /* bad mode: empty slots per 1000 (runs of 1-3, now and then 4-6) */
    uint32_t run_left;
    bool conceal;               /* p4-usb's fill, 2 slots after an empty slot */
    uint32_t fill_at[64], fill_place[64], fill_n[64], fills;
    /* a late USB interrupt: what arrives in slots [late_from, late_from + late_slots) of every
     * late_every comes at the end of it */
    uint32_t late_from, late_slots, late_every;
    /* a hold: the laptop sends nothing for stall_slots from stall_at, then those frames at once */
    uint32_t stall_at, stall_slots;
    uint32_t held_start[HELD], held_n[HELD], held;
    /* results */
    uint32_t dry_blocks, first_dry_block;
    int32_t off_min, off_max;   /* offset after each running block, frames, from 10 s on (the start's
                                   rounding has settled by then) */
    int32_t off_last;
    uint32_t dropped;           /* frames TinyUSB's FIFO had no room for */
} film_t;

static film_t m;

static void push(uint32_t start, uint32_t n)
{
    if (m.level + n > TUSB_CAP) {
        uint32_t room = TUSB_CAP - m.level;
        m.dropped += n - room;
        n = room;
    }
    if (n == 0) {
        return;
    }
    uint32_t last = (m.seg_head + m.seg_count + SEGS - 1) % SEGS;
    if (m.seg_count && m.seg_start[last] + m.seg_n[last] == start) {
        m.seg_n[last] += n;
    } else {
        TEST_ASSERT_TRUE(m.seg_count < SEGS);
        uint32_t tail = (m.seg_head + m.seg_count) % SEGS;
        m.seg_start[tail] = start;
        m.seg_n[tail] = n;
        m.seg_count++;
    }
    m.level += n;
}

static void pop(uint32_t n)
{
    while (n && m.seg_count) {
        uint32_t take = m.seg_n[m.seg_head] < n ? m.seg_n[m.seg_head] : n;
        m.place = m.seg_start[m.seg_head] + take;
        m.seg_start[m.seg_head] += take;
        m.seg_n[m.seg_head] -= take;
        m.level -= take;
        n -= take;
        if (m.seg_n[m.seg_head] == 0) {
            m.seg_head = (m.seg_head + 1) % SEGS;
            m.seg_count--;
        }
    }
}

static uint32_t rnd(void)
{
    m.lcg = m.lcg * 1664525u + 1013904223u;
    return m.lcg >> 8;
}

static void hold(uint32_t start, uint32_t n)
{
    TEST_ASSERT_TRUE(m.held < HELD);
    m.held_start[m.held] = start;
    m.held_n[m.held] = n;
    m.held++;
}

/* What the hub's USB interrupt puts into the FIFO in this slot (late or held: later, in order). */
static void arrive(uint32_t start, uint32_t n)
{
    bool late = m.late_slots && m.late_every && m.slot % m.late_every >= m.late_from &&
                m.slot % m.late_every < m.late_from + m.late_slots;
    bool stalled = m.stall_slots && m.slot >= m.stall_at && m.slot < m.stall_at + m.stall_slots;
    if (late || stalled) {
        hold(start, n);
        return;
    }
    for (uint32_t i = 0; i < m.held; i++) {
        push(m.held_start[i], m.held_n[i]);
    }
    m.held = 0;
    push(start, n);
}

/* One 1 ms slot of the laptop. */
static void film_slot(void)
{
    uint32_t n = SLOT;
    if (!m.ignores_fb) {
        m.acc += (double)m.fb_hz / 1000.0;
        n = (uint32_t)m.acc;
        n = n < SLOT - 1 ? SLOT - 1 : n > SLOT + 1 ? SLOT + 1 : n;
        m.acc -= n;
    }
    uint32_t start = m.produced;
    m.produced += n;
    /* p4-usb's fills due now take an empty slot's place */
    for (uint32_t i = 0; i < m.fills;) {
        if (m.fill_at[i] == m.slot) {
            arrive(m.fill_place[i], m.fill_n[i]);
            m.fills--;
            m.fill_at[i] = m.fill_at[m.fills];
            m.fill_place[i] = m.fill_place[m.fills];
            m.fill_n[i] = m.fill_n[m.fills];
        } else {
            i++;
        }
    }
    bool empty = false;
    if (m.run_left) {
        m.run_left--;
        empty = true;
    } else if (m.loss_per_1000 && rnd() % 1000u < m.loss_per_1000 / 2u) {
        m.run_left = rnd() % 3u; /* a run of 1-3 slots, mean 2 ... */
        if (rnd() % 20u == 0) {
            m.run_left = 3 + rnd() % 3u; /* ... now and then 4-6 */
        }
        empty = true;
    }
    if (!empty) {
        arrive(start, n);
    } else if (m.conceal) {
        TEST_ASSERT_TRUE(m.fills < 64);
        m.fill_at[m.fills] = m.slot + 2;
        m.fill_place[m.fills] = start;
        m.fill_n[m.fills] = n;
        m.fills++;
    }
    m.slot++;
}

/* Run blocks of the stream (film_open opened it). */
static void film_blocks(uint32_t blocks)
{
    for (uint32_t b = 0; b < blocks; b++) {
        hub_input_step_t s = hub_input_block(&in, true, (size_t)m.level * FB);
        if (s.new_stream) {
            hub_fb_reset(&m.fb);
        }
        bool dry = in.last_dry;
        pop((uint32_t)((s.read_bytes + s.skip_bytes) / FB));
        if (s.update_feedback) {
            m.fb_hz = 48000.0f + hub_fb_update(&m.fb, m.level, in.target_bytes / FB);
        }
        for (int k = 0; k < 5; k++) {
            film_slot();
        }
        hub_input_level(&in, (size_t)m.level * FB);
        if (dry && m.dry_blocks++ == 0) {
            m.first_dry_block = m.slot / 5;
        }
        if (in.state == HUB_INPUT_RUN && !dry && m.slot >= 10000) {
            int32_t off = (int32_t)(m.produced - m.place);
            if (off < m.off_min) {
                m.off_min = off;
            }
            if (off > m.off_max) {
                m.off_max = off;
            }
            m.off_last = off;
        }
    }
}

static void film_open(uint32_t target_ms, bool trim, float boost_hz)
{
    memset(&m, 0, sizeof m);
    m.lcg = 4242;
    m.fb_hz = 48000.0f;
    m.off_min = INT32_MAX;
    m.off_max = INT32_MIN;
    hub_fb_init(&m.fb, boost_hz);
    hub_input_init(&in, FB, BLOCK, target_ms * SLOT * FB, RATE);
    if (trim) {
        hub_input_set_trim(&in, BLOCK * FB, HUB_INPUT_TRIM_HOLD_BLOCKS, 2u * BLOCK * FB);
    }
}

/* The offset a settled stream sits at: the target after the read + the block's 5 ms of arrivals (the
 * model takes the place right after the read; the 5 ms the block spends in the I2S write are on top in
 * the hub, the same for every target). */
static int32_t nominal(uint32_t target_ms)
{
    return (int32_t)((target_ms + 5u) * SLOT);
}

static void test_model_clean_stream_sits_at_the_target(void)
{
    film_open(16, true, 900);
    film_blocks(12000); /* 1 minute */
    TEST_ASSERT_EQUAL_UINT32(0, m.dry_blocks);
    TEST_ASSERT_EQUAL_UINT32(0, in.trims);
    TEST_ASSERT_INT_WITHIN(SLOT, nominal(16), m.off_min);
    TEST_ASSERT_INT_WITHIN(SLOT, nominal(16), m.off_max);
}

/* The bad mode (10 % of the slots in runs of 1-6) with p4-usb's concealment and a late USB interrupt
 * twice a second: the longest late interrupt a target survives for a minute without a dry block. */
static uint32_t longest_late_survived(uint32_t target_ms)
{
    uint32_t ok = 0;
    for (uint32_t late = 1; late <= 24; late++) {
        film_open(target_ms, true, 900);
        m.loss_per_1000 = 100;
        m.conceal = true;
        m.late_every = 500;
        m.late_from = 101;
        m.late_slots = late;
        film_blocks(12000);
        if (m.dry_blocks) {
            break;
        }
        TEST_ASSERT_EQUAL_UINT32(0, m.dropped);
        TEST_ASSERT_EQUAL_UINT32(0, in.trims); /* fills replace frames, never add any */
        /* at its place but for the dips (a late interrupt, a pending fill) */
        TEST_ASSERT_INT_WITHIN(SLOT * 2, nominal(target_ms), m.off_max);
        TEST_ASSERT_TRUE(m.off_min >= nominal(target_ms) - (int32_t)((late + 3) * SLOT));
        ok = late;
    }
    return ok;
}

static void test_model_conceal_and_the_cushion_cover_late_interrupts(void)
{
    uint32_t ok8 = longest_late_survived(8);
    uint32_t ok16 = longest_late_survived(16);
    /* r3A's handler gap reached 7.1 ms: with a fill pending on top, the 8 ms target has little to
     * spare, the 16 ms cushion about 8 ms more */
    TEST_ASSERT_TRUE(ok8 >= 4 && ok8 <= 8);
    TEST_ASSERT_TRUE(ok16 >= 12);
    TEST_ASSERT_TRUE(ok16 >= ok8 + 7);
}

/* The bad mode WITHOUT concealment: the frames are never sent, so no cushion keeps the FIFO from
 * draining (the boost asks for at most +1.9 %, the loss is 10 %); the cushion only delays the first
 * dry-out. The offset swings while it lasts and leaves nothing behind once it ends. */
static void test_model_without_conceal_a_cushion_only_delays_the_first_underrun(void)
{
    film_open(8, true, 900);
    m.loss_per_1000 = 100;
    film_blocks(12000);
    uint32_t first8 = m.first_dry_block, dry8 = m.dry_blocks;
    film_open(16, true, 900);
    m.loss_per_1000 = 100;
    film_blocks(12000);
    TEST_ASSERT_TRUE(dry8 > 100);
    TEST_ASSERT_TRUE(m.dry_blocks > 100);           /* still many: the cushion is no fix here */
    TEST_ASSERT_TRUE(m.first_dry_block > first8);   /* only later */
    /* early by at most the cushion while the FIFO drains; late after a refill by its rounding (< 5 ms)
     * plus the frames lost while it refilled (the wait for the start level stretches): both pass */
    TEST_ASSERT_TRUE(m.off_min >= (int32_t)BLOCK - (int32_t)SLOT);
    TEST_ASSERT_TRUE(m.off_max <= nominal(16) + (int32_t)(16u * SLOT));
    TEST_ASSERT_EQUAL_UINT32(0, m.dropped);
    /* the bad mode ends: 30 s later the sound is back at its place (no lasting offset; the calm feedback of
     * 2026-10-09 takes up to 30 s for the last millisecond, the one before about 10 s) */
    m.loss_per_1000 = 0;
    film_blocks(6000);
    TEST_ASSERT_INT_WITHIN(SLOT, nominal(16), m.off_last);
    TEST_ASSERT_EQUAL_UINT32(0, in.trims);
}

/* A hold: the laptop sends nothing for 30 ms, then those frames at once. The FIFO runs dry, the buses
 * wait for the refill, then the made-up frames arrive and the sound is late by the wait. With the trim
 * it is back at its place within a block or two; a host that ignores the feedback would otherwise leave
 * it late for good. */
static void hold_and_catch_up(bool trim, bool ignores_fb)
{
    film_open(16, trim, 900);
    m.ignores_fb = ignores_fb;
    film_blocks(2400); /* 12 s */
    m.stall_at = m.slot + 3;
    m.stall_slots = 30; /* 40 at once would not fit TinyUSB's 32 ms FIFO */
    film_blocks(2400);
}

static void test_model_hold_and_catch_up_leave_no_lasting_offset(void)
{
    hold_and_catch_up(false, true);
    TEST_ASSERT_TRUE(m.dry_blocks > 0);
    TEST_ASSERT_TRUE(m.off_last - nominal(16) > (int32_t)(10u * SLOT)); /* stays late */
    hold_and_catch_up(true, true);
    TEST_ASSERT_TRUE(m.dry_blocks > 0);
    TEST_ASSERT_TRUE(in.trims >= 1);
    TEST_ASSERT_EQUAL_UINT32(0, m.dropped);
    TEST_ASSERT_INT_WITHIN(SLOT, nominal(16), m.off_last); /* back at its place */
    hold_and_catch_up(true, false);
    TEST_ASSERT_TRUE(in.trims >= 1);
    TEST_ASSERT_INT_WITHIN(SLOT, nominal(16), m.off_last);
}

void run_hub_cushion_tests(void)
{
    RUN_TEST(test_fb_without_boost_follows_its_formula);
    RUN_TEST(test_fb_boost_only_below_the_target);
    RUN_TEST(test_fb_boost_at_or_below_the_limit_changes_nothing);
    RUN_TEST(test_input_part_follows_the_target);
    RUN_TEST(test_cushion_shortens_the_delay_by_its_depth);
    RUN_TEST(test_dma_blocks_move_only_the_auracast_path);
    RUN_TEST(test_trim_ceiling_follows_the_dma_cushion);
    RUN_TEST(test_splice_crossfades_into_the_frames_ahead);
    RUN_TEST(test_trim_off_by_default);
    RUN_TEST(test_trim_after_the_hold_above_the_margin);
    RUN_TEST(test_trim_at_once_above_the_ceiling_one_block_a_block);
    RUN_TEST(test_model_clean_stream_sits_at_the_target);
    RUN_TEST(test_model_conceal_and_the_cushion_cover_late_interrupts);
    RUN_TEST(test_model_without_conceal_a_cushion_only_delays_the_first_underrun);
    RUN_TEST(test_model_hold_and_catch_up_leave_no_lasting_offset);
}
