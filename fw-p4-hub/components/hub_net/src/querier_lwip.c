/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The IGMP querier on the hub's interface (ADR-0038; docs/network.md "The IGMP querier"). Everything runs in lwIP's
 * own task: a raw IGMP pcb that listens (it never eats a packet: lwIP's IGMP still gets every one) and sends, and a
 * 1-s lwIP timer that asks querier_fsm what to do. No FreeRTOS task of its own, nothing on core 0. Without
 * CONFIG_HUB_NET_IGMP_QUERIER only the no-op calls at the end are built.
 */
#include "hub_net.h"
#include "querier_fsm.h"

#include <string.h>

#include "sdkconfig.h"

#if CONFIG_HUB_NET_IGMP_QUERIER

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ip.h"
#include "lwip/raw.h"
#include "lwip/timeouts.h"

#define QUERY_LEN 32 /* IPv4 header with Router Alert (24) + IGMPv2 (8) */
#define TICK_MS   1000u

static const char *TAG = "hub_net";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static querier_fsm_t s_q;     /* changed in lwIP's task, read by hub_net_querier_get(); both under s_lock */
static bool s_started;        /* net_mcast's task only */
static struct raw_pcb *s_pcb; /* lwIP's task only */
static u8_t s_ifindex;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* The hub's address now, host order; 0 while the interface is down or has none. lwIP's task only. */
static uint32_t own_ip(struct netif *nif)
{
    if (nif == NULL || !netif_is_up(nif) || !netif_is_link_up(nif)) {
        return 0;
    }
    return lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(nif)));
}

/* Returns false when the query could not be handed to the interface. Never logs: it runs in lwIP's task with lwIP's
 * core lock held, and a console line waits for the UART (and for the stdout lock of net_mcast's log task), so every
 * socket on the hub would wait with it (bench 2026-10-30: one 41-ms encoder-link stall at the 'active' log line). */
static bool send_query(struct netif *nif, uint32_t own)
{
    struct pbuf *p = pbuf_alloc(PBUF_LINK, QUERY_LEN, PBUF_RAM);
    if (p == NULL) {
        return false;
    }
    uint8_t *b = p->payload;
    memset(b, 0, QUERY_LEN);
    b[0] = 0x46; /* IPv4, 6 words: with the Router Alert option */
    b[1] = 0xc0; /* DSCP CS6 */
    b[3] = QUERY_LEN;
    b[8] = 1; /* TTL */
    b[9] = IP_PROTO_IGMP;
    const uint32_t src_n = lwip_htonl(own);
    memcpy(&b[12], &src_n, 4);
    b[16] = 224; /* 224.0.0.1: all systems */
    b[19] = 1;
    b[20] = 0x94; /* Router Alert (RFC 2113): type, length 4, value 0 */
    b[21] = 4;
    u16_t ck = inet_chksum(b, 24);
    memcpy(&b[10], &ck, 2);
    b[24] = 0x11; /* Membership Query; group 0.0.0.0 = General Query */
    b[25] = QUERIER_MAX_RESP;
    ck = inet_chksum(&b[24], 8);
    memcpy(&b[26], &ck, 2);
    const ip_addr_t dst = IPADDR4_INIT_BYTES(224, 0, 0, 1);
    const ip_addr_t src = IPADDR4_INIT(src_n);
    const err_t e = raw_sendto_if_src(s_pcb, p, &dst, nif, &src);
    pbuf_free(p);
    return e == ERR_OK;
}

/* lwIP's task, every second. The state and its changes show in net_mcast's stats line (hub_net_querier_get()), never in
 * a log line from here (see send_query()). */
