/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Laptop-encoded streams (ADR-0023, docs/multicast.md "Laptop-encoded streams"): the source rule (the hub encodes
 * first: streams 1..K), the plan between films, the health of each stream, the overload hand-off, the capacity, the
 * STATUS answer, placing laptop frames on the hub's clock and the frames held per stream.
 */
#include "mcast_laptop.h"
#include "unity.h"

#include <string.h>

#define ALL8 0xFFu
#define T0   100000u /* ms */

static void hello(mcast_laptop_t *l, uint32_t streams, bool standby, uint32_t now)
{
    np_laptop_msg_t m = {.type = NP_LAPTOP_HELLO, .epoch = 7, .streams = streams, .lookahead = 312,
                         .flags = standby ? NP_LAPTOP_FLAG_STANDBY : 0};
    strcpy(m.name, "test laptop");
    mcast_laptop_heard(l, &m, now);
}

/* One 20 ms frame of every stream in mask from the laptop at now (all usable, on time). */
static void frames(mcast_laptop_t *l, uint8_t mask, uint32_t now)
{
    np_laptop_msg_t a = {.type = NP_LAPTOP_AUDIO, .epoch = 7, .lookahead = 312};
    mcast_laptop_heard(l, &a, now);
    for (int i = 0; i < MCAST_LAPTOP_STREAMS; i++) {
        if (mask & (1u << i)) {
            mcast_laptop_frame(l, i, true, false, false, now);
        }
    }
}

static uint8_t sources(const mcast_laptop_t *l, uint8_t src)
{
    uint8_t bits = 0;
    for (int i = 0; i < MCAST_LAPTOP_STREAMS; i++) {
        if (l->s[i].source == src) {
            bits |= (uint8_t)(1u << i);
        }
    }
    return bits;
}

/* ---------------- the source rule ---------------- */

static void test_rule_hub_encodes_first(void)
{
    TEST_ASSERT_EQUAL_HEX8(0xF0, mcast_laptop_rule(ALL8, 4, true)); /* K 4: streams 5..8 from the laptop */
    TEST_ASSERT_EQUAL_HEX8(0x00, mcast_laptop_rule(ALL8, 8, true)); /* K 8: the hub encodes all eight */
    TEST_ASSERT_EQUAL_HEX8(0x00, mcast_laptop_rule(ALL8, 4, false)); /* input off: as today */
    TEST_ASSERT_EQUAL_HEX8(0x00, mcast_laptop_rule(0x0F, 4, true)); /* four streams: never the laptop */
    /* broadcast 2 and phone stream 3 (stream 7) not sent: the first four sent are 1, 3, 4, 5 */
    TEST_ASSERT_EQUAL_HEX8(0xA0, mcast_laptop_rule(0xBD, 4, true));
    /* two broadcasts and four phone-only streams, K 4: broadcasts first, then phone streams 5, 6 */
    TEST_ASSERT_EQUAL_HEX8(0xC0, mcast_laptop_rule(0xF3, 4, true));
    TEST_ASSERT_EQUAL_HEX8(0x00, mcast_laptop_rule(ALL8, 0, true)); /* K 0 = all */
}

static void test_plan_k4_and_k8_laptop_on_off(void)
{
    mcast_laptop_t l;
    mcast_laptop_init(&l, true, true, 4, 200);
    TEST_ASSERT_EQUAL_HEX8(ALL8, mcast_laptop_plan(&l, ALL8, true, 4, T0));
    TEST_ASSERT_EQUAL_HEX8(0x0F, sources(&l, NP_LAPTOP_SRC_HUB));
    TEST_ASSERT_EQUAL_HEX8(0xF0, sources(&l, NP_LAPTOP_SRC_NONE)); /* nothing from the laptop yet: quiet */
    for (int i = 4; i < 8; i++) {
        TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, l.s[i].health);
    }
    hello(&l, 0xF0, false, T0);
    frames(&l, 0xF0, T0 + 20);
    mcast_laptop_tick(&l, T0 + 20);
    TEST_ASSERT_EQUAL_HEX8(0xF0, sources(&l, NP_LAPTOP_SRC_LAPTOP));

    /* K 8 (between films): every stream back to the hub */
    TEST_ASSERT_EQUAL_HEX8(0xF0, mcast_laptop_plan(&l, ALL8, true, 8, T0 + 40));
    TEST_ASSERT_EQUAL_HEX8(ALL8, sources(&l, NP_LAPTOP_SRC_HUB));
    /* input off: the hub encodes everything, the status says off */
    mcast_laptop_plan(&l, ALL8, false, 4, T0 + 60);
    TEST_ASSERT_EQUAL_HEX8(ALL8, sources(&l, NP_LAPTOP_SRC_HUB));
    np_laptop_msg_t st;
    mcast_laptop_status(&l, NP_LAPTOP_CODE_OK, 7, 32000, &st);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_CODE_OFF, st.code);
    TEST_ASSERT_EQUAL_HEX32(0, st.want);
    TEST_ASSERT_EQUAL_HEX32(0, st.standby);
}

