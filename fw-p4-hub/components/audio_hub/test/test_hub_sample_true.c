/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Is the USB input sample-true? (2026-10-09, p4-audio/sample-true; docs/runbooks/p4-audio-usb-input.md section 10)
 *
 * our night measurements on the 16-channel kit: the music on USB 1, recorded as phone stream 1's raw Opus
 * packets, aligned with the source only with a drift of -765 ppm, and the Lab tablet saw the film's 1-second
 * markers 0.8 ms early every second (-812 ppm), while audio_hub's 5 s line said 0 gaps, 0 trims. This model
 * follows every frame from the laptop to the hub's block, at the resolution of the USB microframe (125 us), with
 * the real code on the way: p4-usb's gap fill (usb_gap_tick(), usb_gap_packet(), usb_ring_tail() of
 * usb_rx_stats.c), the 16-channel card's ring (usb_ring.c), usb_slots.c (common/components/usb_fb, the fix),
 * hub_input.c (the state machine, the catch-up trim and its splice, the fades, the block positions) and hub_fb.c
 * (the feedback). Each frame carries its index in the laptop's audio, so a block's frames show every frame
 * dropped or repeated on the way.
 *
 * The model:
 *   - the laptop sends a packet every interval microframes (2 = 250 us for the 16-channel card, 8 = 1 ms for the
 *     8-channel one) with 11/12/13 (47/48/49) frames as the feedback asks (it follows the value with a time
 *     constant, host_tau_s); in its "bad mode" it leaves a slot empty and drops that audio (bench round 3);
 *   - the OUT endpoint takes one packet and is armed again only by the USB interrupt's handler; a packet that
 *     comes while it is not armed is lost (the controller drops it): what a late interrupt costs;
 *   - the interrupt runs at the end of each microframe, now and then one microframe late, and sometimes not for
 *     a few microframes (a block): kit-like rates give about 3 lost packets a second, as on 2026-10-09;
 *   - its handler puts the packet into TinyUSB's FIFO (10.7 ms on the 16-channel card, 32 ms on the 8-channel
 *     one; a full FIFO overwrites its oldest frames), then usb_audio.c's tud_audio_rx_done_isr() steps run, and
 *     the feedback packet's tick (usb_gap_tick(), at most once per run of the interrupt);
 *   - the audio task reads a block every 5 ms of the I2S clock, now and then late (a slow block) and then early
 *     (the catch-up), as audio_hub.c's read_input() does: hub_input_block(), the read (through the ring on the
 *     16-channel card), the trim's splice, hub_input_take_pos(), the fades, the feedback.
 * Every frame read is checked against the next index expected: higher = frames dropped before the hub took
 * them, lower = a repeated frame (a fill's copy). A fill that covers a lost packet repeats as many frames as were
 * lost, so the content's timeline (dropped - repeated) stays exact: that is "sample-true". The trim's skipped
 * frames are dropped on purpose and counted by hub_input (its trims).
 */
#include "hub_fb.h"
#include "hub_input.h"
#include "unity.h"
#include "usb_ring.h"
#include "usb_rx_stats.h"
#include "usb_slots.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define UF_PER_S    8000u
#define BLOCK       240u
#define RATE        48000u
#define UF_PER_BLK  40u     /* 5 ms */
#define FRAME_B     4u      /* the model's wire frame: 4 bytes (the index) */
#define TUSB_MAX    1536u   /* frames: 32 ms of the 8-channel card */
#define RING_FRAMES 2304u   /* 48 ms: UA_RING_FRAMES */

typedef struct {
    bool wide;              /* the 16-channel card: 250 us packets, the ring, 32-bit samples; else 8 channels */
    bool tick_fill;         /* p4-usb's gap fill (CONFIG_HUB_USB_GAP_FILL): usb_gap_tick() at the feedback ticks */
    bool slots_fill;        /* usb_slots_packet() at each packet (the fix) */
    bool trim;              /* the cushion's catch-up trim (CONFIG_AUDIO_HUB_USB_CUSHION) */
    bool old_fb;            /* the feedback controller before 2026-10-09 */
    uint32_t target_ms;
    uint32_t seconds;
    float host_tau_s;       /* the laptop follows the feedback with this time constant */
    float host_ppm;         /* the laptop's clock against the hub's */
    /* per million microframes / slots / blocks */
    uint32_t isr_late1;     /* the interrupt runs one microframe late */
    uint32_t isr_block;     /* the interrupt does not run for isr_block_min..max microframes */
    uint32_t isr_block_min, isr_block_max;
    uint32_t host_skip;     /* the laptop leaves a slot empty and drops its audio (per slot) */
    uint32_t task_late;     /* a block read up to task_late_max microframes late (per block) */
    uint32_t task_late_max;
    uint32_t seed;
} chain_cfg_t;

typedef struct {
    /* the content */
    uint64_t frames_read;   /* frames the hub took (read + trimmed) */
    uint64_t dropped;       /* frames that never reached the hub (the index jumped) */
    uint64_t repeated;      /* frames that came twice (the fills' copies) */
    uint64_t trimmed;       /* frames the trim skipped (counted by hub_input) */
    int64_t net;            /* dropped - repeated: the timeline's error nobody counts (the trim's frames are counted
                               by hub_input), at the end */
    int64_t net_min, net_max; /* ... over the run, from 2 s on */
    /* the way */
    uint32_t lost_packets;  /* packets the endpoint was not armed for */
    uint64_t lost_frames;
    uint32_t host_skips;    /* slots the laptop left empty */
    uint64_t host_skip_frames;
    uint64_t overflow;      /* frames TinyUSB's full FIFO overwrote */
    uint32_t tick_fills, slots_fills; /* slots concealed by each */
    uint32_t isr_blocks;
    /* the hub */
    uint32_t trims, dry_blocks, underruns;
    bool pos_ok;            /* hub_input_take_pos() matched the frames taken in every block */
    /* the feedback, from 10 s on */
    float fb_min, fb_max;   /* Hz */
    int32_t ppm_min, ppm_max; /* hub_input's received rate per 5 s window */
    int32_t host_ppm_min, host_ppm_max; /* what the laptop sent per 5 s (usb_audio's "USB in" line) */
    uint32_t windows;
    uint32_t level_min, level_max; /* frames after the read */
} chain_res_t;

static struct {
    chain_cfg_t c;
    chain_res_t r;
    uint32_t lcg;
    uint64_t uf;
    uint32_t interval, nominal, tusb_cap;
    /* the laptop */
    double fb_seen, acc;
    uint32_t produced;
    /* the endpoint and the interrupt */
    bool armed, pending, fb_done;
    uint32_t pend_n, pend_idx0;
    uint64_t isr_free_at;
    /* TinyUSB's FIFO: a byte ring of wire frames, as tu_fifo with item size 1 */
    uint8_t tbuf[TUSB_MAX * FRAME_B];
    uint32_t t_wr, t_cnt;   /* bytes */
    usb_ring_t ring;
    uint8_t ringbuf[RING_FRAMES * FRAME_B];
    usb_gap_fill_t gap;
    usb_slots_t slots;
    uint8_t fill[64 * FRAME_B];
    /* the hub */
    hub_input_t in;
    hub_fb_t fb;
    float o_err, o_integ;   /* the controller before 2026-10-09 */
    float fb_hz;            /* what the feedback endpoint says */
    uint32_t block_no;
    uint64_t next_read_uf;
    uint64_t taken;         /* frames taken from the FIFO (for hub_input_take_pos()) */
    int32_t blk32[BLOCK], ahead32[BLOCK];
    int16_t blk16[BLOCK * 2], ahead16[BLOCK * 2];
    uint32_t next;          /* the index expected next */
    bool next_set;
} ch;

static uint32_t rnd(void)
{
    ch.lcg = ch.lcg * 1664525u + 1013904223u;
    return ch.lcg >> 8;
}

static bool chance(uint32_t per_million)
{
    return per_million && rnd() % 1000000u < per_million;
}

/* ---- TinyUSB's FIFO ---- */

static uint32_t tusb_depth(void)
{
    return ch.tusb_cap * FRAME_B;
}

static void tusb_write(const uint8_t *src, uint32_t bytes)
{
    const uint32_t depth = tusb_depth();
    for (uint32_t i = 0; i < bytes; i++) {
        ch.tbuf[ch.t_wr] = src[i];
        ch.t_wr = (ch.t_wr + 1) % depth;
    }
    ch.t_cnt += bytes;
    if (ch.t_cnt > depth) { /* overwritable: the oldest bytes are gone */
        ch.r.overflow += (ch.t_cnt - depth) / FRAME_B;
        ch.t_cnt = depth;
    }
}

static uint32_t tusb_read(uint8_t *dst, uint32_t bytes)
{
    const uint32_t depth = tusb_depth();
    if (bytes > ch.t_cnt) {
        bytes = ch.t_cnt;
    }
    uint32_t rd = (ch.t_wr + depth - ch.t_cnt) % depth;
    for (uint32_t i = 0; i < bytes; i++) {
        dst[i] = ch.tbuf[rd];
        rd = (rd + 1) % depth;
    }
    ch.t_cnt -= bytes;
    return bytes;
}

static uint32_t tusb_src(void *ctx, void *dst, uint32_t bytes)
{
    (void)ctx;
    return tusb_read((uint8_t *)dst, bytes);
}

/* usb_audio.c's gap_fill(): n copies of the last nominal packet written, while they fit. */
static void gap_fill(uint32_t n)
{
    const uint32_t bytes = ch.nominal * FRAME_B;
    usb_ring_tail(ch.tbuf, tusb_depth(), ch.t_wr, ch.fill, bytes);
    for (uint32_t i = 0; i < n && tusb_depth() - ch.t_cnt >= bytes; i++) {
        tusb_write(ch.fill, bytes);
    }
}

/* ---- the USB interrupt ---- */

static void isr_run(uint64_t u)
{
    const uint32_t sof = (uint32_t)(u % 16384u);
    if (ch.pending) {
        uint8_t pkt[64 * FRAME_B]; /* 49 frames at most (1 ms at 49 kHz) */
        for (uint32_t i = 0; i < ch.pend_n; i++) {
            const uint32_t idx = ch.pend_idx0 + i;
            memcpy(&pkt[i * FRAME_B], &idx, FRAME_B);
        }
        tusb_write(pkt, ch.pend_n * FRAME_B);
        ch.pending = false;
        ch.armed = true; /* audiod_rx_xfer_isr() arms the next transfer, then calls tud_audio_rx_done_isr() */
        if (ch.c.tick_fill) {
            usb_gap_packet(&ch.gap, sof);
        }
        if (ch.c.slots_fill) {
            const uint32_t n = usb_slots_packet(&ch.slots, sof, ch.c.tick_fill ? ch.gap.fills : 0u);
            if (n) {
                gap_fill(n);
            }
        }
    }
    if (ch.fb_done) {
        ch.fb_done = false;
        if (ch.c.tick_fill) {
            const uint32_t n = usb_gap_tick(&ch.gap, sof, ch.pending);
            if (n) {
                gap_fill(n);
            }
        }
    }
}

/* ---- the laptop ---- */

static void host_slot(void)
{
    ch.acc += ch.fb_seen * (1.0 + ch.c.host_ppm * 1e-6) * ch.interval / UF_PER_S;
    uint32_t n = (uint32_t)ch.acc;
    n = n < ch.nominal - 1 ? ch.nominal - 1 : n > ch.nominal + 1 ? ch.nominal + 1 : n;
    ch.acc -= n;
    const uint32_t idx0 = ch.produced;
    ch.produced += n;
    if (chance(ch.c.host_skip)) {
        ch.r.host_skips++;
        ch.r.host_skip_frames += n;
        return;
    }
    if (!ch.armed) {
        ch.r.lost_packets++;
        ch.r.lost_frames += n;
        return;
    }
    ch.armed = false;
    ch.pending = true;
    ch.pend_n = n;
    ch.pend_idx0 = idx0;
}

/* ---- the hub ---- */

static void account(uint32_t idx, bool trimmed)
{
    ch.r.frames_read++;
    if (trimmed) {
        ch.r.trimmed++;
    }
    if (!ch.next_set) {
        ch.next_set = true;
        ch.next = idx + 1;
        return;
    }
    if (idx >= ch.next) {
        ch.r.dropped += idx - ch.next;
        ch.next = idx + 1;
    } else {
        ch.r.repeated++;
    }
}

static size_t in_avail(void)
{
    if (ch.c.wide) { /* usb_audio.c's wire_frames(): TinyUSB's frames into the ring first */
        usb_ring_fill(&ch.ring, ch.t_cnt / FRAME_B, tusb_src, NULL);
        return ((size_t)usb_ring_frames(&ch.ring) + ch.t_cnt / FRAME_B) * FRAME_B;
    }
    return ch.t_cnt / FRAME_B * FRAME_B;
}

/* n frames into the block buffer (or the trim's ahead buffer), as usb_audio_read*() hands them over. */
static uint32_t in_read(uint32_t n, bool ahead, bool trimmed)
{
    uint32_t idx[BLOCK];
    uint32_t got = 0;
    if (ch.c.wide) { /* wire_read() */
        (void)in_avail();
        got = usb_ring_take(&ch.ring, idx, n);
        if (got < n) {
            (void)in_avail();
            got += usb_ring_take(&ch.ring, idx + got, n - got);
        }
    } else {
        got = tusb_read((uint8_t *)idx, n * FRAME_B) / FRAME_B;
    }
    for (uint32_t i = 0; i < got; i++) {
        account(idx[i], trimmed);
        if (ch.c.wide) { /* 24 bits MSB-justified, as usb_pcm_keep24() leaves them */
            (ahead ? ch.ahead32 : ch.blk32)[i] = (int32_t)((idx[i] & 0xFFFFFFu) << 8);
        } else { /* two 16-bit channels */
            int16_t *b = ahead ? ch.ahead16 : ch.blk16;
            b[i * 2] = (int16_t)(idx[i] & 0xFFFFu);
            b[i * 2 + 1] = (int16_t)(idx[i] >> 16);
        }
    }
    return got;
}

/* The controller audio_hub had until 2026-10-09 (test_hub_cushion.c's old_fb_update() plus the boost). */
static float old_fb_update(uint32_t level, uint32_t target, float boost)
{
    const float err = (float)target - (float)level;
    ch.o_err += 0.05f * (err - ch.o_err);
    ch.o_integ += 0.002f * ch.o_err;
    ch.o_integ = ch.o_integ > 240.0f ? 240.0f : ch.o_integ < -240.0f ? -240.0f : ch.o_integ;
    const float hi = boost > 240.0f && ch.o_err > 0 ? boost : 240.0f;
    const float adj = 0.5f * ch.o_err + ch.o_integ;
    return adj > hi ? hi : adj < -240.0f ? -240.0f : adj;
}

static bool settled(void)
{
    return ch.uf >= 10u * UF_PER_S;
}

/* One block of audio_hub.c's audio task: the level after the last one, then read_input(). */
static void hub_block(void)
{
    size_t avail = in_avail();
    hub_input_level(&ch.in, avail);
    hub_input_rate_t rate;
    if (hub_input_take_rate(&ch.in, &rate) && settled()) {
        ch.r.windows++;
        ch.r.ppm_min = rate.ppm < ch.r.ppm_min ? rate.ppm : ch.r.ppm_min;
        ch.r.ppm_max = rate.ppm > ch.r.ppm_max ? rate.ppm : ch.r.ppm_max;
    }
    hub_input_step_t s = hub_input_block(&ch.in, true, avail);
    if (s.new_stream) {
        hub_fb_reset(&ch.fb);
        ch.o_err = ch.o_integ = 0;
    }
    const uint32_t frames = s.read_bytes ? in_read((uint32_t)(s.read_bytes / FRAME_B), false, false) : 0;
    uint32_t skipped = 0;
    if (s.skip_bytes && frames == BLOCK) {
        skipped = in_read((uint32_t)(s.skip_bytes / FRAME_B), true, true);
        if (skipped && ch.c.wide) {
            hub_input_splice32(ch.blk32, frames, ch.ahead32, skipped, 1);
        } else if (skipped) {
            hub_input_splice(ch.blk16, frames, ch.ahead16, skipped, 2);
        }
    }
    hub_input_pos_t pos;
    hub_input_take_pos(&ch.in, frames, skipped, &pos);
    if (pos.running && pos.pos != ch.taken) {
        ch.r.pos_ok = false;
    }
    ch.taken += (uint64_t)frames + skipped;
    const uint32_t fade = frames < HUB_INPUT_FADE_FRAMES ? frames : HUB_INPUT_FADE_FRAMES;
    if (ch.c.wide) {
        if (s.fade_in && fade) {
            hub_input_fade32(ch.blk32, fade, 1, true);
        }
        if (s.fade_out && fade) {
            hub_input_fade32(ch.blk32 + frames - fade, fade, 1, false);
        }
    } else {
        if (s.fade_in && fade) {
            hub_input_fade(ch.blk16, fade, 2, true);
        }
        if (s.fade_out && fade) {
            hub_input_fade(ch.blk16 + (size_t)(frames - fade) * 2, fade, 2, false);
        }
    }
    if (ch.in.last_dry) {
        ch.r.dry_blocks++;
    }
    if (s.update_feedback) {
        const uint32_t level = (uint32_t)(in_avail() / FRAME_B);
        const uint32_t target = ch.in.target_bytes / FRAME_B;
        const float adj = ch.c.old_fb ? old_fb_update(level, target, 900.0f) : hub_fb_update(&ch.fb, level, target);
        ch.fb_hz = (float)RATE + adj;
        if (settled()) {
            ch.r.fb_min = ch.fb_hz < ch.r.fb_min ? ch.fb_hz : ch.r.fb_min;
            ch.r.fb_max = ch.fb_hz > ch.r.fb_max ? ch.fb_hz : ch.r.fb_max;
            ch.r.level_min = level < ch.r.level_min ? level : ch.r.level_min;
            ch.r.level_max = level > ch.r.level_max ? level : ch.r.level_max;
        }
    }
    if (ch.uf >= 2u * UF_PER_S) {
        const int64_t net = (int64_t)ch.r.dropped - (int64_t)ch.r.repeated;
        ch.r.net_min = net < ch.r.net_min ? net : ch.r.net_min;
        ch.r.net_max = net > ch.r.net_max ? net : ch.r.net_max;
    }
    /* the next block: 5 ms of the I2S clock later, now and then late (then the one after is early) */
    ch.block_no++;
    uint64_t at = (uint64_t)ch.block_no * UF_PER_BLK + rnd() % 3u;
    if (chance(ch.c.task_late)) {
        at += rnd() % (ch.c.task_late_max + 1u);
    }
    ch.next_read_uf = at > ch.uf + 1 ? at : ch.uf + 1;
}

static void chain_run(const chain_cfg_t *cfg, chain_res_t *out)
{
    memset(&ch, 0, sizeof ch);
    ch.c = *cfg;
    ch.lcg = cfg->seed ? cfg->seed : 1;
    ch.interval = cfg->wide ? 2u : 8u;
    ch.nominal = RATE / UF_PER_S * ch.interval;
    ch.tusb_cap = cfg->wide ? 512u : TUSB_MAX; /* 10.7 ms of 64-byte frames; 32 ms of 16-byte ones */
    ch.fb_seen = RATE;
    ch.fb_hz = RATE;
    ch.armed = true;
    ch.r.pos_ok = true;
    ch.r.fb_min = 1e9f;
    ch.r.fb_max = 0;
    ch.r.ppm_min = INT32_MAX;
    ch.r.ppm_max = INT32_MIN;
    ch.r.level_min = UINT32_MAX;
    ch.r.net_min = INT64_MAX;
    ch.r.net_max = INT64_MIN;
    ch.r.host_ppm_min = INT32_MAX;
    ch.r.host_ppm_max = INT32_MIN;
    uint32_t sent0 = 0;
    usb_ring_init(&ch.ring, ch.ringbuf, RING_FRAMES, FRAME_B);
    usb_gap_start(&ch.gap, 0, ch.interval, 16384u);
    usb_slots_start(&ch.slots, ch.interval, 16384u, 8u * 8u / ch.interval);
    hub_fb_init(&ch.fb, 900.0f);
    hub_input_init(&ch.in, FRAME_B, BLOCK, cfg->target_ms * (RATE / 1000u) * FRAME_B, RATE);
    if (cfg->trim) {
        hub_input_set_trim(&ch.in, BLOCK * FRAME_B, HUB_INPUT_TRIM_HOLD_BLOCKS, 2u * BLOCK * FRAME_B);
    }
    const double follow = 1.0 / ((double)cfg->host_tau_s * UF_PER_S + 1.0);
    const uint64_t end = (uint64_t)cfg->seconds * UF_PER_S;
    for (ch.uf = 0; ch.uf < end; ch.uf++) {
        const uint64_t u = ch.uf;
        if (u >= ch.isr_free_at && u == ch.isr_free_at && u > 0) {
            isr_run(u); /* a delayed interrupt runs at the start of the microframe */
        }
        if (u % ch.interval == 0) {
            host_slot();
        }
        ch.fb_done = true; /* the laptop reads the feedback every microframe */
        ch.fb_seen += ((double)ch.fb_hz - ch.fb_seen) * follow;
        if (u >= ch.isr_free_at) {
            if (chance(cfg->isr_block)) {
                const uint32_t span = cfg->isr_block_max - cfg->isr_block_min + 1u;
                ch.isr_free_at = u + cfg->isr_block_min + rnd() % span;
                ch.r.isr_blocks++;
            } else if (chance(cfg->isr_late1)) {
                ch.isr_free_at = u + 1;
            } else {
                isr_run(u);
            }
        }
        while (ch.next_read_uf <= u) {
            hub_block();
        }
        if ((u + 1) % (5u * UF_PER_S) == 0) {
            const int32_t p = (int32_t)(((int64_t)(ch.produced - sent0) - 5 * (int64_t)RATE) * 1000000 / (5 * (int64_t)RATE));
            sent0 = ch.produced;
            if (settled()) {
                ch.r.host_ppm_min = p < ch.r.host_ppm_min ? p : ch.r.host_ppm_min;
                ch.r.host_ppm_max = p > ch.r.host_ppm_max ? p : ch.r.host_ppm_max;
            }
        }
    }
    ch.r.net = (int64_t)ch.r.dropped - (int64_t)ch.r.repeated;
    ch.r.tick_fills = ch.gap.fills;
    ch.r.slots_fills = ch.slots.filled;
    ch.r.trims = ch.in.trims;
    ch.r.underruns = ch.in.underruns;
    *out = ch.r;
}

static void report(const char *name, const chain_res_t *r, uint32_t seconds)
{
    const double ppm = -(double)(r->net + (int64_t)r->trimmed) * 1e6 / ((double)seconds * RATE);
    printf("%s: %" PRIu64 " frames read; dropped %" PRIu64 ", repeated %" PRIu64 ", trimmed %" PRIu64
           ": uncounted %+" PRId64 " frames (range %+" PRId64 "..%+" PRId64 "), the film %+.0f ppm | lost packets %"
           PRIu32 " (%" PRIu64 " frames), laptop skips %" PRIu32 ", overflow %" PRIu64 " | fills tick %" PRIu32
           ", slots %" PRIu32 " | trims %" PRIu32 ", dry blocks %" PRIu32 " | fb %.1f..%.1f Hz, received %+" PRId32
           "..%+" PRId32 " ppm per 5 s (%" PRIu32 " windows; sent %+" PRId32 "..%+" PRId32 "), level %" PRIu32
           "..%" PRIu32 " frames after the read\n",
           name, r->frames_read, r->dropped, r->repeated, r->trimmed, r->net, r->net_min, r->net_max, ppm,
           r->lost_packets, r->lost_frames, r->host_skips, r->overflow, r->tick_fills, r->slots_fills, r->trims,
           r->dry_blocks, (double)r->fb_min, (double)r->fb_max, r->ppm_min, r->ppm_max, r->windows, r->host_ppm_min,
           r->host_ppm_max, r->level_min, r->level_max);
}

/* What the hub's side owes: every index jump is a frame lost before the hub (at the endpoint, by the laptop, or
 * overwritten in TinyUSB's full FIFO), every repeated frame is a fill's copy. Nothing is dropped or repeated on
 * the way from the FIFO to the block. */
static void assert_hub_side_exact(const chain_res_t *r)
{
    TEST_ASSERT_EQUAL_UINT64(r->lost_frames + r->host_skip_frames + r->overflow, r->dropped);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)(r->tick_fills + r->slots_fills) * ch.nominal, r->repeated);
    TEST_ASSERT_TRUE(r->pos_ok);
}

