/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The S31 TDM buses' blocks (s31tdm, 2026-10-24; hub_tdm.h, docs/runbooks/p4-audio-s31tdm.md): the 24-bit words a slot
 * carries (24 bits left-aligned in 32, rounded, low byte 0), the one-board fold, the 4-channel broadcast feed from
 * 4-slot buses, the per-slot meters, the 32-bit delay line of the Auracast path, and the slot mapping end to end: a
 * show profile through router_map_from_profile_slots() and a 4-slot router to the words on bus A/B slot 0..3, as the
 * audio task runs them.
 */
#include "hub_delay.h"
#include "hub_feed.h"
#include "hub_tdm.h"
#include "router.h"
#include "router_profile.h"
#include "show_profile.h"
#include "unity.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define F   240
#define S   HUB_TDM_SLOTS
#define N16 16
#define PH  ROUTER_PHONE_FEEDS_ALL

_Static_assert(HUB_TDM_SLOTS == ROUTER_TDM_SLOTS && HUB_TDM_BUSES == ROUTER_BUSES && HUB_TDM_SIDES == ROUTER_SIDES,
               "hub_tdm.h and router.h must agree");

/* ------------------------------------------------------------------------- */
/* The 24-bit word                                                            */
/* ------------------------------------------------------------------------- */

static void test_word24_keeps_24_bits_and_rounds_the_rest(void)
{
    /* A 24-bit sample (low byte 0) passes unchanged, all of it, at both ends of the range. */
    static const int32_t keep[] = {0, 256, -256, 0x12345600, -0x12345600, 0x7FFFFF00, INT32_MIN, 0x00000100};
    for (size_t i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        TEST_ASSERT_EQUAL_HEX32((uint32_t)keep[i], (uint32_t)hub_tdm_word24(keep[i]));
    }
    /* The low byte rounds half up, the word's low byte is always 0. */
    TEST_ASSERT_EQUAL_INT32(0, hub_tdm_word24(0x7F));
    TEST_ASSERT_EQUAL_INT32(0x100, hub_tdm_word24(0x80));
    TEST_ASSERT_EQUAL_INT32(0x100, hub_tdm_word24(0x17F));
    TEST_ASSERT_EQUAL_INT32(0, hub_tdm_word24(-0x80));
    TEST_ASSERT_EQUAL_INT32(-0x100, hub_tdm_word24(-0x81));
    /* Full scale saturates instead of wrapping to the negative end. */
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00u, (uint32_t)hub_tdm_word24(INT32_MAX));
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00u, (uint32_t)hub_tdm_word24(0x7FFFFF80));
    for (int32_t v = -70000; v < 70000; v += 37) {
        const int32_t w = hub_tdm_word24(v * 1021);
        TEST_ASSERT_EQUAL_INT32(0, w & 0xFF);
        TEST_ASSERT_TRUE(llabs((long long)w - (long long)v * 1021) <= 128);
    }
    /* A 16-bit sample (s16 << 16) is a 24-bit one with the low 8 of the 24 bits 0. */
    TEST_ASSERT_EQUAL_INT32(-32768 * 65536, hub_tdm_word24(-32768 * 65536));
    TEST_ASSERT_EQUAL_INT32(12345 * 65536, hub_tdm_word24(12345 * 65536));
}

/* ------------------------------------------------------------------------- */
/* Blocks: pack, fold, feed, join/split                                       */
/* ------------------------------------------------------------------------- */

static int32_t sample(int bus, int slot, int i)
{
    int32_t v = (int32_t)((bus * 4 + slot + 1) * 100000 + i * 13);
    return ((bus + slot + i) % 2 ? -v : v) * 256 + (i % 3) * 40; /* 24 bits and a low byte to round */
}

static void fill(int32_t *b0, int32_t *b1)
{
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < S; s++) {
            b0[i * S + s] = sample(0, s, i);
            b1[i * S + s] = sample(1, s, i);
        }
    }
}

static void test_pack_without_fold_is_word24_in_place(void)
{
    static int32_t b0[S * F], b1[S * F];
    fill(b0, b1);
    hub_tdm_pack(b0, b1, F, false, false);
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < S; s++) {
            TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(0, s, i)), b0[i * S + s]);
            TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(1, s, i)), b1[i * S + s]);
        }
    }
}

