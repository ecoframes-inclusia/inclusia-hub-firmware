/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_link_sm: the push to one S31, numbered pushes (applied_seq, for status.apply in
 * docs/control-api.md), a new profile arriving at every point of a push (the apply-profile race of
 * the first hub_link), link drops with a request in flight, rejects, retries, and START/STOP requests
 * that arrive while another is in flight. Since 2026-10-24: four broadcasts on one board (Option A) and
 * the channel map (SET_CHAN_MAP first in every push, a new map alone, re-sends after a differing STATUS,
 * an older S31 that does not know it). Since 2026-10-26/28: S31 restarts (link up or down) and the TDM
 * clock pause after them, never after a link blip of a running S31.
 */
#include <string.h>

#include "hub_link_sm.h"
#include "unity.h"

static hub_link_sm_t sm;
static hub_link_sm_input_t in;

static void rig(uint32_t bcast_mask)
{
    hub_link_sm_init(&sm);
    memset(&in, 0, sizeof in);
    in.now_ms = 1000;
    in.profile_seq = 1; /* hub_link_start()'s profile */
    in.bcast_mask = bcast_mask;
    in.want_on_air = true;
}

static hub_link_sm_action_t poll(void)
{
    return hub_link_sm_poll(&sm, &in);
}

static void expect_nothing(void)
{
    TEST_ASSERT_EQUAL_STRING("nothing", hub_link_sm_send_name(poll().what));
}

/* The next request is `what` (for SET_BROADCAST: of broadcast `bcast`) of push `seq`; nothing else is
 * sent while it is in flight. */
static void expect(hub_link_sm_send_t what, int bcast, uint32_t seq)
{
    const hub_link_sm_action_t a = poll();
    TEST_ASSERT_EQUAL_STRING(hub_link_sm_send_name(what), hub_link_sm_send_name(a.what));
    if (what == HUB_LINK_SM_SEND_BROADCAST) {
        TEST_ASSERT_EQUAL_INT(bcast, a.bcast);
    }
    if (what != HUB_LINK_SM_SEND_HELLO) {
        TEST_ASSERT_EQUAL_UINT32(seq, a.seq);
        TEST_ASSERT_TRUE(sm.awaiting);
        expect_nothing();
    }
}

static void expect_ack(hub_link_sm_send_t what, int bcast, uint32_t seq, bool ok)
{
    expect(what, bcast, seq);
    hub_link_sm_ack(&sm, ok);
}

static void connect(void)
{
    hub_link_sm_link_up(&sm);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_HANDSHAKE, sm.state);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_CONFIGURING, sm.state);
}

/* The rest of a push after its broadcasts. */
static void expect_tail(uint32_t seq, hub_link_sm_send_t start_or_stop)
{
    expect_ack(HUB_LINK_SM_SEND_INPUT, -1, seq, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, seq, true);
    expect_ack(start_or_stop, -1, seq, true);
}

static hub_link_sm_push_t push_state(uint32_t seq)
{
    const bool linked = sm.state == HUB_LINK_SM_CONFIGURING || sm.state == HUB_LINK_SM_READY;
    return hub_link_sm_push_state(linked, sm.applied_seq, sm.applied_rejects, seq);
}

static void assert_push(hub_link_sm_push_t want, uint32_t seq)
{
    TEST_ASSERT_EQUAL_STRING(hub_link_sm_push_name(want), hub_link_sm_push_name(push_state(seq)));
}

/* Boards A and B with two broadcasts each, B's being profile broadcasts 1 and 3. */
#define BOARD_B_MASK 0x0Au

/* ------------------------------------------------------------------------- */
/* Handshake and one push                                                     */
/* ------------------------------------------------------------------------- */

static void test_full_push_after_handshake(void)
{
    rig(BOARD_B_MASK);
    expect_nothing(); /* offline */
    assert_push(HUB_LINK_SM_PUSH_WAITING, 1);

    hub_link_sm_link_up(&sm);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    expect_nothing(); /* HELLO every 500 ms */
    in.now_ms += HUB_LINK_SM_HELLO_PERIOD_MS - 1;
    expect_nothing();
    in.now_ms += 1;
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    assert_push(HUB_LINK_SM_PUSH_WAITING, 1);

    hub_link_sm_hello_ack(&sm, true);
    assert_push(HUB_LINK_SM_PUSH_SENDING, 1);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    assert_push(HUB_LINK_SM_PUSH_SENDING, 1);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_seq);
    expect_tail(1, HUB_LINK_SM_SEND_START);

    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);
    TEST_ASSERT_EQUAL_UINT32(0, sm.config_rejects);
    assert_push(HUB_LINK_SM_PUSH_DONE, 1);
    in.now_ms += 60000;
    expect_nothing(); /* READY stays quiet */
}

static void test_board_without_broadcasts(void)
{
    rig(0);
    connect();
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
}

static void test_version_mismatch_keeps_waiting(void)
{
    rig(BOARD_B_MASK);
    hub_link_sm_link_up(&sm);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, false);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_HANDSHAKE, sm.state);
    TEST_ASSERT_TRUE(sm.version_mismatch);
    assert_push(HUB_LINK_SM_PUSH_WAITING, 1);
    in.now_ms += HUB_LINK_SM_HELLO_PERIOD_MS;
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0); /* keeps asking: the S31 may be updated meanwhile */

    /* The session's own check says the same; a new link starts clean. */
    hub_link_sm_version_mismatch(&sm);
    hub_link_sm_link_down(&sm);
    TEST_ASSERT_TRUE(sm.version_mismatch);
    hub_link_sm_link_up(&sm);
    TEST_ASSERT_FALSE(sm.version_mismatch);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
}

/* ------------------------------------------------------------------------- */
/* A new profile at every point of a push (the apply-profile race)            */
/* ------------------------------------------------------------------------- */

static void test_apply_while_ready_pushes_again(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);

    in.profile_seq = 2;
    assert_push(HUB_LINK_SM_PUSH_SENDING, 2); /* READY and linked: starts at the next poll */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_CONFIGURING, sm.state);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(2, sm.applied_seq);
    assert_push(HUB_LINK_SM_PUSH_DONE, 2);
    assert_push(HUB_LINK_SM_PUSH_DONE, 1); /* a newer push counts */
}