/* The 16-channel kit of 2026-10-09 (usb16: concealment, the 16 ms cushion with its trim, the boost): the
 * interrupt late by a microframe about 5 % of the time and blocked for 250-500 us about 3.5 times a second;
 * a laptop 20 ppm off. */
static chain_cfg_t kit16(void)
{
    return (chain_cfg_t){
        .wide = true, .tick_fill = true, .trim = true, .target_ms = 16, .seconds = 120, .host_tau_s = 0.05f,
        .host_ppm = -20.0f, .isr_late1 = 50000, .isr_block = 650, .isr_block_min = 2, .isr_block_max = 4,
        .task_late = 20000, .task_late_max = 36, .seed = 20261009,
    };
}

/* ---- the tests ---- */

/* Nothing in the way: every frame arrives, the hub takes each one once, in order. */
static void test_clean_input_is_sample_true(void)
{
    chain_cfg_t c = kit16();
    c.isr_late1 = 0;
    c.isr_block = 0;
    c.seconds = 60;
    chain_res_t r;
    chain_run(&c, &r);
    report("clean 16ch", &r, c.seconds);
    TEST_ASSERT_EQUAL_UINT64(0, r.dropped);
    TEST_ASSERT_EQUAL_UINT64(0, r.repeated);
    TEST_ASSERT_EQUAL_UINT32(0, r.trims);
    TEST_ASSERT_EQUAL_UINT32(0, r.dry_blocks);
    TEST_ASSERT_TRUE(r.pos_ok);
    TEST_ASSERT_TRUE(r.frames_read > (uint64_t)(c.seconds - 1u) * RATE);
}