/* One S31 on bus A: board B slot 0, 1 join bus A slot 2, 3; bus B is sent as it is. */
static void test_pack_one_board_folds_board_b_onto_bus_a(void)
{
    static int32_t b0[S * F], b1[S * F];
    fill(b0, b1);
    for (int i = 0; i < F; i++) { /* the default profile: nothing on bus A slots 2-3 */
        b0[i * S + 2] = b0[i * S + 3] = 0;
    }
    hub_tdm_pack(b0, b1, F, true, false);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(0, 0, i)), b0[i * S + 0]);
        TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(0, 1, i)), b0[i * S + 1]);
        TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(1, 0, i)), b0[i * S + 2]);
        TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(1, 1, i)), b0[i * S + 3]);
        for (int s = 0; s < S; s++) {
            TEST_ASSERT_EQUAL_INT32(hub_tdm_word24(sample(1, s, i)), b1[i * S + s]);
        }
    }
    /* Both full scale (a profile that uses both, which validation forbids): saturated, never wrapped. */
    int32_t a[S] = {0, 0, INT32_MAX, INT32_MIN}, b[S] = {INT32_MAX, INT32_MIN, 0, 0};
    hub_tdm_pack(a, b, 1, true, false);
    TEST_ASSERT_EQUAL_HEX32(0x7FFFFF00u, (uint32_t)a[2]);
    TEST_ASSERT_EQUAL_HEX32(0x80000000u, (uint32_t)a[3]);
}

/* ------------------------------------------------------------------------- */
/* Slot tag (2026-10-27, contract integ-tdm-s31.md section 7)                 */
/* ------------------------------------------------------------------------- */

/* Word w of a tagged frame: the tag 0xA0 | slot in bits 7..0, the expected 24-bit word in bits 31..8, bit-exact. */
static void assert_tagged(int32_t want24, unsigned slot, int32_t w)
{
    TEST_ASSERT_EQUAL_HEX32(0xA0u | slot, (uint32_t)w & 0xFFu);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)want24 & 0xFFFFFF00u, (uint32_t)w & 0xFFFFFF00u);
}

static void test_tag_frames_4_and_8_slots(void)
{
    static const int32_t words[] = {0, 0x12345600, -0x12345600, 0x7FFFFF00, INT32_MIN, 0x000001FF, -1};
    for (unsigned slot = 0; slot < HUB_TDM_TAG_MAX_SLOTS; slot++) {
        for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
            assert_tagged(words[i], slot, hub_tdm_tag(words[i], slot));
        }
    }
    static const unsigned widths[] = {4, 8};
    for (size_t k = 0; k < 2; k++) {
        const unsigned slots = widths[k];
        static int32_t w[8 * F], orig[8 * F];
        for (unsigned i = 0; i < slots * F; i++) {
            orig[i] = w[i] = hub_tdm_word24((int32_t)(i * 2654435761u)); /* 24-bit words, all signs */
        }
        hub_tdm_tag_frames(w, F, slots);
        for (unsigned i = 0; i < F; i++) {
            for (unsigned s = 0; s < slots; s++) {
                assert_tagged(orig[i * slots + s], s, w[i * slots + s]);
            }
        }
        /* tagging again changes nothing (the low byte is replaced, not added to) */
        memcpy(orig, w, sizeof w);
        hub_tdm_tag_frames(w, F, slots);
        TEST_ASSERT_EQUAL_MEMORY(orig, w, sizeof w);
    }
}

/* Both buses, fold off and on: every slot carries its own number, bits 31..8 are the untagged pack's words. */
static void test_pack_tags_every_slot_of_both_buses(void)
{
    static int32_t b0[S * F], b1[S * F], u0[S * F], u1[S * F];
    for (int fold = 0; fold < 2; fold++) {
        fill(b0, b1);
        fill(u0, u1);
        hub_tdm_pack(b0, b1, F, fold != 0, true);
        hub_tdm_pack(u0, u1, F, fold != 0, false);
        for (int i = 0; i < F; i++) {
            for (int s = 0; s < S; s++) {
                TEST_ASSERT_EQUAL_INT32(0, u0[i * S + s] & 0xFF);
                assert_tagged(u0[i * S + s], (unsigned)s, b0[i * S + s]);
                assert_tagged(u1[i * S + s], (unsigned)s, b1[i * S + s]);
            }
        }
    }
}

/* The meters read the words before the tag (and only word >> 12): tag on or off, the same levels to the bit. Silence
 * stays silence on the meter although every word on the wire is 0xA0..0xA3. */
static void test_meter_ignores_the_tag(void)
{
    static int32_t b0[S * F], b1[S * F], c0[S * F], c1[S * F];
    hub_tdm_meter_t mt, mu;
    hub_tdm_meter_reset(&mt);
    hub_tdm_meter_reset(&mu);
    for (int blk = 0; blk < 50; blk++) {
        fill(b0, b1);
        for (int i = 0; i < F; i++) {
            b0[i * S + 2] = 0; /* silent slots */
            b1[i * S + 3] = 0;
        }
        memcpy(c0, b0, sizeof b0);
        memcpy(c1, b1, sizeof b1);
        hub_tdm_pack_meter(&mt, b0, b1, F, blk % 2 != 0, true);
        hub_tdm_pack_meter(&mu, c0, c1, F, blk % 2 != 0, false);
    }
    TEST_ASSERT_EQUAL_MEMORY(&mu, &mt, sizeof mt);
    float rms[2][S], peak[2][S];
    hub_tdm_meter_dbfs(&mt, rms, peak);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, rms[1][3]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, peak[1][3]);
    TEST_ASSERT_EQUAL_HEX32(0xA3u, (uint32_t)b1[3]);
}

