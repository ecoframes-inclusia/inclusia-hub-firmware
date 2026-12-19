/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hubpattern24 (2026-10-15, docs/runbooks/p4-audio-pattern24.md): the laptop's 24-bit pattern through the router
 * as the audio task runs it on the 16-channel card's wide path (16 x s32 in, the four broadcasts and twelve phone
 * feeds s32 out, hub_pattern_map()'s identity route), checked on the outputs with p4-usb's checker
 * (hub_pattern.c). A clean path passes bit for bit across blocks; each thing the variant bypasses (a mix, a fade,
 * the catch-up trim's splice, a 16-bit cut) and a wrong route is caught on the output it touched; lost frames
 * are jumps, not bad frames; the router's lean mode changes no sample.
 */
#include "hub_feed.h"
#include "hub_input.h"
#include "hub_pattern.h"
#include "router.h"
#include "unity.h"

#include <string.h>

#define FS    48000
#define BLOCK 240
#define N     ROUTER_MAX_IN_CH_ALL
#define PH    ROUTER_PHONE_FEEDS_ALL

static router_t s_r;
static hub_pattern_t s_p;
static int32_t s_in[BLOCK * N];
static int32_t s_b0[BLOCK * 2], s_b1[BLOCK * 2], s_ph[BLOCK * PH];

static void setup(void)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, N);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = PH;
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT; /* as audio_hub */
    cfg.check_ms = ROUTER_CHECK_MS_DEFAULT;
    TEST_ASSERT_TRUE(router_init(&s_r, &cfg));
    TEST_ASSERT_EQUAL_UINT(HUB_PATTERN_OUTPUTS, hub_pattern_init(&s_p, N, PH));
    router_map_t m;
    hub_pattern_map(&m, s_p.outputs);
    TEST_ASSERT_TRUE(router_map_valid(&s_r, &m));
    TEST_ASSERT_TRUE(router_set_map(&s_r, &m));
}

/* One USB block of the pattern from frame n0 (the laptop's 24-bit pattern, as usb_audio_read_s32() gives it). */
static void fill(uint32_t n0)
{
    for (uint32_t i = 0; i < BLOCK; i++) {
        for (unsigned c = 0; c < N; c++) {
            s_in[i * N + c] = usb_pattern24_word(c, n0 + i);
        }
    }
}

static void route_and_check(void)
{
    router_process_feeds(&s_r, s_in, BLOCK, s_b0, s_b1, s_ph);
    hub_pattern_feed(&s_p, s_b0, s_b1, s_ph, BLOCK);
}

static void run_blocks(uint32_t n0, int blocks)
{
    for (int b = 0; b < blocks; b++) {
        fill(n0 + (uint32_t)b * BLOCK);
        route_and_check();
    }
}

static void assert_clean(uint32_t frames)
{
    TEST_ASSERT_EQUAL_UINT32(frames, s_p.chk.ok_frames);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.bad_frames);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.jumps);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.padded_frames);
    TEST_ASSERT_EQUAL_HEX16(0, s_p.chk.bad_mask);
}

/* The identity route: output k = USB k + 1 alone, the 16 outputs = the 16 channels; on narrower inputs fewer. */
static void test_identity_map(void)
{
    router_map_t m;
    hub_pattern_map(&m, HUB_PATTERN_OUTPUTS);
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        TEST_ASSERT_EQUAL_INT8(k, m.src[k / 2][k % 2]);
        TEST_ASSERT_FALSE(m.mix[k / 2][k % 2]);
        TEST_ASSERT_NULL(m.ovr[k / 2][k % 2].buf);
        TEST_ASSERT_NULL(m.ovr[k / 2][k % 2].gen);
    }
    for (int j = 0; j < PH; j++) {
        TEST_ASSERT_TRUE(m.phone_on[j]);
        TEST_ASSERT_EQUAL_INT8(ROUTER_OUTPUTS + j, m.phone_src[j]);
        TEST_ASSERT_FALSE(m.phone_mix[j]);
    }
    hub_pattern_t p;
    TEST_ASSERT_EQUAL_UINT(8, hub_pattern_init(&p, 8, PH));            /* 8 channels: 4 broadcasts + 4 phones */
    TEST_ASSERT_EQUAL_UINT(8, hub_pattern_init(&p, 16, ROUTER_PHONE_FEEDS)); /* 4 phone feeds rendered */
    TEST_ASSERT_EQUAL_UINT(2, hub_pattern_init(&p, 2, PH));
    hub_pattern_map(&m, 6);
    TEST_ASSERT_EQUAL_INT8(3, m.src[1][1]);
    TEST_ASSERT_TRUE(m.phone_on[1]);
    TEST_ASSERT_FALSE(m.phone_on[2]);
    TEST_ASSERT_EQUAL_INT8(ROUTER_SILENCE, m.phone_src[2]);
}

