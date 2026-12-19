/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Phone feeds (phone-feeds, 2026-10-05, ADR-0019 points 2-3): the router's feeds for the phone-only
 * streams [phone.1..4] next to the four outputs: mono8, mixed pairs, a phone stream added, changed and
 * removed on air (20 ms crossfades, the broadcasts untouched), meters, clip and silence flags, no S31 buses
 * (offline boards), the profile mapping and the routing check over all eight feeds.
 */
#include "router.h"
#include "router_check.h"
#include "router_profile.h"
#include "unity.h"

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#define FS        48000
#define XF_MS     20
#define XF_FRAMES 960 /* XF_MS at FS */
#define PH        ROUTER_PHONE_FEEDS

static void init_router(router_t *r, uint8_t nch, uint32_t xfade_ms, router_fmt_t in_fmt, router_fmt_t out_fmt)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, nch);
    cfg.xfade_ms = xfade_ms;
    cfg.in_fmt = in_fmt;
    cfg.out_fmt = out_fmt;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

static int16_t tag(int c, int i)
{
    return (int16_t)(c * 1000 + i);
}

static void fill_tagged(int16_t *in, int nch, int frames)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < nch; c++) {
            in[i * nch + c] = tag(c, i);
        }
    }
}

static void fill_const(int16_t *in, int nch, int frames, const int16_t *level)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < nch; c++) {
            in[i * nch + c] = level[c];
        }
    }
}

/* The mono8 layout (show_profile_default_mono8): outputs USB 1..4, phone feeds USB 5..8. */
static void mono8_map(router_map_t *m)
{
    router_default_map(m, 8);
    for (int i = 0; i < PH; i++) {
        m->phone_on[i] = true;
        m->phone_src[i] = (int8_t)(4 + i);
    }
}

/* ------------------------------------------------------------------------- */
/* Rendering                                                                  */
/* ------------------------------------------------------------------------- */

static void test_zero_filled_phone_fields_mean_no_phone_feed(void)
{
    static router_t a, b;
    init_router(&a, 8, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    init_router(&b, 8, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 8); /* zero-filled phone fields */
    TEST_ASSERT_TRUE(router_map_valid(&a, &m));
    m.phone_src[2] = 100; /* a phone feed that is off is not checked */
    m.phone_mix[2] = true;
    TEST_ASSERT_TRUE(router_map_valid(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&b, &m));
    int16_t in[8 * 64], a0[128], a1[128], b0[128], b1[128], ph[PH * 64];
    fill_tagged(in, 8, 64);
    memset(ph, 0x55, sizeof ph);
    router_process(&a, in, 64, a0, a1);
    router_process_feeds(&b, in, 64, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16_ARRAY(a0, b0, 128); /* the outputs exactly as without phone feeds */
    TEST_ASSERT_EQUAL_INT16_ARRAY(a1, b1, 128);
    for (int i = 0; i < PH * 64; i++) {
        TEST_ASSERT_EQUAL_INT16(0, ph[i]);
    }
    for (unsigned k = 0; k < ROUTER_FEEDS; k++) {
        TEST_ASSERT_EQUAL(k < ROUTER_OUTPUTS, router_feed_on(&b, k));
    }
    TEST_ASSERT_FALSE(router_feed_on(&b, ROUTER_FEEDS));
}

static void test_mono8_every_feed_is_its_channel(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    mono8_map(&m);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in[8 * 32], b0[64], b1[64], ph[PH * 32];
    fill_tagged(in, 8, 32);
    router_process_feeds(&r, in, 32, b0, b1, ph);
    for (int i = 0; i < 32; i++) {
        TEST_ASSERT_EQUAL_INT16(tag(0, i), b0[2 * i]);
        TEST_ASSERT_EQUAL_INT16(tag(1, i), b0[2 * i + 1]);
        TEST_ASSERT_EQUAL_INT16(tag(2, i), b1[2 * i]);
        TEST_ASSERT_EQUAL_INT16(tag(3, i), b1[2 * i + 1]);
        for (int j = 0; j < PH; j++) {
            TEST_ASSERT_EQUAL_INT16(tag(4 + j, i), ph[i * PH + j]); /* phone feed j = USB 5 + j */
        }
    }
    for (unsigned k = 0; k < ROUTER_FEEDS; k++) {
        TEST_ASSERT_TRUE(router_feed_on(&r, k));
    }
}

static void test_phone_feeds_in_32_bit(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S32, ROUTER_FMT_S32);
    router_map_t m;
    mono8_map(&m);
    m.phone_mix[3] = true; /* phone feed 3: (USB 8 + USB 7) / 2 */
    m.phone_src2[3] = 6;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int32_t in[8 * 4], b0[8], b1[8], ph[PH * 4];
    for (int i = 0; i < 4; i++) {
        for (int c = 0; c < 8; c++) {
            in[i * 8 + c] = (c + 1) * 0x01000000 + i * 256;
        }
    }
    router_process_feeds(&r, in, 4, b0, b1, ph);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT32(in[i * 8 + 4], ph[i * PH + 0]);
        TEST_ASSERT_EQUAL_INT32(in[i * 8 + 6], ph[i * PH + 2]);
        TEST_ASSERT_EQUAL_INT32((int32_t)(((int64_t)in[i * 8 + 7] + in[i * 8 + 6]) / 2), ph[i * PH + 3]);
    }
}

