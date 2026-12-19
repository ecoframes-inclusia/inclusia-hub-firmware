/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Stereo phone streams (2026-10-30, ADR-0036 phase S2; docs/runbooks/p4-audio-stereo.md section 4.1): the stereo stream
 * tap's block exactly as audio_hub builds it on the wide path (route_wide(): router_process_stereo() renders the pairs
 * compactly into the scratch; feed_taps(): hub_feed_pack_wide_s32_pairs() packs the 16 channels and the pairs;
 * stereo-cost 2026-10-31), from a show profile through router_map_from_profile():
 *   - the profiles with 0, 1, 4 and 8 stereo phone streams pass show_profile_validate(), the bad pairs do not;
 *   - without a stereo stream the block is the wide stream tap's block byte for byte (16 channels; the router writes
 *     nothing), and hub_feed_pack_wide_s32_at() at width 16 is hub_feed_pack_wide_s32();
 *   - with n stereo streams: channels 0..15 are the wide stream tap's block of the same map byte for byte (a stereo
 *     stream's channel = its mono mix, the fallback's channel, = rule 3 of its pair exactly), 16 + 2j / 17 + 2j the
 *     j-th stereo stream's USB left / right (audio_hub_stereo_left()'s layout), width 16 + 2n;
 *   - stereo-cost (2026-10-31): the block is byte for byte the one of the layout before (the pairs rendered straight
 *     after channel 16, then hub_feed_pack_wide_s32_at()), for 0, 1, 2, 4 and 8 pairs, through profile changes and
 *     their crossfades; hub_feed_pack_wide_s32_pairs() = hub_feed_pack_wide_s32_at() + the pairs;
 *   - stereo-src (2026-10-31, bench m1r8E): route_wide() takes router_process_stereo_src(): plain pairs as input
 *     channels, packed straight from the input by hub_feed_pack_wide_s32_src() (no scratch), the scratch only in a
 *     crossfade or an override; the same block byte for byte, both ways exercised;
 *   - a host micro-benchmark of the block's router and packing work, and a model of the PSRAM cache lines the three
 *     layouts walk a block (summed per pass, and first touches = line fills), printed only (the kit measures the P4).
 */
#ifdef _WIN32
#include <windows.h> /* QueryPerformanceCounter (the benchmark) */
#else
#define _POSIX_C_SOURCE 200809L /* clock_gettime (the benchmark) */
#endif
#include "hub_feed.h"
#include "hub_line.h"
#include "hub_tdm.h"
#include "router.h"
#include "router_profile.h"
#include "show_profile.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define BLK   240
#define CH    16
#define WIDE  HUB_FEED_WIDE           /* 16 = AUDIO_HUB_WIDE_STREAM_CHANNELS */
#define PAIRS 8                       /* AUDIO_HUB_STEREO_PAIRS_MAX */
#define WMAX  (WIDE + 2 * PAIRS)      /* AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX */
#define STREAM_FEEDS ((1u << WIDE) - 1u)

static uint32_t s_lcg = 3010u;

static uint32_t rnd(void)
{
    s_lcg = s_lcg * 1664525u + 1013904223u;
    return s_lcg;
}

