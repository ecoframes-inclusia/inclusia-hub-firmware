/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The IGMP querier's decisions (querier_fsm.h; docs/network.md "Behaviour"). Times are uint32_t ms that may wrap:
 * every comparison is on a difference.
 */
#include "querier_fsm.h"

#include <string.h>

static bool due(uint32_t now, uint32_t at)
{
    return (int32_t)(now - at) >= 0;
}

static void to_standby(querier_fsm_t *q, uint32_t now)
{
    if (q->state != HUB_NET_QUERIER_STANDBY) {
        q->state = HUB_NET_QUERIER_STANDBY;
        q->state_at = now;
    }
    q->wait_from = now;
}

void querier_fsm_init(querier_fsm_t *q, bool on, uint32_t now)
{
    memset(q, 0, sizeof *q);
    q->state = HUB_NET_QUERIER_OFF;
    q->state_at = now;
    if (on) {
        to_standby(q, now);
    }
}

void querier_fsm_heard(querier_fsm_t *q, uint32_t src, uint32_t own, uint32_t now)
{
    if (q->state == HUB_NET_QUERIER_OFF || src == 0 || src == own) {
        return; /* off, a bogus source, or the hub's own query */
    }
    q->heard++;
    q->heard_any = true;
    q->heard_at = now;
    q->other_ip = src;
    if (q->state == HUB_NET_QUERIER_STANDBY) {
        q->wait_from = now; /* any querier heard: never compete, the wait restarts */
    } else if (own == 0 || src < own) {
        to_standby(q, now); /* the election: the lower address asks */
    }
    /* active and src higher: that querier yields to the hub (RFC 2236) */
}

bool querier_fsm_tick(querier_fsm_t *q, uint32_t own, uint32_t now)
{
    if (q->state == HUB_NET_QUERIER_OFF) {
        return false;
    }
    if (own == 0) {
        to_standby(q, now); /* no address: neither sends nor takes over */
        q->no_addr = true;
        return false;
    }
    if (q->no_addr) {
        q->no_addr = false;
        q->wait_from = now; /* the wait counts from the first tick with an address */
    }
    if (q->state == HUB_NET_QUERIER_STANDBY) {
        if (!due(now, q->wait_from + QUERIER_OTHER_MS)) {
            return false;
        }
        q->state = HUB_NET_QUERIER_ACTIVE;
        q->state_at = now;
        q->startup_left = QUERIER_STARTUP_N;
        q->next_send = now;
    }
    if (!due(now, q->next_send)) {
        return false;
    }
    if (q->startup_left > 0) {
        q->startup_left--;
    }
    q->next_send = now + (q->startup_left > 0 ? QUERIER_STARTUP_MS : QUERIER_INTERVAL_MS);
    q->sent++;
    return true;
}

void querier_fsm_status(const querier_fsm_t *q, uint32_t now, hub_net_querier_status_t *out)
{
    memset(out, 0, sizeof *out);
    out->state = q->state;
    out->other_ip = q->other_ip;
    out->heard_ago_s = q->heard_any ? (now - q->heard_at) / 1000u : HUB_NET_QUERIER_NEVER;
    out->sent = q->sent;
    out->heard = q->heard;
    out->since_s = (now - q->state_at) / 1000u;
}
