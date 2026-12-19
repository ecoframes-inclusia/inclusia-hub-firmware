/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Phone feeds in audio_hub (phone-feeds, 2026-10-05, ADR-0019): the feed blocks (hub_feed.c), a mono8
 * show run as the audio task runs it (router_process_feeds -> stream block -> the delay line of T), and the
 * CPU budget of eight feeds against today's four, measured on the host (docs/runbooks/p4-audio-phone-feeds.md
 * has the numbers and the P4 estimate; the bench measures block_max on the kit).
 */
#include "dsp_format.h"
#include "hub_delay.h"
#include "hub_feed.h"
#include "router.h"
#include "router_profile.h"
#include "show_profile.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define RATE  48000
#define BLOCK 240
#define S     HUB_FEED_STREAMS

_Static_assert(HUB_FEED_OUTPUTS == ROUTER_OUTPUTS && HUB_FEED_PHONE == ROUTER_PHONE_FEEDS &&
                   HUB_FEED_STREAMS == ROUTER_FEEDS && HUB_FEED_PHONE_ALL == ROUTER_PHONE_FEEDS_ALL &&
                   HUB_FEED_WIDE == ROUTER_FEEDS_ALL,
               "hub_feed.h and router.h must agree");

static void test_pack_and_unpack(void)
{
    int16_t b0[2 * 3], b1[2 * 3], ph[HUB_FEED_PHONE * 3], s8[S * 3], s4[4 * 3], n4[4 * 3], u0[6], u1[6];
    for (int i = 0; i < 3; i++) {
        b0[2 * i] = (int16_t)(100 + i);
        b0[2 * i + 1] = (int16_t)(200 + i);
        b1[2 * i] = (int16_t)(300 + i);
        b1[2 * i + 1] = (int16_t)(400 + i);
        for (int j = 0; j < HUB_FEED_PHONE; j++) {
            ph[i * HUB_FEED_PHONE + j] = (int16_t)(500 + 100 * j + i);
        }
    }
    hub_feed_pack_outputs(b0, b1, s4, 3);
    hub_feed_pack_streams(b0, b1, ph, s8, 3);
    for (int i = 0; i < 3; i++) {
        for (int c = 0; c < S; c++) {
            TEST_ASSERT_EQUAL_INT16(100 * (c + 1) + i, s8[i * S + c]); /* channel c = stream c + 1 */
        }
    }
    hub_feed_narrow(s8, n4, 3);
    TEST_ASSERT_EQUAL_INT16_ARRAY(s4, n4, 4 * 3);
    hub_feed_unpack_buses(s8, u0, u1, 3);
    TEST_ASSERT_EQUAL_INT16_ARRAY(b0, u0, 6);
    TEST_ASSERT_EQUAL_INT16_ARRAY(b1, u1, 6);
}

/* wide16 (2026-10-07): the wide stream feed from the 16-bit path: channels 0..7 the stream feed's, s16 << 16;
 * phone feeds past the phone block silent. */
static void test_pack_wide_from_16_bit(void)
{
    int16_t b0[2 * 3], b1[2 * 3], ph[HUB_FEED_PHONE * 3], s8[S * 3];
    int32_t w[HUB_FEED_WIDE * 3];
    for (int i = 0; i < 3; i++) {
        b0[2 * i] = (int16_t)(-100 - i);
        b0[2 * i + 1] = INT16_MAX;
        b1[2 * i] = INT16_MIN;
        b1[2 * i + 1] = (int16_t)(400 + i);
        for (int j = 0; j < HUB_FEED_PHONE; j++) {
            ph[i * HUB_FEED_PHONE + j] = (int16_t)(500 + 100 * j + i);
        }
    }
    memset(w, 0x55, sizeof w);
    hub_feed_pack_wide_s16(b0, b1, ph, HUB_FEED_PHONE, w, 3);
    hub_feed_pack_streams(b0, b1, ph, s8, 3);
    for (int i = 0; i < 3; i++) {
        for (int c = 0; c < S; c++) {
            TEST_ASSERT_EQUAL_INT32((int32_t)s8[i * S + c] * 65536, w[i * HUB_FEED_WIDE + c]);
        }
        for (int c = S; c < HUB_FEED_WIDE; c++) {
            TEST_ASSERT_EQUAL_INT32(0, w[i * HUB_FEED_WIDE + c]);
        }
    }
    /* A narrower phone block (2 wide): its feeds, then silence. */
    hub_feed_pack_wide_s16(b0, b1, ph, 2, w, 1);
    TEST_ASSERT_EQUAL_INT32(500 * 65536, w[4]);
    TEST_ASSERT_EQUAL_INT32(600 * 65536, w[5]);
    TEST_ASSERT_EQUAL_INT32(0, w[6]);
}

