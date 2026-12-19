/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The hub's address (docs/multicast.md "The hub's address"): the pure part, host-tested (test/test_mcast_addr.c).
 * net_mcast.c feeds it the setting (net_mcast_set_address), the link and address events, and acts on what it says
 * (ESP-IDF's DHCP client stopped or started, the fixed address set).
 *
 * decision 2026-10-26 "fixed hub address to settings" (bench step 4 B2: 1 boot in 35 without a DHCP address):
 * the operator chooses a fixed address in the admin app (control.ini [venue] hub_address .., docs/storage.md "The
 * hub's address"). The modes:
 *  - BUILD: nothing set, a static build: the build's address (CONFIG_HUB_MCAST_STATIC_IP), as before.
 *  - DHCP: nothing set, a DHCP build: DHCP with the DHCP guard, as before.
 *  - FIXED (hub_dhcp = off): the set address at once, the DHCP client stopped; kept over link down and up.
 *  - DHCP_FIRST (hub_dhcp = first): DHCP first; no lease wait_ms after the link came up (or after a lease was lost with
 *    the link up) -> the DHCP client stopped and the set address taken until the next link-up (a lease that still
 *    comes is ignored); at the link-down the client is started again, so the next link-up asks DHCP first again.
 *
 * Addresses are in host order (net_proto's NP_IPV4). Times are milliseconds of a free-running 32-bit clock: every
 * difference is taken signed, so an event stamped by another task just after the caller read "now" counts as 0 ms.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_ADDR_LINE_CAP 200

typedef enum {
    MCAST_ADDR_MODE_BUILD = 0,  /* = NET_MCAST_ADDR_MODE_BUILD */
    MCAST_ADDR_MODE_DHCP,       /* = NET_MCAST_ADDR_MODE_DHCP */
    MCAST_ADDR_MODE_FIXED,      /* = NET_MCAST_ADDR_MODE_FIXED */
    MCAST_ADDR_MODE_DHCP_FIRST, /* = NET_MCAST_ADDR_MODE_DHCP_FIRST */
} mcast_addr_mode_t;

typedef enum {
    MCAST_ADDR_FROM_NONE = 0, /* no address in use */
    MCAST_ADDR_FROM_DHCP,     /* a DHCP lease */
    MCAST_ADDR_FROM_SETTING,  /* the fixed address of the setting */
    MCAST_ADDR_FROM_BUILD,    /* the build's static address */
} mcast_addr_from_t;

#define MCAST_ADDR_DHCP_OFF   0u /* = HUB_STORAGE_HUB_DHCP_OFF */
#define MCAST_ADDR_DHCP_FIRST 1u /* = HUB_STORAGE_HUB_DHCP_FIRST */
#define MCAST_ADDR_WAIT_MIN_S 2u
#define MCAST_ADDR_WAIT_MAX_S 120u

/* What the caller does after mcast_addr_link() */
typedef enum {
    MCAST_ADDR_NOTHING = 0,
    MCAST_ADDR_REARM, /* link down after a fallback: start the DHCP client again (it runs from the next link-up) */
} mcast_addr_act_t;

typedef enum {
    MCAST_ADDR_GOT_TAKEN = 0, /* the address in use now */
    MCAST_ADDR_GOT_SAME,      /* the address already in use (an event again): nothing changes */
    MCAST_ADDR_GOT_LATE,      /* a lease after the fallback: ignored, the fixed address stays (one line) */
} mcast_addr_got_t;

typedef struct {
    uint8_t mode;          /* mcast_addr_mode_t */
    uint32_t ip, netmask, gw;             /* the setting (FIXED, DHCP_FIRST) or the build's address (BUILD); 0 else */
    uint32_t wait_ms;      /* DHCP_FIRST: no lease this long -> the fixed address */
    uint8_t wait_s;
    bool link;             /* Ethernet link up */
    uint32_t wait_from_ms; /* DHCP_FIRST: link up, or the lease lost with the link up */
    bool fell_back;        /* DHCP_FIRST: the fixed address in use, the DHCP client stopped until the next link-up */
    uint8_t from;          /* mcast_addr_from_t of the address in use */
    uint32_t use_ip, use_netmask, use_gw; /* the address in use (0 with from NONE) */
    uint32_t since_ms;     /* when it came into use */
    uint32_t fallbacks;    /* DHCP_FIRST: fixed address taken, since boot */
    uint32_t late_leases;  /* leases ignored after a fallback, since boot */
    uint32_t last_wait_ms; /* the last fallback: how long it waited */
    uint32_t late_ip;      /* the last lease ignored */
} mcast_addr_t;

/** Nothing set: DHCP (dhcp_build) or the build's static address ip/netmask/gw (host order). */
void mcast_addr_init(mcast_addr_t *a, bool dhcp_build, uint32_t build_ip, uint32_t build_netmask, uint32_t build_gw);

/** The setting (host order). ip 0 = not set: nothing changes, true. Otherwise every value is checked
 *  (np_hub_addr_ok; dhcp OFF or FIRST; with FIRST wait_s 2..120): false (nothing changes, *fault set to
 *  np_hub_addr_fault_t, or 4 for dhcp, 5 for wait_s) or true and the mode FIXED or DHCP_FIRST. fault may be NULL.
 *  Before the first link event only. */
bool mcast_addr_set(mcast_addr_t *a, uint32_t ip, uint32_t netmask, uint32_t gw, uint8_t dhcp, uint8_t wait_s,
                    uint8_t *fault);

/** The DHCP client runs at start (DHCP, DHCP_FIRST); else the caller stops it and sets mcast_addr_t ip/netmask/gw. */
bool mcast_addr_dhcp_at_start(const mcast_addr_t *a);

/** The DHCP client should be running now (DHCP; DHCP_FIRST before a fallback): the DHCP guard runs only then. */
bool mcast_addr_dhcp_wanted(const mcast_addr_t *a);

/** The address is static now (BUILD, FIXED, DHCP_FIRST after a fallback): usable as soon as the link is up. */
bool mcast_addr_static_now(const mcast_addr_t *a);

/** The link went up (at_ms) or down. Up in BUILD / FIXED: the address in use at once. Down: no address in use; after a
 *  fallback MCAST_ADDR_REARM (the caller starts the DHCP client: it runs from the next link-up). */
mcast_addr_act_t mcast_addr_link(mcast_addr_t *a, bool up, uint32_t at_ms);

/** An address came (the "got address" event, host order). */
mcast_addr_got_t mcast_addr_got(mcast_addr_t *a, uint32_t ip, uint32_t netmask, uint32_t gw, uint32_t at_ms);

/** The address went with the link up (the "lost address" event): DHCP_FIRST waits anew from at_ms. */
void mcast_addr_lost(mcast_addr_t *a, uint32_t at_ms);

/** DHCP_FIRST: true when the fallback is due (link up, no address, waited wait_ms). The caller first checks that the
 *  interface really has no address (a lost "got address" event: then mcast_addr_got), else falls back. */
bool mcast_addr_due(const mcast_addr_t *a, uint32_t now_ms);

/** The caller stopped the DHCP client and set the fixed address: in use from now_ms until the next link-up. */
void mcast_addr_fell_back(mcast_addr_t *a, uint32_t now_ms);

/** ms until the fallback (DHCP_FIRST waiting with the link up), else 0. */
uint32_t mcast_addr_fallback_in_ms(const mcast_addr_t *a, uint32_t now_ms);

/** "build", "dhcp", "fixed", "dhcp_first" ("?" else). */
const char *mcast_addr_mode_name(uint8_t mode);

/** "none", "dhcp", "setting", "build" ("?" else). */
const char *mcast_addr_from_name(uint8_t from);

/** The boot line: "hub address: fixed 192.168.50.10 netmask 255.255.255.0 gateway none (setting), no DHCP", "hub
 *  address: DHCP first, then 192.168.50.10 netmask 255.255.255.0 gateway none (setting) after 8 s without a lease",
 *  "hub address: DHCP (build)", "hub address: 192.168.50.10 netmask 255.255.255.0 gateway none (build)". */
int mcast_addr_boot_line(const mcast_addr_t *a, char *out, size_t cap);

/** After mcast_addr_fell_back: "hub address: no DHCP lease 8.0 s after link up: fixed address 192.168.50.10 netmask
 *  255.255.255.0 gateway none (setting) until the next link-up (fallback 1 since boot)". */
int mcast_addr_fallback_line(const mcast_addr_t *a, char *out, size_t cap);

/** After MCAST_ADDR_GOT_LATE: "hub address: DHCP lease 192.168.1.37 came after the fallback: ignored, the fixed
 *  address 192.168.50.10 stays until the next link-up". */
int mcast_addr_late_line(const mcast_addr_t *a, char *out, size_t cap);

/** After MCAST_ADDR_REARM: "hub address: link down: DHCP first again at the next link-up (the fixed address after 8 s
 *  without a lease)". */
int mcast_addr_rearm_line(const mcast_addr_t *a, char *out, size_t cap);