static void test_apply_mid_push_restarts_after_request_in_flight(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 3, 1);

    /* The operator applies a profile that moves broadcast 3 to board A and broadcast 2 to B. */
    in.profile_seq = 2;
    in.bcast_mask = 0x06;
    expect_nothing(); /* still waiting for the ACK of the request in flight */
    assert_push(HUB_LINK_SM_PUSH_SENDING, 2);
    hub_link_sm_ack(&sm, true);

    /* Push 1 never finished: push 2 starts over with push 2's broadcasts. */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 2, 2, true);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_seq);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(2, sm.applied_seq);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    expect_nothing();
}

static void test_apply_at_each_step(void)
{
    /* Whatever request is in flight when push 2 arrives, the board ends with all of push 2. */
    static const int steps_before = 5; /* 2 broadcasts, input, mode, start */
    for (int k = 0; k < steps_before; k++) {
        rig(BOARD_B_MASK);
        connect();
        for (int i = 0; i < k; i++) {
            TEST_ASSERT_NOT_EQUAL(HUB_LINK_SM_SEND_NONE, poll().what);
            hub_link_sm_ack(&sm, true);
        }
        TEST_ASSERT_NOT_EQUAL(HUB_LINK_SM_SEND_NONE, poll().what);
        in.profile_seq = 2;
        hub_link_sm_ack(&sm, true);
        /* Only the last request completes push 1. */
        TEST_ASSERT_EQUAL_UINT32(k == steps_before - 1 ? 1u : 0u, sm.applied_seq);
        expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
        expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
        expect_tail(2, HUB_LINK_SM_SEND_START);
        TEST_ASSERT_EQUAL_UINT32(2, sm.applied_seq);
    }
}

static void test_stale_request_is_not_sent(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
    /* hub_link finds profile 2 when it builds the request for push 1: it sends nothing. */
    in.profile_seq = 2;
    hub_link_sm_send_failed(&sm, in.now_ms);
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 2); /* at once: a new push does not wait for the retry */
}

static void test_several_applies_report_the_last(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
    in.profile_seq = 2;
    in.profile_seq = 3;
    in.profile_seq = 4;
    hub_link_sm_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 4, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 4, true);
    expect_tail(4, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(4, sm.applied_seq);
    assert_push(HUB_LINK_SM_PUSH_DONE, 2); /* 2 and 3 were replaced: they read as done with 4 */
    assert_push(HUB_LINK_SM_PUSH_DONE, 3);
    assert_push(HUB_LINK_SM_PUSH_DONE, 4);
}

/* ------------------------------------------------------------------------- */
/* Rejects, missing ACKs, link drops                                          */
/* ------------------------------------------------------------------------- */

static void test_rejects_count_per_push(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, false); /* e.g. an unknown preset */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);  /* the push goes on */
    expect_ack(HUB_LINK_SM_SEND_INPUT, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, 1, false);
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(2, sm.applied_rejects);
    TEST_ASSERT_EQUAL_UINT32(2, sm.config_rejects);
    assert_push(HUB_LINK_SM_PUSH_REJECTED, 1);

    in.profile_seq = 2;
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);
    TEST_ASSERT_EQUAL_UINT32(2, sm.config_rejects); /* all time */
    assert_push(HUB_LINK_SM_PUSH_DONE, 2);
}

static void test_missing_ack_resends_after_retry(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 3, 1);
    hub_link_sm_ack_failed(&sm, in.now_ms);
    TEST_ASSERT_FALSE(sm.awaiting);
    in.now_ms += HUB_LINK_SM_RETRY_MS - 1;
    expect_nothing();
    in.now_ms += 1;
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true); /* the same request again */
    expect(HUB_LINK_SM_SEND_INPUT, -1, 1);
    hub_link_sm_send_failed(&sm, in.now_ms); /* could not even be queued */
    expect_nothing();
    in.now_ms += HUB_LINK_SM_RETRY_MS;
    expect_ack(HUB_LINK_SM_SEND_INPUT, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(0, sm.config_rejects);
}

static void test_busy_session_waits(void)
{
    rig(BOARD_B_MASK);
    connect();
    in.busy = true;
    expect_nothing();
    in.busy = false;
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
}

static void test_link_drop_mid_push(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 3, 1);

    hub_link_sm_link_down(&sm);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_OFFLINE, sm.state);
    TEST_ASSERT_TRUE(sm.awaiting); /* the session still owes its answer */
    assert_push(HUB_LINK_SM_PUSH_WAITING, 1);
    expect_nothing();

    /* Back before the old request has failed: nothing new goes out until it has. */
    hub_link_sm_link_up(&sm);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect_nothing();
    assert_push(HUB_LINK_SM_PUSH_SENDING, 1);
    hub_link_sm_ack_failed(&sm, in.now_ms);

    /* A full push from the start, without waiting for the retry. */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
}

static void test_late_reject_after_drop_is_not_the_new_push(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
    hub_link_sm_link_down(&sm);
    hub_link_sm_link_up(&sm);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    hub_link_sm_ack(&sm, false); /* the old request's answer arrives now */
    TEST_ASSERT_EQUAL_UINT32(1, sm.config_rejects);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true); /* sent again: its answer was for the old push */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);
    assert_push(HUB_LINK_SM_PUSH_DONE, 1);
}

static void test_applied_kept_over_link_drop(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    hub_link_sm_link_down(&sm);
    assert_push(HUB_LINK_SM_PUSH_DONE, 1); /* the S31 keeps its settings */
    in.profile_seq = 2;
    assert_push(HUB_LINK_SM_PUSH_WAITING, 2); /* sent when it reconnects */
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    assert_push(HUB_LINK_SM_PUSH_DONE, 2);
}

static void test_stray_events_are_ignored(void)
{
    rig(BOARD_B_MASK);
    hub_link_sm_ack(&sm, false); /* nothing in flight */
    hub_link_sm_ack_failed(&sm, in.now_ms);
    hub_link_sm_hello_ack(&sm, true); /* not in HANDSHAKE */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_OFFLINE, sm.state);
    TEST_ASSERT_EQUAL_UINT32(0, sm.config_rejects);

    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    hub_link_sm_hello_ack(&sm, true);
    hub_link_sm_ack(&sm, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    expect_nothing();
}

/* ------------------------------------------------------------------------- */
/* START / STOP                                                               */
/* ------------------------------------------------------------------------- */

static void ready_with_push_1(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_ack(HUB_LINK_SM_SEND_INPUT, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, 1, true);
}