/* wide16: the wide feed from the 32-bit path (samples as they are), and the 16-bit views of it. */
static void test_pack_wide_from_32_bit(void)
{
    int32_t b0[2 * 2], b1[2 * 2], ph[HUB_FEED_PHONE_ALL * 2], w[HUB_FEED_WIDE * 2];
    for (int i = 0; i < 2; i++) {
        b0[2 * i] = 0x12345600 + i;
        b0[2 * i + 1] = -0x12345600;
        b1[2 * i] = INT32_MAX;
        b1[2 * i + 1] = INT32_MIN;
        for (int j = 0; j < HUB_FEED_PHONE_ALL; j++) {
            ph[i * HUB_FEED_PHONE_ALL + j] = (j + 1) * 0x00010100 + i;
        }
    }
    hub_feed_pack_wide_s32(b0, b1, ph, HUB_FEED_PHONE_ALL, w, 2);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL_INT32(b0[2 * i], w[i * HUB_FEED_WIDE + 0]);
        TEST_ASSERT_EQUAL_INT32(b1[2 * i + 1], w[i * HUB_FEED_WIDE + 3]);
        for (int j = 0; j < HUB_FEED_PHONE_ALL; j++) {
            TEST_ASSERT_EQUAL_INT32(ph[i * HUB_FEED_PHONE_ALL + j], w[i * HUB_FEED_WIDE + 4 + j]);
        }
    }
    int16_t n4[HUB_FEED_PHONE * 2];
    hub_feed_s32_to_s16(ph, HUB_FEED_PHONE_ALL, n4, HUB_FEED_PHONE, 2); /* phone feeds 0..3 for the 8-wide tap */
    TEST_ASSERT_EQUAL_INT16(1, n4[0]);   /* 0x00010100 rounds to 1 */
    TEST_ASSERT_EQUAL_INT16(4, n4[3]);   /* 0x00040400 */
    int16_t bus[4];
    hub_feed_s32_to_s16(b1, 2, bus, 2, 2);
    TEST_ASSERT_EQUAL_INT16(INT16_MAX, bus[0]); /* saturated, never wrapped */
    TEST_ASSERT_EQUAL_INT16(INT16_MIN, bus[1]);
}

/* show_profile_default_mono8() with the phone streams named and enabled: a valid profile. */
static void mono8_profile(show_profile_t *p)
{
    show_profile_default_mono8(p, "Cinema");
    static const char *const names[SHOW_MAX_PHONE_STREAMS] = {"Cinema HI", "Cinema FR", "Cinema DE", "Cinema IT"};
    static const char *const langs[SHOW_MAX_PHONE_STREAMS] = {"ell", "fra", "deu", "ita"};
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        p->phone[i].enabled = true;
        snprintf(p->phone[i].name, sizeof p->phone[i].name, "%s", names[i]);
        snprintf(p->phone[i].lang, sizeof p->phone[i].lang, "%s", langs[i]);
    }
    char err[160] = "";
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(p, err, sizeof err), err);
}