/* audio_hub_stereo_left() (audio_hub.h, which the host tests cannot include): feed k's left in the stereo block. */
static int left_of(uint32_t feeds, unsigned k)
{
    if (k >= WIDE || ((feeds >> k) & 1u) == 0) {
        return -1;
    }
    int j = 0;
    for (unsigned b = 0; b < k; b++) {
        j += (int)((feeds >> b) & 1u);
    }
    return WIDE + 2 * j;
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
    show_profile_default_mono16(p, "Test");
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

static void init_wide(router_t *r)
{
    router_cfg_t cfg;
    router_default_cfg(&cfg, 48000, CH);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = HUB_FEED_PHONE_ALL;
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT;
    TEST_ASSERT_TRUE(router_init(r, &cfg));
}

static int32_t s_in[BLK * CH];
static int32_t s_bus[2][BLK * 2], s_ph[BLK * HUB_FEED_PHONE_ALL], s_wide[BLK * WIDE];
static int32_t s_bus2[2][BLK * 2], s_ph2[BLK * HUB_FEED_PHONE_ALL], s_st[BLK * WMAX];
static int32_t s_scr[BLK * 2 * PAIRS]; /* audio_hub's STEREO_SCRATCH() */

static void fill_in(void)
{
    for (int i = 0; i < BLK * CH; i++) {
        s_in[i] = (int32_t)(rnd() & 0xFFFFFF00u);
    }
}

static int count_feeds(uint32_t feeds)
{
    int n = 0;
    for (uint32_t f = feeds; f; f &= f - 1u) {
        n++;
    }
    return n;
}

static int s_rows_blocks, s_rendered_blocks; /* blocks packed from the input / from the scratch (stereo_pack()) */
/* the last block's route_wide() state: from the input (s_last_src: input channels in stream-channel order) or the
 * scratch (s_last_order: hub_feed_stereo_order()'s) */
static bool s_last_rows;
static uint8_t s_last_src[2 * PAIRS], s_last_order[WIDE];

/* feed_taps()'s pack of the stereo block (n pairs): straight from the input when the router left the plain pairs to
 * the caller (src: their input channels in feed order; order: hub_feed_stereo_order()'s, NULL = in order), else from
 * the scratch. */
static void stereo_pack(int n, const uint8_t *src, bool rendered, const uint8_t *order)
{
    s_last_rows = n > 0 && !rendered;
    for (int j = 0; j < n; j++) {
        s_last_order[j] = order != NULL ? order[j] : (uint8_t)j;
        if (s_last_rows) {
            s_last_src[2 * j] = src[2 * s_last_order[j]];
            s_last_src[2 * j + 1] = src[2 * s_last_order[j] + 1];
        }
    }
    if (n == 0) {
        hub_feed_pack_wide_s32_at(s_bus2[0], s_bus2[1], s_ph2, HUB_FEED_PHONE_ALL, s_st, WIDE, BLK);
    } else if (!rendered) {
        uint8_t s[2 * PAIRS];
        for (int j = 0; j < n; j++) { /* route_wide()'s s_stereo_src */
            const int k = order != NULL ? order[j] : j;
            s[2 * j] = src[2 * k];
            s[2 * j + 1] = src[2 * k + 1];
        }
        hub_feed_pack_wide_s32_src(s_bus2[0], s_bus2[1], s_ph2, HUB_FEED_PHONE_ALL, s_in, CH, s, 2u * (uint32_t)n,
                                   s_st, BLK);
        s_rows_blocks++;
    } else {
        hub_feed_pack_wide_s32_pairs(s_bus2[0], s_bus2[1], s_ph2, HUB_FEED_PHONE_ALL, s_scr, 2u * (uint32_t)n, order,
                                     s_st, BLK);
        s_rendered_blocks++;
    }
}

/* audio_hub's two steps for one block (route_wide(), feed_taps()): returns the stereo feeds; *width = the block's
 * channels. Without a stereo feed audio_hub hands the taps the wide block: here packed into s_st at width 16. The
 * scratch is poisoned first: a block packed from the input must not need it. */
static uint32_t stereo_block(router_t *r, int *width)
{
    uint8_t src[2 * PAIRS];
    bool rendered = true;
    memset(s_scr, 0x5A, sizeof s_scr);
    const uint32_t feeds = router_process_stereo_src(r, s_in, BLK, s_bus2[0], s_bus2[1], s_ph2, NULL, s_scr, 0,
                                                     STREAM_FEEDS, PAIRS, src, &rendered);
    const int n = count_feeds(feeds);
    *width = WIDE + 2 * n;
    stereo_pack(n, src, rendered, NULL);
    return feeds;
}

/* The block as e60863d7 built it (stereo-cost): every pair through the scratch (router_process_stereo()). */
static uint32_t stereo_block_scratch(router_t *r, int *width)
{
    const uint32_t feeds = router_process_stereo(r, s_in, BLK, s_bus2[0], s_bus2[1], s_ph2, NULL, s_scr, 0,
                                                 STREAM_FEEDS, PAIRS);
    const int n = count_feeds(feeds);
    *width = WIDE + 2 * n;
    stereo_pack(n, NULL, true, NULL);
    return feeds;
}

/* route_wide() and feed_taps() on s31tdm (4-slot buses, then hub_tdm_feed()): the stream channels with pairs; *width as
 * stereo_block(). */
static uint32_t stereo_block_tdm(router_t *r, int *width)
{
    static int32_t tdm[2][BLK * ROUTER_TDM_SLOTS];
    static uint8_t order[WIDE];
    const int hi[2] = {router_slot_feed(r, 0, 2), router_slot_feed(r, 0, 3)};
    uint32_t on = 0;
    for (unsigned j = 0; j < 2; j++) {
        on |= router_feed_on(r, 2u + j) ? 1u << (2u + j) : 0u;
        on |= hi[j] >= 0 && router_feed_on(r, (unsigned)hi[j]) ? 1u << hi[j] : 0u;
    }
    uint8_t src[2 * PAIRS];
    bool rendered = true;
    memset(s_scr, 0x5A, sizeof s_scr);
    const uint32_t picked = router_process_stereo_src(r, s_in, BLK, tdm[0], tdm[1], s_ph2, NULL, s_scr, 0,
                                                      hub_feed_stereo_ask(on, hi), PAIRS, src, &rendered);
    hub_tdm_feed(tdm[0], tdm[1], s_bus2[0], s_bus2[1], BLK);
    const uint32_t chans = picked != 0 ? hub_feed_stereo_order(picked, hi, order) : 0u;
    const int n = count_feeds(chans);
    TEST_ASSERT_EQUAL_INT(count_feeds(picked), n);
    *width = WIDE + 2 * n;
    stereo_pack(n, src, rendered, order);
    return chans;
}

/* router.c's host hook (router_route.h, private to the router): render_pairs() side by side, as before stereo-cost. */
extern bool router_test_no_rows;

/* The block as main 729a9b5b built it: render_pairs() side by side straight after channel 16, then the 16 packed. */
static uint32_t stereo_block_before(router_t *r, int32_t *bus0, int32_t *bus1, int32_t *ph, int32_t *blk, int *width)
{
    router_test_no_rows = true;
    const uint32_t feeds = router_process_stereo(r, s_in, BLK, bus0, bus1, ph, NULL, blk, WIDE, STREAM_FEEDS, PAIRS);
    router_test_no_rows = false;
    *width = WIDE + 2 * count_feeds(feeds);
    hub_feed_pack_wide_s32_at(bus0, bus1, ph, HUB_FEED_PHONE_ALL, blk, (uint32_t)*width, BLK);
    return feeds;
}

/* dac5122 (line_fill_block(), right after the router, before feed_taps() packs the block): the line out's pair taken
 * where route_wide() left it (the input's l, l + 1, or the scratch) = the pair in the packed block, for every stream
 * with a pair (feeds: stream-channel bits; width: the packed block s_st's). */
static void check_line_out(uint32_t feeds, int width)
{
    static int32_t ta[BLK * HUB_TDM_SLOTS], tb[BLK * HUB_TDM_SLOTS];
    const int n = count_feeds(feeds);
    for (unsigned stream = 1; stream <= HUB_LINE_STREAMS; stream++) {
        const int left = left_of(feeds, stream - 1u);
        if (left < 0) {
            continue;
        }
        const unsigned j = ((unsigned)left - WIDE) / 2u;
        hub_line_src_t a = {s_bus2[0], s_bus2[1], s_ph2, HUB_FEED_PHONE_ALL, NULL, 0, -1};
        if (s_last_rows) {
            TEST_ASSERT_EQUAL_UINT8(s_last_src[2 * j] + 1u, s_last_src[2 * j + 1]); /* a stereo pair: l, l + 1 */
            a.stereo = s_in, a.stereo_ch = CH, a.stereo_left = s_last_src[2 * j];
        } else {
            a.stereo = s_scr, a.stereo_ch = 2u * (uint32_t)n, a.stereo_left = 2 * s_last_order[j];
        }
        const hub_line_src_t b = {s_bus2[0], s_bus2[1], s_ph2, HUB_FEED_PHONE_ALL, s_st, (uint32_t)width, left};
        memset(ta, 0x66, sizeof ta);
        memset(tb, 0x66, sizeof tb);
        TEST_ASSERT_TRUE(hub_line_fill(&a, stream, ta, BLK));
        TEST_ASSERT_TRUE(hub_line_fill(&b, stream, tb, BLK));
        TEST_ASSERT_EQUAL_MEMORY(tb, ta, sizeof ta);
    }
}

static void test_stereo_profiles_validate(void)
{
    static show_profile_t p;
    char err[160];
    static const int counts[] = {0, 1, 4, 8};
    for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        eight_pairs(&p, counts[c]);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&p, err, sizeof err), err);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_check_card(&p, CH, err, sizeof err), err);
    }
    static const uint8_t bad[][3] = {{1, 2, 1}, {0, 2, 1}, {1, 0, 1}, {0, 1, 0}}; /* ch, with, mix */
    for (size_t c = 0; c < sizeof bad / sizeof bad[0]; c++) {
        eight_pairs(&p, 0);
        for (int v = 0; v < 8; v++) { /* left: broadcast 4 on USB 7+8 and the bad phone stream */
            if (v < 3) {
                p.bcast[v].enabled = false;
            } else if (v > 4) {
                p.phone[v - 4].enabled = false;
            }
        }
        p.phone[0].usb_channel = bad[c][0];
        p.phone[0].mix_with = bad[c][1];
        p.phone[0].mix = bad[c][2] != 0;
        p.phone[0].stereo = true;
        TEST_ASSERT_FALSE(show_profile_validate(&p, err, sizeof err));
        router_map_t m;
        TEST_ASSERT_FALSE(router_map_from_profile(&p, CH, &m));
        TEST_ASSERT_FALSE(m.phone_on[0]);
    }
}

