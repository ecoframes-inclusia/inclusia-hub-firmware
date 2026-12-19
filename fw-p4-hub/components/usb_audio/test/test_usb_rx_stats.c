/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of usb_rx_stats.c (tests/host runs them as test_usb_audio): the USB arrival counters of
 * docs/research/usb_device_uac.md section 7.4, fed with the packet timing of the patterns they must
 * tell apart on the kit: a host at exactly 48 kHz that ignores the feedback (High Speed: 6 frames in
 * every microframe), a host that follows a feedback of +0.5 % (a 7th frame now and then), packets lost
 * on the way (microframes without a packet), the interrupt running late and catching up, and Full Speed.
 */
#include <stdio.h>
#include <string.h>

#include "unity.h"
#include "usb_rx_stats.h"

#define HS_FRAME_BYTES 16u /* 8 ch x 16 bit */
#define FS_FRAME_BYTES 8u  /* 4 ch x 16 bit */

/* n packets of frames each, one per (micro)frame from *sof, at period_us from *t. */
static void feed(usb_rx_stats_t *st, uint32_t n, uint32_t frames, uint32_t *sof, int64_t *t, int64_t period_us)
{
    for (uint32_t i = 0; i < n; i++) {
        usb_rx_stats_packet(st, frames * st->frame_bytes, *sof, *t, 0);
        *sof = (*sof + 1) % st->sof_mod;
        *t += period_us;
    }
}

static void test_init_high_and_full_speed(void)
{
    usb_rx_stats_t st;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    TEST_ASSERT_EQUAL_UINT32(6, st.nominal_frames);
    TEST_ASSERT_EQUAL_UINT32(8000, st.sof_per_s);
    TEST_ASSERT_EQUAL_UINT32(16384, st.sof_mod);
    TEST_ASSERT_EQUAL_UINT32(250, st.late_us);
    usb_rx_stats_init(&st, FS_FRAME_BYTES, false, 1);
    TEST_ASSERT_EQUAL_UINT32(48, st.nominal_frames);
    TEST_ASSERT_EQUAL_UINT32(1000, st.sof_per_s);
    TEST_ASSERT_EQUAL_UINT32(2048, st.sof_mod);
    TEST_ASSERT_EQUAL_UINT32(2000, st.late_us);
}

/* Windows ignoring the feedback at matched clocks: 6 frames in every microframe. The FIFO cannot fall
 * from this alone (the hub's I2S takes exactly 48000 too): 0 missed, both rates 48000. */
static void test_hs_exact_48k_one_second(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    uint32_t sof = 100;
    int64_t t = 1000000;
    feed(&st, 1, 6, &sof, &t, 125); /* the stream's first packet: no interval yet */
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(1, w.packets);
    TEST_ASSERT_EQUAL_UINT32(0, w.steps);
    TEST_ASSERT_EQUAL_DOUBLE(0.0, usb_rx_stats_rate_bus(&w));

    feed(&st, 8000, 6, &sof, &t, 125);
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(8000, w.packets);
    TEST_ASSERT_EQUAL_UINT32(8000, w.size_nominal);
    TEST_ASSERT_EQUAL_UINT32(0, w.size_more);
    TEST_ASSERT_EQUAL_UINT32(8000, w.sof_elapsed);
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(1, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(0, w.caught_up);
    TEST_ASSERT_EQUAL_UINT32(0, w.isr_late);
    TEST_ASSERT_EQUAL_UINT32(125, w.isr_gap_max_us);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 48000.0, usb_rx_stats_rate_bus(&w));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 48000.0, usb_rx_stats_rate_hub(&w));
}

/* A host that follows fb = 48240 Hz (6.03 frames per microframe): a 7-frame packet in 3 of 100. */
static void test_hs_host_follows_plus_half_percent(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    uint32_t sof = 0;
    int64_t t = 0;
    feed(&st, 1, 6, &sof, &t, 125);
    usb_rx_stats_take(&st, &w);
    for (int i = 0; i < 8000; i++) {
        feed(&st, 1, (i % 100) < 3 ? 7 : 6, &sof, &t, 125);
    }
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(240, w.size_more);
    TEST_ASSERT_EQUAL_UINT32(7760, w.size_nominal);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 48240.0, usb_rx_stats_rate_bus(&w));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 48240.0, usb_rx_stats_rate_hub(&w));
    char line[600];
    usb_rx_stats_format(&w, 48240.0, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "48240.0 Hz (+5000 ppm)"));
    TEST_ASSERT_NOT_NULL(strstr(line, "packets of 5/6/7 frames: 0/7760/240"));
}

/* Packets lost between the host and the FIFO (CRC errors on the link, or the endpoint not re-armed in
 * time): one microframe in 50 without a packet = 2 %, the FIFO's fall rate at the start of the stream
 * (11.5 -> 2.4 ms in 0.3 s is 3 %). The bus rate shows the loss; the host still sent 48000. */
static void test_hs_lost_packets(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    uint32_t sof = 16000; /* wraps at 16384 inside the window */
    int64_t t = 0;
    feed(&st, 1, 6, &sof, &t, 125);
    usb_rx_stats_take(&st, &w);
    for (int i = 0; i < 8000; i++) {
        if (i % 50 == 25) {
            sof = (sof + 1) % st.sof_mod; /* this microframe's packet never arrived */
            t += 125;
            continue;
        }
        feed(&st, 1, 6, &sof, &t, 125);
    }
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(7840, w.packets);
    TEST_ASSERT_EQUAL_UINT32(8000, w.sof_elapsed);
    TEST_ASSERT_EQUAL_UINT32(160, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(2, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(0, w.isr_late); /* 250 us is not above 2 microframes */
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 47040.0, usb_rx_stats_rate_bus(&w));
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 47040.0, usb_rx_stats_rate_hub(&w));
}

