/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for monitor_src: what the local speaker plays from the two audio_hub taps, the tap side
 * into the playback ring, and the playback timing (start level, the latency reported to audio_hub,
 * fades). The raw USB tap is usb_audio_channels() wide (4, or 8 in the usb8 build); the local-output
 * tap (the broadcasts, at T while T is on) is AUDIO_HUB_FEED_CHANNELS (4) wide, channel
 * (board - 'A') * 2 + slot.
 */
#include "monitor_src.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

#define FRAMES    240 /* one 5 ms audio_hub block */
#define USB8      8
#define USB4      4
#define FEED      4
#define SENTINEL  ((int16_t)0x5A5A)

static int16_t s_usb8[FRAMES * USB8];
static int16_t s_usb4[FRAMES * USB4];
static int16_t s_feed[FRAMES * FEED];
static int16_t s_out[FRAMES + 1]; /* one extra sample: must never be written */

/* Every sample says where it came from: tap id, channel, frame. */
static int16_t sample(int tap, unsigned ch, size_t frame)
{
    return (int16_t)(tap * 10000 + (int)ch * 1000 + (int)(frame % 1000));
}

static void fill(int16_t *buf, int tap, unsigned channels)
{
    for (size_t f = 0; f < FRAMES; f++) {
        for (unsigned c = 0; c < channels; c++) {
            buf[f * channels + c] = sample(tap, c, f);
        }
    }
}

static void clear_out(void)
{
    for (size_t i = 0; i < FRAMES + 1; i++) {
        s_out[i] = SENTINEL;
    }
}

static void assert_channel(int tap, unsigned ch)
{
    for (size_t f = 0; f < FRAMES; f++) {
        TEST_ASSERT_EQUAL_INT16(sample(tap, ch, f), s_out[f]);
    }
    TEST_ASSERT_EQUAL_INT16(SENTINEL, s_out[FRAMES]);
}

static void assert_untouched(void)
{
    for (size_t i = 0; i < FRAMES + 1; i++) {
        TEST_ASSERT_EQUAL_INT16(SENTINEL, s_out[i]);
    }
}

static void test_pack_roundtrip(void)
{
    TEST_ASSERT_EQUAL_INT(MONITOR_SRC_PACKED_OFF, monitor_src_pack(MONITOR_SRC_USB, -1));
    TEST_ASSERT_EQUAL_INT(MONITOR_SRC_PACKED_OFF, monitor_src_pack(MONITOR_SRC_BROADCAST, -5));
    TEST_ASSERT_EQUAL_INT(MONITOR_SRC_PACKED_OFF, monitor_src_pack(MONITOR_SRC_OFF, 3));

    for (int i = 0; i <= MONITOR_SRC_MAX_INDEX; i++) {
        monitor_src_t u = monitor_src_unpack(monitor_src_pack(MONITOR_SRC_USB, i));
        TEST_ASSERT_EQUAL_INT(MONITOR_SRC_USB, u.kind);
        TEST_ASSERT_EQUAL_INT(i, u.index);
        monitor_src_t b = monitor_src_unpack(monitor_src_pack(MONITOR_SRC_BROADCAST, i));
        TEST_ASSERT_EQUAL_INT(MONITOR_SRC_BROADCAST, b.kind);
        TEST_ASSERT_EQUAL_INT(i, b.index);
    }
    monitor_src_t off = monitor_src_unpack(MONITOR_SRC_PACKED_OFF);
    TEST_ASSERT_EQUAL_INT(MONITOR_SRC_OFF, off.kind);
    TEST_ASSERT_EQUAL_INT(-1, off.index);

    /* Too large: kept as a selection no tap can play (not silently another channel). */
    monitor_src_t big = monitor_src_unpack(monitor_src_pack(MONITOR_SRC_USB, 100000));
    TEST_ASSERT_EQUAL_INT(MONITOR_SRC_USB, big.kind);
    TEST_ASSERT_EQUAL_INT(MONITOR_SRC_MAX_INDEX, big.index);
}

