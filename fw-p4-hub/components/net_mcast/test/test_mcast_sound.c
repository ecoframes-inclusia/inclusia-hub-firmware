/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Encode only what sounds (ADR-0028, docs/multicast.md "Encode only what sounds"): the silence check, sharing and
 * sleeping per frame (src/mcast_sound.c), the load governor's window, shed choice, transients and recovery
 * (src/mcast_governor.c, "Transients and recovery"), and the levers it pulls in mcast_quality / mcast_laptop.
 */
#include "mcast_governor.h"
#include "mcast_laptop.h"
#include "mcast_quality.h"
#include "mcast_sound.h"
#include "unity.h"

#include <string.h>

#define N 4

/* One frame: stream i on with silent[i] and same_as[i]; returns the actions. */
static void frame(mcast_sound_t *t, const bool *on, const bool *silent, const int8_t *same, mcast_sound_out_t *out)
{
    mcast_sound_in_t in[N];
    for (int i = 0; i < N; i++) {
        in[i] = (mcast_sound_in_t){.on = on[i], .silent = silent[i], .same_as = same[i]};
    }
    mcast_sound_frame(t, in, out, N);
}

static void test_silent_and_same(void)
{
    int16_t x[8 * 4] = {0};
    TEST_ASSERT_TRUE(mcast_sound_silent(x, 8, 1));
    x[3] = 1;
    x[5] = -1;
    TEST_ASSERT_TRUE(mcast_sound_silent(x, 8, 1)); /* +-1 in 16 bits: digital silence */
    x[6] = 2;
    TEST_ASSERT_FALSE(mcast_sound_silent(x, 8, 1));
    x[6] = -2;
    TEST_ASSERT_FALSE(mcast_sound_silent(x, 8, 1));

    /* interleaved, 4 channels: channel 1 loud, 0 and 2 silent, 3 = 1 */
    memset(x, 0, sizeof x);
    for (int k = 0; k < 8; k++) {
        x[k * 4 + 1] = (int16_t)(1000 * (k + 1));
        x[k * 4 + 3] = (int16_t)(1000 * (k + 1));
    }
    TEST_ASSERT_TRUE(mcast_sound_silent(x + 0, 8, 4));
    TEST_ASSERT_FALSE(mcast_sound_silent(x + 1, 8, 4));
    TEST_ASSERT_TRUE(mcast_sound_silent(x + 2, 8, 4));
    TEST_ASSERT_TRUE(mcast_sound_same(x + 1, x + 3, 8, 4));
    TEST_ASSERT_TRUE(mcast_sound_same(x + 0, x + 2, 8, 4));
    TEST_ASSERT_TRUE(mcast_sound_same(x + 1, x + 1, 8, 4));
    TEST_ASSERT_FALSE(mcast_sound_same(x + 0, x + 1, 8, 4));
    x[7 * 4 + 3] = 7; /* one sample differs: never shared */
    TEST_ASSERT_FALSE(mcast_sound_same(x + 1, x + 3, 8, 4));
}

static void test_switch_off_encodes_everything(void)
{
    mcast_sound_t t;
    mcast_sound_init(&t, false);
    const bool on[N] = {true, true, false, true}, silent[N] = {true, true, true, true};
    const int8_t same[N] = {-1, 0, -1, 0};
    mcast_sound_out_t out[N];
    for (int f = 0; f < 500; f++) {
        frame(&t, on, silent, same, out);
        for (int i = 0; i < N; i++) {
            TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[i].action);
        }
    }
    TEST_ASSERT_EQUAL_UINT8(3, t.with_sound);
    TEST_ASSERT_EQUAL_UINT8(0, t.shared);
    TEST_ASSERT_EQUAL_UINT8(0, t.asleep);
    TEST_ASSERT_EQUAL_UINT32(0, t.sleeps + t.joins);
}

