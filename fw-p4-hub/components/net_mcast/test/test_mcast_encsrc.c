/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Encoder-card streams (ADR-0035, docs/multicast.md "Encoder-card streams"): the card's adoption and loss, the sources
 * at each moment with np_encsrc_rule, each card stream's health, the timeout, a frame's checks, the tap-time history and
 * the due time of a card frame (the hub's send offset plus the budget).
 */
#include "mcast_encsrc.h"
#include "mcast_laptop.h"
#include "unity.h"

#include <string.h>

#define ALL16 0xFFFFu
#define T0    500000u /* ms */

/* One CELT 20 ms mono frame (config 31, code 0) of len bytes. */
static const uint8_t *opus20(uint16_t len)
{
    static uint8_t f[MCAST_ENC_PAYLOAD_MAX + 4];
    memset(f, 0x55, sizeof f);
    f[0] = 31u << 3;
    (void)len;
    return f;
}

static void run(mcast_enc_t *e, uint16_t sent, uint8_t moment, bool laptop_on, bool laptop_present, uint8_t k,
                uint32_t now)
{
    np_encsrc_in_t in;
    mcast_enc_rule_in(e, sent, 0x00FFu, ALL16, k, laptop_on, laptop_present, 0, moment, &in);
    np_encsrc_t r;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &r));
    mcast_enc_apply(e, &r, now);
}

static void test_registered_card_takes_every_stream_at_a_plan(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    run(&e, ALL16, NP_ENCSRC_PLAN, false, false, 4, T0); /* registered, no card yet: today's rule */
    TEST_ASSERT_EQUAL_HEX16(0, e.card);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, e.ended);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[0].source);
    e.registered = true;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x1234, 1, T0 + 10));
    TEST_ASSERT_TRUE(e.adopted);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, true, 0x1234, 1, T0 + 20));
    run(&e, ALL16, NP_ENCSRC_PLAN, false, false, 4, T0 + 20);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
    TEST_ASSERT_EQUAL_HEX16(0, e.ended);
    TEST_ASSERT_EQUAL_UINT32(1, e.adoptions);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, e.s[3].health);
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        mcast_enc_frame(&e, i, MCAST_ENC_FRAME_QUEUED, false, T0 + 60);
    }
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 70));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[15].health);
    TEST_ASSERT_EQUAL_UINT32(1, e.s[15].packets);
    char line[MCAST_ENC_LOG_CAP];
    mcast_enc_line(&e, 0x0003u, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s1 encoder s2 encoder", line);
}

static void test_link_down_is_a_loss_and_the_hub_takes_back(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, ALL16, NP_ENCSRC_PLAN, false, false, 4, T0);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 7, 0, T0 + 500));
    TEST_ASSERT_FALSE(e.adopted);
    TEST_ASSERT_EQUAL_UINT32(1, e.losses);
    run(&e, ALL16, NP_ENCSRC_LOST, false, false, 4, T0 + 500);
    TEST_ASSERT_EQUAL_HEX16(0, e.card);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, e.ended);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[7].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_OFF, e.s[8].source);
    char line[MCAST_ENC_LOG_CAP];
    mcast_enc_line(&e, 0x00FFu, line, sizeof line); /* ended streams are listed although not sent */
    TEST_ASSERT_EQUAL_STRING("s1 hub s2 hub s3 hub s4 hub s5 hub s6 hub s7 hub s8 hub s9 ended s10 ended s11 ended "
                             "s12 ended s13 ended s14 ended s15 ended s16 ended",
                             line);
    /* back mid-film: idle roles only (the ended 9..16), the hub keeps 1..8 */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 9, 1, T0 + 3000));
    run(&e, ALL16, NP_ENCSRC_BACK, false, false, 4, T0 + 3000);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, e.card);
    TEST_ASSERT_EQUAL_HEX16(0, e.ended);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[0].source);
    TEST_ASSERT_EQUAL_UINT32(2, e.adoptions);
    /* the next plan: everything */
    run(&e, ALL16, NP_ENCSRC_PLAN, false, false, 4, T0 + 60000);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
}

static void test_no_frames_for_the_timeout_is_a_loss(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, 0x00FFu, NP_ENCSRC_PLAN, false, false, 4, T0);
    mcast_enc_sound(&e, 0x00FFu, T0); /* a film plays: every stream sounds */
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 299)); /* the adoption gives it the timeout for its first frames */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, e.s[0].health);
    mcast_enc_frame(&e, 0, MCAST_ENC_FRAME_QUEUED, false, T0 + 200);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 450));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[0].health);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_MISSING, e.s[1].health); /* none of its own for 450 ms */
    TEST_ASSERT_TRUE(mcast_enc_tick(&e, T0 + 501)); /* nothing usable of any stream for 300 ms */
    TEST_ASSERT_FALSE(e.adopted);
    TEST_ASSERT_EQUAL_UINT32(1, e.losses);
    /* still "up" with the same card: no flapping; a report down then up, or a new boot_id, adopts it again */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, true, 7, 1, T0 + 900));
    TEST_ASSERT_FALSE(e.adopted);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 8, 1, T0 + 950));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, false, T0 + 960)); /* adopted: nothing to retry */
    TEST_ASSERT_TRUE(mcast_enc_tick(&e, T0 + 1300)); /* nothing again */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, false, T0 + 5000)); /* the film plays: no retry */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, false, 8, 0, T0 + 1400));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 8, 1, T0 + 1500));
    TEST_ASSERT_EQUAL_UINT32(2, e.losses);
}