static void test_feed_is_board_times_two_plus_slot(void)
{
    static int32_t b0[S * F], b1[S * F], o0[2 * F], o1[2 * F];
    fill(b0, b1);
    hub_tdm_feed(b0, b1, o0, o1, F);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(sample(0, 0, i), o0[i * 2]);
        TEST_ASSERT_EQUAL_INT32(sample(0, 1, i), o0[i * 2 + 1]);
        TEST_ASSERT_EQUAL_INT32(hub_tdm_add_sat(sample(1, 0, i), sample(0, 2, i)), o1[i * 2]);
        TEST_ASSERT_EQUAL_INT32(hub_tdm_add_sat(sample(1, 1, i), sample(0, 3, i)), o1[i * 2 + 1]);
    }
    /* Board A slot 2 alone (board B slot 0 silent) is channel 2 sample for sample, and the other way round. */
    for (int i = 0; i < F; i++) {
        b1[i * S + 0] = 0;
        b0[i * S + 3] = 0;
    }
    hub_tdm_feed(b0, b1, o0, o1, F);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(sample(0, 2, i), o1[i * 2]);
        TEST_ASSERT_EQUAL_INT32(sample(1, 1, i), o1[i * 2 + 1]);
    }
}

static void test_join_split_round_trip(void)
{
    static int32_t b0[S * F], b1[S * F], j[HUB_TDM_WIDE * F], c0[S * F], c1[S * F];
    fill(b0, b1);
    hub_tdm_join(b0, b1, j, F);
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < S; s++) {
            TEST_ASSERT_EQUAL_INT32(sample(0, s, i), j[i * HUB_TDM_WIDE + s]);
            TEST_ASSERT_EQUAL_INT32(sample(1, s, i), j[i * HUB_TDM_WIDE + S + s]);
        }
    }
    hub_tdm_split(j, c0, c1, F);
    TEST_ASSERT_EQUAL_MEMORY(b0, c0, sizeof b0);
    TEST_ASSERT_EQUAL_MEMORY(b1, c1, sizeof b1);
}

static void test_from_stereo16(void)
{
    int16_t s0[2 * 3] = {1, -2, 32767, -32768, 100, 200}, s1[2 * 3] = {5, 6, 7, 8, 9, 10};
    int32_t b0[S * 3], b1[S * 3];
    memset(b0, 0x55, sizeof b0);
    memset(b1, 0x55, sizeof b1);
    hub_tdm_from_stereo16(s0, s1, b0, b1, 3);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT32((int32_t)s0[i * 2] * 65536, b0[i * S]);
        TEST_ASSERT_EQUAL_INT32((int32_t)s0[i * 2 + 1] * 65536, b0[i * S + 1]);
        TEST_ASSERT_EQUAL_INT32((int32_t)s1[i * 2] * 65536, b1[i * S]);
        TEST_ASSERT_EQUAL_INT32((int32_t)s1[i * 2 + 1] * 65536, b1[i * S + 1]);
        TEST_ASSERT_EQUAL_INT32(0, b0[i * S + 2]);
        TEST_ASSERT_EQUAL_INT32(0, b1[i * S + 3]);
    }
}

/* ------------------------------------------------------------------------- */
/* Per-slot meters                                                            */
/* ------------------------------------------------------------------------- */