static void test_phone_mix_of_a_pair(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 8);
    /* A broadcast on one channel of a pair, the phone feed on the pair mixed (the stereo 8-channel layout
     * with the broadcasts on USB 1, 3, 5, 7 and a phone-only version on USB 7+8 is not allowed by the
     * profile, but the router mixes whatever the map says). */
    m.phone_on[0] = true;
    m.phone_src[0] = 6;
    m.phone_mix[0] = true;
    m.phone_src2[0] = 7;
    m.phone_on[1] = true; /* mixed in the other order: the same samples */
    m.phone_src[1] = 7;
    m.phone_mix[1] = true;
    m.phone_src2[1] = 6;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t lvl[8] = {0, 0, 0, 0, 0, 0, 32767, -32767};
    const int16_t lvl2[8] = {0, 0, 0, 0, 0, 0, 1001, 2000};
    int16_t in[8 * 8], b0[16], b1[16], ph[PH * 8];
    fill_const(in, 8, 8, lvl);
    router_process_feeds(&r, in, 8, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16(0, ph[0]);
    fill_const(in, 8, 8, lvl2);
    router_process_feeds(&r, in, 8, b0, b1, ph);
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL_INT16(1500, ph[i * PH + 0]); /* (1001 + 2000) / 2 toward zero */
        TEST_ASSERT_EQUAL_INT16(1500, ph[i * PH + 1]);
        TEST_ASSERT_EQUAL_INT16(0, ph[i * PH + 2]);
    }
}

static void test_phone_map_validation(void)
{
    static router_t r4;
    init_router(&r4, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 4);
    m.phone_on[0] = true;
    m.phone_src[0] = 4; /* USB 5 on a 4-channel card */
    TEST_ASSERT_FALSE(router_map_valid(&r4, &m));
    TEST_ASSERT_FALSE(router_set_map(&r4, &m));
    TEST_ASSERT_FALSE(router_publish_map(&r4, &m));
    m.phone_src[0] = ROUTER_SILENCE; /* on but silent: valid */
    TEST_ASSERT_TRUE(router_map_valid(&r4, &m));
    m.phone_src[0] = -2;
    TEST_ASSERT_FALSE(router_map_valid(&r4, &m));
    m.phone_src[0] = 3;
    m.phone_mix[0] = true;
    m.phone_src2[0] = 3; /* a channel with itself */
    TEST_ASSERT_FALSE(router_map_valid(&r4, &m));
    m.phone_src2[0] = 4;
    TEST_ASSERT_FALSE(router_map_valid(&r4, &m));
    m.phone_src2[0] = 2;
    TEST_ASSERT_TRUE(router_map_valid(&r4, &m));
    m.phone_src[0] = ROUTER_SILENCE; /* a mix of silence */
    TEST_ASSERT_FALSE(router_map_valid(&r4, &m));
    router_default_map(&m, 4);
    static const int16_t beep[4] = {1, 2, 3, 4};
    m.phone_ovr[1].buf = beep; /* an override with no length */
    TEST_ASSERT_FALSE(router_map_valid(&r4, &m));
    m.phone_ovr[1].len = 4;
    m.phone_src[1] = 99; /* the override plays instead: not checked */
    TEST_ASSERT_TRUE(router_map_valid(&r4, &m));
}

