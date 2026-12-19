/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the 16-channel card's input ring and the 32-bit read's sample helpers (usb_ring.h,
 * p4-usb/show16; run as part of test_usb_audio). The source stands in for TinyUSB's receive FIFO: whole
 * frames of 16 channels x 4-byte subslots, numbered so order and loss show.
 */
#include <stdbool.h>
#include <string.h>

#include "unity.h"
#include "usb_pattern.h"
#include "usb_ring.h"

#define CH          16u
#define FRAME_BYTES (CH * 4u)

/* A FIFO of numbered frames (frame k carries the 24-bit pattern of frame k), capped like TinyUSB's. */
typedef struct {
    uint32_t next_in;  /* the next frame number the "host" sends */
    uint32_t next_out; /* the next frame number the FIFO hands out */
    uint32_t cap;      /* frames it holds at most (512 = TinyUSB's 32 KB for this card) */
    uint32_t lost;     /* frames the host sent while it was full */
    uint32_t peak;
    uint32_t calls;
    uint32_t short_after; /* hand out at most this many frames in total (UINT32_MAX = no limit) */
} fake_fifo_t;

static uint32_t fifo_level(const fake_fifo_t *f)
{
    return f->next_in - f->next_out;
}

static void host_sends(fake_fifo_t *f, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++) {
        if (fifo_level(f) >= f->cap) {
            f->lost++;
            f->next_out++; /* tu_fifo overwrites its oldest frame */
        }
        f->next_in++;
    }
    if (fifo_level(f) > f->peak) {
        f->peak = fifo_level(f);
    }
}

static uint32_t fifo_src(void *ctx, void *dst, uint32_t bytes)
{
    fake_fifo_t *f = ctx;
    f->calls++;
    uint32_t n = bytes / FRAME_BYTES;
    if (n > fifo_level(f)) {
        n = fifo_level(f);
    }
    if (f->short_after != UINT32_MAX && n > f->short_after) {
        n = f->short_after;
    }
    if (f->short_after != UINT32_MAX) {
        f->short_after -= n;
    }
    int32_t *out = dst;
    for (uint32_t i = 0; i < n; i++, f->next_out++) {
        for (unsigned c = 0; c < CH; c++) {
            out[i * CH + c] = usb_pattern24_word(c, f->next_out);
        }
    }
    return n * FRAME_BYTES;
}

static fake_fifo_t fifo(uint32_t cap)
{
    fake_fifo_t f = {.cap = cap, .short_after = UINT32_MAX};
    return f;
}

static int32_t s_store[64 * CH];
static int32_t s_out[64 * CH];

/* Frames in s_out carry frame numbers first .. first + n - 1 on every channel. */
static void assert_frames(const int32_t *buf, uint32_t first, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        for (unsigned c = 0; c < CH; c++) {
            TEST_ASSERT_EQUAL_HEX32((uint32_t)usb_pattern24_word(c, first + i), (uint32_t)buf[i * CH + c]);
        }
    }
}

static void test_ring_keeps_order_across_the_wrap(void)
{
    usb_ring_t r;
    usb_ring_init(&r, s_store, 64, FRAME_BYTES);
    fake_fifo_t f = fifo(512);
    uint32_t expect = 0;
    /* uneven steps so the read and write positions wrap at different places */
    for (unsigned round = 0; round < 40; round++) {
        host_sends(&f, 13 + round % 7);
        usb_ring_fill(&r, fifo_level(&f), fifo_src, &f);
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(64, usb_ring_frames(&r));
        const uint32_t want = 11 + round % 5;
        const uint32_t got = usb_ring_take(&r, s_out, want);
        assert_frames(s_out, expect, got);
        expect += got;
    }
    TEST_ASSERT_EQUAL_UINT32(0, f.lost);
    TEST_ASSERT_EQUAL_UINT32(f.next_out, expect + usb_ring_frames(&r));
}