static void test_meter_levels(void)
{
    static int32_t b0[S * F], b1[S * F];
    hub_tdm_meter_t m;
    hub_tdm_meter_reset(&m);
    float rms[2][S], peak[2][S];
    hub_tdm_meter_dbfs(&m, rms, peak); /* no frames yet */
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, rms[0][0]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, peak[1][3]);
    /* 5 s (1000 blocks): slot 0 a full-scale 1 kHz sine, slot 1 a -20 dBFS square, slot 2 silence, slot 3 one
     * sample of -1 at 24 bits; bus 1 slot 3 full-scale square (the sum of squares at its largest). */
    for (int blk = 0; blk < 1000; blk++) {
        for (int i = 0; i < F; i++) {
            const double t = (double)(blk * F + i) / 48000.0;
            b0[i * S + 0] = hub_tdm_word24((int32_t)lrint(sin(2.0 * M_PI * 1000.0 * t) * 2147483392.0));
            b0[i * S + 1] = hub_tdm_word24((i % 2 ? 1 : -1) * (int32_t)(0.1 * 2147483392.0));
            b0[i * S + 2] = 0;
            b0[i * S + 3] = (blk == 500 && i == 7) ? -256 : 0;
            for (int s = 0; s < S; s++) {
                b1[i * S + s] = s == 3 ? (int32_t)((i % 2) ? 0x7FFFFF00 : INT32_MIN) : 0;
            }
        }
        hub_tdm_meter_add(&m, b0, b1, F);
    }
    TEST_ASSERT_EQUAL_UINT32(240000, m.frames);
    hub_tdm_meter_dbfs(&m, rms, peak);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -3.01f, rms[0][0]);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, 0.0f, peak[0][0]);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -20.0f, rms[0][1]);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -20.0f, peak[0][1]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, rms[0][2]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, peak[0][2]);
    TEST_ASSERT_TRUE(peak[0][3] < -110.0f && peak[0][3] > -121.0f); /* below the 20-bit meter's step: near the floor */
    TEST_ASSERT_FLOAT_WITHIN(0.05f, 0.0f, rms[1][3]);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, 0.0f, peak[1][3]);
    TEST_ASSERT_EQUAL_FLOAT(-120.0f, rms[1][0]);
}

/* ------------------------------------------------------------------------- */
/* The 32-bit delay line (the Auracast path through T)                        */
/* ------------------------------------------------------------------------- */

#define DCAP (4 * F + F)

static void test_delay_line32_delays_24_bits_exactly(void)
{
    static int32_t mem[DCAP * HUB_TDM_WIDE], in[HUB_TDM_WIDE * F], out[HUB_TDM_WIDE * F];
    memset(mem, 0, sizeof mem);
    hub_delay_line32_t l;
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&l, mem, DCAP, HUB_TDM_WIDE));
    TEST_ASSERT_FALSE(hub_delay_line32_attach(&l, NULL, DCAP, HUB_TDM_WIDE));
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&l, mem, DCAP, HUB_TDM_WIDE));
    hub_delay_reader_t rd;
    const uint32_t d = 3 * F + 17; /* the line wraps several times below */
    hub_delay_reader_init(&rd, d, 0);
    for (int blk = 0; blk < 12; blk++) {
        for (int i = 0; i < F; i++) {
            for (int c = 0; c < HUB_TDM_WIDE; c++) {
                in[i * HUB_TDM_WIDE + c] = sample(c / S, c % S, blk * F + i);
            }
        }
        hub_delay_line32_write(&l, in, F);
        hub_delay_line32_read(&l, &rd, out, F);
        for (int i = 0; i < F; i++) {
            const int frame = blk * F + i - (int)d;
            for (int c = 0; c < HUB_TDM_WIDE; c++) {
                TEST_ASSERT_EQUAL_INT32(frame < 0 ? 0 : sample(c / S, c % S, frame), out[i * HUB_TDM_WIDE + c]);
            }
        }
    }
}

/* A change of delay crossfades as the 16-bit line does: the same weights (16-bit data agrees to the rounding), every
 * sample between the two positions, and after the fade the new delay exactly. */