/* ------------------------------------------------------------------------- */
/* On air: added, changed, removed                                            */
/* ------------------------------------------------------------------------- */

/* Runs blocks of 240 frames of constant levels; returns the phone block of the last one. */
static void run_blocks(router_t *r, int blocks, const int16_t *lvl, int16_t *b0, int16_t *b1, int16_t *ph)
{
    int16_t in[8 * 240];
    fill_const(in, 8, 240, lvl);
    for (int i = 0; i < blocks; i++) {
        router_process_feeds(r, in, 240, b0, b1, ph);
    }
}

static void test_phone_stream_added_on_air_fades_in_and_leaves_the_broadcasts(void)
{
    static router_t r;
    init_router(&r, 8, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 8);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t lvl[8] = {100, 200, 300, 400, 9600, 9600, 9600, 9600};
    static int16_t b0[480], b1[480], ph[PH * 240];
    run_blocks(&r, 2, lvl, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16(0, ph[1]);
    TEST_ASSERT_TRUE(router_settled(&r));

    m.phone_on[1] = true; /* [phone.2] enabled on air: USB 6 */
    m.phone_src[1] = 5;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    TEST_ASSERT_FALSE(router_settled(&r));
    /* 960 frames = 4 blocks of 240: a linear ramp 0 -> 9600, 10 per frame. */
    int16_t in[8 * 240];
    fill_const(in, 8, 240, lvl);
    for (int blk = 0; blk < 4; blk++) {
        router_process_feeds(&r, in, 240, b0, b1, ph);
        for (int i = 0; i < 240; i++) {
            int k = blk * 240 + i + 1;
            TEST_ASSERT_INT16_WITHIN(1, (int16_t)(k >= XF_FRAMES ? 9600 : 10 * k), ph[i * PH + 1]);
            TEST_ASSERT_EQUAL_INT16(0, ph[i * PH + 0]); /* the other phone feeds stay off */
            TEST_ASSERT_EQUAL_INT16(100, b0[2 * i]);    /* the broadcasts are not touched */
            TEST_ASSERT_EQUAL_INT16(200, b0[2 * i + 1]);
            TEST_ASSERT_EQUAL_INT16(300, b1[2 * i]);
            TEST_ASSERT_EQUAL_INT16(400, b1[2 * i + 1]);
        }
    }
    TEST_ASSERT_TRUE(router_settled(&r));
    TEST_ASSERT_TRUE(router_feed_on(&r, ROUTER_OUTPUTS + 1));
    TEST_ASSERT_FALSE(router_feed_on(&r, ROUTER_OUTPUTS + 0));
}

static void test_phone_route_change_crossfades_and_removal_fades_out(void)
{
    static router_t r;
    init_router(&r, 8, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    mono8_map(&m);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t lvl[8] = {100, 200, 300, 400, 1000, 2000, 3000, 4000};
    static int16_t b0[480], b1[480], ph[PH * 240];
    run_blocks(&r, 1, lvl, b0, b1, ph);

    /* [phone.1] moves from USB 5 to the mix of USB 7 + 8 (Applies "audio"): 1000 -> 3500 over 20 ms. */
    m.phone_src[0] = 6;
    m.phone_mix[0] = true;
    m.phone_src2[0] = 7;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    int16_t in[8 * 240];
    fill_const(in, 8, 240, lvl);
    router_process_feeds(&r, in, 240, b0, b1, ph);
    TEST_ASSERT_INT16_WITHIN(2, 1000 + 2500 * 240 / XF_FRAMES, ph[239 * PH]);
    TEST_ASSERT_EQUAL_INT16(2000, ph[239 * PH + 1]); /* unchanged feeds keep their source */
    run_blocks(&r, 3, lvl, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16(3500, ph[239 * PH]);
    TEST_ASSERT_TRUE(router_settled(&r));

    /* [phone.4] disabled on air: 4000 -> 0 over 20 ms, then silence. */
    m.phone_on[3] = false;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    router_process_feeds(&r, in, 240, b0, b1, ph);
    TEST_ASSERT_INT16_WITHIN(2, 4000 - 4000 * 240 / XF_FRAMES, ph[239 * PH + 3]);
    TEST_ASSERT_EQUAL_INT16(100, b0[478]);
    run_blocks(&r, 3, lvl, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16(0, ph[239 * PH + 3]);
    TEST_ASSERT_FALSE(router_feed_on(&r, ROUTER_OUTPUTS + 3));
}

static void test_phone_override_plays_a_test_tone(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    static const int16_t name[3] = {7, 8, 9};
    router_map_t m;
    mono8_map(&m);
    m.phone_ovr[2].buf = name;
    m.phone_ovr[2].len = 3;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in[8 * 5], b0[10], b1[10], ph[PH * 5];
    fill_tagged(in, 8, 5);
    router_process_feeds(&r, in, 5, b0, b1, ph);
    const int16_t want[5] = {7, 8, 9, 7, 8};
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_INT16(want[i], ph[i * PH + 2]);
        TEST_ASSERT_EQUAL_INT16(tag(4, i), ph[i * PH + 0]);
    }
    router_process_feeds(&r, in, 1, b0, b1, ph); /* the loop goes on */
    TEST_ASSERT_EQUAL_INT16(9, ph[2]);
}

/* ------------------------------------------------------------------------- */
/* Meters, clip and silence flags                                             */
/* ------------------------------------------------------------------------- */

static void test_phone_meters_clips_and_silence(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    mono8_map(&m);
    m.phone_on[3] = false;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t lvl[8] = {0, 0, 0, 0, 23170, 2317, 32767, 0}; /* -3 dBFS, -23 dBFS, full scale */
    static int16_t b0[480], b1[480], ph[PH * 240];
    run_blocks(&r, 1200, lvl, b0, b1, ph); /* 6 s: past the 5 s silence hold */
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -3.01f, router_feed_meter(&r, ROUTER_OUTPUTS + 0)->rms_dbfs);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -23.01f, router_feed_meter(&r, ROUTER_OUTPUTS + 1)->rms_dbfs);
    TEST_ASSERT_FALSE(router_feed_silent(&r, ROUTER_OUTPUTS + 0));
    TEST_ASSERT_TRUE(router_feed_silent(&r, ROUTER_OUTPUTS + 3)); /* off: silent */
    TEST_ASSERT_TRUE(router_feed_silent(&r, 0));                  /* broadcast 1 on silent USB 1 */
    TEST_ASSERT_TRUE(router_feed_clipping(&r, ROUTER_OUTPUTS + 2)); /* USB 7 at full scale */
    TEST_ASSERT_FALSE(router_feed_clipping(&r, ROUTER_OUTPUTS + 1));
    TEST_ASSERT_TRUE(router_feed_meter(&r, ROUTER_OUTPUTS + 2)->clips > 0);
    /* Feed k < 4 is the output's meter. */
    TEST_ASSERT_EQUAL_PTR(router_out_meter(&r, 1, 0), router_feed_meter(&r, 2));
    TEST_ASSERT_NULL(router_feed_meter(&r, ROUTER_FEEDS));
    TEST_ASSERT_FALSE(router_feed_silent(&r, ROUTER_FEEDS));
    TEST_ASSERT_FALSE(router_feed_clipping(&r, ROUTER_FEEDS));

    /* Skipped (router_process): the phone meters stand still, the clip flag ages out after 2 s. */
    float before = router_feed_meter(&r, ROUTER_OUTPUTS + 1)->rms_dbfs;
    const int16_t quiet[8] = {0};
    int16_t in[8 * 240];
    fill_const(in, 8, 240, quiet);
    for (int i = 0; i < 420; i++) {
        router_process(&r, in, 240, b0, b1);
    }
    TEST_ASSERT_EQUAL_FLOAT(before, router_feed_meter(&r, ROUTER_OUTPUTS + 1)->rms_dbfs);
    TEST_ASSERT_FALSE(router_feed_clipping(&r, ROUTER_OUTPUTS + 2));
}

static void test_phone_clip_light_follows_the_channels_of_a_mix(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    router_default_map(&m, 8);
    m.phone_on[0] = true;
    m.phone_src[0] = 4;
    m.phone_mix[0] = true;
    m.phone_src2[0] = 5;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t lvl[8] = {0, 0, 0, 0, 32767, 0, 0, 0}; /* the mix halves it, but USB 5 clipped */
    static int16_t b0[480], b1[480], ph[PH * 240];
    run_blocks(&r, 1, lvl, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16(16383, ph[0]);
    TEST_ASSERT_TRUE(router_feed_clipping(&r, ROUTER_OUTPUTS + 0));
    TEST_ASSERT_FALSE(router_feed_clipping(&r, 0));
}

/* ------------------------------------------------------------------------- */
/* Offline boards: no S31 buses                                               */
/* ------------------------------------------------------------------------- */

static void test_phone_feeds_without_buses(void)
{
    /* Both S31 boards offline, or a build that skips the buses: the phone feeds still play, meter and fade. */
    static router_t r;
    init_router(&r, 8, XF_MS, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m;
    mono8_map(&m);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    const int16_t lvl[8] = {100, 200, 300, 400, 1000, 2000, 3000, 4000};
    static int16_t ph[PH * 240];
    int16_t in[8 * 240];
    fill_const(in, 8, 240, lvl);
    router_process_feeds(&r, in, 240, NULL, NULL, ph);
    TEST_ASSERT_EQUAL_INT16(1000, ph[0]);
    TEST_ASSERT_EQUAL_INT16(4000, ph[239 * PH + 3]);
    m.phone_src[1] = 0; /* [phone.2] to USB 1 on air */
    m.src[0][0] = ROUTER_SILENCE;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    for (int i = 0; i < 4; i++) {
        router_process_feeds(&r, in, 240, NULL, NULL, ph);
    }
    TEST_ASSERT_EQUAL_INT16(100, ph[239 * PH + 1]);
    TEST_ASSERT_TRUE(router_settled(&r));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, -18.3f, router_feed_meter(&r, ROUTER_OUTPUTS + 3)->rms_dbfs);
    TEST_ASSERT_EQUAL_FLOAT(DSP_DBFS_FLOOR, router_out_meter(&r, 0, 0)->rms_dbfs); /* never rendered */
}

/* ------------------------------------------------------------------------- */
/* router_map_from_profile                                                    */
/* ------------------------------------------------------------------------- */

/* show_profile_default_mono8() with every phone stream enabled (router tests do not link show_profile). */
static void profile_mono8(show_profile_t *p)
{
    memset(p, 0, sizeof *p);
    static const char board[SHOW_MAX_BROADCASTS] = {'A', 'A', 'B', 'B'};
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].enabled = true;
        p->bcast[i].board = board[i];
        p->bcast[i].slot = (uint8_t)(i % 2);
        p->bcast[i].usb_channel = (uint8_t)i;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        p->phone[i].enabled = true;
        p->phone[i].usb_channel = (uint8_t)(4 + i);
    }
    p->input_channels = 8;
}