/* The finding: with the interrupt as on the kit, packets are lost at the endpoint, p4-usb's tick never fills one,
 * and the film's audio loses exactly those frames: the hub's side (ring, hub_input, its 5 s line) adds and hides
 * nothing else, and the FIFO's level holds (the feedback asks the laptop for more), so no counter of the hub
 * shows it. */
static void test_kit_interrupts_lose_packets_unseen(void)
{
    chain_cfg_t c = kit16();
    chain_res_t r;
    chain_run(&c, &r);
    report("kit 16ch, today's gap fill", &r, c.seconds);
    TEST_ASSERT_TRUE(r.lost_packets > 2u * c.seconds); /* about 3 a second, as on the kit */
    TEST_ASSERT_TRUE(r.lost_packets < 5u * c.seconds);
    TEST_ASSERT_EQUAL_UINT32(0, r.tick_fills);
    assert_hub_side_exact(&r); /* every frame missing was lost at the endpoint */
    TEST_ASSERT_EQUAL_UINT32(0, r.trims);
    TEST_ASSERT_EQUAL_UINT32(0, r.dry_blocks);
    TEST_ASSERT_EQUAL_UINT64(0, r.overflow);
    const double ppm = -(double)r.net * 1e6 / ((double)c.seconds * RATE);
    TEST_ASSERT_TRUE(ppm < -500.0 && ppm > -1000.0); /* the kit: -743 ppm of the slots, -765 / -812 measured */
}