static void test_on_air_toggle_when_ready(void)
{
    ready_with_push_1();
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);

    in.on_air_seq = 1;
    in.want_on_air = false;
    expect_ack(HUB_LINK_SM_SEND_STOP, -1, 1, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq); /* not a profile push */
    expect_nothing();

    /* Two requests before the manager looks: the last one is sent, once. */
    in.on_air_seq = 3;
    in.want_on_air = true;
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    expect_nothing();

    /* The same request again is sent again (an operator pressing START twice). */
    in.on_air_seq = 4;
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    expect_nothing();
}

static void test_on_air_toggle_while_start_in_flight(void)
{
    ready_with_push_1();
    expect(HUB_LINK_SM_SEND_START, -1, 1);
    in.on_air_seq = 1;
    in.want_on_air = false;
    hub_link_sm_ack(&sm, true);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    expect_ack(HUB_LINK_SM_SEND_STOP, -1, 1, true); /* not lost */
    expect_nothing();
}

static void test_on_air_toggle_mid_push_sends_once(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect(HUB_LINK_SM_SEND_INPUT, -1, 1);
    in.on_air_seq = 1;
    in.want_on_air = false;
    hub_link_sm_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_STOP, -1, 1, true); /* the push ends with what was asked last */
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    expect_nothing();
}

static void test_on_air_while_offline_rides_the_push(void)
{
    rig(BOARD_B_MASK);
    in.on_air_seq = 1;
    in.want_on_air = false;
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_STOP);
    expect_nothing();
}

static void test_new_profile_during_start_only_resend(void)
{
    ready_with_push_1();
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    in.on_air_seq = 1;
    in.want_on_air = false;
    expect(HUB_LINK_SM_SEND_STOP, -1, 1);
    in.profile_seq = 2;
    hub_link_sm_ack(&sm, false); /* a refused STOP is not part of any push */
    TEST_ASSERT_EQUAL_UINT32(1, sm.config_rejects);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_STOP);
    TEST_ASSERT_EQUAL_UINT32(2, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);
    expect_nothing();
}

static void test_start_only_answer_after_reconnect_still_pushes(void)
{
    ready_with_push_1();
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    in.on_air_seq = 1;
    in.want_on_air = false;
    expect(HUB_LINK_SM_SEND_STOP, -1, 1);
    hub_link_sm_link_down(&sm);
    connect();
    hub_link_sm_ack(&sm, true); /* the STOP's answer arrives after the new handshake */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_CONFIGURING, sm.state);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true); /* the full push after every reconnect */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_STOP);
    expect_nothing();
}

/* ------------------------------------------------------------------------- */
/* Four slots per board (Option A, 2026-10-24)                                */
/* ------------------------------------------------------------------------- */

static void test_four_broadcasts_on_one_board(void)
{
    rig(0x0Fu); /* the dev kit's one S31: all four profile broadcasts on board A */
    connect();
    for (int i = 0; i < 4; i++) {
        expect_ack(HUB_LINK_SM_SEND_BROADCAST, i, 1, true);
    }
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    expect_nothing();
}

/* ------------------------------------------------------------------------- */
/* Channel map (SET_CHAN_MAP, 2026-10-24)                                     */
/* ------------------------------------------------------------------------- */

/* Board B linked with the map in every push; push 1 applied, START answered. */
static void ready_with_map(void)
{
    rig(BOARD_B_MASK);
    in.chan_map_seq = 1; /* hub_link_start()'s map: all 37 */
    connect();
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true); /* first, before the broadcasts and START */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(1, sm.chan_map_done_seq);
    expect_nothing();
}

static void test_chan_map_first_in_every_push(void)
{
    ready_with_map();
    in.profile_seq = 2;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(2, sm.applied_seq);

    hub_link_sm_link_down(&sm); /* and after every reconnect */
    connect();
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
}

static void test_new_chan_map_goes_alone(void)
{
    ready_with_map();
    in.chan_map_seq = 2;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state); /* no START: the S31 applies it at its next start */
    TEST_ASSERT_EQUAL_UINT32(2, sm.chan_map_done_seq);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    assert_push(HUB_LINK_SM_PUSH_DONE, 1);
    expect_nothing();
}

static void test_new_chan_map_before_start_stop(void)
{
    ready_with_map();
    in.chan_map_seq = 2;
    in.on_air_seq = 1;
    in.want_on_air = false;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true); /* the map first ... */
    expect_ack(HUB_LINK_SM_SEND_STOP, -1, 1, true);     /* ... then what the operator asked */
    expect_nothing();
}

static void test_new_chan_map_mid_push_follows_it(void)
{
    ready_with_map();
    in.profile_seq = 2;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 2);
    in.chan_map_seq = 2; /* the push does not start over for a map */
    hub_link_sm_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(1, sm.chan_map_done_seq);
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true); /* then the new map alone */
    TEST_ASSERT_EQUAL_UINT32(2, sm.chan_map_done_seq);
    expect_nothing();
}

static void test_new_chan_map_while_map_in_flight(void)
{
    ready_with_map();
    in.chan_map_seq = 2;
    expect(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1);
    in.chan_map_seq = 3;
    hub_link_sm_ack(&sm, true);
    TEST_ASSERT_EQUAL_UINT32(2, sm.chan_map_done_seq);
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    TEST_ASSERT_EQUAL_UINT32(3, sm.chan_map_done_seq);
    expect_nothing();
}

static void test_profile_during_map_alone_pushes_with_map(void)
{
    ready_with_map();
    in.chan_map_seq = 2;
    expect(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1);
    in.profile_seq = 2;
    hub_link_sm_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true); /* the push sends it again: harmless, same map */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(2, sm.applied_seq);
    expect_nothing();
}

static void test_chan_map_unsupported_is_not_a_reject(void)
{
    rig(BOARD_B_MASK);
    in.chan_map_seq = 1;
    connect();
    expect(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1);
    hub_link_sm_ack_unsupported(&sm); /* an older fw-s31-tx, or fw-s31-monitor */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(0, sm.config_rejects);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);
    assert_push(HUB_LINK_SM_PUSH_DONE, 1);
    TEST_ASSERT_TRUE(sm.chan_map_unsupported);

    in.chan_map_seq = 2; /* no more maps to it ... */
    in.status_seq = 5;
    in.status_map_differs = true;
    expect_nothing();
    in.profile_seq = 2; /* ... also not in a push */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);

    hub_link_sm_link_down(&sm); /* until the next handshake (it may run newer firmware then) */
    connect();
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true);
    TEST_ASSERT_FALSE(sm.chan_map_unsupported);
}

static void test_unsupported_other_request_is_a_reject(void)
{
    rig(BOARD_B_MASK);
    connect();
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
    hub_link_sm_ack_unsupported(&sm);
    TEST_ASSERT_EQUAL_UINT32(1, sm.config_rejects);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    assert_push(HUB_LINK_SM_PUSH_REJECTED, 1);
}