/* The usb8 build: the raw tap is 8 wide and every USB channel 0..7 plays (p4-usb, 2026-09-26). */
static void test_usb8_channels_0_to_7(void)
{
    fill(s_usb8, 1, USB8);
    for (unsigned ch = 0; ch < USB8; ch++) {
        clear_out();
        int sel = monitor_src_pack(MONITOR_SRC_USB, (int)ch);
        TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_COPIED, monitor_src_take(sel, MONITOR_SRC_USB, s_usb8, FRAMES, USB8, s_out));
        assert_channel(1, ch);
    }
    clear_out();
    int sel = monitor_src_pack(MONITOR_SRC_USB, USB8);
    TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_OUT_OF_RANGE,
                          monitor_src_take(sel, MONITOR_SRC_USB, s_usb8, FRAMES, USB8, s_out));
    assert_untouched();
}

/* The default 4-channel card: 0..3 play; 4..7 (only on the 8-channel card) play nothing. */
static void test_usb4_channels(void)
{
    fill(s_usb4, 2, USB4);
    for (unsigned ch = 0; ch < USB8; ch++) {
        clear_out();
        int sel = monitor_src_pack(MONITOR_SRC_USB, (int)ch);
        monitor_take_t r = monitor_src_take(sel, MONITOR_SRC_USB, s_usb4, FRAMES, USB4, s_out);
        if (ch < USB4) {
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_COPIED, r);
            assert_channel(2, ch);
        } else {
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_OUT_OF_RANGE, r);
            assert_untouched();
        }
    }
}

/* Broadcast feed: channel (board - 'A') * 2 + slot, 0..3; 4 does not exist. */
static void test_broadcast_feed(void)
{
    fill(s_feed, 3, FEED);
    for (int board = 'A'; board <= 'B'; board++) {
        for (int slot = 0; slot < 2; slot++) {
            unsigned k = (unsigned)(board - 'A') * 2 + (unsigned)slot;
            clear_out();
            int sel = monitor_src_pack(MONITOR_SRC_BROADCAST, (int)k);
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_COPIED,
                                  monitor_src_take(sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED, s_out));
            assert_channel(3, k);
        }
    }
    clear_out();
    int sel = monitor_src_pack(MONITOR_SRC_BROADCAST, FEED);
    TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_OUT_OF_RANGE,
                          monitor_src_take(sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED, s_out));
    assert_untouched();
}

/* Both taps write one ring from the audio task: for any selection at most one of them may copy, and
 * a selection for the other tap is not "out of range" there. */
static void test_one_tap_per_selection(void)
{
    fill(s_usb8, 1, USB8);
    fill(s_feed, 3, FEED);
    for (int packed = -3; packed < MONITOR_SRC_BCAST_BASE + 2 * MONITOR_SRC_MAX_INDEX; packed++) {
        clear_out();
        monitor_take_t raw = monitor_src_take(packed, MONITOR_SRC_USB, s_usb8, FRAMES, USB8, s_out);
        monitor_take_t feed = monitor_src_take(packed, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED, s_out);
        monitor_src_t s = monitor_src_unpack(packed);
        TEST_ASSERT_FALSE(raw == MONITOR_TAKE_COPIED && feed == MONITOR_TAKE_COPIED);
        if (s.kind == MONITOR_SRC_OFF) {
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_NONE, raw);
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_NONE, feed);
            assert_untouched();
        } else if (s.kind == MONITOR_SRC_USB) {
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_NONE, feed);
            TEST_ASSERT_EQUAL_INT(s.index < USB8 ? MONITOR_TAKE_COPIED : MONITOR_TAKE_OUT_OF_RANGE, raw);
        } else {
            TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_NONE, raw);
            TEST_ASSERT_EQUAL_INT(s.index < FEED ? MONITOR_TAKE_COPIED : MONITOR_TAKE_OUT_OF_RANGE, feed);
        }
    }
}

/* tap-idle: the raw USB tap is idle for off and broadcasts, busy for any USB channel; the first block after a
 * switch to USB is copied whole, a block after a switch away is ignored. */
