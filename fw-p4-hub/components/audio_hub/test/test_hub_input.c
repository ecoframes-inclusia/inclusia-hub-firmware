/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for hub_input: the USB input state machine of audio_hub's audio task. The scenarios are
 * bench L1b and the film run (2026-09-29, measurements/l1b-h2fs-2026-09-29.md, film-2026-09-29.md):
 * the underrun counter went 0 -> 1 at a stream stop and 1 -> 2 while idle (a short system sound), and
 * "FIFO 0..14250 us while running" at every stop; Windows opens and closes the stream 2-3 times at each
 * start and stop.
 *
 * The card: 4 channels of 16 bit (8 bytes a frame), 5 ms blocks of 240 frames, target 10 ms; a stream
 * starts at the target plus one block (START), so its first read leaves the target.
 *
 * The High-Speed tests at the end (2026-10-02, a report of distorted sound) model the host's packet
 * timing on the 8-channel card: one packet per 125 us microframe, 6 frames nominal.
 */
#include "hub_input.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

#define FB      8u      /* bytes per frame */
#define BLOCK   240u    /* frames per block */
#define TARGET  480u    /* frames: 10 ms */
#define START   (TARGET + BLOCK)
#define RATE    48000u

static hub_input_t in;

static void fresh(void)
{
    hub_input_init(&in, FB, BLOCK, TARGET * FB, RATE);
}

/* One block: the FIFO holds avail frames at its start and level frames after it (what arrived during the
 * block included). */
static hub_input_step_t blk(bool streaming, uint32_t avail, uint32_t level)
{
    hub_input_step_t s = hub_input_block(&in, streaming, (size_t)avail * FB);
    hub_input_level(&in, (size_t)level * FB);
    return s;
}

/* Open a stream and play it at 13000 us (624 frames) with one dip to 12000 us that recovers. */
static void open_and_play(void)
{
    hub_input_step_t s = blk(true, 0, 0);
    TEST_ASSERT_TRUE(s.new_stream);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
    s = blk(true, START, 624);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_RUNNING, s.event.ev);
    TEST_ASSERT_EQUAL_UINT32(15000, s.event.fifo_us);
    for (int i = 0; i < 5; i++) {
        s = blk(true, 864, 624);
        TEST_ASSERT_EQUAL_size_t(BLOCK * FB, s.read_bytes);
        TEST_ASSERT_TRUE(s.update_feedback);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
    }
    blk(true, 864, 576);  /* 12000 us */
    blk(true, 816, 624);  /* back to 13000: the dip is kept */
    TEST_ASSERT_EQUAL_UINT32(12000, in.fifo_min_us);
    TEST_ASSERT_EQUAL_UINT32(13000, in.fifo_max_us);
}

/* The laptop's last packet came: the FIFO drains block by block and runs dry. */
static void drain_to_dry(void)
{
    uint32_t before = in.underruns;
    blk(true, 624, 384);  /* 8000 us */
    blk(true, 384, 144);  /* 3000 us */
    TEST_ASSERT_TRUE(in.fifo_min_us <= 3000); /* while it plays, the current fall shows */
    hub_input_step_t s = blk(true, 144, 0);
    TEST_ASSERT_EQUAL_size_t(144 * FB, s.read_bytes); /* what is there, the rest is silence */
    TEST_ASSERT_FALSE(s.update_feedback);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_PREFILL, in.state);
    TEST_ASSERT_EQUAL_UINT32(before, in.underruns); /* pending, not counted */
}

static void test_us_of_bytes(void)
{
    fresh();
    TEST_ASSERT_EQUAL_UINT32(10000, hub_input_us(&in, TARGET * FB));
    TEST_ASSERT_EQUAL_UINT32(5000, hub_input_us(&in, BLOCK * FB + 7)); /* whole frames only */
    hub_input_init(&in, 16, BLOCK, TARGET * 16, RATE); /* the 8-channel card */
    TEST_ASSERT_EQUAL_UINT32(10000, hub_input_us(&in, TARGET * 16));
}

static void test_idle_is_silence(void)
{
    fresh();
    hub_input_step_t s = blk(false, 0, 0);
    TEST_ASSERT_EQUAL_size_t(0, s.read_bytes);
    TEST_ASSERT_FALSE(s.new_stream);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_IDLE, in.state);
}

static void test_prefill_then_run(void)
{
    fresh();
    hub_input_step_t s = blk(true, 0, 0);
    TEST_ASSERT_TRUE(s.new_stream);
    TEST_ASSERT_EQUAL_size_t(0, s.read_bytes);
    s = blk(true, START - 1, START - 1);
    TEST_ASSERT_FALSE(s.new_stream);
    TEST_ASSERT_EQUAL_size_t(0, s.read_bytes); /* below the target: silence, nothing read */
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_PREFILL, in.state);
    TEST_ASSERT_EQUAL_UINT32(0, in.fifo_max_us); /* no range before the first running block */
    s = blk(true, START, 624);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_RUNNING, s.event.ev);
    TEST_ASSERT_EQUAL_size_t(BLOCK * FB, s.read_bytes);
    TEST_ASSERT_TRUE(s.update_feedback);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_RUN, in.state);
    TEST_ASSERT_EQUAL_UINT32(13000, in.fifo_min_us);
    TEST_ASSERT_EQUAL_UINT32(13000, in.fifo_max_us);
}