static void test_ring_fill_stops_when_full_and_leaves_the_rest(void)
{
    usb_ring_t r;
    usb_ring_init(&r, s_store, 64, FRAME_BYTES);
    fake_fifo_t f = fifo(512);
    host_sends(&f, 100);
    TEST_ASSERT_EQUAL_UINT32(64, usb_ring_fill(&r, fifo_level(&f), fifo_src, &f));
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_space(&r));
    TEST_ASSERT_EQUAL_UINT32(36, fifo_level(&f)); /* still in TinyUSB's FIFO, not lost */
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_fill(&r, fifo_level(&f), fifo_src, &f));
    TEST_ASSERT_EQUAL_UINT32(10, usb_ring_take(&r, s_out, 10));
    assert_frames(s_out, 0, 10);
    TEST_ASSERT_EQUAL_UINT32(10, usb_ring_fill(&r, fifo_level(&f), fifo_src, &f)); /* two src calls: the wrap */
    TEST_ASSERT_EQUAL_UINT32(64, usb_ring_take(&r, s_out, 64));
    assert_frames(s_out, 10, 64);
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_take(&r, s_out, 5));
}

static void test_ring_short_source_and_no_buffer(void)
{
    usb_ring_t r;
    usb_ring_init(&r, s_store, 64, FRAME_BYTES);
    fake_fifo_t f = fifo(512);
    host_sends(&f, 40);
    f.short_after = 7;
    TEST_ASSERT_EQUAL_UINT32(7, usb_ring_fill(&r, fifo_level(&f), fifo_src, &f));
    TEST_ASSERT_EQUAL_UINT32(1, f.calls);
    usb_ring_clear(&r);
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_frames(&r));

    usb_ring_t none;
    usb_ring_init(&none, NULL, 64, FRAME_BYTES);
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_space(&none));
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_fill(&none, 10, fifo_src, &f));
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_take(&none, s_out, 10));
}

/* The show card's numbers (variant usb16): 12 frames every 250 us, TinyUSB's FIFO 512 frames (10.7 ms),
 * the ring 48 ms, a 16 ms cushion read 5 ms (240 frames) per block after moving TinyUSB's frames in.
 * TinyUSB's FIFO peaks at about one block plus a packet, the cushion sits in the ring, nothing is lost;
 * a block read 4 ms late (432 frames waiting) still fits TinyUSB's 512. */
static void test_ring_holds_the_16ms_cushion_behind_tinyusb(void)
{
    static int32_t ring_store[48 * 48 * CH];
    static int32_t block[(240 + 16 * 12) * CH];
    usb_ring_t r;
    usb_ring_init(&r, ring_store, 48 * 48, FRAME_BYTES);
    fake_fifo_t f = fifo(512);
    for (unsigned i = 0; i < 16 * 48 / 240; i++) { /* the prefill: the stream starts at the target */
        host_sends(&f, 240);
        usb_ring_fill(&r, fifo_level(&f), fifo_src, &f);
    }
    host_sends(&f, 16 * 48 % 240);
    usb_ring_fill(&r, fifo_level(&f), fifo_src, &f);
    f.peak = 0;
    uint32_t expect = 0;
    for (unsigned blk = 0; blk < 400; blk++) {
        const unsigned late_slots = blk == 200 ? 16 : 0; /* one block read 4 ms late, then on time again */
        for (unsigned slot = 0; slot < 20 + late_slots; slot++) {
            host_sends(&f, 12);
        }
        usb_ring_fill(&r, fifo_level(&f), fifo_src, &f);
        TEST_ASSERT_EQUAL_UINT32(0, fifo_level(&f));
        const uint32_t got = usb_ring_take(&r, block, 240 + late_slots * 12);
        TEST_ASSERT_EQUAL_UINT32(240 + late_slots * 12, got);
        TEST_ASSERT_EQUAL_HEX32((uint32_t)usb_pattern24_word(15, expect), (uint32_t)block[15]);
        TEST_ASSERT_EQUAL_HEX32((uint32_t)usb_pattern24_word(3, expect + got - 1), (uint32_t)block[(got - 1) * CH + 3]);
        expect += got;
        TEST_ASSERT_EQUAL_UINT32(16 * 48, usb_ring_frames(&r));
    }
    TEST_ASSERT_EQUAL_UINT32(0, f.lost);
    TEST_ASSERT_EQUAL_UINT32((20 + 16) * 12, f.peak); /* 432 of 512 frames: the late block */
}

/* TinyUSB's FIFO as bytes (tu_fifo_get_read_info(): a linear part, then the part from the buffer start). Its depth
 * here is not a whole number of frames, so frames straddle its wrap too. */
#define BF_DEPTH (40u * FRAME_BYTES + 32u)
typedef struct {
    uint8_t buf[BF_DEPTH];
    uint32_t rd, count, next_in;
} byte_fifo_t;