static void test_chan_map_refused_counts_and_push_goes_on(void)
{
    rig(BOARD_B_MASK);
    in.chan_map_seq = 1;
    connect();
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, false);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(1, sm.config_rejects);
    assert_push(HUB_LINK_SM_PUSH_REJECTED, 1);
    TEST_ASSERT_EQUAL_UINT32(1, sm.chan_map_done_seq); /* not sent again and again */
    expect_nothing();
}

static void test_chan_map_no_ack_is_resent(void)
{
    rig(BOARD_B_MASK);
    in.chan_map_seq = 1;
    connect();
    expect(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1);
    hub_link_sm_ack_failed(&sm, in.now_ms);
    expect_nothing();
    in.now_ms += HUB_LINK_SM_RETRY_MS;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
}

static void test_differing_status_resends_a_few_times(void)
{
    ready_with_map();
    in.status_seq = 0; /* the count when the map was answered */
    in.status_map_differs = true;
    expect_nothing(); /* that STATUS may be older than the map */

    for (uint32_t k = 1; k <= HUB_LINK_SM_CHAN_MAP_RESENDS; k++) {
        in.status_seq++; /* a newer STATUS still shows another map, none pending */
        expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
        TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
        in.status_seq++;
        in.now_ms += HUB_LINK_SM_CHAN_MAP_RECHECK_MS - 1;
        expect_nothing(); /* not before RECHECK_MS */
        in.now_ms += 1;
    }
    in.status_seq++;
    in.now_ms += 60000;
    expect_nothing(); /* given up for this map (the status shows the S31's map and HCI status) */
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);

    in.chan_map_seq = 2; /* a new map is sent, and may be re-sent again */
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    expect_nothing(); /* the STATUS counted with the ACK still shows the old map */
    in.status_seq++;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    TEST_ASSERT_EQUAL_UINT32(1, sm.chan_map_resends);
}

static void test_matching_status_sends_nothing(void)
{
    ready_with_map();
    in.status_seq = 7;
    in.status_map_differs = false; /* in use, or pending for the next start */
    in.now_ms += 60000;
    expect_nothing();
}

static void test_no_map_without_chan_map_seq(void)
{
    rig(BOARD_B_MASK); /* chan_map_seq 0 */
    connect();
    in.status_seq = 3;
    in.status_map_differs = true;
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    in.status_seq = 4;
    in.now_ms += 60000;
    expect_nothing();
}

static void test_chan_map_answer_after_reconnect(void)
{
    ready_with_map();
    in.chan_map_seq = 2;
    expect(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1);
    hub_link_sm_link_down(&sm);
    connect();
    hub_link_sm_ack(&sm, true); /* the map's answer after the new handshake: the full push follows */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_CONFIGURING, sm.state);
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    expect_nothing();
}

/* ------------------------------------------------------------------------- */
/* S31 restart while the link stays up (added 2026-10-26)                     */
/* ------------------------------------------------------------------------- */

#define BOOT      HUB_LINK_SM_EVT_S31_BOOT
#define BT_ASSERT HUB_LINK_SM_EVT_S31_BT_ASSERT

/* Push 1 applied and on air; the boot event of the S31's link up came and was only noted. */
static void ready_on_air(void)
{
    rig(BOARD_B_MASK);
    connect();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 100));
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(1, sm.applied_seq);
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);
}

/* HELLO, then the whole of push `seq` once more. */
static void expect_handshake_and_push(uint32_t seq)
{
    TEST_ASSERT_EQUAL(HUB_LINK_SM_HANDSHAKE, sm.state);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, seq, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, seq, true);
    expect_tail(seq, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(seq, sm.applied_seq);
    expect_nothing();
}

static void test_boot_event_while_ready_pushes_again(void)
{
    ready_on_air();
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 150000, in.now_ms));
    expect_nothing();

    /* bench 2026-10-26: an RTS reset, back on air in 1.9 s, the link never went down */
    in.now_ms += 2000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    TEST_ASSERT_TRUE(sm.link_up);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
    expect_handshake_and_push(1);

    /* Its first STATUS after the reboot only sets the base: no second push. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 1600, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 3, 2600, in.now_ms + 1000));
    expect_nothing();
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
}

static void test_boot_event_of_the_link_up_is_only_noted(void)
{
    /* During the handshake and the push, within the grace: nothing restarts. */
    rig(BOARD_B_MASK);
    connect();
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE,
                      hub_link_sm_event(&sm, BOOT, in.now_ms + HUB_LINK_SM_BOOT_EVENT_GRACE_MS));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_CONFIGURING, sm.state);
    hub_link_sm_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);

    /* Only one is expected: the next one is a restart. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms + 6000));
    expect_handshake_and_push(1);

    /* An S31 that did not see the link drop sends none; one after the grace is a restart. */
    rig(BOARD_B_MASK);
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    in.now_ms += HUB_LINK_SM_BOOT_EVENT_GRACE_MS + 1;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect_handshake_and_push(1);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
}

static void test_uptime_backwards_pushes_again(void)
{
    ready_on_air();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 100000, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 101000, in.now_ms + 1000));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 5, in.now_ms + 1500)); /* same STATUS */
    expect_nothing();

    in.now_ms += 3000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_UPTIME, hub_link_sm_status(&sm, 3, 1500, in.now_ms));
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(1500, sm.uptime_ms); /* the new base */
    expect_handshake_and_push(1);

    /* Its boot event, after the STATUS: the same restart, only noted. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 100));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 4, 2500, in.now_ms + 1000));
    expect_nothing();
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
}

static void test_boot_event_and_new_status_in_one_poll(void)
{
    /* hub_link feeds the STATUS before the events: the first STATUS of the new boot finds the restart,
     * the boot event of the same poll is the expected one. */
    ready_on_air();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 100000, in.now_ms));
    in.now_ms += 3000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_UPTIME, hub_link_sm_status(&sm, 2, 900, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect_handshake_and_push(1);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);

    /* A STATUS of the old boot read in the poll of the boot event only sets the base. */
    ready_on_air();
    in.now_ms += 3000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 100000, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 1200, in.now_ms + 300));
    expect_handshake_and_push(1);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
}