static void test_restart_late_unmapped_overload_health(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, 0x000Fu, NP_ENCSRC_PLAN, false, false, 4, T0);
    mcast_enc_sound(&e, 0x000Fu, T0);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, true, 8, 1, T0 + 10)); /* restarted, still up */
    TEST_ASSERT_EQUAL_UINT32(1, e.restarts_seen);
    TEST_ASSERT_TRUE(e.adopted);
    mcast_enc_frame(&e, 0, MCAST_ENC_FRAME_QUEUED, true, T0 + 20);
    mcast_enc_frame(&e, 0, MCAST_ENC_FRAME_LATE, false, T0 + 40);
    mcast_enc_frame(&e, 1, MCAST_ENC_FRAME_QUEUED, false, T0 + 40);
    mcast_enc_frame(&e, 2, MCAST_ENC_FRAME_UNMAPPED, false, T0 + 40);
    mcast_enc_frame(&e, 3, MCAST_ENC_FRAME_DROPPED, false, T0 + 40);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 50));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_LATE, e.s[0].health);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[1].health);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, e.s[2].health);
    TEST_ASSERT_EQUAL_UINT32(1, e.s[0].restarts);
    TEST_ASSERT_EQUAL_UINT32(1, e.s[0].late);
    TEST_ASSERT_EQUAL_UINT32(1, e.s[2].dropped);
    TEST_ASSERT_EQUAL_UINT32(1, e.s[3].dropped);
    mcast_enc_frame(&e, 1, MCAST_ENC_FRAME_QUEUED, false, T0 + 1000); /* the card goes on with stream 2 */
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 1100)); /* the late second is over; stream 1 has had nothing since */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_MISSING, e.s[0].health);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_UNMAPPED, e.s[2].health);
    mcast_enc_frame(&e, 0, MCAST_ENC_FRAME_QUEUED, false, T0 + 1100);
    (void)mcast_enc_link(&e, true, 8, 2, T0 + 1100); /* the card says OVERLOAD */
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 1110));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OVERLOAD, e.s[0].health);
}

/* The bench of 2026-10-25 05:23: adopted while nothing plays, the card sends no frames (nothing to encode); it stays
 * adopted on its link alone, for as long as nothing sounds. */
static void test_adopted_in_silence_stays(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x3a7c, 1, T0));
    run(&e, 0x00FFu, NP_ENCSRC_PLAN, false, false, 4, T0);
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, e.card);
    for (uint32_t t = T0; t <= T0 + 60000u; t += 20u) { /* a minute of silence, a poll every 20 ms */
        mcast_enc_sound(&e, 0, t);
        TEST_ASSERT_FALSE(mcast_enc_tick(&e, t));
        if (t % 1000u == 0) {
            TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, true, 0x3a7c, 1, t)); /* once a second */
        }
    }
    TEST_ASSERT_TRUE(e.adopted);
    TEST_ASSERT_EQUAL_UINT32(0, e.losses);
    TEST_ASSERT_EQUAL_UINT32(1, e.adoptions);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, e.s[0].health); /* never missing while it does not sound */
    char line[MCAST_ENC_LOG_CAP];
    mcast_enc_line(&e, 0x0003u, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s1 encoder(waiting) s2 encoder(waiting)", line);
    /* the card's link still decides: a report down is a loss at once */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x3a7c, 0, T0 + 61000u));
    TEST_ASSERT_EQUAL_UINT32(1, e.losses);
}

/* The film starts: the streams wake, each gets the timeout afresh for its first frames, the card's frames are taken; a
 * stream that falls silent again does not go missing. */
static void test_wake_takes_the_card_frames(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, 0x00FFu, NP_ENCSRC_PLAN, false, false, 4, T0);
    mcast_enc_sound(&e, 0, T0 + 10000u);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 10000u)); /* ten seconds of silence, no frames */
    const uint32_t w = T0 + 10020u;
    mcast_enc_sound(&e, 0x00FFu, w); /* the film starts */
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, w + 200u)); /* the grace: the timeout from the wake, not from the adoption */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, e.s[0].health);
    for (uint32_t t = w + 60u; t <= w + 5000u; t += 20u) { /* the card's frames, one per stream every 20 ms */
        for (int i = 0; i < 8; i++) {
            mcast_enc_frame(&e, i, MCAST_ENC_FRAME_QUEUED, t == w + 60u, t);
        }
        mcast_enc_sound(&e, 0x00FFu, t);
        TEST_ASSERT_FALSE(mcast_enc_tick(&e, t));
    }
    TEST_ASSERT_TRUE(e.adopted);
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, e.card); /* the hub's own encoders stay off: every stream is the card's */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_ENCODER, e.s[7].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[7].health);
    TEST_ASSERT_EQUAL_UINT32(248, e.s[7].packets);
    TEST_ASSERT_EQUAL_UINT32(1, e.s[0].restarts);
    /* streams 5..8 fall silent (no frames for them), 1..4 go on: 5..8 stay ok, not missing */
    const uint32_t q = w + 5000u;
    mcast_enc_sound(&e, 0x000Fu, q);
    for (uint32_t t = q + 20u; t <= q + 2000u; t += 20u) {
        for (int i = 0; i < 4; i++) {
            mcast_enc_frame(&e, i, MCAST_ENC_FRAME_QUEUED, false, t);
        }
        TEST_ASSERT_FALSE(mcast_enc_tick(&e, t));
    }
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[6].health);
    /* stream 7 sounds again: its own timeout from the wake, then missing without frames (not a card loss: 1..4 come) */
    mcast_enc_sound(&e, 0x004Fu, q + 2000u);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, q + 2200u));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[6].health);
    mcast_enc_frame(&e, 0, MCAST_ENC_FRAME_QUEUED, false, q + 2400u);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, q + 2400u));
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_MISSING, e.s[6].health);
    TEST_ASSERT_EQUAL_UINT32(0, e.losses);
}

/* A real loss: the streams sound and no frame of any comes for the timeout after the grace; then, the film over and
 * the card still up, it is adopted again every MCAST_ENC_RETRY_MS while nothing plays, never during the film. */
static void test_real_loss_then_retry_while_idle(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, 0x00FFu, NP_ENCSRC_PLAN, false, false, 4, T0);
    const uint32_t w = T0 + 3000u;
    mcast_enc_sound(&e, 0x00FFu, w);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, w + 300u));
    TEST_ASSERT_TRUE(mcast_enc_tick(&e, w + 301u)); /* no frame of any sounding stream for 300 ms */
    TEST_ASSERT_FALSE(e.adopted);
    TEST_ASSERT_TRUE(e.stalled);
    TEST_ASSERT_EQUAL_UINT32(1, e.losses);
    run(&e, 0x00FFu, NP_ENCSRC_LOST, false, false, 4, w + 301u);
    TEST_ASSERT_EQUAL_HEX16(0, e.card); /* the hub takes 1..8 back (its own encoders) */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[0].source);
    mcast_enc_sound(&e, 0, w + 320u); /* (no card streams: the asked mask is 0) */
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, w + 320u));
    /* the film plays on: no retry, no flapping, however long */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, true, 7, 1, w + 1300u));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, false, w + 60000u));
    /* the film is over: the retry, at least 2 s after the loss */
    const uint32_t end = w + 60000u;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_retry(&e, true, end));
    TEST_ASSERT_TRUE(e.adopted);
    TEST_ASSERT_FALSE(e.stalled);
    TEST_ASSERT_EQUAL_UINT32(1, e.retries);
    run(&e, 0x00FFu, NP_ENCSRC_PLAN, false, false, 4, end); /* nothing plays: every stream to the card */
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, e.card);
    TEST_ASSERT_EQUAL_UINT32(2, e.adoptions);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, true, end + 5000u)); /* adopted */
    for (uint32_t t = end; t <= end + 10000u; t += 20u) { /* silence again: it stays */
        mcast_enc_sound(&e, 0, t);
        TEST_ASSERT_FALSE(mcast_enc_tick(&e, t));
    }
    TEST_ASSERT_EQUAL_UINT32(1, e.losses);
}

