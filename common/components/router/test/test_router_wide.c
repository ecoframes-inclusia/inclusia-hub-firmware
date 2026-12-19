/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The 16-wide router (hub16, 2026-10-07, ADR-0020 point 2): the 16-channel 24-bit card (4-byte subslots, the
 * sample MSB-first), any of its 16 channels to the four broadcasts and to up to twelve phone feeds, 24 bits kept
 * (s32 in, s32 out), meters, clip and silence flags for 16 channels and 16 feeds, the routing check over 16
 * channels, and a router configured as before (phone_feeds 0, 2..8 channels) rendering exactly as it did.
 */
#include "router.h"
#include "router_check.h"
#include "router_profile.h"
#include "unity.h"

#include <string.h>

#define FS   48000
#define N    16
#define PH12 ROUTER_PHONE_FEEDS_ALL

static void init_wide(router_t *r, uint8_t phone_feeds, uint32_t xfade_ms)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, N);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = phone_feeds;
    cfg.xfade_ms = xfade_ms;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

/* A 24-bit sample, MSB-justified in 32 bits as the card gives it (low byte 0), unique per channel and frame and
 * using the low 8 of the 24 bits, which a 16-bit path would lose. */
static int32_t s24(int c, int i)
{
    int32_t v = (int32_t)((c + 1) * 65536 + i * 7 + 3); /* < 2^23 */
    if ((c + i) % 2) {
        v = -v;
    }
    return v * 256;
}

static void fill24(int32_t *in, int frames)
{
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < N; c++) {
            in[i * N + c] = s24(c, i);
        }
    }
}

/* mono16 (show_profile_default_mono16): broadcasts USB 1..4, phone streams 1..12 on USB 5..16. */
static void mono16_map(router_map_t *m)
{
    router_default_map(m, N);
    for (int i = 0; i < PH12; i++) {
        m->phone_on[i] = true;
        m->phone_src[i] = (int8_t)(4 + i);
    }
}

static void test_wide_config_limits(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, N);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.phone_feeds); /* the old default: four phone feeds */
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    cfg.in_channels = ROUTER_MAX_IN_CH_ALL + 1;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.in_channels = N;
    cfg.phone_feeds = ROUTER_PHONE_FEEDS_ALL + 1;
    TEST_ASSERT_FALSE(router_init(&r, &cfg));
    cfg.phone_feeds = ROUTER_PHONE_FEEDS_ALL;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    TEST_ASSERT_NOT_NULL(router_feed_meter(&r, ROUTER_FEEDS_ALL - 1));
    TEST_ASSERT_NULL(router_feed_meter(&r, ROUTER_FEEDS_ALL));
    TEST_ASSERT_NOT_NULL(router_meter(&r, N - 1));
    TEST_ASSERT_NULL(router_meter(&r, N));
    /* The constants the code written before relies on keep their values. */
    TEST_ASSERT_EQUAL_INT(8, ROUTER_MAX_IN_CH);
    TEST_ASSERT_EQUAL_INT(4, ROUTER_PHONE_FEEDS);
    TEST_ASSERT_EQUAL_INT(8, ROUTER_FEEDS);
    TEST_ASSERT_EQUAL_INT(16, ROUTER_FEEDS_ALL);
}

