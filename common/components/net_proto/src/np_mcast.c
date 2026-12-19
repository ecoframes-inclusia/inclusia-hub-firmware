/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "net_proto.h"

#include <string.h>

const np_mcast_stream_t np_default_streams[NP_DEFAULT_STREAM_COUNT] = {
    {"INT", NP_IPV4(239, 255, 10, 1), 5004},
    {"EL", NP_IPV4(239, 255, 10, 2), 5006},
    {"AD", NP_IPV4(239, 255, 10, 3), 5008},
    {"KIDS", NP_IPV4(239, 255, 10, 4), 5010},
};

const np_mcast_stream_t np_default_phone_streams[NP_DEFAULT_PHONE_STREAM_COUNT] = {
    {"P1", NP_IPV4(239, 255, 10, 5), 5012},
    {"P2", NP_IPV4(239, 255, 10, 6), 5014},
    {"P3", NP_IPV4(239, 255, 10, 7), 5016},
    {"P4", NP_IPV4(239, 255, 10, 8), 5018},
};

const np_mcast_stream_t np_default_phone_streams_all[NP_DEFAULT_PHONE_STREAM_COUNT_ALL] = {
    {"P1", NP_IPV4(239, 255, 10, 5), 5012},   {"P2", NP_IPV4(239, 255, 10, 6), 5014},
    {"P3", NP_IPV4(239, 255, 10, 7), 5016},   {"P4", NP_IPV4(239, 255, 10, 8), 5018},
    {"P5", NP_IPV4(239, 255, 10, 9), 5020},   {"P6", NP_IPV4(239, 255, 10, 10), 5022},
    {"P7", NP_IPV4(239, 255, 10, 11), 5024},  {"P8", NP_IPV4(239, 255, 10, 12), 5026},
    {"P9", NP_IPV4(239, 255, 10, 13), 5028},  {"P10", NP_IPV4(239, 255, 10, 14), 5030},
    {"P11", NP_IPV4(239, 255, 10, 15), 5032}, {"P12", NP_IPV4(239, 255, 10, 16), 5034},
};

np_mcast_status_t np_mcast_check_group(uint32_t group)
{
    if ((group >> 28) != 0xEu) {
        return NP_MCAST_NOT_MULTICAST;
    }
    /* The MAC uses the low 23 bits: x.0.0.y and x.128.0.y map onto 01:00:5E:00:00:yy,
     * the same MAC as the link-local 224.0.0.y control block that switches flood. */
    if (((group >> 16) & 0x7Fu) == 0 && ((group >> 8) & 0xFFu) == 0) {
        return NP_MCAST_MAC_COLLISION;
    }
    if ((group >> 16) != 0xEFFFu) {
        return NP_MCAST_NOT_LOCAL_SCOPE;
    }
    return NP_MCAST_OK;
}

np_mcast_status_t np_mcast_check_stream(uint32_t group, uint16_t port)
{
    np_mcast_status_t st = np_mcast_check_group(group);
    if (st != NP_MCAST_OK) {
        return st;
    }
    if (group == NP_SAP_GROUP) {
        return NP_MCAST_RESERVED_SAP;
    }
    if (port == 0 || (port & 1u) != 0) {
        return NP_MCAST_ODD_PORT;
    }
    return NP_MCAST_OK;
}

np_mcast_status_t np_mcast_check_plan(const np_mcast_stream_t *streams, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        np_mcast_status_t st = np_mcast_check_stream(streams[i].group, streams[i].port);
        if (st != NP_MCAST_OK) {
            return st;
        }
        for (size_t j = 0; j < i; j++) {
            /* Same low 23 bits = same MAC: switches cannot keep the streams apart. */
            if ((streams[i].group & 0x7FFFFFu) == (streams[j].group & 0x7FFFFFu) ||
                streams[i].port == streams[j].port) {
                return NP_MCAST_DUPLICATE;
            }
        }
    }
    return NP_MCAST_OK;
}

void np_mcast_mac(uint32_t group, uint8_t mac[6])
{
    mac[0] = 0x01;
    mac[1] = 0x00;
    mac[2] = 0x5E;
    mac[3] = (uint8_t)((group >> 16) & 0x7Fu);
    mac[4] = (uint8_t)(group >> 8);
    mac[5] = (uint8_t)group;
}

const char *np_mcast_status_str(np_mcast_status_t st)
{
    switch (st) {
        case NP_MCAST_OK:
            return "ok";
        case NP_MCAST_NOT_MULTICAST:
            return "not a multicast address";
        case NP_MCAST_MAC_COLLISION:
            return "MAC collides with 224.0.0.x (x.0.0.y / x.128.0.y)";
        case NP_MCAST_NOT_LOCAL_SCOPE:
            return "outside 239.255.0.0/16";
        case NP_MCAST_RESERVED_SAP:
            return "239.255.255.255 is reserved for SAP";
        case NP_MCAST_ODD_PORT:
            return "RTP port must be even and non-zero";
        case NP_MCAST_DUPLICATE:
            return "two streams share a group MAC or a port";
    }
    return "unknown";
}

/* ---- The hub's address (added 2026-10-26; docs/multicast.md "The hub's address"); host order throughout ---- */

/* Not 0.x.x.x, 127.x.x.x, 169.254.x.x, 224.0.0.0 and above. */
static bool hub_ip_usable(uint32_t h)
{
    const uint32_t a = h >> 24;
    return a != 0 && a != 127 && a < 224 && (h >> 16) != 0xA9FEu;
}

/* Contiguous, 255.0.0.0 .. 255.255.255.252. */
static bool hub_mask_ok(uint32_t m)
{
    const uint32_t inv = ~m;
    return m >= 0xFF000000u && m <= 0xFFFFFFFCu && (inv & (inv + 1u)) == 0;
}

/* Neither the subnet's network address nor its broadcast address. */
static bool hub_host_part_ok(uint32_t h, uint32_t m)
{
    return (h & ~m) != 0 && (h & ~m) != ~m;
}

np_hub_addr_fault_t np_hub_addr_fault(uint32_t ip, uint32_t netmask, uint32_t gw)
{
    if (!hub_ip_usable(ip)) {
        return NP_HUB_ADDR_BAD_IP;
    }
    if (!hub_mask_ok(netmask)) {
        return NP_HUB_ADDR_BAD_NETMASK;
    }
    if (!hub_host_part_ok(ip, netmask)) {
        return NP_HUB_ADDR_BAD_IP;
    }
    if (gw != 0 && (!hub_ip_usable(gw) || (gw & netmask) != (ip & netmask) || !hub_host_part_ok(gw, netmask) ||
                    gw == ip)) {
        return NP_HUB_ADDR_BAD_GATEWAY;
    }
    return NP_HUB_ADDR_OK;
}

bool np_hub_addr_ok(uint32_t ip, uint32_t netmask, uint32_t gw)
{
    return np_hub_addr_fault(ip, netmask, gw) == NP_HUB_ADDR_OK;
}

const char *np_hub_addr_fault_name(uint8_t fault)
{
    switch (fault) {
        case NP_HUB_ADDR_OK:
            return "ok";
        case NP_HUB_ADDR_BAD_IP:
            return "ip";
        case NP_HUB_ADDR_BAD_NETMASK:
            return "netmask";
        case NP_HUB_ADDR_BAD_GATEWAY:
            return "gateway";
        default:
            return NULL;
    }
}