/* One block of the audio task's path: router -> buses + phone block -> stream block. */
typedef struct {
    router_t r;
    int16_t in[BLOCK * 8];
    int16_t bus[2][BLOCK * 2];
    int16_t phone[BLOCK * HUB_FEED_PHONE];
    int16_t feed[BLOCK * 4];
    int16_t stream[BLOCK * S];
} path_t;

static void path_init(path_t *pa, const router_map_t *m)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, RATE, 8);
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT; /* as audio_hub */
    cfg.check_ms = ROUTER_CHECK_MS_DEFAULT;
    TEST_ASSERT_TRUE(router_init(&pa->r, &cfg));
    TEST_ASSERT_TRUE(router_set_map(&pa->r, m));
}

/* USB channel c, frame n since the start: a distinct ramp per channel. */
static int16_t usb(int c, uint32_t n)
{
    return (int16_t)(c * 3000 + (int)(n % 1000));
}

static void path_block(path_t *pa, uint32_t n0, bool phones)
{
    for (int i = 0; i < BLOCK; i++) {
        for (int c = 0; c < 8; c++) {
            pa->in[i * 8 + c] = usb(c, n0 + (uint32_t)i);
        }
    }
    router_process_feeds(&pa->r, pa->in, BLOCK, pa->bus[0], pa->bus[1], phones ? pa->phone : NULL);
    hub_feed_pack_outputs(pa->bus[0], pa->bus[1], pa->feed, BLOCK);
    if (phones) {
        hub_feed_pack_streams(pa->bus[0], pa->bus[1], pa->phone, pa->stream, BLOCK);
    }
}

static void test_mono8_show_streams_are_usb_1_to_8(void)
{
    static show_profile_t p;
    mono8_profile(&p);
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    static path_t pa;
    path_init(&pa, &m);
    path_block(&pa, 0, true);
    for (int i = 0; i < BLOCK; i++) {
        for (int c = 0; c < S; c++) {
            TEST_ASSERT_EQUAL_INT16(usb(c, (uint32_t)i), pa.stream[i * S + c]); /* stream c + 1 = USB c + 1 */
        }
        for (int c = 0; c < 4; c++) {
            TEST_ASSERT_EQUAL_INT16(pa.stream[i * S + c], pa.feed[i * 4 + c]); /* the old feed tap unchanged */
        }
    }
}

static void test_phone_stream_added_and_removed_on_air(void)
{
    static show_profile_t p;
    mono8_profile(&p);
    p.phone[2].enabled = false;
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    static path_t pa, ref;
    path_init(&pa, &m);
    path_init(&ref, &m);
    uint32_t n = 0;
    path_block(&pa, n, true);
    path_block(&ref, n, true);
    n += BLOCK;
    for (int i = 0; i < BLOCK; i++) {
        TEST_ASSERT_EQUAL_INT16(0, pa.stream[i * S + 6]); /* [phone.3] off: silence */
    }
    /* The operator enables [phone.3] between two blocks (Applies "phone" for p4-mcast, "audio" here). */
    p.phone[2].enabled = true;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_TRUE(router_publish_map(&pa.r, &m));
    for (int b = 0; b < 5; b++, n += BLOCK) {
        path_block(&pa, n, true);
        path_block(&ref, n, true);
        TEST_ASSERT_EQUAL_INT16_ARRAY(ref.bus[0], pa.bus[0], BLOCK * 2); /* the broadcasts never move */
        TEST_ASSERT_EQUAL_INT16_ARRAY(ref.bus[1], pa.bus[1], BLOCK * 2);
        for (int i = 0; i < BLOCK; i++) {
            const uint32_t k = (uint32_t)(b * BLOCK + i + 1); /* frames into the 960-frame fade */
            const int16_t full = usb(6, n + (uint32_t)i);
            const int16_t want = k >= 960 ? full : (int16_t)((int32_t)full * (int32_t)k / 960);
            TEST_ASSERT_INT16_WITHIN(1, want, pa.stream[i * S + 6]);
            TEST_ASSERT_EQUAL_INT16(usb(7, n + (uint32_t)i), pa.stream[i * S + 7]);
        }
    }
    TEST_ASSERT_TRUE(router_settled(&pa.r));
    /* ... and disables it again: a fade to silence, the others untouched. */
    p.phone[2].enabled = false;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    TEST_ASSERT_TRUE(router_publish_map(&pa.r, &m));
    for (int b = 0; b < 5; b++, n += BLOCK) {
        path_block(&pa, n, true);
        path_block(&ref, n, true);
        TEST_ASSERT_EQUAL_INT16_ARRAY(ref.stream, pa.stream, 6); /* frame 0: streams 1..6 identical */
    }
    for (int i = 0; i < BLOCK; i++) {
        TEST_ASSERT_EQUAL_INT16(0, pa.stream[i * S + 6]);
    }
}