static void test_usb_tap_idle(void)
{
    TEST_ASSERT_TRUE(monitor_src_usb_tap_idle(MONITOR_SRC_PACKED_OFF));
    TEST_ASSERT_TRUE(monitor_src_usb_tap_idle(monitor_src_pack(MONITOR_SRC_OFF, 3)));
    for (int k = 0; k < FEED; k++) {
        TEST_ASSERT_TRUE(monitor_src_usb_tap_idle(monitor_src_pack(MONITOR_SRC_BROADCAST, k)));
    }
    for (int c = 0; c < 16; c++) {
        TEST_ASSERT_FALSE(monitor_src_usb_tap_idle(monitor_src_pack(MONITOR_SRC_USB, c)));
    }
    TEST_ASSERT_FALSE(monitor_src_usb_tap_idle(monitor_src_pack(MONITOR_SRC_USB, 255)));

    /* the switch: broadcast (idle) -> USB 5 (busy): its very next block is copied */
    int sel = monitor_src_pack(MONITOR_SRC_BROADCAST, 1);
    TEST_ASSERT_TRUE(monitor_src_usb_tap_idle(sel));
    sel = monitor_src_pack(MONITOR_SRC_USB, 5);
    TEST_ASSERT_FALSE(monitor_src_usb_tap_idle(sel));
    fill(s_usb8, 1, USB8);
    clear_out();
    TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_COPIED, monitor_src_take(sel, MONITOR_SRC_USB, s_usb8, FRAMES, USB8, s_out));
    /* and back: a straggler block from the raw tap is not copied */
    sel = monitor_src_pack(MONITOR_SRC_BROADCAST, 1);
    TEST_ASSERT_TRUE(monitor_src_usb_tap_idle(sel));
    clear_out();
    TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_NONE, monitor_src_take(sel, MONITOR_SRC_USB, s_usb8, FRAMES, USB8, s_out));
    assert_untouched();
}

/* audio_hub's taps get silence (not no call) while USB is idle; a zero-length block is harmless. */
static void test_zero_frames(void)
{
    clear_out();
    int sel = monitor_src_pack(MONITOR_SRC_USB, 0);
    TEST_ASSERT_EQUAL_INT(MONITOR_TAKE_COPIED, monitor_src_take(sel, MONITOR_SRC_USB, s_usb8, 0, USB8, s_out));
    assert_untouched();
}

/* ---- The tap side: a tap block into the playback ring (monitor_src_feed) ---- */

static uint8_t s_ring_mem[8192];
static audio_ring_t s_ring;
static monitor_feed_t s_mf;

static void feed_reset(size_t ring_bytes)
{
    TEST_ASSERT_TRUE(audio_ring_init(&s_ring, s_ring_mem, ring_bytes));
    memset(&s_mf, 0, sizeof s_mf);
    s_mf.ring = &s_ring;
}

/* A broadcast selection is served by the local-output tap's 4-wide block (the same layout as the
 * broadcast feed): its channel goes into the ring; the raw USB tap writes nothing for it. */
static void test_feed_broadcast_from_local_tap(void)
{
    fill(s_feed, 3, FEED);
    fill(s_usb8, 1, USB8);
    for (int k = 0; k < FEED; k++) {
        feed_reset(sizeof s_ring_mem);
        int sel = monitor_src_pack(MONITOR_SRC_BROADCAST, k);
        TEST_ASSERT_FALSE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_USB, s_usb8, FRAMES, USB8));
        TEST_ASSERT_EQUAL_UINT(0, audio_ring_level(&s_ring));
        TEST_ASSERT_TRUE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED));
        TEST_ASSERT_EQUAL_UINT(FRAMES * sizeof(int16_t), audio_ring_level(&s_ring));
        clear_out();
        TEST_ASSERT_TRUE(audio_ring_read_all(&s_ring, s_out, FRAMES * sizeof(int16_t)));
        assert_channel(3, (unsigned)k);
        TEST_ASSERT_FALSE(atomic_load(&s_mf.no_source));
        TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_mf.dropped));
    }
}

/* A raw USB channel comes from the raw tap only; off writes nothing anywhere. */
static void test_feed_usb_and_off(void)
{
    fill(s_feed, 3, FEED);
    fill(s_usb4, 2, USB4);
    feed_reset(sizeof s_ring_mem);
    int sel = monitor_src_pack(MONITOR_SRC_USB, 2);
    TEST_ASSERT_FALSE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED));
    TEST_ASSERT_TRUE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_USB, s_usb4, FRAMES, USB4));
    clear_out();
    TEST_ASSERT_TRUE(audio_ring_read_all(&s_ring, s_out, FRAMES * sizeof(int16_t)));
    assert_channel(2, 2);
    TEST_ASSERT_FALSE(monitor_src_feed(&s_mf, MONITOR_SRC_PACKED_OFF, MONITOR_SRC_USB, s_usb4, FRAMES, USB4));
    TEST_ASSERT_FALSE(monitor_src_feed(&s_mf, MONITOR_SRC_PACKED_OFF, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED));
    TEST_ASSERT_EQUAL_UINT(0, audio_ring_level(&s_ring));
}