static void test_sleep_after_2_s_wake_at_once(void)
{
    mcast_sound_t t;
    mcast_sound_init(&t, true);
    bool on[N] = {true, false, false, false}, silent[N] = {false};
    const int8_t same[N] = {-1, -1, -1, -1};
    mcast_sound_out_t out[N];
    frame(&t, on, silent, same, out); /* sound */
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    silent[0] = true;
    for (unsigned f = 1; f < MCAST_SOUND_SLEEP_FRAMES; f++) {
        frame(&t, on, silent, same, out);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action); /* encoded for the first 99 silent frames */
    }
    frame(&t, on, silent, same, out); /* the 100th: 2 s */
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_SLEEP, out[0].action);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_STATE_ASLEEP, mcast_sound_state(&t, 0));
    TEST_ASSERT_EQUAL_UINT8(1, t.asleep);
    for (int f = 0; f < 1000; f++) {
        frame(&t, on, silent, same, out);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_SLEEP, out[0].action);
    }
    silent[0] = false; /* the first frame with sound: encoded in this cycle */
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    TEST_ASSERT_TRUE(out[0].woke);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_STATE_ACTIVE, mcast_sound_state(&t, 0));
    silent[0] = true; /* silent again: another 2 s before it sleeps */
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    TEST_ASSERT_FALSE(out[0].woke);
    TEST_ASSERT_EQUAL_UINT32(1, t.sleeps);
    TEST_ASSERT_EQUAL_UINT32(1, t.wakes);

    /* a silent stretch broken by one loud frame never sleeps */
    mcast_sound_init(&t, true);
    for (int f = 0; f < 1000; f++) {
        silent[0] = f % 90 != 0;
        frame(&t, on, silent, same, out);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    }
}

static void test_share_join_and_leave(void)
{
    mcast_sound_t t;
    mcast_sound_init(&t, true);
    const bool on[N] = {true, true, true, false}, silent[N] = {false, false, false, false};
    int8_t same[N] = {-1, 0, 0, -1}; /* streams 2 and 3 carry stream 1's channel */
    mcast_sound_out_t out[N];
    for (unsigned f = 1; f < MCAST_SOUND_SHARE_FRAMES; f++) {
        frame(&t, on, silent, same, out);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[1].action);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[2].action);
    }
    frame(&t, on, silent, same, out); /* 2 s of the same frames: both follow stream 1 */
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[1].action);
    TEST_ASSERT_EQUAL_INT8(0, out[1].leader);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[2].action);
    TEST_ASSERT_EQUAL_INT8(0, out[2].leader);
    TEST_ASSERT_EQUAL_UINT8(1, t.with_sound);
    TEST_ASSERT_EQUAL_UINT8(2, t.shared);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_STATE_SHARED, mcast_sound_state(&t, 2));
    TEST_ASSERT_EQUAL_UINT32(2, t.joins);

    same[2] = -1; /* stream 3's route changes: it primes its own encoder and encodes, in the same frame */
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[1].action);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_PRIME, out[2].action);
    TEST_ASSERT_EQUAL_INT8(-1, out[2].leader);
    TEST_ASSERT_EQUAL_UINT32(1, t.leaves);
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[2].action); /* primed once only */

    same[2] = 0; /* the same again: another 2 s before it rejoins */
    for (unsigned f = 1; f < MCAST_SOUND_SHARE_FRAMES; f++) {
        frame(&t, on, silent, same, out);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[2].action);
    }
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[2].action);

    /* the leader stops (paused, shed, the laptop's): its followers leave at once */
    const bool on2[N] = {false, true, true, false};
    const int8_t same2[N] = {-1, 0, 0, -1}; /* the caller's same_as pointing at a stream that is off is ignored */
    frame(&t, on2, silent, same2, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_PRIME, out[1].action);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_PRIME, out[2].action);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_STATE_ACTIVE, mcast_sound_state(&t, 0));
}

static void test_follower_of_a_sleeping_leader(void)
{
    mcast_sound_t t;
    mcast_sound_init(&t, true);
    const bool on[N] = {true, true, false, false};
    bool silent[N] = {false, false, false, false};
    const int8_t same[N] = {-1, 0, -1, -1};
    mcast_sound_out_t out[N];
    for (unsigned f = 0; f < MCAST_SOUND_SHARE_FRAMES; f++) {
        frame(&t, on, silent, same, out);
    }
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[1].action);
    silent[0] = silent[1] = true; /* both silent: the leader sleeps, the follower sends what it sends */
    for (unsigned f = 0; f < MCAST_SOUND_SLEEP_FRAMES; f++) {
        frame(&t, on, silent, same, out);
        TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[1].action);
    }
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_SLEEP, out[0].action);
    TEST_ASSERT_EQUAL_UINT8(1, t.asleep);
    TEST_ASSERT_EQUAL_UINT8(1, t.shared);
    silent[0] = silent[1] = false; /* the leader wakes, the follower still follows */
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    TEST_ASSERT_TRUE(out[0].woke);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_FOLLOW, out[1].action);
}