/* The fix: usb_slots counts the lost packets at the next handlers and usb_audio conceals each one with a copy;
 * the timeline is exact again (a concealed packet is repeated audio, as for the laptop's empty slots). */
static void test_kit_interrupts_with_usb_slots_are_sample_true(void)
{
    chain_cfg_t c = kit16();
    c.slots_fill = true;
    chain_res_t r;
    chain_run(&c, &r);
    report("kit 16ch, usb_slots", &r, c.seconds);
    TEST_ASSERT_TRUE(r.lost_packets > 2u * c.seconds);
    TEST_ASSERT_EQUAL_UINT32(r.lost_packets, r.slots_fills + r.tick_fills);
    /* each fill repeats one nominal packet (12 frames) for a lost one of 11-13 */
    TEST_ASSERT_INT64_WITHIN((int64_t)r.lost_packets / 4 + 13, 0, r.net);
    TEST_ASSERT_TRUE(r.net_max - r.net_min <= 4 * 13); /* never more than a few packets out of place */
    TEST_ASSERT_EQUAL_UINT32(0, r.trims);
    TEST_ASSERT_EQUAL_UINT32(0, r.dry_blocks);
    TEST_ASSERT_TRUE(r.pos_ok);
}

/* The laptop's bad mode (it leaves slots empty and drops their audio) with an interrupt on time: p4-usb's tick
 * fills them while they are overdue, usb_slots adds nothing (no double fill); with both kinds of loss together the
 * two fills share the work. */