/* A channel the tap does not have sets no_source; a playable one clears it again. */
static void test_feed_no_source(void)
{
    fill(s_feed, 3, FEED);
    feed_reset(sizeof s_ring_mem);
    TEST_ASSERT_FALSE(monitor_src_feed(&s_mf, monitor_src_pack(MONITOR_SRC_BROADCAST, FEED), MONITOR_SRC_BROADCAST,
                                       s_feed, FRAMES, FEED));
    TEST_ASSERT_TRUE(atomic_load(&s_mf.no_source));
    TEST_ASSERT_EQUAL_UINT(0, audio_ring_level(&s_ring));
    TEST_ASSERT_TRUE(monitor_src_feed(&s_mf, monitor_src_pack(MONITOR_SRC_BROADCAST, 1), MONITOR_SRC_BROADCAST, s_feed,
                                      FRAMES, FEED));
    TEST_ASSERT_FALSE(atomic_load(&s_mf.no_source));
}

/* The tap never blocks: a piece the ring has no room for is dropped whole and counted. */
static void test_feed_drops_when_full(void)
{
    fill(s_feed, 3, FEED);
    feed_reset(1024); /* two 480-byte pieces fit, the third does not */
    int sel = monitor_src_pack(MONITOR_SRC_BROADCAST, 0);
    TEST_ASSERT_TRUE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED));
    TEST_ASSERT_TRUE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED));
    TEST_ASSERT_FALSE(monitor_src_feed(&s_mf, sel, MONITOR_SRC_BROADCAST, s_feed, FRAMES, FEED));
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_mf.dropped));
    TEST_ASSERT_EQUAL_UINT(2 * FRAMES * sizeof(int16_t), audio_ring_level(&s_ring));
}

/* A block longer than one piece goes in as several, in order. */
static void test_feed_long_block(void)
{
    enum { LONG = 600 };
    static int16_t blk[LONG * FEED];
    static int16_t got[LONG];
    for (size_t f = 0; f < LONG; f++) {
        for (unsigned c = 0; c < FEED; c++) {
            blk[f * FEED + c] = (int16_t)(c * 1000 + f);
        }
    }
    feed_reset(sizeof s_ring_mem);
    TEST_ASSERT_TRUE(
        monitor_src_feed(&s_mf, monitor_src_pack(MONITOR_SRC_BROADCAST, 3), MONITOR_SRC_BROADCAST, blk, LONG, FEED));
    TEST_ASSERT_EQUAL_UINT(LONG * sizeof(int16_t), audio_ring_level(&s_ring));
    TEST_ASSERT_TRUE(audio_ring_read_all(&s_ring, got, sizeof got));
    for (size_t f = 0; f < LONG; f++) {
        TEST_ASSERT_EQUAL_INT16((int16_t)(3000 + f), got[f]);
    }
}

/* ---- Playback timing: the start level and the latency reported to audio_hub ---- */

static void test_start_blocks_and_latency(void)
{
    TEST_ASSERT_EQUAL_UINT(5, monitor_src_start_blocks(0));
    TEST_ASSERT_EQUAL_UINT(5, monitor_src_start_blocks(5));
    TEST_ASSERT_EQUAL_UINT(6, monitor_src_start_blocks(10)); /* the default: the DMA's 4 + 2 */
    TEST_ASSERT_EQUAL_UINT(7, monitor_src_start_blocks(11));
    TEST_ASSERT_EQUAL_UINT(12, monitor_src_start_blocks(40));
    TEST_ASSERT_EQUAL_UINT32(27500, monitor_src_ring_dma_us(6));
    /* USB FIFO 8 + 5, ring and DMA 27.5, DAC 1: 41.5 ms (p4-audio's estimate was 54). */
    TEST_ASSERT_EQUAL_UINT32(41500, monitor_src_local_latency_us(10, 8));
    TEST_ASSERT_EQUAL_UINT32(41500 + 15000 + 2000, monitor_src_local_latency_us(25, 10));
}