static void test_stream_off_starts_over(void)
{
    mcast_sound_t t;
    mcast_sound_init(&t, true);
    bool on[N] = {true, false, false, false};
    const bool silent[N] = {true, true, true, true};
    const int8_t same[N] = {-1, -1, -1, -1};
    mcast_sound_out_t out[N];
    for (unsigned f = 0; f < MCAST_SOUND_SLEEP_FRAMES; f++) {
        frame(&t, on, silent, same, out);
    }
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_SLEEP, out[0].action);
    on[0] = false; /* paused */
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(0, t.asleep);
    on[0] = true; /* resumed: it encodes first, 2 s again */
    frame(&t, on, silent, same, out);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_ENCODE, out[0].action);
    mcast_sound_reset(&t, 0);
    TEST_ASSERT_EQUAL_INT8(-1, t.s[0].leader);
    mcast_sound_reset(&t, -1); /* out of range: nothing */
    mcast_sound_reset(&t, MCAST_SOUND_STREAMS);
    TEST_ASSERT_EQUAL_UINT8(MCAST_SOUND_STATE_OFF, mcast_sound_state(&t, MCAST_SOUND_STREAMS));
}

static void test_governor_window(void)
{
    mcast_gov_t g;
    mcast_gov_init(&g, 0);
    TEST_ASSERT_EQUAL_UINT8(70, g.margin_pct);
    for (unsigned c = 1; c < MCAST_GOV_WINDOW; c++) {
        TEST_ASSERT_FALSE(mcast_gov_cycle(&g, 15000));
    }
    TEST_ASSERT_TRUE(mcast_gov_cycle(&g, 15000)); /* 75 %: short */
    TEST_ASSERT_EQUAL_UINT8(75, g.load_pct);
    TEST_ASSERT_TRUE(g.short_);
    for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
        mcast_gov_cycle(&g, 14000); /* exactly 70 %: not above the margin */
    }
    TEST_ASSERT_EQUAL_UINT8(70, g.load_pct);
    TEST_ASSERT_FALSE(g.short_);
    for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
        mcast_gov_cycle(&g, c < 2 ? 116000u : 5000u); /* two stalls of 116 ms: 9.4 ms on average, not short */
    }
    TEST_ASSERT_FALSE(g.short_);
    TEST_ASSERT_EQUAL_UINT8(47, g.load_pct);
    for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
        mcast_gov_cycle(&g, c < 3 ? 20001u : 5000u); /* three deadlines missed: short whatever the average */
    }
    TEST_ASSERT_TRUE(g.short_);
    TEST_ASSERT_EQUAL_UINT32(2, g.shorts);
    for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
        mcast_gov_cycle(&g, 200000u); /* 1000 %: the percentage saturates */
    }
    TEST_ASSERT_EQUAL_UINT8(255, g.load_pct);
    mcast_gov_init(&g, 150);
    TEST_ASSERT_EQUAL_UINT8(100, g.margin_pct);
    mcast_gov_init(&g, 50);
    for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
        mcast_gov_cycle(&g, 10200);
    }
    TEST_ASSERT_TRUE(g.short_); /* 51 % > 50 % */
    TEST_ASSERT_EQUAL_STRING("shed one stream", mcast_gov_lever_name(MCAST_GOV_SHED));
    TEST_ASSERT_EQUAL_STRING("none", mcast_gov_lever_name(MCAST_GOV_NONE));
    TEST_ASSERT_EQUAL_STRING("wait", mcast_gov_lever_name(MCAST_GOV_WAIT));
}