/* Retries: only while up and stalled, not before MCAST_ENC_RETRY_MS, then again each MCAST_ENC_RETRY_MS. */
static void test_retry_rules(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, true, T0)); /* not registered */
    e.registered = true;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, true, T0)); /* not up */
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, 0x0003u, NP_ENCSRC_PLAN, false, false, 4, T0);
    mcast_enc_sound(&e, 0x0003u, T0);
    TEST_ASSERT_TRUE(mcast_enc_tick(&e, T0 + 301u));
    run(&e, 0x0003u, NP_ENCSRC_LOST, false, false, 4, T0 + 301u);
    mcast_enc_sound(&e, 0, T0 + 301u);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, true, T0 + 301u + MCAST_ENC_RETRY_MS - 1u));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_retry(&e, true, T0 + 301u + MCAST_ENC_RETRY_MS));
    run(&e, 0x0003u, NP_ENCSRC_PLAN, false, false, 4, T0 + 2301u);
    /* something plays right after, and still no frames: lost again after the grace; the next retry waits 2 s */
    mcast_enc_sound(&e, 0x0003u, T0 + 2400u);
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, T0 + 2700u));
    TEST_ASSERT_TRUE(mcast_enc_tick(&e, T0 + 2701u));
    TEST_ASSERT_EQUAL_UINT32(2, e.losses);
    run(&e, 0x0003u, NP_ENCSRC_LOST, false, false, 4, T0 + 2701u);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, true, T0 + 4000u));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_retry(&e, true, T0 + 4701u));
    TEST_ASSERT_EQUAL_UINT32(2, e.retries);
    /* a report down clears the stall: no retry, the next report up adopts */
    run(&e, 0x0003u, NP_ENCSRC_PLAN, false, false, 4, T0 + 4701u);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 7, 0, T0 + 5000u));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_retry(&e, true, T0 + 9000u));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 7, 1, T0 + 9100u));
}

static void test_unregister_and_rule_inputs(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, true, 7, 1, T0)); /* not registered: ignored */
    e.registered = true;
    (void)mcast_enc_link(&e, true, 7, 1, T0);
    run(&e, 0x00F3u, NP_ENCSRC_PLAN, true, true, 2, T0);
    TEST_ASSERT_EQUAL_HEX16(0x00F3u, e.card);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_unregister(&e, T0 + 5));
    TEST_ASSERT_FALSE(e.registered);
    np_encsrc_in_t in;
    mcast_enc_rule_in(&e, 0x00F3u, 0x00FFu, ALL16, 2, true, true, 0x0080u, NP_ENCSRC_LOST, &in);
    TEST_ASSERT_FALSE(in.encoder);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_ENCODER, in.now[0]);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_OFF, in.now[2]); /* not sent */
    run(&e, 0x00F3u, NP_ENCSRC_LOST, true, true, 2, T0 + 5); /* laptop present, K 2: 1, 2 hub; 5..8 laptop */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[1].source);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, e.s[4].source);
    mcast_enc_rule_in(&e, 0x00F3u, 0x00FFu, ALL16, 2, true, true, 0x0080u, NP_ENCSRC_BACK, &in);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_NONE, in.now[7]); /* quiet laptop stream */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_LAPTOP, in.now[6]);
}

static void test_frame_checks(void)
{
    const uint8_t *f = opus20(100);
    TEST_ASSERT_TRUE(mcast_enc_frame_ok(1, f, 100, 0));
    TEST_ASSERT_TRUE(mcast_enc_frame_ok(16, f, MCAST_ENC_PAYLOAD_MAX, 960u * 1000000u));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(0, f, 100, 0));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(17, f, 100, 0));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(1, f, 0, 0));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(1, f, MCAST_ENC_PAYLOAD_MAX + 1, 0));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(1, f, 100, 240)); /* not on the 20 ms grid */
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(1, NULL, 100, 0));
    uint8_t ten[4] = {(uint8_t)(30u << 3), 1, 2, 3}; /* CELT 10 ms */
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(1, ten, sizeof ten, 0));
}

static void test_history_and_due(void)
{
    mcast_enc_hist_t h;
    mcast_enc_hist_init(&h);
    uint32_t t = 0;
    TEST_ASSERT_FALSE(mcast_enc_hist_get(&h, 0, &t));
    for (uint32_t b = 1; b <= 100; b++) {
        mcast_enc_hist_put(&h, b * 240u, 1000000u + b * 5000u);
    }
    TEST_ASSERT_TRUE(mcast_enc_hist_get(&h, 100u * 240u, &t));
    TEST_ASSERT_EQUAL_UINT32(1000000u + 500000u, t);
    TEST_ASSERT_TRUE(mcast_enc_hist_get(&h, 37u * 240u, &t)); /* 64 blocks kept: 37..100 */
    TEST_ASSERT_FALSE(mcast_enc_hist_get(&h, 36u * 240u, &t));
    TEST_ASSERT_FALSE(mcast_enc_hist_get(&h, 101u * 240u, &t));
    /* the wrap of the 32-bit tap index */
    mcast_enc_hist_put(&h, UINT32_MAX - 15u, 7u); /* (2^32 - 16 = 240 x 17895697 + 16: not a block end, kept anyway) */
    TEST_ASSERT_TRUE(mcast_enc_hist_get(&h, UINT32_MAX - 15u, &t));
    TEST_ASSERT_EQUAL_UINT32(7u, t);
    /* A card frame's due time: the laptop's formula with the send wait + the budget, the same lookahead: the hub's
     * nominal offset plus the budget after the tap of its last block (FIFO at its target). */
    const uint32_t due = mcast_laptop_due(1000000u, 6500u, 312, 2500u + 45000u, 8000u, 8000u);
    TEST_ASSERT_EQUAL_UINT32(1000000u + 2500u + 45000u, due);
    const uint32_t low = mcast_laptop_due(1000000u, 6500u, 120, 2500u + 45000u, 8000u, 8000u); /* lowdelay card */
    TEST_ASSERT_EQUAL_UINT32(1000000u + 4000u + 2500u + 45000u, low);
}