/* A sequence of films: sources move only when a plan is made (between films), and only the streams concerned. */
static void test_plan_films_move_streams_between_films_only(void)
{
    mcast_laptop_t l;
    mcast_laptop_init(&l, true, true, 4, 200);
    mcast_laptop_plan(&l, 0x3F, true, 4, T0); /* film 1: broadcasts 1..4, phone streams 5, 6 */
    hello(&l, 0x30, false, T0);
    uint32_t t = T0;
    for (int f = 0; f < 50; f++) { /* film 1 plays for a second */
        t += 20;
        frames(&l, 0x30, t);
        /* the first frames turn streams 5, 6 from quiet to the laptop; after that nothing moves */
        TEST_ASSERT_EQUAL_HEX8(f == 0 ? 0x30 : 0, mcast_laptop_tick(&l, t));
    }
    TEST_ASSERT_EQUAL_HEX8(0x0F, sources(&l, NP_LAPTOP_SRC_HUB));
    TEST_ASSERT_EQUAL_HEX8(0x30, sources(&l, NP_LAPTOP_SRC_LAPTOP));

    /* between films: film 2 has no version on broadcast 2. Streams 1, 3, 4, 5 are now the first four: stream 5 moves
     * to the hub, stream 6 stays the laptop's. */
    TEST_ASSERT_EQUAL_HEX8(0x12, mcast_laptop_plan(&l, 0x3D, true, 4, t));
    TEST_ASSERT_EQUAL_HEX8(0x1D, sources(&l, NP_LAPTOP_SRC_HUB));
    TEST_ASSERT_EQUAL_HEX8(0x20, sources(&l, NP_LAPTOP_SRC_LAPTOP));

    /* the same plan again (another key changed): nothing moves */
    TEST_ASSERT_EQUAL_HEX8(0, mcast_laptop_plan(&l, 0x3D, true, 4, t));

    /* film 3: broadcast 2 back, phone stream 6 dropped, phone streams 7, 8 added */
    TEST_ASSERT_EQUAL_HEX8(0xF2, mcast_laptop_plan(&l, 0xDF, true, 4, t + 20));
    TEST_ASSERT_EQUAL_HEX8(0x0F, sources(&l, NP_LAPTOP_SRC_HUB));
    TEST_ASSERT_EQUAL_HEX8(0xD0, sources(&l, NP_LAPTOP_SRC_NONE)); /* 5 waits for the laptop again, 7, 8 new */
    TEST_ASSERT_EQUAL_HEX8(0x20, sources(&l, NP_LAPTOP_SRC_OFF));
}

/* Mid-film, a stream moves only because something failed: the laptop stops -> its streams go quiet, never silently,
 * the hub's streams are untouched; it comes back -> they play again from it. */
