/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host tests of hub_enc_stereo (ADR-0036 S2, docs/p4-enc.md section 12 "The hub"): the layout latched at frame starts,
 * the cap and the placement, rule 3's mix where the card cannot take a stream, the pack's bytes, every layout valid
 * for enc_link, and the records' check against the frame's stereo bits and the TOC. */
#include <string.h>

#include "enc_link.h"
#include "hub_enc_stereo.h"
#include "router.h"
#include "unity.h"

#define FRAME (4u * ENC_LINK_BLOCK_FRAMES) /* 960: a 20 ms frame's tap positions */

static hub_enc_stereo_t s_st;

static hub_enc_layout_t block(uint64_t pos, uint16_t active, uint16_t want, unsigned stereo_max)
{
    hub_enc_layout_t lay;
    hub_enc_stereo_block(&s_st, pos, 4, active, want, stereo_max, &lay);
    return lay;
}

/* The block header the link task seals from a layout. */
static enc_link_a2b_hdr_t hdr_of(const hub_enc_layout_t *lay)
{
    return (enc_link_a2b_hdr_t){.type = ENC_A2B_PCM, .channels = 16, .frames = ENC_LINK_BLOCK_FRAMES, .session = 1,
                                .active_mask = lay->active, .stereo_mask = lay->stereo_mask,
                                .right_base = lay->right_base, .stereo_flags = lay->stereo_flags};
}

static void test_no_stereo_is_today(void)
{
    hub_enc_stereo_init(&s_st);
    for (uint64_t pos = 0; pos < 8 * ENC_LINK_BLOCK_FRAMES; pos += ENC_LINK_BLOCK_FRAMES) {
        const hub_enc_layout_t lay = block(pos, 0xFFFF, 0, 8);
        TEST_ASSERT_EQUAL_HEX16(0xFFFF, lay.active);
        TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask);
        TEST_ASSERT_EQUAL_UINT8(0, lay.right_base);
        TEST_ASSERT_EQUAL_HEX16(0, lay.mix);
        TEST_ASSERT_EQUAL_HEX16(0xFFFF, lay.wire);
        TEST_ASSERT_EQUAL(pos % FRAME == 0, lay.frame_start);
    }
    TEST_ASSERT_EQUAL_UINT32(0, s_st.frames_stereo);
}