/* The interrupt held off for 4 microframes, then handling 4 packets at once: nothing lost, so the
 * window shows no missed microframes, but the step, the catch-up and the late handler. */
static void test_hs_late_handler_catches_up(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    uint32_t sof = 0;
    int64_t t = 0;
    feed(&st, 1, 6, &sof, &t, 125);
    usb_rx_stats_take(&st, &w);
    feed(&st, 10, 6, &sof, &t, 125);
    /* packets of microframes 11..14 handled together in microframe 14, 375 us late */
    sof += 3;
    t += 375;
    for (int i = 0; i < 4; i++) {
        usb_rx_stats_packet(&st, 6 * HS_FRAME_BYTES, sof, t + i * 2, 0);
    }
    sof++;
    t += 125;
    feed(&st, 10, 6, &sof, &t, 125);
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(24, w.packets);
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(4, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(3, w.caught_up);
    TEST_ASSERT_EQUAL_UINT32(1, w.isr_late);
    TEST_ASSERT_EQUAL_UINT32(500, w.isr_gap_max_us);
}

/* Full Speed, the 4-channel card on H2 that sounded good: 48 frames per 1 ms frame; 47 and 49 are the
 * sizes either side; a 2 ms handler gap is not late, a longer one is. */
static void test_fs_card(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, FS_FRAME_BYTES, false, 1);
    uint32_t sof = 2040;
    int64_t t = 0;
    feed(&st, 1, 48, &sof, &t, 1000);
    usb_rx_stats_take(&st, &w);
    feed(&st, 500, 48, &sof, &t, 1000);
    feed(&st, 1, 49, &sof, &t, 1000);
    feed(&st, 1, 47, &sof, &t, 2000);
    feed(&st, 498, 48, &sof, &t, 1000);
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(1000, w.packets);
    TEST_ASSERT_EQUAL_UINT32(1, w.size_more);
    TEST_ASSERT_EQUAL_UINT32(1, w.size_less);
    TEST_ASSERT_EQUAL_UINT32(998, w.size_nominal);
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(0, w.isr_late);
    TEST_ASSERT_EQUAL_UINT32(2000, w.isr_gap_max_us);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 48000.0, usb_rx_stats_rate_bus(&w));
    char line[600];
    usb_rx_stats_format(&w, 48000.0, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "packets of 47/48/49 frames: 1/998/1"));
    TEST_ASSERT_NOT_NULL(strstr(line, "of 1000 frames without a packet"));
}

static void test_sizes_flags_and_feedback(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    usb_rx_stats_packet(&st, 0, 1, 0, 0);
    usb_rx_stats_packet(&st, 6 * HS_FRAME_BYTES + 2, 2, 125, USB_RX_FLAG_RXFIFO_DROP);
    usb_rx_stats_packet(&st, 12 * HS_FRAME_BYTES, 3, 250, USB_RX_FLAG_INCOMPLETE);
    usb_rx_stats_packet(&st, 5 * HS_FRAME_BYTES, 4, 375, USB_RX_FLAG_RXFIFO_DROP | USB_RX_FLAG_INCOMPLETE);
    usb_rx_stats_feedback(&st, true);
    usb_rx_stats_feedback(&st, true);
    usb_rx_stats_feedback(&st, false);
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(1, w.empty);
    TEST_ASSERT_EQUAL_UINT32(1, w.partial);
    TEST_ASSERT_EQUAL_UINT32(1, w.size_other);
    TEST_ASSERT_EQUAL_UINT32(1, w.size_less);
    TEST_ASSERT_EQUAL_UINT32(2, w.rxfifo_drops);
    TEST_ASSERT_EQUAL_UINT32(2, w.incomplete);
    TEST_ASSERT_EQUAL_UINT32(2, w.fb_read);
    TEST_ASSERT_EQUAL_UINT32(1, w.fb_unread);
    TEST_ASSERT_EQUAL_UINT64(23, w.frames);
    /* the next window starts empty but keeps the last packet for continuity */
    TEST_ASSERT_EQUAL_UINT32(0, st.packets);
    TEST_ASSERT_EQUAL_UINT32(0, st.fb_read);
    TEST_ASSERT_TRUE(st.have_prev);
    TEST_ASSERT_EQUAL_UINT32(4, st.prev_sof);
    usb_rx_stats_packet(&st, 6 * HS_FRAME_BYTES, 5, 500, 0);
    TEST_ASSERT_EQUAL_UINT32(1, st.steps);
    TEST_ASSERT_EQUAL_UINT32(1, st.sof_elapsed);
}

static void test_format_truncates_safely(void)
{
    usb_rx_stats_t st;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 1);
    char small[24];
    memset(small, 'x', sizeof small);
    int len = usb_rx_stats_format(&st, 48000.0, small, sizeof small);
    TEST_ASSERT_TRUE(len > (int)sizeof small);
    TEST_ASSERT_EQUAL_CHAR('\0', small[sizeof small - 1]);
    char line[600];
    len = usb_rx_stats_format(&st, 48000.0, line, sizeof line);
    TEST_ASSERT_TRUE(len > 0 && len < (int)sizeof line);
    printf("  an empty window: %s\n", line);
}