static void test_delay_line32_crossfade_matches_the_16_bit_line(void)
{
    enum { CH = 2, XF = 300 };
    static int32_t mem32[DCAP * CH], in32[CH * F], out32[CH * F];
    static int16_t mem16[DCAP * CH], in16[CH * F], out16[CH * F];
    memset(mem32, 0, sizeof mem32);
    memset(mem16, 0, sizeof mem16);
    hub_delay_line32_t l32;
    hub_delay_line_t l16;
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&l32, mem32, DCAP, CH));
    TEST_ASSERT_TRUE(hub_delay_line_attach(&l16, mem16, DCAP, CH));
    hub_delay_reader_t r32, r16;
    hub_delay_reader_init(&r32, 100, XF);
    hub_delay_reader_init(&r16, 100, XF);
    for (int blk = 0; blk < 10; blk++) {
        if (blk == 4) {
            TEST_ASSERT_TRUE(hub_delay_reader_set(&r32, 500));
            TEST_ASSERT_TRUE(hub_delay_reader_set(&r16, 500));
        }
        for (int i = 0; i < F; i++) {
            const int n = blk * F + i;
            in16[i * CH] = (int16_t)(((n * 37) % 2001 - 1000) * 30);
            in16[i * CH + 1] = (int16_t)(((n * 91) % 3001 - 1500) * 20);
            in32[i * CH] = (int32_t)in16[i * CH] * 65536;
            in32[i * CH + 1] = (int32_t)in16[i * CH + 1] * 65536;
        }
        hub_delay_line32_write(&l32, in32, F);
        hub_delay_line_write(&l16, in16, F);
        hub_delay_line32_read(&l32, &r32, out32, F);
        hub_delay_line_read(&l16, &r16, out16, F);
        for (int i = 0; i < F * CH; i++) {
            TEST_ASSERT_TRUE(llabs((long long)out32[i] - (long long)out16[i] * 65536) <= 65536);
        }
    }
    TEST_ASSERT_TRUE(hub_delay_reader_settled(&r32));
    TEST_ASSERT_EQUAL_UINT32(500, hub_delay_reader_delay(&r32));
    for (int i = 0; i < F; i++) { /* the last block: the new delay, exactly */
        const int n = 9 * F + i - 500;
        TEST_ASSERT_EQUAL_INT32((int32_t)(int16_t)(((n * 37) % 2001 - 1000) * 30) * 65536, out32[i * CH]);
    }
    /* Full-scale opposites fade without leaving the range between them. */
    int32_t a = INT32_MIN, b = INT32_MAX;
    static int32_t m2[2 * F * 1];
    memset(m2, 0, sizeof m2);
    hub_delay_line32_t l;
    TEST_ASSERT_TRUE(hub_delay_line32_attach(&l, m2, 2 * F, 1));
    hub_delay_reader_t rd;
    hub_delay_reader_init(&rd, F, F);
    static int32_t blk1[F], o[F];
    for (int i = 0; i < F; i++) {
        blk1[i] = a;
    }
    hub_delay_line32_write(&l, blk1, F);
    for (int i = 0; i < F; i++) {
        blk1[i] = b;
    }
    hub_delay_line32_write(&l, blk1, F);
    TEST_ASSERT_TRUE(hub_delay_reader_set(&rd, 0));
    hub_delay_line32_read(&l, &rd, o, F);
    int32_t prev = INT32_MIN;
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_TRUE(o[i] >= prev); /* rising from the old (INT32_MIN) toward the new (INT32_MAX) */
        prev = o[i];
    }
    TEST_ASSERT_TRUE(o[F - 1] > 2000000000);
}

/* ------------------------------------------------------------------------- */
/* The slot mapping, end to end                                               */
/* ------------------------------------------------------------------------- */

/* What the audio task does with one block (audio_hub.c route_block() and tdm_out(), T off). */
typedef struct {
    router_t r;
    int32_t in[N16 * F];
    int32_t bus[2][S * F];
    int32_t phone[PH * F];
    int32_t feed[2][2 * F];  /* the 4-channel broadcast feed as two stereo 32-bit buses */
} pass_t;

static void pass_init(pass_t *p)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, 48000, N16);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = PH;
    cfg.bus_slots = ROUTER_TDM_SLOTS;
    TEST_ASSERT_TRUE(router_init(&p->r, &cfg));
}

static int32_t usb24(int c, int i) /* USB channel c (0-based), frame i: 24 bits MSB-justified */
{
    int32_t v = (int32_t)((c + 1) * 300000 + i * 11 + 1);
    return ((c + i) % 2 ? -v : v) * 256;
}

static void pass_run_tag(pass_t *p, bool one_board, bool tag)
{
    for (int i = 0; i < F; i++) {
        for (int c = 0; c < N16; c++) {
            p->in[i * N16 + c] = usb24(c, i);
        }
    }
    router_process_feeds(&p->r, p->in, F, p->bus[0], p->bus[1], p->phone);
    hub_tdm_feed(p->bus[0], p->bus[1], p->feed[0], p->feed[1], F);
    hub_tdm_pack(p->bus[0], p->bus[1], F, one_board, tag);
}

static void pass_run(pass_t *p, bool one_board)
{
    pass_run_tag(p, one_board, false);
}

/* The default profile (board A slots 0-1 = USB 1-2, board B slots 0-1 = USB 3-4) on the dev kit's one S31: with the
 * fold bus A carries USB 1-4 on slots 0-3, all 24 bits; the broadcast feed is USB 1-4 as before (phones). */
static void test_default_profile_reaches_one_s31_on_bus_a(void)
{
    static pass_t p;
    pass_init(&p);
    show_profile_t prof;
    show_profile_default_mono16(&prof, "Cinema");
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&prof, N16, ROUTER_TDM_SLOTS, &m));
    TEST_ASSERT_TRUE(router_set_map(&p.r, &m));
    pass_run(&p, true);
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < S; s++) {
            TEST_ASSERT_EQUAL_INT32(usb24(s, i), p.bus[0][i * S + s]); /* 24-bit words: bit-exact */
        }
        TEST_ASSERT_EQUAL_INT32(usb24(2, i), p.bus[1][i * S + 0]); /* bus B keeps board B (no S31 there today) */
        TEST_ASSERT_EQUAL_INT32(usb24(3, i), p.bus[1][i * S + 1]);
        TEST_ASSERT_EQUAL_INT32(0, p.bus[1][i * S + 2]);
        TEST_ASSERT_EQUAL_INT32(0, p.bus[1][i * S + 3]);
        TEST_ASSERT_EQUAL_INT32(usb24(0, i), p.feed[0][i * 2]);
        TEST_ASSERT_EQUAL_INT32(usb24(1, i), p.feed[0][i * 2 + 1]);
        TEST_ASSERT_EQUAL_INT32(usb24(2, i), p.feed[1][i * 2]);
        TEST_ASSERT_EQUAL_INT32(usb24(3, i), p.feed[1][i * 2 + 1]);
    }
    pass_run(&p, false); /* two S31s: bus A carries board A's two only */
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(usb24(0, i), p.bus[0][i * S + 0]);
        TEST_ASSERT_EQUAL_INT32(0, p.bus[0][i * S + 2]);
        TEST_ASSERT_EQUAL_INT32(0, p.bus[0][i * S + 3]);
    }
}

