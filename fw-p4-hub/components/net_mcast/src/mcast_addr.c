/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The hub's address (mcast_addr.h, docs/multicast.md "The hub's address"). */
#include "mcast_addr.h"

#include <stdio.h>
#include <string.h>

#include "net_proto.h"

/* now - ref, 0 when ref is later (another task stamped it after the caller read now). */
static uint32_t since(uint32_t now_ms, uint32_t ref_ms)
{
    const int32_t d = (int32_t)(now_ms - ref_ms);
    return d > 0 ? (uint32_t)d : 0u;
}

static void use(mcast_addr_t *a, uint8_t from, uint32_t ip, uint32_t netmask, uint32_t gw, uint32_t at_ms)
{
    a->from = from;
    a->use_ip = ip;
    a->use_netmask = netmask;
    a->use_gw = gw;
    a->since_ms = at_ms;
}

static void use_none(mcast_addr_t *a)
{
    use(a, MCAST_ADDR_FROM_NONE, 0, 0, 0, 0);
}

void mcast_addr_init(mcast_addr_t *a, bool dhcp_build, uint32_t build_ip, uint32_t build_netmask, uint32_t build_gw)
{
    memset(a, 0, sizeof *a);
    a->mode = dhcp_build ? MCAST_ADDR_MODE_DHCP : MCAST_ADDR_MODE_BUILD;
    if (!dhcp_build) {
        a->ip = build_ip;
        a->netmask = build_netmask;
        a->gw = build_gw;
    }
}

bool mcast_addr_set(mcast_addr_t *a, uint32_t ip, uint32_t netmask, uint32_t gw, uint8_t dhcp, uint8_t wait_s,
                    uint8_t *fault)
{
    if (ip == 0) {
        return true; /* not set: the build's way */
    }
    uint8_t f = (uint8_t)np_hub_addr_fault(ip, netmask, gw);
    if (f == NP_HUB_ADDR_OK && dhcp != MCAST_ADDR_DHCP_OFF && dhcp != MCAST_ADDR_DHCP_FIRST) {
        f = 4;
    } else if (f == NP_HUB_ADDR_OK && dhcp == MCAST_ADDR_DHCP_FIRST &&
               (wait_s < MCAST_ADDR_WAIT_MIN_S || wait_s > MCAST_ADDR_WAIT_MAX_S)) {
        f = 5;
    }
    if (fault != NULL) {
        *fault = f;
    }
    if (f != NP_HUB_ADDR_OK) {
        return false;
    }
    a->mode = dhcp == MCAST_ADDR_DHCP_FIRST ? MCAST_ADDR_MODE_DHCP_FIRST : MCAST_ADDR_MODE_FIXED;
    a->ip = ip;
    a->netmask = netmask;
    a->gw = gw;
    a->wait_s = dhcp == MCAST_ADDR_DHCP_FIRST ? wait_s : 0u;
    a->wait_ms = (uint32_t)a->wait_s * 1000u;
    return true;
}

bool mcast_addr_dhcp_at_start(const mcast_addr_t *a)
{
    return a->mode == MCAST_ADDR_MODE_DHCP || a->mode == MCAST_ADDR_MODE_DHCP_FIRST;
}

bool mcast_addr_dhcp_wanted(const mcast_addr_t *a)
{
    return a->mode == MCAST_ADDR_MODE_DHCP || (a->mode == MCAST_ADDR_MODE_DHCP_FIRST && !a->fell_back);
}

bool mcast_addr_static_now(const mcast_addr_t *a)
{
    return !mcast_addr_dhcp_wanted(a);
}

static uint8_t static_from(const mcast_addr_t *a)
{
    return a->mode == MCAST_ADDR_MODE_BUILD ? MCAST_ADDR_FROM_BUILD : MCAST_ADDR_FROM_SETTING;
}

mcast_addr_act_t mcast_addr_link(mcast_addr_t *a, bool up, uint32_t at_ms)
{
    if (up) {
        a->link = true;
        a->wait_from_ms = at_ms;
        if (a->mode == MCAST_ADDR_MODE_BUILD || a->mode == MCAST_ADDR_MODE_FIXED) {
            use(a, static_from(a), a->ip, a->netmask, a->gw, at_ms);
        } else {
            use_none(a); /* DHCP_FIRST after a link-down is never fallen back (REARM); a lease comes by mcast_addr_got */
        }
        return MCAST_ADDR_NOTHING;
    }
    a->link = false;
    use_none(a);
    if (a->fell_back) {
        a->fell_back = false;
        return MCAST_ADDR_REARM;
    }
    return MCAST_ADDR_NOTHING;
}