/* One packet per 1 ms at High Speed (8 microframes, 48 frames): the counters count 1 ms slots. */
static void test_hs_1ms_packets(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, HS_FRAME_BYTES, true, 8);
    TEST_ASSERT_EQUAL_UINT32(48, st.nominal_frames);
    TEST_ASSERT_EQUAL_UINT32(2000, st.late_us);
    uint32_t sof = 3;
    int64_t t = 0;
    for (int i = 0; i < 1001; i++) {
        if (i == 500) {
            sof = (sof + 8) % st.sof_mod; /* one 1 ms packet lost */
            t += 1000;
            continue;
        }
        usb_rx_stats_packet(&st, (i == 700 ? 49 : 48) * HS_FRAME_BYTES, sof, t, 0);
        if (i == 0) {
            usb_rx_stats_take(&st, &w);
        }
        sof = (sof + 8) % st.sof_mod;
        t += 1000;
    }
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(999, w.packets);
    TEST_ASSERT_EQUAL_UINT32(1, w.size_more);
    TEST_ASSERT_EQUAL_UINT32(1, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(16, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(0, w.isr_late); /* 2 ms is not above two intervals */
    char line[600];
    usb_rx_stats_format(&w, 48000.0, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "packets of 47/48/49 frames: 0/998/1"));
    TEST_ASSERT_NOT_NULL(strstr(line, "1 of 1000 1 ms slots without a packet"));
}

/* A simulated DWC2 + host for the 1 ms parity lock, microframe by microframe:
 *   - the host sends in every 8th microframe at phase host_phase (moved by shift_by from shift_at),
 *     except while paused (pause_len microframes from pause_from);
 *   - the endpoint takes a packet only when armed (enabled) for that microframe's parity; a packet at
 *     the wrong parity is dropped (DOEPINT.PktDrpSts), one while the endpoint is off sets OUTTknEPdis;
 *   - after a packet the endpoint is off until the handler runs (one microframe late for every
 *     late_every-th packet); TinyUSB then arms "the next microframe" and the hook re-arms with
 *     usb_iso_lock_packet(), except for the packet at drop_rearm_at (TinyUSB's re-arm "lost");
 *   - every microframe a feedback packet runs usb_iso_lock_tick() with the endpoint's state, and the
 *     caller acts (flip: arm with l->parity; re-arm: enable and arm with l->parity).
 * Returns the packets received; *missed = packets the host sent that were not received. */
typedef struct {
    unsigned armed;
    uint32_t host_phase, n;
    uint32_t pause_from, pause_len;
    uint32_t shift_at, shift_by;
    uint32_t drop_rearm_at; /* the packet sent at this microframe is not re-armed by TinyUSB (0 = never) */
    uint32_t late_every;    /* every late_every-th packet is handled one microframe late (0 = never) */
    uint32_t interval;      /* microframes per packet: 8 (0 = 8), 2 for the 16-channel card */
    uint32_t late_by;       /* how late a late handler is, in microframes (0 = 1) */
} lock_sim_t;

typedef struct {
    unsigned armed;
    bool enabled, pending, pending_rearm;
    uint32_t pending_uf;
} sim_ep_t;

static void sim_handle(usb_iso_lock_t *l, sim_ep_t *e, uint32_t uf)
{
    e->pending = false;
    if (e->pending_rearm) {
        e->enabled = true;
        e->armed = (uf + 1) & 1u;              /* TinyUSB: the next microframe */
        e->armed = usb_iso_lock_packet(l, uf); /* the hook */
    } else {
        (void)usb_iso_lock_packet(l, uf); /* counted, but the endpoint stays off */
    }
}

static uint32_t run_lock(usb_iso_lock_t *l, const lock_sim_t *sim, uint32_t *missed, uint32_t *first_at)
{
    sim_ep_t e = {.armed = sim->armed, .enabled = true};
    uint32_t sticky = 0, got = 0, sent = 0;
    const uint32_t iv = sim->interval ? sim->interval : 8u;
    const uint32_t late_by = sim->late_by ? sim->late_by : 1u;
    usb_iso_lock_start(l, 0, iv, 16384, sim->armed);
    *first_at = UINT32_MAX;
    for (uint32_t uf = 1; uf <= sim->n; uf++) {
        if (e.pending && uf >= e.pending_uf) {
            sim_handle(l, &e, uf); /* a handler that ran late */
        }
        const uint32_t phase =
            (sim->shift_at && uf >= sim->shift_at) ? (sim->host_phase + sim->shift_by) % iv : sim->host_phase;
        const bool paused = sim->pause_len && uf >= sim->pause_from && uf < sim->pause_from + sim->pause_len;
        if (uf % iv == phase && !paused) {
            sent++;
            if (!e.enabled) {
                sticky |= USB_ISO_EP_TOKEN;
            } else if ((uf & 1u) != e.armed) {
                sticky |= USB_ISO_EP_DROPPED;
            } else {
                got++;
                if (*first_at == UINT32_MAX) {
                    *first_at = uf;
                }
                e.enabled = false; /* transfer complete */
                e.pending = true;
                e.pending_uf = (sim->late_every && got % sim->late_every == 0) ? uf + late_by : uf;
                e.pending_rearm = !(sim->drop_rearm_at && uf >= sim->drop_rearm_at && uf < sim->drop_rearm_at + iv);
                if (e.pending_uf == uf) {
                    sim_handle(l, &e, uf);
                }
            }
        }
        const uint32_t ep = e.pending ? USB_ISO_EP_BUSY : ((e.enabled ? USB_ISO_EP_ENABLED : 0u) | sticky);
        const usb_iso_action_t act = usb_iso_lock_tick(l, uf, ep);
        if (!e.pending) {
            sticky = 0; /* read and cleared */
        }
        if (act == USB_ISO_FLIP && e.enabled) {
            e.armed = l->parity;
        } else if (act == USB_ISO_REARM) {
            e.enabled = true;
            e.armed = l->parity;
        }
    }
    *missed = sent - got;
    return got;
}