/* L1b 07:50: the counter went 0 -> 1 at a stream stop. Now: no underrun, one dry stop. */
static void test_dry_at_the_stop_is_no_underrun(void)
{
    fresh();
    open_and_play();
    drain_to_dry();
    blk(true, 0, 0); /* SET_INTERFACE alt 0 has not come yet */
    blk(true, 0, 0);
    hub_input_step_t s = blk(false, 0, 0);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED, s.event.ev);
    TEST_ASSERT_TRUE(s.event.dry_at_stop);
    TEST_ASSERT_EQUAL_UINT32(0, s.event.underruns);
    TEST_ASSERT_EQUAL_UINT32(1, s.event.underruns_at_stop);
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns);
    TEST_ASSERT_EQUAL_UINT32(1, in.underruns_at_stop);
    /* The final drain (8000, 3000) left the range: "FIFO 12000..13000", not "0..14250". */
    TEST_ASSERT_EQUAL_UINT32(12000, s.event.fifo_min_us);
    TEST_ASSERT_EQUAL_UINT32(13000, s.event.fifo_max_us);
    TEST_ASSERT_EQUAL_UINT32(12000, in.fifo_min_us);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_IDLE, in.state);
}

/* The laptop closed the stream before the FIFO ran dry. */
static void test_stop_during_the_drain(void)
{
    fresh();
    open_and_play();
    blk(true, 624, 384);
    TEST_ASSERT_EQUAL_UINT32(8000, in.fifo_min_us);
    hub_input_step_t s = blk(false, 384, 384);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED, s.event.ev);
    TEST_ASSERT_FALSE(s.event.dry_at_stop);
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns_at_stop);
    TEST_ASSERT_EQUAL_UINT32(12000, in.fifo_min_us);
}

/* A gap inside the stream: dry, then data again while the stream stays open. */
static void test_gap_inside_the_stream_counts_when_data_comes(void)
{
    fresh();
    open_and_play();
    drain_to_dry();
    for (int i = 0; i < 100; i++) { /* half a second without data: still pending */
        hub_input_step_t s = blk(true, 0, 0);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
        TEST_ASSERT_EQUAL_size_t(0, s.read_bytes);
    }
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns);
    hub_input_step_t s = blk(true, 48, 96); /* one 1 ms packet */
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_UNDERRUN, s.event.ev);
    TEST_ASSERT_EQUAL_UINT32(1, s.event.underruns);
    TEST_ASSERT_EQUAL_UINT32(1, in.underruns);
    TEST_ASSERT_EQUAL_UINT32(3000, s.event.fifo_min_us); /* the dip that caused it stays */
    TEST_ASSERT_EQUAL_size_t(0, s.read_bytes);           /* refilling */
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_PREFILL, in.state);
    s = blk(true, START, 624);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev); /* running again: no second "running" line */
    TEST_ASSERT_EQUAL_size_t(BLOCK * FB, s.read_bytes);
    TEST_ASSERT_TRUE(s.update_feedback);
    TEST_ASSERT_FALSE(s.new_stream);
    blk(true, 864, 624);
    s = blk(false, 624, 624);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED, s.event.ev);
    TEST_ASSERT_FALSE(s.event.dry_at_stop);
    TEST_ASSERT_EQUAL_UINT32(1, in.underruns);
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns_at_stop);
    TEST_ASSERT_EQUAL_UINT32(3000, in.fifo_min_us);
}

/* Late packets arriving as a burst: the gap is counted and the block runs in the same step. */
static void test_gap_then_a_burst_back_to_the_target(void)
{
    fresh();
    open_and_play();
    drain_to_dry();
    hub_input_step_t s = blk(true, START + 48, 288);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_UNDERRUN, s.event.ev);
    TEST_ASSERT_EQUAL_size_t(BLOCK * FB, s.read_bytes);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_RUN, in.state);
    TEST_ASSERT_EQUAL_UINT32(1, in.underruns);
    TEST_ASSERT_EQUAL_UINT32(3000, in.fifo_min_us);
}

/* A gap that underran twice: each counted once, when its data came. */
static void test_two_gaps_count_two(void)
{
    fresh();
    open_and_play();
    drain_to_dry();
    blk(true, 48, 48);
    blk(true, START, 624);
    drain_to_dry();
    blk(true, 0, 0);
    hub_input_step_t s = blk(true, 96, 96);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_UNDERRUN, s.event.ev);
    TEST_ASSERT_EQUAL_UINT32(2, in.underruns);
}