static void test_governor_pick(void)
{
    mcast_gov_stream_t s[8] = {0};
    TEST_ASSERT_EQUAL_INT(-1, mcast_gov_pick(s, 8, true)); /* no candidate */
    for (int i = 0; i < 8; i++) {
        s[i] = (mcast_gov_stream_t){.candidate = true, .broadcast = i < 4, .listeners = 3};
    }
    s[1].listeners = 0; /* a broadcast nobody copies may go */
    s[5].listeners = 1;
    TEST_ASSERT_EQUAL_INT(1, mcast_gov_pick(s, 8, true));
    s[1].listeners = 2; /* a broadcast with a listener never */
    TEST_ASSERT_EQUAL_INT(5, mcast_gov_pick(s, 8, true));
    s[5].listeners = 3; /* phone streams tie at 3: the highest number */
    TEST_ASSERT_EQUAL_INT(7, mcast_gov_pick(s, 8, true));
    s[7].candidate = false; /* asleep, a follower or a leader: shedding it saves nothing */
    TEST_ASSERT_EQUAL_INT(6, mcast_gov_pick(s, 8, true));
    for (int i = 4; i < 8; i++) {
        s[i].candidate = false;
    }
    TEST_ASSERT_EQUAL_INT(-1, mcast_gov_pick(s, 8, true)); /* only broadcasts with listeners left */
}

static void test_governor_pick_sound_and_margin(void)
{
    mcast_gov_stream_t s[4] = {0};
    for (int i = 0; i < 4; i++) {
        s[i] = (mcast_gov_stream_t){.candidate = true, .broadcast = false, .listeners = 0, .sound = true};
    }
    TEST_ASSERT_EQUAL_INT(3, mcast_gov_pick(s, 4, true));
    TEST_ASSERT_EQUAL_INT(-1, mcast_gov_pick(s, 4, false)); /* under the margin: nothing is shed */
    for (int i = 0; i < 3; i++) {
        s[i] = (mcast_gov_stream_t){0}; /* asleep: no sound, no candidate */
    }
    TEST_ASSERT_EQUAL_INT(-1, mcast_gov_pick(s, 4, true)); /* the only stream with sound: never (our case) */
    s[1].sound = true; /* a laptop stream with sound: not a candidate, but stream 4 is no longer the only one */
    TEST_ASSERT_EQUAL_INT(3, mcast_gov_pick(s, 4, true));
}

/* A simulated hub for the governor's decisions, pulling the levers as net_mcast.c's gov_short()/gov_return() do. */
typedef struct {
    int steps;                  /* quality steps left */
    int laptop;                 /* laptop stand-by streams left */
    mcast_gov_stream_t s[N];
    mcast_gov_back_t back[N];
    int sheds, returns, last_shed, last_back;
} gov_sim_t;

static void gov_sim_init(gov_sim_t *k, int steps, int laptop)
{
    memset(k, 0, sizeof *k);
    k->steps = steps;
    k->laptop = laptop;
    k->last_shed = k->last_back = -1;
    for (int i = 0; i < N; i++) {
        k->s[i] = (mcast_gov_stream_t){.candidate = true, .broadcast = true, .listeners = 0, .sound = true};
    }
}

/* One second at a constant load of pct % of 20 ms; the lever pulled (NONE also when a stream came back). */
static mcast_gov_lever_t gov_second(mcast_gov_t *g, gov_sim_t *k, unsigned pct)
{
    for (unsigned c = 1; c < MCAST_GOV_WINDOW; c++) {
        TEST_ASSERT_FALSE(mcast_gov_cycle(g, pct * 200u));
    }
    TEST_ASSERT_TRUE(mcast_gov_cycle(g, pct * 200u));
    if (!g->short_) {
        if (mcast_gov_may_return(g)) {
            const int i = mcast_gov_pick_return(k->back, N);
            if (i >= 0) {
                k->back[i].shed = false;
                k->s[i].candidate = k->s[i].sound = true;
                mcast_gov_returned(g);
                k->returns++;
                k->last_back = i;
            }
        }
        return mcast_gov_decide(g, false, false, false);
    }
    if (!mcast_gov_may_act(g)) {
        return mcast_gov_decide(g, k->steps > 0, k->laptop > 0, true);
    }
    const int pick = mcast_gov_pick(k->s, N, g->over_);
    const mcast_gov_lever_t lever = mcast_gov_decide(g, k->steps > 0, k->laptop > 0, pick >= 0);
    if (lever == MCAST_GOV_STEP) {
        k->steps--;
    } else if (lever == MCAST_GOV_LAPTOP) {
        k->laptop--;
    } else if (lever == MCAST_GOV_SHED) {
        k->back[pick] = (mcast_gov_back_t){.shed = true, .listeners = k->s[pick].listeners};
        k->s[pick].candidate = k->s[pick].sound = false;
        mcast_gov_shed_done(g);
        k->sheds++;
        k->last_shed = pick;
    }
    return lever;
}