static void test_parity_lock_wrong_start_flips_on_the_first_drop(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 1, .host_phase = 2, .n = 8000}; /* the host in even microframes */
    const uint32_t got = run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(1, l.flips_dropped);
    TEST_ASSERT_EQUAL_UINT32(0, l.flips_timeout);
    TEST_ASSERT_TRUE(l.locked);
    TEST_ASSERT_EQUAL_UINT32(0, l.parity);
    TEST_ASSERT_EQUAL_UINT32(1, missed); /* only the packet that showed the parity was wrong */
    TEST_ASSERT_EQUAL_UINT32(10, first);
    TEST_ASSERT_EQUAL_UINT32(999, got);
}

static void test_parity_lock_right_start_never_flips(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 1, .host_phase = 5, .n = 8000, .late_every = 3};
    const uint32_t got = run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(0, l.flips_dropped + l.flips_timeout + l.rearms);
    TEST_ASSERT_EQUAL_UINT32(0, missed); /* every 3rd packet handled a microframe late: no loss */
    TEST_ASSERT_EQUAL_UINT32(1000, got);
    TEST_ASSERT_EQUAL_UINT32(0, l.stalls);
}

/* The bench's failure (2026-10-02 B/B2/B3): the host silent for 4 of its 1 ms slots. Version 1 flipped
 * after 3 silent slots and so lost more after the pause; now nothing is lost but the pause. */
static void test_parity_lock_host_pause_costs_only_the_pause(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 1, .host_phase = 5, .n = 8000, .pause_from = 4000, .pause_len = 32};
    const uint32_t got = run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(0, missed); /* the paused packets were never sent */
    TEST_ASSERT_EQUAL_UINT32(996, got);
    TEST_ASSERT_EQUAL_UINT32(0, l.flips_dropped + l.flips_timeout);
    TEST_ASSERT_EQUAL_UINT32(1, l.stalls);
    TEST_ASSERT_EQUAL_UINT32(1, l.stalls_quiet); /* armed, nothing dropped: the host was silent */
}

/* The host moves its packets by an odd number of microframes: one drop shows it, one flip. */
static void test_parity_lock_host_phase_shift(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 1, .host_phase = 5, .n = 8000, .shift_at = 4001, .shift_by = 3};
    run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(1, l.flips_dropped);
    TEST_ASSERT_EQUAL_UINT32(1, missed);
    TEST_ASSERT_EQUAL_UINT32(1, l.phase_changes);
    TEST_ASSERT_EQUAL_INT32(0, l.phase);
    TEST_ASSERT_EQUAL_UINT32(1, l.stalls_dropped);
}

/* TinyUSB's re-arm lost once: the endpoint stays off; the lock arms it again within 2 slots. */
static void test_parity_lock_rearms_an_endpoint_left_off(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 1, .host_phase = 5, .n = 8000, .drop_rearm_at = 4000};
    run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(1, l.rearms);
    TEST_ASSERT_TRUE(missed >= 1 && missed <= 3);
    TEST_ASSERT_EQUAL_UINT32(0, l.flips_dropped + l.flips_timeout);
    TEST_ASSERT_EQUAL_UINT32(1, l.stalls_off);
}

/* No drop flag at all (a controller that never sets PktDrpSts) and the wrong parity: the flip after 16
 * silent slots still finds the host. */