static void test_laptop_stops_mid_film(void)
{
    mcast_laptop_t l;
    mcast_laptop_init(&l, true, true, 4, 200);
    mcast_laptop_plan(&l, ALL8, true, 4, T0);
    hello(&l, 0xF0, false, T0);
    uint32_t t = T0;
    for (int f = 0; f < 10; f++) {
        t += 20;
        frames(&l, 0xF0, t);
    }
    mcast_laptop_tick(&l, t);
    TEST_ASSERT_EQUAL_HEX8(0xF0, sources(&l, NP_LAPTOP_SRC_LAPTOP));
    const uint32_t last = t;
    /* cable out: nothing for 200 ms is still within the timeout */
    TEST_ASSERT_EQUAL_HEX8(0, mcast_laptop_tick(&l, last + 200));
    TEST_ASSERT_EQUAL_HEX8(0xF0, mcast_laptop_tick(&l, last + 201));
    TEST_ASSERT_EQUAL_HEX8(0xF0, sources(&l, NP_LAPTOP_SRC_NONE));
    TEST_ASSERT_EQUAL_HEX8(0x0F, sources(&l, NP_LAPTOP_SRC_HUB));
    for (int i = 4; i < 8; i++) {
        TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_MISSING, l.s[i].health);
    }
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, l.s[i].health);
    }
    np_laptop_msg_t st;
    mcast_laptop_status(&l, NP_LAPTOP_CODE_OK, 7, 32000, &st);
    TEST_ASSERT_EQUAL_HEX32(0xF0, st.want); /* still wanted: the laptop should send them */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_NONE, st.source[4]);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_MISSING, st.health[4]);
    /* after 3 s without a message the laptop is gone */
    mcast_laptop_tick(&l, last + NP_LAPTOP_GONE_MS + 1);
    TEST_ASSERT_FALSE(l.present);
    /* cable back: the streams play from the laptop again at once */
    hello(&l, 0xF0, false, last + 5000);
    frames(&l, 0xF0, last + 5020);
    TEST_ASSERT_EQUAL_HEX8(0xF0, mcast_laptop_tick(&l, last + 5020));
    TEST_ASSERT_EQUAL_HEX8(0xF0, sources(&l, NP_LAPTOP_SRC_LAPTOP));
    /* BYE: quiet at once, waiting (not missing) */
    np_laptop_msg_t bye = {.type = NP_LAPTOP_BYE, .epoch = 7};
    mcast_laptop_heard(&l, &bye, last + 5030);
    mcast_laptop_tick(&l, last + 5030);
    TEST_ASSERT_EQUAL_HEX8(0xF0, sources(&l, NP_LAPTOP_SRC_NONE));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, l.s[5].health);
}

static void test_health_late_and_unmapped(void)
{
    mcast_laptop_t l;
    mcast_laptop_init(&l, true, false, 4, 200);
    mcast_laptop_plan(&l, 0x1F, true, 4, T0);
    hello(&l, 0x10, false, T0);
    mcast_laptop_frame(&l, 4, true, true, false, T0 + 20); /* sent, but late */
    mcast_laptop_tick(&l, T0 + 20);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, l.s[4].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_LATE, l.s[4].health);
    mcast_laptop_frame(&l, 4, true, false, false, T0 + 1030);
    mcast_laptop_tick(&l, T0 + 1030);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, l.s[4].health); /* a second without a late one */
    TEST_ASSERT_EQUAL_UINT32(2, l.s[4].packets);
    TEST_ASSERT_EQUAL_UINT32(1, l.s[4].late);
    /* frames the hub cannot place: dropped, quiet, unmapped */
    for (uint32_t t = T0 + 1050; t < T0 + 1400; t += 20) {
        mcast_laptop_frame(&l, 4, false, false, true, t);
    }
    mcast_laptop_tick(&l, T0 + 1400);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_NONE, l.s[4].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_UNMAPPED, l.s[4].health);
    TEST_ASSERT_TRUE(l.s[4].dropped > 0);
}

/* Overload: the hub hands its highest stream to the laptop only when the laptop sends it in standby; else an alarm.
 * The handed stream comes back to the hub when the laptop fails, and at the next plan. */