/* 13 streams, streams 1 and 3 stereo: the highest free run, right_base 14 (docs/p4-enc.md section 12). */
static void test_latched_at_frame_start(void)
{
    hub_enc_stereo_init(&s_st);
    /* Mid-frame before any frame start: mono, the wanted one mixed. */
    hub_enc_layout_t lay = block(3 * ENC_LINK_BLOCK_FRAMES, 0x1FFF, 0x0005, 4);
    TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0005, lay.mix);

    lay = block(FRAME, 0x1FFF, 0x0005, 4);
    TEST_ASSERT_TRUE(lay.frame_start);
    TEST_ASSERT_EQUAL_HEX16(0x0005, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT8(14, lay.right_base);
    TEST_ASSERT_EQUAL_HEX16(0, lay.mix);
    TEST_ASSERT_EQUAL_HEX16(0xDFFF, lay.wire); /* 13 streams + rights 14, 15 */

    /* Mid-frame: a new stereo stream is mixed until the next frame; active changes wait for the frame too. */
    lay = block(FRAME + ENC_LINK_BLOCK_FRAMES, 0x0FFF, 0x0007, 4);
    TEST_ASSERT_EQUAL_HEX16(0x1FFF, lay.active);
    TEST_ASSERT_EQUAL_HEX16(0x0005, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0002, lay.mix);
    /* net_mcast takes stream 1 out of stereo: stream 3 is now the first, its right at 14. */
    lay = block(FRAME + 2 * ENC_LINK_BLOCK_FRAMES, 0x1FFF, 0x0004, 4);
    TEST_ASSERT_EQUAL_HEX16(0x0004, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT8(14, lay.right_base);
    TEST_ASSERT_EQUAL_HEX16(0, lay.mix);
    TEST_ASSERT_EQUAL_HEX16(0x5FFF, lay.wire);
    /* The next frame takes the new set: three rights, 13..15. */
    lay = block(2 * FRAME, 0x1FFF, 0x0007, 4);
    TEST_ASSERT_EQUAL_HEX16(0x0007, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT8(13, lay.right_base);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, lay.wire);
    TEST_ASSERT_EQUAL_UINT32(2, s_st.frames_stereo);
}

static void test_cap_and_room(void)
{
    hub_enc_stereo_init(&s_st);
    /* stereo_max 1: the lowest keeps stereo, the other is mixed. */
    hub_enc_layout_t lay = block(0, 0x1FFF, 0x0005, 1);
    TEST_ASSERT_EQUAL_HEX16(0x0001, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0004, lay.mix);
    TEST_ASSERT_EQUAL_UINT32(1, s_st.over_max);
    /* An encoder without stereo (stereo_max 0, every encoder before S2): all mixed, no stereo bit. */
    lay = block(FRAME, 0x1FFF, 0x0005, 0);
    TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0005, lay.mix);
    TEST_ASSERT_EQUAL_HEX16(0x1FFF, lay.wire);
    /* 16 streams: no free link channel, all mixed. */
    lay = block(2 * FRAME, 0xFFFF, 0x0003, 8);
    TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0003, lay.mix);
    TEST_ASSERT_EQUAL_UINT32(1, s_st.no_room);
    /* 14 streams, 3 wanted: room for 2, the highest is mixed. */
    lay = block(3 * FRAME, 0x3FFF, 0x0007, 8);
    TEST_ASSERT_EQUAL_HEX16(0x0003, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT8(14, lay.right_base);
    TEST_ASSERT_EQUAL_HEX16(0x0004, lay.mix);
    TEST_ASSERT_EQUAL_UINT32(2, s_st.no_room);
    /* A wanted stream that is not active is neither stereo nor mixed. */
    lay = block(4 * FRAME, 0x00FE, 0x0003, 8);
    TEST_ASSERT_EQUAL_HEX16(0x0002, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0, lay.mix);
}

static uint32_t s_rng = 12345u;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

static void test_random_layouts_are_valid(void)
{
    hub_enc_stereo_init(&s_st);
    for (unsigned b = 0; b < 40000; b++) {
        const uint64_t pos = (uint64_t)b * ENC_LINK_BLOCK_FRAMES;
        uint16_t active = (uint16_t)rnd();
        if (rnd() % 4 == 0) {
            active &= (uint16_t)((1u << (rnd() % 17)) - 1u); /* the streams on the low channels, as the plans */
        }
        const uint16_t want = (uint16_t)(rnd() & rnd());
        const hub_enc_layout_t lay = block(pos, active, want, rnd() % 10);
        const enc_link_a2b_hdr_t h = hdr_of(&lay);
        TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
        TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask & lay.mix);
        TEST_ASSERT_EQUAL_HEX16(lay.stereo_mask, lay.stereo_mask & lay.active);
        TEST_ASSERT_EQUAL_HEX16(lay.mix, lay.mix & lay.active);
        TEST_ASSERT_EQUAL_HEX16(lay.active, lay.wire & lay.active);
        TEST_ASSERT_TRUE(__builtin_popcount(lay.stereo_mask) <= (int)ENC_LINK_STEREO_MAX);
        for (unsigned c = 0; c < 16; c++) {
            const int r = enc_link_stereo_right(&h, c);
            if (r >= 0) {
                TEST_ASSERT_TRUE(lay.wire & (1u << r));
            }
        }
    }
    TEST_ASSERT_TRUE(s_st.frames_stereo > 1000);
    TEST_ASSERT_TRUE(s_st.no_room > 100);
}

/* The 16-channel card with streams 5 and 6 stereo (runbook p4-audio-stereo.md 4.1): stream 5 left 16 right 17, stream 6
 * left 18 right 19; stream 7 wanted stereo but over the cap: mixed from 20 / 21 of a 22-wide tap. */