/* Windows opens and closes the stream 2-3 times within ~90 ms at each start and stop. */
static void test_quick_opens_stop_early(void)
{
    fresh();
    for (int i = 0; i < 3; i++) {
        hub_input_step_t s = blk(true, 0, 0);
        TEST_ASSERT_TRUE(s.new_stream);
        s = blk(true, 96, 96);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
        s = blk(false, 96, 96);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED_EARLY, s.event.ev);
        s = blk(false, 0, 0);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev); /* one line per stop */
    }
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns);
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns_at_stop);
}

/* L1b then the film: two voice runs and a short system sound while the card was Windows' default.
 * Before: underruns 0 -> 1 -> 2. Now 0, and three dry stops. */
static void test_l1b_session_counts_no_underrun(void)
{
    fresh();
    for (int run = 0; run < 3; run++) {
        open_and_play();
        drain_to_dry();
        blk(true, 0, 0);
        hub_input_step_t s = blk(false, 0, 0);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED, s.event.ev);
        blk(true, 0, 0); /* Windows reopens and closes it once more */
        s = blk(false, 0, 0);
        TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED_EARLY, s.event.ev);
    }
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns);
    TEST_ASSERT_EQUAL_UINT32(3, in.underruns_at_stop);
}

/* A pending dry-out of one stream never counts in the next one. */
static void test_pending_does_not_cross_streams(void)
{
    fresh();
    open_and_play();
    drain_to_dry();
    blk(false, 0, 0);
    hub_input_step_t s = blk(true, 96, 96); /* the next stream's first data */
    TEST_ASSERT_TRUE(s.new_stream);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns);
}

/* The next stream starts a new range at its first running block; until then the old one is kept. */
static void test_range_restarts_with_the_next_stream(void)
{
    fresh();
    open_and_play();
    blk(true, 864, 480); /* 10000 */
    blk(true, 720, 624);
    TEST_ASSERT_EQUAL_UINT32(10000, in.fifo_min_us);
    blk(false, 624, 624);
    blk(true, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(10000, in.fifo_min_us);
    blk(true, START, 672); /* 14000 */
    TEST_ASSERT_EQUAL_UINT32(14000, in.fifo_min_us);
    TEST_ASSERT_EQUAL_UINT32(14000, in.fifo_max_us);
}

/* A long fall that recovers is a dip: kept. Equal levels end a fall too. */
static void test_falls_that_recover_are_kept(void)
{
    fresh();
    open_and_play();
    blk(true, 864, 600);
    blk(true, 840, 576);
    blk(true, 816, 528); /* 11000 */
    blk(true, 768, 528); /* equal: the fall is over, kept */
    blk(true, 768, 624);
    hub_input_step_t s = blk(false, 624, 624);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_STOPPED, s.event.ev);
    TEST_ASSERT_EQUAL_UINT32(11000, s.event.fifo_min_us);
}

/* A partial frame in the FIFO is left there: reads are whole frames. */
static void test_dry_block_reads_whole_frames(void)
{
    fresh();
    open_and_play();
    hub_input_step_t s = hub_input_block(&in, true, 100);
    TEST_ASSERT_EQUAL_size_t(96, s.read_bytes);
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_PREFILL, in.state);
    s = hub_input_block(&in, true, 4); /* less than a frame: not new data */
    TEST_ASSERT_EQUAL_INT(HUB_INPUT_EV_NONE, s.event.ev);
    TEST_ASSERT_EQUAL_UINT32(0, in.underruns);
}

/* ---- Fades ---- */

static void test_fade_ramps(void)
{
    int16_t x[8] = {1000, -1000, 1000, -1000, 1000, -1000, 1000, -1000}; /* 4 stereo frames */
    hub_input_fade(x, 4, 2, true);
    TEST_ASSERT_EQUAL_INT16(200, x[0]);
    TEST_ASSERT_EQUAL_INT16(-200, x[1]);
    TEST_ASSERT_EQUAL_INT16(800, x[6]);
    int16_t y[4] = {1000, 1000, 1000, 1000}; /* 4 mono frames */
    hub_input_fade(y, 4, 1, false);
    TEST_ASSERT_EQUAL_INT16(800, y[0]);
    TEST_ASSERT_EQUAL_INT16(200, y[3]);
}

/* wide16: the 32-bit fades are the 16-bit ones at 2^16 times the scale. */
static void test_fade32_ramps(void)
{
    int32_t x[8] = {1000 << 16, -1000 * 65536, 1000 << 16, -1000 * 65536, 1000 << 16, -1000 * 65536, 1000 << 16,
                    -1000 * 65536};
    hub_input_fade32(x, 4, 2, true);
    /* stall (2026-10-08): Q24 weights, within one step of the 24-bit sample (256) of the exact fraction */
    TEST_ASSERT_INT32_WITHIN(256, 200 << 16, x[0]);
    TEST_ASSERT_INT32_WITHIN(256, -200 * 65536, x[1]);
    TEST_ASSERT_INT32_WITHIN(256, 800 << 16, x[6]);
    int32_t y[4] = {INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN}; /* full scale: no overflow */
    hub_input_fade32(y, 4, 1, false);
    TEST_ASSERT_INT32_WITHIN(256, (int32_t)((int64_t)INT32_MAX * 4 / 5), y[0]);
    TEST_ASSERT_INT32_WITHIN(256, (int32_t)((int64_t)INT32_MIN * 1 / 5), y[3]);
    TEST_ASSERT_TRUE(y[0] > 0 && y[3] < 0);
}

