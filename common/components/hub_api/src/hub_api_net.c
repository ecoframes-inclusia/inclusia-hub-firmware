/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api - the hub's address and restart (hub_api.h, docs/control-api.md "The hub's address and restart"; added
 * 2026-10-26). The texts here are the ones tools/api_sim writes (sim_hubaddr.py): keep both in step.
 */
#include "hub_api.h"

#include <stdio.h>
#include <string.h>

/* Network byte order (the first byte in memory is the first number) to a.b.c.d as a number, and back. */
static uint32_t ip_host(uint32_t net)
{
    unsigned char b[4];
    memcpy(b, &net, sizeof b);
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | (uint32_t)b[3];
}

static uint32_t ip_net(uint32_t host)
{
    const unsigned char b[4] = {(unsigned char)(host >> 24), (unsigned char)(host >> 16), (unsigned char)(host >> 8),
                                (unsigned char)host};
    uint32_t net;
    memcpy(&net, b, sizeof net);
    return net;
}

bool hub_api_ipv4_parse(const char *s, uint32_t *out)
{
    if (s == NULL) {
        return false;
    }
    uint32_t host = 0;
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        if (part > 0) {
            if (s[i] != '.') {
                return false;
            }
            i++;
        }
        const size_t start = i;
        unsigned v = 0;
        while (i - start < 3 && s[i] >= '0' && s[i] <= '9') {
            v = v * 10 + (unsigned)(s[i] - '0');
            i++;
        }
        const size_t n = i - start;
        if (n == 0 || v > 255 || (n > 1 && s[start] == '0')) {
            return false; /* no number, above 255, or a leading zero (read as octal by some tools) */
        }
        host = host << 8 | v;
    }
    if (s[i] != '\0') {
        return false;
    }
    if (out != NULL) {
        *out = ip_net(host);
    }
    return true;
}

const char *hub_api_ipv4_text(uint32_t addr, char *buf, size_t len)
{
    const uint32_t h = ip_host(addr);
    if (len > 0) {
        snprintf(buf, len, "%u.%u.%u.%u", (unsigned)(h >> 24), (unsigned)((h >> 16) & 0xFFu),
                 (unsigned)((h >> 8) & 0xFFu), (unsigned)(h & 0xFFu));
    }
    return buf;
}

/* ------------------------------------------------------------------------- */
/* hub_address's fields                                                       */
/* ------------------------------------------------------------------------- */

static bool empty(const char *s)
{
    return s == NULL || s[0] == '\0';
}

/* dhcp_wait: plain digits without a leading zero, 2..120 (sdstore's dhcp_wait_parse()). */
static bool wait_parse(const char *s, uint8_t *out)
{
    unsigned v = 0;
    size_t n = 0;
    if (s[0] == '0') {
        return false;
    }
    for (; s[n] != '\0'; n++) {
        if (n >= 3 || s[n] < '0' || s[n] > '9') {
            return false;
        }
        v = v * 10 + (unsigned)(s[n] - '0');
    }
    if (v < HUB_API_HUB_DHCP_WAIT_MIN || v > HUB_API_HUB_DHCP_WAIT_MAX) {
        return false;
    }
    *out = (uint8_t)v;
    return true;
}

static hub_api_err_t refuse(hub_api_hub_addr_t *out, int *bad, int key)
{
    memset(out, 0, sizeof *out);
    if (bad != NULL) {
        *bad = key;
    }
    return HUB_API_ERR_BAD_ARG;
}

hub_api_err_t hub_api_hub_addr_parse(const hub_api_req_t *rq, hub_api_hub_addr_t *out, int *bad)
{
    memset(out, 0, sizeof *out);
    if (bad != NULL) {
        *bad = HUB_API_HUB_KEYS;
    }
    if (!empty(rq->clear) && strcmp(rq->clear, "0") != 0) {
        return strcmp(rq->clear, "1") == 0 ? HUB_API_OK : refuse(out, bad, HUB_API_HUB_KEY_CLEAR);
    }
    if (!hub_api_ipv4_parse(rq->address, &out->ip) || out->ip == 0) {
        return refuse(out, bad, 0); /* required; 0.0.0.0 would read as a clear */
    }
    out->netmask = ip_net(0xFFFFFF00u);
    if (!empty(rq->netmask) && !hub_api_ipv4_parse(rq->netmask, &out->netmask)) {
        return refuse(out, bad, 1);
    }
    if (!empty(rq->gateway) && !hub_api_ipv4_parse(rq->gateway, &out->gw)) {
        return refuse(out, bad, 2);
    }
    if (!empty(rq->dhcp) && strcmp(rq->dhcp, "off") != 0) {
        if (strcmp(rq->dhcp, "first") != 0) {
            return refuse(out, bad, 3);
        }
        out->dhcp = HUB_API_HUB_DHCP_FIRST;
        out->dhcp_wait_s = HUB_API_HUB_DHCP_WAIT_DEFAULT;
        if (!empty(rq->dhcp_wait) && !wait_parse(rq->dhcp_wait, &out->dhcp_wait_s)) {
            return refuse(out, bad, 4);
        }
    }
    return HUB_API_OK;
}