/* Every feed of mono16 is its channel, all 24 bits of it, and each USB channel 1..16 reaches a feed. */
static void test_mono16_keeps_24_bits(void)
{
    static router_t r;
    init_wide(&r, PH12, 20);
    router_map_t m;
    mono16_map(&m);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * 240], b0[2 * 240], b1[2 * 240], ph[PH12 * 240];
    fill24(in, 240);
    router_process_feeds(&r, in, 240, b0, b1, ph);
    for (int i = 0; i < 240; i++) {
        TEST_ASSERT_EQUAL_INT32(s24(0, i), b0[i * 2]);
        TEST_ASSERT_EQUAL_INT32(s24(1, i), b0[i * 2 + 1]);
        TEST_ASSERT_EQUAL_INT32(s24(2, i), b1[i * 2]);
        TEST_ASSERT_EQUAL_INT32(s24(3, i), b1[i * 2 + 1]);
        for (int j = 0; j < PH12; j++) {
            TEST_ASSERT_EQUAL_INT32(s24(4 + j, i), ph[i * PH12 + j]);
        }
    }
    for (unsigned k = 0; k < ROUTER_FEEDS_ALL; k++) {
        TEST_ASSERT_TRUE(router_feed_on(&r, k));
        TEST_ASSERT_TRUE(router_feed_meter(&r, k)->peak_dbfs > -60.0f);
    }
    for (unsigned c = 0; c < N; c++) {
        TEST_ASSERT_TRUE(router_meter(&r, c)->peak_dbfs > -60.0f);
    }
}

/* Any channel anywhere: USB 16 on a broadcast, a phone feed mixing USB 14 + 15, the last phone feed on USB 1. */
static void test_any_of_16_channels_to_any_feed(void)
{
    static router_t r;
    init_wide(&r, PH12, 0);
    router_map_t m;
    router_default_map(&m, N);
    m.src[1][1] = 15;
    m.phone_on[3] = true;
    m.phone_src[3] = 13;
    m.phone_mix[3] = true;
    m.phone_src2[3] = 14;
    m.phone_on[11] = true;
    m.phone_src[11] = 0;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * 64], b0[128], b1[128], ph[PH12 * 64];
    fill24(in, 64);
    router_process_feeds(&r, in, 64, b0, b1, ph);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT32(s24(15, i), b1[i * 2 + 1]);
        int64_t mix = ((int64_t)s24(13, i) + s24(14, i)) / 2;
        TEST_ASSERT_EQUAL_INT32((int32_t)mix, ph[i * PH12 + 3]);
        TEST_ASSERT_EQUAL_INT32(s24(0, i), ph[i * PH12 + 11]);
        TEST_ASSERT_EQUAL_INT32(0, ph[i * PH12 + 0]); /* off: silence */
    }
    TEST_ASSERT_FALSE(router_feed_on(&r, ROUTER_OUTPUTS + 0));
    TEST_ASSERT_TRUE(router_feed_on(&r, ROUTER_OUTPUTS + 11));
    /* Channels the card lacks are refused, on a broadcast and on a phone feed. */
    m.phone_src[11] = N;
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));
    m.phone_src[11] = 0;
    m.src[0][0] = N;
    TEST_ASSERT_FALSE(router_map_valid(&r, &m));
}

/* A router configured as before (phone_feeds 0) renders four phone feeds, a 4-wide phone block, and ignores the
 * map's phone feeds 4..11 (not rendered, not refused, not on). */
static void test_old_config_ignores_phone_feeds_above_four(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, 8);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_map_t m;
    router_default_map(&m, 8);
    for (int i = 0; i < ROUTER_PHONE_FEEDS; i++) {
        m.phone_on[i] = true;
        m.phone_src[i] = (int8_t)(4 + i);
    }
    m.phone_on[4] = true;
    m.phone_src[4] = 100; /* out of range, but past the router's feeds: not checked */
    m.phone_on[9] = true;
    m.phone_src[9] = 2;
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    int16_t in[8 * 32], b0[64], b1[64], ph[ROUTER_PHONE_FEEDS * 32 + 8];
    for (int i = 0; i < 8 * 32; i++) {
        in[i] = (int16_t)(i + 1);
    }
    for (int i = 0; i < ROUTER_PHONE_FEEDS * 32 + 8; i++) {
        ph[i] = 0x5555;
    }
    router_process_feeds(&r, in, 32, b0, b1, ph);
    for (int i = 0; i < 32; i++) {
        for (int j = 0; j < ROUTER_PHONE_FEEDS; j++) {
            TEST_ASSERT_EQUAL_INT16(in[i * 8 + 4 + j], ph[i * ROUTER_PHONE_FEEDS + j]);
        }
    }
    for (int i = ROUTER_PHONE_FEEDS * 32; i < ROUTER_PHONE_FEEDS * 32 + 8; i++) {
        TEST_ASSERT_EQUAL_INT16(0x5555, ph[i]); /* nothing written past the 4-wide block */
    }
    TEST_ASSERT_FALSE(router_feed_on(&r, ROUTER_OUTPUTS + 4));
    TEST_ASSERT_FALSE(router_feed_on(&r, ROUTER_OUTPUTS + 9));
    TEST_ASSERT_NULL(router_feed_meter(&r, ROUTER_FEEDS));
}

