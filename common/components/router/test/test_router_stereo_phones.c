/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Stereo phone streams (2026-10-30, ADR-0036 phase S2; docs/runbooks/p4-audio-stereo.md section 4.1):
 *   - router_map_from_profile() for profiles with 0, 1, 4 and 8 stereo phone streams on the 16-channel card (audio_hub's
 *     test_hub_stereo_tap.c checks that show_profile_validate() takes them and refuses the bad pairs): the map is
 *     byte for byte the mono profile's map with only phone_stereo set, and a profile without stereo renders exactly
 *     what router_process_feeds() renders (router_process_stereo() writes nothing, returns 0);
 *   - the pairs only on odd-start USB pairs: an even start, a gap, a stereo version without its mix or beyond the card
 *     is left out (the feed silent, the function false), as router_stereo_pair_check() says;
 *   - router_process_stereo()'s compact pairs are exactly router_process_pairs()'s sides of the same feeds, block after
 *     block through crossfades (a moved pair, a flag set and cleared, an override), and at most max_pairs of them;
 *   - the mono feed of every stereo phone stream (the hub's fallback encoder's channel) is rule 3 of its own pair,
 *     bit for bit.
 */
#include "router.h"
#include "router_profile.h"
#include "show_profile.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

#define FS  48000
#define BLK 240
#define CH  16
#define F   ROUTER_FEEDS_ALL /* 16 feeds: the four outputs and twelve phone feeds */

static uint32_t s_lcg = 20261030u;

static uint32_t rnd(void)
{
    s_lcg = s_lcg * 1664525u + 1013904223u;
    return s_lcg;
}

static int32_t s_in[BLK * CH];
static int32_t s_b0[BLK * 2], s_b1[BLK * 2], s_ph[BLK * ROUTER_PHONE_FEEDS_ALL];
static int32_t s_b0x[BLK * 2], s_b1x[BLK * 2], s_phx[BLK * ROUTER_PHONE_FEEDS_ALL];
static int32_t s_pairs[BLK * 2 * F];
static int32_t s_st[BLK * (16 + 2 * 16)]; /* the compact block: 16 channels of the caller, then the pairs */

static void fill_in(void)
{
    for (int i = 0; i < BLK * CH; i++) {
        s_in[i] = (int32_t)(rnd() & 0xFFFFFF00u); /* 24-bit samples, left-justified */
    }
}

static void init_wide(router_t *r, uint32_t xfade_ms)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, FS, CH);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.xfade_ms = xfade_ms;
    cfg.phone_feeds = ROUTER_PHONE_FEEDS_ALL;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

/* The 16-channel card with eight versions on the eight odd-start pairs: version v (0..7) on USB 2v+1 + 2v+2
 * (usb_channel 2v, mix_with 2v + 1), mixed; versions 0..3 the broadcasts (board A/B, slot v % 2: feed v), 4..7 the
 * phone streams [phone.1..4] (hub streams 5..8: feed v). The first `stereo` of them stereo, [phone.N] first, then
 * the broadcasts (layout A: a stereo broadcast plays its mix on its slot, its stream 1..4 goes to phones in stereo). */
static bool is_stereo(int v, int stereo)
{
    return v >= 8 ? false : v >= 4 ? v - 4 < stereo : v < stereo - 4;
}

static uint32_t stereo_feeds(int stereo)
{
    uint32_t f = 0;
    for (int v = 0; v < 8; v++) {
        f |= is_stereo(v, stereo) ? 1u << v : 0u;
    }
    return f;
}