/* Option A as the profile will write it once slots 2-3 exist: board A slot 0..3 = USB 1..4 -> bus A slot 0..3, the
 * broadcast feed channels 0..3 = USB 1..4 (channel (board - 'A') * 2 + slot); board B slot 2 and 3 -> bus B slot 2, 3,
 * and a 16-bit-only test of the mix on a high slot. */
static void test_option_a_profile_board_and_slot_to_bus_and_slot(void)
{
    static pass_t p;
    pass_init(&p);
    show_profile_t prof;
    show_profile_default_mono16(&prof, "Cinema");
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        prof.bcast[i].board = 'A';
        prof.bcast[i].slot = (uint8_t)i;
        prof.bcast[i].usb_channel = (uint8_t)i;
    }
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&prof, N16, ROUTER_TDM_SLOTS, &m));
    TEST_ASSERT_TRUE(router_set_map(&p.r, &m));
    pass_run(&p, true); /* the fold adds board B's silent slots: no change */
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < S; s++) {
            TEST_ASSERT_EQUAL_INT32(usb24(s, i), p.bus[0][i * S + s]);
            TEST_ASSERT_EQUAL_INT32(0, p.bus[1][i * S + s]);
        }
        TEST_ASSERT_EQUAL_INT32(usb24(0, i), p.feed[0][i * 2]);
        TEST_ASSERT_EQUAL_INT32(usb24(1, i), p.feed[0][i * 2 + 1]);
        TEST_ASSERT_EQUAL_INT32(usb24(2, i), p.feed[1][i * 2]);
        TEST_ASSERT_EQUAL_INT32(usb24(3, i), p.feed[1][i * 2 + 1]);
    }
    prof.bcast[2].board = 'B'; /* USB 3 -> board B slot 2; USB 4 -> board B slot 3 mixed with USB 6 */
    prof.bcast[3].board = 'B';
    prof.bcast[3].mix = true;
    prof.bcast[3].mix_with = 5;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&prof, N16, ROUTER_TDM_SLOTS, &m));
    TEST_ASSERT_TRUE(router_set_map(&p.r, &m));
    pass_run(&p, false);
    for (int i = 0; i < F; i++) {
        TEST_ASSERT_EQUAL_INT32(usb24(0, i), p.bus[0][i * S + 0]);
        TEST_ASSERT_EQUAL_INT32(usb24(1, i), p.bus[0][i * S + 1]);
        TEST_ASSERT_EQUAL_INT32(0, p.bus[0][i * S + 2]);
        TEST_ASSERT_EQUAL_INT32(0, p.bus[0][i * S + 3]);
        TEST_ASSERT_EQUAL_INT32(usb24(2, i), p.bus[1][i * S + 2]);
        TEST_ASSERT_EQUAL_INT32(hub_tdm_word24((int32_t)(((int64_t)usb24(3, i) + usb24(5, i)) / 2)),
                                p.bus[1][i * S + 3]);
        TEST_ASSERT_EQUAL_INT32(0, p.feed[1][i * 2]); /* board B slots 2-3 are not in the 4-channel feed */
    }
}

/* Slot tag end to end (the show build): USB 1-4 on board A slots 0-3 reach bus A slot k with all 24 bits in bits 31..8
 * and 0xA0 | k below them; bus B is silent but tagged, so the S31 on it can find its frame too. The broadcast feed
 * (phones, taps) is taken before the packing: no tags in it. */