static void test_overload_handoff_and_alarm(void)
{
    mcast_laptop_t l;
    mcast_laptop_init(&l, true, true, 4, 200);
    mcast_laptop_plan(&l, ALL8, true, 4, T0);
    hello(&l, ALL8, true, T0); /* streams 5..8 and standby for 1..4 */
    uint32_t t = T0;
    int handed = -1;
    for (uint32_t c = 0; c < MCAST_LAPTOP_OVER_WINDOW; c++) {
        t += 20;
        frames(&l, ALL8, t);
        int h = mcast_laptop_cycle(&l, c < MCAST_LAPTOP_OVER_TRIP, t);
        if (h >= 0) {
            handed = h;
        }
    }
    TEST_ASSERT_EQUAL_INT(3, handed); /* stream 4: the highest of the hub's */
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_HANDED, l.s[3].role);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, l.s[3].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OVERLOAD, l.s[3].health);
    TEST_ASSERT_FALSE(l.alarm);
    TEST_ASSERT_EQUAL_UINT32(1, l.handoffs);
    np_laptop_msg_t st;
    mcast_laptop_status(&l, NP_LAPTOP_CODE_OK, 7, 32000, &st);
    TEST_ASSERT_EQUAL_HEX32(0xF8, st.want);
    TEST_ASSERT_EQUAL_HEX32(0x07, st.standby);
    /* a calm window: nothing more moves */
    for (uint32_t c = 0; c < MCAST_LAPTOP_OVER_WINDOW; c++) {
        t += 20;
        frames(&l, ALL8, t);
        TEST_ASSERT_EQUAL_INT(-1, mcast_laptop_cycle(&l, false, t));
    }
    /* the laptop stops sending stream 4: it comes back to the hub after the timeout (failure) */
    for (int f = 0; f < 15; f++) {
        t += 20;
        frames(&l, 0xF7, t);
    }
    TEST_ASSERT_EQUAL_HEX8(0x08, mcast_laptop_tick(&l, t));
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_HUB, l.s[3].role);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, l.s[3].source);

    /* without the laptop's standby: an alarm, nothing handed */
    mcast_laptop_t a;
    mcast_laptop_init(&a, true, true, 4, 200);
    mcast_laptop_plan(&a, ALL8, true, 4, T0);
    hello(&a, 0xF0, false, T0);
    t = T0;
    for (uint32_t c = 0; c < MCAST_LAPTOP_OVER_WINDOW; c++) {
        t += 20;
        frames(&a, 0xF0, t);
        TEST_ASSERT_EQUAL_INT(-1, mcast_laptop_cycle(&a, true, t));
    }
    TEST_ASSERT_TRUE(a.alarm);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OVERLOAD, a.s[0].health);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, a.s[0].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, a.s[4].source); /* the laptop's own streams are fine */

    /* the hub does not take hand-offs (Kconfig): an alarm even with the laptop's standby */
    mcast_laptop_t n;
    mcast_laptop_init(&n, true, false, 4, 200);
    mcast_laptop_plan(&n, ALL8, true, 4, T0);
    hello(&n, ALL8, true, T0);
    t = T0;
    for (uint32_t c = 0; c < MCAST_LAPTOP_OVER_WINDOW; c++) {
        t += 20;
        frames(&n, ALL8, t);
        TEST_ASSERT_EQUAL_INT(-1, mcast_laptop_cycle(&n, true, t));
    }
    TEST_ASSERT_TRUE(n.alarm);

    /* a handed stream goes back to the hub with the next plan (between films) */
    mcast_laptop_init(&l, true, true, 4, 200);
    mcast_laptop_plan(&l, ALL8, true, 4, T0);
    hello(&l, ALL8, true, T0);
    t = T0;
    for (uint32_t c = 0; c < MCAST_LAPTOP_OVER_WINDOW; c++) {
        t += 20;
        frames(&l, ALL8, t);
        mcast_laptop_cycle(&l, true, t);
    }
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_HANDED, l.s[3].role);
    TEST_ASSERT_EQUAL_HEX8(0x08, mcast_laptop_plan(&l, ALL8, true, 4, t));
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_HUB, l.s[3].role);
}

static void test_capacity(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, mcast_laptop_capacity(0, 4));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_laptop_capacity(5000, 0));
    TEST_ASSERT_EQUAL_UINT8(8, mcast_laptop_capacity(5400, 4)); /* 1350 us a stream: 11, at most 8 */
    TEST_ASSERT_EQUAL_UINT8(7, mcast_laptop_capacity(8000, 4)); /* 2000 us a stream (copies, load): 7 */
    TEST_ASSERT_EQUAL_UINT8(3, mcast_laptop_capacity(16000, 4)); /* 4000 us: 3 */
}