/* stall (2026-10-08): the Q24 splice and fade against the exact 64-bit quotients they replace, on a whole
 * 16-channel 5 ms block with full-scale extremes; every output stays between its two sources. */
static void test_q24_splice_and_fade_match_the_exact_ones(void)
{
    enum { NF = 240, E = 120, CH = 16 };
    static int32_t blk[NF * CH], ahead[E * CH], ref[NF * CH], src[(NF + E) * CH];
    uint32_t seed = 12345;
    for (int k = 0; k < (NF + E) * CH; k++) {
        seed = seed * 1103515245u + 12345u;
        int32_t v = (int32_t)(seed & 0xFFFFFF00u);
        src[k] = (k % 37 == 0) ? INT32_MAX : (k % 41 == 0) ? INT32_MIN : v;
    }
    memcpy(blk, src, sizeof blk);
    memcpy(ahead, src + NF * CH, sizeof ahead);
    for (int i = 0; i < NF; i++) {
        for (int c = 0; c < CH; c++) {
            int64_t x = src[i * CH + c], b = src[(i + E) * CH + c], w = i + 1, den = NF + 1;
            ref[i * CH + c] = (int32_t)((x * (den - w) + b * w) / den);
        }
    }
    hub_input_splice32(blk, NF, ahead, E, CH);
    for (int k = 0; k < NF * CH; k++) {
        const int32_t x = src[k], b = src[k + E * CH];
        TEST_ASSERT_INT32_WITHIN(256, ref[k], blk[k]);
        TEST_ASSERT_TRUE(blk[k] >= (x < b ? x : b) && blk[k] <= (x < b ? b : x));
    }
    memcpy(blk, src, sizeof blk);
    hub_input_fade32(blk, 48, CH, true);
    for (int i = 0; i < 48; i++) {
        for (int c = 0; c < CH; c++) {
            const int64_t exact = (int64_t)src[i * CH + c] * (i + 1) / 49;
            TEST_ASSERT_INT32_WITHIN(256, (int32_t)exact, blk[i * CH + c]);
        }
    }
}

/* wide16: the 32-bit splice crossfades into the frames e ahead, as the 16-bit one. */
static void test_splice32_jumps_ahead(void)
{
    enum { NF = 8, E = 3, CH = 2 };
    int32_t blk[NF * CH], ahead[E * CH];
    int16_t b16[NF * CH], a16[E * CH];
    for (int i = 0; i < NF + E; i++) {
        for (int c = 0; c < CH; c++) {
            int16_t v = (int16_t)(i * 100 + c * 7 - 300);
            if (i < NF) {
                blk[i * CH + c] = (int32_t)v * 65536;
                b16[i * CH + c] = v;
            } else {
                ahead[(i - NF) * CH + c] = (int32_t)v * 65536;
                a16[(i - NF) * CH + c] = v;
            }
        }
    }
    hub_input_splice32(blk, NF, ahead, E, CH);
    hub_input_splice(b16, NF, a16, E, CH);
    for (int k = 0; k < NF * CH; k++) {
        TEST_ASSERT_INT32_WITHIN(65536, (int32_t)b16[k] * 65536, blk[k]); /* the 16-bit result, to 16 bits */
    }
    /* A ramp stays a ramp: the last frame is (nearly) the frame e ahead of it. */
    TEST_ASSERT_INT32_WITHIN(65536 * 40, (NF - 1 + E) * 100 * 65536 - 300 * 65536, blk[(NF - 1) * CH]);
}

/* wide16: the 16-bit read of 8 channels widened in place to 16 channels of 32 bit. */
static void test_widen16_in_place(void)
{
    enum { NF = 240, IN = 8, OUT = 16 };
    static int32_t buf[NF * OUT];
    int16_t *s = (int16_t *)buf;
    for (int i = 0; i < NF; i++) {
        for (int c = 0; c < IN; c++) {
            s[i * IN + c] = (int16_t)((c % 2 ? -1 : 1) * (i * 100 + c));
        }
    }
    hub_input_widen16(buf, NF, IN, OUT);
    for (int i = 0; i < NF; i++) {
        for (int c = 0; c < OUT; c++) {
            int32_t want = c < IN ? (int32_t)(int16_t)((c % 2 ? -1 : 1) * (i * 100 + c)) * 65536 : 0;
            TEST_ASSERT_EQUAL_INT32(want, buf[i * OUT + c]);
        }
    }
}