static void test_pack_at_width_16_is_pack_wide(void)
{
    static int32_t a[BLK * WIDE], b[BLK * WMAX];
    for (int i = 0; i < BLK * 2; i++) {
        s_bus[0][i] = (int32_t)rnd();
        s_bus[1][i] = (int32_t)rnd();
    }
    for (int i = 0; i < BLK * HUB_FEED_PHONE_ALL; i++) {
        s_ph[i] = (int32_t)rnd();
    }
    for (uint32_t pw = 4; pw <= HUB_FEED_PHONE_ALL; pw += 8) {
        memset(a, 0x11, sizeof a);
        memset(b, 0x22, sizeof b);
        hub_feed_pack_wide_s32(s_bus[0], s_bus[1], s_ph, pw, a, BLK);
        hub_feed_pack_wide_s32_at(s_bus[0], s_bus[1], s_ph, pw, b, WIDE, BLK);
        TEST_ASSERT_EQUAL_MEMORY(a, b, sizeof a);
        memset(b, 0x22, sizeof b);
        hub_feed_pack_wide_s32_at(s_bus[0], s_bus[1], s_ph, pw, b, 24, BLK);
        for (int i = 0; i < BLK; i++) {
            TEST_ASSERT_EQUAL_MEMORY(&a[i * WIDE], &b[i * 24], WIDE * sizeof(int32_t));
            for (int c = WIDE; c < 24; c++) {
                TEST_ASSERT_EQUAL_HEX32(0x22222222u, (uint32_t)b[i * 24 + c]); /* the pairs' place: untouched */
            }
        }
    }
}