/*
 * A model of the playback against ESP-IDF's I2S TX path (esp_driver_i2s/i2s_common.c, IDF 188e3e55):
 * 4 descriptors of one block; at each descriptor's end the ISR queues it as free (a queue of
 * desc_num - 1 = 3; when it is full, the oldest is dropped and on_send_q_ovf fires: the descriptor now
 * starting was not refilled and plays zeros) and the DMA plays the next one; i2s_channel_write() takes
 * the oldest free descriptor and waits when there is none. The producer is audio_hub's tap: block b at
 * b * 5 ms plus up to `jitter_us` (the audio task's scheduling). The consumer follows playback_task():
 * it waits for `start_blocks` in the ring, woken by each block, then reads a block and writes it until a
 * write waits; a read from an empty ring is an underrun and it waits again. Added 2026-10-08: the
 * consumer can be kept from running (`stall_us` from `stall_at_us`: core 1 busy above it), and
 * `recover` runs playback_task()'s late check after each write (count the silent blocks, skip as many).
 */
typedef struct {
    unsigned start_blocks;
    int32_t phase_us;
    int32_t jitter_us;
    uint32_t seed;
    int64_t stall_at_us;
    int32_t stall_us; /* 0: never stalled */
    bool recover;
} model_cfg_t;

typedef struct {
    unsigned underruns;
    unsigned silent;    /* silent blocks the DMA started while the playback ran (after its first write) */
    unsigned late;      /* what the late check counted (recover only) */
    unsigned unplayed;  /* blocks of the second half never played (skipped by the late check) */
    int32_t lat_min_us; /* a block's nominal time to the start of its playout, second half of the run */
    int32_t lat_max_us;
} model_result_t;

enum { MODEL_BLOCKS = 400, MODEL_DESC = 4, MODEL_RING = 64 };

static void model_pop(int *queue, int *queued)
{
    memmove(queue, queue + 1, sizeof queue[0] * (MODEL_DESC - 2));
    (*queued)--;
}

static model_result_t model_run(const model_cfg_t *cfg)
{
    const int32_t blk_us = (int32_t)MONITOR_SRC_BLOCK_US;
    const int64_t stall_end = cfg->stall_at_us + cfg->stall_us;
    int content[MODEL_DESC];
    int queue[MODEL_DESC - 1];
    int queued = 0;
    int ring[MODEL_RING];
    int ring_head = 0, ring_count = 0;
    int32_t played_at[MODEL_BLOCKS];
    enum { WAIT, RUN, BLOCKED } state = WAIT;
    int pending = -1;
    bool want = false;       /* the consumer has something to do (it runs unless stalled) */
    bool watch = false;      /* playback_task()'s watch_dma */
    unsigned ovf = 0, seen = 0;
    uint32_t seed = cfg->seed;
    model_result_t r = {0, 0, 0, 0, INT32_MAX, INT32_MIN};

    for (int d = 0; d < MODEL_DESC; d++) {
        content[d] = -1;
    }
    for (int b = 0; b < MODEL_BLOCKS; b++) {
        played_at[b] = -1;
    }
    /* Idle DMA (zeros): descriptor 0 plays until phase_us, 1..3 are free (they ended before). */
    int playing = 0;
    int64_t boundary = cfg->phase_us;
    for (int d = 1; d < MODEL_DESC; d++) {
        queue[queued++] = d;
    }
    int next_block = 0;
    int64_t next_arrival = 0;

    for (;;) {
        int64_t now;
        if (next_block < MODEL_BLOCKS && next_arrival <= boundary) {
            now = next_arrival;
            TEST_ASSERT_TRUE(ring_count < MODEL_RING);
            ring[(ring_head + ring_count) % MODEL_RING] = next_block;
            ring_count++;
            next_block++;
            seed = seed * 1103515245u + 12345u;
            next_arrival = (int64_t)next_block * blk_us +
                           (cfg->jitter_us ? (int64_t)((seed >> 8) % (uint32_t)(cfg->jitter_us + 1)) : 0);
            want = want || (state == WAIT && ring_count >= (int)cfg->start_blocks);
        } else {
            if (boundary > (int64_t)MODEL_BLOCKS * blk_us) {
                break;
            }
            now = boundary;
            int finished = playing;
            content[finished] = -1; /* auto_clear */
            if (queued == MODEL_DESC - 1) {
                model_pop(queue, &queued);
                ovf++; /* on_send_q_ovf: the next descriptor starts without new data */
                r.silent += state != WAIT && watch;
            }
            queue[queued++] = finished;
            playing = (playing + 1) % MODEL_DESC;
            if (content[playing] >= 0) {
                played_at[content[playing]] = (int32_t)boundary;
            }
            boundary += blk_us;
            want = want || state == BLOCKED;
        }
        /* The consumer runs at `now` unless stalled; a stalled one runs at the stall's end, before any
         * later event (nothing else happens in between that it could see). */
        if (!want) {
            continue;
        }
        if (cfg->stall_us > 0 && now >= cfg->stall_at_us && now < stall_end) {
            int64_t next_event = boundary < next_arrival || next_block >= MODEL_BLOCKS ? boundary : next_arrival;
            if (next_event <= stall_end) {
                continue; /* still stalled at the next event */
            }
        }
        for (;;) {
            if (state == BLOCKED) {
                if (queued == 0) {
                    break;
                }
                content[queue[0]] = pending;
                model_pop(queue, &queued);
                state = RUN;
            } else if (state == WAIT) {
                if (ring_count < (int)cfg->start_blocks) {
                    break;
                }
                state = RUN;
                watch = false;
                continue;
            } else {
                if (ring_count == 0) {
                    r.underruns++;
                    state = WAIT;
                    break;
                }
                int b = ring[ring_head];
                ring_head = (ring_head + 1) % MODEL_RING;
                ring_count--;
                if (queued == 0) {
                    state = BLOCKED;
                    pending = b;
                    break;
                }
                content[queue[0]] = b;
                model_pop(queue, &queued);
            }
            /* After a write: playback_task()'s late check. */
            if (!watch) {
                watch = true;
            } else if (ovf != seen && cfg->recover) {
                unsigned d = ovf - seen;
                r.late += d;
                while (d-- > 0 && ring_count > 0) {
                    ring_head = (ring_head + 1) % MODEL_RING;
                    ring_count--;
                }
            }
            seen = ovf;
        }
        want = false;
    }
    for (int b = MODEL_BLOCKS / 2; b < MODEL_BLOCKS - 2 * MODEL_DESC; b++) {
        if (played_at[b] < 0) {
            r.unplayed++;
            continue;
        }
        int32_t lat = played_at[b] - b * blk_us;
        r.lat_min_us = lat < r.lat_min_us ? lat : r.lat_min_us;
        r.lat_max_us = lat > r.lat_max_us ? lat : r.lat_max_us;
    }
    return r;
}