const char *hub_api_hub_addr_key(int key)
{
    static const char *const k[HUB_API_HUB_KEYS] = {"hub_address", "hub_netmask", "hub_gateway", "hub_dhcp",
                                                    "hub_dhcp_wait"};
    return key >= 0 && key < HUB_API_HUB_KEYS ? k[key] : "?";
}

const char *hub_api_hub_addr_field(int key)
{
    static const char *const k[HUB_API_HUB_KEYS + 1] = {"address", "netmask", "gateway", "dhcp", "dhcp_wait", "clear"};
    return key >= 0 && key <= HUB_API_HUB_KEY_CLEAR ? k[key] : "?";
}

const char *hub_api_hub_addr_rule_text(int key)
{
    static const char *const k[HUB_API_HUB_KEYS + 1] = {
        "address: the hub's IPv4 address a.b.c.d; not 0.x, 127.x, 169.254.x, 224.0.0.0 and above, nor the subnet's "
        "first or last address",
        "netmask: a contiguous mask from 255.0.0.0 to 255.255.255.252",
        "gateway: 0.0.0.0 (none) or an address of the hub's subnet other than the hub's",
        "dhcp: off or first",
        "dhcp_wait: 2..120 (seconds)",
        "clear: 0 or 1",
    };
    return key >= 0 && key <= HUB_API_HUB_KEY_CLEAR ? k[key] : "?";
}

const char *hub_api_hub_dhcp_name(int dhcp)
{
    return dhcp == HUB_API_HUB_DHCP_OFF ? "off" : dhcp == HUB_API_HUB_DHCP_FIRST ? "first" : "";
}

/* ------------------------------------------------------------------------- */
/* The way of a start, status.network                                         */
/* ------------------------------------------------------------------------- */

const char *hub_api_net_mode_name(hub_api_net_mode_t m)
{
    static const char *const k[] = {"off", "build", "dhcp", "fixed", "dhcp_first"};
    return (unsigned)m < sizeof k / sizeof k[0] ? k[m] : "?";
}

const char *hub_api_net_from_name(hub_api_net_from_t f)
{
    static const char *const k[] = {"none", "dhcp", "setting", "build"};
    return (unsigned)f < sizeof k / sizeof k[0] ? k[f] : "?";
}

void hub_api_net_plan(const hub_api_hub_addr_t *setting, const hub_api_net_build_t *build, hub_api_net_plan_t *out)
{
    memset(out, 0, sizeof *out);
    if (build == NULL || !build->network) {
        out->mode = HUB_API_NET_OFF;
    } else if (setting != NULL && setting->ip != 0) {
        out->ip = setting->ip;
        out->netmask = setting->netmask;
        out->gw = setting->gw;
        if (setting->dhcp == HUB_API_HUB_DHCP_FIRST) {
            out->mode = HUB_API_NET_DHCP_FIRST;
            out->dhcp_wait_s = setting->dhcp_wait_s != 0 ? setting->dhcp_wait_s : HUB_API_HUB_DHCP_WAIT_DEFAULT;
        } else {
            out->mode = HUB_API_NET_FIXED;
        }
    } else if (build->dhcp) {
        out->mode = HUB_API_NET_DHCP;
    } else {
        out->mode = HUB_API_NET_BUILD;
        out->ip = build->ip;
        out->netmask = build->netmask;
        out->gw = build->gw;
    }
}

hub_api_net_from_t hub_api_net_from(const hub_api_net_plan_t *now, uint32_t ip, bool dhcp_client_running)
{
    if (ip == 0) {
        return HUB_API_NET_FROM_NONE;
    }
    if (dhcp_client_running) {
        return HUB_API_NET_FROM_DHCP;
    }
    if ((now->mode == HUB_API_NET_FIXED || now->mode == HUB_API_NET_DHCP_FIRST) && ip == now->ip) {
        return HUB_API_NET_FROM_SETTING;
    }
    return HUB_API_NET_FROM_BUILD;
}

typedef struct {
    char *buf;
    size_t len, pos;
} out_t;

static void add(out_t *o, const char *s)
{
    if (o->len == 0) {
        return;
    }
    size_t n = strlen(s);
    if (o->pos + n >= o->len) {
        n = o->len - 1 - o->pos;
    }
    memcpy(o->buf + o->pos, s, n);
    o->pos += n;
    o->buf[o->pos] = '\0';
}