/* Meters, clip and silence flags for channels 9..16 and phone feeds 5..12. */
static void test_wide_meters_clips_and_silence(void)
{
    static router_t r;
    init_wide(&r, PH12, 0);
    router_map_t m;
    mono16_map(&m);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * 480], b0[2 * 480], b1[2 * 480], ph[PH12 * 480];
    /* 6 s: USB 13 silent, USB 15 at full scale (clips), the others at about -20 dBFS. */
    for (int blk = 0; blk < 600; blk++) {
        for (int i = 0; i < 480; i++) {
            for (int c = 0; c < N; c++) {
                int32_t v = (i % 2 ? 1 : -1) * 0x0CCCCC00; /* -20 dBFS square */
                in[i * N + c] = c == 12 ? 0 : c == 14 ? (i % 2 ? INT32_MAX : INT32_MIN) : v;
            }
        }
        router_process_feeds(&r, in, 480, b0, b1, ph);
    }
    TEST_ASSERT_TRUE(router_channel_silent(&r, 12));
    TEST_ASSERT_FALSE(router_channel_silent(&r, 13));
    TEST_ASSERT_TRUE(router_channel_clipping(&r, 14));
    TEST_ASSERT_FALSE(router_channel_clipping(&r, 15));
    TEST_ASSERT_TRUE(router_feed_silent(&r, ROUTER_OUTPUTS + 8));    /* phone feed 9 = USB 13 */
    TEST_ASSERT_TRUE(router_feed_clipping(&r, ROUTER_OUTPUTS + 10)); /* phone feed 11 = USB 15 */
    TEST_ASSERT_FALSE(router_feed_clipping(&r, ROUTER_OUTPUTS + 11));
    float db = router_meter(&r, 15)->rms_dbfs;
    TEST_ASSERT_FLOAT_WITHIN(0.5f, -20.0f, db);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, -20.0f, router_feed_meter(&r, ROUTER_OUTPUTS + 11)->rms_dbfs);
}

/* A phone feed 5..12 added on air fades in over the crossfade; the broadcasts are untouched. */
static void test_wide_phone_feed_added_on_air_fades_in(void)
{
    static router_t r;
    init_wide(&r, PH12, 20);
    router_map_t m;
    router_default_map(&m, N);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * 480], b0[2 * 480], b1[2 * 480], ph[PH12 * 480];
    for (int i = 0; i < 480; i++) {
        for (int c = 0; c < N; c++) {
            in[i * N + c] = 0x00400000; /* constant: the ramp is easy to read */
        }
    }
    m.phone_on[7] = true;
    m.phone_src[7] = 11;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    router_process_feeds(&r, in, 480, b0, b1, ph);
    TEST_ASSERT_TRUE(ph[0 * PH12 + 7] > 0 && ph[0 * PH12 + 7] < 0x00400000 / 100);
    TEST_ASSERT_TRUE(ph[479 * PH12 + 7] > 0x00400000 / 3 && ph[479 * PH12 + 7] < 0x00400000 * 2 / 3);
    for (int i = 0; i < 480; i++) {
        TEST_ASSERT_EQUAL_INT32(0x00400000, b0[i * 2]);
    }
    router_process_feeds(&r, in, 480, b0, b1, ph);
    TEST_ASSERT_EQUAL_INT32(0x00400000, ph[479 * PH12 + 7]);
    TEST_ASSERT_TRUE(router_settled(&r));
}