static void test_map_from_profile_phone_streams(void)
{
    static router_t r8, r4;
    init_router(&r8, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    init_router(&r4, 4, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    show_profile_t p;
    router_map_t m, want;

    profile_mono8(&p);
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    mono8_map(&want);
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);
    TEST_ASSERT_TRUE(router_map_valid(&r8, &m));

    /* Without phone streams: the map of before (all phone fields zero). */
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        p.phone[i].enabled = false;
    }
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    router_default_map(&want, 8);
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);

    /* A mixed pair, a disabled stream with a bad channel (ignored), and mix_with ignored without mix. */
    profile_mono8(&p);
    p.phone[0].mix = true;
    p.phone[0].mix_with = 5;
    p.phone[1].enabled = false;
    p.phone[1].usb_channel = 200;
    p.phone[2].mix_with = 200;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_TRUE(m.phone_on[0] && m.phone_mix[0]);
    TEST_ASSERT_EQUAL_INT8(4, m.phone_src[0]);
    TEST_ASSERT_EQUAL_INT8(5, m.phone_src2[0]);
    TEST_ASSERT_FALSE(m.phone_on[1]);
    TEST_ASSERT_EQUAL_INT8(0, m.phone_src[1]);
    TEST_ASSERT_TRUE(m.phone_on[2]);
    TEST_ASSERT_FALSE(m.phone_mix[2]);
    TEST_ASSERT_EQUAL_INT8(0, m.phone_src2[2]);
    TEST_ASSERT_TRUE(router_map_valid(&r8, &m));

    /* The 4-channel card: phone streams on USB 5..8 cannot be placed (silent, false); the broadcasts play. */
    profile_mono8(&p);
    p.input_channels = 4;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 4, &m));
    for (int i = 0; i < PH; i++) {
        TEST_ASSERT_FALSE(m.phone_on[i]);
    }
    TEST_ASSERT_EQUAL_INT8(3, m.src[1][1]);
    TEST_ASSERT_TRUE(router_map_valid(&r4, &m));
    /* A mix of a channel with itself, or with one the card lacks: left out, never half a mix. */
    profile_mono8(&p);
    p.phone[3].mix = true;
    p.phone[3].mix_with = 7;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_FALSE(m.phone_on[3]);
    TEST_ASSERT_TRUE(m.phone_on[2]);
    p.phone[3].mix_with = 8;
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_FALSE(m.phone_on[3]);
    TEST_ASSERT_TRUE(router_map_valid(&r8, &m));
    /* Phone streams leave router_profile_broadcast_at() as it was. */
    profile_mono8(&p);
    TEST_ASSERT_EQUAL_INT(3, router_profile_broadcast_at(&p, 8, 1, 1));
}

