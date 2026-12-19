/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The IGMP querier's decisions (ADR-0038; docs/network.md "Behaviour"): when to take over, when to send, when to
 * defer to another querier. Pure (no lwIP, no clock): the caller passes "now" in ms and its own IPv4 address (host
 * order, 0 = none); also built for the host tests (test/test_querier_fsm.c).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hub_net.h"

#define QUERIER_INTERVAL_MS 125000u /* query interval */
#define QUERIER_STARTUP_MS  31000u  /* startup query interval (125 s / 4) */
#define QUERIER_STARTUP_N   2u      /* startup query count (robustness 2) */
#define QUERIER_OTHER_MS    255000u /* other-querier-present interval: 2 x 125 s + 10 s / 2 */
#define QUERIER_MAX_RESP    100u    /* max response time in 1/10 s (10 s) */

typedef struct {
    hub_net_querier_state_t state;
    uint32_t state_at;  /* ms: entered this state */
    uint32_t wait_from; /* ms: standby: the 255-s wait counts from here */
    uint32_t next_send; /* ms: active: the next query is due */
    uint32_t startup_left;
    uint32_t other_ip;
    uint32_t heard_at;
    bool heard_any;
    bool no_addr; /* the last tick had no address: the wait restarts with the next one that has */
    uint32_t sent;
    uint32_t heard;
} querier_fsm_t;

/** on = false: off for good (every call below is then a no-op). */
void querier_fsm_init(querier_fsm_t *q, bool on, uint32_t now);

/** A foreign query from src (host order) was heard; own = the hub's address now (0 = none). */
void querier_fsm_heard(querier_fsm_t *q, uint32_t src, uint32_t own, uint32_t now);

/** Call about once a second; true = send one General Query now (already counted in sent). */
bool querier_fsm_tick(querier_fsm_t *q, uint32_t own, uint32_t now);

/** The status at now (hub_net.h). */
void querier_fsm_status(const querier_fsm_t *q, uint32_t now, hub_net_querier_status_t *out);
