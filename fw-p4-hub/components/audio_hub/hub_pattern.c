/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_pattern - see hub_pattern.h.
 */
#include "hub_pattern.h"

#include <string.h>

unsigned hub_pattern_init(hub_pattern_t *p, unsigned in_channels, unsigned phone_feeds)
{
    memset(p, 0, sizeof *p);
    if (phone_feeds > ROUTER_PHONE_FEEDS_ALL) {
        phone_feeds = ROUTER_PHONE_FEEDS_ALL;
    }
    unsigned n = ROUTER_OUTPUTS + phone_feeds;
    if (n > in_channels) {
        n = in_channels;
    }
    if (n > HUB_PATTERN_OUTPUTS) {
        n = HUB_PATTERN_OUTPUTS;
    }
    p->outputs = (uint8_t)n;
    p->phone_feeds = (uint8_t)phone_feeds;
    usb_pattern24_init(&p->chk, (uint8_t)n);
    return n;
}

void hub_pattern_map(router_map_t *m, unsigned outputs)
{
    memset(m, 0, sizeof *m);
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        m->src[k / ROUTER_SIDES][k % ROUTER_SIDES] = (int8_t)((unsigned)k < outputs ? k : ROUTER_SILENCE);
        m->src2[k / ROUTER_SIDES][k % ROUTER_SIDES] = ROUTER_SILENCE;
    }
    for (int j = 0; j < ROUTER_PHONE_FEEDS_ALL; j++) {
        const unsigned k = ROUTER_OUTPUTS + (unsigned)j;
        m->phone_on[j] = k < outputs;
        m->phone_src[j] = (int8_t)(k < outputs ? (int)k : ROUTER_SILENCE);
        m->phone_src2[j] = ROUTER_SILENCE;
    }
}

void hub_pattern_restart(hub_pattern_t *p)
{
    usb_pattern24_restart(&p->chk);
    p->restarts++;
}

void hub_pattern_feed(hub_pattern_t *p, const int32_t *bus0, const int32_t *bus1, const int32_t *phone,
                      size_t frames)
{
    const unsigned n = p->outputs;
    const unsigned pf = p->phone_feeds;
    const int32_t *const bus[ROUTER_BUSES] = {bus0, bus1};
    for (size_t i0 = 0; i0 < frames; i0 += HUB_PATTERN_CHUNK) {
        const size_t len = frames - i0 < HUB_PATTERN_CHUNK ? frames - i0 : HUB_PATTERN_CHUNK;
        for (size_t i = 0; i < len; i++) {
            int32_t *f = &p->frame[i * n];
            const size_t at = i0 + i;
            for (unsigned k = 0; k < n; k++) {
                f[k] = k < ROUTER_OUTPUTS ? bus[k / ROUTER_SIDES][at * ROUTER_SIDES + k % ROUTER_SIDES]
                                          : phone[at * pf + (k - ROUTER_OUTPUTS)];
            }
        }
        usb_pattern24_feed(&p->chk, p->frame, len);
    }
}