/* ---------------- placing laptop frames on the hub's clock ---------------- */

/* Blocks of 240 frames every 5 ms from tap index idx0 and USB position pos0 (stream 1), the tap time t0 + 5 ms each. */
static void blocks(mcast_laptop_map_t *m, uint32_t n, uint32_t idx0, uint64_t pos0, uint32_t t0, uint32_t stream)
{
    for (uint32_t b = 1; b <= n; b++) {
        mcast_laptop_block_t blk = {.running = true, .stream = stream, .pos = pos0 + (b - 1) * 240u, .read = 240};
        mcast_laptop_map_block(m, idx0 + b * 240u, 240, t0 + b * 5000u, &blk);
    }
}

static void test_map_place_and_due(void)
{
    mcast_laptop_map_t m;
    mcast_laptop_map_init(&m);
    uint32_t idx, t;
    TEST_ASSERT_FALSE(mcast_laptop_map_bind(&m, 7)); /* no USB stream yet: waits */
    TEST_ASSERT_FALSE(mcast_laptop_map_place(&m, 0, &idx, &t));
    /* the tap had run 100000 frames before the card stream started; 2 s of it */
    blocks(&m, 400, 100000, 0, 1000000, 1);
    TEST_ASSERT_TRUE(mcast_laptop_map_bind(&m, 7)); /* placed on the first stream that runs */
    TEST_ASSERT_EQUAL_UINT32(48000000, m.rate_mhz);
    /* position 96000 = the end of the newest block = tap index 196000 at its tap time */
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 96000, &idx, &t));
    TEST_ASSERT_EQUAL_UINT32(196000, idx);
    TEST_ASSERT_EQUAL_UINT32(1000000 + 400 * 5000, t);
    /* a frame 10 ms ahead, one 20 ms back */
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 96480, &idx, &t));
    TEST_ASSERT_EQUAL_UINT32(196480, idx);
    TEST_ASSERT_EQUAL_UINT32(3010000, t);
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 95040, &idx, &t));
    TEST_ASSERT_EQUAL_UINT32(2980000, t);
    /* the send time: the laptop at AUDIO's lookahead, FIFO at the target -> the frame's end + 2.5 ms */
    TEST_ASSERT_EQUAL_UINT32(3002500, mcast_laptop_due(3000000, 6500, 312, 2500, 8000, 8000));
    /* RESTRICTED_LOWDELAY on the laptop (2.5 ms): 4 ms later, so its decoded frame starts where the hub's would */
    TEST_ASSERT_EQUAL_UINT32(3006500, mcast_laptop_due(3000000, 6500, 120, 2500, 8000, 8000));
    /* FIFO 13 ms: 5 ms earlier, as the hub's own measured offset counts it */
    TEST_ASSERT_EQUAL_UINT32(2997500, mcast_laptop_due(3000000, 6500, 312, 2500, 8000, 13000));
    /* a FIFO sample taken while the audio task lags 23.3 ms reads 23.3 ms high (fifo_us, bench 2026-11-02): due that much
     * earlier than with the paced level (fifo_paced_us), enough to drop the second's frames as late */
    TEST_ASSERT_EQUAL_UINT32(23300, mcast_laptop_due(3000000, 6500, 312, 2500, 8000, 20700) -
                                        mcast_laptop_due(3000000, 6500, 312, 2500, 8000, 44000));
}

/* The send offset of a laptop frame sent at its due time equals the hub's nominal O (32 ms with the defaults), by the
 * same parts as the hub's own measured one: lookahead + 15 ms + FIFO + (send - the tap time of the frame's end). */
static void test_due_gives_the_nominal_offset(void)
{
    static const uint16_t la[] = {312, 120, 0};
    static const uint32_t fifo[] = {8000, 13000, 3000};
    for (size_t a = 0; a < sizeof la / sizeof la[0]; a++) {
        for (size_t f = 0; f < sizeof fifo / sizeof fifo[0]; f++) {
            uint32_t due = mcast_laptop_due(5000000, 6500, la[a], 2500, 8000, fifo[f]);
            int64_t o = (int64_t)la[a] * 1000000 / 48000 + 15000 + fifo[f] + (int32_t)(due - 5000000u);
            TEST_ASSERT_EQUAL_INT64(32000, o);
        }
    }
}