static void test_parity_lock_timeout_without_flags(void)
{
    usb_iso_lock_t l;
    usb_iso_lock_start(&l, 0, 8, 16384, 1);
    uint32_t uf = 1;
    for (; uf < 200; uf++) {
        if (usb_iso_lock_tick(&l, uf, USB_ISO_EP_ENABLED) == USB_ISO_FLIP) {
            break;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(129, uf); /* 16 x 8 microframes */
    TEST_ASSERT_EQUAL_UINT32(1, l.flips_timeout);
    TEST_ASSERT_EQUAL_UINT32(0, l.parity);
    TEST_ASSERT_EQUAL_INT(USB_ISO_NONE, usb_iso_lock_tick(&l, uf + 1, USB_ISO_EP_ENABLED | USB_ISO_EP_BUSY));
    char line[300];
    usb_iso_lock_t zero;
    memset(&zero, 0, sizeof zero);
    usb_iso_lock_format(&l, &zero, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "1 ms parity searching 0: stalls 1"));
    TEST_ASSERT_NOT_NULL(strstr(line, "flips 0 on a drop + 1 on silence, re-arms 0"));
}

/* Without the lock (TinyUSB 0.19 alone) a 1 ms endpoint gets one packet at most: the reason the hook
 * exists. */
static void test_without_the_lock_nothing_arrives(void)
{
    unsigned armed = 1;
    uint32_t got = 0;
    for (uint32_t uf = 1; uf <= 8000; uf++) {
        if (uf % 8 == 5 && (uf & 1u) == armed) {
            got++;
            armed = (uf + 1) & 1u;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(1, got);
}

/* Gap fill (usb_gap_*): a host sending every 8th microframe at phase 5 except in the microframes
 * skip() names, the interrupt handling each packet late_by microframes after it came (the endpoint
 * "busy" meanwhile), a feedback tick in every microframe. A FIFO level in frames is kept as the hub
 * sees it: +48 per packet and per fill, -48 per 1 ms taken by the I2S. */
typedef struct {
    uint32_t n;            /* microframes */
    uint32_t late_by;      /* handler delay in microframes */
    uint32_t late_at;      /* only the packet sent in this microframe is late (0 = every packet) */
    uint32_t shift_at;     /* from this microframe the host sends at phase 1 = 5 + 4 (0 = never) */
    bool (*skip)(uint32_t uf, void *ctx);
    void *ctx;
    bool fill_on;
} gap_sim_t;

typedef struct {
    uint32_t sent, skipped, fills;
    int32_t level, level_min;
} gap_res_t;

static gap_res_t run_gap(usb_gap_fill_t *g, const gap_sim_t *sim)
{
    gap_res_t r = {0};
    r.level = 8 * 48; /* the 8 ms target */
    r.level_min = r.level;
    usb_gap_start(g, 0, 8, 16384);
    uint32_t pending_uf = UINT32_MAX;
    for (uint32_t uf = 1; uf <= sim->n; uf++) {
        const uint32_t phase = (sim->shift_at && uf >= sim->shift_at) ? 1u : 5u;
        if (uf % 8u == phase) {
            if (sim->skip && sim->skip(uf, sim->ctx)) {
                r.skipped++;
            } else {
                r.sent++;
                pending_uf = uf + ((sim->late_at == 0 || uf == sim->late_at) ? sim->late_by : 0u);
            }
        }
        if (pending_uf == uf) {
            usb_gap_packet(g, uf);
            r.level += 48;
            pending_uf = UINT32_MAX;
        }
        if (sim->fill_on) {
            const uint32_t f = usb_gap_tick(g, uf, pending_uf != UINT32_MAX);
            r.fills += f;
            r.level += (int32_t)(48 * f);
        }
        if (uf % 8u == 0) {
            r.level -= 48; /* the I2S takes 1 ms */
            if (r.level < r.level_min) {
                r.level_min = r.level;
            }
        }
    }
    return r;
}

static bool skip_one(uint32_t uf, void *ctx)
{
    (void)ctx;
    return uf == 4005;
}

/* One empty slot: filled once, 375 us after the packet was due; the next packet confirms it. */
static void test_gap_fill_one_slot(void)
{
    usb_gap_fill_t g;
    const gap_sim_t sim = {.n = 8000, .skip = skip_one, .fill_on = true};
    const gap_res_t r = run_gap(&g, &sim);
    TEST_ASSERT_EQUAL_UINT32(1, r.skipped);
    TEST_ASSERT_EQUAL_UINT32(1, r.fills);
    TEST_ASSERT_EQUAL_UINT32(1, g.gaps);
    TEST_ASSERT_EQUAL_UINT32(0, g.extra);
    TEST_ASSERT_EQUAL_UINT32(0, g.unfilled);
    TEST_ASSERT_TRUE(r.level_min >= 7 * 48); /* the level never fell more than the 1 ms itself */
    char line[200];
    usb_gap_fill_t zero;
    memset(&zero, 0, sizeof zero);
    usb_gap_format(&g, &zero, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "; gap fill: 1 slots filled in 1 gaps (extra 0, over 8 slots 0)"));
}

/* Runs of 1..6 slots (round 3's range) and one of 10 (above the limit of 8). */
static bool skip_runs(uint32_t uf, void *ctx)
{
    (void)ctx;
    static const uint32_t start[] = {1005, 2005, 3005, 4005, 5005, 6005, 7005};
    static const uint32_t len[] = {1, 2, 3, 4, 5, 6, 10};
    for (unsigned i = 0; i < sizeof start / sizeof start[0]; i++) {
        if (uf >= start[i] && uf < start[i] + 8u * len[i]) {
            return true;
        }
    }
    return false;
}

static void test_gap_fill_runs_and_the_limit(void)
{
    usb_gap_fill_t g;
    const gap_sim_t sim = {.n = 9000, .skip = skip_runs, .fill_on = true};
    const gap_res_t r = run_gap(&g, &sim);
    TEST_ASSERT_EQUAL_UINT32(31, r.skipped);
    TEST_ASSERT_EQUAL_UINT32(29, r.fills); /* 1+2+3+4+5+6 + 8 of the 10 */
    TEST_ASSERT_EQUAL_UINT32(7, g.gaps);
    TEST_ASSERT_EQUAL_UINT32(1, g.capped);
    TEST_ASSERT_EQUAL_UINT32(2, g.unfilled);
    TEST_ASSERT_EQUAL_UINT32(0, g.extra);
}

/* Handlers 2 microframes late on every packet, and none missing: never a fill. */
static void test_gap_fill_late_handler_is_not_a_gap(void)
{
    usb_gap_fill_t g;
    const gap_sim_t sim = {.n = 16000, .late_by = 2, .fill_on = true};
    const gap_res_t r = run_gap(&g, &sim);
    TEST_ASSERT_EQUAL_UINT32(0, r.fills);
    TEST_ASSERT_EQUAL_UINT32(0, g.extra + g.unfilled);
}

/* A packet that came but waits for the interrupt 6 microframes (past the margin, after a packet handled
 * on time): the endpoint shows it pending, so nothing is filled for it. (The step of 14 then reads as
 * one unfilled slot: a counter only.) */
static void test_gap_fill_waits_while_a_packet_is_pending(void)
{
    usb_gap_fill_t g;
    const gap_sim_t sim = {.n = 8000, .late_by = 6, .late_at = 4005, .fill_on = true};
    const gap_res_t r = run_gap(&g, &sim);
    TEST_ASSERT_EQUAL_UINT32(0, r.fills);
    TEST_ASSERT_EQUAL_UINT32(0, r.skipped);
}

/* The host moves its packets 4 microframes later (never seen on the kit: the "host phase changes" there
 * were the handler's): that packet looks like a lost slot plus a late handler, so one 1 ms is filled
 * that was not lost: the FIFO holds 1 ms more, which the feedback takes back. */
static void test_gap_fill_later_host_phase_costs_one_extra_ms(void)
{
    usb_gap_fill_t g;
    const gap_sim_t sim = {.n = 8000, .shift_at = 4002, .fill_on = true};
    const gap_res_t r = run_gap(&g, &sim);
    TEST_ASSERT_EQUAL_UINT32(0, r.skipped);
    TEST_ASSERT_EQUAL_UINT32(1, r.fills);
}

/* Round 3's bad mode: about 10 % of the slots empty in runs of 1-6 for 10 s. Without the fill the
 * FIFO falls by the whole loss (it ran dry ~6 times a second on the kit); with it, never below the
 * target minus one slot and a fraction, and every empty slot is filled exactly once. */
static uint32_t s_rng = 12345;
static bool skip_bad_mode(uint32_t uf, void *ctx)
{
    uint32_t *run_left = ctx;
    if (uf < 100) {
        return false; /* a fill needs two packets of the stream first */
    }
    if (*run_left > 0) {
        (*run_left)--;
        return true;
    }
    s_rng = s_rng * 1103515245u + 12345u;
    if (((s_rng >> 16) % 1000u) < 85u) { /* a new gap in 8.5 % of the slots */
        s_rng = s_rng * 1103515245u + 12345u;
        const uint32_t r = (s_rng >> 16) % 100u;
        *run_left = r < 80 ? 0 : r < 95 ? 1 : r < 99 ? 3 : 5; /* runs of 1, 2, 4, 6 slots */
        return true;
    }
    return false;
}

static void test_gap_fill_round3_bad_mode(void)
{
    usb_gap_fill_t g;
    uint32_t run_left = 0;
    s_rng = 12345;
    gap_sim_t sim = {.n = 80000, .skip = skip_bad_mode, .ctx = &run_left, .fill_on = false};
    gap_res_t off = run_gap(&g, &sim);
    TEST_ASSERT_TRUE(off.skipped > 700 && off.skipped < 1400); /* 7-14 % of 10000 slots */
    TEST_ASSERT_TRUE(off.level_min < -30 * 48);                /* without the fill: far below empty */

    s_rng = 12345;
    run_left = 0;
    sim.fill_on = true;
    const gap_res_t on = run_gap(&g, &sim);
    TEST_ASSERT_EQUAL_UINT32(off.skipped, on.skipped);
    TEST_ASSERT_EQUAL_UINT32(on.skipped, on.fills);
    TEST_ASSERT_EQUAL_UINT32(0, g.extra);
    TEST_ASSERT_EQUAL_UINT32(0, g.unfilled);
    TEST_ASSERT_TRUE(on.level_min >= 6 * 48); /* 8 ms target: at most ~2 ms of dip */
    printf("  bad mode: %u of 10000 slots empty in %u gaps; FIFO low point %d frames without the fill, %d with it\n",
           (unsigned)on.skipped, (unsigned)g.gaps, (int)off.level_min, (int)on.level_min);
}

/* The ring copy of the last n bytes, with and without the wrap. */
static void test_ring_tail(void)
{
    uint8_t ring[16], out[8];
    for (int i = 0; i < 16; i++) {
        ring[i] = (uint8_t)i;
    }
    usb_ring_tail(ring, 16, 10, out, 4); /* bytes 6..9 */
    TEST_ASSERT_EQUAL_UINT8(6, out[0]);
    TEST_ASSERT_EQUAL_UINT8(9, out[3]);
    usb_ring_tail(ring, 16, 3, out, 6); /* bytes 13, 14, 15, 0, 1, 2 */
    TEST_ASSERT_EQUAL_UINT8(13, out[0]);
    TEST_ASSERT_EQUAL_UINT8(15, out[2]);
    TEST_ASSERT_EQUAL_UINT8(0, out[3]);
    TEST_ASSERT_EQUAL_UINT8(2, out[5]);
    usb_ring_tail(ring, 16, 0, out, 8); /* write index at the start: bytes 8..15 */
    TEST_ASSERT_EQUAL_UINT8(8, out[0]);
    TEST_ASSERT_EQUAL_UINT8(15, out[7]);
    usb_ring_tail(ring, 16, 16 + 5, out, 5); /* an index past depth is taken modulo depth */
    TEST_ASSERT_EQUAL_UINT8(0, out[0]);
    TEST_ASSERT_EQUAL_UINT8(4, out[4]);
}

/* The 16-channel card (ADR-0020): a packet every 250 us = 2 microframes, 12 frames. */
static void test_hs_250us_packets(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, 64u, true, 2); /* 16 ch x 4 B */
    TEST_ASSERT_EQUAL_UINT32(12, st.nominal_frames);
    TEST_ASSERT_EQUAL_UINT32(500, st.late_us);
    uint32_t sof = 1;
    int64_t t = 0;
    for (int i = 0; i < 4001; i++) {
        if (i == 2000) {
            sof = (sof + 2) % st.sof_mod; /* one packet lost */
            t += 250;
            continue;
        }
        usb_rx_stats_packet(&st, (i % 100 == 7 ? 13 : 12) * 64u, sof, t, 0);
        if (i == 0) {
            usb_rx_stats_take(&st, &w);
        }
        sof = (sof + 2) % st.sof_mod;
        t += 250;
    }
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(3999, w.packets);
    TEST_ASSERT_EQUAL_UINT32(1, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(4, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(0, w.isr_late);
    char line[600];
    usb_rx_stats_format(&w, 48000.0, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "packets of 11/12/13 frames: 0/3959/40"));
    TEST_ASSERT_NOT_NULL(strstr(line, "1 of 4000 250 us slots without a packet"));
}

/* The microframe counter near its wrap (a request of 2026-10-26, bench 2026-10-25 step 2: "lost
 * 2047.7 ms"): 250 us packets from 16300 across 16383 -> 0; the handler at 0 reads 16381 (1 before the last one,
 * 16382: the "longest step 16383" of the bench), another one reads 29 before the last (the "16355" of 1024/s2).
 * usb_rx_stats_packet() replaces both by the last number plus the hub's 250 us (the true one here), and usb_slots,
 * fed the returned numbers as usb_audio.c's interrupt does, finds no slot missing and needs no rebase; fed the raw
 * numbers it finds the 8191 slots of the bench line. A real pause of 1.5 s keeps its step. */
static void test_hs_250us_counter_wrap_and_read_back(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, 64u, true, 2);
    usb_slots_t fixed, raw;
    usb_slots_start(&fixed, 2, 16384u, 32);
    usb_slots_start(&raw, 2, 16384u, 32);
    uint32_t sof = 16300;
    int64_t t = 1000;
    for (int i = 0; i < 500; i++) {
        uint32_t read = sof;
        if (i == 42) {
            TEST_ASSERT_EQUAL_UINT32(0, sof); /* the wrap: 16300 + 2 x 42 = 16384 */
            read = 16381;                     /* 1 before the last one (16382) */
        }
        if (i == 300) {
            read = (sof + 16384u - 2u - 29u) % 16384u; /* 29 before the last one */
        }
        const uint32_t used = usb_rx_stats_packet(&st, 12u * 64u, read, t, 0);
        TEST_ASSERT_EQUAL_UINT32(sof, used); /* the true number, read or estimated */
        (void)usb_slots_packet(&fixed, used, 0);
        (void)usb_slots_packet(&raw, read, 0);
        sof = (sof + 2u) % 16384u;
        t += 250;
    }
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(2, w.read_back);
    TEST_ASSERT_EQUAL_UINT32(0, w.caught_up);
    TEST_ASSERT_EQUAL_UINT32(2, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(0, fixed.missing);
    TEST_ASSERT_EQUAL_UINT32(0, fixed.rebases);
    TEST_ASSERT_EQUAL_UINT32(0, fixed.filled + fixed.paused);
    TEST_ASSERT_TRUE(raw.missing >= 8191u); /* the bench's fault, without the estimate */
    const double bus = usb_rx_stats_rate_bus(&w);
    TEST_ASSERT_TRUE(bus > 47999.0 && bus < 48001.0);
    char line[700];
    usb_rx_stats_format(&w, 48000.0, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "(longest step 2, caught up 0, read back 2)"));
    TEST_ASSERT_NOT_NULL(strstr(line, "0 of 499 250 us slots without a packet"));

    /* a real pause: 1.5 s without a packet (12 000 microframes, over half the counter) keeps its step */
    sof = (sof + 12000u) % 16384u;
    t += 1500000;
    TEST_ASSERT_EQUAL_UINT32(sof, usb_rx_stats_packet(&st, 12u * 64u, sof, t, 0));
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(0, w.read_back);
    TEST_ASSERT_EQUAL_UINT32(12002, w.gap_max);
    TEST_ASSERT_EQUAL_UINT32(6000, usb_rx_stats_missed(&w));
    usb_rx_stats_format(&w, 48000.0, line, sizeof line);
    TEST_ASSERT_NULL(strstr(line, "read back")); /* the line keeps its shape when nothing was held */
}

/* The Full-Speed counter (2048 frames of 1 ms): a number read 1 before the last, just after the wrap, is replaced
 * by the hub clock's (0) too; a handler 3 ms late after it rounds to its true frame. */
static void test_fs_counter_read_back(void)
{
    usb_rx_stats_t st, w;
    usb_rx_stats_init(&st, FS_FRAME_BYTES, false, 1);
    uint32_t sof = 2040;
    int64_t t = 0;
    feed(&st, 8, 48, &sof, &t, 1000); /* 2040 .. 2047 */
    TEST_ASSERT_EQUAL_UINT32(0, sof);
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_stats_packet(&st, 48 * FS_FRAME_BYTES, 2046, t + 40, 0));
    TEST_ASSERT_EQUAL_UINT32(2045, usb_rx_stats_packet(&st, 48 * FS_FRAME_BYTES, 2045, t + 1000 * 2045, 0));
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(1, w.read_back);
    TEST_ASSERT_EQUAL_UINT32(2045, w.gap_max); /* a pause of 2.045 s: a real step, kept */
    sof = 2046;
    t += 1000 * 2046;
    feed(&st, 10, 48, &sof, &t, 1000);
    usb_rx_stats_take(&st, &w);
    TEST_ASSERT_EQUAL_UINT32(0, w.read_back);
    TEST_ASSERT_EQUAL_UINT32(0, usb_rx_stats_missed(&w));
    TEST_ASSERT_EQUAL_UINT32(1, w.gap_max);
}