static void test_laptop_gaps_tick_and_slots_share(void)
{
    chain_cfg_t c = kit16();
    c.isr_late1 = 0;
    c.isr_block = 0;
    c.host_skip = 3000; /* 0.3 % of the slots */
    c.slots_fill = true;
    c.seconds = 60;
    chain_res_t r;
    chain_run(&c, &r);
    report("laptop gaps 16ch, tick + usb_slots", &r, c.seconds);
    TEST_ASSERT_TRUE(r.host_skips > 300u);
    TEST_ASSERT_EQUAL_UINT32(r.host_skips, r.tick_fills);
    TEST_ASSERT_EQUAL_UINT32(0, r.slots_fills);
    TEST_ASSERT_INT64_WITHIN((int64_t)r.host_skips / 4 + 13, 0, r.net);
    c = kit16();
    c.host_skip = 3000;
    c.slots_fill = true;
    c.seconds = 60;
    chain_run(&c, &r);
    report("laptop gaps + kit interrupts 16ch", &r, c.seconds);
    TEST_ASSERT_EQUAL_UINT32(r.host_skips + r.lost_packets, r.tick_fills + r.slots_fills);
    TEST_ASSERT_INT64_WITHIN((int64_t)(r.host_skips + r.lost_packets) / 4 + 13, 0, r.net);
}