static void test_normal_status_never_pushes(void)
{
    ready_on_air();
    uint32_t up = 5000;
    for (uint32_t seq = 1; seq <= 600; seq++) {
        in.now_ms += 1000;
        TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, seq, up, in.now_ms));
        expect_nothing();
        up += seq % 7 == 0 ? 0 : 1000; /* a repeated uptime is not backwards */
    }
    /* The 32-bit uptime wraps after 49.7 days: no restart. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 601, 0xFFFFFC00u, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 602, 600, in.now_ms + 1000));
    expect_nothing();
    /* Other events change nothing. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, 0x8200, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, 0x0101, in.now_ms));
    expect_nothing();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(0, sm.bt_asserts);
}

static void test_second_restart_during_the_push_ends_in_one_push(void)
{
    ready_on_air();
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 3, 1);

    /* It crashes again with SET_BROADCAST 3 in flight. */
    in.now_ms += 1500;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_HANDSHAKE, sm.state);
    TEST_ASSERT_TRUE(sm.awaiting); /* the session still owes its answer */
    hub_link_sm_ack(&sm, true);    /* the rebooted S31 answers the retransmission */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_HANDSHAKE, sm.state);
    expect_handshake_and_push(1); /* from the first request, once */
    TEST_ASSERT_EQUAL_UINT32(2, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(0, sm.applied_rejects);

    /* The same with the uptime: a third restart while the next push is at SET_INPUT. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 4000, in.now_ms));
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 2000, in.now_ms)); /* the base */
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect(HUB_LINK_SM_SEND_INPUT, -1, 1);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_UPTIME, hub_link_sm_status(&sm, 3, 700, in.now_ms + 1000));
    hub_link_sm_ack_failed(&sm, in.now_ms + 1000); /* the old S31 never answered */
    expect_handshake_and_push(1);
    TEST_ASSERT_EQUAL_UINT32(4, sm.s31_restarts);
}

static void test_restart_with_a_new_profile_pushes_the_new_one(void)
{
    ready_on_air();
    in.now_ms += 60000;
    in.profile_seq = 2;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect_handshake_and_push(2);
}

static void test_bt_assert_is_counted_not_a_link_error(void)
{
    ready_on_air();
    in.now_ms += 60000;
    /* The S31 sends its boot event and then 0x8103 after a controller assert. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BT_ASSERT, in.now_ms));
    TEST_ASSERT_EQUAL_UINT32(1, sm.bt_asserts);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(0, sm.config_rejects);
    expect_handshake_and_push(1);

    /* Alone (e.g. at a link up after a hub reboot): counted, nothing else. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BT_ASSERT, in.now_ms + 10));
    TEST_ASSERT_EQUAL_UINT32(2, sm.bt_asserts);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
    TEST_ASSERT_TRUE(sm.link_up);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(0, sm.config_rejects);
    expect_nothing();
}

static void test_link_down_up_unchanged_by_restart_checks(void)
{
    ready_on_air();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 100000, in.now_ms));
    hub_link_sm_link_down(&sm);
    /* A slow reboot: while offline nothing counts. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 4000));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 800, in.now_ms + 4000));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_OFFLINE, sm.state);
    expect_nothing();

    /* Back: one handshake and push as before; its boot event is the expected one, and its first STATUS
     * (a smaller uptime than before the drop) starts no second handshake: it only marks a restart while
     * the link was down (since 2026-10-28, for the TDM clock pause). */
    in.now_ms += 5000;
    hub_link_sm_link_up(&sm);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_WHILE_DOWN, hub_link_sm_status(&sm, 3, 1800, in.now_ms));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_HANDSHAKE, sm.state);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 100));
    expect_handshake_and_push(1);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 4, 2800, in.now_ms + 1000));
    expect_nothing();
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(1, sm.restarts_while_down);
}

/* ------------------------------------------------------------------------- */
/* TDM clock pause after an S31 (re)start (2026-10-27; after a link up only   */
/* when the S31 restarted while the link was down, 2026-10-28)                */
/* ------------------------------------------------------------------------- */

#define WHILE_DOWN HUB_LINK_SM_RESTART_WHILE_DOWN

/* Exactly one pause is due now, and no second one. */
static void expect_one_pause(uint32_t total)
{
    TEST_ASSERT_TRUE(hub_link_sm_take_tdm_pause(&sm));
    TEST_ASSERT_FALSE(hub_link_sm_take_tdm_pause(&sm));
    TEST_ASSERT_EQUAL_UINT32(total, sm.tdm_pauses);
}

static void expect_no_pause(void)
{
    TEST_ASSERT_FALSE(hub_link_sm_take_tdm_pause(&sm));
}

/* HELLO, then the whole of push 1 with the channel map (chan_map_seq 1). */
static void expect_handshake_and_push_with_map(void)
{
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_READY, sm.state);
}

static void test_tdm_pause_for_an_s31_started_after_the_hub(void)
{
    /* Its first STATUS shows less uptime than the hub's: one pause once its first push is applied. */
    rig(BOARD_B_MASK);
    in.now_ms = 20000;
    expect_no_pause();
    connect();
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 1, 1200, in.now_ms));
    expect_no_pause();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_ack(HUB_LINK_SM_SEND_INPUT, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, 1, true);
    expect_no_pause();
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    expect_one_pause(1);
    TEST_ASSERT_EQUAL_UINT32(1, sm.restarts_while_down);
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 2200, in.now_ms + 1000));
    expect_nothing();
    expect_no_pause();

    /* The deciding STATUS after the push: the pause comes at once. */
    rig(BOARD_B_MASK);
    in.now_ms = 20000;
    connect();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    expect_no_pause(); /* no STATUS yet */
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 1, 1500, in.now_ms + 300));
    expect_one_pause(1);

    /* A link drop during that first push: the pause waits for the push after the next link up. */
    rig(BOARD_B_MASK);
    in.now_ms = 20000;
    connect();
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 1, 1200, in.now_ms));
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    hub_link_sm_link_down(&sm);
    hub_link_sm_link_up(&sm);
    expect_no_pause();
    expect_handshake_and_push(1);
    expect_one_pause(1);

    /* An S31 powered up with the hub (within the margin) gets one too. */
    rig(BOARD_B_MASK);
    in.now_ms = 20000;
    connect();
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 1, 20500, in.now_ms));
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    expect_one_pause(1);

    /* An S31 that ran before the hub started (the hub's own start was its clock gap): none. */
    rig(BOARD_B_MASK);
    in.now_ms = 20000;
    connect();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 600000, in.now_ms));
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    expect_no_pause();
    TEST_ASSERT_EQUAL_UINT32(0, sm.restarts_while_down);
}