static void bf_send(byte_fifo_t *f, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++, f->next_in++) {
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(BF_DEPTH, f->count + FRAME_BYTES);
        for (unsigned c = 0; c < CH; c++) {
            const uint32_t w = (uint32_t)usb_pattern24_word(c, f->next_in);
            for (unsigned b = 0; b < 4; b++, f->count++) {
                f->buf[(f->rd + f->count) % BF_DEPTH] = (uint8_t)(w >> (8 * b));
            }
        }
    }
}

/* Plan, copy (memcpy standing in for the GDMA), commit; checks every plan's shape. */
static uint32_t planned_fill(usb_ring_t *r, byte_fifo_t *f)
{
    const uint32_t lin = f->rd + f->count <= BF_DEPTH ? f->count : BF_DEPTH - f->rd;
    usb_ring_copy_t c[USB_RING_COPIES_MAX];
    int n = -1;
    const uint32_t before = usb_ring_frames(r);
    const uint32_t frames = usb_ring_plan_fill(r, f->count / FRAME_BYTES, f->buf + f->rd, lin, f->buf,
                                               f->count - lin, c, &n);
    TEST_ASSERT_EQUAL_UINT32(before, usb_ring_frames(r)); /* a plan changes nothing */
    TEST_ASSERT_TRUE(n >= 0 && n <= USB_RING_COPIES_MAX);
    uint32_t bytes = 0;
    for (int i = 0; i < n; i++) {
        TEST_ASSERT_TRUE((uint8_t *)c[i].dst + c[i].bytes <= r->buf + r->cap_frames * FRAME_BYTES);
        TEST_ASSERT_TRUE(c[i].bytes > 0);
        memcpy(c[i].dst, c[i].src, c[i].bytes);
        bytes += c[i].bytes;
    }
    TEST_ASSERT_EQUAL_UINT32(frames * FRAME_BYTES, bytes);
    f->rd = (f->rd + bytes) % BF_DEPTH;
    f->count -= bytes;
    usb_ring_commit_fill(r, frames);
    return frames;
}

static uint32_t planned_take(usb_ring_t *r, void *dst, uint32_t want)
{
    usb_ring_copy_t c[USB_RING_COPIES_MAX];
    int n = -1;
    const uint32_t frames = usb_ring_plan_take(r, dst, want, c, &n);
    TEST_ASSERT_TRUE(n >= 0 && n <= 2);
    uint32_t bytes = 0;
    for (int i = 0; i < n; i++) {
        TEST_ASSERT_TRUE((const uint8_t *)c[i].src + c[i].bytes <= r->buf + r->cap_frames * FRAME_BYTES);
        memcpy(c[i].dst, c[i].src, c[i].bytes);
        bytes += c[i].bytes;
    }
    TEST_ASSERT_EQUAL_UINT32(frames * FRAME_BYTES, bytes);
    usb_ring_commit_take(r, frames);
    return frames;
}

/* The planned moves (CONFIG_HUB_USB_RING_DMA) hand over exactly what usb_ring_fill()/usb_ring_take() do: same
 * frames, same order, same counts, with the ring and TinyUSB's FIFO wrapping at different places. */
static void test_ring_plan_moves_as_fill_and_take(void)
{
    static int32_t store_b[64 * CH];
    static int32_t out_b[64 * CH];
    static byte_fifo_t bf;
    memset(&bf, 0, sizeof bf);
    usb_ring_t a, b;
    usb_ring_init(&a, s_store, 64, FRAME_BYTES);
    usb_ring_init(&b, store_b, 64, FRAME_BYTES);
    fake_fifo_t f = fifo(40);
    uint32_t expect = 0;
    unsigned three = 0;
    for (unsigned round = 0; round < 300; round++) {
        const uint32_t sent = 9 + round % 11;
        host_sends(&f, sent);
        bf_send(&bf, sent);
        const uint32_t fa = usb_ring_fill(&a, fifo_level(&f), fifo_src, &f);
        const uint32_t before = usb_ring_frames(&b);
        const uint32_t lin = bf.rd + bf.count <= BF_DEPTH ? bf.count : BF_DEPTH - bf.rd;
        const bool both_wrap = lin < bf.count && (b.rd + b.count) % 64 + bf.count / FRAME_BYTES > 64;
        three += both_wrap;
        TEST_ASSERT_EQUAL_UINT32(fa, planned_fill(&b, &bf));
        TEST_ASSERT_EQUAL_UINT32(before + fa, usb_ring_frames(&b));
        const uint32_t want = 10 + round % 13; /* a little more than sent: the FIFO never overflows */
        const uint32_t ga = usb_ring_take(&a, s_out, want);
        TEST_ASSERT_EQUAL_UINT32(ga, planned_take(&b, out_b, want));
        assert_frames(s_out, expect, ga);
        TEST_ASSERT_EQUAL_MEMORY(s_out, out_b, ga * FRAME_BYTES);
        expect += ga;
        TEST_ASSERT_EQUAL_UINT32(usb_ring_frames(&a), usb_ring_frames(&b));
    }
    TEST_ASSERT_EQUAL_UINT32(0, f.lost);
    TEST_ASSERT_TRUE(three > 0); /* the three-copy case (FIFO wrap and ring wrap in one move) was hit */
}