static void test_pack_bytes(void)
{
    enum { TAP = 22, N = ENC_LINK_BLOCK_FRAMES };
    static int32_t src[N * TAP];
    for (unsigned i = 0; i < N; i++) {
        for (unsigned ch = 0; ch < TAP; ch++) {
            /* 24-bit samples, the extremes and odd sums included */
            int32_t v = (int32_t)((rnd() & 0xFFFFFFu) << 8);
            if (i == 0) {
                v = ch % 2 ? INT32_MIN : (int32_t)0x7FFFFF00;
            } else if (i == 1) {
                v = ch % 2 ? (int32_t)0x00000100 : (int32_t)0xFFFFFE00;
            }
            src[i * TAP + ch] = v;
        }
    }
    uint8_t chan[16], chan_r[16] = {0};
    for (unsigned c = 0; c < 16; c++) {
        chan[c] = (uint8_t)c;
    }
    chan[4] = 16, chan_r[4] = 17;
    chan[5] = 18, chan_r[5] = 19;
    chan[6] = 20, chan_r[6] = 21;
    chan[9] = HUB_ENC_NO_CHANNEL;

    hub_enc_stereo_init(&s_st);
    const hub_enc_layout_t lay = block(0, 0x03FF, 0x0070, 2); /* 10 streams; 5, 6, 7 wanted, room for 2 */
    TEST_ASSERT_EQUAL_HEX16(0x0030, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0040, lay.mix);
    TEST_ASSERT_EQUAL_UINT8(14, lay.right_base);

    static uint8_t pcm[16 * ENC_LINK_CHANNEL_BYTES];
    memset(pcm, 0xAA, sizeof pcm);
    hub_enc_stereo_pack(pcm, src, TAP, N, chan, chan_r, &lay);

    int32_t got[N];
    for (unsigned c = 0; c < 16; c++) {
        if (!(lay.wire & (1u << c))) {
            TEST_ASSERT_EQUAL_HEX8(0xAA, pcm[c * ENC_LINK_CHANNEL_BYTES]); /* not written */
            continue;
        }
        enc_link_pcm_get(pcm, c, N, got);
        for (unsigned i = 0; i < N; i++) {
            const int32_t *f = src + i * TAP;
            int32_t want;
            if (c == 4 || c == 5) {
                want = f[chan[c]]; /* the left */
            } else if (c == 14) {
                want = f[17]; /* stream 5's right */
            } else if (c == 15) {
                want = f[19]; /* stream 6's right */
            } else if (c == 6) {
                want = (int32_t)((uint32_t)router_mono_s32(f[20], f[21]) & 0xFFFFFF00u); /* rule 3, 24 bit */
            } else if (c == 9) {
                want = 0; /* no channel: silence */
            } else {
                want = f[c];
            }
            TEST_ASSERT_EQUAL_HEX32(want, got[i]);
        }
    }
}

/* ---- 2026-10-31: the encoder's room and free right channels (docs/p4-enc.md section 12) ---------------------------- */

/* An encoder of 2026-10-31 at the bench's K 1.8 and 9.0 mono encodes a core. */
static const hub_enc_card_t CARD = {.stereo_max = 2, .cost_x10 = 18, .room_x10 = 90, .caps = ENC_B2A_CAP_RIGHT_FREE};

static hub_enc_layout_t block_card(uint64_t pos, uint16_t active, uint16_t want, const hub_enc_card_t *card)
{
    hub_enc_layout_t lay;
    hub_enc_stereo_block_card(&s_st, pos, 4, active, want, card, &lay);
    return lay;
}