static void eight_pairs(show_profile_t *p, int stereo)
{
    memset(p, 0, sizeof *p); /* by hand: the router's host test does not link show_profile (audio_hub's validates it) */
    p->input_channels = CH;
    for (int v = 0; v < 8; v++) {
        bool *st;
        uint8_t *ch, *with;
        bool *mix;
        if (v < 4) {
            show_broadcast_t *bc = &p->bcast[v];
            bc->enabled = true;
            bc->board = (char)('A' + v / 2);
            bc->slot = (uint8_t)(v % 2);
            st = &bc->stereo, ch = &bc->usb_channel, with = &bc->mix_with, mix = &bc->mix;
        } else {
            show_phone_stream_t *ph = &p->phone[v - 4];
            ph->enabled = true;
            snprintf(ph->name, sizeof ph->name, "Stream %d", v + 1);
            memcpy(ph->lang, "ell", 4);
            st = &ph->stereo, ch = &ph->usb_channel, with = &ph->mix_with, mix = &ph->mix;
        }
        *ch = (uint8_t)(2 * v);
        *mix = true;
        *with = (uint8_t)(2 * v + 1);
        *st = is_stereo(v, stereo);
    }
}

/* Maps with 0, 1, 4 and 8 stereo phone streams: the map is the mono map with only the stereo flags set; the feeds bit
 * for bit the mono map's; the compact pairs = USB left/right; each fallback channel = rule 3 of its pair. */
static void test_profile_stereo_phone_streams_0_1_4_8(void)
{
    static const int counts[] = {0, 1, 4, 8};
    static show_profile_t pm, ps;
    static router_t a, b;
    eight_pairs(&pm, 0);
    router_map_t mm;
    TEST_ASSERT_TRUE(router_map_from_profile(&pm, CH, &mm));
    for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        const int n = counts[c];
        eight_pairs(&ps, n);
        router_map_t ms;
        TEST_ASSERT_TRUE(router_map_from_profile(&ps, CH, &ms));
        for (int i = 0; i < ROUTER_PHONE_FEEDS_ALL; i++) {
            TEST_ASSERT_EQUAL(is_stereo(4 + i, n), ms.phone_stereo[i]);
            ms.phone_stereo[i] = false;
        }
        for (int v = 0; v < ROUTER_OUTPUTS; v++) {
            TEST_ASSERT_EQUAL(is_stereo(v, n), ms.stereo[v / 2][v % 2]);
            ms.stereo[v / 2][v % 2] = false;
        }
        TEST_ASSERT_EQUAL_MEMORY(&mm, &ms, sizeof mm); /* nothing else differs, padding included (both memset) */
        TEST_ASSERT_TRUE(router_map_from_profile(&ps, CH, &ms));

        init_wide(&a, 0);
        init_wide(&b, 0);
        TEST_ASSERT_TRUE(router_set_map(&a, &mm));
        TEST_ASSERT_TRUE(router_set_map(&b, &ms));
        for (int blk = 0; blk < 8; blk++) {
            fill_in();
            memset(s_st, 0x5A, sizeof s_st);
            router_process_feeds(&a, s_in, BLK, s_b0, s_b1, s_ph);
            const uint32_t got = router_process_stereo(&b, s_in, BLK, s_b0x, s_b1x, s_phx, NULL, s_st, 16,
                                                       (1u << F) - 1u, 8);
            /* every mono destination and the fallback: bit for bit the mono map's feeds */
            TEST_ASSERT_EQUAL_MEMORY(s_b0, s_b0x, sizeof s_b0);
            TEST_ASSERT_EQUAL_MEMORY(s_b1, s_b1x, sizeof s_b1);
            TEST_ASSERT_EQUAL_MEMORY(s_ph, s_phx, sizeof s_ph);
            TEST_ASSERT_EQUAL_HEX32(stereo_feeds(n), got);
            if (n == 0) { /* nothing written: the tap's block is the wide block alone */
                for (size_t i = 0; i < sizeof s_st / sizeof s_st[0]; i++) {
                    TEST_ASSERT_EQUAL_HEX32(0x5A5A5A5Au, (uint32_t)s_st[i]);
                }
                continue;
            }
            const int W = 16 + 2 * n;
            for (int i = 0; i < BLK; i++) {
                const int32_t *x = &s_in[i * CH], *o = &s_st[i * W];
                int j = 0; /* the j-th stereo feed in feed order */
                for (int v = 0; v < 8; v++) {
                    const int32_t feed = v < ROUTER_OUTPUTS ? (v < 2 ? s_b0x : s_b1x)[i * 2 + v % 2]
                                                            : s_phx[i * ROUTER_PHONE_FEEDS_ALL + v - ROUTER_OUTPUTS];
                    /* every feed, mono or stereo (the hub's fallback, the speaker): rule 3 of exactly its pair */
                    TEST_ASSERT_EQUAL_INT32(router_mono_s32(x[2 * v], x[2 * v + 1]), feed);
                    if (!is_stereo(v, n)) {
                        continue;
                    }
                    TEST_ASSERT_EQUAL_INT32(x[2 * v], o[16 + 2 * j]);     /* left = the odd USB channel */
                    TEST_ASSERT_EQUAL_INT32(x[2 * v + 1], o[17 + 2 * j]); /* right = the next one */
                    TEST_ASSERT_EQUAL_INT32(feed, router_mono_s32(o[16 + 2 * j], o[17 + 2 * j]));
                    j++;
                }
                TEST_ASSERT_EQUAL_INT(n, j);
                TEST_ASSERT_EQUAL_HEX32(0x5A5A5A5Au, (uint32_t)o[0]); /* the caller's channels untouched */
                TEST_ASSERT_EQUAL_HEX32(0x5A5A5A5Au, (uint32_t)o[15]);
            }
            for (int i = BLK * W; i < (int)(sizeof s_st / sizeof s_st[0]); i++) {
                TEST_ASSERT_EQUAL_HEX32(0x5A5A5A5Au, (uint32_t)s_st[i]); /* nothing after the block */
            }
        }
    }
}