static void test_tdm_pause_once_per_restart(void)
{
    ready_on_air();
    expect_no_pause(); /* no STATUS says it started after the hub */

    /* Boot event: after the new handshake and the whole push, once. */
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect_no_pause();
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_ack(HUB_LINK_SM_SEND_INPUT, -1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_MODE, -1, 1, true);
    expect_no_pause();
    expect_ack(HUB_LINK_SM_SEND_START, -1, 1, true);
    expect_one_pause(1);

    /* Its STATUS lines after that bring none (the open link-up check ended with the restart). */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 2000, in.now_ms + 1000));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 3000, in.now_ms + 2000));
    expect_nothing();
    expect_no_pause();

    /* Uptime backwards: the same, once; its late boot event is only noted and brings none. */
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_UPTIME, hub_link_sm_status(&sm, 3, 900, in.now_ms));
    expect_no_pause();
    expect_handshake_and_push(1);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 100));
    expect_one_pause(2);
    expect_nothing();
    expect_no_pause();

    /* A restart that brings a stopped board (STOP instead of START) still gets its pause. */
    in.want_on_air = false;
    in.on_air_seq++;
    expect_ack(HUB_LINK_SM_SEND_STOP, -1, 1, true);
    expect_no_pause();
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_STOP);
    expect_one_pause(3);
    TEST_ASSERT_EQUAL_UINT32(3, sm.s31_restarts);
    TEST_ASSERT_EQUAL_UINT32(0, sm.restarts_while_down);
}

static void test_tdm_pause_never_for_profile_start_stop_map(void)
{
    ready_on_air();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 600000, in.now_ms));

    /* New profiles, START/STOP, channel maps: no pause. */
    in.profile_seq = 2;
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 2, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 2, true);
    expect_tail(2, HUB_LINK_SM_SEND_START);
    in.want_on_air = false;
    in.on_air_seq++;
    expect_ack(HUB_LINK_SM_SEND_STOP, -1, 2, true);
    in.want_on_air = true;
    in.on_air_seq++;
    expect_ack(HUB_LINK_SM_SEND_START, -1, 2, true);
    in.chan_map_seq = 1;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 2, true);
    expect_nothing();
    expect_no_pause();
    TEST_ASSERT_EQUAL_UINT32(0, sm.tdm_pauses);
}

static void test_tdm_pause_only_after_a_restart_while_down(void)
{
    /* Bench 2026-10-28: a flash took the link down for 52 s (its boot event after the link up counts as
     * the expected one, yet it had started into the running clock); and a pause after a 3-s link blip of
     * a running S31 (CRC/COBS errors on the hub's RX) cut its broadcasts ~100 ms mid-film. */
    ready_on_air();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 100000, in.now_ms));
    in.chan_map_seq = 1;
    expect_ack(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1, true);
    expect_no_pause();

    /* A 3-s blip: its uptime went on through the drop. No pause, no restart. */
    in.now_ms += 1000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 101000, in.now_ms));
    hub_link_sm_link_down(&sm); /* last STATUS 3060 ms ago */
    in.now_ms += 3060 + 400;
    hub_link_sm_link_up(&sm);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 100));
    expect_handshake_and_push_with_map();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE,
                      hub_link_sm_status(&sm, 3, 101000 + 3460 + 250, in.now_ms + 250));
    expect_nothing();
    expect_no_pause();
    TEST_ASSERT_EQUAL_UINT32(0, sm.tdm_pauses);
    TEST_ASSERT_EQUAL_UINT32(0, sm.restarts_while_down);
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);
    /* A STATUS read a few hundred ms late, or a little clock drift, is no restart either. */
    in.now_ms += 1000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE,
                      hub_link_sm_status(&sm, 4, 101000 + 4460 + 250 - 300, in.now_ms + 250));
    hub_link_sm_link_down(&sm);
    in.now_ms += 4000;
    hub_link_sm_link_up(&sm);
    expect_handshake_and_push_with_map();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE,
                      hub_link_sm_status(&sm, 5, 101000 + 8460 + 600, in.now_ms + 300));
    expect_no_pause();

    /* The flash: 52 s down, the expected boot event, then its first STATUS shows uptime 1.5 s: one. */
    hub_link_sm_link_down(&sm);
    in.now_ms += 52000;
    hub_link_sm_link_up(&sm);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 100));
    expect_handshake_and_push_with_map();
    expect_no_pause(); /* no STATUS yet */
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 6, 1500, in.now_ms + 200));
    expect_one_pause(1);
    TEST_ASSERT_EQUAL_UINT32(1, sm.restarts_while_down);
    TEST_ASSERT_EQUAL_UINT32(0, sm.s31_restarts);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 7, 2500, in.now_ms + 1200));
    expect_nothing();
    expect_no_pause();

    /* A restart found while the link stays up (no link drop) still gives one. */
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect_handshake_and_push_with_map();
    expect_one_pause(2);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);

    /* That restart, then a blip before its next STATUS: the restart is its boot, no second pause. */
    hub_link_sm_link_down(&sm);
    in.now_ms += 3500;
    hub_link_sm_link_up(&sm);
    expect_handshake_and_push_with_map();
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 8, 1800 + 3500, in.now_ms + 100));
    expect_no_pause();

    /* 52 s down again, the deciding STATUS in the middle of the push: one pause, after the push. */
    hub_link_sm_link_down(&sm);
    in.now_ms += 52000;
    hub_link_sm_link_up(&sm);
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect(HUB_LINK_SM_SEND_CHAN_MAP, -1, 1);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_event(&sm, BOOT, in.now_ms + 300));
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 9, 900, in.now_ms + 300));
    hub_link_sm_ack(&sm, true);
    expect_no_pause();
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 1, 1, true);
    expect_ack(HUB_LINK_SM_SEND_BROADCAST, 3, 1, true);
    expect_tail(1, HUB_LINK_SM_SEND_START);
    expect_one_pause(3);
    expect_nothing();
    expect_no_pause();

    /* Two drops before any STATUS, then one that shows a restart: one pause. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 10, 1900, in.now_ms + 1300));
    hub_link_sm_link_down(&sm);
    in.now_ms += 10000;
    hub_link_sm_link_up(&sm);
    expect_handshake_and_push_with_map();
    hub_link_sm_link_down(&sm);
    in.now_ms += 10000;
    hub_link_sm_link_up(&sm);
    expect_handshake_and_push_with_map();
    expect_no_pause();
    TEST_ASSERT_EQUAL(WHILE_DOWN, hub_link_sm_status(&sm, 11, 4000, in.now_ms + 100));
    expect_one_pause(4);
    TEST_ASSERT_EQUAL_UINT32(3, sm.restarts_while_down);
    TEST_ASSERT_EQUAL_UINT32(1, sm.s31_restarts);
}

static void test_tdm_pause_restarts_before_the_push_share_one(void)
{
    /* Two restarts before the push is applied: one pause, after the last one's push. */
    ready_on_air();
    expect_no_pause();
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    expect(HUB_LINK_SM_SEND_HELLO, -1, 0);
    hub_link_sm_hello_ack(&sm, true);
    expect(HUB_LINK_SM_SEND_BROADCAST, 1, 1);
    in.now_ms += 1500;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    hub_link_sm_ack(&sm, true); /* the old request's answer: not the new push */
    expect_no_pause();
    expect_handshake_and_push(1);
    expect_one_pause(1);
    TEST_ASSERT_EQUAL_UINT32(2, sm.s31_restarts);

    /* A restart, then a link drop before its push: the pause comes after the push of the next link up,
     * and the first STATUS after it (the same boot) adds none. */
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_BOOT_EVENT, hub_link_sm_event(&sm, BOOT, in.now_ms));
    hub_link_sm_link_down(&sm);
    in.now_ms += 4000;
    hub_link_sm_link_up(&sm);
    expect_no_pause();
    expect_handshake_and_push(1);
    expect_one_pause(2);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 1, 5500, in.now_ms + 200));
    expect_no_pause();

    /* A restart found by its uptime (STATUS 900 ms), then a drop: its next STATUS is the same boot. */
    in.now_ms += 60000;
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 2, 65500, in.now_ms - 1000));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_UPTIME, hub_link_sm_status(&sm, 3, 900, in.now_ms));
    hub_link_sm_link_down(&sm);
    in.now_ms += 4000;
    hub_link_sm_link_up(&sm);
    expect_handshake_and_push(1);
    expect_one_pause(3);
    TEST_ASSERT_EQUAL(HUB_LINK_SM_RESTART_NONE, hub_link_sm_status(&sm, 4, 900 + 4200, in.now_ms + 200));
    expect_no_pause();
    TEST_ASSERT_EQUAL_UINT32(0, sm.restarts_while_down);
}