static void test_option_a_profile_with_slot_tags(void)
{
    static pass_t p;
    pass_init(&p);
    show_profile_t prof;
    show_profile_default_mono16(&prof, "Cinema");
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        prof.bcast[i].board = 'A';
        prof.bcast[i].slot = (uint8_t)i;
        prof.bcast[i].usb_channel = (uint8_t)i;
    }
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&prof, N16, ROUTER_TDM_SLOTS, &m));
    TEST_ASSERT_TRUE(router_set_map(&p.r, &m));
    pass_run_tag(&p, false, true);
    for (int i = 0; i < F; i++) {
        for (int s = 0; s < S; s++) {
            assert_tagged(usb24(s, i), (unsigned)s, p.bus[0][i * S + s]);
            TEST_ASSERT_EQUAL_HEX32(0xA0u | (unsigned)s, (uint32_t)p.bus[1][i * S + s]);
        }
        TEST_ASSERT_EQUAL_INT32(usb24(0, i), p.feed[0][i * 2]);
        TEST_ASSERT_EQUAL_INT32(usb24(3, i), p.feed[1][i * 2 + 1]);
    }
}

/* The phone feeds are not touched by the 4-slot buses: [phone.1..12] = USB 5..16, all 24 bits. */
static void test_phone_feeds_unchanged_with_tdm(void)
{
    static pass_t p;
    pass_init(&p);
    show_profile_t prof;
    show_profile_default_mono16(&prof, "Cinema");
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        prof.phone[i].enabled = true;
    }
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile_slots(&prof, N16, ROUTER_TDM_SLOTS, &m));
    TEST_ASSERT_TRUE(router_set_map(&p.r, &m));
    pass_run(&p, true);
    for (int i = 0; i < F; i++) {
        for (int j = 0; j < PH; j++) {
            TEST_ASSERT_EQUAL_INT32(usb24(4 + j, i), p.phone[i * PH + j]);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* The one-board fold, decided per profile (2026-10-25)                       */
/* ------------------------------------------------------------------------- */

static char ini_buf[65536];

/* A repo file into ini_buf (CRs removed); false when it is not in this tree. */
static bool read_repo_ini(const char *rel)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", SHOW_PROFILE_REPO_DIR, rel);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    size_t n = fread(ini_buf, 1, sizeof ini_buf - 1, f);
    fclose(f);
    TEST_ASSERT_TRUE_MESSAGE(n < sizeof ini_buf - 1, path);
    size_t w = 0;
    for (size_t r = 0; r < n; r++) {
        if (ini_buf[r] != '\r') {
            ini_buf[w++] = ini_buf[r];
        }
    }
    ini_buf[w] = '\0';
    return true;
}

static void profile_map(const show_profile_t *p, router_map_t *m)
{
    TEST_ASSERT_TRUE(router_map_from_profile_slots(p, N16, ROUTER_TDM_SLOTS, m));
}

/* tools/ui_sim/profiles/festival_mono16.ini: board A slots 0-1 + board B slots 0-1 -> the fold is on. */
static void test_fold_on_for_a_profile_with_board_b(void)
{
    TEST_ASSERT_TRUE(read_repo_ini("tools/ui_sim/profiles/festival_mono16.ini"));
    static show_profile_t p;
    show_parse_result_t res;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(ini_buf, strlen(ini_buf), &p, &res), res.message);
    TEST_ASSERT_EQUAL_CHAR('B', p.bcast[2].board);
    router_map_t m;
    profile_map(&p, &m);
    TEST_ASSERT_TRUE(hub_tdm_map_uses_board_b(&m));
    hub_tdm_fold_t f;
    hub_tdm_fold_init(&f, true);
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f)); /* before any map: the boot default, as before */
    TEST_ASSERT_TRUE(hub_tdm_fold_map(&f, &m)); /* the first decision is logged */
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    TEST_ASSERT_FALSE(hub_tdm_fold_map(&f, &m)); /* the same again: no new line */
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    /* Not a one-board build (two S31s): never on by itself. */
    hub_tdm_fold_init(&f, false);
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
    hub_tdm_fold_map(&f, &m);
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
}

/* kit_one_s31.ini (all four on board A slots 0..3; the file itself once contract/show-profile-slots4 is in this
 * tree, else the same layout built here) and a board-A-only profile on slots 0-1 -> the fold is off. */