static void test_delay_line_delays_the_phone_feeds_with_the_outputs(void)
{
    /* With T on, the line holds the 8 stream channels: the Auracast reader gives the buses (outputs only),
     * the local reader the local stream tap, both at their delays; the phone feeds stay in step. */
    static show_profile_t p;
    mono8_profile(&p);
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, &m));
    static path_t pa;
    path_init(&pa, &m);
    const uint32_t cap = hub_delay_capacity_frames(RATE, BLOCK);
    static int16_t mem[(HUB_DELAY_MAX_MS * (RATE / 1000) + BLOCK) * S];
    TEST_ASSERT_EQUAL_UINT32(sizeof mem / sizeof mem[0] / S, cap);
    memset(mem, 0, sizeof mem);
    hub_delay_line_t dl;
    TEST_ASSERT_TRUE(hub_delay_line_attach(&dl, mem, cap, S));
    hub_delay_reader_t aur, loc;
    hub_delay_reader_init(&aur, 4800, 960); /* 100 ms */
    hub_delay_reader_init(&loc, 7200, 960); /* 150 ms */
    static int16_t dly[BLOCK * S], b0[BLOCK * 2], b1[BLOCK * 2];
    uint32_t n = 0;
    for (int b = 0; b < 40; b++, n += BLOCK) { /* 200 ms */
        path_block(&pa, n, true);
        hub_delay_line_write(&dl, pa.stream, BLOCK);
        hub_delay_line_read(&dl, &aur, dly, BLOCK);
        hub_feed_unpack_buses(dly, b0, b1, BLOCK);
        if (n >= 4800) {
            for (int i = 0; i < BLOCK; i++) {
                TEST_ASSERT_EQUAL_INT16(usb(0, n + (uint32_t)i - 4800), b0[2 * i]);
                TEST_ASSERT_EQUAL_INT16(usb(3, n + (uint32_t)i - 4800), b1[2 * i + 1]);
            }
        }
        hub_delay_line_read(&dl, &loc, dly, BLOCK);
        if (n >= 7200) {
            for (int i = 0; i < BLOCK; i++) {
                for (int c = 0; c < S; c++) {
                    TEST_ASSERT_EQUAL_INT16(usb(c, n + (uint32_t)i - 7200), dly[i * S + c]);
                }
            }
        }
    }
    /* 2 s of 8 channels of 16 bit: about 1.5 MB, twice the 4-output line. */
    TEST_ASSERT_EQUAL_UINT32(1539840u, (uint32_t)(cap * S * sizeof(int16_t)));
}

/* ------------------------------------------------------------------------- */
/* CPU budget: eight feeds against four (printed; the bench measures the kit)  */
/* ------------------------------------------------------------------------- */

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