/* Card streams announce the presentation time exactly as the hub's own (our tests 2026-10-25 saw P 0 on every
 * card stream: the profile had no [show] presentation_ms, T off). Numbers of bench run enc16/hub2 (2026-10-25): the
 * hub's nominal offset 40 ms, the card's budget 60 ms, T 500 -> "announced P 400 ms (send offset 100.0 ms)". */
static void test_one_presentation_for_card_and_hub_streams(void)
{
    const uint32_t nominal = 40000u, budget = 60000u, send_wait = 2500u, usb = 8000u;
    const uint32_t hub_la_us = 6500u;
    /* Before hub_enc registers: the hub's offset alone (bench hub-restore-boot: T 500 -> P 460). */
    TEST_ASSERT_EQUAL_UINT16(460, mcast_enc_presentation_ms(500, mcast_enc_send_offset_us(nominal, 0)));
    /* Registered: one offset with the budget, one P in every SDP, card streams and hub streams alike. */
    const uint32_t o = mcast_enc_send_offset_us(nominal, budget);
    TEST_ASSERT_EQUAL_UINT32(100000u, o);
    TEST_ASSERT_EQUAL_UINT16(400, mcast_enc_presentation_ms(500, o));
    /* T off (0) is never announced, nor a T at or below the offset; whole ms, rounded. */
    TEST_ASSERT_EQUAL_UINT16(0, mcast_enc_presentation_ms(0, o));
    TEST_ASSERT_EQUAL_UINT16(0, mcast_enc_presentation_ms(100, o));
    TEST_ASSERT_EQUAL_UINT16(1, mcast_enc_presentation_ms(101, o));
    TEST_ASSERT_EQUAL_UINT16(400, mcast_enc_presentation_ms(500, o + 499u));
    TEST_ASSERT_EQUAL_UINT16(399, mcast_enc_presentation_ms(500, o + 500u));

    /* The same block (its last tap at t_end): the hub's own frame is read once ripe (t_end + budget) and leaves within
     * the send wait; the card's frame is held until due. Both start their decoded sound at the same moment: the
     * card's lookahead (312 samples, 6.5 ms; a lowdelay card 120, 2.5 ms) is made up in its due time. */
    const uint32_t t_end = 7000000u;
    const uint32_t hub_leaves = t_end + budget + send_wait; /* + the hub's lookahead before its sound starts */
    const uint16_t card_la[] = {312, 120};
    for (unsigned k = 0; k < 2; k++) {
        const uint32_t due = mcast_laptop_due(t_end, hub_la_us, card_la[k], send_wait + budget, usb, usb);
        TEST_ASSERT_EQUAL_UINT32(hub_leaves + hub_la_us, due + (uint32_t)card_la[k] * 1000000u / 48000u);
        /* A FIFO above its target leaves the frame that much earlier, as the hub's measured offset does. */
        TEST_ASSERT_EQUAL_UINT32(due - 1000u, mcast_laptop_due(t_end, hub_la_us, card_la[k], send_wait + budget, usb,
                                                               usb + 1000u));
    }

    /* The card is lost in a film: the hub takes its streams back (the fallback). The budget stays for the boot, so
     * the hub's frames keep waiting it (ripe at t_end + budget) and P does not move: no SDP change, no jump. */
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x1234, 1, T0));
    run(&e, ALL16, NP_ENCSRC_PLAN, false, false, 4, T0);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x1234, 1, T0 + 1000u));
    run(&e, ALL16, NP_ENCSRC_LOST, false, false, 4, T0 + 1000u);
    TEST_ASSERT_EQUAL_HEX16(0, e.card);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[0].source);
    TEST_ASSERT_EQUAL_UINT16(400, mcast_enc_presentation_ms(500, mcast_enc_send_offset_us(nominal, budget)));
}

/* ---- bench-47 (2026-10-26): the card reset mid-film, the hub overloaded by its fallback, the card back but lost
 * again 0.3 s later ---- */

/* The fallback's load: of the streams taken back, within K, one starts, the rest wait; beyond K they end. */
static void test_fallback_plan(void)
{
    mcast_enc_fallback_t f;
    /* bench-47: the card carried 16, no laptop: the rule gives 1..8 to the hub; K 4 (the build's) */
    mcast_enc_fallback(0x00FFu, 0x00FFu, 4, 1, &f);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, f.start); /* broadcast 1's phone copy at once */
    TEST_ASSERT_EQUAL_HEX16(0x000Eu, f.wait);  /* 2..4 one at a time while the load allows */
    TEST_ASSERT_EQUAL_HEX16(0x00F0u, f.end);   /* 5..8 beyond K end like 9..16 */
    /* K 0 = no cap: everything taken waits but the first */
    mcast_enc_fallback(0x00FFu, 0x00FFu, 0, 1, &f);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, f.start);
    TEST_ASSERT_EQUAL_HEX16(0x00FEu, f.wait);
    TEST_ASSERT_EQUAL_HEX16(0, f.end);
    /* no governor (first 255): every stream within K at once, as before */
    mcast_enc_fallback(0x00FFu, 0x00FFu, 4, 255, &f);
    TEST_ASSERT_EQUAL_HEX16(0x000Fu, f.start);
    TEST_ASSERT_EQUAL_HEX16(0, f.wait);
    TEST_ASSERT_EQUAL_HEX16(0x00F0u, f.end);
    /* the hub already sends 1..2 (the card had 3..8): they count first for K and nothing starts at once */
    mcast_enc_fallback(0x00FFu, 0x00FCu, 4, 0, &f);
    TEST_ASSERT_EQUAL_HEX16(0, f.start);
    TEST_ASSERT_EQUAL_HEX16(0x000Cu, f.wait);
    TEST_ASSERT_EQUAL_HEX16(0x00F0u, f.end);
    /* streams the hub sent before are never ended, even beyond K */
    mcast_enc_fallback(0x003Fu, 0x0030u, 2, 0, &f);
    TEST_ASSERT_EQUAL_HEX16(0, f.start | f.wait);
    TEST_ASSERT_EQUAL_HEX16(0x0030u, f.end);
    /* taken outside the hub's streams is ignored */
    mcast_enc_fallback(0x000Fu, 0xFF00u, 4, 1, &f);
    TEST_ASSERT_EQUAL_HEX16(0, f.start | f.wait | f.end);
    /* stream order with gaps: the broadcasts' copies first */
    mcast_enc_fallback(0x0F05u, 0x0F05u, 3, 2, &f);
    TEST_ASSERT_EQUAL_HEX16(0x0005u, f.start);
    TEST_ASSERT_EQUAL_HEX16(0x0100u, f.wait);
    TEST_ASSERT_EQUAL_HEX16(0x0E00u, f.end);
}