/* ------------------------------------------------------------------------- */
/* Push numbers and names                                                     */
/* ------------------------------------------------------------------------- */

static void test_push_state_table(void)
{
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_WAITING, hub_link_sm_push_state(true, 5, 0, 0)); /* seq 0: none */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_WAITING, hub_link_sm_push_state(false, 0, 0, 1));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_SENDING, hub_link_sm_push_state(true, 0, 0, 1));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_SENDING, hub_link_sm_push_state(true, 4, 3, 5));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_WAITING, hub_link_sm_push_state(false, 4, 0, 5));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_DONE, hub_link_sm_push_state(true, 5, 0, 5));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_DONE, hub_link_sm_push_state(false, 5, 0, 5)); /* link lost later */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_REJECTED, hub_link_sm_push_state(true, 5, 1, 5));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_DONE, hub_link_sm_push_state(true, 9, 0, 5));
    /* Across the wrap (0 is skipped): 1 comes after 0xFFFFFFFF. */
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_DONE, hub_link_sm_push_state(true, 1, 0, 0xFFFFFFFFu));
    TEST_ASSERT_EQUAL(HUB_LINK_SM_PUSH_SENDING, hub_link_sm_push_state(true, 0xFFFFFFFFu, 0, 1));
}

static void test_next_seq_skips_zero(void)
{
    TEST_ASSERT_EQUAL_UINT32(1, hub_link_sm_next_seq(0));
    TEST_ASSERT_EQUAL_UINT32(2, hub_link_sm_next_seq(1));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, hub_link_sm_next_seq(0xFFFFFFFEu));
    TEST_ASSERT_EQUAL_UINT32(1, hub_link_sm_next_seq(0xFFFFFFFFu));
}

static void test_names(void)
{
    /* The words of status.apply.boards[].state (docs/control-api.md). */
    TEST_ASSERT_EQUAL_STRING("waiting", hub_link_sm_push_name(HUB_LINK_SM_PUSH_WAITING));
    TEST_ASSERT_EQUAL_STRING("sending", hub_link_sm_push_name(HUB_LINK_SM_PUSH_SENDING));
    TEST_ASSERT_EQUAL_STRING("done", hub_link_sm_push_name(HUB_LINK_SM_PUSH_DONE));
    TEST_ASSERT_EQUAL_STRING("rejected", hub_link_sm_push_name(HUB_LINK_SM_PUSH_REJECTED));
    TEST_ASSERT_EQUAL_STRING("?", hub_link_sm_push_name((hub_link_sm_push_t)99));
    TEST_ASSERT_EQUAL_STRING("SET_BROADCAST", hub_link_sm_send_name(HUB_LINK_SM_SEND_BROADCAST));
    TEST_ASSERT_EQUAL_STRING("SET_CHAN_MAP", hub_link_sm_send_name(HUB_LINK_SM_SEND_CHAN_MAP));
    TEST_ASSERT_EQUAL_STRING("?", hub_link_sm_send_name((hub_link_sm_send_t)99));
}