/* stall (2026-10-08): the 32-bit crossfade in integers follows the exact linear ramp from full-scale negative to
 * full-scale positive (within two steps of a 24-bit sample: Q24 weights), never goes backwards, and ends on the new
 * source exactly. */
static void test_wide_crossfade_ramp_is_exact(void)
{
    static router_t r;
    init_wide(&r, 4, 20);
    router_map_t m;
    router_default_map(&m, N);
    m.src[0][0] = 2;
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    static int32_t in[N * 480], b0[2 * 480], b1[2 * 480], ph[4 * 480];
    const int32_t lo = INT32_MIN, hi = 0x7FFFFF00;
    for (int i = 0; i < 480; i++) {
        for (int c = 0; c < N; c++) {
            in[i * N + c] = c == 2 ? lo : c == 3 ? hi : 0;
        }
    }
    m.src[0][0] = 3;
    TEST_ASSERT_TRUE(router_publish_map(&r, &m));
    const int64_t len = 960; /* 20 ms */
    int32_t prev = lo;
    for (int blk = 0; blk < 3; blk++) {
        router_process_feeds(&r, in, 480, b0, b1, ph);
        for (int i = 0; i < 480; i++) {
            const int64_t k = (int64_t)blk * 480 + i + 1;
            const int32_t y = b0[i * 2];
            const int64_t exact = k >= len ? hi : (int64_t)lo + ((int64_t)hi - lo) * k / len;
            TEST_ASSERT_INT64_WITHIN(512, exact, (int64_t)y);
            TEST_ASSERT_TRUE(y >= prev);
            prev = y;
        }
    }
    TEST_ASSERT_EQUAL_INT32(hi, b0[479 * 2]);
    TEST_ASSERT_TRUE(router_settled(&r));
}

/* The routing check over 16 channels: the last pair (USB 15+16) and a duplicate on USB 16 are seen, and a phone
 * feed 5..12 is judged by router_check_run_feeds_all(). */
static void test_check_sixteen_channels(void)
{
    static router_check_t ck;
    TEST_ASSERT_TRUE(router_check_init(&ck, NULL, N));
    TEST_ASSERT_FALSE(router_check_init(&ck, NULL, ROUTER_MAX_IN_CH_ALL + 1));
    for (uint32_t w = 1; w <= 40; w++) {
        router_check_window_t win;
        memset(&win, 0, sizeof win);
        win.seq = w;
        win.frames = 3000;
        win.in_channels = N;
        for (int c = 0; c < N; c++) {
            win.sumsq[c] = c == 9 ? 0.0f : 0.01f * 3000.0f; /* USB 10 silent */
            win.hash[c] = 1000u + (uint32_t)c + 7u * w;
        }
        win.hash[15] = win.hash[3]; /* USB 16 a copy of USB 4 */
        win.cross[13] = 0.8f * win.sumsq[13]; /* USB 14 + 15: a stereo pair */
        router_check_feed(&ck, &win);
    }
    router_check_view_t v;
    router_check_view(&ck, &v);
    TEST_ASSERT_TRUE(v.pair[13]);
    TEST_ASSERT_TRUE(v.silent[9]);
    TEST_ASSERT_EQUAL_INT8(3, v.same_as[15]);

    router_map_t m;
    mono16_map(&m);
    router_check_finding_t f[ROUTER_CHECK_MAX_FEED_FINDINGS_ALL];
    size_t n = router_check_run_feeds_all(&ck, &m, f, ROUTER_CHECK_MAX_FEED_FINDINGS_ALL);
    /* phone feed 5 = USB 10 silent; phone feeds 9 and 10 = USB 14, 15 split a pair; phone feed 11 = USB 16
     * duplicates broadcast 4 (USB 4). */
    TEST_ASSERT_EQUAL_size_t(4, n);
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_SILENT, f[0].kind);
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 5, router_check_feed_of(&f[0]));
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_PAIR_SPLIT, f[1].kind);
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 9, router_check_feed_of(&f[1]));
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 10, router_check_other_feed_of(&f[1]));
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_PAIR_SPLIT, f[2].kind);
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 10, router_check_feed_of(&f[2]));
    TEST_ASSERT_EQUAL_INT(ROUTER_CHECK_DUPLICATE, f[3].kind);
    TEST_ASSERT_EQUAL_INT(ROUTER_OUTPUTS + 11, router_check_feed_of(&f[3]));
    TEST_ASSERT_EQUAL_INT(3, router_check_other_feed_of(&f[3]));
    TEST_ASSERT_EQUAL_UINT8(7, f[3].bus); /* phone feed 11: bus 2 + 11 / 2 */
    TEST_ASSERT_EQUAL_UINT8(1, f[3].side);
    /* The eight-feed call reports only what it can name: none of these. */
    TEST_ASSERT_EQUAL_size_t(0, router_check_run_feeds(&ck, &m, f, ROUTER_CHECK_MAX_FEED_FINDINGS));
}

