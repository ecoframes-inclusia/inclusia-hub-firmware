/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The IGMP querier's status as words and one line (hub_net.h; docs/network.md "Status"). Pure: also built for
 * the host tests (test/test_hub_net.c).
 */
#include "hub_net.h"

#include <stdio.h>

const char *hub_net_querier_word(hub_net_querier_state_t state)
{
    switch (state) {
    case HUB_NET_QUERIER_STANDBY:
        return "standby";
    case HUB_NET_QUERIER_ACTIVE:
        return "active";
    case HUB_NET_QUERIER_OFF:
    default:
        return "off";
    }
}

size_t hub_net_querier_line(const hub_net_querier_status_t *st, char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    int n;
    const hub_net_querier_state_t s = st != NULL ? st->state : HUB_NET_QUERIER_OFF;
    if (s == HUB_NET_QUERIER_ACTIVE) {
        n = snprintf(buf, cap, "querier: active (sent %lu)", (unsigned long)st->sent);
    } else if (s == HUB_NET_QUERIER_STANDBY && st->other_ip != 0 && st->heard_ago_s != HUB_NET_QUERIER_NEVER) {
        const uint32_t ip = st->other_ip;
        n = snprintf(buf, cap, "querier: standby (heard %lu.%lu.%lu.%lu, %lu s ago)", (unsigned long)(ip >> 24),
                     (unsigned long)((ip >> 16) & 0xffu), (unsigned long)((ip >> 8) & 0xffu),
                     (unsigned long)(ip & 0xffu), (unsigned long)st->heard_ago_s);
    } else if (s == HUB_NET_QUERIER_STANDBY) {
        n = snprintf(buf, cap, "querier: standby (none heard yet, %lu s)", (unsigned long)st->since_s);
    } else {
        n = snprintf(buf, cap, "querier: %s", hub_net_querier_word(HUB_NET_QUERIER_OFF));
    }
    if (n < 0) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)n < cap ? (size_t)n : cap - 1;
}