/* FINDING 1 of the bench (m1st2): streams 5 and 7 stereo, 6 and 8 off: both stereo now, rights 5 and 7. */
static void test_free_right_channels(void)
{
    hub_enc_stereo_init(&s_st);
    hub_enc_layout_t lay = block_card(0, 0xFF5F, 0x0050, &CARD);
    TEST_ASSERT_EQUAL_HEX16(0x0050, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX8(ENC_A2B_ST_RIGHT_FREE, lay.stereo_flags);
    TEST_ASSERT_EQUAL_UINT8(5, lay.right_base);
    TEST_ASSERT_EQUAL_HEX16(0, lay.mix);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, lay.wire);
    TEST_ASSERT_EQUAL_UINT32(0, s_st.no_room);
    TEST_ASSERT_EQUAL_UINT32(1, s_st.frames_free);
    TEST_ASSERT_EQUAL_HEX16(0, s_st.mono_room);
    enc_link_a2b_hdr_t h = hdr_of(&lay);
    TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
    TEST_ASSERT_EQUAL_INT(5, enc_link_stereo_right(&h, 4));
    TEST_ASSERT_EQUAL_INT(7, enc_link_stereo_right(&h, 6));

    /* The same with an encoder of 2026-10-30 (no RIGHT_FREE): stream 7 goes mono, said in mono_room. */
    const hub_enc_card_t old = {.stereo_max = 2, .cost_x10 = 18};
    hub_enc_stereo_init(&s_st);
    lay = block_card(0, 0xFF5F, 0x0050, &old);
    TEST_ASSERT_EQUAL_HEX16(0x0010, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX8(0, lay.stereo_flags);
    TEST_ASSERT_EQUAL_HEX16(0x0040, lay.mix);
    TEST_ASSERT_EQUAL_UINT32(1, s_st.no_room);
    TEST_ASSERT_EQUAL_HEX16(0x0040, s_st.mono_room);
    TEST_ASSERT_EQUAL_HEX16(0, s_st.mono_cap);
    TEST_ASSERT_EQUAL_UINT(2, hub_enc_stereo_told_max(&s_st, &old)); /* the reply's, as before */

    /* The pack puts each right channel where the encoder reads it. */
    enum { TAP = 20, N = ENC_LINK_BLOCK_FRAMES };
    static int32_t src[N * TAP];
    for (unsigned i = 0; i < N * TAP; i++) {
        src[i] = (int32_t)((rnd() & 0xFFFFFFu) << 8);
    }
    uint8_t chan[16], chan_r[16] = {0};
    for (unsigned c = 0; c < 16; c++) {
        chan[c] = (uint8_t)c;
    }
    chan[4] = 16, chan_r[4] = 17;
    chan[6] = 18, chan_r[6] = 19;
    hub_enc_stereo_init(&s_st);
    lay = block_card(0, 0xFF5F, 0x0050, &CARD);
    static uint8_t pcm[16 * ENC_LINK_CHANNEL_BYTES];
    hub_enc_stereo_pack(pcm, src, TAP, N, chan, chan_r, &lay);
    int32_t got[N];
    const unsigned expect[16] = {0, 1, 2, 3, 16, 17, 18, 19, 8, 9, 10, 11, 12, 13, 14, 15};
    for (unsigned c = 0; c < 16; c++) {
        enc_link_pcm_get(pcm, c, N, got);
        for (unsigned i = 0; i < N; i++) {
            TEST_ASSERT_EQUAL_HEX32((uint32_t)src[i * TAP + expect[c]] & 0xFFFFFF00u, (uint32_t)got[i]);
        }
    }
}

/* The cap follows the frame's streams: 8 stereo of 8, 2 of 14, 0 of 16 (no link channel), K 1.8, 9.0 a core. */
static void test_room_cap(void)
{
    hub_enc_stereo_init(&s_st);
    TEST_ASSERT_EQUAL_UINT(ENC_LINK_STEREO_MAX, hub_enc_stereo_told_max(&s_st, &CARD)); /* before any stream */
    hub_enc_layout_t lay = block_card(0, 0x00FF, 0x00FF, &CARD); /* the bench's m1r8: the 4 broadcasts + 4 phones */
    TEST_ASSERT_EQUAL_HEX16(0x00FF, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT8(8, lay.right_base);
    TEST_ASSERT_EQUAL_HEX8(0, lay.stereo_flags); /* a run: the bytes of 2026-10-30 */
    TEST_ASSERT_EQUAL_UINT(8, hub_enc_stereo_told_max(&s_st, &CARD));
    TEST_ASSERT_EQUAL_UINT32(0, s_st.over_max);

    lay = block_card(FRAME, 0x3FFF, 0x00F0, &CARD); /* 14 streams, 4 asked: 2 fit */
    TEST_ASSERT_EQUAL_HEX16(0x0030, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x00C0, lay.mix);
    TEST_ASSERT_EQUAL_HEX16(0x00C0, s_st.mono_cap);
    TEST_ASSERT_EQUAL_HEX16(0, s_st.mono_room);
    TEST_ASSERT_EQUAL_UINT32(1, s_st.over_max);
    TEST_ASSERT_EQUAL_UINT(2, hub_enc_stereo_told_max(&s_st, &CARD));

    lay = block_card(2 * FRAME, 0xFFFF, 0x0001, &CARD); /* 16 streams: no stereo */
    TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask);
    TEST_ASSERT_EQUAL_HEX16(0x0001, lay.mix);
    TEST_ASSERT_EQUAL_UINT(0, hub_enc_stereo_told_max(&s_st, &CARD));

    /* A card without the room rule: stereo_max as before (the 16-stream value, 2). */
    const hub_enc_card_t fixed = {.stereo_max = 2, .cost_x10 = 18, .caps = ENC_B2A_CAP_RIGHT_FREE};
    hub_enc_stereo_init(&s_st);
    lay = block_card(0, 0x00FF, 0x00FF, &fixed);
    TEST_ASSERT_EQUAL_HEX16(0x0003, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT(2, hub_enc_stereo_told_max(&s_st, &fixed));

    /* No encoder (link down): nothing stereo, nothing told. */
    const hub_enc_card_t none = {0};
    hub_enc_stereo_init(&s_st);
    lay = block_card(0, 0x00FF, 0x00FF, &none);
    TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask);
    TEST_ASSERT_EQUAL_UINT(0, hub_enc_stereo_told_max(&s_st, &none));
}

/* Random plans with the room rule and free right channels: every layout is valid and fits the encoder's room. */
static void test_random_room_layouts(void)
{
    hub_enc_stereo_init(&s_st);
    unsigned stereo_frames = 0;
    for (unsigned b = 0; b < 40000; b++) {
        const uint64_t pos = (uint64_t)b * ENC_LINK_BLOCK_FRAMES;
        uint16_t active = (uint16_t)rnd();
        if (rnd() % 4 == 0) {
            active &= (uint16_t)((1u << (rnd() % 17)) - 1u);
        }
        const uint16_t want = (uint16_t)(rnd() & rnd());
        const hub_enc_card_t card = {.stereo_max = (uint8_t)(rnd() % 3), .cost_x10 = (uint8_t)(10u + rnd() % 31u),
                                     .room_x10 = (uint8_t)(80u + rnd() % 81u), .caps = ENC_B2A_CAP_RIGHT_FREE};
        const hub_enc_layout_t lay = block_card(pos, active, want, &card);
        const enc_link_a2b_hdr_t h = hdr_of(&lay);
        TEST_ASSERT_TRUE(enc_link_stereo_ok(&h));
        TEST_ASSERT_EQUAL_HEX16(0, lay.stereo_mask & lay.mix);
        TEST_ASSERT_EQUAL_HEX16(lay.active, lay.wire & lay.active);
        if (!lay.frame_start) {
            continue;
        }
        /* at a frame start nothing goes mono for lack of link channels any more: only over the room */
        TEST_ASSERT_EQUAL_HEX16(0, s_st.mono_room);
        const unsigned n = (unsigned)__builtin_popcount(lay.active), k = (unsigned)__builtin_popcount(lay.stereo_mask);
        if (k) {
            stereo_frames++;
            unsigned u[2];
            enc_link_stereo_split(n - k, k, card.cost_x10, u);
            TEST_ASSERT_TRUE(u[0] <= card.room_x10);
            /* the encoder takes the same set (enc_frame_stereo_room_set's rule) */
            TEST_ASSERT_EQUAL_HEX16(lay.stereo_mask,
                                    enc_link_stereo_capped(lay.stereo_mask,
                                                           enc_link_stereo_fit(n, card.cost_x10, card.room_x10, 16)));
        }
        for (unsigned c = 0; c < 16; c++) {
            const int r = enc_link_stereo_right(&h, c);
            if (r >= 0) {
                TEST_ASSERT_TRUE(lay.wire & (1u << r));
                TEST_ASSERT_FALSE(lay.active & (1u << r));
            }
        }
    }
    TEST_ASSERT_TRUE(stereo_frames > 1000);
    TEST_ASSERT_TRUE(s_st.frames_free > 100);
}

static void test_records(void)
{
    static hub_enc_stereo_hist_t h;
    hub_enc_stereo_hist_init(&h);
    hub_enc_stereo_hist_put(&h, 0, 0x0005);
    hub_enc_stereo_hist_put(&h, FRAME, 0x0000);
    const uint8_t st_pkt[3] = {0xfc, 1, 2}, mono_pkt[3] = {0xf8, 1, 2};
    enc_link_rec_t r = {.channel = 0, .flags = ENC_REC_F_STEREO, .len = 3, .pos = 0, .data = st_pkt};
    TEST_ASSERT_EQUAL(HUB_ENC_REC_OK, hub_enc_stereo_rec_check(&h, &r));
    r.channel = 2;
    TEST_ASSERT_EQUAL(HUB_ENC_REC_OK, hub_enc_stereo_rec_check(&h, &r));
    r.channel = 1; /* not asked in that frame */
    TEST_ASSERT_EQUAL(HUB_ENC_REC_NOT_ASKED, hub_enc_stereo_rec_check(&h, &r));
    r.channel = 0;
    r.pos = FRAME; /* the next frame is mono */
    TEST_ASSERT_EQUAL(HUB_ENC_REC_NOT_ASKED, hub_enc_stereo_rec_check(&h, &r));
    r.pos = 7 * FRAME; /* unknown frame */
    TEST_ASSERT_EQUAL(HUB_ENC_REC_NOT_ASKED, hub_enc_stereo_rec_check(&h, &r));
    r.pos = 0;
    r.data = mono_pkt; /* STEREO flag, mono TOC */
    TEST_ASSERT_EQUAL(HUB_ENC_REC_TOC, hub_enc_stereo_rec_check(&h, &r));
    r.flags = 0; /* a mono record of a stereo stream is sent (mono packets) */
    TEST_ASSERT_EQUAL(HUB_ENC_REC_OK, hub_enc_stereo_rec_check(&h, &r));
    r.data = st_pkt; /* a mono record with a stereo TOC */
    TEST_ASSERT_EQUAL(HUB_ENC_REC_TOC, hub_enc_stereo_rec_check(&h, &r));
    r.flags = ENC_REC_F_RESTART | ENC_REC_F_STEREO;
    TEST_ASSERT_EQUAL(HUB_ENC_REC_OK, hub_enc_stereo_rec_check(&h, &r));
    /* The same frame again replaces; 16 later frames forget it. */
    hub_enc_stereo_hist_put(&h, 0, 0x0004);
    TEST_ASSERT_EQUAL(HUB_ENC_REC_NOT_ASKED, hub_enc_stereo_rec_check(&h, &r));
    r.channel = 2;
    TEST_ASSERT_EQUAL(HUB_ENC_REC_OK, hub_enc_stereo_rec_check(&h, &r));
    for (unsigned k = 2; k < 2 + HUB_ENC_STEREO_HIST; k++) {
        hub_enc_stereo_hist_put(&h, (uint64_t)k * FRAME, 0x0004);
    }
    TEST_ASSERT_EQUAL(HUB_ENC_REC_NOT_ASKED, hub_enc_stereo_rec_check(&h, &r));
}

void run_hub_enc_stereo_tests(void);
void run_hub_enc_stereo_tests(void)
{
    RUN_TEST(test_no_stereo_is_today);
    RUN_TEST(test_latched_at_frame_start);
    RUN_TEST(test_cap_and_room);
    RUN_TEST(test_random_layouts_are_valid);
    RUN_TEST(test_pack_bytes);
    RUN_TEST(test_records);
    RUN_TEST(test_free_right_channels);
    RUN_TEST(test_room_cap);
    RUN_TEST(test_random_room_layouts);
}