static void test_map_rate_and_streams(void)
{
    mcast_laptop_map_t m;
    mcast_laptop_map_init(&m);
    /* a P4 clock 1.8 % slow (L1): 240 frames every 5.0916 ms; the map measures it within a second */
    for (uint32_t b = 1; b <= 400; b++) {
        mcast_laptop_block_t blk = {.running = true, .stream = 1, .pos = (b - 1) * 240u, .read = 240};
        mcast_laptop_map_block(&m, b * 240u, 240, b * 5092u, &blk);
    }
    TEST_ASSERT_UINT32_WITHIN(20000, 47133000, m.rate_mhz);
    TEST_ASSERT_TRUE(mcast_laptop_map_bind(&m, 9));
    uint32_t idx, t, t2;
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 96000, &idx, &t));
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 96960, &idx, &t2));
    TEST_ASSERT_UINT32_WITHIN(5, 20368, t2 - t); /* 960 frames at 47.13 kHz */
    /* a dry block: not placed until the next full block */
    mcast_laptop_block_t dry = {.running = true, .stream = 1, .pos = 96000, .read = 100, .pad = 140};
    mcast_laptop_map_block(&m, 96240, 240, 400 * 5092u + 5092u, &dry);
    TEST_ASSERT_FALSE(mcast_laptop_map_place(&m, 96000, &idx, &t));
    /* the stream runs on, after a catch-up trim of 48 frames inside a block: positions after it shift */
    mcast_laptop_block_t trim = {.running = true, .stream = 1, .pos = 96100, .read = 240, .skipped = 48};
    mcast_laptop_map_block(&m, 96480, 240, 400 * 5092u + 10184u, &trim);
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 96388, &idx, &t));
    TEST_ASSERT_EQUAL_UINT32(96480, idx);
    /* the laptop's card stream ends and another starts: the old epoch is not placed any more ... */
    blocks(&m, 10, 100000, 0, 3000000, 2);
    TEST_ASSERT_FALSE(mcast_laptop_map_bind(&m, 9));
    TEST_ASSERT_FALSE(mcast_laptop_map_place(&m, 960, &idx, &t));
    /* ... a new epoch is, on the stream running now */
    TEST_ASSERT_TRUE(mcast_laptop_map_bind(&m, 10));
    TEST_ASSERT_TRUE(mcast_laptop_map_place(&m, 2400, &idx, &t));
    TEST_ASSERT_EQUAL_UINT32(102400, idx);
    TEST_ASSERT_EQUAL_UINT32(1, m.rebinds);
    /* far away positions are not this stream's */
    TEST_ASSERT_FALSE(mcast_laptop_map_place(&m, 2400 + 480001, &idx, &t));
    /* no USB stream: nothing is placed */
    mcast_laptop_block_t idle = {.running = false};
    mcast_laptop_map_block(&m, 102640, 240, 3055000, &idle);
    TEST_ASSERT_FALSE(mcast_laptop_map_place(&m, 2400, &idx, &t));
}

static void test_verdict(void)
{
    int32_t lead;
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_QUEUE_IT, mcast_laptop_verdict(1000000, 990000, &lead));
    TEST_ASSERT_EQUAL_INT32(10000, lead);
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_QUEUE_IT, mcast_laptop_verdict(1000000, 1000000, &lead));
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_SEND_NOW, mcast_laptop_verdict(1000000, 1000001, &lead));
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_SEND_NOW, mcast_laptop_verdict(1000000, 1040000, &lead));
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_DROP_LATE, mcast_laptop_verdict(1000000, 1040001, &lead));
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_QUEUE_IT, mcast_laptop_verdict(1250000, 1000000, &lead));
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_DROP_EARLY, mcast_laptop_verdict(1250001, 1000000, &lead));
    /* across the 32-bit microsecond wrap (71.6 min) */
    TEST_ASSERT_EQUAL(MCAST_LAPTOP_QUEUE_IT, mcast_laptop_verdict(5000, 0xFFFFF000u, &lead));
    TEST_ASSERT_EQUAL_INT32(9096, lead);
}