static model_result_t model_playback(unsigned start_blocks, int32_t phase_us, int32_t jitter_us, uint32_t seed)
{
    const model_cfg_t cfg = {start_blocks, phase_us, jitter_us, seed, 0, 0, false};
    model_result_t r = model_run(&cfg);
    TEST_ASSERT_EQUAL_UINT(0, r.unplayed);
    TEST_ASSERT_EQUAL_UINT(0, r.silent);
    return r;
}

/* With the default cushion the playback never runs dry, at any phase between the two block clocks and
 * with the audio task up to 4 ms late (2026-10-08: we measured block_max 2-5 ms, i.e. a tap's time
 * within the block varies by about 3 ms; so the cushion stays 10 ms), and every block plays within half a block (plus that lateness)
 * of the latency reported to audio_hub. */
static void test_playback_latency_matches_report(void)
{
    const unsigned blocks = monitor_src_start_blocks(10);
    const int32_t reported = (int32_t)monitor_src_ring_dma_us(blocks);
    const int32_t jitters[] = {0, 1000, 2000, 4000};
    for (unsigned j = 0; j < sizeof jitters / sizeof jitters[0]; j++) {
        for (int32_t phase = 1; phase <= 5000; phase += 125) {
            for (uint32_t seed = 1; seed <= 3; seed++) {
                model_result_t r = model_playback(blocks, phase, jitters[j], seed);
                TEST_ASSERT_EQUAL_UINT(0, r.underruns);
                TEST_ASSERT_TRUE(r.lat_min_us >= reported - 2500);
                TEST_ASSERT_TRUE(r.lat_max_us <= reported + 2500 + jitters[j]);
                if (jitters[j] == 0) {
                    TEST_ASSERT_EQUAL_INT32(r.lat_min_us, r.lat_max_us); /* one clock: a fixed latency */
                }
            }
        }
    }
}