typedef enum {
    LOAD_TODAY = 0,    /* 8-ch stereo-pair layout: 4 mixed outputs, feed tap */
    LOAD_MONO8_4,      /* mono8, phone feeds off (a mono8 show without phone-only streams) */
    LOAD_MONO8_8,      /* mono8, 4 phone feeds: 8 feeds, feed tap + stream tap */
    LOAD_MIX8,         /* 8 feeds, every one a mix (the worst case the router can be asked for) */
    LOAD_MONO8_8_FADE, /* LOAD_MONO8_8 with every feed crossfading all the time */
    LOADS
} load_t;

static const char *const s_load_name[LOADS] = {
    "today: 4 outputs (stereo pairs, 4 mixes)",
    "mono8, phone feeds off",
    "mono8, 4 phone feeds (8 feeds)",
    "8 feeds, all mixes",
    "8 feeds, all crossfading",
};

static void load_map(router_map_t *m, load_t load, int alt)
{
    show_profile_t p;
    if (load == LOAD_TODAY) {
        show_profile_default_ch(&p, "Cinema", 8);
        TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, m));
        return;
    }
    mono8_profile(&p);
    if (load == LOAD_MONO8_4) {
        for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
            p.phone[i].enabled = false;
        }
    }
    TEST_ASSERT_TRUE(router_map_from_profile(&p, 8, m));
    if (load == LOAD_MIX8) {
        for (int k = 0; k < ROUTER_OUTPUTS; k++) {
            m->mix[k / 2][k % 2] = true;
            m->src2[k / 2][k % 2] = (int8_t)((k + 1) % 8);
        }
        for (int i = 0; i < ROUTER_PHONE_FEEDS; i++) {
            m->phone_mix[i] = true;
            m->phone_src2[i] = (int8_t)((4 + i + 1) % 8);
        }
    }
    if (load == LOAD_MONO8_8_FADE && alt) { /* every feed one channel up: all eight change */
        for (int k = 0; k < ROUTER_OUTPUTS; k++) {
            m->src[k / 2][k % 2] = (int8_t)((k + 1) % 8);
        }
        for (int i = 0; i < ROUTER_PHONE_FEEDS; i++) {
            m->phone_src[i] = (int8_t)((4 + i + 1) % 8);
        }
    }
}

/* Microseconds per 5 ms block (best of 5 runs of 2000 blocks); dl_ch 0 = T off, else T on with that line. */
static double measure(load_t load, uint32_t dl_ch)
{
    static path_t pa;
    router_map_t m[2];
    load_map(&m[0], load, 0);
    load_map(&m[1], load, 1);
    path_init(&pa, &m[0]);
    const bool phones = load != LOAD_TODAY; /* audio_hub renders the phone block whenever it runs */
    const uint32_t cap = hub_delay_capacity_frames(RATE, BLOCK);
    static int16_t mem[(HUB_DELAY_MAX_MS * (RATE / 1000) + BLOCK) * S];
    static int16_t dly[BLOCK * S], b0[BLOCK * 2], b1[BLOCK * 2];
    hub_delay_line_t dl;
    hub_delay_reader_t aur, loc;
    if (dl_ch) {
        memset(mem, 0, sizeof mem);
        TEST_ASSERT_TRUE(hub_delay_line_attach(&dl, mem, cap, dl_ch));
        hub_delay_reader_init(&aur, 18000, 960); /* T 500: 374.5 ms */
        hub_delay_reader_init(&loc, 22000, 960);
    }
    double best = 1e30;
    uint32_t n = 0;
    for (int run = 0; run < 5; run++) {
        double t0 = now_us();
        for (int b = 0; b < 2000; b++, n += BLOCK) {
            if (load == LOAD_MONO8_8_FADE && router_settled(&pa.r)) {
                (void)router_publish_map(&pa.r, &m[(b / 4) & 1]);
            }
            path_block(&pa, n, phones);
            if (dl_ch) {
                const int16_t *src = dl_ch == S ? pa.stream : pa.feed;
                hub_delay_line_write(&dl, src, BLOCK);
                hub_delay_line_read(&dl, &aur, dly, BLOCK);
                if (dl_ch == S) {
                    hub_feed_unpack_buses(dly, b0, b1, BLOCK);
                } else {
                    memcpy(b0, dly, sizeof b0); /* stands for the 4-channel unpack of before */
                }
                hub_delay_line_read(&dl, &loc, dly, BLOCK);
            }
        }
        double us = (now_us() - t0) / 2000.0;
        best = us < best ? us : best;
    }
    return best;
}