mcast_addr_got_t mcast_addr_got(mcast_addr_t *a, uint32_t ip, uint32_t netmask, uint32_t gw, uint32_t at_ms)
{
    if (!a->link) {
        return MCAST_ADDR_GOT_SAME; /* a stale event of the link before: the next link-up says what is in use */
    }
    if (a->fell_back) {
        if (ip == a->ip) {
            return MCAST_ADDR_GOT_SAME; /* the fixed address's own event */
        }
        a->late_leases++;
        a->late_ip = ip;
        return MCAST_ADDR_GOT_LATE;
    }
    const uint8_t from = mcast_addr_dhcp_wanted(a) ? MCAST_ADDR_FROM_DHCP : static_from(a);
    if (a->from == from && a->use_ip == ip && a->use_netmask == netmask && a->use_gw == gw) {
        return MCAST_ADDR_GOT_SAME;
    }
    use(a, from, ip, netmask, gw, at_ms);
    return MCAST_ADDR_GOT_TAKEN;
}

void mcast_addr_lost(mcast_addr_t *a, uint32_t at_ms)
{
    if (a->fell_back) {
        return; /* the fixed address stays until the link goes down */
    }
    if (mcast_addr_dhcp_wanted(a)) {
        use_none(a);
        a->wait_from_ms = at_ms;
    }
}

bool mcast_addr_due(const mcast_addr_t *a, uint32_t now_ms)
{
    return a->mode == MCAST_ADDR_MODE_DHCP_FIRST && a->link && !a->fell_back && a->from == MCAST_ADDR_FROM_NONE &&
           since(now_ms, a->wait_from_ms) >= a->wait_ms;
}

void mcast_addr_fell_back(mcast_addr_t *a, uint32_t now_ms)
{
    a->fell_back = true;
    a->fallbacks++;
    a->last_wait_ms = since(now_ms, a->wait_from_ms);
    use(a, MCAST_ADDR_FROM_SETTING, a->ip, a->netmask, a->gw, now_ms);
}

uint32_t mcast_addr_fallback_in_ms(const mcast_addr_t *a, uint32_t now_ms)
{
    if (a->mode != MCAST_ADDR_MODE_DHCP_FIRST || !a->link || a->fell_back || a->from != MCAST_ADDR_FROM_NONE) {
        return 0;
    }
    const uint32_t w = since(now_ms, a->wait_from_ms);
    return w < a->wait_ms ? a->wait_ms - w : 0u;
}

const char *mcast_addr_mode_name(uint8_t mode)
{
    static const char *const n[] = {"build", "dhcp", "fixed", "dhcp_first"};
    return mode < sizeof n / sizeof n[0] ? n[mode] : "?";
}

const char *mcast_addr_from_name(uint8_t from)
{
    static const char *const n[] = {"none", "dhcp", "setting", "build"};
    return from < sizeof n / sizeof n[0] ? n[from] : "?";
}

/* "192.168.50.10 netmask 255.255.255.0 gateway none" */
static void addr_text(uint32_t ip, uint32_t netmask, uint32_t gw, char *out, size_t cap)
{
    char i[16] = "?", m[16] = "?", g[16] = "none";
    np_ipv4_format(ip, i, sizeof i);
    np_ipv4_format(netmask, m, sizeof m);
    if (gw != 0) {
        np_ipv4_format(gw, g, sizeof g);
    }
    snprintf(out, cap, "%s netmask %s gateway %s", i, m, g);
}

int mcast_addr_boot_line(const mcast_addr_t *a, char *out, size_t cap)
{
    char t[64];
    addr_text(a->ip, a->netmask, a->gw, t, sizeof t);
    switch (a->mode) {
        case MCAST_ADDR_MODE_FIXED:
            return snprintf(out, cap, "hub address: fixed %s (setting), no DHCP", t);
        case MCAST_ADDR_MODE_DHCP_FIRST:
            return snprintf(out, cap, "hub address: DHCP first, then %s (setting) after %u s without a lease", t,
                            (unsigned)a->wait_s);
        case MCAST_ADDR_MODE_DHCP:
            return snprintf(out, cap, "hub address: DHCP (build)");
        default:
            return snprintf(out, cap, "hub address: %s (build)", t);
    }
}

int mcast_addr_fallback_line(const mcast_addr_t *a, char *out, size_t cap)
{
    char t[64];
    addr_text(a->ip, a->netmask, a->gw, t, sizeof t);
    return snprintf(out, cap,
                    "hub address: no DHCP lease %u.%u s after link up: fixed address %s (setting) until the next "
                    "link-up (fallback %u since boot)",
                    (unsigned)(a->last_wait_ms / 1000u), (unsigned)(a->last_wait_ms % 1000u / 100u), t,
                    (unsigned)a->fallbacks);
}

int mcast_addr_late_line(const mcast_addr_t *a, char *out, size_t cap)
{
    char l[16] = "?", f[16] = "?";
    np_ipv4_format(a->late_ip, l, sizeof l);
    np_ipv4_format(a->ip, f, sizeof f);
    return snprintf(out, cap,
                    "hub address: DHCP lease %s came after the fallback: ignored, the fixed address %s stays until "
                    "the next link-up",
                    l, f);
}

int mcast_addr_rearm_line(const mcast_addr_t *a, char *out, size_t cap)
{
    return snprintf(out, cap,
                    "hub address: link down: DHCP first again at the next link-up (the fixed address after %u s "
                    "without a lease)",
                    (unsigned)a->wait_s);
}