static void test_governor_startup_spike_sheds_nothing(void)
{
    mcast_gov_t g;
    gov_sim_t k;
    mcast_gov_init(&g, 0);
    gov_sim_init(&k, 0, 0); /* the steps used up, no laptop stand-by: the shed lever is next */
    mcast_gov_plan(&g); /* the hub's start */
    for (int t = 0; t < 10; t++) {
        TEST_ASSERT_EQUAL_INT(MCAST_GOV_NONE, gov_second(&g, &k, 10)); /* the kit idles: every stream asleep */
    }
    /* A film starts: the streams wake together (a hold) and run their own encoders for 2 s until they share. */
    mcast_gov_hold(&g, MCAST_GOV_HOLD_WAKE_S);
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 95));
    TEST_ASSERT_TRUE(g.held);
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 95));
    for (int t = 0; t < 60; t++) {
        TEST_ASSERT_EQUAL_INT(MCAST_GOV_NONE, gov_second(&g, &k, 6));
    }
    TEST_ASSERT_EQUAL_INT(0, k.sheds);
    TEST_ASSERT_EQUAL_UINT32(0, g.sheds);

    /* The same 2 s spike without a hold (no wake seen): 2 short seconds allow a lever, but not a shed. */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 95));
    TEST_ASSERT_FALSE(g.held);
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 95)); /* above the margin 2 s: a shed after 3 */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_NONE, gov_second(&g, &k, 6));
    TEST_ASSERT_EQUAL_INT(0, k.sheds);

    /* With a quality step left, the second short second takes it (as before, one per second). */
    k.steps = 1;
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 95));
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_STEP, gov_second(&g, &k, 95));
    TEST_ASSERT_EQUAL_INT(0, k.steps);
    TEST_ASSERT_EQUAL_INT(0, k.sheds);
}

static void test_governor_sustained_overload_sheds_one_then_returns(void)
{
    mcast_gov_t g;
    gov_sim_t k;
    mcast_gov_init(&g, 0);
    gov_sim_init(&k, 2, 0); /* two quality steps left, no laptop stand-by */
    k.s[0].listeners = 2;   /* a broadcast with a listener: never shed */
    k.s[2].listeners = 1;
    /* 85 % for good: 1 wait, the two steps, then (3 s above the margin in a row) one shed. */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 85));
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_STEP, gov_second(&g, &k, 85));
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_STEP, gov_second(&g, &k, 85));
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_SHED, gov_second(&g, &k, 85));
    TEST_ASSERT_EQUAL_INT(3, k.last_shed); /* the fewest listeners (0), the highest number */
    TEST_ASSERT_EQUAL_UINT32(1, g.sheds);
    /* The shed helped: 60 % is under the margin but not 15 points under it: it stays shed. */
    for (int t = 0; t < 20; t++) {
        TEST_ASSERT_EQUAL_INT(MCAST_GOV_NONE, gov_second(&g, &k, 60));
    }
    TEST_ASSERT_EQUAL_INT(0, k.returns);
    /* The load falls (the film's other versions went silent): back after 5 s at 55 % or less, one at a time. */
    for (int t = 0; t < 4; t++) {
        gov_second(&g, &k, 30);
        TEST_ASSERT_EQUAL_INT(0, k.returns);
    }
    gov_second(&g, &k, 30);
    TEST_ASSERT_EQUAL_INT(1, k.returns);
    TEST_ASSERT_EQUAL_INT(3, k.last_back);
    TEST_ASSERT_EQUAL_UINT32(1, g.returns);
    TEST_ASSERT_EQUAL_UINT8(MCAST_GOV_HOLD_WAKE_S, g.hold); /* its first frames: a hold */
    TEST_ASSERT_TRUE(k.s[3].candidate);
}