/* The 8-channel card (1 ms packets, 16-bit, no ring): an interrupt has 1 ms before the next packet, so only
 * blocks of 1 ms or more cost a packet; usb_slots conceals those too. */
static void test_eight_channel_path(void)
{
    chain_cfg_t c = kit16();
    c.wide = false;
    c.isr_block = 60;
    c.isr_block_min = 9;
    c.isr_block_max = 12;
    c.seconds = 60;
    chain_res_t r;
    chain_run(&c, &r);
    report("8ch, today's gap fill", &r, c.seconds);
    TEST_ASSERT_TRUE(r.lost_packets > 0);
    assert_hub_side_exact(&r);
    c.slots_fill = true;
    chain_run(&c, &r);
    report("8ch, usb_slots", &r, c.seconds);
    TEST_ASSERT_EQUAL_UINT32(r.lost_packets, r.slots_fills + r.tick_fills);
    TEST_ASSERT_INT64_WITHIN((int64_t)r.lost_packets + 49, 0, r.net);
    TEST_ASSERT_TRUE(r.pos_ok);
}

/* The trim drops frames on purpose: a laptop faster than the feedback can slow (0.8 % against its -0.5 %) fills
 * the FIFO, and the trim skips the excess. Every frame it skips is counted by hub_input, nothing else is dropped. */
