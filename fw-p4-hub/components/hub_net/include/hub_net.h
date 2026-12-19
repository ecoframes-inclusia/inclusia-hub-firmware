/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_net - the hub's network core: Ethernet, IP address, host name and time, in one place for
 * net_mcast, hub_web and hub_console. STUB (CONFIG_HUB_NET_ENABLE, default off): owned by part
 * p4-net, contract "hub-net-api" (docs/network.md).
 *
 * Today net_mcast installs the Ethernet driver itself, from its core-1 task. hub_net must not install
 * a second one (two drivers would break multicast) until the eth-switch train with p4-mcast; any
 * driver it installs later is installed from a core-1 task, so the EMAC task stays off core 0 (audio).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start hook, called once by hub_app from the main task (core 0) after the audio path, the S31 links
 * and monitor_out are up, and before net_mcast, the UI, hub_console and hub_web (see hub_app.c).
 * Must return quickly (never wait for a link or an address) and must not install drivers on this
 * task. ESP_OK when disabled; an error is logged by hub_app and the hub runs on without it.
 */
esp_err_t hub_net_start(void);

/* ---- The IGMP querier (ADR-0038; docs/network.md "The IGMP querier"). Added 2026-10-29. ---- */

typedef enum {
    HUB_NET_QUERIER_OFF = 0,     /* not in this build (CONFIG_HUB_NET_IGMP_QUERIER), switched off, or not started yet */
    HUB_NET_QUERIER_STANDBY = 1, /* listening: a query was heard within 255 s, or the first wait runs */
    HUB_NET_QUERIER_ACTIVE = 2,  /* the hub sends the General Queries */
} hub_net_querier_state_t;

/** heard_ago_s when no foreign query was heard yet. */
#define HUB_NET_QUERIER_NEVER UINT32_MAX

typedef struct {
    hub_net_querier_state_t state;
    uint32_t other_ip;    /* host order: the source of the foreign query heard last; 0 = none yet */
    uint32_t heard_ago_s; /* seconds since that query; HUB_NET_QUERIER_NEVER = none yet */
    uint32_t sent;        /* General Queries sent since start */
    uint32_t heard;       /* foreign queries heard since start */
    uint32_t since_s;     /* seconds in this state */
} hub_net_querier_status_t;

/** Bytes of the longest hub_net_querier_line() text, with the terminator. */
#define HUB_NET_QUERIER_LINE_CAP 64

/**
 * Start the querier on net_mcast's interface (an esp_netif_t *), from net_mcast's task after the first IPv4
 * address. on = false keeps it off (the venue's switch). The first call wins; later calls return ESP_OK and do
 * nothing. Without CONFIG_HUB_NET_IGMP_QUERIER: ESP_OK, nothing done, state off.
 */
esp_err_t hub_net_querier_start(void *esp_netif, bool on);

/** A copy of the querier's status (any task; never blocks). out must not be NULL. */
void hub_net_querier_get(hub_net_querier_status_t *out);

/** "off", "standby" or "active" (any other value: "off"). */
const char *hub_net_querier_word(hub_net_querier_state_t state);

/**
 * The status as one line (docs/network.md "Status"), e.g. "querier: standby (heard 192.168.1.1, 12 s ago)".
 * Returns the length written without the terminator; always terminates when cap > 0 (cuts a short buffer).
 */
size_t hub_net_querier_line(const hub_net_querier_status_t *st, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