/* What changed on 2026-10-01: starting at the DMA's own 4 blocks (the old 20 ms prefill), the ring ran
 * dry right after the start at almost every phase (a 5 ms hole in the sound and an underrun counted). */
static void test_old_prefill_ran_dry(void)
{
    unsigned dry = 0, runs = 0;
    for (int32_t phase = 1; phase <= 5000; phase += 125) {
        model_result_t r = model_playback(MONITOR_SRC_DMA_DESC, phase, 0, 1);
        dry += r.underruns > 0;
        runs++;
    }
    TEST_ASSERT_TRUE(dry * 10 >= runs * 9);
}

/* ---- Clicks (2026-10-08): a playback task kept from running on core 1 ---- */

/* The DMA's 4 blocks carry the speaker through a stall of up to 15 ms at any phase: no silent block,
 * and the latency stays the reported one. */
static void test_short_stall_is_covered_by_the_dma(void)
{
    const unsigned blocks = monitor_src_start_blocks(10);
    for (int32_t phase = 1; phase <= 5000; phase += 125) {
        model_cfg_t cfg = {blocks, phase, 0, 1, 500000 + phase % 5000, 14900, true};
        model_result_t base = model_playback(blocks, phase, 0, 1);
        model_result_t r = model_run(&cfg);
        TEST_ASSERT_EQUAL_UINT(0, r.silent);
        TEST_ASSERT_EQUAL_UINT(0, r.late);
        TEST_ASSERT_EQUAL_UINT(0, r.underruns);
        TEST_ASSERT_EQUAL_INT32(base.lat_min_us, r.lat_min_us);
        TEST_ASSERT_EQUAL_INT32(base.lat_max_us, r.lat_max_us);
    }
}

/* What the kit did until 2026-10-08 (mon_out at priority 4 under the multicast sender, which runs 12-17 ms
 * of every 20 ms plus direct copies): a 30 ms stall makes the DMA play silent blocks (a click), nothing
 * counted them (the ring did not run dry: underruns 0), and every later block played that much later
 * than reported, for good: the ring kept the backlog, so stalls add up until the ring overflows. */
static void test_long_stall_without_the_late_check(void)
{
    const unsigned blocks = monitor_src_start_blocks(10);
    for (int32_t phase = 1; phase <= 5000; phase += 125) {
        for (int32_t at = 0; at < 5000; at += 1000) {
            model_cfg_t cfg = {blocks, phase, 0, 1, 500000 + at, 30000, false};
            model_result_t base = model_playback(blocks, phase, 0, 1);
            model_result_t r = model_run(&cfg);
            TEST_ASSERT_TRUE(r.silent >= 2);
            TEST_ASSERT_EQUAL_UINT(0, r.underruns);
            TEST_ASSERT_EQUAL_UINT(0, r.unplayed);
            TEST_ASSERT_EQUAL_INT32(base.lat_min_us + (int32_t)(r.silent * MONITOR_SRC_BLOCK_US), r.lat_min_us);
            TEST_ASSERT_EQUAL_INT32(r.lat_min_us, r.lat_max_us);
        }
    }
}

/* With playback_task()'s late check: every silent block is counted (stats.late), as many blocks are
 * skipped, and the blocks after the stall play at exactly the reported latency again. */
static void test_long_stall_is_counted_and_recovered(void)
{
    const unsigned blocks = monitor_src_start_blocks(10);
    const int32_t stalls[] = {20000, 30000, 45000};
    for (unsigned s = 0; s < sizeof stalls / sizeof stalls[0]; s++) {
        for (int32_t phase = 1; phase <= 5000; phase += 125) {
            for (int32_t at = 0; at < 5000; at += 1000) {
                model_cfg_t cfg = {blocks, phase, 0, 1, 500000 + at, stalls[s], true};
                model_result_t base = model_playback(blocks, phase, 0, 1);
                model_result_t r = model_run(&cfg);
                TEST_ASSERT_EQUAL_UINT(r.silent, r.late);
                TEST_ASSERT_TRUE(r.late >= (unsigned)(stalls[s] / (int32_t)MONITOR_SRC_BLOCK_US) - 3);
                TEST_ASSERT_EQUAL_UINT(0, r.underruns);
                TEST_ASSERT_EQUAL_UINT(0, r.unplayed); /* the skipped blocks are all in the first half */
                TEST_ASSERT_EQUAL_INT32(base.lat_min_us, r.lat_min_us);
                TEST_ASSERT_EQUAL_INT32(base.lat_max_us, r.lat_max_us);
            }
        }
    }
}