/* stereo-src: hub_feed_pack_wide_s32_src() = hub_feed_pack_wide_s32_at() + the input's channels src[c] after the 16. */
static void test_pack_src_is_pack_at_and_input(void)
{
    static int32_t a[BLK * WMAX], b[BLK * WMAX];
    fill_in();
    for (int i = 0; i < BLK * 2; i++) {
        s_bus[0][i] = (int32_t)rnd();
        s_bus[1][i] = (int32_t)rnd();
    }
    for (int i = 0; i < BLK * HUB_FEED_PHONE_ALL; i++) {
        s_ph[i] = (int32_t)rnd();
    }
    uint8_t src[2 * PAIRS];
    for (uint32_t pw = 4; pw <= HUB_FEED_PHONE_ALL; pw += 8) {
        for (uint32_t n = 1; n <= PAIRS; n++) {
            const uint32_t w = WIDE + 2 * n;
            for (uint32_t c = 0; c < 2 * n; c++) {
                src[c] = (uint8_t)(rnd() % CH);
            }
            memset(a, 0x33, sizeof a);
            memset(b, 0x33, sizeof b);
            hub_feed_pack_wide_s32_at(s_bus[0], s_bus[1], s_ph, pw, a, w, BLK);
            for (uint32_t i = 0; i < BLK; i++) {
                for (uint32_t c = 0; c < 2 * n; c++) {
                    a[i * w + WIDE + c] = s_in[i * CH + src[c]];
                }
            }
            hub_feed_pack_wide_s32_src(s_bus[0], s_bus[1], s_ph, pw, s_in, CH, src, 2 * n, b, BLK);
            TEST_ASSERT_EQUAL_MEMORY(a, b, sizeof a); /* also nothing written past BLK frames */
        }
    }
}

static void test_pack_pairs_is_pack_at_and_pairs(void)
{
    static int32_t a[BLK * WMAX], b[BLK * WMAX], pr[BLK * 2 * PAIRS];
    for (int i = 0; i < BLK * 2; i++) {
        s_bus[0][i] = (int32_t)rnd();
        s_bus[1][i] = (int32_t)rnd();
    }
    for (int i = 0; i < BLK * HUB_FEED_PHONE_ALL; i++) {
        s_ph[i] = (int32_t)rnd();
    }
    for (int i = 0; i < BLK * 2 * PAIRS; i++) {
        pr[i] = (int32_t)rnd();
    }
    for (uint32_t pw = 4; pw <= HUB_FEED_PHONE_ALL; pw += 8) {
        for (uint32_t n = 1; n <= PAIRS; n++) {
            const uint32_t w = WIDE + 2 * n;
            memset(a, 0x33, sizeof a);
            memset(b, 0x33, sizeof b);
            hub_feed_pack_wide_s32_at(s_bus[0], s_bus[1], s_ph, pw, a, w, BLK);
            for (uint32_t i = 0; i < BLK; i++) {
                memcpy(&a[i * w + WIDE], &pr[i * 2 * n], 2 * n * sizeof(int32_t));
            }
            hub_feed_pack_wide_s32_pairs(s_bus[0], s_bus[1], s_ph, pw, pr, 2 * n, NULL, b, BLK);
            TEST_ASSERT_EQUAL_MEMORY(a, b, sizeof a); /* also nothing written past BLK frames */
        }
    }
}

/* stereo-cost: the block (and the buses, phone feeds, return value, width) of the layout before, byte for byte, for 0,
 * 1, 2, 4 and 8 stereo streams, through a profile change every 5 blocks (crossfades: render_pairs() renders the pairs
 * into the scratch then; stereo-src: packed straight from the input otherwise, and both ways ran). */
