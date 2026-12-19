/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router_route — private to the router component: what one feed of a map plays, whether it is one of the
 * four outputs (map.src/mix/src2/ovr[bus][side]) or a phone feed (map.phone_*), so router.c and
 * router_check.c treat all ROUTER_FEEDS feeds alike (phone-feeds, 2026-10-05).
 */
#pragma once

#include <stdbool.h>

#include "router.h"

static inline bool router_override_set(const router_override_t *o)
{
    return (o->buf != NULL && o->len > 0) || o->gen != NULL;
}

typedef struct {
    const router_override_t *ovr;
    int src;   /* input channel or ROUTER_SILENCE (a phone feed that is off: ROUTER_SILENCE) */
    bool mix;  /* as map.mix: meaningful only with src >= 0 */
    int src2;
    bool stereo; /* stereo (2026-10-29): the map keeps the pair (src, src2); false with an override, and for a phone
                    feed or bus slot 2-3 that is off */
} router_route_t;

/* The map's feed k: 0..3 the outputs, 4..15 phone feeds 0..11, and (s31tdm, 2026-10-24) ROUTER_FEEDS_ALL + bus *
 * ROUTER_HI_SLOTS + j the bus slots 2 + j (map.hi_*). A router's own feed index is router_map_feed()'s. */
static inline router_route_t router_route_of(const router_map_t *m, int k)
{
    router_route_t rt;
    if (k < ROUTER_OUTPUTS) {
        const int bus = k / ROUTER_SIDES, side = k % ROUTER_SIDES;
        rt.ovr = &m->ovr[bus][side];
        rt.src = m->src[bus][side];
        rt.mix = m->mix[bus][side];
        rt.src2 = m->src2[bus][side];
        rt.stereo = m->stereo[bus][side];
    } else if (k >= ROUTER_FEEDS_ALL) {
        const int bus = (k - ROUTER_FEEDS_ALL) / ROUTER_HI_SLOTS, j = (k - ROUTER_FEEDS_ALL) % ROUTER_HI_SLOTS;
        const bool on = m->hi_on[bus][j];
        rt.ovr = &m->hi_ovr[bus][j];
        rt.src = on ? m->hi_src[bus][j] : ROUTER_SILENCE;
        rt.mix = on && m->hi_mix[bus][j];
        rt.src2 = m->hi_src2[bus][j];
        rt.stereo = on && m->hi_stereo[bus][j];
    } else {
        const int i = k - ROUTER_OUTPUTS;
        const bool on = m->phone_on[i];
        rt.ovr = &m->phone_ovr[i];
        rt.src = on ? m->phone_src[i] : ROUTER_SILENCE;
        rt.mix = on && m->phone_mix[i];
        rt.src2 = m->phone_src2[i];
        rt.stereo = on && m->phone_stereo[i];
    }
    if (router_override_set(rt.ovr)) {
        rt.stereo = false;
    }
    return rt;
}

/* s31tdm (2026-10-24): a router's feed k (0..r->feeds - 1: the outputs, its phone feeds, then with 4-slot buses
 * the bus slots 2-3) as the map's feed index of router_route_of(). */
static inline int router_map_feed(const router_t *r, int k)
{
    const int hi = ROUTER_OUTPUTS + r->phone_feeds;
    return k < hi ? k : ROUTER_FEEDS_ALL + (k - hi);
}

static inline router_route_t router_route_at(const router_t *r, const router_map_t *m, int k)
{
    return router_route_of(m, router_map_feed(r, k));
}

#ifdef ROUTER_TEST_HOOKS
/* core16 (2026-10-09), host tests only: true = every channel takes the full pass, as before the quiet-channel
 * shortcuts, so a test can compare both paths bit for bit (test_router_quiet.c). */
extern bool router_test_full_pass;
/* stereo-cost (2026-10-31), host tests only: true = router_process_stereo() renders the compact pairs with
 * render_pairs() side by side as before render_pairs_rows() (test_hub_stereo_tap.c compares both, byte for byte). */
extern bool router_test_no_rows;
#endif