/* mono16 as a profile (show_profile_default_mono16, built by hand: router's tests do not link show_profile):
 * broadcasts USB 1..4, every phone stream the profile holds on USB 5.. */
#ifdef SHOW_MAX_PHONE_STREAMS_ALL
#define PROFILE_PHONES SHOW_MAX_PHONE_STREAMS_ALL
#else
#define PROFILE_PHONES SHOW_MAX_PHONE_STREAMS
#endif

static void profile_mono16(show_profile_t *p)
{
    memset(p, 0, sizeof *p);
    static const char board[SHOW_MAX_BROADCASTS] = {'A', 'A', 'B', 'B'};
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        p->bcast[i].enabled = true;
        p->bcast[i].board = board[i];
        p->bcast[i].slot = (uint8_t)(i % 2);
        p->bcast[i].usb_channel = (uint8_t)i;
    }
    for (int i = 0; i < PROFILE_PHONES; i++) {
        p->phone[i].enabled = true;
        p->phone[i].usb_channel = (uint8_t)(4 + i);
    }
    p->input_channels = 16;
}

/* router_map_from_profile() on the 16-channel card: broadcasts and every phone stream the profile holds. */
static void test_map_from_profile_sixteen(void)
{
    show_profile_t p;
    router_map_t m, want;
    profile_mono16(&p);
    p.bcast[0].usb_channel = 15; /* broadcast 1 on USB 16: only a 16-channel card has it */
    p.phone[0].usb_channel = 0;  /* and phone stream 1 on USB 1 */
    TEST_ASSERT_FALSE(router_map_from_profile(&p, 8, &m)); /* placed only on a 16-channel card */
    TEST_ASSERT_FALSE(m.src[0][0] >= 0);
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 16, &m));
    TEST_ASSERT_EQUAL_INT8(15, m.src[0][0]);
    TEST_ASSERT_EQUAL_INT8(0, m.phone_src[0]);

    profile_mono16(&p);
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 16, &m));
    mono16_map(&want);
    for (int i = PROFILE_PHONES; i < ROUTER_PHONE_FEEDS_ALL; i++) { /* [phone.5..12] only with show-profile-plan */
        want.phone_on[i] = false;
        want.phone_src[i] = 0;
    }
    TEST_ASSERT_EQUAL_MEMORY(&want, &m, sizeof m);
}

void run_router_wide_tests(void);

void run_router_wide_tests(void)
{
    RUN_TEST(test_wide_config_limits);
    RUN_TEST(test_mono16_keeps_24_bits);
    RUN_TEST(test_any_of_16_channels_to_any_feed);
    RUN_TEST(test_old_config_ignores_phone_feeds_above_four);
    RUN_TEST(test_wide_meters_clips_and_silence);
    RUN_TEST(test_wide_phone_feed_added_on_air_fades_in);
    RUN_TEST(test_wide_crossfade_ramp_is_exact);
    RUN_TEST(test_check_sixteen_channels);
    RUN_TEST(test_map_from_profile_sixteen);
}