/* 10 s of the pattern (2000 blocks), across the 20-bit count's wrap: every frame right on all 16 outputs. */
static void test_clean_path_passes_bit_for_bit(void)
{
    setup();
    const uint32_t n0 = USB_PATTERN24_COUNT_MASK + 1u - 1000u * BLOCK; /* wraps halfway */
    run_blocks(n0, 2000);
    assert_clean(2000u * BLOCK);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.trunc16_frames);
}

/* The router's lean mode (the audio task behind) meters one block in four: the samples are the same. */
static void test_lean_mode_changes_no_sample(void)
{
    setup();
    router_set_lean(&s_r, true);
    run_blocks(5, 40);
    assert_clean(40u * BLOCK);
}

/* The 16-bit cut the S31 buses get (hub_feed_s32_to_s16): what the check must see as not 24 bits. */
static void test_16_bit_cut_is_caught(void)
{
    setup();
    for (int b = 0; b < 4; b++) {
        fill((uint32_t)b * BLOCK);
        router_process_feeds(&s_r, s_in, BLOCK, s_b0, s_b1, s_ph);
        int16_t n16[BLOCK * PH];
        hub_feed_s32_to_s16(s_ph, PH, n16, PH, BLOCK);
        for (int i = 0; i < BLOCK * PH; i++) {
            s_ph[i] = (int32_t)n16[i] * 65536;
        }
        hub_pattern_feed(&s_p, s_b0, s_b1, s_ph, BLOCK);
    }
    TEST_ASSERT_TRUE(s_p.chk.bad_frames > 3 * BLOCK);
    TEST_ASSERT_EQUAL_HEX16(0xFFF0, s_p.chk.bad_mask); /* the phone feeds only */
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.bad_ch[0]);
    TEST_ASSERT_TRUE(s_p.chk.bad_ch[4] > 0);
}

/* A mix on broadcast 2 (bus 0 R = (USB 2 + USB 6) / 2): output 1 wrong, the others clean. */
static void test_mix_is_caught(void)
{
    setup();
    router_map_t m;
    hub_pattern_map(&m, HUB_PATTERN_OUTPUTS);
    m.mix[0][1] = true;
    m.src2[0][1] = 5;
    TEST_ASSERT_TRUE(router_set_map(&s_r, &m));
    run_blocks(0, 3);
    TEST_ASSERT_EQUAL_UINT32(3u * BLOCK, s_p.chk.bad_frames);
    TEST_ASSERT_EQUAL_HEX16(0x0002, s_p.chk.bad_mask);
}

/* A wrong route (broadcast 3 and 4 swapped) and a phone feed off: those outputs, nothing else. */
static void test_wrong_route_is_caught(void)
{
    setup();
    router_map_t m;
    hub_pattern_map(&m, HUB_PATTERN_OUTPUTS);
    m.src[1][0] = 3;
    m.src[1][1] = 2;
    m.phone_on[7] = false; /* output 11 silent */
    TEST_ASSERT_TRUE(router_set_map(&s_r, &m));
    run_blocks(0, 2);
    TEST_ASSERT_EQUAL_UINT32(2u * BLOCK, s_p.chk.bad_frames);
    TEST_ASSERT_EQUAL_HEX16(0x080C, s_p.chk.bad_mask);
}