/* ------------------------------------------------------------------------- */
/* Routing check over all eight feeds                                         */
/* ------------------------------------------------------------------------- */

/* Windows where each channel c plays at rms[c] dBFS-ish (sumsq per frame = 10^(rms/10)), unrelated, with
 * hashes all different unless same_as[c] >= 0 (then c is identical to it). */
static void feed_windows(router_check_t *ck, int n, const float *ms, const int *same_as)
{
    for (int w = 0; w < n; w++) {
        router_check_window_t win;
        memset(&win, 0, sizeof win);
        win.seq = (uint32_t)w + 1;
        win.frames = 12000;
        win.in_channels = 8;
        for (int c = 0; c < 8; c++) {
            win.sumsq[c] = ms[c] * (float)win.frames;
            win.hash[c] = same_as[c] >= 0 ? (uint32_t)(1000 + same_as[c] + 17 * w) : (uint32_t)(1000 + c + 17 * w);
        }
        router_check_feed(ck, &win);
    }
}

static void test_routing_check_judges_phone_feeds(void)
{
    router_check_t ck;
    TEST_ASSERT_TRUE(router_check_init(&ck, NULL, 8));
    /* USB 1..8 play, except USB 6 (silent); USB 8 is a bit-exact copy of USB 1. */
    const float ms[8] = {0.01f, 0.01f, 0.01f, 0.01f, 0.01f, 0.0f, 0.01f, 0.01f};
    const int same[8] = {-1, -1, -1, -1, -1, -1, -1, 0};
    feed_windows(&ck, 40, ms, same);
    router_map_t m;
    mono8_map(&m);
    m.phone_on[2] = false; /* USB 7 plays on no feed */
    router_check_finding_t f[ROUTER_CHECK_MAX_FEED_FINDINGS];

    size_t n = router_check_run_feeds(&ck, &m, f, ROUTER_CHECK_MAX_FEED_FINDINGS);
    TEST_ASSERT_EQUAL_size_t(2, n);
    /* [phone.2] (feed 5) reads the silent USB 6; the one unused playing channel, USB 7, is suggested. */
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_SILENT, f[0].kind);
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 1, router_check_feed_of(&f[0]));
    TEST_ASSERT_TRUE(f[0].bus >= ROUTER_BUSES); /* not an output */
    TEST_ASSERT_EQUAL_INT8(5, f[0].ch);
    TEST_ASSERT_EQUAL_INT8(6, f[0].sug_ch);
    TEST_ASSERT_EQUAL_INT(-1, router_check_other_feed_of(&f[0]));
    /* [phone.4] (feed 7) duplicates broadcast 1 (output 0). */
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_DUPLICATE, f[1].kind);
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 3, router_check_feed_of(&f[1]));
    TEST_ASSERT_EQUAL_INT(0, router_check_other_feed_of(&f[1]));
    TEST_ASSERT_EQUAL_INT8(0, f[1].other_bus);
    TEST_ASSERT_EQUAL_INT8(0, f[1].other_side);

    /* router_check_run(): the outputs only, so nothing here. */
    TEST_ASSERT_EQUAL_size_t(0, router_check_run(&ck, &m, f, ROUTER_CHECK_MAX_FINDINGS));

    /* A silent broadcast: router_check_run() must not suggest a channel a phone feed plays. */
    const float ms2[8] = {0.0f, 0.01f, 0.01f, 0.01f, 0.01f, 0.01f, 0.01f, 0.01f};
    const int none[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    TEST_ASSERT_TRUE(router_check_init(&ck, NULL, 8));
    feed_windows(&ck, 40, ms2, none);
    mono8_map(&m);
    n = router_check_run(&ck, &m, f, ROUTER_CHECK_MAX_FINDINGS);
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_SILENT, f[0].kind);
    TEST_ASSERT_EQUAL_INT8(-1, f[0].sug_ch); /* every playing channel is on air (USB 5..8 on the phones) */
    m.phone_on[1] = false;                   /* USB 6 now plays on no feed: suggested */
    n = router_check_run(&ck, &m, f, ROUTER_CHECK_MAX_FINDINGS);
    TEST_ASSERT_EQUAL_size_t(1, n);
    TEST_ASSERT_EQUAL_INT8(5, f[0].sug_ch);
    /* The same finding from run_feeds, with the same fields. */
    router_check_finding_t g[ROUTER_CHECK_MAX_FEED_FINDINGS];
    TEST_ASSERT_EQUAL_size_t(1, router_check_run_feeds(&ck, &m, g, ROUTER_CHECK_MAX_FEED_FINDINGS));
    TEST_ASSERT_EQUAL_MEMORY(&f[0], &g[0], sizeof g[0]);
}

