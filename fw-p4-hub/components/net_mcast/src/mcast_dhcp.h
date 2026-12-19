/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The DHCP guard (docs/multicast.md "The DHCP guard"): the pure part, host-tested (test/test_mcast_dhcp.c).
 * net_mcast.c feeds it the link and address events and restarts ESP-IDF's DHCP client when it says so.
 *
 * Bench 2026-10-26 (step 4 part B2, cycle 8): in 1 of 35 boots the Ethernet link came up but no address came in the
 * 27 s watched. lwIP repeats its DISCOVER for ever (ESP-IDF: 0.5, 1, 2, 4, then every 4 s), so a client that sends
 * and hears cannot stay without an address that long; but ESP-IDF's ARP check after the lease (port/acd_dhcp_check.c)
 * stops for good, in state "checking" with no timer, when it cannot send its probe. The guard: with the link up and
 * no address for after_ms since the link came up (or the address was lost, or the last restart), the client is
 * restarted (stop, start: a fresh DISCOVER); at most cap times per wait, then the guard says so once and leaves the
 * client to lwIP's own repeats. A link with its address is never touched.
 *
 * Times are milliseconds of a free-running 32-bit clock (wraps after 49 days): every difference is taken signed, so
 * an event stamped by another task just after the caller read "now" counts as 0 ms, never as 49 days.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_DHCP_LINE_CAP 224

typedef enum {
    MCAST_DHCP_NOTHING = 0,
    MCAST_DHCP_RESTART, /* restart the client now (counted already) */
    MCAST_DHCP_CAPPED,  /* the cap is reached: no more restarts in this wait (said once) */
    MCAST_DHCP_GOT,     /* an address after a wait with the link up: the "address after" line */
} mcast_dhcp_act_t;

typedef struct {
    uint32_t after_ms;       /* restart after this long without an address (0 = no restarts, the lines stay) */
    uint16_t cap;            /* restarts per wait at most */
    bool link;               /* Ethernet link up */
    bool addr;               /* an IPv4 address */
    bool lost;               /* this wait began with the address lost (the link stayed up) */
    bool capped;             /* CAPPED said in this wait */
    uint32_t link_ms;        /* when the link came up */
    uint32_t wait_ms;        /* when this wait began: link up, or the address lost */
    uint32_t try_ms;         /* when the client last (re)started: the wait's start or the last restart */
    uint16_t restarts;       /* in this wait */
    uint32_t restarts_total; /* since boot */
    uint32_t waits;          /* waits that ended with an address, since boot */
    uint32_t got_after_ms;   /* the last wait: from its start to the address */
    uint16_t got_restarts;   /* the last wait: its restarts */
    bool got_lost;           /* the last wait began with the address lost */
} mcast_dhcp_t;

/** after_ms 0 = never restart (the progress and "address after" lines stay); cap 0 = 1. */
void mcast_dhcp_init(mcast_dhcp_t *g, uint32_t after_ms, uint16_t cap);

/** The link went up (at_ms: when) or down. Up starts a wait unless an address is already there (a static one). */
void mcast_dhcp_link(mcast_dhcp_t *g, bool up, uint32_t at_ms);

/** The address came (have) or went. Returns MCAST_DHCP_GOT when it ends a wait with the link up. */
mcast_dhcp_act_t mcast_dhcp_addr(mcast_dhcp_t *g, bool have, uint32_t at_ms);

/** True when the next tick acts (a restart or CAPPED is due): the caller first checks that the interface really has
 *  no address (a lost "got address" event), and takes it instead of restarting. */
bool mcast_dhcp_due(const mcast_dhcp_t *g, uint32_t now_ms);

/** Once per pass of the caller's loop (any period; a long pause gives one restart, never a burst). */
mcast_dhcp_act_t mcast_dhcp_tick(mcast_dhcp_t *g, uint32_t now_ms);

/** True while the link is up without an address. */
bool mcast_dhcp_waiting(const mcast_dhcp_t *g);

/** ms since this wait began (0 when not waiting). */
uint32_t mcast_dhcp_waited_ms(const mcast_dhcp_t *g, uint32_t now_ms);

/** lwIP's DHCP client states (lwip/prot/dhcp.h DHCP_STATE_*; net_mcast.c checks the numbers). */
enum {
    MCAST_DHCP_LWIP_OFF = 0,
    MCAST_DHCP_LWIP_REQUESTING = 1,
    MCAST_DHCP_LWIP_INIT = 2,
    MCAST_DHCP_LWIP_REBOOTING = 3,
    MCAST_DHCP_LWIP_REBINDING = 4,
    MCAST_DHCP_LWIP_RENEWING = 5,
    MCAST_DHCP_LWIP_SELECTING = 6,
    MCAST_DHCP_LWIP_INFORMING = 7,
    MCAST_DHCP_LWIP_CHECKING = 8,
    MCAST_DHCP_LWIP_PERMANENT = 9,
    MCAST_DHCP_LWIP_BOUND = 10,
    MCAST_DHCP_LWIP_RELEASING = 11,
    MCAST_DHCP_LWIP_BACKING_OFF = 12,
    MCAST_DHCP_LWIP_NONE = -1, /* no client data (not started) */
};

/** "selecting", "checking", ... ("?" for an unknown number, "none" for MCAST_DHCP_LWIP_NONE). */
const char *mcast_dhcp_state_name(int lwip_state);

/** The stats line's network part while waiting: "link up, no IP yet (dhcp selecting, tries 7, 23.4 s since link
 *  up, restarts 2)". lwip_state and tries as read from the client. Returns snprintf's count. */
int mcast_dhcp_wait_text(const mcast_dhcp_t *g, uint32_t now_ms, int lwip_state, unsigned tries, char *out,
                         size_t cap);

/** The line for an action (RESTART, CAPPED, GOT; empty for NOTHING). lwip_state and tries: the client before the
 *  restart (RESTART, CAPPED); ignored for GOT. Returns snprintf's count. */
int mcast_dhcp_line(const mcast_dhcp_t *g, mcast_dhcp_act_t act, uint32_t now_ms, int lwip_state, unsigned tries,
                    char *out, size_t cap);