/* The state after the loss with the fallback, then the card back mid-film: it takes the ended streams AND the waiting
 * ones (not on air), and the mask it is asked to encode holds every one of them. */
static void test_fallback_then_back_asks_the_card(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 0xf820, 1, T0);
    run(&e, ALL16, NP_ENCSRC_PLAN, true, false, 4, T0);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
    /* 04:09:42 the card's link goes down: LOST, laptop input on but absent: the hub takes 1..8 */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0xf820, 1, T0 + 1000u));
    np_encsrc_in_t in;
    mcast_enc_rule_in(&e, ALL16, 0x00FFu, ALL16, 4, true, false, 0, NP_ENCSRC_LOST, &in);
    mcast_enc_rule_off_air(&in, 0x00FFu); /* LOST: changes nothing */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_ENCODER, in.now[1]);
    np_encsrc_t r;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &r));
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, r.hub);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, r.ended);
    const uint16_t was_card = e.card;
    mcast_enc_apply(&e, &r, T0 + 1000u);
    mcast_enc_fallback_t f;
    mcast_enc_fallback(r.hub, (uint16_t)(was_card & r.hub), 4, 1, &f);
    mcast_enc_fallback_end(&e, f.end);
    TEST_ASSERT_EQUAL_HEX16(0xFFF0u, e.ended);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_OFF, e.s[4].source);
    char line[MCAST_ENC_LOG_CAP];
    mcast_enc_line(&e, 0x00FFu, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s1 hub s2 hub s3 hub s4 hub s5 ended s6 ended s7 ended s8 ended s9 ended s10 ended s11 "
                             "ended s12 ended s13 ended s14 ended s15 ended s16 ended",
                             line);
    /* 04:09:46 the card is back (a new boot) during the film: BACK, idle roles; s2..s4 wait (shed, off the air) */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0xe503, 1, T0 + 4000u));
    mcast_enc_rule_in(&e, ALL16, 0x00FFu, ALL16, 4, true, false, 0, NP_ENCSRC_BACK, &in);
    np_encsrc_t without;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &without));
    TEST_ASSERT_EQUAL_HEX16(0xFFF0u, without.encoder); /* without off_air the waiting ones would stay the hub's */
    mcast_enc_rule_off_air(&in, 0x000Eu);
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &r));
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, r.encoder);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, r.hub); /* on air: stays the hub's until the next plan */
    TEST_ASSERT_EQUAL_HEX16(0, r.ended);
    mcast_enc_apply(&e, &r, T0 + 4000u);
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, e.card);
    /* the card's streams resumed (enc_resume: not paused), every channel there: the mask asked of the card */
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, mcast_enc_asked(e.card, ALL16, ALL16));
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, mcast_enc_asked(e.card, 0xFF01u, ALL16)); /* still paused: not asked */
    TEST_ASSERT_EQUAL_HEX16(0, mcast_enc_asked(0, ALL16, ALL16)); /* after a loss: nothing */
}

/* bench-47's deadlock: asked ff00, the card encoded, but the hub's sender (overloaded) took its inbox 1.3 s late: 160
 * frames dropped in the inbox, 72 too old to place (unmapped), the 300 ms timeout fired. The sender's own stall and its
 * own inbox drops are excused; a card that really sends nothing is still lost 300 ms after the stall. */
static void test_hub_stall_is_no_card_loss(void)
{
    mcast_enc_t e;
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 0xe503, 1, T0);
    run(&e, 0xFF00u, NP_ENCSRC_PLAN, false, false, 4, T0);
    const uint32_t a = T0 + 1000u;
    for (uint32_t t = T0; t <= a; t += 20u) {
        mcast_enc_look(&e, t);
    }
    mcast_enc_sound(&e, 0xFF00u, a); /* asked ff00 during the film */
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, a));
    /* the sender stalls 1280 ms (its own encodes behind real time): no look, no frames taken */
    const uint32_t b = a + 1280u;
    mcast_enc_look(&e, b); /* the gap: excused */
    TEST_ASSERT_EQUAL_UINT32(1, e.excuses);
    for (int i = 8; i < 16; i++) {
        mcast_enc_frame(&e, i, MCAST_ENC_FRAME_UNMAPPED, false, b); /* too old for the 320 ms history */
    }
    TEST_ASSERT_FALSE(mcast_enc_tick(&e, b)); /* no loss: the 300 ms count from the stall's end */
    TEST_ASSERT_TRUE(e.adopted);
    /* the sender keeps up again: the card's frames are usable */
    for (uint32_t t = b + 20u; t <= b + 1000u; t += 20u) {
        mcast_enc_look(&e, t);
        for (int i = 8; i < 16; i++) {
            mcast_enc_frame(&e, i, MCAST_ENC_FRAME_QUEUED, false, t);
        }
        TEST_ASSERT_FALSE(mcast_enc_tick(&e, t));
    }
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[8].health);
    /* the card stops sending; the hub's inbox was full once (its own drops): excused too; then a card that really
     * sends nothing is lost 300 ms after the excuse, the sender looking at its normal pace */
    const uint32_t c = b + 1000u;
    for (uint32_t t = c + 20u; t <= c + 540u; t += 20u) {
        mcast_enc_look(&e, t);
        if (t == c + 240u) {
            mcast_enc_excuse(&e, t);
        }
        TEST_ASSERT_FALSE(mcast_enc_tick(&e, t)); /* c + 320 would be the loss without the excuse */
    }
    TEST_ASSERT_EQUAL_UINT32(2, e.excuses);
    TEST_ASSERT_TRUE(mcast_enc_tick(&e, c + 541u));
    TEST_ASSERT_EQUAL_UINT32(1, e.losses);
    /* without the excuse the stall itself was the loss (what bench-47 saw) */
    mcast_enc_t old;
    mcast_enc_init(&old, 300);
    old.registered = true;
    (void)mcast_enc_link(&old, true, 0xe503, 1, T0);
    run(&old, 0xFF00u, NP_ENCSRC_PLAN, false, false, 4, T0);
    mcast_enc_sound(&old, 0xFF00u, a);
    TEST_ASSERT_TRUE(mcast_enc_tick(&old, b));
    /* the sender's normal pace (every pass within MCAST_ENC_LOOK_GAP_MS) excuses nothing */
    mcast_enc_t q;
    mcast_enc_init(&q, 300);
    for (uint32_t t = T0; t <= T0 + 2000u; t += MCAST_ENC_LOOK_GAP_MS) {
        mcast_enc_look(&q, t);
    }
    TEST_ASSERT_EQUAL_UINT32(0, q.excuses);
}