static void test_governor_returns_one_at_a_time_most_listened_first(void)
{
    mcast_gov_t g;
    gov_sim_t k;
    mcast_gov_init(&g, 0);
    gov_sim_init(&k, 0, 0);
    for (int i = 0; i < N; i++) {
        k.s[i].broadcast = false; /* phone streams: any may be shed */
    }
    k.s[1].listeners = 3;
    k.s[2].listeners = 1;
    /* A heavy overload: 2 waits, then one shed per second until two are left. */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 99));
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, gov_second(&g, &k, 99));
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_SHED, gov_second(&g, &k, 99)); /* 0 listeners: stream 4 */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_SHED, gov_second(&g, &k, 99)); /* 0 listeners: stream 1 */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_SHED, gov_second(&g, &k, 99)); /* 1 listener: stream 3 */
    TEST_ASSERT_EQUAL_INT(2, k.last_shed);
    /* Stream 2 is the last with sound: never shed; with nothing to shed, frame shedding. */
    TEST_ASSERT_EQUAL_INT(MCAST_GOV_FRAMES, gov_second(&g, &k, 99));
    TEST_ASSERT_EQUAL_INT(3, k.sheds);
    /* Calm: stream 3 first (1 listener when shed), then 1 and 4 (0 listeners: the lower number first), 5 s apart. */
    int order[3], n = 0;
    for (int t = 0; t < 40 && n < 3; t++) {
        const int before = k.returns;
        gov_second(&g, &k, 20);
        if (k.returns != before) {
            order[n++] = k.last_back;
        }
    }
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(2, order[0]);
    TEST_ASSERT_EQUAL_INT(0, order[1]);
    TEST_ASSERT_EQUAL_INT(3, order[2]);
}

static void test_governor_trip_alone_never_sheds(void)
{
    mcast_gov_t g;
    gov_sim_t k;
    mcast_gov_init(&g, 0);
    gov_sim_init(&k, 0, 0);
    for (int t = 0; t < 10; t++) {
        for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
            mcast_gov_cycle(&g, c < 3 ? 25000u : 4000u); /* 3 deadlines missed, 26 % on average */
        }
        TEST_ASSERT_TRUE(g.short_);
        TEST_ASSERT_FALSE(g.over_);
        TEST_ASSERT_EQUAL_INT(-1, mcast_gov_pick(k.s, N, g.over_));
        TEST_ASSERT_EQUAL_INT(t == 0 ? MCAST_GOV_WAIT : MCAST_GOV_FRAMES, mcast_gov_decide(&g, false, false, false));
    }
}

static void test_governor_hold_cap(void)
{
    mcast_gov_t g;
    gov_sim_t k;
    mcast_gov_init(&g, 0);
    gov_sim_init(&k, 0, 0);
    /* Streams that keep waking renew the hold every second; a lasting overload still gets handled. */
    int shed_at = -1;
    for (int t = 1; t <= 20 && shed_at < 0; t++) {
        mcast_gov_hold(&g, MCAST_GOV_HOLD_WAKE_S);
        const mcast_gov_lever_t lever = gov_second(&g, &k, 90);
        if (t < (int)MCAST_GOV_HOLD_CAP_S) {
            TEST_ASSERT_TRUE(g.held);
        }
        if (lever == MCAST_GOV_SHED) {
            shed_at = t;
        } else {
            TEST_ASSERT_EQUAL_INT(MCAST_GOV_WAIT, lever);
        }
    }
    /* the hold ends at the 8th second above the margin; 3 seconds outside it: the 10th */
    TEST_ASSERT_EQUAL_INT((int)MCAST_GOV_HOLD_CAP_S + (int)MCAST_GOV_SHED_RUN - 1, shed_at);
}