static void test_fold_off_when_every_broadcast_is_on_board_a(void)
{
    static show_profile_t p;
    show_parse_result_t res;
    bool from_file = read_repo_ini("tools/ui_sim/profiles/kit_one_s31.ini") &&
                     show_profile_parse(ini_buf, strlen(ini_buf), &p, &res);
    if (!from_file) {
        show_profile_default_mono16(&p, "Cinema");
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            p.bcast[i].board = 'A';
            p.bcast[i].slot = (uint8_t)i;
            p.bcast[i].usb_channel = (uint8_t)i;
            p.bcast[i].enabled = true;
        }
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_EQUAL_CHAR('A', p.bcast[i].board);
    }
    router_map_t m;
    profile_map(&p, &m);
    TEST_ASSERT_FALSE(hub_tdm_map_uses_board_b(&m));
    TEST_ASSERT_TRUE(m.hi_on[0][0] && m.hi_on[0][1]); /* AD/KIDS on bus A slots 2-3 */
    hub_tdm_fold_t f;
    hub_tdm_fold_init(&f, true);
    TEST_ASSERT_TRUE(hub_tdm_fold_map(&f, &m));
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));

    /* Board A only on slots 0-1 (board B's broadcasts disabled): off as well. */
    show_profile_default_mono16(&p, "Cinema");
    p.bcast[2].enabled = false;
    p.bcast[3].enabled = false;
    profile_map(&p, &m);
    TEST_ASSERT_FALSE(hub_tdm_map_uses_board_b(&m));
    TEST_ASSERT_FALSE(hub_tdm_fold_map(&f, &m)); /* still off: no new line */
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
    /* A broadcast back on board B, on a high slot only: on (board B is used). */
    p.bcast[3].enabled = true;
    p.bcast[3].slot = 2;
    profile_map(&p, &m);
    TEST_ASSERT_TRUE(hub_tdm_map_uses_board_b(&m));
    TEST_ASSERT_TRUE(hub_tdm_fold_map(&f, &m));
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
}

/* "hub fold on|off" holds until the next map (profile load or apply), which decides again and drops it. */
static void test_fold_override_until_the_next_apply(void)
{
    show_profile_t p;
    show_profile_default_mono16(&p, "Cinema");
    router_map_t with_b, a_only;
    profile_map(&p, &with_b);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p.bcast[i].board = 'A';
        p.bcast[i].slot = (uint8_t)i;
    }
    profile_map(&p, &a_only);
    hub_tdm_fold_t f;
    hub_tdm_fold_init(&f, true);
    hub_tdm_fold_map(&f, &a_only);
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
    hub_tdm_fold_override(&f, true);
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    TEST_ASSERT_TRUE(hub_tdm_fold_map(&f, &a_only)); /* the next apply: the override ends (logged), off again */
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
    hub_tdm_fold_map(&f, &with_b);
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    hub_tdm_fold_override(&f, false); /* what the bench typed after every boot */
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
    hub_tdm_fold_override(&f, true);
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    hub_tdm_fold_override(&f, false);
    TEST_ASSERT_TRUE(hub_tdm_fold_map(&f, &with_b));
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    /* The override works on a two-S31 build too, and ends the same way. */
    hub_tdm_fold_init(&f, false);
    hub_tdm_fold_map(&f, &with_b);
    hub_tdm_fold_override(&f, true);
    TEST_ASSERT_TRUE(hub_tdm_fold_on(&f));
    TEST_ASSERT_TRUE(hub_tdm_fold_map(&f, &with_b));
    TEST_ASSERT_FALSE(hub_tdm_fold_on(&f));
}

static void no_gen(void *ctx, int16_t *out, size_t frames)
{
    (void)ctx;
    memset(out, 0, frames * sizeof *out);
}

/* The routing test's generators (map.ovr) do not count as board B use. */
static void test_fold_ignores_generators(void)
{
    show_profile_t p;
    show_profile_default_mono16(&p, "Cinema");
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p.bcast[i].board = 'A';
        p.bcast[i].slot = (uint8_t)i;
    }
    router_map_t m;
    profile_map(&p, &m);
    m.ovr[1][0].gen = no_gen;
    TEST_ASSERT_FALSE(hub_tdm_map_uses_board_b(&m));
}

void run_hub_tdm_tests(void);

void run_hub_tdm_tests(void)
{
    RUN_TEST(test_word24_keeps_24_bits_and_rounds_the_rest);
    RUN_TEST(test_pack_without_fold_is_word24_in_place);
    RUN_TEST(test_pack_one_board_folds_board_b_onto_bus_a);
    RUN_TEST(test_tag_frames_4_and_8_slots);
    RUN_TEST(test_pack_tags_every_slot_of_both_buses);
    RUN_TEST(test_meter_ignores_the_tag);
    RUN_TEST(test_feed_is_board_times_two_plus_slot);
    RUN_TEST(test_join_split_round_trip);
    RUN_TEST(test_from_stereo16);
    RUN_TEST(test_meter_levels);
    RUN_TEST(test_delay_line32_delays_24_bits_exactly);
    RUN_TEST(test_delay_line32_crossfade_matches_the_16_bit_line);
    RUN_TEST(test_default_profile_reaches_one_s31_on_bus_a);
    RUN_TEST(test_option_a_profile_board_and_slot_to_bus_and_slot);
    RUN_TEST(test_option_a_profile_with_slot_tags);
    RUN_TEST(test_phone_feeds_unchanged_with_tdm);
    RUN_TEST(test_fold_on_for_a_profile_with_board_b);
    RUN_TEST(test_fold_off_when_every_broadcast_is_on_board_a);
    RUN_TEST(test_fold_override_until_the_next_apply);
    RUN_TEST(test_fold_ignores_generators);
}