static void test_stereo_block_same_as_before(void)
{
    static const int counts[] = {0, 1, 2, 4, 8};
    const size_t nc = sizeof counts / sizeof counts[0];
    static show_profile_t p;
    static router_t a, b;
    static int32_t bus0[BLK * 2], bus1[BLK * 2], ph[BLK * HUB_FEED_PHONE_ALL], blk[BLK * WMAX];
    router_map_t m;
    init_wide(&a);
    init_wide(&b);
    int changes = 0;
    s_rows_blocks = s_rendered_blocks = 0;
    for (size_t c = 0; c < nc; c++) {
        for (size_t step = 0; step < 2; step++) { /* the count, then the next one: crossfades from one to the other */
            eight_pairs(&p, counts[(c + step) % nc]);
            if (step == 1) { /* a route change too (a stereo flag alone keeps the feed's mix: no crossfade) */
                p.phone[0].usb_channel = 10, p.phone[0].mix_with = 11;
                p.phone[1].usb_channel = 8, p.phone[1].mix_with = 9;
            }
            TEST_ASSERT_TRUE(router_map_from_profile(&p, CH, &m));
            if (changes == 0) {
                TEST_ASSERT_TRUE(router_set_map(&a, &m));
                TEST_ASSERT_TRUE(router_set_map(&b, &m));
            } else { /* as on air: taken at the next block's start, crossfaded (router_set_map() never fades) */
                TEST_ASSERT_TRUE(router_publish_map(&a, &m));
                TEST_ASSERT_TRUE(router_publish_map(&b, &m));
            }
            changes++;
            for (int k = 0; k < 5; k++) {
                fill_in();
                int wa, wb;
                memset(blk, 0x44, sizeof blk);
                memset(s_st, 0x44, sizeof s_st);
                const uint32_t fa = stereo_block_before(&a, bus0, bus1, ph, blk, &wa);
                const uint32_t fb = stereo_block(&b, &wb);
                TEST_ASSERT_EQUAL_HEX32(fa, fb);
                TEST_ASSERT_EQUAL_INT(wa, wb);
                TEST_ASSERT_EQUAL_MEMORY(bus0, s_bus2[0], sizeof bus0);
                TEST_ASSERT_EQUAL_MEMORY(bus1, s_bus2[1], sizeof bus1);
                TEST_ASSERT_EQUAL_MEMORY(ph, s_ph2, sizeof ph);
                TEST_ASSERT_EQUAL_MEMORY(blk, s_st, (size_t)BLK * (size_t)wa * sizeof(int32_t));
                check_line_out(fb, wb);
            }
        }
    }
    TEST_ASSERT_EQUAL_INT(10, changes);
    TEST_ASSERT_TRUE(s_rows_blocks > 0);    /* plain pairs: from the input */
    TEST_ASSERT_TRUE(s_rendered_blocks > 0); /* crossfades: from the scratch */
}

static void test_stereo_ask_and_order(void)
{
    const int hi[2] = {16, 17}, none[2] = {-1, -1};
    const uint32_t all = 0xFFFFu;
    TEST_ASSERT_EQUAL_HEX32(all, hub_feed_stereo_ask(0xFFFFu, none));                 /* stereo buses: feed = channel */
    TEST_ASSERT_EQUAL_HEX32(all, hub_feed_stereo_ask(0x0000Fu, hi));                  /* slots 2-3 off: feeds 2, 3 */
    TEST_ASSERT_EQUAL_HEX32((all & ~0xCu) | 0x30000u, hub_feed_stereo_ask(0x30003u, hi)); /* board A alone */
    TEST_ASSERT_EQUAL_HEX32(all & ~0xCu, hub_feed_stereo_ask(0x3000Fu, hi));          /* both play: a sum, no pair */
    TEST_ASSERT_EQUAL_HEX32((all & ~0x4u) | 0x10000u, hub_feed_stereo_ask(0x1000Bu, hi)); /* A2 alone, B1 alone */
    uint8_t order[WIDE];
    /* feeds 4 (phone 1), 16 (A2), 17 (A3): channels 2, 3, 4; the router rendered them as 4, 16, 17 */
    TEST_ASSERT_EQUAL_HEX32(0x1Cu, hub_feed_stereo_order(0x30010u, hi, order));
    TEST_ASSERT_EQUAL_UINT8(1, order[0]);
    TEST_ASSERT_EQUAL_UINT8(2, order[1]);
    TEST_ASSERT_EQUAL_UINT8(0, order[2]);
    TEST_ASSERT_EQUAL_HEX32(0x8013u, hub_feed_stereo_order(0x8013u, none, order)); /* in order on stereo buses */
    for (unsigned j = 0; j < 4; j++) {
        TEST_ASSERT_EQUAL_UINT8(j, order[j]);
    }
}

/* bench m1r8 (2026-10-31): on s31tdm the broadcasts on board A slots 2-3 are feeds 16-17 and stream channels 2-3;
 * their pairs were never asked for. Board B absent: A2, A3 and a phone stream stereo -> channels 2, 3, 4 with their
 * USB pairs in channel order, each channel the mono mix (rule 3); with board B slot 0 playing too, channel 2 is a sum
 * and has no pair. */