/* ------------------------------------------------------------------------- */
/* Control task vs audio task with phone feeds (also under ThreadSanitizer)   */
/* ------------------------------------------------------------------------- */

#define PSTRESS_BLOCKS 20000

typedef struct {
    router_t *r;
    atomic_bool stop;
    atomic_bool done;
    atomic_bool started;
} pstress_t;

/* Map k: feed f plays channel (k + f) % 8, phone feeds included. */
static void rotated8(router_map_t *m, int k)
{
    router_default_map(m, 8);
    for (int f = 0; f < ROUTER_FEEDS; f++) {
        int8_t c = (int8_t)((k + f) % 8);
        if (f < ROUTER_OUTPUTS) {
            m->src[f / ROUTER_SIDES][f % ROUTER_SIDES] = c;
        } else {
            m->phone_on[f - ROUTER_OUTPUTS] = true;
            m->phone_src[f - ROUTER_OUTPUTS] = c;
        }
    }
}

static void *pstress_control(void *arg)
{
    pstress_t *s = arg;
    router_map_t m;
    for (long i = 0; !atomic_load(&s->stop); i++) {
        rotated8(&m, (int)(i % 8));
        (void)router_publish_map(s->r, &m);
        if (i % 64 == 0) {
            (void)router_settled(s->r);
            (void)router_feed_on(s->r, ROUTER_OUTPUTS);
        }
        atomic_store(&s->started, true);
    }
    rotated8(&m, 3);
    (void)router_publish_map(s->r, &m);
    atomic_store(&s->done, true);
    return NULL;
}