/* The first block of a stream and the first after a refill fade in; a dry block fades out. */
static void test_fade_flags(void)
{
    fresh();
    blk(true, 0, 0);
    hub_input_step_t s = blk(true, START, 624);
    TEST_ASSERT_TRUE(s.fade_in);
    TEST_ASSERT_FALSE(s.fade_out);
    s = blk(true, 864, 624);
    TEST_ASSERT_FALSE(s.fade_in);
    TEST_ASSERT_FALSE(s.fade_out);
    s = blk(true, 144, 0); /* dry */
    TEST_ASSERT_TRUE(s.fade_out);
    TEST_ASSERT_FALSE(s.fade_in);
    s = blk(true, 0, 0);
    TEST_ASSERT_FALSE(s.fade_out); /* nothing read: nothing to fade */
    s = blk(true, START, 624);
    TEST_ASSERT_TRUE(s.fade_in);
    s = blk(true, 864, 624);
    TEST_ASSERT_FALSE(s.fade_in);
}

/* ---- The High-Speed card: the host's packet timing (2026-10-02) ----
 *
 * The kit (0fa5d39, usbauto, 8 channels at High Speed, Windows 10 + mpv): "USB stream running (FIFO
 * 11500 us)", then about 19 underruns a second from the first second (567..571 in 30 s), the lowest
 * level 2.4 ms, the feedback at its +240 Hz limit, the I2S at 48000 Hz (+0 ppm).
 *
 * A level that stays bounded while every dry-out pads silence (and loses no USB data) can only come
 * from an input that delivers less than the I2S plays: about 10 % of the microframe packets lost before
 * the FIFO reproduces the kit's pattern; with none lost there are no underruns. The hub cannot play
 * audio that never reached it: these tests pin the pattern, the start level that no longer begins
 * 5 ms short, the stall a cushion absorbs, and the received-rate window that names the loss. */

#define HS_FB       16u     /* 8 channels x 16 bit */
#define HS_TARGET   384u    /* CONFIG_HUB_USB_TARGET_MS = 8 */
#define HS_UFRAMES  40u     /* microframes per 5 ms block */
#define HS_MAX_PKT  49u     /* frames: the endpoint's 784 bytes */

typedef struct {
    uint32_t fifo;          /* frames in the FIFO */
    int32_t ppm;            /* the host's rate against the I2S (it ignores the feedback) */
    uint32_t loss_per_10k;  /* packets lost before the FIFO, per 10 000 */
    uint32_t stall_at;      /* microframe (from the stream's open) at which the host stops sending ... */
    uint32_t stall_uframes; /* ... for this many microframes, then catches up in larger packets */
    uint32_t lcg;
    int64_t acc;            /* frames due, in millionths */
    uint32_t owed;          /* frames delayed by a stall */
    uint32_t block;
} hs_host_t;

typedef struct {
    uint32_t underruns;     /* counted inside the stream */
    uint32_t dry_blocks;
    uint32_t windows;
    int32_t ppm_min;        /* of the received-rate windows */
    int32_t ppm_max;
    uint32_t reports;
    uint32_t pad_frames;
    hub_input_rate_t last; /* the last window */
} hs_result_t;

static uint32_t hs_rand(hs_host_t *h)
{
    h->lcg = h->lcg * 1664525u + 1013904223u;
    return h->lcg >> 8;
}

static void hs_microframe(hs_host_t *h, uint32_t uf)
{
    h->acc += 6 * (1000000 + (int64_t)h->ppm);
    uint32_t due = (uint32_t)(h->acc / 1000000);
    h->acc -= (int64_t)due * 1000000;
    uint32_t now = h->block * HS_UFRAMES + uf;
    if (h->stall_uframes && now >= h->stall_at && now < h->stall_at + h->stall_uframes) {
        h->owed += due;
        return;
    }
    uint32_t n = due + h->owed;
    if (n > HS_MAX_PKT) {
        n = HS_MAX_PKT;
    }
    h->owed = due + h->owed - n;
    if (h->loss_per_10k && hs_rand(h) % 10000u < h->loss_per_10k) {
        return; /* the packet never reaches the FIFO */
    }
    h->fifo += n;
}

/* Run the open stream for `blocks` more blocks: each block reads at its start, then 40 microframes
 * arrive while the I2S write blocks, then the level is taken (audio_hub.c's order). */
static hs_result_t hs_blocks(hs_host_t *h, uint32_t blocks)
{
    hs_result_t r = {.ppm_min = INT32_MAX, .ppm_max = INT32_MIN};
    if (h->lcg == 0) {
        h->lcg = 12345;
    }
    for (uint32_t end = h->block + blocks; h->block < end; h->block++) {
        hub_input_step_t s = hub_input_block(&in, true, (size_t)h->fifo * HS_FB);
        r.dry_blocks += in.last_dry ? 1u : 0u;
        h->fifo -= (uint32_t)(s.read_bytes / HS_FB);
        for (uint32_t uf = 0; uf < HS_UFRAMES; uf++) {
            hs_microframe(h, uf);
        }
        hub_input_level(&in, (size_t)h->fifo * HS_FB);
        hub_input_rate_t w;
        if (hub_input_take_rate(&in, &w)) {
            r.windows++;
            r.reports += w.report ? 1u : 0u;
            r.pad_frames += w.pad_frames;
            r.last = w;
            if (w.ppm < r.ppm_min) {
                r.ppm_min = w.ppm;
            }
            if (w.ppm > r.ppm_max) {
                r.ppm_max = w.ppm;
            }
        }
    }
    r.underruns = in.underruns;
    return r;
}