/* ---- bench-b2 (2026-10-26): the hand-back mid-film and the adoption's grace ---- */

/* The hub's side of the hand-back tests: the streams it sends (on air) and those that wait (shed). */
typedef struct {
    uint16_t on_air;
    uint16_t wait;
} hub_t;

/* net_mcast's enc_moment on the bench-b2 setup (kit_one_s31_16: the hub has feeds for 1..8, the card for all 16, no
 * laptop, K 8): the rule (BACK: the waiting streams count as off the air), apply at now, then a LOST's fallback (one
 * starts unless the hub already sends one, the others wait) or a BACK's hand-back. */
static void moment(mcast_enc_t *e, hub_t *h, uint8_t mo, uint32_t now)
{
    mcast_enc_handback_moment(e, mo);
    np_encsrc_in_t in;
    mcast_enc_rule_in(e, ALL16, 0x00FFu, ALL16, 8, false, false, 0, mo, &in);
    mcast_enc_rule_off_air(&in, h->wait);
    np_encsrc_t r;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &r));
    const uint16_t was_card = e->card;
    mcast_enc_apply(e, &r, now);
    h->wait &= (uint16_t)~r.encoder; /* the card took them (enc_resume) */
    if (mo == NP_ENCSRC_LOST) {
        mcast_enc_fallback_t f;
        mcast_enc_fallback(r.hub, (uint16_t)(was_card & r.hub), 8, (h->on_air & r.hub) ? 0u : 1u, &f);
        mcast_enc_fallback_end(e, f.end);
        mcast_enc_fallback_taken(e, (uint16_t)(f.start | f.wait));
        h->on_air |= f.start;
        h->wait |= f.wait;
    } else if (mo == NP_ENCSRC_BACK) {
        (void)mcast_enc_handback_begin(e, h->on_air, ALL16, now);
    }
}

/* The card's frames of every stream it is asked for at t; a handing stream's first one hands it back (enc_frame_in). */
static void card_frames(mcast_enc_t *e, hub_t *h, uint32_t t)
{
    const uint16_t asked = mcast_enc_asked((uint16_t)(e->card | e->handing), (uint16_t)~h->wait, ALL16);
    for (int i = 0; i < MCAST_ENC_STREAMS; i++) {
        if (!(asked & (1u << i))) {
            continue;
        }
        if (mcast_enc_handback_frame(e, i, t)) {
            h->on_air &= (uint16_t)~(1u << i); /* the hub encodes it no more */
        }
        mcast_enc_frame(e, i, MCAST_ENC_FRAME_QUEUED, false, t);
    }
}

/* One pass of the sender as enc_poll: the sound (the asked mask while the film plays), then the tick. */
static bool poll(mcast_enc_t *e, const hub_t *h, uint32_t t)
{
    mcast_enc_sound(e, mcast_enc_asked((uint16_t)(e->card | e->handing), (uint16_t)~h->wait, ALL16), t);
    return mcast_enc_tick(e, t);
}

/* Reset 1 (05:01:56): the card back after 2.0 s took the idle roles, the hub kept s1 for the rest of the film (7.2 ms
 * per frame on core 1, the audio task behind real time). Now s1 is asked of the card at the BACK and is the card's
 * from its first frame: the hub encodes nothing again. */
static void test_handback_mid_film(void)
{
    mcast_enc_t e;
    hub_t h = {0};
    mcast_enc_init(&e, 300);
    e.registered = true;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x7897, 1, T0));
    moment(&e, &h, NP_ENCSRC_PLAN, T0);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
    for (uint32_t t = T0 + 20u; t <= T0 + 1000u; t += 20u) {
        card_frames(&e, &h, t);
        TEST_ASSERT_FALSE(poll(&e, &h, t));
    }
    /* the encoder kit resets mid-film */
    const uint32_t l = T0 + 1003u;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x7897, 1, l));
    moment(&e, &h, NP_ENCSRC_LOST, l);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, h.on_air); /* s1 now */
    TEST_ASSERT_EQUAL_HEX16(0x00FEu, h.wait);   /* s2..s8 wait */
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, e.ended);
    TEST_ASSERT_EQUAL_HEX16(0x00FFu, e.fb_taken);
    TEST_ASSERT_FALSE(poll(&e, &h, l + 10u));
    /* back 2.0 s later (a new boot): BACK, idle roles: 2..16 to the card, s1 asked of it while the hub sends it */
    const uint32_t u = l + 2000u;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x6b3b, 1, u));
    moment(&e, &h, NP_ENCSRC_BACK, u);
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, e.card);
    TEST_ASSERT_EQUAL_HEX16(0, e.ended);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, e.handing);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, e.fb_taken);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[0].source); /* the hub's until the card's first frame */
    TEST_ASSERT_EQUAL_HEX16(ALL16, mcast_enc_asked((uint16_t)(e.card | e.handing), ALL16, ALL16));
    TEST_ASSERT_EQUAL_HEX16(0, mcast_enc_handback_begin(&e, 0x0001u, ALL16, u + 5u)); /* asked once */
    TEST_ASSERT_FALSE(mcast_enc_handback_frame(&e, 1, u + 5u));                        /* s2 is not handing */
    TEST_ASSERT_FALSE(poll(&e, &h, u + 20u));
    /* the card's first frames (its budget later): s1 is the card's from its first one, the hub stops */
    card_frames(&e, &h, u + 60u);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
    TEST_ASSERT_EQUAL_HEX16(0, e.handing);
    TEST_ASSERT_EQUAL_HEX16(0, e.fb_taken);
    TEST_ASSERT_EQUAL_HEX16(0, h.on_air); /* the hub encodes nothing again */
    TEST_ASSERT_EQUAL_UINT32(1, e.handbacks);
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_ENCODER, e.s[0].source);
    for (uint32_t t = u + 80u; t <= u + 3000u; t += 20u) {
        card_frames(&e, &h, t);
        TEST_ASSERT_FALSE(poll(&e, &h, t));
    }
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_OK, e.s[0].health);
    char line[MCAST_ENC_LOG_CAP];
    mcast_enc_line(&e, 0x0003u, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s1 encoder s2 encoder", line);
    /* a plan (the next film) ends any fallback: nothing left to hand back */
    e.fb_taken = 0x0003u;
    e.handing = 0x0001u;
    mcast_enc_handback_moment(&e, NP_ENCSRC_PLAN);
    TEST_ASSERT_EQUAL_HEX16(0, e.fb_taken | e.handing);
    /* the idle-roles-only rule stays for everything else: a stream the hub sends that the fallback did not take is
     * never asked of the card */
    e.card = 0xFFFEu;
    e.s[0].source = NP_LAPTOP_SRC_HUB;
    TEST_ASSERT_EQUAL_HEX16(0, mcast_enc_handback_begin(&e, 0x0001u, ALL16, u + 4000u));
    /* nor one the card has no channel for */
    e.fb_taken = 0x0001u;
    TEST_ASSERT_EQUAL_HEX16(0, mcast_enc_handback_begin(&e, 0x0001u, 0xFFFEu, u + 4000u));
}