static void test_stereo_block_tdm_slots_2_3(void)
{
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, 48000, CH);
    cfg.in_fmt = ROUTER_FMT_S32;
    cfg.out_fmt = ROUTER_FMT_S32;
    cfg.phone_feeds = HUB_FEED_PHONE_ALL;
    cfg.xfade_ms = ROUTER_XFADE_MS_DEFAULT;
    cfg.bus_slots = ROUTER_TDM_SLOTS;
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    for (int b_on = 0; b_on < 2; b_on++) {
        router_map_t m;
        router_default_map(&m, CH);
        for (int b = 0; b < ROUTER_BUSES; b++) {
            for (int s = 0; s < ROUTER_SIDES; s++) {
                m.src[b][s] = ROUTER_SILENCE;
                m.mix[b][s] = false;
                m.stereo[b][s] = false;
            }
        }
        m.src[0][0] = 0; /* A0, A1: USB 1, 2 */
        m.src[0][1] = 1;
        if (b_on) {
            m.src[1][0] = 10; /* B0: USB 11, on the stream channel A2 shares */
        }
        for (int j = 0; j < ROUTER_HI_SLOTS; j++) { /* A2 = USB 3+4, A3 = USB 5+6, stereo */
            m.hi_on[0][j] = true;
            m.hi_src[0][j] = (int8_t)(2 + 2 * j);
            m.hi_mix[0][j] = true;
            m.hi_src2[0][j] = (int8_t)(3 + 2 * j);
            m.hi_stereo[0][j] = true;
        }
        for (int i = 0; i < HUB_FEED_PHONE_ALL; i++) {
            m.phone_on[i] = false;
        }
        m.phone_on[0] = true; /* phone 1 (stream 5): USB 7+8 stereo */
        m.phone_src[0] = 6;
        m.phone_mix[0] = true;
        m.phone_src2[0] = 7;
        m.phone_stereo[0] = true;
        m.phone_on[1] = true; /* phone 2: USB 9 mono */
        m.phone_src[1] = 8;
        m.phone_mix[1] = false;
        m.phone_stereo[1] = false;
        TEST_ASSERT_TRUE(router_set_map(&r, &m));
        for (int blk = 0; blk < 3; blk++) {
            fill_in();
            int w;
            const uint32_t chans = stereo_block_tdm(&r, &w);
            TEST_ASSERT_EQUAL_HEX32(b_on ? 0x18u : 0x1Cu, chans);
            check_line_out(chans, w);
            for (int i = 0; i < BLK; i++) {
                const int32_t *o = &s_st[i * w], *x = &s_in[i * CH];
                int j = 0;
                for (unsigned ch = 0; ch < WIDE; ch++) {
                    const int l = left_of(chans, ch);
                    if (l < 0) {
                        continue;
                    }
                    TEST_ASSERT_EQUAL_INT(WIDE + 2 * j, l);
                    const int src = ch == 4 ? 6 : 2 + 2 * ((int)ch - 2); /* ch 2: USB 3+4, 3: 5+6, 4: 7+8 */
                    TEST_ASSERT_EQUAL_INT32(x[src], o[l]);
                    TEST_ASSERT_EQUAL_INT32(x[src + 1], o[l + 1]);
                    TEST_ASSERT_EQUAL_INT32(router_mono_s32(o[l], o[l + 1]), o[ch]); /* the channel: its mono mix */
                    j++;
                }
                if (b_on) { /* channel 2 = B0 + A2 (hub_tdm_feed()), no pair */
                    TEST_ASSERT_EQUAL_INT32(hub_tdm_add_sat(x[10], router_mono_s32(x[2], x[3])), o[2]);
                }
            }
        }
    }
}