/* A new stream from an empty FIFO; old_start: the start rule before 2026-10-02 (the target before the
 * read). */
static hs_result_t hs_run(hs_host_t *h, uint32_t blocks, bool old_start)
{
    hub_input_init(&in, HS_FB, BLOCK, HS_TARGET * HS_FB, RATE);
    if (old_start) {
        in.start_bytes = in.target_bytes;
    }
    return hs_blocks(h, blocks);
}

/* No packet lost, the host at the I2S rate: 10 minutes without a gap, and the level after every block
 * stays above the target plus one block (13 ms): the cushion a dip can use is the whole target. */
static void test_hs_clean_stream_holds_the_cushion(void)
{
    hs_host_t h = {0};
    hs_result_t r = hs_run(&h, 120000, false);
    TEST_ASSERT_EQUAL_UINT32(0, r.underruns);
    TEST_ASSERT_EQUAL_UINT32(0, r.dry_blocks);
    TEST_ASSERT_TRUE(in.fifo_min_us >= 13000);
    TEST_ASSERT_EQUAL_UINT32(119, r.windows); /* 1000 blocks each, after the first running block */
    TEST_ASSERT_EQUAL_INT32(0, r.ppm_min);
    TEST_ASSERT_EQUAL_INT32(0, r.ppm_max);
    TEST_ASSERT_EQUAL_UINT32(1 + 119 / HUB_INPUT_RATE_EVERY, r.reports); /* the first, then once a minute */
}

/* The old start: the level after the blocks sat 5 ms lower (a 3 ms cushion after the read) for as long
 * as the host does not follow the feedback. */
static void test_hs_old_start_began_5_ms_short(void)
{
    hs_host_t h = {0};
    hs_run(&h, 2000, true);
    uint32_t old_min = in.fifo_min_us;
    hs_host_t h2 = {0};
    hs_run(&h2, 2000, false);
    TEST_ASSERT_EQUAL_UINT32(old_min + 5000, in.fifo_min_us);
}

/* The host stops for 7.5 ms (60 microframes, from the middle of a block to the start of a read) and
 * catches up in larger packets: the cushion absorbs it without a gap; with the old start the same
 * stall ran the FIFO dry. */
static void test_hs_stall_absorbed_by_the_cushion(void)
{
    hs_host_t h = {.stall_at = 400 * HS_UFRAMES + 20, .stall_uframes = 60};
    hs_result_t r = hs_run(&h, 2000, false);
    TEST_ASSERT_EQUAL_UINT32(0, r.underruns);
    TEST_ASSERT_EQUAL_UINT32(0, r.dry_blocks);
    hs_host_t old = {.stall_at = 400 * HS_UFRAMES + 20, .stall_uframes = 60};
    hs_result_t ro = hs_run(&old, 2000, true);
    TEST_ASSERT_EQUAL_UINT32(1, ro.underruns);
}

/* The kit's pattern: 10 % of the packets lost before the FIFO. With the old start: about 19 underruns
 * a second from the first second, as on the kit (567..571 in 30 s). The received-rate window names
 * the cause: about -100 000 ppm (43 200 Hz) against the I2S, reported in every window. */
static void test_hs_ten_percent_loss_is_the_kit_pattern(void)
{
    hs_host_t h = {.loss_per_10k = 1000};
    hs_result_t r = hs_run(&h, 6000, true); /* 30 s */
    TEST_ASSERT_TRUE(r.underruns >= 450 && r.underruns <= 700); /* 553 with this seed */
    TEST_ASSERT_TRUE(in.fifo_min_us < 5000);
    TEST_ASSERT_TRUE(r.ppm_max <= -80000 && r.ppm_min >= -120000);
    TEST_ASSERT_EQUAL_UINT32(r.windows, r.reports);
    /* Fixed start or not, audio that never arrived cannot be played: the gaps stay (fewer, faded). */
    hs_host_t h2 = {.loss_per_10k = 1000};
    hs_result_t r2 = hs_run(&h2, 6000, false);
    TEST_ASSERT_TRUE(r2.underruns > 100 && r2.underruns < r.underruns); /* 276: each refill is longer */
    TEST_ASSERT_TRUE(r2.ppm_max <= -80000);
    /* The silence padded is the data lost: ~10 % of what the windows played (5 x 5 s). */
    TEST_ASSERT_EQUAL_UINT32(5, r2.windows);
    TEST_ASSERT_UINT32_WITHIN(24000, 5u * 24000u, r2.pad_frames);
}