/* 250 us with the lock: the host in every other microframe, always one parity; TinyUSB's "next
 * microframe" is the other. Wrong start parity: one flip, then every packet. */
static void test_parity_lock_250us_wrong_start(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 1, .host_phase = 0, .n = 8000, .interval = 2};
    const uint32_t got = run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(1, l.flips_dropped);
    TEST_ASSERT_EQUAL_UINT32(1, missed);
    TEST_ASSERT_EQUAL_UINT32(3999, got);
    TEST_ASSERT_EQUAL_UINT32(0, l.parity);
    char line[300];
    usb_iso_lock_t zero;
    memset(&zero, 0, sizeof zero);
    usb_iso_lock_format(&l, &zero, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "; 250 us parity locked 0:"));
}

/* The question of ADR-0020 experiment 2: every handler runs into the empty microframe after its packet.
 * With the lock it still arms the host's parity before the next packet: nothing lost. At 125 us
 * (TinyUSB alone, the 8-channel card's old setting) each such handler cost the next packet. */
static void test_parity_lock_250us_late_handlers_lose_nothing(void)
{
    usb_iso_lock_t l;
    uint32_t missed, first;
    const lock_sim_t sim = {.armed = 0, .host_phase = 0, .n = 8000, .interval = 2, .late_every = 1};
    const uint32_t got = run_lock(&l, &sim, &missed, &first);
    TEST_ASSERT_EQUAL_UINT32(0, missed);
    TEST_ASSERT_EQUAL_UINT32(4000, got);
    TEST_ASSERT_EQUAL_UINT32(0, l.flips_dropped + l.flips_timeout + l.rearms);

    /* 125 us, TinyUSB alone: a packet in every microframe, every 4th handler one microframe late. While
     * the handler has not run the endpoint is off, and the late one arms "the next microframe" from
     * where it runs: the packet in between is lost. */
    uint32_t got125 = 0, lost125 = 0, handled = 0;
    bool enabled = true;
    unsigned armed = 1;
    uint32_t pending_uf = 0;
    for (uint32_t uf = 1; uf <= 8000; uf++) {
        if (pending_uf && uf >= pending_uf) {
            enabled = true;
            armed = (uf + 1) & 1u;
            pending_uf = 0;
        }
        if (enabled && (uf & 1u) == armed) {
            got125++;
            enabled = false;
            handled++;
            if (handled % 4 == 0) {
                pending_uf = uf + 1;
            } else {
                enabled = true;
                armed = (uf + 1) & 1u;
            }
        } else {
            lost125++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(8000, got125 + lost125);
    TEST_ASSERT_TRUE(lost125 >= 1500); /* one in five: the bench's 17-21 % */

    /* The limit at 250 us: a handler that ends after the next packet's microframe loses it. */
    const lock_sim_t late3 = {.armed = 0, .host_phase = 0, .n = 8000, .interval = 2, .late_every = 1, .late_by = 3};
    run_lock(&l, &late3, &missed, &first);
    TEST_ASSERT_TRUE(missed >= 1000);
}

/* Gap fill with 250 us slots: 12 frames each, at most 32 slots (8 ms) per gap. */
static void test_gap_fill_250us_slots(void)
{
    usb_gap_fill_t g;
    usb_gap_start(&g, 0, 2, 16384);
    TEST_ASSERT_EQUAL_UINT32(32, g.max_fill);
    usb_gap_start(&g, 0, 8, 16384);
    TEST_ASSERT_EQUAL_UINT32(8, g.max_fill); /* the 1 ms card unchanged */
    usb_gap_start(&g, 0, 2, 16384);
    uint32_t fills = 0;
    for (uint32_t uf = 1; uf <= 400; uf++) {
        const bool sent = uf % 2 == 0 && !(uf >= 200 && uf < 206); /* 3 packets missing */
        if (sent) {
            usb_gap_packet(&g, uf);
        }
        fills += usb_gap_tick(&g, uf, false);
    }
    TEST_ASSERT_EQUAL_UINT32(3, fills);
    TEST_ASSERT_EQUAL_UINT32(1, g.gaps);
    TEST_ASSERT_EQUAL_UINT32(0, g.extra + g.unfilled + g.capped);
}

void run_usb_pattern24_tests(void);
void run_usb_ring_tests(void);
void run_usb_slots_wiring_tests(void);
void run_usb_conceal_tests(void);

void run_usb_audio_tests(void)
{
    RUN_TEST(test_hs_250us_packets);
    RUN_TEST(test_hs_250us_counter_wrap_and_read_back);
    RUN_TEST(test_fs_counter_read_back);
    RUN_TEST(test_parity_lock_250us_wrong_start);
    RUN_TEST(test_parity_lock_250us_late_handlers_lose_nothing);
    RUN_TEST(test_gap_fill_250us_slots);
    run_usb_pattern24_tests();
    run_usb_ring_tests();
    run_usb_slots_wiring_tests();
    run_usb_conceal_tests();
    RUN_TEST(test_gap_fill_one_slot);
    RUN_TEST(test_gap_fill_runs_and_the_limit);
    RUN_TEST(test_gap_fill_late_handler_is_not_a_gap);
    RUN_TEST(test_gap_fill_waits_while_a_packet_is_pending);
    RUN_TEST(test_gap_fill_later_host_phase_costs_one_extra_ms);
    RUN_TEST(test_gap_fill_round3_bad_mode);
    RUN_TEST(test_ring_tail);
    RUN_TEST(test_hs_1ms_packets);
    RUN_TEST(test_parity_lock_wrong_start_flips_on_the_first_drop);
    RUN_TEST(test_parity_lock_right_start_never_flips);
    RUN_TEST(test_parity_lock_host_pause_costs_only_the_pause);
    RUN_TEST(test_parity_lock_host_phase_shift);
    RUN_TEST(test_parity_lock_rearms_an_endpoint_left_off);
    RUN_TEST(test_parity_lock_timeout_without_flags);
    RUN_TEST(test_without_the_lock_nothing_arrives);
    RUN_TEST(test_init_high_and_full_speed);
    RUN_TEST(test_hs_exact_48k_one_second);
    RUN_TEST(test_hs_host_follows_plus_half_percent);
    RUN_TEST(test_hs_lost_packets);
    RUN_TEST(test_hs_late_handler_catches_up);
    RUN_TEST(test_fs_card);
    RUN_TEST(test_sizes_flags_and_feedback);
    RUN_TEST(test_format_truncates_safely);
}