/* The ring side of the late check: the oldest whole blocks go, at most what the ring holds. */
static void test_skip_late(void)
{
    const size_t blk = MONITOR_SRC_PIECE_FRAMES * sizeof(int16_t);
    int16_t piece[MONITOR_SRC_PIECE_FRAMES];
    feed_reset(sizeof s_ring_mem);
    for (int b = 0; b < 5; b++) {
        for (size_t i = 0; i < MONITOR_SRC_PIECE_FRAMES; i++) {
            piece[i] = (int16_t)(b * 1000 + (int)i);
        }
        TEST_ASSERT_TRUE(audio_ring_write_all(&s_ring, piece, blk));
    }
    TEST_ASSERT_EQUAL_UINT(0, monitor_src_skip_late(&s_ring, 0));
    TEST_ASSERT_EQUAL_UINT(2, monitor_src_skip_late(&s_ring, 2));
    TEST_ASSERT_EQUAL_UINT(3 * blk, audio_ring_level(&s_ring));
    TEST_ASSERT_TRUE(audio_ring_read_all(&s_ring, piece, blk));
    TEST_ASSERT_EQUAL_INT16(2000, piece[0]); /* blocks 0 and 1 went */
    TEST_ASSERT_EQUAL_UINT(2, monitor_src_skip_late(&s_ring, 10));
    TEST_ASSERT_EQUAL_UINT(0, audio_ring_level(&s_ring));
    TEST_ASSERT_EQUAL_UINT(0, monitor_src_skip_late(&s_ring, 1));
}

/* ---- Fades ---- */

static void test_ramp(void)
{
    int16_t up[FRAMES], down[FRAMES];
    for (size_t i = 0; i < FRAMES; i++) {
        up[i] = 24000;
        down[i] = -24000;
    }
    monitor_src_ramp(up, FRAMES, true);
    monitor_src_ramp(down, FRAMES, false);
    TEST_ASSERT_EQUAL_INT16(0, up[0]);
    TEST_ASSERT_EQUAL_INT16(24000 * (FRAMES - 1) / FRAMES, up[FRAMES - 1]);
    TEST_ASSERT_EQUAL_INT16(-24000, down[0]);
    TEST_ASSERT_EQUAL_INT16(-24000 / FRAMES, down[FRAMES - 1]);
    for (size_t i = 1; i < FRAMES; i++) {
        TEST_ASSERT_TRUE(up[i] >= up[i - 1]);
        TEST_ASSERT_TRUE(down[i] >= down[i - 1]); /* towards 0 from below */
        TEST_ASSERT_TRUE(up[i] - up[i - 1] <= 24000 / FRAMES + 1);
    }
    int16_t full[2] = {INT16_MAX, INT16_MIN};
    monitor_src_ramp(full, 2, false); /* no overflow at full scale */
    TEST_ASSERT_EQUAL_INT16(INT16_MAX, full[0]);
    TEST_ASSERT_EQUAL_INT16(INT16_MIN / 2, full[1]);
}

void run_monitor_out_tests(void)
{
    RUN_TEST(test_pack_roundtrip);
    RUN_TEST(test_usb8_channels_0_to_7);
    RUN_TEST(test_usb4_channels);
    RUN_TEST(test_broadcast_feed);
    RUN_TEST(test_one_tap_per_selection);
    RUN_TEST(test_usb_tap_idle);
    RUN_TEST(test_zero_frames);
    RUN_TEST(test_feed_broadcast_from_local_tap);
    RUN_TEST(test_feed_usb_and_off);
    RUN_TEST(test_feed_no_source);
    RUN_TEST(test_feed_drops_when_full);
    RUN_TEST(test_feed_long_block);
    RUN_TEST(test_start_blocks_and_latency);
    RUN_TEST(test_playback_latency_matches_report);
    RUN_TEST(test_old_prefill_ran_dry);
    RUN_TEST(test_short_stall_is_covered_by_the_dma);
    RUN_TEST(test_long_stall_without_the_late_check);
    RUN_TEST(test_long_stall_is_counted_and_recovered);
    RUN_TEST(test_skip_late);
    RUN_TEST(test_ramp);
}