/* hub_input's 1 ms fade at a stream's start and around a gap (what the variant bypasses): bad frames. */
static void test_fade_is_caught(void)
{
    setup();
    fill(0);
    hub_input_fade32(s_in, HUB_INPUT_FADE_FRAMES, N, true);
    route_and_check();
    TEST_ASSERT_TRUE(s_p.chk.bad_frames > 0);
    TEST_ASSERT_TRUE(s_p.chk.bad_frames <= HUB_INPUT_FADE_FRAMES);
    /* the frame after the fade may follow a wrong count */
    TEST_ASSERT_TRUE(s_p.chk.ok_frames >= BLOCK - HUB_INPUT_FADE_FRAMES - 1);
}

/* The catch-up trim's 5 ms crossfade into audio 120 frames ahead (what the variant bypasses): on the pattern's
 * ramps every output skips forward together (jumps, the frames the trim drops) and the blend leaves bits under
 * the 24 (low byte). */
static void test_trim_splice_is_caught(void)
{
    setup();
    static int32_t ahead[120 * N];
    fill(BLOCK);
    memcpy(ahead, s_in, sizeof ahead);
    fill(0);
    hub_input_splice32(s_in, BLOCK, ahead, 120, N);
    route_and_check();
    TEST_ASSERT_TRUE(s_p.chk.jumps > 0);
    TEST_ASSERT_TRUE(s_p.chk.padded_frames > 0);
    TEST_ASSERT_TRUE(s_p.chk.ok_frames < BLOCK - 100); /* about every second frame skips one */
}

/* Frames the laptop never sent (a lost packet, no concealment): every output skips together = a jump, not bad;
 * a silent block (an underrun's zeros) is counted silent and the check restarts after it. */
static void test_lost_frames_are_jumps_and_silence_restarts(void)
{
    setup();
    run_blocks(0, 2);
    run_blocks(2 * BLOCK + 12, 2); /* one 250 us slot (12 frames) missing */
    TEST_ASSERT_EQUAL_UINT32(1, s_p.chk.jumps);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.bad_frames);
    memset(s_in, 0, sizeof s_in);
    route_and_check();
    TEST_ASSERT_EQUAL_UINT32(BLOCK, s_p.chk.silent_frames);
    run_blocks(50000, 1); /* anywhere after the silence: no jump */
    TEST_ASSERT_EQUAL_UINT32(1, s_p.chk.jumps);
    hub_pattern_restart(&s_p);
    run_blocks(90000, 1);
    TEST_ASSERT_EQUAL_UINT32(1, s_p.chk.jumps);
    TEST_ASSERT_EQUAL_UINT32(1, s_p.restarts);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.bad_frames);
    TEST_ASSERT_EQUAL_UINT32(6u * BLOCK - 1, s_p.chk.ok_frames); /* the jump's frame is not an ok frame */
}

/* Low byte: a non-zero byte under the 24 bits (a gain, dither, a float path) is counted on its own. */
static void test_low_byte_is_counted(void)
{
    setup();
    fill(0);
    router_process_feeds(&s_r, s_in, BLOCK, s_b0, s_b1, s_ph);
    for (int i = 0; i < BLOCK; i++) {
        s_ph[i * PH + 3] |= 0x40; /* output 7 */
    }
    hub_pattern_feed(&s_p, s_b0, s_b1, s_ph, BLOCK);
    TEST_ASSERT_EQUAL_UINT32(BLOCK, s_p.chk.padded_frames);
    TEST_ASSERT_EQUAL_UINT32(0, s_p.chk.bad_frames);
}

void run_hub_pattern_tests(void);

void run_hub_pattern_tests(void)
{
    RUN_TEST(test_identity_map);
    RUN_TEST(test_clean_path_passes_bit_for_bit);
    RUN_TEST(test_lean_mode_changes_no_sample);
    RUN_TEST(test_16_bit_cut_is_caught);
    RUN_TEST(test_mix_is_caught);
    RUN_TEST(test_wrong_route_is_caught);
    RUN_TEST(test_fade_is_caught);
    RUN_TEST(test_trim_splice_is_caught);
    RUN_TEST(test_lost_frames_are_jumps_and_silence_restarts);
    RUN_TEST(test_low_byte_is_counted);
}