/* Reset 2 (05:06:26): the card adopted at 1216617 was called gone at 1216707 ("no frames from the encoder card") and
 * stayed out for the rest of the film. enc_moment stamped the adoption with its own clock, read after enc_poll's: the
 * poll's tick then saw last_ok_ms 1 ms after its now and the unsigned difference (about 49 days) was over 300 ms. Now
 * a reference after now counts as now, every adoption restarts the card's and each card stream's timeout, and a card
 * that really sends nothing is still lost 300 ms after its adoption. */
static void test_adoption_restarts_the_timers(void)
{
    mcast_enc_t e;
    hub_t h = {0};
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 0x7897, 1, T0);
    moment(&e, &h, NP_ENCSRC_PLAN, T0);
    for (uint32_t t = T0 + 20u; t <= T0 + 1000u; t += 20u) {
        card_frames(&e, &h, t);
        TEST_ASSERT_FALSE(poll(&e, &h, t));
    }
    const uint32_t l = T0 + 1003u; /* the card's last frame was at T0 + 1000 */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x7897, 1, l));
    moment(&e, &h, NP_ENCSRC_LOST, l + 10u);
    TEST_ASSERT_FALSE(poll(&e, &h, l + 20u));
    /* 1.6 s later the link is up again: adopted at the poll's u, the BACK's apply at u + 1 (its own clock) */
    const uint32_t u = l + 1597u;
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x6b3b, 1, u));
    TEST_ASSERT_EQUAL_UINT32(u, e.adopted_ms);
    TEST_ASSERT_EQUAL_UINT32(u, e.last_ok_ms);
    moment(&e, &h, NP_ENCSRC_BACK, u + 1u);
    TEST_ASSERT_EQUAL_UINT32(u + 1u, e.last_ok_ms);
    TEST_ASSERT_FALSE(poll(&e, &h, u));       /* the same pass, its older now: was the false loss */
    TEST_ASSERT_FALSE(poll(&e, &h, u + 90u)); /* bench-b2's "fallback (no frames ...)" came here */
    TEST_ASSERT_TRUE(e.adopted);
    for (int i = 1; i < MCAST_ENC_STREAMS; i++) {
        TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_HEALTH_WAITING, e.s[i].health); /* waiting, not missing */
    }
    /* the card really sends nothing: lost 300 ms after the BACK's stamp, not before */
    TEST_ASSERT_FALSE(poll(&e, &h, u + 301u));
    TEST_ASSERT_TRUE(poll(&e, &h, u + 302u));
    TEST_ASSERT_EQUAL_UINT32(2, e.losses);
    TEST_ASSERT_TRUE(e.stalled);
    /* with frames: the first ones within the grace keep the card; then 300 ms without any is a loss */
    mcast_enc_t g;
    hub_t gh = {0};
    mcast_enc_init(&g, 300);
    g.registered = true;
    (void)mcast_enc_link(&g, true, 0x7897, 1, T0);
    moment(&g, &gh, NP_ENCSRC_PLAN, T0);
    card_frames(&g, &gh, T0 + 20u);
    TEST_ASSERT_FALSE(poll(&g, &gh, T0 + 20u));
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&g, false, 0x7897, 1, T0 + 30u));
    moment(&g, &gh, NP_ENCSRC_LOST, T0 + 30u);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&g, true, 0x6b3b, 1, T0 + 5000u));
    moment(&g, &gh, NP_ENCSRC_BACK, T0 + 5000u);
    TEST_ASSERT_FALSE(poll(&g, &gh, T0 + 5250u));
    card_frames(&g, &gh, T0 + 5280u);
    TEST_ASSERT_FALSE(poll(&g, &gh, T0 + 5550u));
    TEST_ASSERT_FALSE(poll(&g, &gh, T0 + 5580u));
    TEST_ASSERT_TRUE(poll(&g, &gh, T0 + 5581u)); /* 301 ms after its last frame */
    /* a retry's adoption (nothing plays) restarts the timers as well */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_retry(&g, true, T0 + 7581u));
    TEST_ASSERT_EQUAL_UINT32(T0 + 7581u, g.adopted_ms);
    TEST_ASSERT_EQUAL_UINT32(T0 + 7581u, g.last_ok_ms);
}

/* Two resets in one film: each loss takes the card's streams back (s1 at once, 2..8 wait), each return hands them all
 * to the card again, no false loss in between, and the hub encodes nothing after each hand-back. */