static void test_governor_quick_reshed_doubles_the_wait(void)
{
    mcast_gov_t g;
    mcast_gov_init(&g, 50);
    TEST_ASSERT_EQUAL_UINT16(MCAST_GOV_BACK_S, g.back_s);
    mcast_gov_shed_done(&g); /* no return yet: the wait stays */
    TEST_ASSERT_EQUAL_UINT16(5, g.back_s);
    mcast_gov_returned(&g);
    mcast_gov_shed_done(&g); /* shed again at once */
    TEST_ASSERT_EQUAL_UINT16(10, g.back_s);
    for (int r = 0; r < 10; r++) {
        mcast_gov_returned(&g);
        mcast_gov_shed_done(&g);
    }
    TEST_ASSERT_EQUAL_UINT16(MCAST_GOV_BACK_MAX_S, g.back_s);
    mcast_gov_returned(&g);
    for (unsigned t = 0; t < MCAST_GOV_RESHED_S; t++) {
        for (unsigned c = 0; c < MCAST_GOV_WINDOW; c++) {
            mcast_gov_cycle(&g, 2000); /* 10 %: calm */
        }
    }
    mcast_gov_shed_done(&g); /* a minute after the return: no doubling */
    TEST_ASSERT_EQUAL_UINT16(MCAST_GOV_BACK_MAX_S, g.back_s);
    mcast_gov_plan(&g); /* a new plan starts the wait over */
    TEST_ASSERT_EQUAL_UINT16(MCAST_GOV_BACK_S, g.back_s);
    TEST_ASSERT_EQUAL_UINT8(MCAST_GOV_HOLD_PLAN_S, g.hold);
    TEST_ASSERT_FALSE(mcast_gov_may_return(&g));

    mcast_gov_back_t b[4] = {{.shed = false, .listeners = 9}, {.shed = true, .listeners = 1},
                             {.shed = true, .listeners = 2}, {.shed = true, .listeners = 2}};
    TEST_ASSERT_EQUAL_INT(2, mcast_gov_pick_return(b, 4)); /* the most listeners, then the lowest number */
    b[1].shed = b[2].shed = b[3].shed = false;
    TEST_ASSERT_EQUAL_INT(-1, mcast_gov_pick_return(b, 4));
}

static void test_levers(void)
{
    mcast_quality_t q;
    mcast_quality_init(&q, true, 64, 0);
    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 4, 0, true, 0));
    TEST_ASSERT_EQUAL_UINT16(128, q.kbps);
    TEST_ASSERT_TRUE(mcast_quality_lower(&q));
    TEST_ASSERT_EQUAL_UINT16(96, q.kbps);
    TEST_ASSERT_TRUE(mcast_quality_lower(&q));
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    TEST_ASSERT_FALSE(mcast_quality_lower(&q)); /* nothing left: the next lever */
    TEST_ASSERT_EQUAL_UINT8(2, q.overload_steps);
    TEST_ASSERT_EQUAL_UINT8(NP_QUALITY_REASON_CPU, q.reason);
    TEST_ASSERT_FALSE(mcast_quality_plan(&q, 4, 0, true, 0)); /* the same plan keeps the lowered step */
    TEST_ASSERT_EQUAL_UINT16(64, q.kbps);
    mcast_quality_set_shed(&q, true);
    TEST_ASSERT_TRUE(mcast_quality_shed(&q));
    TEST_ASSERT_TRUE(mcast_quality_plan(&q, 5, 0, true, 0)); /* a new plan: its own step, no shedding */
    TEST_ASSERT_EQUAL_UINT16(96, q.kbps);
    TEST_ASSERT_FALSE(mcast_quality_shed(&q));
    mcast_quality_init(&q, false, 64, 0); /* no steps: nothing to lower */
    TEST_ASSERT_FALSE(mcast_quality_lower(&q));

    mcast_laptop_t l;
    mcast_laptop_init(&l, false, true, 4, 1000);
    TEST_ASSERT_EQUAL_INT(-1, mcast_laptop_handoff(&l, 0)); /* no laptop input: nothing to hand over */
}

void run_mcast_sound_tests(void)
{
    RUN_TEST(test_silent_and_same);
    RUN_TEST(test_switch_off_encodes_everything);
    RUN_TEST(test_sleep_after_2_s_wake_at_once);
    RUN_TEST(test_share_join_and_leave);
    RUN_TEST(test_follower_of_a_sleeping_leader);
    RUN_TEST(test_stream_off_starts_over);
    RUN_TEST(test_governor_window);
    RUN_TEST(test_governor_pick);
    RUN_TEST(test_governor_pick_sound_and_margin);
    RUN_TEST(test_governor_startup_spike_sheds_nothing);
    RUN_TEST(test_governor_sustained_overload_sheds_one_then_returns);
    RUN_TEST(test_governor_returns_one_at_a_time_most_listened_first);
    RUN_TEST(test_governor_trip_alone_never_sheds);
    RUN_TEST(test_governor_hold_cap);
    RUN_TEST(test_governor_quick_reshed_doubles_the_wait);
    RUN_TEST(test_levers);
}