static void test_queue(void)
{
    static mcast_laptop_queue_t q;
    mcast_laptop_queue_init(&q);
    uint8_t p[MCAST_LAPTOP_PAYLOAD_MAX + 1] = {0xF8, 1, 2, 3};
    uint32_t due;
    TEST_ASSERT_FALSE(mcast_laptop_queue_next(&q, &due));
    TEST_ASSERT_TRUE(mcast_laptop_queue_push(&q, 960, 1000, p, 160));
    TEST_ASSERT_TRUE(mcast_laptop_queue_push(&q, 1920, 21000, p, 160));
    TEST_ASSERT_FALSE(mcast_laptop_queue_push(&q, 1920, 21000, p, 160)); /* the same frame again */
    TEST_ASSERT_FALSE(mcast_laptop_queue_push(&q, 960, 1000, p, 160));   /* out of order */
    TEST_ASSERT_FALSE(mcast_laptop_queue_push(&q, 2880, 41000, p, MCAST_LAPTOP_PAYLOAD_MAX + 1));
    TEST_ASSERT_FALSE(mcast_laptop_queue_push(&q, 2880, 41000, p, 0));
    TEST_ASSERT_TRUE(mcast_laptop_queue_next(&q, &due));
    TEST_ASSERT_EQUAL_UINT32(1000, due);
    TEST_ASSERT_NULL(mcast_laptop_queue_due(&q, 999));
    const mcast_laptop_frame_t *f = mcast_laptop_queue_due(&q, 1000);
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL_UINT32(960, f->idx);
    TEST_ASSERT_EQUAL_UINT16(160, f->len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(p, f->data, 4);
    mcast_laptop_queue_pop(&q);
    TEST_ASSERT_NULL(mcast_laptop_queue_due(&q, 20999));
    TEST_ASSERT_NOT_NULL(mcast_laptop_queue_due(&q, 21000));
    mcast_laptop_queue_pop(&q);
    TEST_ASSERT_NULL(mcast_laptop_queue_due(&q, 99999));
    /* full: 16 frames held */
    for (uint32_t i = 0; i < MCAST_LAPTOP_QUEUE; i++) {
        TEST_ASSERT_TRUE(mcast_laptop_queue_push(&q, 2880 + i * 960, 41000 + i * 20000, p, 160));
    }
    TEST_ASSERT_FALSE(mcast_laptop_queue_push(&q, 2880 + 16 * 960, 400000, p, 160));
}

static void test_status_and_line(void)
{
    mcast_laptop_t l;
    mcast_laptop_init(&l, true, true, 4, 200);
    mcast_laptop_plan(&l, 0x7F, true, 4, T0);
    hello(&l, 0x30, false, T0);
    frames(&l, 0x30, T0 + 20);
    l.capacity = 6;
    mcast_laptop_tick(&l, T0 + 20);
    np_laptop_msg_t st;
    mcast_laptop_status(&l, NP_LAPTOP_CODE_OK, 7, 32000, &st);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_STATUS, st.type);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_CODE_OK, st.code);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_FLAG_STANDBY, st.flags);
    TEST_ASSERT_EQUAL_UINT8(4, st.hub_encode_max);
    TEST_ASSERT_EQUAL_UINT32(7, st.epoch);
    TEST_ASSERT_EQUAL_UINT32(32000, st.offset_us);
    TEST_ASSERT_EQUAL_HEX32(0x70, st.want);
    TEST_ASSERT_EQUAL_HEX32(0x0F, st.standby);
    TEST_ASSERT_EQUAL_UINT16(200, st.timeout_ms);
    TEST_ASSERT_EQUAL_UINT8(16, st.streams_max); /* 8 until 2026-10-07 */
    TEST_ASSERT_EQUAL_UINT8(6, st.capacity);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, st.source[4]);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_NONE, st.source[6]);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, st.health[6]);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_OFF, st.source[7]);
    uint8_t buf[NP_LAPTOP_MSG_LEN];
    static const uint8_t key[16] = {1};
    TEST_ASSERT_EQUAL_INT(NP_LAPTOP_MSG_LEN, np_laptop_build(&st, key, buf, sizeof buf));
    char line[MCAST_LAPTOP_LOG_CAP];
    mcast_laptop_line(&l, 0x7F, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s1 hub s2 hub s3 hub s4 hub s5 laptop s6 laptop s7 none (waiting)", line);
}