static void add_ip(out_t *o, uint32_t ip)
{
    char t[16];
    add(o, hub_api_ipv4_text(ip, t, sizeof t));
}

const char *hub_api_net_text(const hub_api_net_t *n, char *buf, size_t len)
{
    out_t o = {buf, len, 0};
    if (len > 0) {
        buf[0] = '\0';
    }
    if (n->now.mode == HUB_API_NET_OFF) {
        add(&o, "This firmware has no network.");
        return buf;
    }
    if (!n->link_up) {
        add(&o, "No network: the Ethernet cable is not connected.");
    } else if (n->ip == 0) {
        add(&o, n->now.mode == HUB_API_NET_DHCP || n->now.mode == HUB_API_NET_DHCP_FIRST
                    ? "No address yet: waiting for a DHCP server."
                    : "No address yet.");
    } else {
        add(&o, "Address ");
        add_ip(&o, n->ip);
        switch ((hub_api_net_from_t)n->from) {
            case HUB_API_NET_FROM_DHCP:
                add(&o, " from the DHCP server.");
                break;
            case HUB_API_NET_FROM_SETTING:
                add(&o, ", the fixed address from the settings.");
                break;
            default:
                add(&o, ", this firmware's fixed address.");
                break;
        }
    }
    if (n->has_next) {
        add(&o, " From the next start: ");
        switch ((hub_api_net_mode_t)n->next.mode) {
            case HUB_API_NET_FIXED:
                add_ip(&o, n->next.ip);
                add(&o, " (fixed).");
                break;
            case HUB_API_NET_DHCP_FIRST:
                add(&o, "DHCP first, else ");
                add_ip(&o, n->next.ip);
                add(&o, ".");
                break;
            case HUB_API_NET_BUILD:
                add(&o, "this firmware's fixed address ");
                add_ip(&o, n->next.ip);
                add(&o, ".");
                break;
            default:
                add(&o, "an address from a DHCP server.");
                break;
        }
        add(&o, " Restart the hub to use it.");
    }
    return buf;
}

const char *hub_api_hub_addr_saved_text(const hub_api_net_plan_t *p, char *buf, size_t len)
{
    out_t o = {buf, len, 0};
    if (len > 0) {
        buf[0] = '\0';
    }
    switch ((hub_api_net_mode_t)p->mode) {
        case HUB_API_NET_FIXED:
            add(&o, "Saved: from its next start the hub uses ");
            add_ip(&o, p->ip);
            add(&o, " (no DHCP).");
            break;
        case HUB_API_NET_DHCP_FIRST: {
            char s[8];
            snprintf(s, sizeof s, "%u", (unsigned)p->dhcp_wait_s);
            add(&o, "Saved: from its next start the hub asks a DHCP server first and uses ");
            add_ip(&o, p->ip);
            add(&o, " if none answers within ");
            add(&o, s);
            add(&o, " s.");
            break;
        }
        case HUB_API_NET_BUILD:
            add(&o, "Cleared: from its next start the hub takes this firmware's fixed address ");
            add_ip(&o, p->ip);
            add(&o, ".");
            break;
        case HUB_API_NET_DHCP:
            add(&o, "Cleared: from its next start the hub asks a DHCP server for its address.");
            break;
        default:
            add(&o, "This firmware has no network.");
            return buf;
    }
    add(&o, " Restart the hub to use it.");
    return buf;
}

/* ------------------------------------------------------------------------- */
/* Between films, restart                                                     */
/* ------------------------------------------------------------------------- */

const char *hub_api_film_text(hub_api_cmd_t cmd, hub_api_show_names_t r)
{
    if (cmd == HUB_API_CMD_HUB_ADDRESS) {
        return r == HUB_API_SHOW_NAMES_FILM    ? "A film is playing or starts within 10 s: change the hub's address "
                                                 "between films."
               : r == HUB_API_SHOW_NAMES_SOUND ? "The USB input carries sound: change the hub's address between films."
                                               : "";
    }
    if (cmd == HUB_API_CMD_RESTART) {
        return r == HUB_API_SHOW_NAMES_FILM    ? "A film is playing or starts within 10 s: restart the hub between films."
               : r == HUB_API_SHOW_NAMES_SOUND ? "The USB input carries sound: restart the hub between films."
                                               : "";
    }
    return "";
}

const char *hub_api_restart_text(uint32_t ms, char *buf, size_t len)
{
    unsigned s = (unsigned)((ms + 999u) / 1000u);
    if (len > 0) {
        snprintf(buf, len, "The hub restarts in %u s.", s != 0 ? s : 1u);
    }
    return buf;
}