static void test_budget_eight_feeds(void)
{
    double t[LOADS], line4, line8;
    for (int l = 0; l < LOADS; l++) {
        t[l] = measure((load_t)l, 0);
    }
    line4 = measure(LOAD_TODAY, 4);
    line8 = measure(LOAD_MONO8_8, S);
    printf("\n  phone-feeds budget on this host (us per 5 ms block, router + feed blocks, best of 5 x 2000):\n");
    for (int l = 0; l < LOADS; l++) {
        printf("    %-44s %7.2f us  (x%.2f of today)\n", s_load_name[l], t[l], t[l] / t[LOAD_TODAY]);
    }
    printf("    %-44s %7.2f us  (x%.2f)\n", "today + T on (4-channel delay line)", line4, line4 / t[LOAD_TODAY]);
    printf("    %-44s %7.2f us  (x%.2f)\n", "8 feeds + T on (8-channel delay line)", line8, line8 / t[LOAD_TODAY]);
    printf("    router_t %u bytes (internal RAM in audio_hub)\n", (unsigned)sizeof(router_t));
    /* Sanity only (timing on a shared PC and under sanitizers is no test): every load fits a block. */
    for (int l = 0; l < LOADS; l++) {
        TEST_ASSERT_TRUE(t[l] < 5000.0);
    }
}

/* wide16 (2026-10-07): the audio task's block on the 16-channel card with CONFIG_AUDIO_HUB_WIDE16: 16 USB channels
 * x 32 bit into the router (mono16: four broadcasts and twelve phone feeds, 16 feeds), the buses and phone feeds
 * 0..3 to 16 bit (the I2S writes, the stream tap), the wide stream feed for a wide tap. Against today's 8-channel
 * 16-bit block (mono8, 8 feeds) on this host: the bench measures the P4. */
static double measure_wide(bool wide)
{
    static router_t r;
    static int32_t in32[BLOCK * 16], bus32[2][BLOCK * 2], ph32[BLOCK * HUB_FEED_PHONE_ALL], w[BLOCK * HUB_FEED_WIDE];
    static int16_t in16[BLOCK * 8], bus16[2][BLOCK * 2], ph16[BLOCK * HUB_FEED_PHONE], st[BLOCK * S];
    router_cfg_t cfg;
    router_default_cfg(&cfg, RATE, wide ? 16 : 8);
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT;
    cfg.check_ms = ROUTER_CHECK_MS_DEFAULT;
    if (wide) {
        cfg.in_fmt = ROUTER_FMT_S32;
        cfg.out_fmt = ROUTER_FMT_S32;
        cfg.phone_feeds = HUB_FEED_PHONE_ALL;
    }
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    router_map_t m;
    router_default_map(&m, wide ? 16 : 8);
    const int phones = wide ? HUB_FEED_PHONE_ALL : HUB_FEED_PHONE;
    for (int i = 0; i < phones; i++) {
        m.phone_on[i] = true;
        m.phone_src[i] = (int8_t)(4 + i);
    }
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    double best = 1e30;
    uint32_t n = 0;
    for (int run = 0; run < 5; run++) {
        double t0 = now_us();
        for (int b = 0; b < 2000; b++, n += BLOCK) {
            if (wide) {
                for (int i = 0; i < BLOCK; i++) {
                    for (int c = 0; c < 16; c++) {
                        in32[i * 16 + c] = (int32_t)usb(c, n + (uint32_t)i) * 65536 + 0x1200;
                    }
                }
                router_process_feeds(&r, in32, BLOCK, bus32[0], bus32[1], ph32);
                hub_feed_s32_to_s16(bus32[0], 2, bus16[0], 2, BLOCK);
                hub_feed_s32_to_s16(bus32[1], 2, bus16[1], 2, BLOCK);
                hub_feed_s32_to_s16(ph32, HUB_FEED_PHONE_ALL, ph16, HUB_FEED_PHONE, BLOCK);
                hub_feed_pack_streams(bus16[0], bus16[1], ph16, st, BLOCK);
                hub_feed_pack_wide_s32(bus32[0], bus32[1], ph32, HUB_FEED_PHONE_ALL, w, BLOCK);
            } else {
                for (int i = 0; i < BLOCK; i++) {
                    for (int c = 0; c < 8; c++) {
                        in16[i * 8 + c] = usb(c, n + (uint32_t)i);
                    }
                }
                router_process_feeds(&r, in16, BLOCK, bus16[0], bus16[1], ph16);
                hub_feed_pack_streams(bus16[0], bus16[1], ph16, st, BLOCK);
            }
        }
        double us = (now_us() - t0) / 2000.0;
        best = us < best ? us : best;
    }
    return best;
}