/* Pairs on odd starts only: every other stereo version is left out (silent feed, false), never half a pair or mono. */
static void test_profile_stereo_pairs_on_odd_channels_only(void)
{
    static show_profile_t p;
    router_map_t m;
    char err[160];
    struct {
        uint8_t ch, with;
        bool mix;
        uint8_t card;
    } bad[] = {
        {1, 2, true, 16},  /* USB 2+3: even start */
        {0, 2, true, 16},  /* USB 1+3: not adjacent */
        {1, 0, true, 16},  /* USB 2+1: swapped */
        {0, 1, false, 16}, /* stereo without its mix */
        {8, 9, true, 8},   /* USB 9+10 on an 8-channel card */
    };
    for (size_t c = 0; c < sizeof bad / sizeof bad[0]; c++) {
        eight_pairs(&p, 0);
        for (int i = 1; i < 8; i++) {
            p.phone[i].enabled = false;
        }
        p.phone[0].usb_channel = bad[c].ch;
        p.phone[0].mix = bad[c].mix;
        p.phone[0].mix_with = bad[c].with;
        p.phone[0].stereo = true;
        TEST_ASSERT_FALSE(router_stereo_pair_check(bad[c].ch, bad[c].with, bad[c].card, err, sizeof err) &&
                          bad[c].mix);
        TEST_ASSERT_FALSE(router_map_from_profile(&p, bad[c].card, &m));
        TEST_ASSERT_FALSE(m.phone_on[0]);
        TEST_ASSERT_FALSE(m.phone_stereo[0]);
        static router_t r;
        router_cfg_t cfg;
        router_default_cfg(&cfg, FS, bad[c].card);
        cfg.phone_feeds = ROUTER_PHONE_FEEDS_ALL;
        TEST_ASSERT_TRUE(router_init(&r, &cfg));
        TEST_ASSERT_TRUE(router_map_valid(&r, &m)); /* what is left plays */
    }
    /* every odd-start pair of the card is good */
    for (uint8_t l = 0; l + 1 < CH; l += 2) {
        TEST_ASSERT_TRUE(router_stereo_pair_check(l, l + 1, CH, NULL, 0));
        TEST_ASSERT_FALSE(router_stereo_pair_check(l + 1, l + 2, CH, NULL, 0));
    }
}