static void test_ring_plan_full_empty_and_no_buffer(void)
{
    static byte_fifo_t bf;
    memset(&bf, 0, sizeof bf);
    usb_ring_t r;
    usb_ring_init(&r, s_store, 16, FRAME_BYTES);
    bf_send(&bf, 20);
    TEST_ASSERT_EQUAL_UINT32(16, planned_fill(&r, &bf)); /* as many as fit */
    TEST_ASSERT_EQUAL_UINT32(4 * FRAME_BYTES, bf.count); /* the rest stays in TinyUSB's FIFO */
    TEST_ASSERT_EQUAL_UINT32(0, planned_fill(&r, &bf));
    TEST_ASSERT_EQUAL_UINT32(16, planned_take(&r, s_out, 40));
    assert_frames(s_out, 0, 16);
    TEST_ASSERT_EQUAL_UINT32(0, planned_take(&r, s_out, 1));

    usb_ring_copy_t c[USB_RING_COPIES_MAX];
    int n = -1;
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_plan_fill(&r, 10, bf.buf, FRAME_BYTES - 1, bf.buf, 0, c, &n)); /* no whole frame */
    TEST_ASSERT_EQUAL_INT(0, n);
    usb_ring_t none;
    usb_ring_init(&none, NULL, 64, FRAME_BYTES);
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_plan_fill(&none, 10, bf.buf, BF_DEPTH, bf.buf, 0, c, &n));
    TEST_ASSERT_EQUAL_INT(0, n);
    TEST_ASSERT_EQUAL_UINT32(0, usb_ring_plan_take(&none, s_out, 10, c, &n));
    TEST_ASSERT_EQUAL_INT(0, n);
    usb_ring_commit_take(&none, 0);
}

static void test_keep24_clears_the_padding_byte_only(void)
{
    int32_t s[4] = {0x123456FF, (int32_t)0xF0000001u, 0x7FFFFF00, (int32_t)0x800000AAu};
    usb_pcm_keep24(s, 4);
    TEST_ASSERT_EQUAL_HEX32(0x12345600u, (uint32_t)s[0]);
    TEST_ASSERT_EQUAL_HEX32(0xF0000000u, (uint32_t)s[1]);
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00u, (uint32_t)s[2]);
    TEST_ASSERT_EQUAL_HEX32(0x80000000u, (uint32_t)s[3]);
    TEST_ASSERT_TRUE(s[1] < 0 && s[3] < 0);
}

static void test_widen16_in_place(void)
{
    union {
        int16_t s16[16];
        int32_t s32[16];
    } u;
    for (int i = 0; i < 16; i++) {
        u.s16[i] = (int16_t)(i % 2 ? -1000 * i : 1000 * i + 7);
    }
    u.s16[15] = INT16_MIN;
    u.s16[14] = INT16_MAX;
    int16_t ref[16];
    memcpy(ref, u.s16, sizeof ref);
    usb_pcm_widen16(u.s32, 16);
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_INT32((int32_t)ref[i] * 65536, u.s32[i]);
    }
}

void run_usb_ring_tests(void);
void run_usb_ring_tests(void)
{
    RUN_TEST(test_ring_keeps_order_across_the_wrap);
    RUN_TEST(test_ring_fill_stops_when_full_and_leaves_the_rest);
    RUN_TEST(test_ring_short_source_and_no_buffer);
    RUN_TEST(test_ring_holds_the_16ms_cushion_behind_tinyusb);
    RUN_TEST(test_ring_plan_moves_as_fill_and_take);
    RUN_TEST(test_ring_plan_full_empty_and_no_buffer);
    RUN_TEST(test_keep24_clears_the_padding_byte_only);
    RUN_TEST(test_widen16_in_place);
}