static void tick_cb(void *arg)
{
    (void)arg;
    struct netif *nif = netif_get_by_index(s_ifindex);
    const uint32_t own = own_ip(nif);
    const uint32_t now = now_ms();
    taskENTER_CRITICAL(&s_lock);
    const bool send = querier_fsm_tick(&s_q, own, now);
    taskEXIT_CRITICAL(&s_lock);
    if (send && !send_query(nif, own)) {
        taskENTER_CRITICAL(&s_lock);
        s_q.sent--; /* counted by querier_fsm_tick(): 'sent' holds only the queries the interface took */
        taskEXIT_CRITICAL(&s_lock);
    }
    sys_timeout(TICK_MS, tick_cb, NULL);
}

/* Every IGMP packet on the interface passes here first; returns 0 so lwIP's IGMP gets it too. */
static u8_t on_igmp(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)arg;
    (void)pcb;
    if (p == NULL || addr == NULL || !IP_IS_V4(addr) || p->tot_len < 28) {
        return 0;
    }
    const u16_t ihl = (u16_t)((pbuf_get_at(p, 0) & 0x0fu) * 4u);
    if (ihl < 20 || p->tot_len < ihl + 8u || pbuf_get_at(p, ihl) != 0x11) {
        return 0; /* not a Membership Query (IGMPv1/v2 general or group-specific, or v3) */
    }
    const uint32_t src = lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(addr)));
    const uint32_t own = own_ip(ip_current_netif());
    const uint32_t now = now_ms();
    taskENTER_CRITICAL(&s_lock);
    querier_fsm_heard(&s_q, src, own, now);
    taskEXIT_CRITICAL(&s_lock);
    return 0;
}

static esp_err_t start_cb(void *ctx)
{
    const int idx = esp_netif_get_netif_impl_index((esp_netif_t *)ctx);
    struct netif *nif = idx > 0 && idx <= 255 ? netif_get_by_index((u8_t)idx) : NULL;
    if (nif == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_ifindex = (u8_t)idx;
    s_pcb = raw_new_ip_type(IPADDR_TYPE_V4, IP_PROTO_IGMP);
    if (s_pcb == NULL) {
        return ESP_ERR_NO_MEM;
    }
    raw_setflags(s_pcb, RAW_FLAGS_HDRINCL);
    raw_bind_netif(s_pcb, nif);
    raw_recv(s_pcb, on_igmp, NULL);
    const uint32_t now = now_ms();
    taskENTER_CRITICAL(&s_lock);
    querier_fsm_init(&s_q, true, now);
    taskEXIT_CRITICAL(&s_lock);
    sys_timeout(TICK_MS, tick_cb, NULL);
    return ESP_OK;
}

esp_err_t hub_net_querier_start(void *esp_netif, bool on)
{
    if (s_started) {
        return ESP_OK;
    }
    s_started = true;
    if (!on) {
        ESP_LOGI(TAG, "querier: off (switched off)");
        return ESP_OK;
    }
    if (esp_netif == NULL) {
        ESP_LOGW(TAG, "querier: off (no interface)");
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t e = esp_netif_tcpip_exec(start_cb, esp_netif);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "querier: off (start failed: %s)", esp_err_to_name(e));
        return e;
    }
    ESP_LOGI(TAG, "querier: standby (listens; asks after %u s with no query heard, then every %u s)",
             (unsigned)(QUERIER_OTHER_MS / 1000u), (unsigned)(QUERIER_INTERVAL_MS / 1000u));
    return ESP_OK;
}

void hub_net_querier_get(hub_net_querier_status_t *out)
{
    const uint32_t now = now_ms();
    taskENTER_CRITICAL(&s_lock);
    querier_fsm_status(&s_q, now, out); /* before the start s_q is zeroed: off */
    taskEXIT_CRITICAL(&s_lock);
}

#else /* !CONFIG_HUB_NET_IGMP_QUERIER */

esp_err_t hub_net_querier_start(void *esp_netif, bool on)
{
    (void)esp_netif;
    (void)on;
    return ESP_OK;
}

void hub_net_querier_get(hub_net_querier_status_t *out)
{
    memset(out, 0, sizeof *out);
    out->state = HUB_NET_QUERIER_OFF;
    out->heard_ago_s = HUB_NET_QUERIER_NEVER;
}

#endif