/* A map with stereo feeds k: outputs and phone feeds on odd-start pairs (a router allows two feeds on one pair). */
static void set_feed(router_map_t *m, int k, int src, int src2, bool stereo)
{
    if (k < ROUTER_OUTPUTS) {
        const int bus = k / 2, side = k % 2;
        m->src[bus][side] = (int8_t)src;
        m->mix[bus][side] = src2 >= 0;
        m->src2[bus][side] = (int8_t)(src2 >= 0 ? src2 : 0);
        m->stereo[bus][side] = stereo;
    } else {
        const int i = k - ROUTER_OUTPUTS;
        m->phone_on[i] = src >= 0;
        m->phone_src[i] = (int8_t)(src >= 0 ? src : 0);
        m->phone_mix[i] = src2 >= 0;
        m->phone_src2[i] = (int8_t)(src2 >= 0 ? src2 : 0);
        m->phone_stereo[i] = stereo;
    }
}

/* Compare the compact block with the full pairs for the feeds it picked. */
static void check_compact_is_full(uint32_t picked, int base)
{
    int n = 0;
    for (uint32_t f = picked; f; f &= f - 1u) {
        n++;
    }
    const int W = base + 2 * n;
    for (int i = 0; i < BLK; i++) {
        int j = 0;
        for (int k = 0; k < F; k++) {
            if (!((picked >> k) & 1u)) {
                continue;
            }
            TEST_ASSERT_EQUAL_INT32(s_pairs[i * 2 * F + 2 * k], s_st[i * W + base + 2 * j]);
            TEST_ASSERT_EQUAL_INT32(s_pairs[i * 2 * F + 2 * k + 1], s_st[i * W + base + 2 * j + 1]);
            j++;
        }
    }
}

/* The compact pairs are router_process_pairs()'s sides of the stereo feeds, through every kind of crossfade, and the
 * feeds are bit for bit what router_process_pairs() renders (two routers fed the same maps). */
static void test_compact_pairs_are_the_full_pairs(void)
{
    static router_t a, b;
    init_wide(&a, 20); /* 960-frame crossfades: four blocks */
    init_wide(&b, 20);
    router_map_t m;
    router_default_map(&m, CH);
    set_feed(&m, 0, 0, 1, true);  /* INT stereo USB 1+2 */
    set_feed(&m, 1, 2, -1, false);
    set_feed(&m, 2, 3, -1, false);
    set_feed(&m, 3, ROUTER_SILENCE, -1, false);
    set_feed(&m, 4, 4, 5, true);  /* stream 5 stereo USB 5+6 */
    set_feed(&m, 5, 6, 7, false); /* stream 6: USB 7+8 mixed, mono */
    set_feed(&m, 9, 8, 9, true);  /* stream 10 stereo USB 9+10 */
    TEST_ASSERT_TRUE(router_set_map(&a, &m));
    TEST_ASSERT_TRUE(router_set_map(&b, &m));
    static int16_t tone[50];
    for (int i = 0; i < 50; i++) {
        tone[i] = (int16_t)(i * 500 - 12000);
    }
    for (int step = 0; step < 6; step++) {
        switch (step) {
        case 1: set_feed(&m, 4, 10, 11, true); break;  /* the pair moves (crossfade L/R to L/R) */
        case 2: set_feed(&m, 5, 6, 7, true); break;    /* a mono mix becomes stereo (mix -> L/R) */
        case 3: m.phone_ovr[5].buf = tone; m.phone_ovr[5].len = 50; break; /* the routing test on stream 10 */
        case 4: m.phone_ovr[5].buf = NULL; m.phone_ovr[5].len = 0; set_feed(&m, 0, 0, 1, false); break;
        case 5: set_feed(&m, 9, ROUTER_SILENCE, -1, false); break; /* stream 10 off */
        default: break;
        }
        if (step > 0) {
            TEST_ASSERT_TRUE(router_publish_map(&a, &m));
            TEST_ASSERT_TRUE(router_publish_map(&b, &m));
        }
        for (int blk = 0; blk < 6; blk++) {
            fill_in();
            router_process_pairs(&a, s_in, BLK, s_b0, s_b1, s_ph, s_pairs);
            const uint32_t got = router_process_stereo(&b, s_in, BLK, s_b0x, s_b1x, s_phx, NULL, s_st, 16,
                                                       (1u << F) - 1u, 8);
            TEST_ASSERT_EQUAL_MEMORY(s_b0, s_b0x, sizeof s_b0);
            TEST_ASSERT_EQUAL_MEMORY(s_b1, s_b1x, sizeof s_b1);
            TEST_ASSERT_EQUAL_MEMORY(s_ph, s_phx, sizeof s_ph);
            uint32_t st = 0;
            for (unsigned k = 0; k < F; k++) {
                st |= router_feed_stereo(&b, k) ? 1u << k : 0u;
            }
            TEST_ASSERT_EQUAL_HEX32(st, got);
            check_compact_is_full(got, 16);
        }
    }
    /* Both at once (the pair tap and the stereo stream tap registered): the same pairs in both blocks. */
    set_feed(&m, 0, 0, 1, true);
    TEST_ASSERT_TRUE(router_publish_map(&b, &m));
    static int32_t pairs2[BLK * 2 * F];
    for (int blk = 0; blk < 6; blk++) {
        fill_in();
        router_process_pairs(&a, s_in, BLK, s_b0, s_b1, s_ph, s_pairs); /* a keeps the old map: ignore it */
        const uint32_t got = router_process_stereo(&b, s_in, BLK, s_b0x, s_b1x, s_phx, pairs2, s_st, 16,
                                                   (1u << F) - 1u, 8);
        memcpy(s_pairs, pairs2, sizeof pairs2);
        check_compact_is_full(got, 16);
    }
}