static void test_threads_phone_feeds_never_tear_a_map(void)
{
    static router_t r;
    init_router(&r, 8, 0, ROUTER_FMT_S16, ROUTER_FMT_S16);
    router_map_t m0;
    rotated8(&m0, 0);
    TEST_ASSERT_TRUE(router_set_map(&r, &m0)); /* every feed on from the first block */
    const int16_t lvl[8] = {1000, 2000, 3000, 4000, 5000, 6000, 7000, 8000};
    int16_t in[8 * 16], b0[32], b1[32], ph[PH * 16];
    fill_const(in, 8, 16, lvl);
    pstress_t s;
    s.r = &r;
    atomic_init(&s.stop, false);
    atomic_init(&s.started, false);
    atomic_init(&s.done, false);
    pthread_t t;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&t, NULL, pstress_control, &s));
    unsigned torn = 0;
    for (long blocks = 0;; blocks++) {
        if (blocks >= PSTRESS_BLOCKS && atomic_load(&s.started)) {
            atomic_store(&s.stop, true);
        }
        bool done = atomic_load(&s.done);
        router_process_feeds(&r, in, 16, b0, b1, ph);
        int k = b0[0] / 1000 - 1; /* every block plays one map: all eight feeds agree on k */
        for (int i = 0; i < 16; i++) {
            const int16_t got[ROUTER_FEEDS] = {b0[2 * i], b0[2 * i + 1], b1[2 * i], b1[2 * i + 1],
                                               ph[i * PH], ph[i * PH + 1], ph[i * PH + 2], ph[i * PH + 3]};
            for (int f = 0; f < ROUTER_FEEDS; f++) {
                torn += got[f] != lvl[(k + f) % 8];
            }
        }
        if (done && router_settled(&r)) {
            break;
        }
    }
    pthread_join(t, NULL);
    TEST_ASSERT_EQUAL_UINT(0, torn);
    router_process_feeds(&r, in, 16, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT16(lvl[3], b0[0]);
    TEST_ASSERT_EQUAL_INT16(lvl[(3 + 7) % 8], ph[3]);
}

void run_router_phone_tests(void);

void run_router_phone_tests(void)
{
    RUN_TEST(test_zero_filled_phone_fields_mean_no_phone_feed);
    RUN_TEST(test_mono8_every_feed_is_its_channel);
    RUN_TEST(test_phone_feeds_in_32_bit);
    RUN_TEST(test_phone_mix_of_a_pair);
    RUN_TEST(test_phone_map_validation);
    RUN_TEST(test_phone_stream_added_on_air_fades_in_and_leaves_the_broadcasts);
    RUN_TEST(test_phone_route_change_crossfades_and_removal_fades_out);
    RUN_TEST(test_phone_override_plays_a_test_tone);
    RUN_TEST(test_phone_meters_clips_and_silence);
    RUN_TEST(test_phone_clip_light_follows_the_channels_of_a_mix);
    RUN_TEST(test_phone_feeds_without_buses);
    RUN_TEST(test_map_from_profile_phone_streams);
    RUN_TEST(test_routing_check_judges_phone_feeds);
    RUN_TEST(test_threads_phone_feeds_never_tear_a_map);
}