/* A host that ignored the feedback with a real clock offset shows in the window as that offset. */
static void test_hs_rate_window_measures_a_clock_offset(void)
{
    hs_host_t h = {.ppm = -100};
    hs_result_t r = hs_run(&h, 3000, false);
    TEST_ASSERT_EQUAL_UINT32(2, r.windows);
    TEST_ASSERT_INT32_WITHIN(30, -100, r.ppm_min);
    TEST_ASSERT_INT32_WITHIN(30, -100, r.ppm_max);
    TEST_ASSERT_EQUAL_UINT32(0, r.underruns);
}

/* A window cut short by a stop is dropped; the next stream starts at window 1 again. */
static void test_rate_window_restarts_with_the_stream(void)
{
    hs_host_t h = {0};
    hs_result_t r = hs_run(&h, 2500, false);
    TEST_ASSERT_EQUAL_UINT32(2, r.windows);
    TEST_ASSERT_EQUAL_UINT32(2, r.last.window);
    hub_input_block(&in, false, 0); /* stop half way through window 3 */
    hub_input_level(&in, 0);
    hs_host_t h2 = {0};             /* the next stream, same hub_input */
    r = hs_blocks(&h2, 1100);
    TEST_ASSERT_EQUAL_UINT32(1, r.windows);
    TEST_ASSERT_EQUAL_UINT32(1, r.last.window);
    TEST_ASSERT_TRUE(r.last.report);
    TEST_ASSERT_EQUAL_UINT32(240000, r.last.played_frames);
    TEST_ASSERT_EQUAL_UINT32(240000, r.last.rx_frames);
    TEST_ASSERT_EQUAL_UINT32(48000000, r.last.rx_millihz);
    TEST_ASSERT_EQUAL_UINT32(0, r.last.gaps);
}

/* ---- USB positions of the blocks (block-pos, 2026-10-07, audio_hub_block_pos() for p4-mcast) ---- */

/* One block as audio_hub runs it: the step, the reads the FIFO gives (all it is asked for), the position. */
static hub_input_pos_t pblk(bool streaming, uint32_t avail, uint32_t level)
{
    hub_input_step_t s = hub_input_block(&in, streaming, (size_t)avail * FB);
    hub_input_pos_t p;
    hub_input_take_pos(&in, (uint32_t)(s.read_bytes / FB), (uint32_t)(s.skip_bytes / FB), &p);
    hub_input_level(&in, (size_t)level * FB);
    return p;
}

static void assert_pos(hub_input_pos_t p, bool running, uint32_t stream, uint64_t pos, uint16_t read,
                       uint16_t skipped)
{
    TEST_ASSERT_EQUAL(running, p.running);
    TEST_ASSERT_EQUAL_UINT32(stream, p.stream);
    TEST_ASSERT_EQUAL_UINT64(pos, p.pos);
    TEST_ASSERT_EQUAL_UINT16(read, p.read);
    TEST_ASSERT_EQUAL_UINT16(BLOCK - read, p.pad);
    TEST_ASSERT_EQUAL_UINT16(skipped, p.skipped);
}

/* A stream: prefill, full blocks, a dry block and its refill, the stop, the next stream. */
static void test_pos_counts_the_frames_taken(void)
{
    fresh();
    assert_pos(pblk(false, 0, 0), false, 0, 0, 0, 0);        /* no stream since boot */
    assert_pos(pblk(true, 0, 0), false, 1, 0, 0, 0);         /* opened: prefill, silence */
    assert_pos(pblk(true, START - 1, START - 1), false, 1, 0, 0, 0);
    assert_pos(pblk(true, START, 624), true, 1, 0, BLOCK, 0); /* first running block: frame 0 */
    assert_pos(pblk(true, 864, 624), true, 1, BLOCK, BLOCK, 0);
    assert_pos(pblk(true, 864, 100), true, 1, 2 * BLOCK, BLOCK, 0);
    assert_pos(pblk(true, 100, 0), true, 1, 3 * BLOCK, 100, 0); /* dry: 100 read, 140 pad */
    assert_pos(pblk(true, 0, 300), false, 1, 3 * BLOCK + 100, 0, 0); /* refill: no USB frames */
    assert_pos(pblk(true, START, 624), true, 1, 3 * BLOCK + 100, BLOCK, 0); /* on from where it was */
    assert_pos(pblk(true, 864, 624), true, 1, 4 * BLOCK + 100, BLOCK, 0);
    assert_pos(pblk(false, 0, 0), false, 1, 5 * BLOCK + 100, 0, 0); /* closed: still names stream 1 */
    assert_pos(pblk(false, 0, 0), false, 1, 5 * BLOCK + 100, 0, 0);
    assert_pos(pblk(true, 0, 0), false, 2, 0, 0, 0);         /* the next card stream starts at 0 */
    assert_pos(pblk(true, START, 624), true, 2, 0, BLOCK, 0);
    assert_pos(pblk(true, 864, 624), true, 2, BLOCK, BLOCK, 0);
}