/* At most max_pairs, the first in feed order; `feeds` limits the choice; base 0 works; stereo NULL writes nothing. */
static void test_compact_pairs_limits(void)
{
    static router_t r;
    init_wide(&r, 0);
    router_map_t m;
    router_default_map(&m, CH);
    for (int k = 0; k < F; k++) { /* sixteen stereo feeds on the eight pairs, two feeds a pair */
        set_feed(&m, k, 2 * (k % 8), 2 * (k % 8) + 1, true);
    }
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    fill_in();
    TEST_ASSERT_EQUAL_HEX32(0x00FFu, router_process_stereo(&r, s_in, BLK, s_b0, s_b1, s_ph, NULL, s_st, 16,
                                                            0xFFFFu, 8));
    TEST_ASSERT_EQUAL_HEX32(0xF000u, router_process_stereo(&r, s_in, BLK, s_b0, s_b1, s_ph, NULL, s_st, 0,
                                                            0xF000u, 8));
    for (int i = 0; i < BLK; i++) { /* base 0: feed 12 (USB 9+10) first */
        TEST_ASSERT_EQUAL_INT32(s_in[i * CH + 8], s_st[i * 8 + 0]);
        TEST_ASSERT_EQUAL_INT32(s_in[i * CH + 9], s_st[i * 8 + 1]);
        TEST_ASSERT_EQUAL_INT32(s_in[i * CH + 14], s_st[i * 8 + 6]); /* feed 15: USB 15+16 */
    }
    TEST_ASSERT_EQUAL_HEX32(0u, router_process_stereo(&r, s_in, BLK, s_b0, s_b1, s_ph, NULL, NULL, 16, 0xFFFFu, 8));
    TEST_ASSERT_EQUAL_HEX32(0u, router_process_stereo(&r, s_in, BLK, s_b0, s_b1, s_ph, NULL, s_st, 16, 0xFFFFu, 0));
}

void run_router_stereo_phones_tests(void);

void run_router_stereo_phones_tests(void)
{
    RUN_TEST(test_profile_stereo_phone_streams_0_1_4_8);
    RUN_TEST(test_profile_stereo_pairs_on_odd_channels_only);
    RUN_TEST(test_compact_pairs_are_the_full_pairs);
    RUN_TEST(test_compact_pairs_limits);
}