static void test_two_resets_in_one_film(void)
{
    mcast_enc_t e;
    hub_t h = {0};
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 0x1111, 1, T0);
    moment(&e, &h, NP_ENCSRC_PLAN, T0);
    uint32_t t = T0;
    const uint16_t boots[3] = {0x1111, 0x2222, 0x3333};
    for (int n = 0; n < 2; n++) {
        for (const uint32_t end = t + 1000u; t < end;) {
            t += 20u;
            card_frames(&e, &h, t);
            TEST_ASSERT_FALSE(poll(&e, &h, t));
        }
        TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
        TEST_ASSERT_EQUAL_HEX16(0, h.on_air);
        t += 3u;
        TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, boots[n], 1, t));
        moment(&e, &h, NP_ENCSRC_LOST, t);
        TEST_ASSERT_EQUAL_HEX16(0x0001u, h.on_air); /* s1 at once, also at the second loss (the hub sent nothing) */
        TEST_ASSERT_EQUAL_HEX16(0x00FEu, h.wait);
        for (const uint32_t end = t + 1500u; t < end;) {
            t += 20u;
            TEST_ASSERT_FALSE(poll(&e, &h, t)); /* lost: no timeout while the card is gone */
        }
        /* the card's own boot: a down report with the new boot_id, then up (bench-b2: 1216582, 1216598) */
        TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_NONE, mcast_enc_link(&e, false, boots[n + 1], 0, t));
        t += 16u;
        TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, boots[n + 1], 1, t));
        moment(&e, &h, NP_ENCSRC_BACK, t + 1u);
        TEST_ASSERT_EQUAL_HEX16(0x0001u, e.handing);
        TEST_ASSERT_FALSE(poll(&e, &h, t));
        for (const uint32_t end = t + 100u; t < end;) { /* the card's first frames come after its budget */
            t += 20u;
            TEST_ASSERT_FALSE(poll(&e, &h, t));
        }
    }
    for (const uint32_t end = t + 2000u; t < end;) {
        t += 20u;
        card_frames(&e, &h, t);
        TEST_ASSERT_FALSE(poll(&e, &h, t));
    }
    TEST_ASSERT_TRUE(e.adopted);
    TEST_ASSERT_EQUAL_HEX16(ALL16, e.card);
    TEST_ASSERT_EQUAL_HEX16(0, h.on_air | h.wait);
    TEST_ASSERT_EQUAL_UINT32(2, e.handbacks);
    TEST_ASSERT_EQUAL_UINT32(2, e.losses); /* the two resets, nothing else */
    TEST_ASSERT_EQUAL_UINT32(0, e.handback_fails);
}

/* A hand-back that gets no card frame of its stream within MCAST_ENC_HANDBACK_MS fails: the hub keeps the stream and
 * the card is asked no more (asked again at the next return); a loss during a hand-back ends it too. */
static void test_handback_without_frames_fails(void)
{
    mcast_enc_t e;
    hub_t h = {0};
    mcast_enc_init(&e, 300);
    e.registered = true;
    (void)mcast_enc_link(&e, true, 0x1111, 1, T0);
    moment(&e, &h, NP_ENCSRC_PLAN, T0);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x1111, 1, T0 + 100u));
    moment(&e, &h, NP_ENCSRC_LOST, T0 + 100u);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x2222, 1, T0 + 2000u));
    moment(&e, &h, NP_ENCSRC_BACK, T0 + 2000u);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, e.handing);
    TEST_ASSERT_EQUAL_HEX16(0, mcast_enc_handback_expire(&e, T0 + 3000u));
    TEST_ASSERT_EQUAL_HEX16(0x0001u, mcast_enc_handback_expire(&e, T0 + 3001u));
    TEST_ASSERT_EQUAL_HEX16(0, e.handing);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, e.fb_taken); /* still the fallback's: the next return asks again */
    TEST_ASSERT_EQUAL_UINT32(1, e.handback_fails);
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, mcast_enc_asked((uint16_t)(e.card | e.handing), ALL16, ALL16));
    TEST_ASSERT_FALSE(mcast_enc_handback_frame(&e, 0, T0 + 3010u)); /* a late frame of it changes nothing */
    TEST_ASSERT_EQUAL_UINT8(NP_LAPTOP_SRC_HUB, e.s[0].source);
    /* lost and back: asked again; lost during the hand-back: it ends, s1 stays the fallback's */
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x2222, 1, T0 + 4000u));
    moment(&e, &h, NP_ENCSRC_LOST, T0 + 4000u);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_ADOPT, mcast_enc_link(&e, true, 0x3333, 1, T0 + 6000u));
    moment(&e, &h, NP_ENCSRC_BACK, T0 + 6000u);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, e.handing);
    TEST_ASSERT_EQUAL_INT(MCAST_ENC_LINK_LOSE, mcast_enc_link(&e, false, 0x3333, 1, T0 + 6100u));
    moment(&e, &h, NP_ENCSRC_LOST, T0 + 6100u);
    TEST_ASSERT_EQUAL_HEX16(0, e.handing);
    TEST_ASSERT_TRUE((e.fb_taken & 0x0001u) != 0);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, h.on_air); /* the hub sent it all along */
}

void run_mcast_encsrc_tests(void)
{
    RUN_TEST(test_registered_card_takes_every_stream_at_a_plan);
    RUN_TEST(test_link_down_is_a_loss_and_the_hub_takes_back);
    RUN_TEST(test_no_frames_for_the_timeout_is_a_loss);
    RUN_TEST(test_restart_late_unmapped_overload_health);
    RUN_TEST(test_adopted_in_silence_stays);
    RUN_TEST(test_wake_takes_the_card_frames);
    RUN_TEST(test_real_loss_then_retry_while_idle);
    RUN_TEST(test_retry_rules);
    RUN_TEST(test_unregister_and_rule_inputs);
    RUN_TEST(test_frame_checks);
    RUN_TEST(test_history_and_due);
    RUN_TEST(test_one_presentation_for_card_and_hub_streams);
    RUN_TEST(test_fallback_plan);
    RUN_TEST(test_fallback_then_back_asks_the_card);
    RUN_TEST(test_hub_stall_is_no_card_loss);
    RUN_TEST(test_handback_mid_film);
    RUN_TEST(test_adoption_restarts_the_timers);
    RUN_TEST(test_two_resets_in_one_film);
    RUN_TEST(test_handback_without_frames_fails);
}