/* Sixteen streams (ADR-0025): the hub has sound for streams 1..8 only; 9..16 always come from the laptop, and the first
 * K count only the streams the hub could encode. */
static void test_rule_sixteen_streams(void)
{
    TEST_ASSERT_EQUAL_HEX16(0xFFF0, mcast_laptop_rule(0xFFFF, 4, true));  /* K 4: 5..16 from the laptop */
    TEST_ASSERT_EQUAL_HEX16(0xFF00, mcast_laptop_rule(0xFFFF, 8, true));  /* K 8: 9..16 from the laptop */
    TEST_ASSERT_EQUAL_HEX16(0xFF00, mcast_laptop_rule(0xFFFF, 0, true));  /* K 0 = all the hub can */
    TEST_ASSERT_EQUAL_HEX16(0x0000, mcast_laptop_rule(0xFFFF, 4, false)); /* input off: no laptop */
    /* Broadcast 2 off, K 8: the hub takes 1, 3..8 (seven: it has no feed for more), the laptop 9 and 16. */
    TEST_ASSERT_EQUAL_HEX16(0x8100, mcast_laptop_rule(0x81FD, 8, true));
    /* Another hub with a 16-wide tap (feeds): the first K of all. */
    TEST_ASSERT_EQUAL_HEX16(0xFF00, mcast_laptop_rule_feeds(0xFFFF, 0xFFFF, 8, true));

    mcast_laptop_t l;
    mcast_laptop_init(&l, true, true, 4, 200);
    TEST_ASSERT_EQUAL_HEX16(MCAST_LIVE_FEED_MASK, l.feeds);
    TEST_ASSERT_EQUAL_HEX16(0x0F0F, mcast_laptop_plan(&l, 0x0F0F, true, 8, T0)); /* 1..4 hub, 9..12 laptop */
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_HUB, l.s[3].role);
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_LAPTOP, l.s[8].role);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_NONE, l.s[11].source); /* quiet until the laptop sends */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, l.s[11].health);
    /* Input off: a stream without a feed has no source at all (net_mcast does not send it). */
    mcast_laptop_plan(&l, 0x0F0F, false, 8, T0 + 20);
    TEST_ASSERT_EQUAL_UINT8(MCAST_LAPTOP_ROLE_OFF, l.s[8].role);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_OFF, l.s[8].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, l.s[0].source);

    np_laptop_msg_t st;
    mcast_laptop_plan(&l, 0xFFFF, true, 4, T0 + 40);
    mcast_laptop_status(&l, NP_LAPTOP_CODE_OK, 7, 32000, &st);
    TEST_ASSERT_EQUAL_UINT8(16, st.streams_max);
    TEST_ASSERT_EQUAL_HEX32(0xFFF0, st.want);
    TEST_ASSERT_EQUAL_HEX32(0x000F, st.standby);
    TEST_ASSERT_EQUAL_UINT8(8, mcast_laptop_capacity(1000, 4)); /* at most the streams it has sound for */
    char line[MCAST_LAPTOP_LOG_CAP * 2];
    mcast_laptop_line(&l, 0x8001, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s1 hub s16 none (waiting)", line);
}

void run_mcast_laptop_tests(void)
{
    RUN_TEST(test_rule_sixteen_streams);
    RUN_TEST(test_rule_hub_encodes_first);
    RUN_TEST(test_plan_k4_and_k8_laptop_on_off);
    RUN_TEST(test_plan_films_move_streams_between_films_only);
    RUN_TEST(test_laptop_stops_mid_film);
    RUN_TEST(test_health_late_and_unmapped);
    RUN_TEST(test_overload_handoff_and_alarm);
    RUN_TEST(test_capacity);
    RUN_TEST(test_map_place_and_due);
    RUN_TEST(test_due_gives_the_nominal_offset);
    RUN_TEST(test_map_rate_and_streams);
    RUN_TEST(test_verdict);
    RUN_TEST(test_queue);
    RUN_TEST(test_status_and_line);
}