static void test_trim_is_the_only_drop_and_it_is_counted(void)
{
    chain_cfg_t c = kit16();
    c.isr_late1 = 0;
    c.isr_block = 0;
    c.host_ppm = 8000.0f; /* beyond the feedback's -240 Hz (-5000 ppm) */
    c.seconds = 30;
    chain_res_t r;
    chain_run(&c, &r);
    report("fast laptop 16ch, trim", &r, c.seconds);
    TEST_ASSERT_TRUE(r.trims > 0);
    TEST_ASSERT_EQUAL_UINT64(0, r.dropped);
    TEST_ASSERT_EQUAL_UINT64(0, r.repeated);
    TEST_ASSERT_EQUAL_UINT64(ch.in.trim_frames, r.trimmed);
    TEST_ASSERT_EQUAL_UINT64(0, r.overflow);
    TEST_ASSERT_TRUE(r.pos_ok);
}

/* The feedback (2026-10-09: fb 47977..48141 Hz within seconds on the kit, the received rate -373..+478 ppm per
 * 5 s): the controller before today is a P + I loop with a damping of about 0.4 and a period of about 11 s, rung
 * by every slow block, catch-up and lost packet. The new one (hub_fb.h) holds the same level calmly. */
static void test_feedback_is_calm(void)
{
    chain_res_t old_r, new_r;
    /* as on the kit today: lost packets not concealed (each one a kick of 12 frames) */
    chain_cfg_t c = kit16();
    c.old_fb = true;
    chain_run(&c, &old_r);
    report("kit 16ch, feedback before", &old_r, c.seconds);
    c.old_fb = false;
    chain_run(&c, &new_r);
    report("kit 16ch, feedback now", &new_r, c.seconds);
    TEST_ASSERT_TRUE(new_r.fb_max - new_r.fb_min < (old_r.fb_max - old_r.fb_min) / 2.0f);
    TEST_ASSERT_EQUAL_UINT32(0, new_r.trims);
    /* with usb_slots */
    c.slots_fill = true;
    c.old_fb = true;
    chain_run(&c, &old_r);
    report("kit 16ch with usb_slots, feedback before", &old_r, c.seconds);
    c.old_fb = false;
    chain_run(&c, &new_r);
    report("kit 16ch with usb_slots, feedback now", &new_r, c.seconds);
    TEST_ASSERT_TRUE(new_r.windows >= 20);
    TEST_ASSERT_TRUE(new_r.fb_max - new_r.fb_min < 15.0f);                 /* +-0.15 permille */
    TEST_ASSERT_TRUE(new_r.host_ppm_max - new_r.host_ppm_min < 180);      /* the laptop's rate per 5 s */
    TEST_ASSERT_TRUE(new_r.fb_max - new_r.fb_min < (old_r.fb_max - old_r.fb_min) * 0.7f);
    TEST_ASSERT_EQUAL_UINT32(0, new_r.trims);
    TEST_ASSERT_EQUAL_UINT32(0, new_r.dry_blocks);
    /* the level after the read stays near the 16 ms target (768 frames), late reads included */
    TEST_ASSERT_TRUE(new_r.level_min > 768u - 120u && new_r.level_max < 768u + 300u);
}

void run_hub_sample_true_tests(void);
void run_hub_sample_true_tests(void)
{
    RUN_TEST(test_clean_input_is_sample_true);
    RUN_TEST(test_kit_interrupts_lose_packets_unseen);
    RUN_TEST(test_kit_interrupts_with_usb_slots_are_sample_true);
    RUN_TEST(test_laptop_gaps_tick_and_slots_share);
    RUN_TEST(test_eight_channel_path);
    RUN_TEST(test_trim_is_the_only_drop_and_it_is_counted);
    RUN_TEST(test_feedback_is_calm);
}