static void test_utf8_copy_cuts_at_a_character_boundary(void)
{
    char d[64];
    char src[96];

    /* ASCII: exactly 40 stays whole, 41 is cut by one. */
    memset(src, 'a', 40);
    src[40] = '\0';
    TEST_ASSERT_EQUAL_size_t(0, hub_link_sm_utf8_copy(d, sizeof d, src, HUB_LINK_SM_S31_PROGRAM_INFO_MAX));
    TEST_ASSERT_EQUAL_STRING(src, d);
    memset(src, 'a', 41);
    src[41] = '\0';
    TEST_ASSERT_EQUAL_size_t(1, hub_link_sm_utf8_copy(d, sizeof d, src, HUB_LINK_SM_S31_PROGRAM_INFO_MAX));
    TEST_ASSERT_EQUAL_size_t(40, strlen(d));
    TEST_ASSERT_EQUAL_UINT8('a', (uint8_t)d[39]);

    /* Empty. */
    memset(d, 'x', sizeof d);
    TEST_ASSERT_EQUAL_size_t(0, hub_link_sm_utf8_copy(d, sizeof d, "", 40));
    TEST_ASSERT_EQUAL_STRING("", d);

    /* 2-byte characters (Greek alpha, CE B1): 21 are 42 bytes, cut to 20 characters (40 bytes). */
    src[0] = '\0';
    for (int i = 0; i < 21; i++) {
        strcat(src, "\xCE\xB1");
    }
    TEST_ASSERT_EQUAL_size_t(2, hub_link_sm_utf8_copy(d, sizeof d, src, 40));
    TEST_ASSERT_EQUAL_size_t(40, strlen(d));
    /* 20 Greek letters (40 bytes) + 1 ASCII = 41 bytes: only the ASCII one goes. */
    src[40] = '\0';
    strcat(src, "z");
    TEST_ASSERT_EQUAL_size_t(1, hub_link_sm_utf8_copy(d, sizeof d, src, 40));
    TEST_ASSERT_EQUAL_size_t(40, strlen(d));
    /* 39 ASCII + 2 Greek letters: the limit 40 falls inside the first letter, which is dropped whole. */
    memset(src, 'a', 39);
    src[39] = '\0';
    strcat(src, "\xCE\xB1\xCE\xB2");
    TEST_ASSERT_EQUAL_size_t(4, hub_link_sm_utf8_copy(d, sizeof d, src, 40));
    TEST_ASSERT_EQUAL_size_t(39, strlen(d));
    for (size_t i = 0; d[i]; i++) {
        TEST_ASSERT_TRUE((uint8_t)d[i] < 0x80u);
    }

    /* 3-byte characters (euro sign, E2 82 AC): 14 are 42 bytes, cut to 13 (39 bytes). */
    src[0] = '\0';
    for (int i = 0; i < 14; i++) {
        strcat(src, "\xE2\x82\xAC");
    }
    TEST_ASSERT_EQUAL_size_t(3, hub_link_sm_utf8_copy(d, sizeof d, src, 40));
    TEST_ASSERT_EQUAL_size_t(39, strlen(d));
    /* A limit one byte and two bytes into a character, and inside the first one. */
    TEST_ASSERT_EQUAL_size_t(39, hub_link_sm_utf8_copy(d, sizeof d, src, 4));
    TEST_ASSERT_EQUAL_size_t(3, strlen(d));
    TEST_ASSERT_EQUAL_size_t(39, hub_link_sm_utf8_copy(d, sizeof d, src, 5));
    TEST_ASSERT_EQUAL_size_t(3, strlen(d));
    TEST_ASSERT_EQUAL_size_t(42, hub_link_sm_utf8_copy(d, sizeof d, src, 2));
    TEST_ASSERT_EQUAL_size_t(0, strlen(d));

    /* The capacity of the destination bounds it too (cap - 1 bytes, still on a boundary). */
    char small[8];
    TEST_ASSERT_EQUAL_size_t(36, hub_link_sm_utf8_copy(small, sizeof small, src, 40));
    TEST_ASSERT_EQUAL_size_t(6, strlen(small));
}

void run_hub_link_sm_tests(void)
{
    RUN_TEST(test_full_push_after_handshake);
    RUN_TEST(test_board_without_broadcasts);
    RUN_TEST(test_version_mismatch_keeps_waiting);
    RUN_TEST(test_apply_while_ready_pushes_again);
    RUN_TEST(test_apply_mid_push_restarts_after_request_in_flight);
    RUN_TEST(test_apply_at_each_step);
    RUN_TEST(test_stale_request_is_not_sent);
    RUN_TEST(test_several_applies_report_the_last);
    RUN_TEST(test_rejects_count_per_push);
    RUN_TEST(test_missing_ack_resends_after_retry);
    RUN_TEST(test_busy_session_waits);
    RUN_TEST(test_link_drop_mid_push);
    RUN_TEST(test_late_reject_after_drop_is_not_the_new_push);
    RUN_TEST(test_applied_kept_over_link_drop);
    RUN_TEST(test_stray_events_are_ignored);
    RUN_TEST(test_on_air_toggle_when_ready);
    RUN_TEST(test_on_air_toggle_while_start_in_flight);
    RUN_TEST(test_on_air_toggle_mid_push_sends_once);
    RUN_TEST(test_on_air_while_offline_rides_the_push);
    RUN_TEST(test_new_profile_during_start_only_resend);
    RUN_TEST(test_start_only_answer_after_reconnect_still_pushes);
    RUN_TEST(test_four_broadcasts_on_one_board);
    RUN_TEST(test_chan_map_first_in_every_push);
    RUN_TEST(test_new_chan_map_goes_alone);
    RUN_TEST(test_new_chan_map_before_start_stop);
    RUN_TEST(test_new_chan_map_mid_push_follows_it);
    RUN_TEST(test_new_chan_map_while_map_in_flight);
    RUN_TEST(test_profile_during_map_alone_pushes_with_map);
    RUN_TEST(test_chan_map_unsupported_is_not_a_reject);
    RUN_TEST(test_unsupported_other_request_is_a_reject);
    RUN_TEST(test_chan_map_refused_counts_and_push_goes_on);
    RUN_TEST(test_chan_map_no_ack_is_resent);
    RUN_TEST(test_differing_status_resends_a_few_times);
    RUN_TEST(test_matching_status_sends_nothing);
    RUN_TEST(test_no_map_without_chan_map_seq);
    RUN_TEST(test_chan_map_answer_after_reconnect);
    RUN_TEST(test_boot_event_while_ready_pushes_again);
    RUN_TEST(test_boot_event_of_the_link_up_is_only_noted);
    RUN_TEST(test_uptime_backwards_pushes_again);
    RUN_TEST(test_boot_event_and_new_status_in_one_poll);
    RUN_TEST(test_normal_status_never_pushes);
    RUN_TEST(test_second_restart_during_the_push_ends_in_one_push);
    RUN_TEST(test_restart_with_a_new_profile_pushes_the_new_one);
    RUN_TEST(test_bt_assert_is_counted_not_a_link_error);
    RUN_TEST(test_link_down_up_unchanged_by_restart_checks);
    RUN_TEST(test_tdm_pause_for_an_s31_started_after_the_hub);
    RUN_TEST(test_tdm_pause_once_per_restart);
    RUN_TEST(test_tdm_pause_never_for_profile_start_stop_map);
    RUN_TEST(test_tdm_pause_only_after_a_restart_while_down);
    RUN_TEST(test_tdm_pause_restarts_before_the_push_share_one);
    RUN_TEST(test_push_state_table);
    RUN_TEST(test_next_seq_skips_zero);
    RUN_TEST(test_names);
    RUN_TEST(test_utf8_copy_cuts_at_a_character_boundary);
}