/* Windows' quick opens and closes: each one is a stream, even one that never ran. */
static void test_pos_quick_opens_are_streams(void)
{
    fresh();
    pblk(true, 0, 0);
    pblk(false, 0, 0);
    pblk(true, 100, 100);
    pblk(false, 0, 0);
    assert_pos(pblk(true, 0, 0), false, 3, 0, 0, 0);
    assert_pos(pblk(true, START, 624), true, 3, 0, BLOCK, 0);
}

/* The catch-up trim: the frames it skips count, and the next block starts after them. */
static void test_pos_counts_the_trim(void)
{
    fresh();
    hub_input_set_trim(&in, BLOCK * FB, HUB_INPUT_TRIM_HOLD_BLOCKS, 2u * BLOCK * FB);
    pblk(true, 0, 0);
    assert_pos(pblk(true, START, TARGET + 3 * BLOCK), true, 1, 0, BLOCK, 0); /* level checked after the read */
    /* TARGET + 4 blocks: after the read 3 above the target, past the ceiling: one block skipped now. */
    assert_pos(pblk(true, TARGET + 4 * BLOCK, TARGET + 2 * BLOCK), true, 1, BLOCK, BLOCK, BLOCK);
    /* The rest of the excess (one block) in the next block. */
    assert_pos(pblk(true, TARGET + 2 * BLOCK, TARGET + BLOCK), true, 1, 3 * BLOCK, BLOCK, BLOCK);
    assert_pos(pblk(true, TARGET + BLOCK, TARGET), true, 1, 5 * BLOCK, BLOCK, 0);
    assert_pos(pblk(true, TARGET + BLOCK, TARGET), true, 1, 6 * BLOCK, BLOCK, 0);
}

/* audio_hub passes what the FIFO actually gave; a block that is not running never moves the position. */
static void test_pos_takes_the_frames_given(void)
{
    fresh();
    pblk(true, 0, 0);
    pblk(true, START, 624);
    hub_input_step_t s = hub_input_block(&in, true, 864 * FB);
    TEST_ASSERT_EQUAL_size_t(BLOCK * FB, s.read_bytes);
    hub_input_pos_t p;
    hub_input_take_pos(&in, 200, 0, &p); /* the FIFO gave 200 of 240 */
    assert_pos(p, true, 1, BLOCK, 200, 0);
    hub_input_level(&in, 624 * FB);
    assert_pos(pblk(true, 864, 624), true, 1, BLOCK + 200, BLOCK, 0);
    hub_input_block(&in, false, 0);
    hub_input_take_pos(&in, 5, 3, &p); /* idle: nothing can have been read */
    assert_pos(p, false, 1, 2 * BLOCK + 200, 0, 0);
    hub_input_block(&in, false, 0);
    hub_input_take_pos(&in, 0, 0, &p);
    TEST_ASSERT_EQUAL_UINT64(2 * BLOCK + 200, p.pos);
}

void run_hub_input_tests(void)
{
    RUN_TEST(test_us_of_bytes);
    RUN_TEST(test_idle_is_silence);
    RUN_TEST(test_prefill_then_run);
    RUN_TEST(test_dry_at_the_stop_is_no_underrun);
    RUN_TEST(test_stop_during_the_drain);
    RUN_TEST(test_gap_inside_the_stream_counts_when_data_comes);
    RUN_TEST(test_gap_then_a_burst_back_to_the_target);
    RUN_TEST(test_two_gaps_count_two);
    RUN_TEST(test_quick_opens_stop_early);
    RUN_TEST(test_l1b_session_counts_no_underrun);
    RUN_TEST(test_pending_does_not_cross_streams);
    RUN_TEST(test_range_restarts_with_the_next_stream);
    RUN_TEST(test_falls_that_recover_are_kept);
    RUN_TEST(test_dry_block_reads_whole_frames);
    RUN_TEST(test_fade_ramps);
    RUN_TEST(test_fade_flags);
    RUN_TEST(test_fade32_ramps);
    RUN_TEST(test_splice32_jumps_ahead);
    RUN_TEST(test_q24_splice_and_fade_match_the_exact_ones);
    RUN_TEST(test_widen16_in_place);
    RUN_TEST(test_hs_clean_stream_holds_the_cushion);
    RUN_TEST(test_hs_old_start_began_5_ms_short);
    RUN_TEST(test_hs_stall_absorbed_by_the_cushion);
    RUN_TEST(test_hs_ten_percent_loss_is_the_kit_pattern);
    RUN_TEST(test_hs_rate_window_measures_a_clock_offset);
    RUN_TEST(test_rate_window_restarts_with_the_stream);
    RUN_TEST(test_pos_counts_the_frames_taken);
    RUN_TEST(test_pos_quick_opens_are_streams);
    RUN_TEST(test_pos_counts_the_trim);
    RUN_TEST(test_pos_takes_the_frames_given);
}
