/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The DHCP guard: see mcast_dhcp.h. */
#include "mcast_dhcp.h"

#include <stdio.h>

/* now - t, signed: an event stamped after now counts as 0 */
static uint32_t since(uint32_t now, uint32_t t)
{
    const int32_t d = (int32_t)(now - t);
    return d > 0 ? (uint32_t)d : 0u;
}

static void wait_start(mcast_dhcp_t *g, uint32_t at_ms, bool lost)
{
    g->wait_ms = at_ms;
    g->try_ms = at_ms;
    g->restarts = 0;
    g->capped = false;
    g->lost = lost;
}

void mcast_dhcp_init(mcast_dhcp_t *g, uint32_t after_ms, uint16_t cap)
{
    *g = (mcast_dhcp_t){0};
    g->after_ms = after_ms;
    g->cap = cap ? cap : 1u;
}

void mcast_dhcp_link(mcast_dhcp_t *g, bool up, uint32_t at_ms)
{
    g->link = up;
    if (up) {
        g->link_ms = at_ms;
        if (!g->addr) {
            wait_start(g, at_ms, false);
        }
    }
}

mcast_dhcp_act_t mcast_dhcp_addr(mcast_dhcp_t *g, bool have, uint32_t at_ms)
{
    if (have == g->addr) {
        return MCAST_DHCP_NOTHING;
    }
    g->addr = have;
    if (!g->link) {
        return MCAST_DHCP_NOTHING;
    }
    if (!have) {
        wait_start(g, at_ms, true);
        return MCAST_DHCP_NOTHING;
    }
    g->waits++;
    g->got_after_ms = since(at_ms, g->wait_ms);
    g->got_restarts = g->restarts;
    g->got_lost = g->lost;
    return MCAST_DHCP_GOT;
}

bool mcast_dhcp_waiting(const mcast_dhcp_t *g)
{
    return g->link && !g->addr;
}

uint32_t mcast_dhcp_waited_ms(const mcast_dhcp_t *g, uint32_t now_ms)
{
    return mcast_dhcp_waiting(g) ? since(now_ms, g->wait_ms) : 0u;
}

bool mcast_dhcp_due(const mcast_dhcp_t *g, uint32_t now_ms)
{
    return mcast_dhcp_waiting(g) && g->after_ms != 0 && !g->capped && since(now_ms, g->try_ms) >= g->after_ms;
}

mcast_dhcp_act_t mcast_dhcp_tick(mcast_dhcp_t *g, uint32_t now_ms)
{
    if (!mcast_dhcp_due(g, now_ms)) {
        return MCAST_DHCP_NOTHING;
    }
    if (g->restarts >= g->cap) {
        g->capped = true;
        return MCAST_DHCP_CAPPED;
    }
    g->restarts++;
    g->restarts_total++;
    g->try_ms = now_ms; /* from now, not from the due time: a long pause gives one restart */
    return MCAST_DHCP_RESTART;
}

const char *mcast_dhcp_state_name(int lwip_state)
{
    static const char *const names[] = {"off",      "requesting", "init",     "rebooting", "rebinding",
                                        "renewing", "selecting",  "informing", "checking", "permanent",
                                        "bound",    "releasing",  "backing off"};
    if (lwip_state == MCAST_DHCP_LWIP_NONE) {
        return "none";
    }
    if (lwip_state < 0 || (size_t)lwip_state >= sizeof names / sizeof names[0]) {
        return "?";
    }
    return names[lwip_state];
}

static const char *wait_from(const mcast_dhcp_t *g)
{
    return g->lost ? "the address was lost" : "link up";
}

int mcast_dhcp_wait_text(const mcast_dhcp_t *g, uint32_t now_ms, int lwip_state, unsigned tries, char *out,
                         size_t cap)
{
    const uint32_t w = mcast_dhcp_waited_ms(g, now_ms);
    return snprintf(out, cap, "link up, no IP yet (dhcp %s, tries %u, %u.%u s since %s, restarts %u)",
                    mcast_dhcp_state_name(lwip_state), tries, (unsigned)(w / 1000u), (unsigned)(w % 1000u / 100u),
                    wait_from(g), (unsigned)g->restarts);
}

int mcast_dhcp_line(const mcast_dhcp_t *g, mcast_dhcp_act_t act, uint32_t now_ms, int lwip_state, unsigned tries,
                    char *out, size_t cap)
{
    const uint32_t w = mcast_dhcp_waited_ms(g, now_ms);
    switch (act) {
    case MCAST_DHCP_RESTART:
        return snprintf(out, cap,
                        "DHCP: no address %u.%u s after %s (client %s, tries %u): DHCP client restarted (restart %u "
                        "of at most %u in this wait, %u since boot)",
                        (unsigned)(w / 1000u), (unsigned)(w % 1000u / 100u), wait_from(g),
                        mcast_dhcp_state_name(lwip_state), tries, (unsigned)g->restarts, (unsigned)g->cap,
                        (unsigned)g->restarts_total);
    case MCAST_DHCP_CAPPED:
        return snprintf(out, cap,
                        "DHCP: still no address %u.%u s after %s, %u restarts (client %s, tries %u): no more "
                        "restarts in this wait, the client keeps asking every 4 s",
                        (unsigned)(w / 1000u), (unsigned)(w % 1000u / 100u), wait_from(g), (unsigned)g->restarts,
                        mcast_dhcp_state_name(lwip_state), tries);
    case MCAST_DHCP_GOT:
        return snprintf(out, cap, "DHCP: address %u.%u s after %s (%u restart(s) in this wait, %u since boot)",
                        (unsigned)(g->got_after_ms / 1000u), (unsigned)(g->got_after_ms % 1000u / 100u),
                        g->got_lost ? "the address was lost" : "link up", (unsigned)g->got_restarts,
                        (unsigned)g->restarts_total);
    default:
        break;
    }
    if (cap > 0) {
        out[0] = '\0';
    }
    return 0;
}