static void test_budget_wide16(void)
{
    double t8 = measure_wide(false), t16 = measure_wide(true);
    printf("\n  wide16 budget on this host (us per 5 ms block, input fill + router + feed blocks, best of 5 x 2000):\n");
    printf("    %-44s %7.2f us\n", "8 ch x 16 bit, mono8 (8 feeds), stream feed", t8);
    printf("    %-44s %7.2f us  (x%.2f)\n", "16 ch x 32 bit, mono16 (16 feeds), + wide feed", t16, t16 / t8);
    TEST_ASSERT_TRUE(t16 < 5000.0); /* sanity only: timing on a shared PC is no test */
}

/* stall (2026-10-08): the inline rounding of hub_feed_s32_to_s16() is dsp_slot32_to_s16(), value for value. */
static void test_s32_to_s16_is_dsp_slot32_to_s16(void)
{
    static const int32_t edge[] = {INT32_MIN, INT32_MIN + 1, -0x10000, -0x8001, -0x8000, -0x7FFF, -1, 0, 1,
                                   0x7FFF, 0x8000, 0x8001, 0x10000, 0x7FFF7FFF, 0x7FFF8000, INT32_MAX - 1, INT32_MAX};
    int16_t got;
    for (size_t k = 0; k < sizeof edge / sizeof edge[0]; k++) {
        hub_feed_s32_to_s16(&edge[k], 1, &got, 1, 1);
        TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(edge[k]), got);
    }
    uint32_t seed = 7;
    for (int k = 0; k < 100000; k++) {
        seed = seed * 1664525u + 1013904223u;
        int32_t v = (int32_t)seed;
        hub_feed_s32_to_s16(&v, 1, &got, 1, 1);
        TEST_ASSERT_EQUAL_INT16(dsp_slot32_to_s16(v), got);
    }
}

void run_hub_feed_tests(void);

void run_hub_feed_tests(void)
{
    RUN_TEST(test_pack_and_unpack);
    RUN_TEST(test_pack_wide_from_16_bit);
    RUN_TEST(test_pack_wide_from_32_bit);
    RUN_TEST(test_s32_to_s16_is_dsp_slot32_to_s16);
    RUN_TEST(test_mono8_show_streams_are_usb_1_to_8);
    RUN_TEST(test_phone_stream_added_and_removed_on_air);
    RUN_TEST(test_delay_line_delays_the_phone_feeds_with_the_outputs);
    RUN_TEST(test_budget_eight_feeds);
    RUN_TEST(test_budget_wide16);
}