/* The block for 0, 1, 4 and 8 stereo phone streams against the wide stream tap's block of the same profile. */
static void test_stereo_block_from_profiles(void)
{
    static const int counts[] = {0, 1, 4, 8};
    static show_profile_t p;
    static router_t a, b;
    for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        const int n = counts[c];
        eight_pairs(&p, n);
        router_map_t m;
        TEST_ASSERT_TRUE(router_map_from_profile(&p, CH, &m));
        init_wide(&a);
        init_wide(&b);
        TEST_ASSERT_TRUE(router_set_map(&a, &m));
        TEST_ASSERT_TRUE(router_set_map(&b, &m));
        for (int blk = 0; blk < 6; blk++) {
            fill_in();
            /* the wide stream tap: router_process_feeds() + hub_feed_pack_wide_s32(), as before this branch */
            router_process_feeds(&a, s_in, BLK, s_bus[0], s_bus[1], s_ph);
            hub_feed_pack_wide_s32(s_bus[0], s_bus[1], s_ph, HUB_FEED_PHONE_ALL, s_wide, BLK);
            int w;
            const uint32_t feeds = stereo_block(&b, &w);
            TEST_ASSERT_EQUAL_MEMORY(s_bus[0], s_bus2[0], sizeof s_bus[0]); /* the S31 buses, the speaker */
            TEST_ASSERT_EQUAL_MEMORY(s_bus[1], s_bus2[1], sizeof s_bus[1]);
            TEST_ASSERT_EQUAL_INT(WIDE + 2 * n, w);
            TEST_ASSERT_EQUAL_HEX32(stereo_feeds(n), feeds);
            if (n == 0) {
                TEST_ASSERT_EQUAL_MEMORY(s_wide, s_st, sizeof s_wide); /* byte-identical tap output */
                continue;
            }
            for (int i = 0; i < BLK; i++) {
                const int32_t *o = &s_st[i * w], *x = &s_in[i * CH];
                TEST_ASSERT_EQUAL_MEMORY(&s_wide[i * WIDE], o, WIDE * sizeof(int32_t));
                int j = 0;
                for (int v = 0; v < 8; v++) { /* hub stream v + 1 = feed v = channel v */
                    const int l = left_of(feeds, (unsigned)v);
                    TEST_ASSERT_EQUAL_INT32(router_mono_s32(x[2 * v], x[2 * v + 1]), o[v]); /* mono: rule 3 */
                    TEST_ASSERT_EQUAL_INT(is_stereo(v, n) ? WIDE + 2 * j : -1, l);
                    if (l < 0) {
                        continue;
                    }
                    TEST_ASSERT_EQUAL_INT32(x[2 * v], o[l]);         /* chan[s-1]: left */
                    TEST_ASSERT_EQUAL_INT32(x[2 * v + 1], o[l + 1]); /* chan_r[s-1]: right */
                    TEST_ASSERT_EQUAL_INT32(router_mono_s32(o[l], o[l + 1]), o[v]); /* the fallback's channel */
                    j++;
                }
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Host micro-benchmark (printed only)                                        */
/* ------------------------------------------------------------------------- */

static double now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e6 / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
#endif
}

typedef enum { RUN_WIDE, RUN_STEREO, RUN_SCRATCH, RUN_BEFORE, RUN_PAIRS } run_t;

/* us per block, best of 5 x 2000: the router and the packing of the block a phone tap gets (input not refilled). */
static double measure(int n, run_t run)
{
    static show_profile_t p;
    static router_t r;
    static int32_t pairs[BLK * 2 * ROUTER_FEEDS_ALL];
    eight_pairs(&p, n);
    router_map_t m;
    TEST_ASSERT_TRUE(router_map_from_profile(&p, CH, &m));
    init_wide(&r);
    TEST_ASSERT_TRUE(router_set_map(&r, &m));
    fill_in();
    double best = 1e30;
    for (int k = 0; k < 5; k++) {
        const double t0 = now_us();
        for (int blk = 0; blk < 2000; blk++) {
            int w;
            switch (run) {
            case RUN_WIDE:
                router_process_feeds(&r, s_in, BLK, s_bus[0], s_bus[1], s_ph);
                hub_feed_pack_wide_s32(s_bus[0], s_bus[1], s_ph, HUB_FEED_PHONE_ALL, s_wide, BLK);
                break;
            case RUN_STEREO:
                (void)stereo_block(&r, &w);
                break;
            case RUN_SCRATCH:
                (void)stereo_block_scratch(&r, &w);
                break;
            case RUN_BEFORE:
                (void)stereo_block_before(&r, s_bus2[0], s_bus2[1], s_ph2, s_st, &w);
                break;
            case RUN_PAIRS: /* phase S1's pair tap next to the wide stream tap */
                router_process_pairs(&r, s_in, BLK, s_bus[0], s_bus[1], s_ph, pairs);
                hub_feed_pack_wide_s32(s_bus[0], s_bus[1], s_ph, HUB_FEED_PHONE_ALL, s_wide, BLK);
                break;
            }
        }
        const double us = (now_us() - t0) / 2000.0;
        best = us < best ? us : best;
    }
    return best;
}

/*
 * stereo-cost: the 64-byte cache lines of the stereo stream tap's PSRAM buffers (the block, and now the pair scratch
 * after it) that each pass of the code over the frames touches, summed over the passes of one block (on the kit, with
 * the encoders evicting the shared L2 cache, a line can need a PSRAM fill again in every pass). Before: render_pairs()
 * one pass per side over the block's frames (16 + 2n words apart: a line a sample), then hub_feed_pack_wide_s32_at()
 * one pass over the frames. Now: render_pairs_rows() one pass over the compact scratch (2n words a frame), then
 * hub_feed_pack_wide_s32_pairs() one pass over the block that reads the scratch along. A model of the access order, not
 * a measurement.
 * stereo-src (2026-10-31, bench m1r8E: the scratch layout cost more than the one before at 8 pairs, pack +356 us,
 * router -107 us): the per-pass sum misses that every line touched first in a block is a PSRAM fill (and later a write
 * back), the scratch's lines too. So also the first touches (fills: the distinct lines of the block, passes not reset),
 * and the third layout: hub_feed_pack_wide_s32_src() one pass over the block, the pairs read from the input (internal
 * RAM, no PSRAM line), no scratch.
 */
#define LINE      64u
#define MAX_LINES ((4u * BLK * (WMAX + 2u * PAIRS)) / LINE + 2u)

typedef struct {
    uint8_t seen[MAX_LINES];
    uint32_t lines;
    bool fills; /* true: count first touches over the whole block (pass() does not forget) */
} lines_t;

static void pass(lines_t *l)
{
    if (!l->fills) {
        memset(l->seen, 0, sizeof l->seen);
    }
}

static void start(lines_t *l, bool fills)
{
    memset(l->seen, 0, sizeof l->seen);
    l->lines = 0;
    l->fills = fills;
}

static void touch(lines_t *l, size_t addr)
{
    const size_t k = addr / LINE;
    TEST_ASSERT_TRUE(k < MAX_LINES);
    if (!l->seen[k]) {
        l->seen[k] = 1;
        l->lines++;
    }
}

static uint32_t lines_before(unsigned n, bool fills)
{
    static lines_t l;
    start(&l, fills);
    const size_t w = WIDE + 2u * n; /* the block at 0: line-aligned, as heap_caps_calloc() returns PSRAM */
    for (unsigned j = 0; j < n; j++) {
        for (unsigned s = 0; s < 2; s++) {
            pass(&l);
            for (size_t i = 0; i < BLK; i++) {
                touch(&l, 4u * (i * w + WIDE + 2u * j + s));
            }
        }
    }
    pass(&l);
    for (size_t i = 0; i < BLK; i++) {
        for (size_t c = 0; c < WIDE; c++) {
            touch(&l, 4u * (i * w + c));
        }
    }
    return l.lines;
}

static uint32_t lines_scratch(unsigned n, bool fills)
{
    if (n == 0) {
        return lines_before(0, fills);
    }
    static lines_t l;
    start(&l, fills);
    const size_t w = WIDE + 2u * n, scr = 4u * BLK * WMAX, pw = 2u * n;
    pass(&l);
    for (size_t i = 0; i < BLK; i++) {
        for (size_t c = 0; c < pw; c++) {
            touch(&l, scr + 4u * (i * pw + c));
        }
    }
    pass(&l);
    for (size_t i = 0; i < BLK; i++) {
        for (size_t c = 0; c < WIDE; c++) {
            touch(&l, 4u * (i * w + c));
        }
        for (size_t c = 0; c < pw; c++) {
            touch(&l, scr + 4u * (i * pw + c));
            touch(&l, 4u * (i * w + WIDE + c));
        }
    }
    return l.lines;
}

static uint32_t lines_src(unsigned n, bool fills)
{
    static lines_t l;
    start(&l, fills);
    const size_t w = WIDE + 2u * n;
    pass(&l);
    for (size_t i = 0; i < BLK; i++) {
        for (size_t c = 0; c < w; c++) {
            touch(&l, 4u * (i * w + c));
        }
    }
    return l.lines;
}

static void test_stereo_block_cost_printed(void)
{
    const double base = measure(0, RUN_WIDE);
    printf("\n  stereo stream tap on this host (us per 5 ms block: router + the phone taps' block, best of 5 x 2000;\n"
           "  PSRAM cache lines a block by the model above: summed over the passes / first touches = fills;\n"
           "  now = stereo-src, scratch = e60863d7, before = 729a9b5b):\n");
    printf("    %-36s %7.2f us\n", "wide stream tap, 8 mono versions", base);
    static const int counts[] = {0, 1, 2, 4, 8};
    for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        const unsigned n = (unsigned)counts[c];
        const double before = measure((int)n, RUN_BEFORE);
        const double scr = measure((int)n, RUN_SCRATCH);
        const double t = measure((int)n, RUN_STEREO);
        char what[48];
        snprintf(what, sizeof what, "stereo stream tap, %u pair%s", n, n == 1 ? "" : "s");
        printf("    %-28s %6.2f us (scratch %6.2f, before %6.2f) | lines %4u/%4u (scratch %4u/%4u, before %4u/%4u)\n",
               what, t, scr, before, (unsigned)lines_src(n, false), (unsigned)lines_src(n, true),
               (unsigned)lines_scratch(n, false), (unsigned)lines_scratch(n, true), (unsigned)lines_before(n, false),
               (unsigned)lines_before(n, true));
        TEST_ASSERT_TRUE(lines_src(n, false) <= lines_scratch(n, false));
        TEST_ASSERT_TRUE(lines_src(n, false) <= lines_before(n, false));
        TEST_ASSERT_TRUE(lines_src(n, true) <= lines_scratch(n, true));
        TEST_ASSERT_TRUE(lines_src(n, true) <= lines_before(n, true));
    }
    const double tp = measure(4, RUN_PAIRS);
    printf("    %-52s %7.2f us  (x%.2f, +%d samples)\n", "S1 pair tap (32 channels), 4 stereo streams", tp, tp / base,
           2 * ROUTER_FEEDS_ALL * BLK);
    TEST_ASSERT_TRUE(base < 5000.0 && tp < 5000.0); /* sanity only: timing on a shared PC is no test */
}

void run_hub_stereo_tap_tests(void);

void run_hub_stereo_tap_tests(void)
{
    RUN_TEST(test_stereo_profiles_validate);
    RUN_TEST(test_pack_at_width_16_is_pack_wide);
    RUN_TEST(test_stereo_block_from_profiles);
    RUN_TEST(test_pack_pairs_is_pack_at_and_pairs);
    RUN_TEST(test_pack_src_is_pack_at_and_input);
    RUN_TEST(test_stereo_block_same_as_before);
    RUN_TEST(test_stereo_ask_and_order);
    RUN_TEST(test_stereo_block_tdm_slots_2_3);
    RUN_TEST(test_stereo_block_cost_printed);
}
